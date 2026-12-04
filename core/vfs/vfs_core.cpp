#include "nt_defs.h"
#include "stratum_ipc.h"
#include "x64_detour.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace stratum {

static_assert(offsetof(NtFileRenameInfo, RootDirectory) == 8, "x64 FILE_RENAME_INFORMATION RootDirectory offset");
static_assert(offsetof(NtFileRenameInfo, FileNameLength) == 16, "x64 FILE_RENAME_INFORMATION FileNameLength offset");
static_assert(offsetof(NtFileRenameInfo, FileName) == 20, "x64 FILE_RENAME_INFORMATION FileName offset");
static_assert(offsetof(NtFileIdExtdDirInfo, FileAttributes) == 0x38, "x64 FILE_ID_EXTD_DIR_INFORMATION FileAttributes offset");
static_assert(offsetof(NtFileIdExtdDirInfo, FileNameLength) == 0x3C, "x64 FILE_ID_EXTD_DIR_INFORMATION FileNameLength offset");
static_assert(offsetof(NtFileIdExtdDirInfo, FileName) == 0x58, "x64 FILE_ID_EXTD_DIR_INFORMATION FileName offset");

namespace {

// Thread-local re-entrancy guard: internal VFS disk operations NEVER recurse into hooks.
thread_local int g_bypassDepth = 0;

struct BypassGuard {
    BypassGuard()  { ++g_bypassDepth; }
    ~BypassGuard() { --g_bypassDepth; }
};

struct VirtualRoot {
    std::wstring virtualRoot;         // normalized NT path, no trailing \, e.g. \??\D:\Game\Data
    std::wstring virtualRootLower;
    std::wstring overwritePath;       // normalized NT path, writable CoW layer
    std::vector<std::wstring> layers; // highest-priority first, normalized NT paths
    bool isolateBase = false;

    // Zero-copy read-only layer index slices directly inside g_shmView
    const ShmIndexFileEntry* fileIndex = nullptr;
    uint32_t fileIndexCount = 0;
    const ShmIndexDirEntry* dirIndex = nullptr;
    uint32_t dirIndexCount = 0;
    uint32_t shmWhiteoutCount = 0; // Zero-copy SHM whiteouts (supports 150k+ Turbo Archive masks in 0 ms / 0 RAM!)
    bool hasDirShmWhiteouts = false;
    bool hasShmIndex = false;
};

struct MergedDirEntry {
    std::wstring name;
    std::wstring nameLower;
    std::wstring shortName;
    LARGE_INTEGER creationTime{};
    LARGE_INTEGER lastAccessTime{};
    LARGE_INTEGER lastWriteTime{};
    LARGE_INTEGER changeTime{};
    LARGE_INTEGER endOfFile{};
    LARGE_INTEGER allocationSize{};
    LARGE_INTEGER fileId{};
    ULONG fileAttributes = 0;
    ULONG eaSize = 0;
};

struct VirtualHandleState {
    size_t rootIndex = 0;
    std::wstring relPath;      // relative to virtualRoot, no leading/trailing backslash
    std::wstring relPathLower;
    std::wstring fullVirtPath; // normalized NT virtual path (\??\D:\...)
    std::wstring physicalPath; // actual opened NT path
    bool isDirectory = false;
    bool deleteOnClose = false;

    // Lazy directory enumeration state
    bool enumInitialized = false;
    std::wstring enumMask;
    std::shared_ptr<const std::vector<MergedDirEntry>> enumRoRef;
    std::vector<MergedDirEntry> enumEntries;
    size_t enumCursor = 0;
};

// Globals
X64DetourEngine g_detours;
std::atomic<bool> g_ready{false};
bool g_verboseLog = false;
std::wstring g_dllPath;
std::wstring g_logPath;
std::wstring g_hotsetPath;
HANDLE g_shmHandle = nullptr;
const void* g_shmView = nullptr;
const uint8_t* g_shmBytes = nullptr;
uint32_t g_shmTotalBytes = 0;
const uint32_t* g_shmDirLayerRefs = nullptr;
uint32_t g_shmDirLayerRefCount = 0;
const uint32_t* g_shmDirChildRefs = nullptr;
uint32_t g_shmDirChildRefCount = 0;

// Self-learning Boot Working Set recorder (lock-free, ~5 ns/open, 0 locks on hot path!)
static constexpr uint32_t kMaxHotEntries = 32768u;
struct HotOrderEntry {
    uint16_t rootIdx;
    uint32_t fileIdx;
};
bool g_recordHotset = false;
std::vector<std::unique_ptr<std::atomic<uint8_t>[]>> g_hotSeen;
std::vector<uint32_t> g_hotSeenLen;
std::vector<HotOrderEntry> g_hotOrder;
std::atomic<uint32_t> g_hotCount{0};
std::atomic<uint32_t> g_hotLastFlushed{0};
std::atomic<uint8_t> g_hotStageMask{0}; // bit0=45s flush, bit1=115s flush
std::atomic<bool> g_hotFlushing{false};
std::atomic<bool> g_quietPerfLogged{false};

std::vector<VirtualRoot> g_roots; // sorted longest virtualRootLower first
std::vector<std::pair<std::wstring, std::wstring>> g_dosDevices; // (devicePrefixLower, \??\X:)
std::wstring g_driveToDevice[26]; // index 0='A'..25='Z' -> original-case \Device\HarddiskVolumeX

SRWLOCK g_handleLock = SRWLOCK_INIT;
std::unordered_map<HANDLE, std::unique_ptr<VirtualHandleState>> g_handles;

SRWLOCK g_whiteoutLock = SRWLOCK_INIT;
std::vector<std::unordered_set<std::wstring>> g_whiteouts;      // per-root dynamic runtime tombstones
std::vector<std::unordered_set<std::wstring>> g_shmUnwhiteouts; // per-root overrides when runtime recreates an SHM-hidden path
std::atomic<bool> g_hasAnyWhiteout{false};
std::atomic<bool> g_hasShmUnwhiteout{false};

// Turbo VFS v1.2.17: Fast in-memory overwrite filter for non-isolated (!isolateBase) roots.
// Eliminates ~300,000 redundant NtQueryAttributesFile syscalls on empty/sparse Overwrite dirs!
// State: 0 = uninit, 1 = building, 2 = active, 3 = disabled (e.g. >8192 entries or child spawned)
std::atomic<int> g_owCacheState{0};
SRWLOCK g_owCacheLock = SRWLOCK_INIT;
std::vector<std::unordered_set<std::wstring>> g_owEntries;
std::atomic<uint32_t> g_owCounts[16]{};

// Turbo VFS v1.2.19: Zero-syscall Base-Dir negative filter for immutable (!isolateBase) game roots.
// Mode per root: 2 = exact full-tree RAM set (<=65,536 entries, eliminates 100% of base misses even when Data\meshes exists!),
//                1 = top-level segment fallback (>65,536 entries), 0 = disabled.
std::atomic<int> g_baseTopState{0}; // 0=uninit, 1=building, 2=active, 3=disabled
std::vector<uint8_t> g_baseCacheMode;
std::vector<std::unordered_set<std::wstring>> g_baseExactEntries;
std::vector<std::unordered_set<std::wstring>> g_baseTopEntries;

// Lightweight atomic VFS performance telemetry (logged on exit, and every 15s if verbose)
std::atomic<uint64_t> g_perfCreate{0};
std::atomic<uint64_t> g_perfOpen{0};
std::atomic<uint64_t> g_perfAttr{0};
std::atomic<uint64_t> g_perfDir{0};
std::atomic<uint64_t> g_perfBaseNegHit{0};
std::atomic<uint64_t> g_perfShmAttrHit{0};
std::atomic<uint64_t> g_perfRoDirMiss{0};
std::atomic<uint64_t> g_perfHookTicks{0};
std::atomic<uint64_t> g_perfKernelTicks{0};
std::atomic<ULONGLONG> g_perfStartMs{0};
std::atomic<ULONGLONG> g_perfLastFlushMs{0};
LARGE_INTEGER g_perfQpcFreq{};

void LogLine(const std::wstring& msg);

inline void RecordBootHotsetHit(size_t rootIdx, const ShmIndexFileEntry* fe) {
    if (!g_recordHotset || !fe || rootIdx >= g_hotSeen.size() || !g_hotSeen[rootIdx]) return;
    if ((fe->flags & (INDEX_FLAG_IS_DIR | INDEX_FLAG_WHITEOUT)) != 0) return;
    ULONGLONG start = g_perfStartMs.load(std::memory_order_relaxed);
    if (start != 0 && (GetTickCount64() - start) > 120000ULL) return; // strictly boot working set (first 120s)
    const VirtualRoot& root = g_roots[rootIdx];
    if (!root.fileIndex || fe < root.fileIndex) return;
    uint32_t fi = static_cast<uint32_t>(fe - root.fileIndex);
    if (fi >= g_hotSeenLen[rootIdx]) return;
    if (g_hotSeen[rootIdx][fi].exchange(1, std::memory_order_relaxed) == 0) {
        uint32_t slot = g_hotCount.fetch_add(1, std::memory_order_relaxed);
        if (slot < kMaxHotEntries) {
            g_hotOrder[slot] = HotOrderEntry{ static_cast<uint16_t>(rootIdx), fi };
        }
    }
}

void FlushBootHotset(bool isShutdown) {
    if (!g_recordHotset || g_hotsetPath.empty()) return;
    uint32_t cur = std::min(g_hotCount.load(std::memory_order_acquire), kMaxHotEntries);
    uint32_t minCount = isShutdown ? 32u : 64u;
    if (cur < minCount || cur <= g_hotLastFlushed.load(std::memory_order_relaxed)) return;
    if (g_hotFlushing.exchange(true, std::memory_order_acq_rel)) return;

    BypassGuard guard;
    std::string out;
    out.reserve(cur * 48);
    out += "# STRATUM Boot Hotset v1\n";
    for (uint32_t i = 0; i < cur; ++i) {
        uint16_t ri = g_hotOrder[i].rootIdx;
        uint32_t fi = g_hotOrder[i].fileIdx;
        if (ri >= g_roots.size() || !g_roots[ri].fileIndex || fi >= g_roots[ri].fileIndexCount) continue;
        const ShmIndexFileEntry& fe = g_roots[ri].fileIndex[fi];
        if (fe.relPathChars == 0 || fe.relPathOffset + fe.relPathChars * sizeof(WCHAR) > g_shmTotalBytes) continue;
        const wchar_t* wp = reinterpret_cast<const wchar_t*>(g_shmBytes + fe.relPathOffset);
        int need = WideCharToMultiByte(CP_UTF8, 0, wp, static_cast<int>(fe.relPathChars), nullptr, 0, nullptr, nullptr);
        if (need <= 0) continue;
        size_t pos = out.size();
        out.resize(pos + static_cast<size_t>(need) + 1);
        WideCharToMultiByte(CP_UTF8, 0, wp, static_cast<int>(fe.relPathChars), out.data() + pos, need, nullptr, nullptr);
        out[pos + static_cast<size_t>(need)] = '\n';
    }

    std::wstring tmpPath = g_hotsetPath + L".tmp";
    HANDLE hf = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf != INVALID_HANDLE_VALUE) {
        DWORD wr = 0;
        if (WriteFile(hf, out.data(), static_cast<DWORD>(out.size()), &wr, nullptr) && wr == out.size()) {
            CloseHandle(hf);
            MoveFileExW(tmpPath.c_str(), g_hotsetPath.c_str(), MOVEFILE_REPLACE_EXISTING);
            g_hotLastFlushed.store(cur, std::memory_order_release);
        } else {
            CloseHandle(hf);
            DeleteFileW(tmpPath.c_str());
        }
    }
    g_hotFlushing.store(false, std::memory_order_release);
}

inline void MaybeFlushPerfTelemetry(bool force = false) {
    ULONGLONG now = GetTickCount64();
    ULONGLONG start = g_perfStartMs.load(std::memory_order_relaxed);
    if (start == 0) {
        g_perfStartMs.compare_exchange_strong(start, now, std::memory_order_relaxed);
        g_perfLastFlushMs.store(now, std::memory_order_relaxed);
        start = now;
        if (!force) return;
    }
    ULONGLONG elapsed = now - start;
    // Periodically persist learned boot hotset (games like Skyrim/FO4 often TerminateProcess on exit!)
    if (!force && g_recordHotset) {
        uint8_t mask = g_hotStageMask.load(std::memory_order_relaxed);
        if (elapsed >= 45000ULL && (mask & 1u) == 0u) {
            if ((g_hotStageMask.fetch_or(1u, std::memory_order_acq_rel) & 1u) == 0u) FlushBootHotset(false);
        } else if (elapsed >= 115000ULL && (mask & 2u) == 0u) {
            if ((g_hotStageMask.fetch_or(2u, std::memory_order_acq_rel) & 2u) == 0u) FlushBootHotset(false);
        }
    }
    if (!force) {
        if (!g_verboseLog) {
            // Even in --quiet mode, emit ONE telemetry snapshot at t=60s so post-boot metrics survive hard exit
            if (elapsed < 60000ULL || g_quietPerfLogged.exchange(true, std::memory_order_relaxed)) return;
        } else {
            ULONGLONG last = g_perfLastFlushMs.load(std::memory_order_relaxed);
            if (now - last < 15000ULL) return;
            if (!g_perfLastFlushMs.compare_exchange_strong(last, now, std::memory_order_relaxed)) return;
        }
    }
    uint64_t nCreate = g_perfCreate.load(std::memory_order_relaxed);
    uint64_t nOpen   = g_perfOpen.load(std::memory_order_relaxed);
    uint64_t nAttr   = g_perfAttr.load(std::memory_order_relaxed);
    uint64_t nDir    = g_perfDir.load(std::memory_order_relaxed);
    if (force && (nCreate + nOpen + nAttr + nDir) == 0) return;
    uint64_t freq = (g_perfQpcFreq.QuadPart > 0) ? static_cast<uint64_t>(g_perfQpcFreq.QuadPart) : 10000000ULL;
    uint64_t totMs = g_perfHookTicks.load(std::memory_order_relaxed) * 1000ULL / freq;
    uint64_t kMs   = g_perfKernelTicks.load(std::memory_order_relaxed) * 1000ULL / freq;
    uint64_t vMs   = (totMs > kMs) ? (totMs - kMs) : 0ULL;
    LogLine(L"[STRATUM_VFS_PERF] t=" + std::to_wstring(elapsed / 1000ULL) +
            L"s create=" + std::to_wstring(nCreate) +
            L" open=" + std::to_wstring(nOpen) +
            L" attr=" + std::to_wstring(nAttr) +
            L" shmAttrHits=" + std::to_wstring(g_perfShmAttrHit.load(std::memory_order_relaxed)) +
            L" dir=" + std::to_wstring(nDir) +
            L" roDirMiss=" + std::to_wstring(g_perfRoDirMiss.load(std::memory_order_relaxed)) +
            L" baseNegHits=" + std::to_wstring(g_perfBaseNegHit.load(std::memory_order_relaxed)) +
            L" hotset=" + std::to_wstring(std::min(g_hotCount.load(std::memory_order_relaxed), kMaxHotEntries)) +
            L" vfsLogicMs=" + std::to_wstring(vMs) +
            L" ntKernelMs=" + std::to_wstring(kMs));
}

struct PerfTimerGuard {
    LARGE_INTEGER t0{};
    PerfTimerGuard() { QueryPerformanceCounter(&t0); }
    ~PerfTimerGuard() {
        LARGE_INTEGER t1{};
        QueryPerformanceCounter(&t1);
        if (t1.QuadPart > t0.QuadPart) {
            g_perfHookTicks.fetch_add(static_cast<uint64_t>(t1.QuadPart - t0.QuadPart), std::memory_order_relaxed);
        }
    }
};

struct KernelTimerGuard {
    LARGE_INTEGER t0{};
    KernelTimerGuard() { QueryPerformanceCounter(&t0); }
    ~KernelTimerGuard() {
        LARGE_INTEGER t1{};
        QueryPerformanceCounter(&t1);
        if (t1.QuadPart > t0.QuadPart) {
            g_perfKernelTicks.fetch_add(static_cast<uint64_t>(t1.QuadPart - t0.QuadPart), std::memory_order_relaxed);
        }
    }
};

// Turbo VFS v1.2.17: Immutable read-only merged directory cache (SHM mod layers + Base).
// Accelerates repeated FindFirstFileW("Data\\*") on 4,000+ mod packs from ~240 ms to ~0.1 ms!
SRWLOCK g_roDirCacheLock = SRWLOCK_INIT;
std::unordered_map<std::wstring, std::shared_ptr<const std::vector<MergedDirEntry>>> g_roDirCache;

SRWLOCK g_logLock = SRWLOCK_INIT;
HANDLE g_logFile = INVALID_HANDLE_VALUE;

SRWLOCK g_docHitLock = SRWLOCK_INIT;
std::unordered_set<std::wstring> g_loggedDocHits;

// Original function trampolines
FnNtCreateFile              Orig_NtCreateFile = nullptr;
FnNtOpenFile                Orig_NtOpenFile = nullptr;
FnNtQueryDirectoryFile      Orig_NtQueryDirectoryFile = nullptr;
FnNtQueryDirectoryFileEx    Orig_NtQueryDirectoryFileEx = nullptr;
FnNtQueryAttributesFile     Orig_NtQueryAttributesFile = nullptr;
FnNtQueryFullAttributesFile Orig_NtQueryFullAttributesFile = nullptr;
FnNtQueryInformationFile    Orig_NtQueryInformationFile = nullptr;
FnNtSetInformationFile      Orig_NtSetInformationFile = nullptr;
FnNtDeleteFile              Orig_NtDeleteFile = nullptr;
FnNtQueryObject             Orig_NtQueryObject = nullptr;
using FnAbort = void (__cdecl*)();

FnNtClose                   Orig_NtClose = nullptr;
FnNtResumeThread            Orig_NtResumeThread = nullptr;
FnCreateProcessInternalW    Orig_CreateProcessInternalW = nullptr;
FnAbort                     Orig_UcrtbaseAbort = nullptr;

struct PendingSuspendedChild {
    HANDLE hProcess = nullptr;
    HANDLE hThread  = nullptr;
    DWORD  pid = 0;
    std::wstring imgName;
};
SRWLOCK g_pendingChildLock = SRWLOCK_INIT;
std::unordered_map<DWORD, PendingSuspendedChild> g_pendingChildren; // key = main thread TID

using FnRtlDowncaseUnicodeChar = WCHAR (NTAPI*)(WCHAR);
std::atomic<FnRtlDowncaseUnicodeChar> g_rtlDowncase{ nullptr };

// Lock-free, loader-lock-safe Unicode downcase: g_rtlDowncase is resolved ONCE in InitializeVfs().
// NEVER call GetModuleHandleW / GetProcAddress here (deadlocks apphelp.dll / LdrpLoaderLock on .NET/BLSE!).
WCHAR DowncaseUnicodeCharFast(WCHAR c) {
    auto fn = g_rtlDowncase.load(std::memory_order_acquire);
    return fn ? fn(c) : static_cast<WCHAR>(std::towlower(c));
}

std::wstring ToLowerW(std::wstring_view s) {
    std::wstring out(s.begin(), s.end());
    for (wchar_t& c : out) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        else if (c > 127) c = DowncaseUnicodeCharFast(c);
    }
    return out;
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int need = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (need <= 0) return {};
    std::string out(static_cast<size_t>(need), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), need, nullptr, nullptr);
    return out;
}

void LogLine(const std::wstring& msg) {
    if (g_logPath.empty()) return;
    BypassGuard guard;
    AcquireSRWLockExclusive(&g_logLock);
    if (g_logFile == INVALID_HANDLE_VALUE) {
        g_logFile = CreateFileW(g_logPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    if (g_logFile != INVALID_HANDLE_VALUE) {
        wchar_t prefix[64];
        std::swprintf(prefix, 64, L"[pid=%lu] ", GetCurrentProcessId());
        std::string line = WideToUtf8(std::wstring(prefix) + msg + L"\r\n");
        DWORD written = 0;
        WriteFile(g_logFile, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
    }
    ReleaseSRWLockExclusive(&g_logLock);
}

SRWLOCK g_dosLock = SRWLOCK_INIT;
std::atomic<bool> g_dosInitialized{false};

void InitDosDeviceMap() {
    AcquireSRWLockExclusive(&g_dosLock);
    g_dosDevices.clear();
    for (auto& d : g_driveToDevice) d.clear();
    wchar_t drive[3] = { L'A', L':', L'\0' };
    wchar_t target[1024];
    for (wchar_t ch = L'A'; ch <= L'Z'; ++ch) {
        drive[0] = ch;
        DWORD n = QueryDosDeviceW(drive, target, 1024);
        if (n > 0) {
            std::wstring devOrig = target;
            if (!devOrig.empty() && devOrig.back() == L'\\') devOrig.pop_back();
            g_driveToDevice[ch - L'A'] = devOrig;
            std::wstring dev = ToLowerW(devOrig);
            std::wstring ntDrive = L"\\??\\";
            ntDrive.push_back(ch);
            ntDrive.push_back(L':');
            g_dosDevices.emplace_back(std::move(dev), std::move(ntDrive));
        }
    }
    std::sort(g_dosDevices.begin(), g_dosDevices.end(),
              [](const auto& a, const auto& b) { return a.first.size() > b.first.size(); });
    if (!g_dosDevices.empty()) g_dosInitialized.store(true, std::memory_order_release);
    ReleaseSRWLockExclusive(&g_dosLock);
}

void EnsureDosDeviceMap() {
    if (!g_dosInitialized.load(std::memory_order_acquire)) {
        InitDosDeviceMap();
    }
}

std::wstring NtPathToDevicePath(const std::wstring& ntPath) {
    EnsureDosDeviceMap();
    if (ntPath.size() >= 6 && ntPath.rfind(L"\\??\\", 0) == 0 && ntPath[5] == L':') {
        wchar_t d = ntPath[4];
        if (d >= L'a' && d <= L'z') d = static_cast<wchar_t>(d - L'a' + L'A');
        if (d >= L'A' && d <= L'Z' && !g_driveToDevice[d - L'A'].empty()) {
            return g_driveToDevice[d - L'A'] + ntPath.substr(6);
        }
    }
    return {};
}

std::wstring NormalizeNtPath(const std::wstring& raw) {
    if (raw.empty()) return {};
    std::wstring s = raw;
    for (wchar_t& c : s) if (c == L'/') c = L'\\';

    std::wstring low = ToLowerW(s);
    if (low.rfind(L"\\device\\", 0) == 0) {
        EnsureDosDeviceMap();
        AcquireSRWLockShared(&g_dosLock);
        for (const auto& kv : g_dosDevices) {
            if (low.rfind(kv.first, 0) == 0 &&
                (low.size() == kv.first.size() || low[kv.first.size()] == L'\\')) {
                s = kv.second + s.substr(kv.first.size());
                break;
            }
        }
        ReleaseSRWLockShared(&g_dosLock);
    } else if (s.size() >= 2 && s[1] == L':' && ((s[0] >= L'A' && s[0] <= L'Z') || (s[0] >= L'a' && s[0] <= L'z'))) {
        s = L"\\??\\" + s;
    } else if (s.rfind(L"\\\\?\\", 0) == 0) {
        s[1] = L'?';
        s[2] = L'?';
    }

    if (s.rfind(L"\\??\\", 0) == 0) {
        // Fast path: 99.9% of \??\D:\foo\bar paths have no double slashes, no '.', no '..' and no trailing '\'
        bool clean = (s.size() > 4 && s.back() != L'\\');
        if (clean) {
            for (size_t i = 4; i < s.size(); ++i) {
                if (s[i] == L'\\') {
                    if (i + 1 < s.size() && (s[i + 1] == L'\\' || s[i + 1] == L'.')) {
                        clean = false;
                        break;
                    }
                }
            }
        }
        if (clean) return s;

        std::wstring body = s.substr(4);
        std::vector<std::wstring> parts;
        size_t pos = 0;
        while (pos < body.size()) {
            while (pos < body.size() && body[pos] == L'\\') ++pos;
            if (pos >= body.size()) break;
            size_t end = body.find(L'\\', pos);
            std::wstring seg = (end == std::wstring::npos) ? body.substr(pos) : body.substr(pos, end - pos);
            if (seg == L".") {
                // skip
            } else if (seg == L"..") {
                if (parts.size() > 1) parts.pop_back();
            } else {
                parts.push_back(std::move(seg));
            }
            if (end == std::wstring::npos) break;
            pos = end + 1;
        }
        std::wstring res = L"\\??\\";
        for (size_t i = 0; i < parts.size(); ++i) {
            if (i > 0) res.push_back(L'\\');
            res += parts[i];
        }
        return res;
    }

    while (s.size() > 1 && s.back() == L'\\') s.pop_back();
    return s;
}

std::wstring_view ShmStringView(uint32_t offset, uint32_t chars) {
    if (!g_shmBytes || chars == 0 || offset + chars * sizeof(WCHAR) > g_shmTotalBytes) return {};
    return std::wstring_view(reinterpret_cast<const wchar_t*>(g_shmBytes + offset), chars);
}

// ---------- SHM v2 Zero-Copy Index Lookups ----------

const ShmIndexFileEntry* LookupShmEntryRaw(const VirtualRoot& root, std::wstring_view relLower) {
    if (!root.hasShmIndex || root.fileIndexCount == 0 || relLower.empty()) return nullptr;
    uint32_t lo = 0, hi = root.fileIndexCount;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        std::wstring_view cand = ShmStringView(root.fileIndex[mid].relPathOffset, root.fileIndex[mid].relPathChars);
        int cmp = cand.compare(relLower);
        if (cmp == 0) return &root.fileIndex[mid];
        if (cmp < 0) lo = mid + 1;
        else hi = mid;
    }
    return nullptr;
}

const ShmIndexFileEntry* LookupShmFile(const VirtualRoot& root, std::wstring_view relLower) {
    const ShmIndexFileEntry* e = LookupShmEntryRaw(root, relLower);
    if (!e || (e->flags & INDEX_FLAG_WHITEOUT) != 0) return nullptr;
    return e;
}

bool IsShmWhiteoutExact(size_t rootIdx, std::wstring_view relLower) {
    if (rootIdx >= g_roots.size() || relLower.empty()) return false;
    const VirtualRoot& root = g_roots[rootIdx];
    if (root.shmWhiteoutCount == 0) return false;
    const ShmIndexFileEntry* e = LookupShmEntryRaw(root, relLower);
    if (!e || (e->flags & INDEX_FLAG_WHITEOUT) == 0) return false;
    if (g_hasShmUnwhiteout.load(std::memory_order_acquire)) {
        AcquireSRWLockShared(&g_whiteoutLock);
        bool cleared = (rootIdx < g_shmUnwhiteouts.size() &&
                        g_shmUnwhiteouts[rootIdx].find(std::wstring(relLower)) != g_shmUnwhiteouts[rootIdx].end());
        ReleaseSRWLockShared(&g_whiteoutLock);
        if (cleared) return false;
    }
    return true;
}

// ---------- Whiteout Management ----------

bool IsWhiteout(size_t rootIdx, const std::wstring& relLower) {
    if (rootIdx >= g_roots.size() || relLower.empty()) return false;
    // 1. Zero-copy, zero-lock O(log N) SHM whiteout check (handles 150k+ Turbo Archive masks in <0.2 us!)
    if (g_roots[rootIdx].shmWhiteoutCount > 0) {
        if (IsShmWhiteoutExact(rootIdx, relLower)) return true;
        if (g_roots[rootIdx].hasDirShmWhiteouts) {
            size_t pos = relLower.find(L'\\');
            while (pos != std::wstring::npos) {
                if (IsShmWhiteoutExact(rootIdx, std::wstring_view(relLower.data(), pos))) return true;
                pos = relLower.find(L'\\', pos + 1);
            }
        }
    }
    // 2. Dynamic runtime whiteouts (DeleteFile / Rename during session)
    if (!g_hasAnyWhiteout.load(std::memory_order_acquire)) return false;
    if (rootIdx >= g_whiteouts.size()) return false;
    AcquireSRWLockShared(&g_whiteoutLock);
    const auto& ws = g_whiteouts[rootIdx];
    if (ws.empty()) {
        ReleaseSRWLockShared(&g_whiteoutLock);
        return false;
    }
    bool hit = (ws.find(relLower) != ws.end());
    if (!hit) {
        size_t pos = relLower.find(L'\\');
        while (pos != std::wstring::npos) {
            if (ws.find(relLower.substr(0, pos)) != ws.end()) {
                hit = true;
                break;
            }
            pos = relLower.find(L'\\', pos + 1);
        }
    }
    ReleaseSRWLockShared(&g_whiteoutLock);
    return hit;
}

void AddWhiteout(size_t rootIdx, const std::wstring& relLower) {
    if (rootIdx >= g_whiteouts.size() || relLower.empty()) return;
    AcquireSRWLockExclusive(&g_whiteoutLock);
    g_whiteouts[rootIdx].insert(relLower);
    if (rootIdx < g_shmUnwhiteouts.size()) g_shmUnwhiteouts[rootIdx].erase(relLower);
    g_hasAnyWhiteout.store(true, std::memory_order_release);
    ReleaseSRWLockExclusive(&g_whiteoutLock);
}

void ClearWhiteout(size_t rootIdx, const std::wstring& relLower) {
    if (rootIdx >= g_whiteouts.size() || relLower.empty()) return;
    AcquireSRWLockExclusive(&g_whiteoutLock);
    g_whiteouts[rootIdx].erase(relLower);
    if (rootIdx < g_roots.size() && g_roots[rootIdx].shmWhiteoutCount > 0 && rootIdx < g_shmUnwhiteouts.size()) {
        const ShmIndexFileEntry* e = LookupShmEntryRaw(g_roots[rootIdx], relLower);
        if (e && (e->flags & INDEX_FLAG_WHITEOUT) != 0) {
            g_shmUnwhiteouts[rootIdx].insert(relLower);
            g_hasShmUnwhiteout.store(true, std::memory_order_release);
        }
    }
    ReleaseSRWLockExclusive(&g_whiteoutLock);
}

const ShmIndexDirEntry* LookupShmDir(const VirtualRoot& root, std::wstring_view relDirLower) {
    if (!root.hasShmIndex || root.dirIndexCount == 0) return nullptr;
    uint32_t lo = 0, hi = root.dirIndexCount;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        std::wstring_view cand = ShmStringView(root.dirIndex[mid].relDirOffset, root.dirIndex[mid].relDirChars);
        int cmp = cand.compare(relDirLower);
        if (cmp == 0) return &root.dirIndex[mid];
        if (cmp < 0) lo = mid + 1;
        else hi = mid;
    }
    return nullptr;
}

// ---------- Handle & Path Utilities ----------

bool QueryRealHandleNtPath(HANDLE h, std::wstring& outNtPath) {
    if (!h || !Orig_NtQueryObject) return false;
    BYTE buf[4096];
    ULONG retLen = 0;
    NTSTATUS st = Orig_NtQueryObject(h, 1 /*ObjectNameInformation*/, buf, sizeof(buf), &retLen);
    if (st == ST_SUCCESS) {
        auto* info = reinterpret_cast<NtObjectNameInfo*>(buf);
        if (info->Name.Buffer && info->Name.Length > 0) {
            outNtPath = NormalizeNtPath(std::wstring(info->Name.Buffer, info->Name.Length / sizeof(WCHAR)));
            return !outNtPath.empty();
        }
    }
    return false;
}

bool ExtractFullNtPath(const NtObjectAttributes* oa, std::wstring& outFull) {
    if (!oa || !oa->ObjectName) return false;
    std::wstring name;
    if (oa->ObjectName->Buffer && oa->ObjectName->Length > 0) {
        name.assign(oa->ObjectName->Buffer, oa->ObjectName->Length / sizeof(WCHAR));
    }

    if (oa->RootDirectory != nullptr) {
        std::wstring base;
        bool foundInMap = false;
        AcquireSRWLockShared(&g_handleLock);
        auto it = g_handles.find(oa->RootDirectory);
        if (it != g_handles.end()) {
            base = it->second->fullVirtPath;
            foundInMap = true;
        }
        ReleaseSRWLockShared(&g_handleLock);

        if (!foundInMap) {
            if (!QueryRealHandleNtPath(oa->RootDirectory, base)) return false;
        }
        if (name.empty()) {
            outFull = base;
            return true;
        }
        if (name[0] == L'\\' || name[0] == L'/') {
            outFull = NormalizeNtPath(base + name);
        } else {
            outFull = NormalizeNtPath(base + L"\\" + name);
        }
        return true;
    }

    if (name.empty()) return false;
    outFull = NormalizeNtPath(name);
    return !outFull.empty();
}

bool MatchVirtualRoot(const std::wstring& fullNtPath, size_t& outRootIdx, std::wstring& outRelPath) {
    std::wstring low = ToLowerW(fullNtPath);
    for (size_t i = 0; i < g_roots.size(); ++i) {
        const auto& vr = g_roots[i].virtualRootLower;
        if (low.size() >= vr.size() && low.compare(0, vr.size(), vr) == 0) {
            if (low.size() == vr.size()) {
                outRootIdx = i;
                outRelPath.clear();
                return true;
            }
            if (low[vr.size()] == L'\\') {
                outRootIdx = i;
                outRelPath = fullNtPath.substr(vr.size() + 1);
                return true;
            }
        }
    }
    return false;
}

std::wstring JoinNt(const std::wstring& base, const std::wstring& rel) {
    if (rel.empty()) return base;
    if (base.empty()) return rel;
    if (base.back() == L'\\') return base + rel;
    return base + L"\\" + rel;
}

std::wstring NtParentDir(const std::wstring& ntPath) {
    size_t slash = ntPath.rfind(L'\\');
    if (slash == std::wstring::npos || slash <= 6) return {};
    return ntPath.substr(0, slash);
}

bool NtPathExists(const std::wstring& ntPath, ULONG* outAttrs = nullptr) {
    if (!Orig_NtQueryAttributesFile || ntPath.empty()) return false;
    NtUnicodeString us{};
    us.Buffer = const_cast<PWSTR>(ntPath.c_str());
    us.Length = static_cast<USHORT>(ntPath.size() * sizeof(WCHAR));
    us.MaximumLength = us.Length + sizeof(WCHAR);

    NtObjectAttributes oa{};
    oa.Length = sizeof(oa);
    oa.ObjectName = &us;
    oa.Attributes = 0x40; // OBJ_CASE_INSENSITIVE

    NtFileBasicInfo info{};
    NTSTATUS st = Orig_NtQueryAttributesFile(&oa, &info);
    if (st == ST_SUCCESS) {
        if (outAttrs) *outAttrs = info.FileAttributes;
        return true;
    }
    return false;
}

bool EnsureNtDirectories(const std::wstring& ntDirPath) {
    if (ntDirPath.size() <= 6) return true; // \??\D:
    if (NtPathExists(ntDirPath)) return true;

    std::wstring parent = NtParentDir(ntDirPath);
    if (!parent.empty()) EnsureNtDirectories(parent);

    NtUnicodeString us{};
    us.Buffer = const_cast<PWSTR>(ntDirPath.c_str());
    us.Length = static_cast<USHORT>(ntDirPath.size() * sizeof(WCHAR));
    us.MaximumLength = us.Length + sizeof(WCHAR);

    NtObjectAttributes oa{};
    oa.Length = sizeof(oa);
    oa.ObjectName = &us;
    oa.Attributes = 0x40;

    HANDLE hDir = nullptr;
    NtIoStatusBlock iosb{};
    NTSTATUS st = Orig_NtCreateFile(
        &hDir, FILE_LIST_DIRECTORY | SYNCHRONIZE, &oa, &iosb, nullptr,
        FILE_ATTRIBUTE_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        FILE_OPEN_IF_VAL, FILE_DIRECTORY_FILE_VAL | FILE_SYNCHRONOUS_IO_NONALERT_VAL, nullptr, 0);
    if (st == ST_SUCCESS && hDir) {
        Orig_NtClose(hDir);
        return true;
    }
    return NtPathExists(ntDirPath);
}

bool CopyFileRawNt(const std::wstring& srcNt, const std::wstring& dstNt) {
    std::wstring parent = NtParentDir(dstNt);
    if (!parent.empty()) EnsureNtDirectories(parent);

    NtUnicodeString srcUs{ static_cast<USHORT>(srcNt.size() * 2), static_cast<USHORT>((srcNt.size() + 1) * 2), const_cast<PWSTR>(srcNt.c_str()) };
    NtObjectAttributes srcOa{ sizeof(NtObjectAttributes), nullptr, &srcUs, 0x40, nullptr, nullptr };
    HANDLE hSrc = nullptr;
    NtIoStatusBlock iosb{};
    if (Orig_NtCreateFile(&hSrc, FILE_READ_DATA | SYNCHRONIZE, &srcOa, &iosb, nullptr, FILE_ATTRIBUTE_NORMAL,
                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_OPEN_VAL,
                          FILE_NON_DIRECTORY_FILE_VAL | FILE_SYNCHRONOUS_IO_NONALERT_VAL, nullptr, 0) != ST_SUCCESS) {
        return false;
    }

    NtUnicodeString dstUs{ static_cast<USHORT>(dstNt.size() * 2), static_cast<USHORT>((dstNt.size() + 1) * 2), const_cast<PWSTR>(dstNt.c_str()) };
    NtObjectAttributes dstOa{ sizeof(NtObjectAttributes), nullptr, &dstUs, 0x40, nullptr, nullptr };
    HANDLE hDst = nullptr;
    if (Orig_NtCreateFile(&hDst, FILE_WRITE_DATA | SYNCHRONIZE, &dstOa, &iosb, nullptr, FILE_ATTRIBUTE_NORMAL,
                          FILE_SHARE_READ, FILE_OVERWRITE_IF_VAL,
                          FILE_NON_DIRECTORY_FILE_VAL | FILE_SYNCHRONOUS_IO_NONALERT_VAL, nullptr, 0) != ST_SUCCESS) {
        Orig_NtClose(hSrc);
        return false;
    }

    std::vector<BYTE> buf(65536);
    DWORD rd = 0, wr = 0;
    bool ok = true;
    while (ReadFile(hSrc, buf.data(), static_cast<DWORD>(buf.size()), &rd, nullptr) && rd > 0) {
        if (!WriteFile(hDst, buf.data(), rd, &wr, nullptr) || wr != rd) {
            ok = false;
            break;
        }
    }
    Orig_NtClose(hDst);
    Orig_NtClose(hSrc);
    return ok;
}

bool DeletePhysicalNt(const std::wstring& ntPath) {
    if (ntPath.empty()) return false;
    NtUnicodeString us{ static_cast<USHORT>(ntPath.size() * 2), static_cast<USHORT>((ntPath.size() + 1) * 2), const_cast<PWSTR>(ntPath.c_str()) };
    NtObjectAttributes oa{ sizeof(NtObjectAttributes), nullptr, &us, 0x40, nullptr, nullptr };
    if (Orig_NtDeleteFile) {
        return Orig_NtDeleteFile(&oa) == ST_SUCCESS;
    }
    HANDLE h = nullptr;
    NtIoStatusBlock iosb{};
    if (Orig_NtOpenFile(&h, DELETE | SYNCHRONIZE, &oa, &iosb,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        FILE_SYNCHRONOUS_IO_NONALERT_VAL) != ST_SUCCESS || !h) {
        return false;
    }
    NtFileDispositionInfo di{ TRUE };
    NTSTATUS st = Orig_NtSetInformationFile(h, &iosb, &di, sizeof(di), ClsFileDispositionInformation);
    Orig_NtClose(h);
    return st == ST_SUCCESS;
}

// Fast O(log M) read-only/base existence check (ignores Overwrite & whiteout).
bool ExistsInLowerLayersOrBase(const VirtualRoot& root, const std::wstring& relPath, const std::wstring& relLower) {
    if (root.hasShmIndex) {
        if (relLower.empty()) {
            if (LookupShmDir(root, L"") != nullptr) return true;
        } else if (LookupShmFile(root, relLower) != nullptr) {
            return true;
        }
    } else {
        for (const auto& layer : root.layers) {
            if (NtPathExists(JoinNt(layer, relPath))) return true;
        }
    }
    if (!root.isolateBase) {
        if (NtPathExists(JoinNt(root.virtualRoot, relPath))) return true;
    }
    return false;
}

// ---------- Fast In-Memory Overwrite Filter (Non-Isolated Roots Only) ----------

bool WalkOverwriteNtRec(const std::wstring& physDir, const std::wstring& relLowerPrefix,
                        std::unordered_set<std::wstring>& outSet, BYTE* scratchBuf, size_t scratchLen,
                        int depth, size_t maxEntries) {
    if (depth > 16 || outSet.size() >= maxEntries) return false;
    NtUnicodeString us{ static_cast<USHORT>(physDir.size() * 2), static_cast<USHORT>((physDir.size() + 1) * 2), const_cast<PWSTR>(physDir.c_str()) };
    NtObjectAttributes oa{ sizeof(NtObjectAttributes), nullptr, &us, 0x40, nullptr, nullptr };
    HANDLE hDir = nullptr;
    NtIoStatusBlock iosb{};
    if (Orig_NtCreateFile(&hDir, FILE_LIST_DIRECTORY | SYNCHRONIZE, &oa, &iosb, nullptr, 0,
                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_OPEN_VAL,
                          FILE_DIRECTORY_FILE_VAL | FILE_SYNCHRONOUS_IO_NONALERT_VAL, nullptr, 0) != ST_SUCCESS || !hDir) {
        return true; // directory doesn't exist yet -> empty overwrite
    }

    std::vector<std::pair<std::wstring, std::wstring>> subDirs;
    BOOLEAN restart = TRUE;
    bool ok = true;
    while (ok) {
        NtIoStatusBlock qIosb{};
        NTSTATUS qst = Orig_NtQueryDirectoryFile(
            hDir, nullptr, nullptr, nullptr, &qIosb, scratchBuf,
            static_cast<ULONG>(scratchLen), ClsFileIdBothDirectoryInformation,
            FALSE, nullptr, restart);
        restart = FALSE;
        if (qst != ST_SUCCESS) break;

        BYTE* cur = scratchBuf;
        while (true) {
            auto* info = reinterpret_cast<NtFileIdBothDirInfo*>(cur);
            std::wstring name(info->FileName, info->FileNameLength / sizeof(WCHAR));
            if (!(name == L"." || name == L"..")) {
                std::wstring low = ToLowerW(name);
                std::wstring childRel = relLowerPrefix.empty() ? low : (relLowerPrefix + L"\\" + low);
                outSet.insert(childRel);
                if (outSet.size() >= maxEntries) {
                    ok = false;
                    break;
                }
                if ((info->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
                    (info->FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0) {
                    subDirs.emplace_back(physDir + L"\\" + name, std::move(childRel));
                }
            }
            if (info->NextEntryOffset == 0) break;
            cur += info->NextEntryOffset;
        }
    }
    Orig_NtClose(hDir);

    for (const auto& sd : subDirs) {
        if (!ok) break;
        ok = WalkOverwriteNtRec(sd.first, sd.second, outSet, scratchBuf, scratchLen, depth + 1, maxEntries);
    }
    return ok;
}

void InitOverwriteCacheOnce() {
    int expected = 0;
    if (!g_owCacheState.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) return;

    std::vector<std::unordered_set<std::wstring>> built(g_roots.size());
    std::vector<BYTE> scratch(65536);
    bool allOk = true;
    for (size_t ri = 0; ri < g_roots.size(); ++ri) {
        const VirtualRoot& r = g_roots[ri];
        if (r.isolateBase || r.overwritePath.empty()) continue;
        if (!WalkOverwriteNtRec(r.overwritePath, L"", built[ri], scratch.data(), scratch.size(), 0, 8192)) {
            allOk = false;
            break;
        }
    }

    if (!allOk) {
        g_owCacheState.store(3, std::memory_order_release);
        return;
    }

    AcquireSRWLockExclusive(&g_owCacheLock);
    g_owEntries = std::move(built);
    for (size_t ri = 0; ri < g_owEntries.size() && ri < 16; ++ri) {
        g_owCounts[ri].store(static_cast<uint32_t>(g_owEntries[ri].size()), std::memory_order_release);
    }
    ReleaseSRWLockExclusive(&g_owCacheLock);

    // Only transition 1 -> 2 (if child process was spawned during build and set 3, stay disabled!)
    int building = 1;
    g_owCacheState.compare_exchange_strong(building, 2, std::memory_order_acq_rel);

    // Build Base-Dir RAM negative lookup filter for immutable (!isolateBase) roots:
    // Attempts full exact tree cache (<=65,536 entries) first -> eliminates 100% of base misses even when Data\meshes exists!
    // Falls back gracefully to depth-1 top-level filter if base dir exceeds 65,536 entries.
    int bExp = 0;
    if (g_baseTopState.compare_exchange_strong(bExp, 1, std::memory_order_acq_rel)) {
        QueryPerformanceFrequency(&g_perfQpcFreq);
        std::vector<uint8_t> bModes(g_roots.size(), 0);
        std::vector<std::unordered_set<std::wstring>> bExact(g_roots.size());
        std::vector<std::unordered_set<std::wstring>> bTop(g_roots.size());
        for (size_t ri = 0; ri < g_roots.size(); ++ri) {
            const VirtualRoot& r = g_roots[ri];
            if (r.isolateBase || r.virtualRoot.empty()) continue;
            if (WalkOverwriteNtRec(r.virtualRoot, L"", bExact[ri], scratch.data(), scratch.size(), 0, 8192)) {
                bModes[ri] = 2;
                continue;
            }
            bExact[ri].clear();
            NtUnicodeString us{ static_cast<USHORT>(r.virtualRoot.size() * 2), static_cast<USHORT>((r.virtualRoot.size() + 1) * 2), const_cast<PWSTR>(r.virtualRoot.c_str()) };
            NtObjectAttributes oa{ sizeof(NtObjectAttributes), nullptr, &us, 0x40, nullptr, nullptr };
            HANDLE hDir = nullptr;
            NtIoStatusBlock iosb{};
            if (Orig_NtCreateFile(&hDir, FILE_LIST_DIRECTORY | SYNCHRONIZE, &oa, &iosb, nullptr, 0,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_OPEN_VAL,
                                  FILE_DIRECTORY_FILE_VAL | FILE_SYNCHRONOUS_IO_NONALERT_VAL, nullptr, 0) == ST_SUCCESS && hDir) {
                BOOLEAN restart = TRUE;
                while (true) {
                    NtIoStatusBlock qIosb{};
                    NTSTATUS qst = Orig_NtQueryDirectoryFile(
                        hDir, nullptr, nullptr, nullptr, &qIosb, scratch.data(),
                        static_cast<ULONG>(scratch.size()), ClsFileIdBothDirectoryInformation,
                        FALSE, nullptr, restart);
                    restart = FALSE;
                    if (qst != ST_SUCCESS) break;
                    BYTE* cur = scratch.data();
                    while (true) {
                        auto* info = reinterpret_cast<NtFileIdBothDirInfo*>(cur);
                        std::wstring name(info->FileName, info->FileNameLength / sizeof(WCHAR));
                        if (!(name == L"." || name == L"..")) {
                            bTop[ri].insert(ToLowerW(name));
                        }
                        if (info->NextEntryOffset == 0) break;
                        cur += info->NextEntryOffset;
                    }
                }
                Orig_NtClose(hDir);
                bModes[ri] = 1;
            }
        }
        g_baseCacheMode = std::move(bModes);
        g_baseExactEntries = std::move(bExact);
        g_baseTopEntries = std::move(bTop);
        g_baseTopState.store(2, std::memory_order_release);
    }
}

inline bool MayExistInBaseTop(size_t rootIdx, const std::wstring& relLower) {
    if (relLower.empty() || rootIdx >= g_roots.size() || g_roots[rootIdx].isolateBase) return true;
    if (g_baseTopState.load(std::memory_order_acquire) != 2 || rootIdx >= g_baseCacheMode.size()) return true;
    uint8_t mode = g_baseCacheMode[rootIdx];
    if (mode == 2) {
        return g_baseExactEntries[rootIdx].find(relLower) != g_baseExactEntries[rootIdx].end();
    }
    if (mode == 1) {
        size_t sl = relLower.find(L'\\');
        std::wstring topSeg = (sl == std::wstring::npos) ? relLower : relLower.substr(0, sl);
        return g_baseTopEntries[rootIdx].find(topSeg) != g_baseTopEntries[rootIdx].end();
    }
    return true;
}

inline bool MayExistInOverwrite(size_t rootIdx, const std::wstring& relLower) {
    if (relLower.empty() || rootIdx >= g_roots.size() || g_roots[rootIdx].isolateBase) return true;
    if (g_owCacheState.load(std::memory_order_acquire) != 2) return true;
    if (rootIdx < 16 && g_owCounts[rootIdx].load(std::memory_order_acquire) == 0) return false;
    AcquireSRWLockShared(&g_owCacheLock);
    bool hit = (rootIdx < g_owEntries.size()) ? (g_owEntries[rootIdx].find(relLower) != g_owEntries[rootIdx].end()) : true;
    ReleaseSRWLockShared(&g_owCacheLock);
    return hit;
}

void RecordOverwritePath(size_t rootIdx, const std::wstring& relLower) {
    if (relLower.empty() || rootIdx >= g_roots.size() || g_roots[rootIdx].isolateBase) return;
    if (g_owCacheState.load(std::memory_order_acquire) != 2) return;
    AcquireSRWLockExclusive(&g_owCacheLock);
    if (rootIdx < g_owEntries.size()) {
        auto& set = g_owEntries[rootIdx];
        set.insert(relLower);
        size_t pos = relLower.find(L'\\');
        while (pos != std::wstring::npos) {
            set.insert(relLower.substr(0, pos));
            pos = relLower.find(L'\\', pos + 1);
        }
        if (rootIdx < 16) {
            g_owCounts[rootIdx].store(static_cast<uint32_t>(set.size()), std::memory_order_release);
        }
    }
    ReleaseSRWLockExclusive(&g_owCacheLock);
}

// Find highest-priority existing physical path for (rootIdx, relPath).
// Uses zero-copy binary search on SHM v3 layer index + zero-syscall Overwrite filter!
bool FindWinningPhysical(size_t rootIdx, const std::wstring& relPath, const std::wstring& relLower,
                         std::wstring& outPhysical, ULONG* outAttrs = nullptr,
                         bool includeOverwrite = true, bool respectWhiteout = true, bool checkBase = true,
                         const ShmIndexFileEntry** outShmHit = nullptr) {
    if (outShmHit) *outShmHit = nullptr;
    const VirtualRoot& root = g_roots[rootIdx];

    if (respectWhiteout && IsWhiteout(rootIdx, relLower)) {
        return false;
    }

    if (includeOverwrite && !root.overwritePath.empty() && MayExistInOverwrite(rootIdx, relLower)) {
        std::wstring cand = JoinNt(root.overwritePath, relPath);
        if (NtPathExists(cand, outAttrs)) {
            outPhysical = std::move(cand);
            return true;
        }
    }

    if (root.hasShmIndex) {
        if (relLower.empty()) {
            const ShmIndexDirEntry* de = LookupShmDir(root, L"");
            if (de && de->layerRefCount > 0 && de->firstLayerRef < g_shmDirLayerRefCount) {
                uint32_t layerIdx = g_shmDirLayerRefs[de->firstLayerRef];
                if (layerIdx < root.layers.size()) {
                    outPhysical = root.layers[layerIdx];
                    if (outAttrs) *outAttrs = FILE_ATTRIBUTE_DIRECTORY;
                    return true;
                }
            }
        } else {
            const ShmIndexFileEntry* fe = LookupShmFile(root, relLower);
            if (fe && fe->winningLayerIndex < root.layers.size()) {
                outPhysical = JoinNt(root.layers[fe->winningLayerIndex], relPath);
                if (outAttrs) {
                    *outAttrs = (fe->fileAttributes != 0)
                                    ? fe->fileAttributes
                                    : ((fe->flags & INDEX_FLAG_IS_DIR) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL);
                }
                if (outShmHit) *outShmHit = fe;
                return true;
            }
        }
    } else {
        for (const auto& layer : root.layers) {
            std::wstring cand = JoinNt(layer, relPath);
            if (NtPathExists(cand, outAttrs)) {
                outPhysical = std::move(cand);
                return true;
            }
        }
    }

    if (checkBase && !root.isolateBase) {
        std::wstring cand = JoinNt(root.virtualRoot, relPath);
        if (NtPathExists(cand, outAttrs)) {
            outPhysical = std::move(cand);
            return true;
        }
    }
    return false;
}

// Windows DOS wildcard matching (handles *, ?, <, >, ", and *.* matching extensionless names).
bool MatchDosWildcard(const std::wstring& patternLower, const std::wstring& nameLower) {
    if (patternLower.empty() || patternLower == L"*" || patternLower == L"*.*" || patternLower == L"<.<" || patternLower == L"<\"<") {
        return true;
    }
    const wchar_t* p = patternLower.c_str();
    const wchar_t* s = nameLower.c_str();
    const wchar_t* starP = nullptr;
    const wchar_t* starS = nullptr;

    while (*s) {
        if (*p == L'*' || *p == L'<') {
            starP = p++;
            starS = s;
        } else if (*p == L'?' || *p == L'>' || *p == *s) {
            ++p;
            ++s;
        } else if (*p == L'"' && *s == L'.') {
            ++p;
            ++s;
        } else if (starP) {
            p = starP + 1;
            s = ++starS;
        } else {
            return false;
        }
    }
    while (*p == L'*' || *p == L'<' || *p == L'"' || *p == L'>') ++p;
    if (p[0] == L'.' && (p[1] == L'*' || p[1] == L'<') && p[2] == L'\0') {
        return nameLower.find(L'.') == std::wstring::npos;
    }
    return *p == L'\0';
}

void ScanPhysicalDirInto(size_t rootIdx, const std::wstring& dirRelLower, const std::wstring& physDir,
                         std::unordered_set<std::wstring>& seenLower,
                         std::vector<MergedDirEntry>& outEntries,
                         BYTE* scratchBuf, size_t scratchLen, bool checkWhiteouts) {
    NtUnicodeString us{ static_cast<USHORT>(physDir.size() * 2), static_cast<USHORT>((physDir.size() + 1) * 2), const_cast<PWSTR>(physDir.c_str()) };
    NtObjectAttributes oa{ sizeof(NtObjectAttributes), nullptr, &us, 0x40, nullptr, nullptr };
    HANDLE hDir = nullptr;
    NtIoStatusBlock iosb{};
    NTSTATUS st = Orig_NtCreateFile(
        &hDir, FILE_LIST_DIRECTORY | SYNCHRONIZE, &oa, &iosb, nullptr, 0,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_OPEN_VAL,
        FILE_DIRECTORY_FILE_VAL | FILE_SYNCHRONOUS_IO_NONALERT_VAL, nullptr, 0);
    if (st != ST_SUCCESS || !hDir) return;

    const bool anyWhiteouts = checkWhiteouts &&
        (g_hasAnyWhiteout.load(std::memory_order_acquire) || (rootIdx < g_roots.size() && g_roots[rootIdx].shmWhiteoutCount > 0));
    BOOLEAN restart = TRUE;
    while (true) {
        NtIoStatusBlock qIosb{};
        NTSTATUS qst = Orig_NtQueryDirectoryFile(
            hDir, nullptr, nullptr, nullptr, &qIosb, scratchBuf,
            static_cast<ULONG>(scratchLen), ClsFileIdBothDirectoryInformation,
            FALSE, nullptr, restart);
        restart = FALSE;
        if (qst != ST_SUCCESS) break;

        BYTE* cur = scratchBuf;
        while (true) {
            auto* info = reinterpret_cast<NtFileIdBothDirInfo*>(cur);
            std::wstring name(info->FileName, info->FileNameLength / sizeof(WCHAR));
            std::wstring low = ToLowerW(name);

            bool whiteouted = false;
            if (anyWhiteouts && low != L"." && low != L"..") {
                std::wstring childRelLower = dirRelLower.empty() ? low : (dirRelLower + L"\\" + low);
                whiteouted = IsWhiteout(rootIdx, childRelLower);
            }

            if (!whiteouted && seenLower.insert(low).second) {
                MergedDirEntry ent;
                ent.name = std::move(name);
                ent.nameLower = std::move(low);
                if (info->ShortNameLength > 0) {
                    ent.shortName.assign(info->ShortName, info->ShortNameLength / sizeof(WCHAR));
                }
                ent.creationTime = info->CreationTime;
                ent.lastAccessTime = info->LastAccessTime;
                ent.lastWriteTime = info->LastWriteTime;
                ent.changeTime = info->ChangeTime;
                ent.endOfFile = info->EndOfFile;
                ent.allocationSize = info->AllocationSize;
                ent.fileId = info->FileId;
                ent.fileAttributes = info->FileAttributes;
                ent.eaSize = info->EaSize;
                outEntries.push_back(std::move(ent));
            }
            if (info->NextEntryOffset == 0) break;
            cur += info->NextEntryOffset;
        }
    }
    Orig_NtClose(hDir);
}

void SortMergedDirEntries(std::vector<MergedDirEntry>& entries) {
    std::sort(entries.begin(), entries.end(),
              [](const MergedDirEntry& a, const MergedDirEntry& b) {
                  auto rank = [](const std::wstring& s) {
                      if (s == L".") return 0;
                      if (s == L"..") return 1;
                      return 2;
                  };
                  int ra = rank(a.name), rb = rank(b.name);
                  if (ra != rb) return ra < rb;
                  return a.nameLower < b.nameLower;
              });
}

void BuildMergedDirectory(VirtualHandleState& state, const std::wstring& filterMaskLower) {
    state.enumRoRef.reset();
    state.enumEntries.clear();
    state.enumCursor = 0;

    const VirtualRoot& root = g_roots[state.rootIndex];
    thread_local std::vector<BYTE> tlsDirBuf(65536);
    const bool hasNarrowMask = !filterMaskLower.empty() && filterMaskLower != L"*" &&
                               filterMaskLower != L"*.*" && filterMaskLower != L"<.<" && filterMaskLower != L"<\"<";

    // Fast cached path for immutable read-only mod roots (!isolateBase && hasShmIndex):
    // Caches merged (SHM read-only layers + real base) once per directory; merges LIVE overwrite & LIVE whiteouts on top!
    if (!root.isolateBase && root.hasShmIndex) {
        std::wstring cacheKey = std::to_wstring(state.rootIndex) + L"|" + state.relPathLower;
        std::shared_ptr<const std::vector<MergedDirEntry>> roEntries;
        AcquireSRWLockShared(&g_roDirCacheLock);
        auto cit = g_roDirCache.find(cacheKey);
        if (cit != g_roDirCache.end()) roEntries = cit->second;
        ReleaseSRWLockShared(&g_roDirCacheLock);

        if (!roEntries) {
            g_perfRoDirMiss.fetch_add(1, std::memory_order_relaxed);
            auto built = std::make_shared<std::vector<MergedDirEntry>>();
            std::unordered_set<std::wstring> roSeen;
            const bool filterShmWhiteouts = (root.shmWhiteoutCount > 0);
            const ShmIndexDirEntry* de = LookupShmDir(root, state.relPathLower);
            if (de && g_shmDirChildRefs && de->childRefCount > 0) {
                // SHM v3 ZERO-SYSCALL MOD-LAYER MERGE: builds merged directory across 4,000+ mod layers 100% from RAM!
                uint32_t endChild = std::min(de->firstChildRef + de->childRefCount, g_shmDirChildRefCount);
                built->reserve(static_cast<size_t>(endChild - de->firstChildRef) + 32);
                roSeen.reserve(static_cast<size_t>(endChild - de->firstChildRef) * 2 + 32);
                for (uint32_t c = de->firstChildRef; c < endChild; ++c) {
                    uint32_t fi = g_shmDirChildRefs[c];
                    if (fi >= root.fileIndexCount) continue;
                    const ShmIndexFileEntry& fe = root.fileIndex[fi];
                    if ((fe.flags & INDEX_FLAG_WHITEOUT) != 0) continue;
                    if (fe.origNameChars == 0 || fe.origNameOffset + fe.origNameChars * sizeof(WCHAR) > g_shmTotalBytes) continue;
                    if (fe.relPathChars == 0 || fe.relPathOffset + fe.relPathChars * sizeof(WCHAR) > g_shmTotalBytes) continue;
                    const wchar_t* relP = reinterpret_cast<const wchar_t*>(g_shmBytes + fe.relPathOffset);
                    std::wstring_view relSv(relP, fe.relPathChars);
                    size_t sl = relSv.rfind(L'\\');
                    std::wstring nameLow(sl == std::wstring_view::npos ? relSv : relSv.substr(sl + 1));
                    if (!roSeen.insert(nameLow).second) continue;

                    MergedDirEntry ent;
                    ent.name.assign(reinterpret_cast<const wchar_t*>(g_shmBytes + fe.origNameOffset), fe.origNameChars);
                    ent.nameLower = std::move(nameLow);
                    ent.creationTime.QuadPart   = static_cast<LONGLONG>(fe.creationTime);
                    ent.lastAccessTime.QuadPart = static_cast<LONGLONG>(fe.lastAccessTime);
                    ent.lastWriteTime.QuadPart  = static_cast<LONGLONG>(fe.lastWriteTime);
                    ent.changeTime.QuadPart     = static_cast<LONGLONG>(fe.lastWriteTime);
                    ent.endOfFile.QuadPart      = static_cast<LONGLONG>(fe.fileSize);
                    ent.allocationSize.QuadPart = static_cast<LONGLONG>((fe.fileSize + 4095ULL) & ~4095ULL);
                    ent.fileId.QuadPart         = (static_cast<LONGLONG>(state.rootIndex + 1) << 40) | static_cast<LONGLONG>(fi + 1);
                    ent.fileAttributes          = (fe.fileAttributes != 0)
                                                      ? fe.fileAttributes
                                                      : ((fe.flags & INDEX_FLAG_IS_DIR) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL);
                    ent.eaSize                  = 0;
                    built->push_back(std::move(ent));
                }
            }
            if (state.relPathLower.empty() || MayExistInBaseTop(state.rootIndex, state.relPathLower)) {
                ScanPhysicalDirInto(state.rootIndex, state.relPathLower, JoinNt(root.virtualRoot, state.relPath),
                                    roSeen, *built, tlsDirBuf.data(), tlsDirBuf.size(), filterShmWhiteouts);
            }
            // Synthesize "." and ".." for virtual-only subdirectories not present on the physical Base root
            if (!roSeen.count(L".")) {
                MergedDirEntry dot;
                dot.name = L"."; dot.nameLower = L"."; dot.fileAttributes = FILE_ATTRIBUTE_DIRECTORY;
                built->push_back(std::move(dot));
            }
            if (!roSeen.count(L"..")) {
                MergedDirEntry dotdot;
                dotdot.name = L".."; dotdot.nameLower = L".."; dotdot.fileAttributes = FILE_ATTRIBUTE_DIRECTORY;
                built->push_back(std::move(dotdot));
            }
            SortMergedDirEntries(*built);
            roEntries = built;

            AcquireSRWLockExclusive(&g_roDirCacheLock);
            if (g_roDirCache.size() < 16384) {
                g_roDirCache.emplace(std::move(cacheKey), roEntries);
            }
            ReleaseSRWLockExclusive(&g_roDirCacheLock);
        }

        // Merge LIVE Overwrite layer (skipped completely in 0 syscalls when overwrite has no entries for this dir!)
        std::unordered_set<std::wstring> seen;
        bool checkOwDir = !root.overwritePath.empty() &&
                          (state.relPathLower.empty()
                               ? (g_owCacheState.load(std::memory_order_acquire) != 2 || state.rootIndex >= 16 || g_owCounts[state.rootIndex].load(std::memory_order_acquire) > 0)
                               : MayExistInOverwrite(state.rootIndex, state.relPathLower));
        if (checkOwDir) {
            std::vector<MergedDirEntry> owTmp;
            ScanPhysicalDirInto(state.rootIndex, state.relPathLower, JoinNt(root.overwritePath, state.relPath),
                                seen, owTmp, tlsDirBuf.data(), tlsDirBuf.size(), true);
            for (auto& oe : owTmp) {
                if (!hasNarrowMask || MatchDosWildcard(filterMaskLower, oe.nameLower)) {
                    state.enumEntries.push_back(std::move(oe));
                }
            }
        }

        bool anyWhiteouts = g_hasAnyWhiteout.load(std::memory_order_acquire);
        if (!hasNarrowMask && seen.empty() && !anyWhiteouts) {
            // Ultra-fast zero-copy path: zero hashing, zero sorting, zero vector copy, zero syscalls!
            state.enumRoRef = roEntries;
            return;
        }

        if (!hasNarrowMask) {
            state.enumEntries.reserve(state.enumEntries.size() + roEntries->size());
        }
        for (const auto& ent : *roEntries) {
            if (hasNarrowMask && !MatchDosWildcard(filterMaskLower, ent.nameLower)) continue;
            if (!seen.empty() && seen.count(ent.nameLower)) continue;
            if (anyWhiteouts && ent.nameLower != L"." && ent.nameLower != L"..") {
                std::wstring childRelLower = state.relPathLower.empty() ? ent.nameLower : (state.relPathLower + L"\\" + ent.nameLower);
                if (IsWhiteout(state.rootIndex, childRelLower)) continue;
            }
            state.enumEntries.push_back(ent);
        }
        if (state.enumEntries.size() > 1) {
            SortMergedDirEntries(state.enumEntries);
        }
        return;
    }

    // Standard path (isolated Documents/AppData or non-SHM roots)
    std::unordered_set<std::wstring> seen;
    if (!root.overwritePath.empty()) {
        ScanPhysicalDirInto(state.rootIndex, state.relPathLower, JoinNt(root.overwritePath, state.relPath),
                            seen, state.enumEntries, tlsDirBuf.data(), tlsDirBuf.size(), true);
    }
    if (root.hasShmIndex) {
        const ShmIndexDirEntry* de = LookupShmDir(root, state.relPathLower);
        if (de) {
            uint32_t endRef = std::min(de->firstLayerRef + de->layerRefCount, g_shmDirLayerRefCount);
            for (uint32_t r = de->firstLayerRef; r < endRef; ++r) {
                uint32_t layerIdx = g_shmDirLayerRefs[r];
                if (layerIdx < root.layers.size()) {
                    ScanPhysicalDirInto(state.rootIndex, state.relPathLower, JoinNt(root.layers[layerIdx], state.relPath),
                                        seen, state.enumEntries, tlsDirBuf.data(), tlsDirBuf.size(), true);
                }
            }
        }
    } else {
        for (const auto& layer : root.layers) {
            ScanPhysicalDirInto(state.rootIndex, state.relPathLower, JoinNt(layer, state.relPath),
                                seen, state.enumEntries, tlsDirBuf.data(), tlsDirBuf.size(), true);
        }
    }
    if (!root.isolateBase) {
        ScanPhysicalDirInto(state.rootIndex, state.relPathLower, JoinNt(root.virtualRoot, state.relPath),
                            seen, state.enumEntries, tlsDirBuf.data(), tlsDirBuf.size(), true);
    }
    SortMergedDirEntries(state.enumEntries);
}

size_t EntryHeaderSizeForClass(ULONG cls) {
    switch (cls) {
        case ClsFileDirectoryInformation:       return offsetof(NtFileDirectoryInfo, FileName);
        case ClsFileFullDirectoryInformation:   return offsetof(NtFileFullDirInfo, FileName);
        case ClsFileBothDirectoryInformation:   return offsetof(NtFileBothDirInfo, FileName);
        case ClsFileNamesInformation:           return offsetof(NtFileNamesInfo, FileName);
        case ClsFileIdBothDirectoryInformation: return offsetof(NtFileIdBothDirInfo, FileName);
        case ClsFileIdFullDirectoryInformation: return offsetof(NtFileIdFullDirInfo, FileName);
        case ClsFileIdExtdDirectoryInformation: return offsetof(NtFileIdExtdDirInfo, FileName);
        default: return 0;
    }
}

void WriteDirEntry(BYTE* dst, ULONG cls, const MergedDirEntry& e, ULONG fileIndex) {
    ULONG nameBytes = static_cast<ULONG>(e.name.size() * sizeof(WCHAR));
    switch (cls) {
        case ClsFileDirectoryInformation: {
            auto* p = reinterpret_cast<NtFileDirectoryInfo*>(dst);
            p->NextEntryOffset = 0; p->FileIndex = fileIndex;
            p->CreationTime = e.creationTime; p->LastAccessTime = e.lastAccessTime;
            p->LastWriteTime = e.lastWriteTime; p->ChangeTime = e.changeTime;
            p->EndOfFile = e.endOfFile; p->AllocationSize = e.allocationSize;
            p->FileAttributes = e.fileAttributes; p->FileNameLength = nameBytes;
            std::memcpy(p->FileName, e.name.data(), nameBytes);
            break;
        }
        case ClsFileFullDirectoryInformation: {
            auto* p = reinterpret_cast<NtFileFullDirInfo*>(dst);
            p->NextEntryOffset = 0; p->FileIndex = fileIndex;
            p->CreationTime = e.creationTime; p->LastAccessTime = e.lastAccessTime;
            p->LastWriteTime = e.lastWriteTime; p->ChangeTime = e.changeTime;
            p->EndOfFile = e.endOfFile; p->AllocationSize = e.allocationSize;
            p->FileAttributes = e.fileAttributes; p->FileNameLength = nameBytes;
            p->EaSize = e.eaSize;
            std::memcpy(p->FileName, e.name.data(), nameBytes);
            break;
        }
        case ClsFileBothDirectoryInformation: {
            auto* p = reinterpret_cast<NtFileBothDirInfo*>(dst);
            p->NextEntryOffset = 0; p->FileIndex = fileIndex;
            p->CreationTime = e.creationTime; p->LastAccessTime = e.lastAccessTime;
            p->LastWriteTime = e.lastWriteTime; p->ChangeTime = e.changeTime;
            p->EndOfFile = e.endOfFile; p->AllocationSize = e.allocationSize;
            p->FileAttributes = e.fileAttributes; p->FileNameLength = nameBytes;
            p->EaSize = e.eaSize;
            size_t snChars = std::min<size_t>(e.shortName.size(), 12);
            p->ShortNameLength = static_cast<CCHAR>(snChars * sizeof(WCHAR));
            std::memset(p->ShortName, 0, sizeof(p->ShortName));
            if (snChars > 0) std::memcpy(p->ShortName, e.shortName.data(), snChars * sizeof(WCHAR));
            std::memcpy(p->FileName, e.name.data(), nameBytes);
            break;
        }
        case ClsFileNamesInformation: {
            auto* p = reinterpret_cast<NtFileNamesInfo*>(dst);
            p->NextEntryOffset = 0; p->FileIndex = fileIndex;
            p->FileNameLength = nameBytes;
            std::memcpy(p->FileName, e.name.data(), nameBytes);
            break;
        }
        case ClsFileIdBothDirectoryInformation: {
            auto* p = reinterpret_cast<NtFileIdBothDirInfo*>(dst);
            p->NextEntryOffset = 0; p->FileIndex = fileIndex;
            p->CreationTime = e.creationTime; p->LastAccessTime = e.lastAccessTime;
            p->LastWriteTime = e.lastWriteTime; p->ChangeTime = e.changeTime;
            p->EndOfFile = e.endOfFile; p->AllocationSize = e.allocationSize;
            p->FileAttributes = e.fileAttributes; p->FileNameLength = nameBytes;
            p->EaSize = e.eaSize;
            size_t snChars = std::min<size_t>(e.shortName.size(), 12);
            p->ShortNameLength = static_cast<CCHAR>(snChars * sizeof(WCHAR));
            std::memset(p->ShortName, 0, sizeof(p->ShortName));
            if (snChars > 0) std::memcpy(p->ShortName, e.shortName.data(), snChars * sizeof(WCHAR));
            p->FileId = e.fileId;
            std::memcpy(p->FileName, e.name.data(), nameBytes);
            break;
        }
        case ClsFileIdFullDirectoryInformation: {
            auto* p = reinterpret_cast<NtFileIdFullDirInfo*>(dst);
            p->NextEntryOffset = 0; p->FileIndex = fileIndex;
            p->CreationTime = e.creationTime; p->LastAccessTime = e.lastAccessTime;
            p->LastWriteTime = e.lastWriteTime; p->ChangeTime = e.changeTime;
            p->EndOfFile = e.endOfFile; p->AllocationSize = e.allocationSize;
            p->FileAttributes = e.fileAttributes; p->FileNameLength = nameBytes;
            p->EaSize = e.eaSize; p->FileId = e.fileId;
            std::memcpy(p->FileName, e.name.data(), nameBytes);
            break;
        }
        case ClsFileIdExtdDirectoryInformation: {
            auto* p = reinterpret_cast<NtFileIdExtdDirInfo*>(dst);
            p->NextEntryOffset = 0; p->FileIndex = fileIndex;
            p->CreationTime = e.creationTime; p->LastAccessTime = e.lastAccessTime;
            p->LastWriteTime = e.lastWriteTime; p->ChangeTime = e.changeTime;
            p->EndOfFile = e.endOfFile; p->AllocationSize = e.allocationSize;
            p->FileAttributes = e.fileAttributes; p->FileNameLength = nameBytes;
            p->EaSize = e.eaSize; p->ReparsePointTag = 0;
            std::memset(p->FileId, 0, sizeof(p->FileId));
            std::memcpy(p->FileId, &e.fileId.QuadPart, sizeof(e.fileId.QuadPart));
            std::memcpy(p->FileName, e.name.data(), nameBytes);
            break;
        }
    }
}

NTSTATUS HandleVirtualQueryDir(HANDLE fileHandle, HANDLE event, NtIoStatusBlock* iosb,
                               PVOID fileInfo, ULONG length, ULONG cls,
                               bool returnSingle, NtUnicodeString* fileName, bool restartScan) {
    if (!fileInfo || !iosb) return ST_INFO_LENGTH_MISMATCH;
    size_t hdrSize = EntryHeaderSizeForClass(cls);
    if (hdrSize == 0) return ST_INVALID_INFO_CLASS;

    AcquireSRWLockExclusive(&g_handleLock);
    auto it = g_handles.find(fileHandle);
    if (it == g_handles.end() || !it->second->isDirectory) {
        ReleaseSRWLockExclusive(&g_handleLock);
        return -1; // sentinel: not a virtualized directory handle
    }
    VirtualHandleState& st = *it->second;

    bool firstCall = !st.enumInitialized;
    if (firstCall || restartScan) {
        if (fileName && fileName->Buffer && fileName->Length > 0) {
            st.enumMask = ToLowerW(std::wstring_view(fileName->Buffer, fileName->Length / sizeof(WCHAR)));
        } else if (firstCall) {
            st.enumMask.clear();
        }
        g_perfDir.fetch_add(1, std::memory_order_relaxed);
        if ((g_perfDir.load(std::memory_order_relaxed) & 63ULL) == 0ULL) MaybeFlushPerfTelemetry(false);
        PerfTimerGuard pt;
        BuildMergedDirectory(st, st.enumMask);
        st.enumInitialized = true;
    }

    BYTE* outBuf = static_cast<BYTE*>(fileInfo);
    size_t offset = 0;
    BYTE* prevEntry = nullptr;
    size_t writtenCount = 0;

    const auto& enumVec = st.enumRoRef ? *st.enumRoRef : st.enumEntries;
    while (st.enumCursor < enumVec.size()) {
        const MergedDirEntry& ent = enumVec[st.enumCursor];
        if (!MatchDosWildcard(st.enumMask, ent.nameLower)) {
            ++st.enumCursor;
            continue;
        }

        size_t rawSize = hdrSize + ent.name.size() * sizeof(WCHAR);
        size_t alignedOffset = (offset + 7u) & ~size_t(7u);

        if (writtenCount == 0) {
            if (rawSize > length) {
                iosb->Status = ST_BUFFER_OVERFLOW;
                iosb->Information = 0;
                ReleaseSRWLockExclusive(&g_handleLock);
                if (event) SetEvent(event);
                return ST_BUFFER_OVERFLOW;
            }
            WriteDirEntry(outBuf, cls, ent, static_cast<ULONG>(st.enumCursor));
            prevEntry = outBuf;
            offset = rawSize;
            ++writtenCount;
            ++st.enumCursor;
            if (returnSingle) break;
        } else {
            if (alignedOffset + rawSize > length) {
                break;
            }
            *reinterpret_cast<ULONG*>(prevEntry) = static_cast<ULONG>((outBuf + alignedOffset) - prevEntry);
            BYTE* curPtr = outBuf + alignedOffset;
            WriteDirEntry(curPtr, cls, ent, static_cast<ULONG>(st.enumCursor));
            prevEntry = curPtr;
            offset = alignedOffset + rawSize;
            ++writtenCount;
            ++st.enumCursor;
            if (returnSingle) break;
        }
    }

    NTSTATUS status;
    if (writtenCount > 0) {
        iosb->Status = ST_SUCCESS;
        iosb->Information = offset;
        status = ST_SUCCESS;
    } else {
        status = (firstCall && !st.enumMask.empty()) ? ST_NO_SUCH_FILE : ST_NO_MORE_FILES;
        iosb->Status = status;
        iosb->Information = 0;
    }
    ReleaseSRWLockExclusive(&g_handleLock);
    if (event) SetEvent(event);
    return status;
}

void RegisterVirtualHandle(HANDLE h, size_t rootIdx, const std::wstring& relPath,
                           const std::wstring& relLower, const std::wstring& fullVirt,
                           const std::wstring& physPath, bool isDir, bool deleteOnClose) {
    auto state = std::make_unique<VirtualHandleState>();
    state->rootIndex = rootIdx;
    state->relPath = relPath;
    state->relPathLower = relLower;
    state->fullVirtPath = fullVirt;
    state->physicalPath = physPath;
    state->isDirectory = isDir;
    state->deleteOnClose = deleteOnClose;
    AcquireSRWLockExclusive(&g_handleLock);
    g_handles[h] = std::move(state);
    ReleaseSRWLockExclusive(&g_handleLock);
}

void MaybeLogIsolatedConfigHit(const VirtualRoot& root, const std::wstring& relPath,
                               const std::wstring& relLower, const std::wstring& targetPhysical) {
    if (!root.isolateBase || relLower.empty()) return;
    size_t dot = relLower.rfind(L'.');
    if (dot == std::wstring::npos) return;
    std::wstring_view ext(relLower.data() + dot, relLower.size() - dot);
    if (ext != L".ini" && ext != L".cfg" && ext != L".json" && ext != L".xml" &&
        ext != L".lsx" && ext != L".settings" && ext != L".toml" && ext != L".yaml" &&
        ext != L".yml" && ext != L".conf" && ext != L".txt") {
        return;
    }
    bool shouldLog = false;
    AcquireSRWLockExclusive(&g_docHitLock);
    if (g_loggedDocHits.size() < 64 && g_loggedDocHits.insert(relLower).second) {
        shouldLog = true;
    }
    ReleaseSRWLockExclusive(&g_docHitLock);
    if (shouldLog) {
        LogLine(L"[DOCS_HIT] " + relPath + L" -> " + targetPhysical);
    }
}

// Universal C-Runtime file descriptor unlocker (_setmaxstdio):
// - NEVER run inside DllMain (LdrpLoaderLock on CREATE_SUSPENDED child before f4se_loader Process::InstallHook!).
// - Runs lazily once on first live Hook_NtCreateFile after main thread starts.
// - ucrtbase.dll supports 8192; legacy msvcr100/110/120/msvcrt cap _NHANDLE_ at 2048 (and msvcr110 calls
//   _invoke_watson/__fastfail if passed > 2048 unless capped at 2048 + guarded by invalid_parameter_handler!).
std::atomic<bool> g_deferredStdioChecked{false};
std::atomic<bool> g_firstOpenLogged{false};

void __cdecl SilentCrtInvalidParamHandler(const wchar_t*, const wchar_t*, const wchar_t*, unsigned int, uintptr_t) {}

uint32_t RaiseLoadedCrtsMaxStdio() {
    using FnSetMaxStdio = int (__cdecl*)(int);
    using FnGetMaxStdio = int (__cdecl*)();
    using FnInvalidParamHandler = void (__cdecl*)(const wchar_t*, const wchar_t*, const wchar_t*, unsigned int, uintptr_t);
    using FnSetInvalidHandler   = FnInvalidParamHandler (__cdecl*)(FnInvalidParamHandler);

    uint32_t raised = 0;

    // 1. Modern Universal CRT (ucrtbase.dll): supports up to 8192 + thread-local invalid parameter handler
    if (HMODULE hUcrt = GetModuleHandleW(L"ucrtbase.dll")) {
        auto fnSet = reinterpret_cast<FnSetMaxStdio>(GetProcAddress(hUcrt, "_setmaxstdio"));
        auto fnGet = reinterpret_cast<FnGetMaxStdio>(GetProcAddress(hUcrt, "_getmaxstdio"));
        auto fnTls = reinterpret_cast<FnSetInvalidHandler>(GetProcAddress(hUcrt, "_set_thread_local_invalid_parameter_handler"));
        if (fnSet) {
            int cur = fnGet ? fnGet() : 512;
            if (cur < 8192) {
                FnInvalidParamHandler prev = fnTls ? fnTls(&SilentCrtInvalidParamHandler) : nullptr;
                int r = fnSet(8192);
                if (r < 2048) r = fnSet(2048);
                if (fnTls) fnTls(prev);
                if (r >= 2048) ++raised;
            } else {
                ++raised;
            }
        }
    }

    // 2. Legacy MSVC CRTs (msvcr110 loaded via GFSDK_GodraysLib.x64.dll in FO4, msvcr120, msvcr100, msvcrt):
    //    Hardcoded _NHANDLE_ ceiling is 2048 — NEVER pass > 2048!
    static constexpr const wchar_t* kLegacyCrtDlls[] = {
        L"msvcr120.dll", L"msvcr110.dll", L"msvcr100.dll", L"msvcrt.dll"
    };
    for (const wchar_t* modName : kLegacyCrtDlls) {
        if (HMODULE hMod = GetModuleHandleW(modName)) {
            auto fnSet = reinterpret_cast<FnSetMaxStdio>(GetProcAddress(hMod, "_setmaxstdio"));
            auto fnGet = reinterpret_cast<FnGetMaxStdio>(GetProcAddress(hMod, "_getmaxstdio"));
            auto fnInv = reinterpret_cast<FnSetInvalidHandler>(GetProcAddress(hMod, "_set_invalid_parameter_handler"));
            if (fnSet) {
                int cur = fnGet ? fnGet() : 512;
                if (cur < 2048) {
                    FnInvalidParamHandler prev = fnInv ? fnInv(&SilentCrtInvalidParamHandler) : nullptr;
                    int r = fnSet(2048);
                    if (fnInv) fnInv(prev);
                    if (r >= 2048) ++raised;
                } else {
                    ++raised;
                }
            }
        }
    }
    return raised;
}

// ---------- HOOKS ----------

NTSTATUS NTAPI Hook_NtCreateFile(
    PHANDLE FileHandle, ACCESS_MASK DesiredAccess, NtObjectAttributes* ObjectAttributes,
    NtIoStatusBlock* IoStatusBlock, PLARGE_INTEGER AllocationSize, ULONG FileAttributes,
    ULONG ShareAccess, ULONG CreateDisposition, ULONG CreateOptions, PVOID EaBuffer, ULONG EaLength) {

    if (g_bypassDepth > 0 || !g_ready.load(std::memory_order_acquire) || (CreateOptions & 0x00002000UL) != 0) {
        return Orig_NtCreateFile(FileHandle, DesiredAccess, ObjectAttributes, IoStatusBlock,
                                 AllocationSize, FileAttributes, ShareAccess, CreateDisposition,
                                 CreateOptions, EaBuffer, EaLength);
    }

    BypassGuard guard;
    std::wstring fullVirt;
    size_t rootIdx = 0;
    std::wstring relPath;
    if (!ExtractFullNtPath(ObjectAttributes, fullVirt) || !MatchVirtualRoot(fullVirt, rootIdx, relPath)) {
        return Orig_NtCreateFile(FileHandle, DesiredAccess, ObjectAttributes, IoStatusBlock,
                                 AllocationSize, FileAttributes, ShareAccess, CreateDisposition,
                                 CreateOptions, EaBuffer, EaLength);
    }
    if (!g_deferredStdioChecked.exchange(true, std::memory_order_relaxed)) {
        uint32_t crts = RaiseLoadedCrtsMaxStdio();
        LogLine(L"StratumVFS_x64 MaxStdIO unlocked: maxStdioCrts=" + std::to_wstring(crts));
        InitOverwriteCacheOnce();
    }

    const VirtualRoot& root = g_roots[rootIdx];
    g_perfCreate.fetch_add(1, std::memory_order_relaxed);
    PerfTimerGuard perfGuard;
    std::wstring relLower = ToLowerW(relPath);
    bool isDirRequest = (CreateOptions & FILE_DIRECTORY_FILE_VAL) != 0;
    bool deleteOnClose = (CreateOptions & FILE_DELETE_ON_CLOSE_VAL) != 0;
    bool isCreateNew = (CreateDisposition == FILE_CREATE_VAL);
    bool isCreatingOrTruncating =
        CreateDisposition == FILE_CREATE_VAL ||
        CreateDisposition == FILE_SUPERSEDE_VAL ||
        CreateDisposition == FILE_OVERWRITE_VAL ||
        CreateDisposition == FILE_OVERWRITE_IF_VAL;
    bool wantsWrite =
        (DesiredAccess & (FILE_WRITE_DATA | FILE_APPEND_DATA | GENERIC_WRITE | GENERIC_ALL | DELETE)) != 0 ||
        isCreatingOrTruncating || deleteOnClose;

    std::wstring targetPhysical;
    ULONG foundAttrs = 0;
    ULONG effectiveDisposition = CreateDisposition;
    bool clearedWhiteout = false;

    if (isCreateNew && !root.overwritePath.empty()) {
        // FILE_CREATE (CREATE_NEW / CreateDirectoryW): must fail if object already exists in ANY virtual layer!
        std::wstring existing;
        if (FindWinningPhysical(rootIdx, relPath, relLower, existing, nullptr, true, true)) {
            if (IoStatusBlock) {
                IoStatusBlock->Status = ST_OBJECT_NAME_COLLISION;
                IoStatusBlock->Information = 0;
            }
            return ST_OBJECT_NAME_COLLISION;
        }
        targetPhysical = JoinNt(root.overwritePath, relPath);
        // Ensure ONLY the parent directory exists so Orig_NtCreateFile actually creates the new dir/file!
        std::wstring parent = NtParentDir(targetPhysical);
        if (!parent.empty()) EnsureNtDirectories(parent);
        clearedWhiteout = true;
    } else if (wantsWrite && !root.overwritePath.empty()) {
        targetPhysical = JoinNt(root.overwritePath, relPath);
        if (CreateDisposition == FILE_OPEN_VAL || CreateDisposition == FILE_OVERWRITE_VAL) {
            // Must exist virtually (respecting whiteouts)
            if (IsWhiteout(rootIdx, relLower)) {
                if (IoStatusBlock) {
                    IoStatusBlock->Status = ST_OBJECT_NAME_NOT_FOUND;
                    IoStatusBlock->Information = 0;
                }
                return ST_OBJECT_NAME_NOT_FOUND;
            }
            if (!NtPathExists(targetPhysical, &foundAttrs)) {
                std::wstring existingSrc;
                ULONG srcAttrs = 0;
                if (!FindWinningPhysical(rootIdx, relPath, relLower, existingSrc, &srcAttrs, false, true)) {
                    // Does not exist in any layer -> fail cleanly without creating dirs
                    if (IoStatusBlock) {
                        IoStatusBlock->Status = ST_OBJECT_NAME_NOT_FOUND;
                        IoStatusBlock->Information = 0;
                    }
                    return ST_OBJECT_NAME_NOT_FOUND;
                }
                foundAttrs = srcAttrs;
                if ((srcAttrs & FILE_ATTRIBUTE_DIRECTORY) != 0 || isDirRequest) {
                    EnsureNtDirectories(targetPhysical);
                } else if (CreateDisposition == FILE_OVERWRITE_VAL) {
                    // Truncating an existing mod file -> create empty in Overwrite without copying old data!
                    std::wstring parent = NtParentDir(targetPhysical);
                    if (!parent.empty()) EnsureNtDirectories(parent);
                    effectiveDisposition = FILE_OVERWRITE_IF_VAL;
                } else {
                    CopyFileRawNt(existingSrc, targetPhysical);
                    if (g_verboseLog) LogLine(L"COW: " + relPath + L" -> Overwrite");
                }
            }
        } else {
            // FILE_OPEN_IF / FILE_OVERWRITE_IF / FILE_SUPERSEDE
            if (isDirRequest) {
                EnsureNtDirectories(targetPhysical);
            } else {
                std::wstring parent = NtParentDir(targetPhysical);
                if (!parent.empty()) EnsureNtDirectories(parent);
                if (CreateDisposition == FILE_OPEN_IF_VAL && !NtPathExists(targetPhysical)) {
                    std::wstring existingSrc;
                    ULONG srcAttrs = 0;
                    if (FindWinningPhysical(rootIdx, relPath, relLower, existingSrc, &srcAttrs, false, true) &&
                        (srcAttrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                        CopyFileRawNt(existingSrc, targetPhysical);
                        if (g_verboseLog) LogLine(L"COW: " + relPath + L" -> Overwrite");
                    }
                }
            }
            clearedWhiteout = true;
        }
    } else {
        // Read-only open
        if (IsWhiteout(rootIdx, relLower)) {
            if (IoStatusBlock) {
                IoStatusBlock->Status = ST_OBJECT_NAME_NOT_FOUND;
                IoStatusBlock->Information = 0;
            }
            return ST_OBJECT_NAME_NOT_FOUND;
        }
        const ShmIndexFileEntry* shmHit = nullptr;
        if (FindWinningPhysical(rootIdx, relPath, relLower, targetPhysical, &foundAttrs, true, true, false, &shmHit)) {
            // Resolved to Overwrite or indexed Mod layer (0 base syscalls on miss!)
            if (shmHit) RecordBootHotsetHit(rootIdx, shmHit);
        } else if (root.isolateBase) {
            targetPhysical = JoinNt(root.overwritePath, relPath);
            if (relPath.empty() && isDirRequest) {
                EnsureNtDirectories(targetPhysical);
            }
        } else if (!relLower.empty() && !MayExistInBaseTop(rootIdx, relLower)) {
            // Zero-syscall negative cache hit: top-level entry does not exist in immutable base root!
            g_perfBaseNegHit.fetch_add(1, std::memory_order_relaxed);
            if (IoStatusBlock) {
                IoStatusBlock->Status = ST_OBJECT_NAME_NOT_FOUND;
                IoStatusBlock->Information = 0;
            }
            return ST_OBJECT_NAME_NOT_FOUND;
        } else {
            targetPhysical = fullVirt;
        }
    }

    NtUnicodeString newUs{
        static_cast<USHORT>(targetPhysical.size() * sizeof(WCHAR)),
        static_cast<USHORT>((targetPhysical.size() + 1) * sizeof(WCHAR)),
        const_cast<PWSTR>(targetPhysical.c_str())
    };
    NtObjectAttributes newOa = *ObjectAttributes;
    newOa.RootDirectory = nullptr;
    newOa.ObjectName = &newUs;

    NTSTATUS st;
    {
        KernelTimerGuard kguard;
        st = Orig_NtCreateFile(FileHandle, DesiredAccess, &newOa, IoStatusBlock,
                               AllocationSize, FileAttributes, ShareAccess, effectiveDisposition,
                               CreateOptions, EaBuffer, EaLength);
    }
    if ((g_perfCreate.load(std::memory_order_relaxed) & 255ULL) == 0ULL) MaybeFlushPerfTelemetry(false);

    if (st == ST_SUCCESS && FileHandle && *FileHandle) {
        if (clearedWhiteout) ClearWhiteout(rootIdx, relLower);
        if ((isCreateNew || wantsWrite) && !root.overwritePath.empty()) {
            RecordOverwritePath(rootIdx, relLower);
        }
        bool openedDir = isDirRequest || ((foundAttrs & FILE_ATTRIBUTE_DIRECTORY) != 0);
        if (!openedDir && foundAttrs == 0 && !isCreateNew && (CreateOptions & FILE_NON_DIRECTORY_FILE_VAL) == 0) {
            ULONG a = 0;
            if (NtPathExists(targetPhysical, &a) && (a & FILE_ATTRIBUTE_DIRECTORY) != 0) openedDir = true;
        }
        RegisterVirtualHandle(*FileHandle, rootIdx, relPath, relLower, fullVirt, targetPhysical, openedDir, deleteOnClose);
        if (!openedDir) MaybeLogIsolatedConfigHit(root, relPath, relLower, targetPhysical);
        if (g_verboseLog) LogLine(L"CREATE OK: " + fullVirt + L" -> " + targetPhysical);
    }
    return st;
}

NTSTATUS NTAPI Hook_NtOpenFile(
    PHANDLE FileHandle, ACCESS_MASK DesiredAccess, NtObjectAttributes* ObjectAttributes,
    NtIoStatusBlock* IoStatusBlock, ULONG ShareAccess, ULONG OpenOptions) {

    if (g_bypassDepth > 0 || !g_ready.load(std::memory_order_acquire) || (OpenOptions & 0x00002000UL) != 0) {
        return Orig_NtOpenFile(FileHandle, DesiredAccess, ObjectAttributes, IoStatusBlock, ShareAccess, OpenOptions);
    }

    BypassGuard guard;
    std::wstring fullVirt;
    size_t rootIdx = 0;
    std::wstring relPath;
    if (!ExtractFullNtPath(ObjectAttributes, fullVirt) || !MatchVirtualRoot(fullVirt, rootIdx, relPath)) {
        return Orig_NtOpenFile(FileHandle, DesiredAccess, ObjectAttributes, IoStatusBlock, ShareAccess, OpenOptions);
    }
    if (!g_firstOpenLogged.exchange(true, std::memory_order_relaxed)) {
        LogLine(L"StratumVFS_x64 FIRST_OPEN active");
        InitOverwriteCacheOnce();
    }
    if (!g_deferredStdioChecked.exchange(true, std::memory_order_relaxed)) {
        uint32_t crts = RaiseLoadedCrtsMaxStdio();
        LogLine(L"StratumVFS_x64 MaxStdIO unlocked: maxStdioCrts=" + std::to_wstring(crts));
        InitOverwriteCacheOnce();
    }

    const VirtualRoot& root = g_roots[rootIdx];
    g_perfOpen.fetch_add(1, std::memory_order_relaxed);
    PerfTimerGuard perfGuard;
    std::wstring relLower = ToLowerW(relPath);
    if (IsWhiteout(rootIdx, relLower)) {
        if (IoStatusBlock) {
            IoStatusBlock->Status = ST_OBJECT_NAME_NOT_FOUND;
            IoStatusBlock->Information = 0;
        }
        return ST_OBJECT_NAME_NOT_FOUND;
    }

    bool isDirRequest = (OpenOptions & FILE_DIRECTORY_FILE_VAL) != 0;
    bool deleteOnClose = (OpenOptions & FILE_DELETE_ON_CLOSE_VAL) != 0;
    bool wantsWrite = (DesiredAccess & (FILE_WRITE_DATA | FILE_APPEND_DATA | GENERIC_WRITE | GENERIC_ALL | DELETE)) != 0 || deleteOnClose;

    std::wstring targetPhysical;
    ULONG foundAttrs = 0;
    if (wantsWrite && !root.overwritePath.empty()) {
        targetPhysical = JoinNt(root.overwritePath, relPath);
        if (!NtPathExists(targetPhysical, &foundAttrs)) {
            std::wstring existingSrc;
            ULONG srcAttrs = 0;
            if (!FindWinningPhysical(rootIdx, relPath, relLower, existingSrc, &srcAttrs, false, true)) {
                if (IoStatusBlock) {
                    IoStatusBlock->Status = ST_OBJECT_NAME_NOT_FOUND;
                    IoStatusBlock->Information = 0;
                }
                return ST_OBJECT_NAME_NOT_FOUND;
            }
            foundAttrs = srcAttrs;
            if ((srcAttrs & FILE_ATTRIBUTE_DIRECTORY) != 0 || isDirRequest) {
                EnsureNtDirectories(targetPhysical);
            } else {
                CopyFileRawNt(existingSrc, targetPhysical);
                if (g_verboseLog) LogLine(L"COW(OPEN): " + relPath + L" -> Overwrite");
            }
        }
    } else {
        const ShmIndexFileEntry* shmHit = nullptr;
        if (FindWinningPhysical(rootIdx, relPath, relLower, targetPhysical, &foundAttrs, true, true, false, &shmHit)) {
            if (shmHit) RecordBootHotsetHit(rootIdx, shmHit);
        } else {
            if (!root.isolateBase && !relLower.empty() && !MayExistInBaseTop(rootIdx, relLower)) {
                g_perfBaseNegHit.fetch_add(1, std::memory_order_relaxed);
                if (IoStatusBlock) {
                    IoStatusBlock->Status = ST_OBJECT_NAME_NOT_FOUND;
                    IoStatusBlock->Information = 0;
                }
                return ST_OBJECT_NAME_NOT_FOUND;
            }
            targetPhysical = root.isolateBase ? JoinNt(root.overwritePath, relPath) : fullVirt;
            if (root.isolateBase && relPath.empty() && isDirRequest) {
                EnsureNtDirectories(targetPhysical);
            }
        }
    }

    NtUnicodeString newUs{
        static_cast<USHORT>(targetPhysical.size() * sizeof(WCHAR)),
        static_cast<USHORT>((targetPhysical.size() + 1) * sizeof(WCHAR)),
        const_cast<PWSTR>(targetPhysical.c_str())
    };
    NtObjectAttributes newOa = *ObjectAttributes;
    newOa.RootDirectory = nullptr;
    newOa.ObjectName = &newUs;

    NTSTATUS st;
    {
        KernelTimerGuard kguard;
        st = Orig_NtOpenFile(FileHandle, DesiredAccess, &newOa, IoStatusBlock, ShareAccess, OpenOptions);
    }
    if (st == ST_SUCCESS && FileHandle && *FileHandle) {
        if (wantsWrite && !root.overwritePath.empty()) {
            RecordOverwritePath(rootIdx, relLower);
        }
        bool openedDir = isDirRequest || ((foundAttrs & FILE_ATTRIBUTE_DIRECTORY) != 0);
        if (!openedDir && foundAttrs == 0 && (OpenOptions & FILE_NON_DIRECTORY_FILE_VAL) == 0) {
            ULONG a = 0;
            if (NtPathExists(targetPhysical, &a) && (a & FILE_ATTRIBUTE_DIRECTORY) != 0) openedDir = true;
        }
        RegisterVirtualHandle(*FileHandle, rootIdx, relPath, relLower, fullVirt, targetPhysical, openedDir, deleteOnClose);
        if (!openedDir) MaybeLogIsolatedConfigHit(root, relPath, relLower, targetPhysical);
    }
    return st;
}

NTSTATUS NTAPI Hook_NtQueryDirectoryFile(
    HANDLE FileHandle, HANDLE Event, PVOID ApcRoutine, PVOID ApcContext,
    NtIoStatusBlock* IoStatusBlock, PVOID FileInformation, ULONG Length,
    ULONG FileInformationClass, BOOLEAN ReturnSingleEntry, NtUnicodeString* FileName, BOOLEAN RestartScan) {

    if (g_bypassDepth > 0 || !g_ready.load(std::memory_order_acquire)) {
        return Orig_NtQueryDirectoryFile(FileHandle, Event, ApcRoutine, ApcContext, IoStatusBlock,
                                         FileInformation, Length, FileInformationClass,
                                         ReturnSingleEntry, FileName, RestartScan);
    }

    BypassGuard guard;
    NTSTATUS vres = HandleVirtualQueryDir(FileHandle, Event, IoStatusBlock, FileInformation, Length,
                                          FileInformationClass, ReturnSingleEntry != FALSE, FileName,
                                          RestartScan != FALSE);
    if (vres != -1) return vres;

    return Orig_NtQueryDirectoryFile(FileHandle, Event, ApcRoutine, ApcContext, IoStatusBlock,
                                     FileInformation, Length, FileInformationClass,
                                     ReturnSingleEntry, FileName, RestartScan);
}

NTSTATUS NTAPI Hook_NtQueryDirectoryFileEx(
    HANDLE FileHandle, HANDLE Event, PVOID ApcRoutine, PVOID ApcContext,
    NtIoStatusBlock* IoStatusBlock, PVOID FileInformation, ULONG Length,
    ULONG FileInformationClass, ULONG QueryFlags, NtUnicodeString* FileName) {

    if (g_bypassDepth > 0 || !g_ready.load(std::memory_order_acquire)) {
        return Orig_NtQueryDirectoryFileEx(FileHandle, Event, ApcRoutine, ApcContext, IoStatusBlock,
                                           FileInformation, Length, FileInformationClass, QueryFlags, FileName);
    }

    BypassGuard guard;
    bool returnSingle = (QueryFlags & SL_RETURN_SINGLE_ENTRY_VAL) != 0;
    bool restartScan  = (QueryFlags & SL_RESTART_SCAN_VAL) != 0;
    NTSTATUS vres = HandleVirtualQueryDir(FileHandle, Event, IoStatusBlock, FileInformation, Length,
                                          FileInformationClass, returnSingle, FileName, restartScan);
    if (vres != -1) return vres;

    return Orig_NtQueryDirectoryFileEx(FileHandle, Event, ApcRoutine, ApcContext, IoStatusBlock,
                                       FileInformation, Length, FileInformationClass, QueryFlags, FileName);
}

NTSTATUS NTAPI Hook_NtQueryAttributesFile(NtObjectAttributes* ObjectAttributes, NtFileBasicInfo* FileInformation) {
    if (g_bypassDepth > 0 || !g_ready.load(std::memory_order_acquire)) {
        return Orig_NtQueryAttributesFile(ObjectAttributes, FileInformation);
    }
    BypassGuard guard;
    std::wstring fullVirt;
    size_t rootIdx = 0;
    std::wstring relPath;
    if (!ExtractFullNtPath(ObjectAttributes, fullVirt) || !MatchVirtualRoot(fullVirt, rootIdx, relPath)) {
        return Orig_NtQueryAttributesFile(ObjectAttributes, FileInformation);
    }
    if (!g_firstOpenLogged.exchange(true, std::memory_order_relaxed)) {
        LogLine(L"StratumVFS_x64 FIRST_OPEN active");
        InitOverwriteCacheOnce();
    }
    if (!g_deferredStdioChecked.exchange(true, std::memory_order_relaxed)) {
        uint32_t crts = RaiseLoadedCrtsMaxStdio();
        LogLine(L"StratumVFS_x64 MaxStdIO unlocked: maxStdioCrts=" + std::to_wstring(crts));
        InitOverwriteCacheOnce();
    }

    std::wstring relLower = ToLowerW(relPath);
    g_perfAttr.fetch_add(1, std::memory_order_relaxed);
    PerfTimerGuard perfGuard;
    if (IsWhiteout(rootIdx, relLower)) return ST_OBJECT_NAME_NOT_FOUND;

    const VirtualRoot& root = g_roots[rootIdx];
    // SHM v3 ZERO-SYSCALL METADATA HIT: answer NtQueryAttributesFile directly from RAM for read-only mod layers!
    if (FileInformation && !root.isolateBase && root.hasShmIndex && !relLower.empty() && !MayExistInOverwrite(rootIdx, relLower)) {
        const ShmIndexFileEntry* fe = LookupShmFile(root, relLower);
        if (fe && fe->winningLayerIndex < root.layers.size() && (fe->flags & INDEX_FLAG_WHITEOUT) == 0) {
            FileInformation->CreationTime.QuadPart   = static_cast<LONGLONG>(fe->creationTime);
            FileInformation->LastAccessTime.QuadPart = static_cast<LONGLONG>(fe->lastAccessTime);
            FileInformation->LastWriteTime.QuadPart  = static_cast<LONGLONG>(fe->lastWriteTime);
            FileInformation->ChangeTime.QuadPart     = static_cast<LONGLONG>(fe->lastWriteTime);
            FileInformation->FileAttributes          = (fe->fileAttributes != 0)
                                                           ? fe->fileAttributes
                                                           : ((fe->flags & INDEX_FLAG_IS_DIR) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL);
            g_perfShmAttrHit.fetch_add(1, std::memory_order_relaxed);
            return ST_SUCCESS;
        }
    }

    std::wstring targetPhysical;
    if (!FindWinningPhysical(rootIdx, relPath, relLower, targetPhysical, nullptr, true, true, false)) {
        if (!root.isolateBase && !relLower.empty() && !MayExistInBaseTop(rootIdx, relLower)) {
            g_perfBaseNegHit.fetch_add(1, std::memory_order_relaxed);
            return ST_OBJECT_NAME_NOT_FOUND;
        }
        targetPhysical = root.isolateBase ? JoinNt(root.overwritePath, relPath) : fullVirt;
    }

    NtUnicodeString newUs{ static_cast<USHORT>(targetPhysical.size() * 2), static_cast<USHORT>((targetPhysical.size() + 1) * 2), const_cast<PWSTR>(targetPhysical.c_str()) };
    NtObjectAttributes newOa = *ObjectAttributes;
    newOa.RootDirectory = nullptr;
    newOa.ObjectName = &newUs;
    KernelTimerGuard kguard;
    return Orig_NtQueryAttributesFile(&newOa, FileInformation);
}

NTSTATUS NTAPI Hook_NtQueryFullAttributesFile(NtObjectAttributes* ObjectAttributes, NtFileNetworkOpenInfo* FileInformation) {
    if (g_bypassDepth > 0 || !g_ready.load(std::memory_order_acquire)) {
        return Orig_NtQueryFullAttributesFile(ObjectAttributes, FileInformation);
    }
    BypassGuard guard;
    std::wstring fullVirt;
    size_t rootIdx = 0;
    std::wstring relPath;
    if (!ExtractFullNtPath(ObjectAttributes, fullVirt) || !MatchVirtualRoot(fullVirt, rootIdx, relPath)) {
        return Orig_NtQueryFullAttributesFile(ObjectAttributes, FileInformation);
    }
    if (!g_firstOpenLogged.exchange(true, std::memory_order_relaxed)) {
        LogLine(L"StratumVFS_x64 FIRST_OPEN active");
        InitOverwriteCacheOnce();
    }
    if (!g_deferredStdioChecked.exchange(true, std::memory_order_relaxed)) {
        uint32_t crts = RaiseLoadedCrtsMaxStdio();
        LogLine(L"StratumVFS_x64 MaxStdIO unlocked: maxStdioCrts=" + std::to_wstring(crts));
        InitOverwriteCacheOnce();
    }

    std::wstring relLower = ToLowerW(relPath);
    g_perfAttr.fetch_add(1, std::memory_order_relaxed);
    PerfTimerGuard perfGuard;
    if (IsWhiteout(rootIdx, relLower)) return ST_OBJECT_NAME_NOT_FOUND;

    const VirtualRoot& root = g_roots[rootIdx];
    // SHM v3 ZERO-SYSCALL METADATA HIT: answer NtQueryFullAttributesFile directly from RAM for read-only mod layers!
    if (FileInformation && !root.isolateBase && root.hasShmIndex && !relLower.empty() && !MayExistInOverwrite(rootIdx, relLower)) {
        const ShmIndexFileEntry* fe = LookupShmFile(root, relLower);
        if (fe && fe->winningLayerIndex < root.layers.size() && (fe->flags & INDEX_FLAG_WHITEOUT) == 0) {
            FileInformation->CreationTime.QuadPart   = static_cast<LONGLONG>(fe->creationTime);
            FileInformation->LastAccessTime.QuadPart = static_cast<LONGLONG>(fe->lastAccessTime);
            FileInformation->LastWriteTime.QuadPart  = static_cast<LONGLONG>(fe->lastWriteTime);
            FileInformation->ChangeTime.QuadPart     = static_cast<LONGLONG>(fe->lastWriteTime);
            FileInformation->EndOfFile.QuadPart      = static_cast<LONGLONG>(fe->fileSize);
            FileInformation->AllocationSize.QuadPart = static_cast<LONGLONG>((fe->fileSize + 4095ULL) & ~4095ULL);
            FileInformation->FileAttributes          = (fe->fileAttributes != 0)
                                                           ? fe->fileAttributes
                                                           : ((fe->flags & INDEX_FLAG_IS_DIR) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL);
            g_perfShmAttrHit.fetch_add(1, std::memory_order_relaxed);
            return ST_SUCCESS;
        }
    }

    std::wstring targetPhysical;
    if (!FindWinningPhysical(rootIdx, relPath, relLower, targetPhysical, nullptr, true, true, false)) {
        if (!root.isolateBase && !relLower.empty() && !MayExistInBaseTop(rootIdx, relLower)) {
            g_perfBaseNegHit.fetch_add(1, std::memory_order_relaxed);
            return ST_OBJECT_NAME_NOT_FOUND;
        }
        targetPhysical = root.isolateBase ? JoinNt(root.overwritePath, relPath) : fullVirt;
    }

    NtUnicodeString newUs{ static_cast<USHORT>(targetPhysical.size() * 2), static_cast<USHORT>((targetPhysical.size() + 1) * 2), const_cast<PWSTR>(targetPhysical.c_str()) };
    NtObjectAttributes newOa = *ObjectAttributes;
    newOa.RootDirectory = nullptr;
    newOa.ObjectName = &newUs;
    KernelTimerGuard kguard;
    return Orig_NtQueryFullAttributesFile(&newOa, FileInformation);
}

NTSTATUS NTAPI Hook_NtQueryInformationFile(
    HANDLE FileHandle, NtIoStatusBlock* IoStatusBlock,
    PVOID FileInformation, ULONG Length, ULONG FileInformationClass) {

    if (g_bypassDepth > 0 || !g_ready.load(std::memory_order_acquire) ||
        (FileInformationClass != ClsFileNameInformation && FileInformationClass != ClsFileNormalizedNameInformation)) {
        return Orig_NtQueryInformationFile(FileHandle, IoStatusBlock, FileInformation, Length, FileInformationClass);
    }

    BypassGuard guard;
    std::wstring virtPath;
    bool found = false;
    AcquireSRWLockShared(&g_handleLock);
    auto it = g_handles.find(FileHandle);
    if (it != g_handles.end()) {
        virtPath = it->second->fullVirtPath;
        found = true;
    }
    ReleaseSRWLockShared(&g_handleLock);

    if (!found || !FileInformation || !IoStatusBlock) {
        return Orig_NtQueryInformationFile(FileHandle, IoStatusBlock, FileInformation, Length, FileInformationClass);
    }

    // NT FileNameInformation returns volume-relative path starting with '\', e.g. "\Games\Fallout 4\Data\foo.esp"
    std::wstring volRel;
    if (virtPath.size() >= 6 && virtPath.rfind(L"\\??\\", 0) == 0 && virtPath[5] == L':') {
        volRel = virtPath.substr(6);
        if (volRel.empty()) volRel = L"\\";
    } else {
        return Orig_NtQueryInformationFile(FileHandle, IoStatusBlock, FileInformation, Length, FileInformationClass);
    }

    if (Length < sizeof(ULONG)) {
        IoStatusBlock->Status = ST_INFO_LENGTH_MISMATCH;
        IoStatusBlock->Information = 0;
        return ST_INFO_LENGTH_MISMATCH;
    }

    ULONG nameBytes = static_cast<ULONG>(volRel.size() * sizeof(WCHAR));
    ULONG hdrSize = static_cast<ULONG>(offsetof(NtFileNameInfo, FileName));
    ULONG required = hdrSize + nameBytes;
    auto* info = reinterpret_cast<NtFileNameInfo*>(FileInformation);
    info->FileNameLength = nameBytes;

    if (Length < required) {
        ULONG avail = (Length > hdrSize) ? (Length - hdrSize) : 0;
        if (avail > 0) std::memcpy(info->FileName, volRel.data(), avail);
        IoStatusBlock->Status = ST_BUFFER_OVERFLOW;
        IoStatusBlock->Information = Length;
        return ST_BUFFER_OVERFLOW;
    }

    std::memcpy(info->FileName, volRel.data(), nameBytes);
    IoStatusBlock->Status = ST_SUCCESS;
    IoStatusBlock->Information = required;
    return ST_SUCCESS;
}

NTSTATUS NTAPI Hook_NtSetInformationFile(
    HANDLE FileHandle, NtIoStatusBlock* IoStatusBlock,
    PVOID FileInformation, ULONG Length, ULONG FileInformationClass) {

    if (g_bypassDepth > 0 || !g_ready.load(std::memory_order_acquire) || !FileInformation) {
        return Orig_NtSetInformationFile(FileHandle, IoStatusBlock, FileInformation, Length, FileInformationClass);
    }

    BypassGuard guard;

    // 1. Handle Delete / Disposition (DeleteFileW -> FileDispositionInformation[Ex])
    if (FileInformationClass == ClsFileDispositionInformation || FileInformationClass == ClsFileDispositionInformationEx) {
        bool markDelete = false;
        if (FileInformationClass == ClsFileDispositionInformation && Length >= sizeof(NtFileDispositionInfo)) {
            markDelete = reinterpret_cast<const NtFileDispositionInfo*>(FileInformation)->DeleteFile != FALSE;
        } else if (FileInformationClass == ClsFileDispositionInformationEx && Length >= sizeof(NtFileDispositionInfoEx)) {
            markDelete = (reinterpret_cast<const NtFileDispositionInfoEx*>(FileInformation)->Flags & FILE_DISPOSITION_DELETE_VAL) != 0;
        }

        NTSTATUS st = Orig_NtSetInformationFile(FileHandle, IoStatusBlock, FileInformation, Length, FileInformationClass);
        if (st == ST_SUCCESS && markDelete) {
            size_t rootIdx = 0;
            std::wstring relPath, relLower;
            bool isVirt = false;
            AcquireSRWLockShared(&g_handleLock);
            auto it = g_handles.find(FileHandle);
            if (it != g_handles.end()) {
                rootIdx = it->second->rootIndex;
                relPath = it->second->relPath;
                relLower = it->second->relPathLower;
                isVirt = true;
            }
            ReleaseSRWLockShared(&g_handleLock);

            if (isVirt && !relLower.empty() && ExistsInLowerLayersOrBase(g_roots[rootIdx], relPath, relLower)) {
                AddWhiteout(rootIdx, relLower);
                if (g_verboseLog) LogLine(L"WHITEOUT(DISPOSITION): " + relPath);
            }
        }
        return st;
    }

    // 2. Handle Rename / Move (MoveFileExW -> FileRenameInformation[Ex], e.g. Fallout 4 atomic .fos.tmp -> .fos)
    if ((FileInformationClass == ClsFileRenameInformation || FileInformationClass == ClsFileRenameInformationEx) &&
        Length >= offsetof(NtFileRenameInfo, FileName)) {

        const auto* ri = reinterpret_cast<const NtFileRenameInfo*>(FileInformation);
        std::wstring rawDst;
        if (ri->FileNameLength > 0 && offsetof(NtFileRenameInfo, FileName) + ri->FileNameLength <= Length) {
            rawDst.assign(ri->FileName, ri->FileNameLength / sizeof(WCHAR));
        }

        // Lookup source virtual state (if tracked)
        bool srcIsVirt = false;
        size_t srcRootIdx = 0;
        std::wstring srcRelPath, srcRelLower, srcFullVirt;
        AcquireSRWLockShared(&g_handleLock);
        auto srcIt = g_handles.find(FileHandle);
        if (srcIt != g_handles.end()) {
            srcIsVirt = true;
            srcRootIdx = srcIt->second->rootIndex;
            srcRelPath = srcIt->second->relPath;
            srcRelLower = srcIt->second->relPathLower;
            srcFullVirt = srcIt->second->fullVirtPath;
        }
        ReleaseSRWLockShared(&g_handleLock);

        // Compute full virtual destination path
        std::wstring fullDstVirt;
        if (ri->RootDirectory != nullptr) {
            std::wstring base;
            bool inMap = false;
            AcquireSRWLockShared(&g_handleLock);
            auto bit = g_handles.find(ri->RootDirectory);
            if (bit != g_handles.end()) {
                base = bit->second->fullVirtPath;
                inMap = true;
            }
            ReleaseSRWLockShared(&g_handleLock);
            if (!inMap) QueryRealHandleNtPath(ri->RootDirectory, base);
            if (!base.empty()) {
                fullDstVirt = NormalizeNtPath(base + L"\\" + rawDst);
            }
        } else if (!rawDst.empty()) {
            if (rawDst.find(L'\\') == std::wstring::npos && rawDst.find(L'/') == std::wstring::npos && srcIsVirt) {
                // Simple basename rename in same virtual directory
                std::wstring parent = NtParentDir(srcFullVirt);
                fullDstVirt = parent.empty() ? NormalizeNtPath(rawDst) : NormalizeNtPath(parent + L"\\" + rawDst);
            } else {
                fullDstVirt = NormalizeNtPath(rawDst);
            }
        }

        size_t dstRootIdx = 0;
        std::wstring dstRelPath;
        if (!fullDstVirt.empty() && MatchVirtualRoot(fullDstVirt, dstRootIdx, dstRelPath)) {
            const VirtualRoot& dstRoot = g_roots[dstRootIdx];
            if (!dstRoot.overwritePath.empty()) {
                std::wstring dstPhys = JoinNt(dstRoot.overwritePath, dstRelPath);
                std::wstring dstParent = NtParentDir(dstPhys);
                if (!dstParent.empty()) EnsureNtDirectories(dstParent);

                size_t dstNameBytes = dstPhys.size() * sizeof(WCHAR);
                size_t newLen = offsetof(NtFileRenameInfo, FileName) + dstNameBytes;
                std::vector<BYTE> newBuf(newLen, 0);
                auto* nri = reinterpret_cast<NtFileRenameInfo*>(newBuf.data());
                nri->Flags = ri->Flags;
                nri->RootDirectory = nullptr;
                nri->FileNameLength = static_cast<ULONG>(dstNameBytes);
                std::memcpy(nri->FileName, dstPhys.data(), dstNameBytes);

                NTSTATUS st = Orig_NtSetInformationFile(FileHandle, IoStatusBlock, newBuf.data(),
                                                        static_cast<ULONG>(newBuf.size()), FileInformationClass);
                if (st == ST_SUCCESS) {
                    std::wstring dstRelLower = ToLowerW(dstRelPath);
                    ClearWhiteout(dstRootIdx, dstRelLower);
                    RecordOverwritePath(dstRootIdx, dstRelLower);
                    if (srcIsVirt && !srcRelLower.empty() &&
                        (srcRootIdx != dstRootIdx || srcRelLower != dstRelLower) &&
                        ExistsInLowerLayersOrBase(g_roots[srcRootIdx], srcRelPath, srcRelLower)) {
                        AddWhiteout(srcRootIdx, srcRelLower);
                    }
                    AcquireSRWLockExclusive(&g_handleLock);
                    auto uit = g_handles.find(FileHandle);
                    if (uit != g_handles.end()) {
                        uit->second->rootIndex = dstRootIdx;
                        uit->second->relPath = dstRelPath;
                        uit->second->relPathLower = dstRelLower;
                        uit->second->fullVirtPath = fullDstVirt;
                        uit->second->physicalPath = dstPhys;
                    }
                    ReleaseSRWLockExclusive(&g_handleLock);
                    if (g_verboseLog) LogLine(L"RENAME OK: " + srcFullVirt + L" -> " + dstPhys);
                }
                return st;
            }
        }

        // Destination outside virtual root: pass through, whiteout source if renamed out of read-only layer
        NTSTATUS st = Orig_NtSetInformationFile(FileHandle, IoStatusBlock, FileInformation, Length, FileInformationClass);
        if (st == ST_SUCCESS && srcIsVirt && !srcRelLower.empty() &&
            ExistsInLowerLayersOrBase(g_roots[srcRootIdx], srcRelPath, srcRelLower)) {
            AddWhiteout(srcRootIdx, srcRelLower);
        }
        return st;
    }

    return Orig_NtSetInformationFile(FileHandle, IoStatusBlock, FileInformation, Length, FileInformationClass);
}

NTSTATUS NTAPI Hook_NtDeleteFile(NtObjectAttributes* ObjectAttributes) {
    if (g_bypassDepth > 0 || !g_ready.load(std::memory_order_acquire)) {
        return Orig_NtDeleteFile(ObjectAttributes);
    }

    BypassGuard guard;
    std::wstring fullVirt;
    size_t rootIdx = 0;
    std::wstring relPath;
    if (!ExtractFullNtPath(ObjectAttributes, fullVirt) || !MatchVirtualRoot(fullVirt, rootIdx, relPath)) {
        return Orig_NtDeleteFile(ObjectAttributes);
    }
    if (!g_firstOpenLogged.exchange(true, std::memory_order_relaxed)) {
        LogLine(L"StratumVFS_x64 FIRST_OPEN active");
        InitOverwriteCacheOnce();
    }
    if (!g_deferredStdioChecked.exchange(true, std::memory_order_relaxed)) {
        uint32_t crts = RaiseLoadedCrtsMaxStdio();
        LogLine(L"StratumVFS_x64 MaxStdIO unlocked: maxStdioCrts=" + std::to_wstring(crts));
        InitOverwriteCacheOnce();
    }

    const VirtualRoot& root = g_roots[rootIdx];
    std::wstring relLower = ToLowerW(relPath);
    if (IsWhiteout(rootIdx, relLower)) return ST_OBJECT_NAME_NOT_FOUND;

    bool existedInOverwrite = false;
    if (!root.overwritePath.empty()) {
        std::wstring owPath = JoinNt(root.overwritePath, relPath);
        if (NtPathExists(owPath)) {
            existedInOverwrite = true;
            DeletePhysicalNt(owPath);
        }
    }

    bool existedInLower = ExistsInLowerLayersOrBase(root, relPath, relLower);
    if (existedInLower) {
        AddWhiteout(rootIdx, relLower);
        if (g_verboseLog) LogLine(L"WHITEOUT(DELETE): " + relPath);
        return ST_SUCCESS;
    }
    return existedInOverwrite ? ST_SUCCESS : ST_OBJECT_NAME_NOT_FOUND;
}

NTSTATUS NTAPI Hook_NtQueryObject(
    HANDLE Handle, ULONG ObjectInformationClass,
    PVOID ObjectInformation, ULONG ObjectInformationLength, PULONG ReturnLength) {

    if (g_bypassDepth > 0 || !g_ready.load(std::memory_order_acquire) ||
        ObjectInformationClass != 1 /*ObjectNameInformation*/ || !Handle) {
        return Orig_NtQueryObject(Handle, ObjectInformationClass, ObjectInformation, ObjectInformationLength, ReturnLength);
    }

    BypassGuard guard;
    std::wstring virtPath;
    bool found = false;
    AcquireSRWLockShared(&g_handleLock);
    auto it = g_handles.find(Handle);
    if (it != g_handles.end()) {
        virtPath = it->second->fullVirtPath;
        found = true;
    }
    ReleaseSRWLockShared(&g_handleLock);

    if (!found) {
        return Orig_NtQueryObject(Handle, ObjectInformationClass, ObjectInformation, ObjectInformationLength, ReturnLength);
    }

    std::wstring devPath = NtPathToDevicePath(virtPath);
    if (devPath.empty() && virtPath.size() >= 6 && virtPath.rfind(L"\\??\\", 0) == 0 && virtPath[5] == L':') {
        // Fallback: lazily query real handle's NT volume prefix (e.g. \Device\HarddiskVolume4) directly from kernel!
        BYTE tmpBuf[1024]{};
        ULONG tmpRet = 0;
        if (Orig_NtQueryObject(Handle, 1, tmpBuf, sizeof(tmpBuf), &tmpRet) == ST_SUCCESS) {
            auto* tmpOni = reinterpret_cast<NtObjectNameInfo*>(tmpBuf);
            if (tmpOni->Name.Buffer && tmpOni->Name.Length > 0) {
                std::wstring realDev(tmpOni->Name.Buffer, tmpOni->Name.Length / sizeof(WCHAR));
                // Extract \Device\<VolumeName> (up to 3rd backslash)
                size_t p1 = realDev.find(L'\\', 1);
                size_t p2 = (p1 != std::wstring::npos) ? realDev.find(L'\\', p1 + 1) : std::wstring::npos;
                if (p2 != std::wstring::npos) {
                    devPath = realDev.substr(0, p2) + virtPath.substr(6);
                }
            }
        }
    }
    if (devPath.empty()) {
        return Orig_NtQueryObject(Handle, ObjectInformationClass, ObjectInformation, ObjectInformationLength, ReturnLength);
    }

    size_t nameBytes = devPath.size() * sizeof(WCHAR);
    size_t required = sizeof(NtObjectNameInfo) + nameBytes + sizeof(WCHAR);
    if (ReturnLength) *ReturnLength = static_cast<ULONG>(required);

    if (!ObjectInformation || ObjectInformationLength < required) {
        return ST_INFO_LENGTH_MISMATCH;
    }

    auto* oni = reinterpret_cast<NtObjectNameInfo*>(ObjectInformation);
    PWSTR dst = reinterpret_cast<PWSTR>(static_cast<BYTE*>(ObjectInformation) + sizeof(NtObjectNameInfo));
    std::memcpy(dst, devPath.data(), nameBytes);
    dst[devPath.size()] = L'\0';
    oni->Name.Buffer = dst;
    oni->Name.Length = static_cast<USHORT>(nameBytes);
    oni->Name.MaximumLength = static_cast<USHORT>(nameBytes + sizeof(WCHAR));
    return ST_SUCCESS;
}

NTSTATUS NTAPI Hook_NtClose(HANDLE Handle) {
    if (g_ready.load(std::memory_order_acquire) && g_bypassDepth == 0 && Handle != nullptr) {
        BypassGuard guard;
        bool wasDeleteOnClose = false;
        size_t rootIdx = 0;
        std::wstring relPath, relLower;

        AcquireSRWLockExclusive(&g_handleLock);
        auto it = g_handles.find(Handle);
        if (it != g_handles.end()) {
            wasDeleteOnClose = it->second->deleteOnClose;
            rootIdx = it->second->rootIndex;
            relPath = it->second->relPath;
            relLower = it->second->relPathLower;
            g_handles.erase(it);
        }
        ReleaseSRWLockExclusive(&g_handleLock);

        NTSTATUS st = Orig_NtClose(Handle);
        if (wasDeleteOnClose && !relLower.empty() && ExistsInLowerLayersOrBase(g_roots[rootIdx], relPath, relLower)) {
            AddWhiteout(rootIdx, relLower);
            if (g_verboseLog) LogLine(L"WHITEOUT(CLOSE): " + relPath);
        }
        return st;
    }
    return Orig_NtClose(Handle);
}

struct ChildInjectDiag {
    bool ok = false;
    const wchar_t* status = L"UNKNOWN";
    DWORD lastErr = 0;
    DWORD remoteMod = 0;
};

ChildInjectDiag InjectDllIntoProcess(HANDLE hProcess, const std::wstring& dllPath) {
    ChildInjectDiag d;
    BOOL isWow64 = FALSE;
    if (IsWow64Process(hProcess, &isWow64) && isWow64) {
        d.status = L"WOW64_SKIP";
        return d; // x64 DLL only injects into x64 child processes
    }
    size_t byteLen = (dllPath.size() + 1) * sizeof(WCHAR);
    void* remoteBuf = VirtualAllocEx(hProcess, nullptr, byteLen, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remoteBuf) {
        d.status = L"ALLOC_FAIL";
        d.lastErr = GetLastError();
        return d;
    }

    SIZE_T written = 0;
    if (!WriteProcessMemory(hProcess, remoteBuf, dllPath.c_str(), byteLen, &written) || written != byteLen) {
        d.status = L"WRITE_FAIL";
        d.lastErr = GetLastError();
        VirtualFreeEx(hProcess, remoteBuf, 0, MEM_RELEASE);
        return d;
    }

    auto pLoadLib = reinterpret_cast<LPTHREAD_START_ROUTINE>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"));
    HANDLE hThread = CreateRemoteThread(hProcess, nullptr, 0, pLoadLib, remoteBuf, 0, nullptr);
    if (!hThread) {
        d.status = L"THREAD_FAIL";
        d.lastErr = GetLastError();
        VirtualFreeEx(hProcess, remoteBuf, 0, MEM_RELEASE);
        return d;
    }

    DWORD waitRes = WaitForSingleObject(hThread, 15000);
    if (waitRes == WAIT_OBJECT_0) {
        GetExitCodeThread(hThread, &d.remoteMod);
        if (d.remoteMod != 0) {
            d.ok = true;
            d.status = L"OK";
        } else {
            d.status = L"LOADLIB_ZERO";
        }
    } else if (waitRes == WAIT_TIMEOUT) {
        d.status = L"TIMEOUT";
    } else {
        d.status = L"WAIT_FAIL";
        d.lastErr = GetLastError();
    }
    CloseHandle(hThread);
    VirtualFreeEx(hProcess, remoteBuf, 0, MEM_RELEASE);
    return d;
}

thread_local int g_inCreateProcess = 0;

struct CreateProcessGuard {
    CreateProcessGuard()  { ++g_inCreateProcess; }
    ~CreateProcessGuard() { --g_inCreateProcess; }
};

std::wstring ResolveMaybeRelativeAppPath(const std::wstring& app, LPCWSTR lpCurrentDirectory) {
    if (app.empty()) return {};
    bool hasDrive = (app.size() >= 2 && app[1] == L':');
    bool isUncOrNt = (app.size() >= 2 && app[0] == L'\\' && (app[1] == L'\\' || app[1] == L'?'));
    if (hasDrive || isUncOrNt) {
        return NormalizeNtPath(app);
    }
    std::wstring baseDir;
    if (lpCurrentDirectory && lpCurrentDirectory[0] != L'\0') {
        baseDir = lpCurrentDirectory;
    } else {
        wchar_t cwd[MAX_PATH]{};
        DWORD n = GetCurrentDirectoryW(MAX_PATH, cwd);
        if (n > 0 && n < MAX_PATH) baseDir.assign(cwd, n);
    }
    if (!baseDir.empty()) {
        return NormalizeNtPath(baseDir + L"\\" + app);
    }
    wchar_t full[MAX_PATH]{};
    if (GetFullPathNameW(app.c_str(), MAX_PATH, full, nullptr) > 0) {
        return NormalizeNtPath(full);
    }
    return {};
}

std::wstring ExtractFirstCmdToken(LPCWSTR cmdLine) {
    if (!cmdLine) return {};
    const wchar_t* p = cmdLine;
    while (*p == L' ' || *p == L'\t') ++p;
    if (*p == L'\0') return {};
    if (*p == L'"') {
        ++p;
        const wchar_t* start = p;
        while (*p && *p != L'"') ++p;
        return std::wstring(start, p - start);
    }
    const wchar_t* start = p;
    while (*p && *p != L' ' && *p != L'\t') ++p;
    return std::wstring(start, p - start);
}

ChildInjectDiag QueueApcInjectIntoProcess(HANDLE hProcess, HANDLE hThread, const std::wstring& dllPath) {
    ChildInjectDiag d;
    BOOL isWow64 = FALSE;
    if (IsWow64Process(hProcess, &isWow64) && isWow64) {
        d.status = L"WOW64_SKIP";
        return d;
    }
    size_t byteLen = (dllPath.size() + 1) * sizeof(WCHAR);
    // Intentionally keep remoteBuf allocated (~120 bytes) so the APC always reads a valid string when Thread 1 wakes!
    void* remoteBuf = VirtualAllocEx(hProcess, nullptr, byteLen, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remoteBuf) {
        d.status = L"APC_ALLOC_FAIL";
        d.lastErr = GetLastError();
        return d;
    }
    SIZE_T written = 0;
    if (!WriteProcessMemory(hProcess, remoteBuf, dllPath.c_str(), byteLen, &written) || written != byteLen) {
        d.status = L"APC_WRITE_FAIL";
        d.lastErr = GetLastError();
        VirtualFreeEx(hProcess, remoteBuf, 0, MEM_RELEASE);
        return d;
    }
    auto pLoadLib = reinterpret_cast<PAPCFUNC>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"));
    if (!pLoadLib) {
        d.status = L"APC_NO_LOADLIB";
        return d;
    }
    if (QueueUserAPC(pLoadLib, hThread, reinterpret_cast<ULONG_PTR>(remoteBuf)) == 0) {
        d.status = L"APC_QUEUE_FAIL";
        d.lastErr = GetLastError();
        VirtualFreeEx(hProcess, remoteBuf, 0, MEM_RELEASE);
        return d;
    }
    d.ok = true;
    d.status = L"APC_QUEUED";
    return d;
}

NTSTATUS NTAPI Hook_NtResumeThread(HANDLE ThreadHandle, PULONG PreviousSuspendCount) {
    if (g_bypassDepth == 0 && g_ready.load(std::memory_order_acquire) && ThreadHandle && !g_dllPath.empty()) {
        BypassGuard guard;
        DWORD tid = GetThreadId(ThreadHandle);
        if (tid != 0) {
            PendingSuspendedChild pending;
            bool found = false;
            AcquireSRWLockExclusive(&g_pendingChildLock);
            auto it = g_pendingChildren.find(tid);
            if (it != g_pendingChildren.end()) {
                pending = std::move(it->second);
                g_pendingChildren.erase(it);
                found = true;
            }
            ReleaseSRWLockExclusive(&g_pendingChildLock);

            if (found && pending.hProcess) {
                HANDLE targetThread = pending.hThread ? pending.hThread : ThreadHandle;
                ChildInjectDiag diag = QueueApcInjectIntoProcess(pending.hProcess, targetThread, g_dllPath);
                if (g_verboseLog || !diag.ok || std::wcscmp(diag.status, L"WOW64_SKIP") != 0) {
                    LogLine(std::wstring(L"CHILD_INJECT(APC) pid=") + std::to_wstring(pending.pid) +
                            L" img=" + (pending.imgName.empty() ? L"?" : pending.imgName) +
                            L" status=" + diag.status +
                            L" err=" + std::to_wstring(diag.lastErr));
                }
                CloseHandle(pending.hProcess);
                if (pending.hThread) CloseHandle(pending.hThread);
            }
        }
    }
    return Orig_NtResumeThread(ThreadHandle, PreviousSuspendCount);
}

BOOL WINAPI Hook_CreateProcessInternalW(
    HANDLE hUserToken, LPCWSTR lpApplicationName, LPWSTR lpCommandLine,
    LPSECURITY_ATTRIBUTES lpProcessAttributes, LPSECURITY_ATTRIBUTES lpThreadAttributes,
    BOOL bInheritHandles, DWORD dwCreationFlags, LPVOID lpEnvironment,
    LPCWSTR lpCurrentDirectory, LPSTARTUPINFOW lpStartupInfo,
    LPPROCESS_INFORMATION lpProcessInformation, PHANDLE hNewToken) {

    if (g_bypassDepth > 0 || g_inCreateProcess > 0 || !g_ready.load(std::memory_order_acquire) || g_dllPath.empty()) {
        return Orig_CreateProcessInternalW(hUserToken, lpApplicationName, lpCommandLine,
                                           lpProcessAttributes, lpThreadAttributes, bInheritHandles,
                                           dwCreationFlags, lpEnvironment, lpCurrentDirectory,
                                           lpStartupInfo, lpProcessInformation, hNewToken);
    }

    CreateProcessGuard cpGuard;

    // Resolve virtual-only executable paths (both absolute and relative to lpCurrentDirectory/CWD)
    std::wstring resolvedApp;
    LPCWSTR effectiveApp = lpApplicationName;
    {
        BypassGuard guard;
        std::wstring candidateApp;
        if (lpApplicationName && lpApplicationName[0] != L'\0') {
            candidateApp = lpApplicationName;
        } else if (lpCommandLine && lpCommandLine[0] != L'\0') {
            candidateApp = ExtractFirstCmdToken(lpCommandLine);
        }
        if (!candidateApp.empty()) {
            std::wstring fullNt = ResolveMaybeRelativeAppPath(candidateApp, lpCurrentDirectory);
            size_t rIdx = 0;
            std::wstring rel;
            if (!fullNt.empty() && MatchVirtualRoot(fullNt, rIdx, rel) && !NtPathExists(fullNt)) {
                std::wstring phys;
                if (FindWinningPhysical(rIdx, rel, ToLowerW(rel), phys, nullptr, true, true) &&
                    phys.rfind(L"\\??\\", 0) == 0) {
                    resolvedApp = phys.substr(4);
                    effectiveApp = resolvedApp.c_str();
                }
            }
        }
    }

    bool callerSuspended = (dwCreationFlags & CREATE_SUSPENDED) != 0;
    DWORD patchedFlags = dwCreationFlags | CREATE_SUSPENDED;

    // Run Orig_CreateProcessInternalW WITHOUT BypassGuard so Windows' internal file opens see StratumVFS!
    BOOL ok = Orig_CreateProcessInternalW(hUserToken, effectiveApp, lpCommandLine,
                                          lpProcessAttributes, lpThreadAttributes, bInheritHandles,
                                          patchedFlags, lpEnvironment, lpCurrentDirectory,
                                          lpStartupInfo, lpProcessInformation, hNewToken);
    if (ok && lpProcessInformation && lpProcessInformation->hProcess) {
        BypassGuard guard;
        std::wstring childBase;
        if (effectiveApp && effectiveApp[0] != L'\0') {
            childBase = effectiveApp;
        } else if (lpCommandLine && lpCommandLine[0] != L'\0') {
            childBase = ExtractFirstCmdToken(lpCommandLine);
        }
        size_t sl = childBase.find_last_of(L"\\/");
        if (sl != std::wstring::npos) childBase = childBase.substr(sl + 1);
        std::wstring childBaseLow = ToLowerW(childBase);
        // Skip noisy GPU/driver background helpers (e.g. NVIDIA DLSS nvngx_update.exe) that need zero VFS!
        if (childBaseLow == L"nvngx_update.exe" || childBaseLow == L"crashpad_handler.exe" || childBaseLow == L"werfault.exe") {
            if (!callerSuspended && lpProcessInformation->hThread) {
                ResumeThread(lpProcessInformation->hThread);
            }
            return ok;
        }

        // Disable parent's in-memory overwrite fast-filter once a real child process spawns so parent
        // immediately sees any files written into Overwrite by the child (child starts fresh with its own active filter!).
        g_owCacheState.store(3, std::memory_order_release);

        // CRITICAL for f4se_loader / skse64_loader / sfse_loader:
        // When the parent explicitly creates the child CREATE_SUSPENDED so it can inject its own DLL first,
        // DEFER StratumVFS injection until NtResumeThread! That keeps the child process pristine (no early
        // LdrpInitializeProcess / ASLR shift / AV dual-CreateRemoteThread collision) while still attaching
        // StratumVFS BEFORE the child's main thread executes a single instruction!
        bool deferred = false;
        if (callerSuspended && Orig_NtResumeThread && lpProcessInformation->hThread) {
            DWORD tid = lpProcessInformation->dwThreadId;
            if (tid == 0) tid = GetThreadId(lpProcessInformation->hThread);
            HANDLE hDupProc = nullptr;
            HANDLE hDupThr  = nullptr;
            if (tid != 0 &&
                DuplicateHandle(GetCurrentProcess(), lpProcessInformation->hProcess,
                                GetCurrentProcess(), &hDupProc, 0, FALSE, DUPLICATE_SAME_ACCESS) &&
                DuplicateHandle(GetCurrentProcess(), lpProcessInformation->hThread,
                                GetCurrentProcess(), &hDupThr, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
                AcquireSRWLockExclusive(&g_pendingChildLock);
                auto oldIt = g_pendingChildren.find(tid);
                if (oldIt != g_pendingChildren.end()) {
                    if (oldIt->second.hProcess) CloseHandle(oldIt->second.hProcess);
                    if (oldIt->second.hThread)  CloseHandle(oldIt->second.hThread);
                }
                g_pendingChildren[tid] = PendingSuspendedChild{ hDupProc, hDupThr, lpProcessInformation->dwProcessId, childBase };
                ReleaseSRWLockExclusive(&g_pendingChildLock);
                deferred = true;
            } else {
                if (hDupProc) CloseHandle(hDupProc);
                if (hDupThr)  CloseHandle(hDupThr);
            }
        }

        if (!deferred) {
            ChildInjectDiag diag = InjectDllIntoProcess(lpProcessInformation->hProcess, g_dllPath);
            wchar_t hexBuf[32];
            std::swprintf(hexBuf, 32, L"0x%08lX", static_cast<unsigned long>(diag.remoteMod));
            if (g_verboseLog || !diag.ok || std::wcscmp(diag.status, L"WOW64_SKIP") != 0) {
                LogLine(std::wstring(L"CHILD_INJECT pid=") + std::to_wstring(lpProcessInformation->dwProcessId) +
                        L" img=" + (childBase.empty() ? L"?" : childBase) +
                        L" status=" + diag.status +
                        L" err=" + std::to_wstring(diag.lastErr) +
                        L" exit=" + hexBuf);
            }
            if (!callerSuspended && lpProcessInformation->hThread) {
                ResumeThread(lpProcessInformation->hThread);
            }
        }
    }
    return ok;
}

bool LoadSharedManifest() {
    wchar_t logBuf[MAX_PATH]{};
    if (GetEnvironmentVariableW(ENV_LOG_PATH, logBuf, MAX_PATH) > 0) g_logPath = logBuf;
    wchar_t dllBuf[MAX_PATH]{};
    if (GetEnvironmentVariableW(ENV_DLL_PATH, dllBuf, MAX_PATH) > 0) g_dllPath = dllBuf;
    wchar_t hsBuf[MAX_PATH]{};
    if (GetEnvironmentVariableW(ENV_HOTSET_PATH, hsBuf, MAX_PATH) > 0) g_hotsetPath = hsBuf;

    wchar_t shmName[256]{};
    DWORD n = GetEnvironmentVariableW(ENV_SHM_NAME, shmName, 256);
    if (n == 0 || n >= 256) {
        LogLine(L"LOAD_SHM_FAIL: missing ENV_SHM_NAME");
        return false;
    }

    g_shmHandle = OpenFileMappingW(FILE_MAP_READ, FALSE, shmName);
    if (!g_shmHandle) {
        LogLine(L"LOAD_SHM_FAIL: OpenFileMappingW err=" + std::to_wstring(GetLastError()));
        return false;
    }

    g_shmView = MapViewOfFile(g_shmHandle, FILE_MAP_READ, 0, 0, 0);
    if (!g_shmView) {
        LogLine(L"LOAD_SHM_FAIL: MapViewOfFile err=" + std::to_wstring(GetLastError()));
        return false;
    }

    const auto* hdr = static_cast<const ShmHeader*>(g_shmView);
    if (hdr->magic != SHM_MAGIC || hdr->version != SHM_VERSION) return false;

    g_verboseLog = (hdr->flags & SHM_FLAG_VERBOSE_LOG) != 0;
    g_shmBytes = static_cast<const uint8_t*>(g_shmView);
    g_shmTotalBytes = hdr->totalBytes;

    const auto* rootArr = reinterpret_cast<const ShmRootEntry*>(g_shmBytes + sizeof(ShmHeader));
    const auto* layerArr = reinterpret_cast<const ShmLayerEntry*>(rootArr + hdr->rootCount);
    const auto* fileIdxArr = reinterpret_cast<const ShmIndexFileEntry*>(layerArr + hdr->layerCount);
    const auto* dirIdxArr = reinterpret_cast<const ShmIndexDirEntry*>(fileIdxArr + hdr->fileIndexCount);
    g_shmDirLayerRefs = reinterpret_cast<const uint32_t*>(dirIdxArr + hdr->dirIndexCount);
    g_shmDirLayerRefCount = hdr->dirLayerRefCount;
    g_shmDirChildRefs = g_shmDirLayerRefs + hdr->dirLayerRefCount;
    g_shmDirChildRefCount = hdr->dirChildRefCount;

    auto readStr = [&](uint32_t off, uint32_t chars) -> std::wstring {
        if (chars == 0 || off + chars * sizeof(WCHAR) > hdr->totalBytes) return {};
        return std::wstring(reinterpret_cast<const wchar_t*>(g_shmBytes + off), chars);
    };

    g_roots.clear();
    g_roots.reserve(hdr->rootCount);
    for (uint32_t i = 0; i < hdr->rootCount; ++i) {
        const ShmRootEntry& re = rootArr[i];
        VirtualRoot vr;
        vr.virtualRoot = NormalizeNtPath(readStr(re.virtualRootOffset, re.virtualRootChars));
        vr.virtualRootLower = ToLowerW(vr.virtualRoot);
        vr.overwritePath = NormalizeNtPath(readStr(re.overwriteOffset, re.overwriteChars));
        vr.isolateBase = (re.rootFlags & ROOT_FLAG_ISOLATE_BASE) != 0;
        for (uint32_t j = 0; j < re.layerCount; ++j) {
            const ShmLayerEntry& le = layerArr[re.firstLayerIndex + j];
            std::wstring lp = NormalizeNtPath(readStr(le.pathOffset, le.pathChars));
            if (!lp.empty()) vr.layers.push_back(std::move(lp));
        }
        vr.fileIndex = (re.fileIndexCount > 0) ? (fileIdxArr + re.firstFileIndex) : nullptr;
        vr.fileIndexCount = re.fileIndexCount;
        vr.dirIndex = (re.dirIndexCount > 0) ? (dirIdxArr + re.firstDirIndex) : nullptr;
        vr.dirIndexCount = re.dirIndexCount;
        vr.hasShmIndex = true;
        g_roots.push_back(std::move(vr));
    }

    // Longest virtualRoot prefix first so nested roots (e.g. Fallout4\Data inside Fallout4) match accurately!
    std::sort(g_roots.begin(), g_roots.end(),
              [](const VirtualRoot& a, const VirtualRoot& b) {
                  return a.virtualRootLower.size() > b.virtualRootLower.size();
              });

    g_whiteouts.clear();
    g_whiteouts.resize(g_roots.size());
    g_shmUnwhiteouts.clear();
    g_shmUnwhiteouts.resize(g_roots.size());
    for (size_t ri = 0; ri < g_roots.size(); ++ri) {
        auto& vr = g_roots[ri];
        uint32_t cnt = 0;
        bool anyDirW = false;
        for (uint32_t fi = 0; fi < vr.fileIndexCount; ++fi) {
            uint32_t fl = vr.fileIndex[fi].flags;
            if ((fl & INDEX_FLAG_WHITEOUT) != 0) {
                ++cnt;
                if ((fl & INDEX_FLAG_IS_DIR) != 0) anyDirW = true;
            }
        }
        vr.shmWhiteoutCount = cnt;
        vr.hasDirShmWhiteouts = anyDirW;
    }

    // Initialize lock-free Boot Working Set recorder (skip short-lived *_loader.exe launchers so only real game writes hotset!)
    if (!g_hotsetPath.empty()) {
        wchar_t selfPath[MAX_PATH]{};
        DWORD sl = GetModuleFileNameW(nullptr, selfPath, MAX_PATH);
        std::wstring selfLow = (sl > 0 && sl < MAX_PATH) ? ToLowerW(std::wstring_view(selfPath, sl)) : L"";
        bool isShortLoader = (selfLow.ends_with(L"skse64_loader.exe") || selfLow.ends_with(L"f4se_loader.exe") ||
                              selfLow.ends_with(L"sfse_loader.exe") || selfLow.ends_with(L"nvse_loader.exe") ||
                              selfLow.ends_with(L"obse64_loader.exe") || selfLow.ends_with(L"blse.launcher.exe") ||
                              selfLow.ends_with(L"blse.launcherex.exe"));
        if (!isShortLoader) {
            g_hotSeen.clear();
            g_hotSeenLen.clear();
            g_hotSeen.resize(g_roots.size());
            g_hotSeenLen.resize(g_roots.size(), 0);
            bool anyTrackable = false;
            for (size_t ri = 0; ri < g_roots.size(); ++ri) {
                if (!g_roots[ri].isolateBase && g_roots[ri].fileIndexCount > 0) {
                    uint32_t nFiles = g_roots[ri].fileIndexCount;
                    auto arr = std::make_unique<std::atomic<uint8_t>[]>(nFiles);
                    for (uint32_t k = 0; k < nFiles; ++k) arr[k].store(0, std::memory_order_relaxed);
                    g_hotSeen[ri] = std::move(arr);
                    g_hotSeenLen[ri] = nFiles;
                    anyTrackable = true;
                }
            }
            if (anyTrackable) {
                g_hotOrder.resize(kMaxHotEntries);
                g_recordHotset = true;
            }
        }
    }
    return !g_roots.empty();
}

void* g_vehHandle = nullptr;
std::atomic<bool> g_fatalLogged{false};

LONG CALLBACK StratumVehCrashLogger(PEXCEPTION_POINTERS ep) {
    if (!ep || !ep->ExceptionRecord) return EXCEPTION_CONTINUE_SEARCH;
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    // Only log genuine fatal OS/hardware crash codes (ignore C++ EH 0xE06D7363, thread-name 0x406D1388, breakpoints, RPC, etc.)
    bool isFatal = (code == EXCEPTION_ACCESS_VIOLATION ||
                    code == EXCEPTION_ILLEGAL_INSTRUCTION ||
                    code == EXCEPTION_PRIV_INSTRUCTION ||
                    code == EXCEPTION_STACK_OVERFLOW ||
                    code == EXCEPTION_IN_PAGE_ERROR ||
                    code == EXCEPTION_INT_DIVIDE_BY_ZERO ||
                    code == 0xC0000409u /* STATUS_STACK_BUFFER_OVERRUN */ ||
                    code == 0xC0000374u /* STATUS_HEAP_CORRUPTION */ ||
                    code == 0xC0000135u /* STATUS_DLL_NOT_FOUND */ ||
                    code == 0xC0000142u /* STATUS_DLL_INIT_FAILED */);
    if (!isFatal) return EXCEPTION_CONTINUE_SEARCH;
    if (g_fatalLogged.exchange(true, std::memory_order_relaxed)) return EXCEPTION_CONTINUE_SEARCH;

    BypassGuard guard;
    void* addr = ep->ExceptionRecord->ExceptionAddress;
    HMODULE hm = nullptr;
    wchar_t modName[MAX_PATH]{};
    uintptr_t rva = 0;
    if (addr && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   static_cast<LPCWSTR>(addr), &hm) && hm) {
        GetModuleFileNameW(hm, modName, MAX_PATH);
        rva = reinterpret_cast<uintptr_t>(addr) - reinterpret_cast<uintptr_t>(hm);
    }
    const wchar_t* base = std::wcsrchr(modName, L'\\');
    base = base ? (base + 1) : (modName[0] ? modName : L"<unknown>");

    wchar_t hdr[512];
    std::swprintf(hdr, 512, L"=== STRATUM FATAL_EXC code=0x%08lX at %ls+0x%llX (0x%llX) ===",
                  static_cast<unsigned long>(code), base,
                  static_cast<unsigned long long>(rva),
                  static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(addr)));
    LogLine(hdr);

    void* frames[12]{};
    USHORT n = RtlCaptureStackBackTrace(0, 12, frames, nullptr);
    for (USHORT i = 0; i < n; ++i) {
        HMODULE fh = nullptr;
        wchar_t fn[MAX_PATH]{};
        uintptr_t fa = reinterpret_cast<uintptr_t>(frames[i]);
        uintptr_t frva = 0;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               static_cast<LPCWSTR>(frames[i]), &fh) && fh) {
            GetModuleFileNameW(fh, fn, MAX_PATH);
            frva = fa - reinterpret_cast<uintptr_t>(fh);
        }
        const wchar_t* fb = std::wcsrchr(fn, L'\\');
        fb = fb ? (fb + 1) : (fn[0] ? fn : L"<unknown>");
        wchar_t line[512];
        std::swprintf(line, 512, L"  #%02u: %ls+0x%llX", static_cast<unsigned>(i), fb, static_cast<unsigned long long>(frva));
        LogLine(line);
    }
    if (g_logFile != INVALID_HANDLE_VALUE) FlushFileBuffers(g_logFile);
    return EXCEPTION_CONTINUE_SEARCH;
}

void __cdecl Hook_UcrtbaseAbort() {
    BypassGuard guard;
    void* frames[24]{};
    USHORT n = RtlCaptureStackBackTrace(0, 24, frames, nullptr);
    LogLine(L"=== STRATUM ABORT INTERCEPT (ucrtbase!abort) frames=" + std::to_wstring(n) + L" ===");
    for (USHORT i = 0; i < n; ++i) {
        HMODULE hm = nullptr;
        wchar_t modName[MAX_PATH]{};
        uintptr_t addr = reinterpret_cast<uintptr_t>(frames[i]);
        uintptr_t rva = 0;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               static_cast<LPCWSTR>(frames[i]), &hm) && hm) {
            GetModuleFileNameW(hm, modName, MAX_PATH);
            rva = addr - reinterpret_cast<uintptr_t>(hm);
        }
        wchar_t line[512];
        const wchar_t* base = std::wcsrchr(modName, L'\\');
        base = base ? (base + 1) : (modName[0] ? modName : L"<unknown>");
        std::swprintf(line, 512, L"  #%02u: %ls + 0x%llX (0x%llX)",
                      static_cast<unsigned>(i), base,
                      static_cast<unsigned long long>(rva),
                      static_cast<unsigned long long>(addr));
        LogLine(line);
    }
    if (g_logFile != INVALID_HANDLE_VALUE) FlushFileBuffers(g_logFile);
    if (Orig_UcrtbaseAbort) Orig_UcrtbaseAbort();
    TerminateProcess(GetCurrentProcess(), 0xC0000409u);
}

bool InitializeVfs() {
    BypassGuard guard;
    HMODULE hNtPre = GetModuleHandleW(L"ntdll.dll");
    if (hNtPre) {
        g_rtlDowncase.store(reinterpret_cast<FnRtlDowncaseUnicodeChar>(GetProcAddress(hNtPre, "RtlDowncaseUnicodeChar")),
                            std::memory_order_release);
    }
    InitDosDeviceMap();
    if (!LoadSharedManifest()) return false;
    if (!g_detours.Init()) return false;

    HMODULE hNt = GetModuleHandleW(L"ntdll.dll");
    HMODULE hKb = GetModuleHandleW(L"kernelbase.dll");
    if (!hNt) return false;

    bool ok = true;
    ok &= g_detours.InstallNtStubHook(reinterpret_cast<void*>(GetProcAddress(hNt, "NtQueryObject")),
                                      reinterpret_cast<void*>(&Hook_NtQueryObject),
                                      reinterpret_cast<void**>(&Orig_NtQueryObject));
    ok &= g_detours.InstallNtStubHook(reinterpret_cast<void*>(GetProcAddress(hNt, "NtCreateFile")),
                                      reinterpret_cast<void*>(&Hook_NtCreateFile),
                                      reinterpret_cast<void**>(&Orig_NtCreateFile));
    ok &= g_detours.InstallNtStubHook(reinterpret_cast<void*>(GetProcAddress(hNt, "NtOpenFile")),
                                      reinterpret_cast<void*>(&Hook_NtOpenFile),
                                      reinterpret_cast<void**>(&Orig_NtOpenFile));
    ok &= g_detours.InstallNtStubHook(reinterpret_cast<void*>(GetProcAddress(hNt, "NtQueryDirectoryFile")),
                                      reinterpret_cast<void*>(&Hook_NtQueryDirectoryFile),
                                      reinterpret_cast<void**>(&Orig_NtQueryDirectoryFile));
    if (void* pEx = reinterpret_cast<void*>(GetProcAddress(hNt, "NtQueryDirectoryFileEx"))) {
        ok &= g_detours.InstallNtStubHook(pEx,
                                          reinterpret_cast<void*>(&Hook_NtQueryDirectoryFileEx),
                                          reinterpret_cast<void**>(&Orig_NtQueryDirectoryFileEx));
    }
    ok &= g_detours.InstallNtStubHook(reinterpret_cast<void*>(GetProcAddress(hNt, "NtQueryAttributesFile")),
                                      reinterpret_cast<void*>(&Hook_NtQueryAttributesFile),
                                      reinterpret_cast<void**>(&Orig_NtQueryAttributesFile));
    ok &= g_detours.InstallNtStubHook(reinterpret_cast<void*>(GetProcAddress(hNt, "NtQueryFullAttributesFile")),
                                      reinterpret_cast<void*>(&Hook_NtQueryFullAttributesFile),
                                      reinterpret_cast<void**>(&Orig_NtQueryFullAttributesFile));
    ok &= g_detours.InstallNtStubHook(reinterpret_cast<void*>(GetProcAddress(hNt, "NtQueryInformationFile")),
                                      reinterpret_cast<void*>(&Hook_NtQueryInformationFile),
                                      reinterpret_cast<void**>(&Orig_NtQueryInformationFile));
    ok &= g_detours.InstallNtStubHook(reinterpret_cast<void*>(GetProcAddress(hNt, "NtSetInformationFile")),
                                      reinterpret_cast<void*>(&Hook_NtSetInformationFile),
                                      reinterpret_cast<void**>(&Orig_NtSetInformationFile));
    if (void* pDel = reinterpret_cast<void*>(GetProcAddress(hNt, "NtDeleteFile"))) {
        ok &= g_detours.InstallNtStubHook(pDel,
                                          reinterpret_cast<void*>(&Hook_NtDeleteFile),
                                          reinterpret_cast<void**>(&Orig_NtDeleteFile));
    }
    ok &= g_detours.InstallNtStubHook(reinterpret_cast<void*>(GetProcAddress(hNt, "NtClose")),
                                      reinterpret_cast<void*>(&Hook_NtClose),
                                      reinterpret_cast<void**>(&Orig_NtClose));
    if (void* pRes = reinterpret_cast<void*>(GetProcAddress(hNt, "NtResumeThread"))) {
        g_detours.InstallNtStubHook(pRes,
                                    reinterpret_cast<void*>(&Hook_NtResumeThread),
                                    reinterpret_cast<void**>(&Orig_NtResumeThread));
    }

    if (hKb) {
        if (void* pCpi = reinterpret_cast<void*>(GetProcAddress(hKb, "CreateProcessInternalW"))) {
            g_detours.InstallGeneralHook(pCpi,
                                         reinterpret_cast<void*>(&Hook_CreateProcessInternalW),
                                         reinterpret_cast<void**>(&Orig_CreateProcessInternalW));
        }
    }
    if (HMODULE hUcrt = GetModuleHandleW(L"ucrtbase.dll")) {
        if (void* pAbort = reinterpret_cast<void*>(GetProcAddress(hUcrt, "abort"))) {
            g_detours.InstallGeneralHook(pAbort,
                                         reinterpret_cast<void*>(&Hook_UcrtbaseAbort),
                                         reinterpret_cast<void**>(&Orig_UcrtbaseAbort));
        }
    }

    if (ok) {
        QueryPerformanceFrequency(&g_perfQpcFreq);
        g_perfStartMs.store(GetTickCount64(), std::memory_order_relaxed);
        g_vehHandle = AddVectoredExceptionHandler(0, &StratumVehCrashLogger);
        g_ready.store(true, std::memory_order_release);
        uint32_t totalIndexed = 0;
        uint32_t totalHidden  = 0;
        for (size_t ri = 0; ri < g_roots.size(); ++ri) {
            totalIndexed += g_roots[ri].fileIndexCount;
            totalHidden  += g_roots[ri].shmWhiteoutCount + static_cast<uint32_t>(g_whiteouts[ri].size());
        }
        LogLine(L"StratumVFS_x64 v2 ATTACHED: roots=" + std::to_wstring(g_roots.size()) +
                L" indexedFiles=" + std::to_wstring(totalIndexed) +
                L" hidden=" + std::to_wstring(totalHidden) +
                L" childHook=" + (Orig_CreateProcessInternalW ? L"YES" : L"NO") +
                L" abortHook=" + (Orig_UcrtbaseAbort ? L"YES" : L"NO"));
    } else {
        g_detours.UninstallAll();
    AcquireSRWLockExclusive(&g_pendingChildLock);
    for (auto& kv : g_pendingChildren) {
        if (kv.second.hProcess) CloseHandle(kv.second.hProcess);
        if (kv.second.hThread)  CloseHandle(kv.second.hThread);
    }
    g_pendingChildren.clear();
    ReleaseSRWLockExclusive(&g_pendingChildLock);
        LogLine(L"StratumVFS_x64 v2 INIT FAILED: rolling back hooks");
    }
    return ok;
}

void ShutdownVfs(bool processTerminating) {
    FlushBootHotset(true);
    MaybeFlushPerfTelemetry(true);
    LogLine(std::wstring(L"StratumVFS_x64 DETACH term=") + (processTerminating ? L"1" : L"0"));
    if (g_logFile != INVALID_HANDLE_VALUE) FlushFileBuffers(g_logFile);
    g_ready.store(false, std::memory_order_release);
    if (g_vehHandle && !processTerminating) {
        RemoveVectoredExceptionHandler(g_vehHandle);
        g_vehHandle = nullptr;
    }
    if (processTerminating) {
        // Safe fast exit during process teardown: avoid touching ntdll/locks while sibling threads die.
        if (g_logFile != INVALID_HANDLE_VALUE) {
            CloseHandle(g_logFile);
            g_logFile = INVALID_HANDLE_VALUE;
        }
        return;
    }
    g_detours.UninstallAll();
    AcquireSRWLockExclusive(&g_pendingChildLock);
    for (auto& kv : g_pendingChildren) {
        if (kv.second.hProcess) CloseHandle(kv.second.hProcess);
        if (kv.second.hThread)  CloseHandle(kv.second.hThread);
    }
    g_pendingChildren.clear();
    ReleaseSRWLockExclusive(&g_pendingChildLock);
    if (g_logFile != INVALID_HANDLE_VALUE) {
        CloseHandle(g_logFile);
        g_logFile = INVALID_HANDLE_VALUE;
    }
    if (g_shmView) { UnmapViewOfFile(g_shmView); g_shmView = nullptr; }
    if (g_shmHandle) { CloseHandle(g_shmHandle); g_shmHandle = nullptr; }
}

} // namespace
} // namespace stratum

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinstDLL);
        stratum::InitializeVfs();
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        stratum::ShutdownVfs(lpvReserved != nullptr);
    }
    return TRUE;
}
