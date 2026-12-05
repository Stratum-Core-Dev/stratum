#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "../vfs/stratum_ipc.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

struct RootSpec {
    std::wstring virtualRoot;
    std::wstring overwrite;
    std::vector<std::wstring> layers; // highest-priority first
    std::unordered_set<std::wstring> hiddenRelLower; // virtual whiteout masks (e.g. offloaded/merged .ba2)
    bool isolateBase = false;
};

struct IndexedFile {
    std::wstring relLower;
    std::wstring origName;
    uint32_t winningLayer = 0;
    uint32_t flags = 0;
    uint32_t fileAttributes = 0;
    uint64_t fileSize = 0;
    uint64_t creationTime = 0;
    uint64_t lastAccessTime = 0;
    uint64_t lastWriteTime = 0;
};

struct IndexedDir {
    std::wstring relLower;
    std::vector<uint32_t> layerRefs;
    std::vector<uint32_t> childFileRefs;
};

struct RootIndexData {
    std::vector<IndexedFile> files;
    std::vector<IndexedDir> dirs;
};

inline uint64_t FileTimeToU64(const FILETIME& ft) {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | static_cast<uint64_t>(ft.dwLowDateTime);
}

using FnRtlDowncaseUnicodeChar = WCHAR (NTAPI*)(WCHAR);

WCHAR DowncaseUnicodeCharHost(WCHAR c) {
    static FnRtlDowncaseUnicodeChar fn = []() -> FnRtlDowncaseUnicodeChar {
        HMODULE hNt = GetModuleHandleW(L"ntdll.dll");
        return hNt ? reinterpret_cast<FnRtlDowncaseUnicodeChar>(GetProcAddress(hNt, "RtlDowncaseUnicodeChar")) : nullptr;
    }();
    return fn ? fn(c) : static_cast<WCHAR>(std::towlower(c));
}

std::wstring ToLowerW(const std::wstring& s) {
    std::wstring out = s;
    for (wchar_t& c : out) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        else if (c > 127) c = DowncaseUnicodeCharHost(c);
    }
    return out;
}

bool IsDocumentsRootLower(const std::wstring& virtLow, const std::wstring& owLow) {
    if (virtLow.find(L"documents") != std::wstring::npos ||
        virtLow.find(L"saved games") != std::wstring::npos ||
        virtLow.find(L"\\my games\\") != std::wstring::npos ||
        virtLow.find(L"\x0434\x043E\x043A\x0443\x043C\x0435\x043D\x0442\x044B") != std::wstring::npos) {
        return true;
    }
    if (!owLow.empty() && owLow.find(L"\\profile\\documents") != std::wstring::npos) {
        return true;
    }
    return false;
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int need = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (need <= 0) return {};
    std::wstring w(static_cast<size_t>(need), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), need);
    return w;
}

std::wstring TrimW(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'\r' || s[a] == L'\n')) ++a;
    while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == L'\r' || s[b - 1] == L'\n')) --b;
    return s.substr(a, b - a);
}

std::wstring ParentDirOf(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return {};
    return path.substr(0, pos);
}

bool ReadFileUtf8WidePath(const std::wstring& path, std::string& outRaw) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || sz.QuadPart > 64 * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    outRaw.resize(static_cast<size_t>(sz.QuadPart));
    DWORD total = 0;
    while (total < outRaw.size()) {
        DWORD rd = 0;
        if (!ReadFile(h, outRaw.data() + total, static_cast<DWORD>(outRaw.size() - total), &rd, nullptr) || rd == 0) {
            break;
        }
        total += rd;
    }
    CloseHandle(h);
    outRaw.resize(total);
    return true;
}

struct ProfileSessionStats {
    size_t activeForkLayers = 0;
    size_t mutedForkLayers = 0;
    bool forkOverwriteActive = false;
    bool cleanSaveShieldActive = false;
};

// Profile manifest format (.stratum, UTF-8 with full Unicode support):
//   [root]
//   virtual=D:\Game\Data
//   overwrite=D:\Profile\Overwrite
//   fork_overwrite=D:\Profile\ForkOverwrite       (Anti-Rule-11: isolated CoW output when User Fork is active!)
//   isolate=0
//   fork_layer=D:\Profile\user_fork\MyCustomMod   (Anti-Rule-11: ALWAYS mounted above base layers!)
//   layer=D:\Mods\ModHighPriority
//   layer=D:\Mods\ModLowPriority
bool ParseProfile(const std::wstring& path, std::vector<RootSpec>& outRoots, bool cleanBaseMode = false, ProfileSessionStats* outStats = nullptr) {
    std::string raw;
    if (!ReadFileUtf8WidePath(path, raw)) return false;
    if (raw.size() >= 3 && (unsigned char)raw[0] == 0xEF && (unsigned char)raw[1] == 0xBB && (unsigned char)raw[2] == 0xBF) {
        raw.erase(0, 3);
    }
    std::wstring text = Utf8ToWide(raw);
    std::wistringstream iss(text);
    std::wstring line;
    RootSpec* cur = nullptr;
    std::wstring curForkOverwrite;
    std::vector<std::wstring> curForkLayers;
    std::vector<std::wstring> curBaseLayers;
    ProfileSessionStats stats{};

    auto flushLayers = [&]() {
        if (!cur) return;
        cur->layers.clear();
        if (cleanBaseMode) {
            // CLEAN TEST MODE: mute all User Fork layers AND ForkOverwrite so pure Base Pack runs untouched!
            cur->hiddenRelLower.clear();
            stats.mutedForkLayers += curForkLayers.size();
            // Save Shield: protect player's main isolated Documents/Saves from accidental overwrite during Clean Test Mode!
            if (cur->isolateBase && !cur->overwrite.empty()) {
                std::wstring vLow = ToLowerW(cur->virtualRoot);
                std::wstring owLow = ToLowerW(cur->overwrite);
                if (IsDocumentsRootLower(vLow, owLow) || vLow.find(L"docs") != std::wstring::npos) {
                    std::wstring origDocsOw = cur->overwrite;
                    std::wstring shieldDir = origDocsOw + L"_CleanTest";
                    CreateDirectoryW(shieldDir.c_str(), nullptr);
                    cur->overwrite = shieldDir;
                    cur->layers.push_back(origDocsOw); // Read-only fallback so INIs/F4SE stay readable while all new saves go to _CleanTest!
                    stats.cleanSaveShieldActive = true;
                }
            }
            for (auto& bl : curBaseLayers) cur->layers.push_back(std::move(bl));
        } else {
            bool hasFork = !curForkLayers.empty();
            stats.activeForkLayers += curForkLayers.size();
            std::wstring baseOw = cur->overwrite;
            if (hasFork && !curForkOverwrite.empty()) {
                // Route active CoW writes (Pandora/BodySlide/runtime INIs) into isolated ForkOverwrite!
                CreateDirectoryW(curForkOverwrite.c_str(), nullptr);
                cur->overwrite = curForkOverwrite;
                stats.forkOverwriteActive = true;
            }
            cur->layers.reserve(curForkLayers.size() + curBaseLayers.size() + 1);
            // 1. User Fork layers (highest priority)
            for (auto& fl : curForkLayers) cur->layers.push_back(std::move(fl));
            // 2. If ForkOverwrite took over CoW writes, keep Base Overwrite readable directly above Base layers!
            if (hasFork && !curForkOverwrite.empty() && !baseOw.empty()) {
                cur->layers.push_back(baseOw);
            }
            // 3. Base Pack layers
            for (auto& bl : curBaseLayers) cur->layers.push_back(std::move(bl));
        }
        curForkOverwrite.clear();
        curForkLayers.clear();
        curBaseLayers.clear();
    };

    while (std::getline(iss, line)) {
        line = TrimW(line);
        if (line.empty() || line[0] == L'#' || line[0] == L';') continue;
        if (line == L"[root]") {
            flushLayers();
            outRoots.emplace_back();
            cur = &outRoots.back();
            continue;
        }
        if (!cur) continue;
        size_t eq = line.find(L'=');
        if (eq == std::wstring::npos) continue;
        std::wstring k = TrimW(line.substr(0, eq));
        std::wstring v = TrimW(line.substr(eq + 1));
        if (k == L"virtual") cur->virtualRoot = v;
        else if (k == L"overwrite") cur->overwrite = v;
        else if (k == L"fork_overwrite") curForkOverwrite = v;
        else if (k == L"isolate") cur->isolateBase = (v == L"1" || v == L"true");
        else if (k == L"fork_layer") curForkLayers.push_back(v);
        else if (k == L"layer") curBaseLayers.push_back(v);
        else if (k == L"hide") {
            std::wstring hv = ToLowerW(v);
            for (wchar_t& c : hv) if (c == L'/') c = L'\\';
            while (!hv.empty() && hv.front() == L'\\') hv.erase(hv.begin());
            while (!hv.empty() && hv.back() == L'\\')  hv.pop_back();
            if (!hv.empty()) cur->hiddenRelLower.insert(std::move(hv));
        } else if (k == L"hide_file") {
            std::wstring hfPath = v;
            bool isAbs = (hfPath.size() >= 2 && hfPath[1] == L':') ||
                         (hfPath.size() >= 2 && hfPath[0] == L'\\' && hfPath[1] == L'\\');
            if (!isAbs) {
                std::wstring baseDir = ParentDirOf(path);
                if (!baseDir.empty()) hfPath = baseDir + L"\\" + hfPath;
            }
            std::string hfRaw;
            if (ReadFileUtf8WidePath(hfPath, hfRaw)) {
                if (hfRaw.size() >= 3 && (unsigned char)hfRaw[0] == 0xEF && (unsigned char)hfRaw[1] == 0xBB && (unsigned char)hfRaw[2] == 0xBF) {
                    hfRaw.erase(0, 3);
                }
                std::wstring hfW = Utf8ToWide(hfRaw);
                std::wistringstream hiss(hfW);
                std::wstring hln;
                while (std::getline(hiss, hln)) {
                    hln = TrimW(hln);
                    if (hln.empty() || hln[0] == L'#' || hln[0] == L';') continue;
                    std::wstring hv = ToLowerW(hln);
                    for (wchar_t& c : hv) if (c == L'/') c = L'\\';
                    while (!hv.empty() && hv.front() == L'\\') hv.erase(hv.begin());
                    while (!hv.empty() && hv.back() == L'\\')  hv.pop_back();
                    if (!hv.empty()) cur->hiddenRelLower.insert(std::move(hv));
                }
            }
        }
    }
    flushLayers();
    if (outStats) *outStats = stats;
    return !outRoots.empty();
}

void AppendSessionLogHeader(const std::wstring& logPath, bool cleanBase, const ProfileSessionStats& st, bool rebuildNeeded) {
    HANDLE h = CreateFileW(logPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME tm{};
    GetLocalTime(&tm);
    char buf[320];
    int n = std::snprintf(buf, sizeof(buf),
                          "[STRATUM_SESSION] ts=%04u-%02u-%02uT%02u:%02u:%02u clean_base=%d user_fork_active_count=%zu "
                          "user_fork_muted_count=%zu fork_overwrite_active=%d fork_overwrite_needs_rebuild=%d clean_save_shield=%d\r\n",
                          tm.wYear, tm.wMonth, tm.wDay, tm.wHour, tm.wMinute, tm.wSecond,
                          cleanBase ? 1 : 0, st.activeForkLayers, st.mutedForkLayers,
                          st.forkOverwriteActive ? 1 : 0, rebuildNeeded ? 1 : 0, st.cleanSaveShieldActive ? 1 : 0);
    if (n > 0) {
        DWORD wr = 0;
        WriteFile(h, buf, static_cast<DWORD>(n), &wr, nullptr);
    }
    CloseHandle(h);
}

struct LayerFileEntry {
    std::wstring relLower;
    std::wstring origName;
    uint32_t flags = 0;
    uint32_t fileAttributes = 0;
    uint64_t fileSize = 0;
    uint64_t creationTime = 0;
    uint64_t lastAccessTime = 0;
    uint64_t lastWriteTime = 0;
};

struct LayerScanResult {
    std::vector<LayerFileEntry> files;
    std::vector<std::wstring> dirs; // relDirLower (including L"")
};

void WalkLayerDirFlat(const std::wstring& physDir, const std::wstring& relLowerPrefix,
                      LayerScanResult& out) {
    std::wstring pattern = physDir + L"\\*";
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return;

    out.dirs.push_back(relLowerPrefix);

    do {
        if (fd.cFileName[0] == L'.' &&
            (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) {
            continue;
        }
        std::wstring name = fd.cFileName;
        std::wstring nameLow = ToLowerW(name);
        std::wstring childRelLower = relLowerPrefix.empty() ? nameLow : (relLowerPrefix + L"\\" + nameLow);
        bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;

        LayerFileEntry ent;
        ent.relLower       = childRelLower;
        ent.origName       = name;
        ent.flags          = isDir ? stratum::INDEX_FLAG_IS_DIR : 0u;
        ent.fileAttributes = fd.dwFileAttributes;
        ent.fileSize       = isDir ? 0ULL : ((static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | static_cast<uint64_t>(fd.nFileSizeLow));
        ent.creationTime   = FileTimeToU64(fd.ftCreationTime);
        ent.lastAccessTime = FileTimeToU64(fd.ftLastAccessTime);
        ent.lastWriteTime  = FileTimeToU64(fd.ftLastWriteTime);
        out.files.push_back(std::move(ent));

        if (isDir) {
            WalkLayerDirFlat(physDir + L"\\" + name, childRelLower, out);
        }
    } while (FindNextFileW(h, &fd));

    FindClose(h);
}

RootIndexData BuildRootIndex(const RootSpec& root) {
    RootIndexData out;
    if (root.layers.empty() && root.hiddenRelLower.empty()) return out;

    const uint32_t layerCount = static_cast<uint32_t>(root.layers.size());
    std::vector<LayerScanResult> perLayer(layerCount);

    if (layerCount >= 24) {
        size_t hw = std::thread::hardware_concurrency();
        size_t workers = std::min<size_t>(std::max<size_t>(2, hw ? hw : 4), 12);
        if (workers > layerCount) workers = layerCount;
        std::atomic<uint32_t> nextIdx{0};
        std::vector<std::thread> pool;
        pool.reserve(workers);
        for (size_t w = 0; w < workers; ++w) {
            pool.emplace_back([&]() {
                while (true) {
                    uint32_t idx = nextIdx.fetch_add(1, std::memory_order_relaxed);
                    if (idx >= layerCount) break;
                    WalkLayerDirFlat(root.layers[idx], L"", perLayer[idx]);
                }
            });
        }
        for (auto& th : pool) th.join();
    } else {
        for (uint32_t i = 0; i < layerCount; ++i) {
            WalkLayerDirFlat(root.layers[i], L"", perLayer[i]);
        }
    }

    size_t estFiles = root.hiddenRelLower.size();
    size_t estDirs  = 64;
    for (uint32_t i = 0; i < layerCount; ++i) {
        estFiles += perLayer[i].files.size();
        estDirs  += perLayer[i].dirs.size() / 4;
    }

    struct MapFileVal {
        std::wstring origName;
        uint32_t winningLayer = 0;
        uint32_t flags = 0;
        uint32_t fileAttributes = 0;
        uint64_t fileSize = 0;
        uint64_t creationTime = 0;
        uint64_t lastAccessTime = 0;
        uint64_t lastWriteTime = 0;
    };
    std::unordered_map<std::wstring, MapFileVal> fileMap;
    std::unordered_map<std::wstring, std::vector<uint32_t>> dirMap;
    fileMap.reserve(estFiles);
    dirMap.reserve(estDirs);

    // Deterministic priority-order merge (highest priority layer 0 wins!)
    for (uint32_t i = 0; i < layerCount; ++i) {
        auto& lr = perLayer[i];
        for (auto& d : lr.dirs) {
            auto& refs = dirMap[std::move(d)];
            if (refs.empty() || refs.back() != i) refs.push_back(i);
        }
        for (auto& f : lr.files) {
            auto it = fileMap.find(f.relLower);
            if (it == fileMap.end()) {
                MapFileVal mv;
                mv.origName       = std::move(f.origName);
                mv.winningLayer   = i;
                mv.flags          = f.flags;
                mv.fileAttributes = f.fileAttributes;
                mv.fileSize       = f.fileSize;
                mv.creationTime   = f.creationTime;
                mv.lastAccessTime = f.lastAccessTime;
                mv.lastWriteTime  = f.lastWriteTime;
                fileMap.emplace(std::move(f.relLower), std::move(mv));
            }
        }
        lr.dirs.clear();
        lr.files.clear();
    }

    // Inject explicit virtual whiteouts (hide=<relPath>) so StratumVFS_x64.dll hides them across all layers & base dir!
    for (const auto& hr : root.hiddenRelLower) {
        MapFileVal mv;
        mv.winningLayer = 0xFFFFFFFFu;
        mv.flags = stratum::INDEX_FLAG_WHITEOUT;
        fileMap[hr] = std::move(mv);
    }

    out.files.reserve(fileMap.size());
    for (auto& kv : fileMap) {
        IndexedFile inf;
        inf.relLower       = kv.first;
        inf.origName       = std::move(kv.second.origName);
        inf.winningLayer   = kv.second.winningLayer;
        inf.flags          = kv.second.flags;
        inf.fileAttributes = kv.second.fileAttributes;
        inf.fileSize       = kv.second.fileSize;
        inf.creationTime   = kv.second.creationTime;
        inf.lastAccessTime = kv.second.lastAccessTime;
        inf.lastWriteTime  = kv.second.lastWriteTime;
        out.files.push_back(std::move(inf));
    }
    std::sort(out.files.begin(), out.files.end(),
              [](const IndexedFile& a, const IndexedFile& b) { return a.relLower < b.relLower; });

    out.dirs.reserve(dirMap.size());
    for (auto& kv : dirMap) {
        IndexedDir id;
        id.relLower  = kv.first;
        id.layerRefs = std::move(kv.second);
        out.dirs.push_back(std::move(id));
    }
    std::sort(out.dirs.begin(), out.dirs.end(),
              [](const IndexedDir& a, const IndexedDir& b) { return a.relLower < b.relLower; });

    // SHM v3: Precompute direct child file indices for every virtual directory (enables 0-syscall NtQueryDirectoryFile across 4,000+ layers!)
    if (!out.dirs.empty()) {
        std::unordered_map<std::wstring, uint32_t> dirIdxByRel;
        dirIdxByRel.reserve(out.dirs.size() * 2);
        for (uint32_t di = 0; di < static_cast<uint32_t>(out.dirs.size()); ++di) {
            dirIdxByRel.emplace(out.dirs[di].relLower, di);
        }
        for (uint32_t fi = 0; fi < static_cast<uint32_t>(out.files.size()); ++fi) {
            const auto& f = out.files[fi];
            if ((f.flags & stratum::INDEX_FLAG_WHITEOUT) != 0) continue;
            size_t sl = f.relLower.rfind(L'\\');
            std::wstring parentRel = (sl == std::wstring::npos) ? L"" : f.relLower.substr(0, sl);
            auto dit = dirIdxByRel.find(parentRel);
            if (dit != dirIdxByRel.end()) {
                out.dirs[dit->second].childFileRefs.push_back(fi);
            }
        }
    }

    return out;
}

std::vector<uint8_t> SerializeShmV3(const std::vector<RootSpec>& roots,
                                    const std::vector<RootIndexData>& indices,
                                    bool verbose) {
    uint32_t totalLayers = 0;
    uint32_t totalFiles = 0;
    uint32_t totalDirs = 0;
    uint32_t totalDirRefs = 0;
    uint32_t totalChildRefs = 0;

    for (size_t i = 0; i < roots.size(); ++i) {
        totalLayers += static_cast<uint32_t>(roots[i].layers.size());
        totalFiles += static_cast<uint32_t>(indices[i].files.size());
        totalDirs += static_cast<uint32_t>(indices[i].dirs.size());
        for (const auto& d : indices[i].dirs) {
            totalDirRefs += static_cast<uint32_t>(d.layerRefs.size());
            totalChildRefs += static_cast<uint32_t>(d.childFileRefs.size());
        }
    }

    size_t fixedSize = sizeof(stratum::ShmHeader)
                     + roots.size() * sizeof(stratum::ShmRootEntry)
                     + totalLayers * sizeof(stratum::ShmLayerEntry)
                     + totalFiles * sizeof(stratum::ShmIndexFileEntry)
                     + totalDirs * sizeof(stratum::ShmIndexDirEntry)
                     + totalDirRefs * sizeof(uint32_t)
                     + totalChildRefs * sizeof(uint32_t);

    size_t strPoolBytes = 0;
    for (size_t i = 0; i < roots.size(); ++i) {
        strPoolBytes += (roots[i].virtualRoot.size() + 1) * sizeof(wchar_t);
        strPoolBytes += (roots[i].overwrite.size() + 1) * sizeof(wchar_t);
        for (const auto& lp : roots[i].layers) strPoolBytes += (lp.size() + 1) * sizeof(wchar_t);
        for (const auto& f : indices[i].files) {
            strPoolBytes += (f.relLower.size() + 1) * sizeof(wchar_t);
            size_t sl = f.relLower.rfind(L'\\');
            size_t basePos = (sl == std::wstring::npos) ? 0 : (sl + 1);
            if (!f.origName.empty() && f.relLower.compare(basePos, f.relLower.size() - basePos, f.origName) != 0) {
                strPoolBytes += (f.origName.size() + 1) * sizeof(wchar_t);
            }
        }
        for (const auto& d : indices[i].dirs)  strPoolBytes += (d.relLower.size() + 1) * sizeof(wchar_t);
    }

    std::vector<uint8_t> buf;
    buf.reserve(fixedSize + strPoolBytes);
    buf.resize(fixedSize, 0);

    auto appendStr = [&](const std::wstring& s, uint32_t& outOff, uint32_t& outChars) {
        outOff = static_cast<uint32_t>(buf.size());
        outChars = static_cast<uint32_t>(s.size());
        size_t bytes = (s.size() + 1) * sizeof(wchar_t);
        buf.resize(buf.size() + bytes, 0);
        if (!s.empty()) std::memcpy(buf.data() + outOff, s.data(), s.size() * sizeof(wchar_t));
    };

    std::vector<stratum::ShmRootEntry> rEntries(roots.size());
    std::vector<stratum::ShmLayerEntry> lEntries;
    std::vector<stratum::ShmIndexFileEntry> fEntries;
    std::vector<stratum::ShmIndexDirEntry> dEntries;
    std::vector<uint32_t> dRefs;
    std::vector<uint32_t> cRefs;

    lEntries.reserve(totalLayers);
    fEntries.reserve(totalFiles);
    dEntries.reserve(totalDirs);
    dRefs.reserve(totalDirRefs);
    cRefs.reserve(totalChildRefs);

    for (size_t i = 0; i < roots.size(); ++i) {
        const auto& r = roots[i];
        const auto& idx = indices[i];
        auto& re = rEntries[i];
        appendStr(r.virtualRoot, re.virtualRootOffset, re.virtualRootChars);
        appendStr(r.overwrite, re.overwriteOffset, re.overwriteChars);
        re.firstLayerIndex = static_cast<uint32_t>(lEntries.size());
        re.layerCount = static_cast<uint32_t>(r.layers.size());
        re.firstFileIndex = static_cast<uint32_t>(fEntries.size());
        re.fileIndexCount = static_cast<uint32_t>(idx.files.size());
        re.firstDirIndex = static_cast<uint32_t>(dEntries.size());
        re.dirIndexCount = static_cast<uint32_t>(idx.dirs.size());
        re.rootFlags = r.isolateBase ? stratum::ROOT_FLAG_ISOLATE_BASE : 0u;
        re.reserved = 0;

        for (const auto& lp : r.layers) {
            stratum::ShmLayerEntry le{};
            appendStr(lp, le.pathOffset, le.pathChars);
            lEntries.push_back(le);
        }
        for (const auto& f : idx.files) {
            stratum::ShmIndexFileEntry fe{};
            appendStr(f.relLower, fe.relPathOffset, fe.relPathChars);
            size_t sl = f.relLower.rfind(L'\\');
            size_t basePos = (sl == std::wstring::npos) ? 0 : (sl + 1);
            if (f.origName.empty() || f.relLower.compare(basePos, f.relLower.size() - basePos, f.origName) == 0) {
                // Zero-byte suffix aliasing: origName is identical to lowercase suffix of relPathLower!
                fe.origNameOffset = fe.relPathOffset + static_cast<uint32_t>(basePos * sizeof(wchar_t));
                fe.origNameChars  = static_cast<uint32_t>(f.relLower.size() - basePos);
            } else {
                appendStr(f.origName, fe.origNameOffset, fe.origNameChars);
            }
            fe.winningLayerIndex = f.winningLayer;
            fe.flags             = f.flags;
            fe.fileAttributes    = f.fileAttributes;
            fe.reserved0         = 0;
            fe.fileSize          = f.fileSize;
            fe.creationTime      = f.creationTime;
            fe.lastAccessTime    = f.lastAccessTime;
            fe.lastWriteTime     = f.lastWriteTime;
            fEntries.push_back(fe);
        }
        for (const auto& d : idx.dirs) {
            stratum::ShmIndexDirEntry de{};
            appendStr(d.relLower, de.relDirOffset, de.relDirChars);
            de.firstLayerRef = static_cast<uint32_t>(dRefs.size());
            de.layerRefCount = static_cast<uint32_t>(d.layerRefs.size());
            de.firstChildRef = static_cast<uint32_t>(cRefs.size());
            de.childRefCount = static_cast<uint32_t>(d.childFileRefs.size());
            dEntries.push_back(de);
            for (uint32_t ref : d.layerRefs)     dRefs.push_back(ref);
            for (uint32_t ref : d.childFileRefs) cRefs.push_back(ref);
        }
    }

    stratum::ShmHeader hdr{};
    hdr.magic = stratum::SHM_MAGIC;
    hdr.version = stratum::SHM_VERSION;
    hdr.flags = verbose ? stratum::SHM_FLAG_VERBOSE_LOG : 0u;
    hdr.rootCount = static_cast<uint32_t>(rEntries.size());
    hdr.layerCount = static_cast<uint32_t>(lEntries.size());
    hdr.fileIndexCount = static_cast<uint32_t>(fEntries.size());
    hdr.dirIndexCount = static_cast<uint32_t>(dEntries.size());
    hdr.dirLayerRefCount = static_cast<uint32_t>(dRefs.size());
    hdr.dirChildRefCount = static_cast<uint32_t>(cRefs.size());
    hdr.totalBytes = static_cast<uint32_t>(buf.size());

    size_t off = 0;
    auto writeSection = [&](const void* data, size_t bytes) {
        if (bytes > 0) std::memcpy(buf.data() + off, data, bytes);
        off += bytes;
    };
    writeSection(&hdr, sizeof(hdr));
    writeSection(rEntries.data(), rEntries.size() * sizeof(stratum::ShmRootEntry));
    writeSection(lEntries.data(), lEntries.size() * sizeof(stratum::ShmLayerEntry));
    writeSection(fEntries.data(), fEntries.size() * sizeof(stratum::ShmIndexFileEntry));
    writeSection(dEntries.data(), dEntries.size() * sizeof(stratum::ShmIndexDirEntry));
    writeSection(dRefs.data(), dRefs.size() * sizeof(uint32_t));
    writeSection(cRefs.data(), cRefs.size() * sizeof(uint32_t));
    return buf;
}

// ==================== STRATUM ASYNC HYPER-PREWARM ENGINE ====================
// Legitimately warms Windows NTFS/Defender FCB cache + OS Standby Page Cache across 12-16 CPU threads
// in parallel with single-threaded game boot (0 ms launch delay, ZERO antivirus exclusions!).
int ClassifyBootPrewarmWave(const std::wstring& relLow) {
    size_t dot = relLow.rfind(L'.');
    if (dot == std::wstring::npos) return 0;
    std::wstring_view ext(relLow.data() + dot, relLow.size() - dot);
    // Wave 1: Plugins, script extenders, native archives (always touched first at boot across all 12 archetypes)
    if (ext == L".esm" || ext == L".esp" || ext == L".esl" ||
        ext == L".dll" ||
        ext == L".bsa" || ext == L".ba2" || ext == L".archive" || ext == L".pak" || ext == L".bin") {
        return 1;
    }
    // Wave 2: Configs, SPID/KID/BOS/OAR/SkyPatcher/TweakXL/BepInEx/SubModule/BG3/RimWorld manifests
    if (ext == L".ini" || ext == L".json" || ext == L".toml" || ext == L".yaml" || ext == L".yml" ||
        ext == L".xml" || ext == L".cfg" || ext == L".txt" || ext == L".lsx" || ext == L".mod" ||
        ext == L".settings" || ext == L".jsonc" || ext == L".seq") {
        return 2;
    }
    // Wave 3: Hot boot scripts, UI SWFs, animations & materials
    if (ext == L".pex" || ext == L".swf" || ext == L".hkx" || ext == L".tri" || ext == L".bgsm") {
        return 3;
    }
    return 0;
}

struct PrewarmPlan {
    std::vector<std::wstring> paths;
    size_t fromHotset = 0;
    size_t fromHeuristic = 0;
};

PrewarmPlan BuildHyperPrewarmPlan(const std::vector<RootSpec>& roots,
                                  const std::vector<RootIndexData>& indices,
                                  const std::wstring& hotsetPath) {
    PrewarmPlan plan;
    constexpr size_t kMaxPrewarmTotal = 32768;
    constexpr size_t kMaxHeuristicWave = 16000;

    std::vector<std::vector<uint8_t>> queuedBits(roots.size());
    for (size_t ri = 0; ri < roots.size(); ++ri) {
        queuedBits[ri].assign(indices[ri].files.size(), 0);
    }

    auto findFileIdx = [&](size_t ri, const std::wstring& relLow) -> int64_t {
        const auto& vec = indices[ri].files;
        auto it = std::lower_bound(vec.begin(), vec.end(), relLow,
                                   [](const IndexedFile& a, const std::wstring& key) { return a.relLower < key; });
        if (it != vec.end() && it->relLower == relLow) {
            return static_cast<int64_t>(it - vec.begin());
        }
        return -1;
    };

    // Tier 0: Self-learned exact Boot Working Set from previous launch of this profile (in exact boot access order!)
    std::string hsRaw;
    if (!hotsetPath.empty() && ReadFileUtf8WidePath(hotsetPath, hsRaw)) {
        std::istringstream iss(hsRaw);
        std::string line;
        while (std::getline(iss, line) && plan.paths.size() < kMaxPrewarmTotal) {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
            if (line.empty() || line[0] == '#') continue;
            std::wstring relLow = Utf8ToWide(line);
            if (relLow.empty()) continue;
            for (size_t ri = 0; ri < roots.size(); ++ri) {
                if (roots[ri].isolateBase || indices[ri].files.empty()) continue;
                int64_t fi = findFileIdx(ri, relLow);
                if (fi >= 0) {
                    const auto& f = indices[ri].files[static_cast<size_t>(fi)];
                    if ((f.flags & (stratum::INDEX_FLAG_IS_DIR | stratum::INDEX_FLAG_WHITEOUT)) == 0 &&
                        f.winningLayer < roots[ri].layers.size() &&
                        queuedBits[ri][static_cast<size_t>(fi)] == 0) {
                        queuedBits[ri][static_cast<size_t>(fi)] = 1;
                        plan.paths.push_back(roots[ri].layers[f.winningLayer] + L"\\" + f.relLower);
                        ++plan.fromHotset;
                    }
                    break;
                }
            }
        }
    }

    // Tier 1: Universal Multi-Engine Boot Wave (covers 1st launch before hotset exists, AND any newly added mods!)
    std::vector<std::wstring> wave1, wave2, wave3;
    for (size_t ri = 0; ri < roots.size(); ++ri) {
        if (roots[ri].isolateBase) continue;
        const auto& r = roots[ri];
        const auto& files = indices[ri].files;
        for (size_t fi = 0; fi < files.size(); ++fi) {
            if (queuedBits[ri][fi]) continue;
            const auto& f = files[fi];
            if ((f.flags & (stratum::INDEX_FLAG_IS_DIR | stratum::INDEX_FLAG_WHITEOUT)) != 0) continue;
            if (f.winningLayer >= r.layers.size()) continue;
            int w = ClassifyBootPrewarmWave(f.relLower);
            if (w == 1)      wave1.push_back(r.layers[f.winningLayer] + L"\\" + f.relLower);
            else if (w == 2) wave2.push_back(r.layers[f.winningLayer] + L"\\" + f.relLower);
            else if (w == 3 && wave3.size() < 8000) wave3.push_back(r.layers[f.winningLayer] + L"\\" + f.relLower);
        }
        // Also warm top-level Base Data archives/plugins (e.g. Skyrim.esm, Fallout4 - Main.ba2)
        if (!r.virtualRoot.empty()) {
            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileExW((r.virtualRoot + L"\\*").c_str(), FindExInfoBasic, &fd,
                                        FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
                    std::wstring nm = fd.cFileName;
                    if (ClassifyBootPrewarmWave(ToLowerW(nm)) == 1) {
                        wave1.push_back(r.virtualRoot + L"\\" + nm);
                    }
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
        }
    }

    auto appendWave = [&](std::vector<std::wstring>& src) {
        for (auto& p : src) {
            if (plan.paths.size() >= kMaxPrewarmTotal || plan.fromHeuristic >= kMaxHeuristicWave) break;
            plan.paths.push_back(std::move(p));
            ++plan.fromHeuristic;
        }
    };
    appendWave(wave1);
    // When we already have a strong learned hotset (>= 4000 files), don't waste prewarm bandwidth on broad Wave 2/3 guesses!
    if (plan.fromHotset < 4000) {
        appendWave(wave2);
    }
    if (plan.fromHotset < 2000) {
        appendWave(wave3);
    }
    return plan;
}

bool AttachVfsViaApc(HANDLE hProc, HANDLE hMainThread, const std::wstring& dllPath) {
    size_t byteLen = (dllPath.size() + 1) * sizeof(wchar_t);
    // Keep remote path string allocated (~120 bytes) so the queued LoadLibraryW APC reads valid memory on thread resume.
    void* remote = VirtualAllocEx(hProc, nullptr, byteLen, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote) return false;
    SIZE_T wr = 0;
    if (!WriteProcessMemory(hProc, remote, dllPath.c_str(), byteLen, &wr) || wr != byteLen) {
        VirtualFreeEx(hProc, remote, 0, MEM_RELEASE);
        return false;
    }
    auto pLoad = reinterpret_cast<PAPCFUNC>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"));
    if (!pLoad) {
        VirtualFreeEx(hProc, remote, 0, MEM_RELEASE);
        return false;
    }
    if (QueueUserAPC(pLoad, hMainThread, reinterpret_cast<ULONG_PTR>(remote)) == 0) {
        VirtualFreeEx(hProc, remote, 0, MEM_RELEASE);
        return false;
    }
    return true;
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int need = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (need <= 0) return {};
    std::string s(static_cast<size_t>(need), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), need, nullptr, nullptr);
    return s;
}

bool IsStageableScriptExtenderExe(const std::wstring& low) {
    return low == L"f4se_loader.exe" || low == L"skse64_loader.exe" ||
           low == L"sfse_loader.exe" || low == L"nvse_loader.exe" ||
           low == L"obse64_loader.exe" ||
           low == L"bannerlord.blse.standalone.exe" ||
           low == L"bannerlord.blse.launcher.exe" ||
           low == L"bannerlord.blse.launcherex.exe";
}

bool IsStageableRootFileName(const std::wstring& low) {
    if (low.empty() || low[0] == L'.') return false;
    if (low == L"skyrim_default.ini" || low == L"fallout4_default.ini" || low == L"starfield_default.ini" ||
        low == L"high.ini" || low == L"low.ini" || low == L"medium.ini" || low == L"ultra.ini") {
        return false;
    }
    if (IsStageableScriptExtenderExe(low)) return true;
    return low.ends_with(L".dll") || low.ends_with(L".asi") ||
           low.ends_with(L".xml") || low.ends_with(L".ini") ||
           low.ends_with(L".fx")  || low.ends_with(L".cfg") ||
           low.ends_with(L".config");
}

void DeleteFileWithBriefRetry(const std::wstring& p) {
    for (int attempt = 0; attempt < 10; ++attempt) {
        if (DeleteFileW(p.c_str())) return;
        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) return;
        Sleep(80);
    }
}

bool EnsureDirTrackCreated(const std::wstring& dir, std::vector<std::wstring>& createdDirs) {
    DWORD a = GetFileAttributesW(dir.c_str());
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0) return true;
    std::wstring parent = ParentDirOf(dir);
    if (!parent.empty() && parent != dir) {
        if (!EnsureDirTrackCreated(parent, createdDirs)) return false;
    }
    if (CreateDirectoryW(dir.c_str(), nullptr)) {
        createdDirs.push_back(dir);
        return true;
    }
    a = GetFileAttributesW(dir.c_str());
    return (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0);
}

void CleanupStagedManifest(const std::wstring& manifestPath) {
    std::string raw;
    if (!ReadFileUtf8WidePath(manifestPath, raw)) return;
    std::istringstream iss(raw);
    std::string line;
    std::vector<std::wstring> filesToDel;
    std::vector<std::wstring> dirsToDel;
    while (std::getline(iss, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (line.empty()) continue;
        if (line.rfind("DIR:", 0) == 0) {
            std::wstring wp = Utf8ToWide(line.substr(4));
            if (!wp.empty()) dirsToDel.push_back(std::move(wp));
        } else {
            std::wstring wp = Utf8ToWide(line);
            if (!wp.empty()) filesToDel.push_back(std::move(wp));
        }
    }
    for (const auto& fp : filesToDel) DeleteFileWithBriefRetry(fp);
    // Remove created empty directories deepest-first (RemoveDirectoryW is safe: fails if non-empty!)
    for (auto it = dirsToDel.rbegin(); it != dirsToDel.rend(); ++it) {
        RemoveDirectoryW(it->c_str());
    }
    SetFileAttributesW(manifestPath.c_str(), FILE_ATTRIBUTE_NORMAL);
    DeleteFileWithBriefRetry(manifestPath);
}

struct RootStageGuard {
    std::vector<std::wstring> manifests;
    size_t totalStaged = 0;

    void StageForRoots(const std::vector<RootSpec>& roots, const std::wstring& profileDir) {
        // Known boot-time static-import & script-extender preloader directories across engines:
        //  ""                                   -> Bethesda/ENB root (f4se_loader.exe, skse64_loader.exe, d3dx9_42.dll, iphlpapi.dll, xSE PluginPreloader.xml)
        //  "bin\\x64"                           -> REDengine 4 (Cyberpunk 2077 winmm.dll [RED4ext], version.dll + global.ini [CET])
        //  "bin\\x64\\plugins"                  -> Cyberpunk 2077 CET runtime (cyber_engine_tweaks.asi)
        //  "red4ext"                            -> Cyberpunk 2077 RED4ext runtime (RED4ext.dll)
        //  "bin\\Win64_Shipping_Client"         -> Mount & Blade II: Bannerlord BLSE (Bannerlord.BLSE.Standalone.exe + DLLs)
        //  "Binaries\\Win64"                    -> Unreal Engine 4/5 root proxy DLLs
        //  "OblivionRemastered\\Binaries\\Win64"-> Oblivion Remastered OBSE64 (obse64_loader.exe + DLLs)
        static const wchar_t* kStageRelDirs[] = {
            L"",
            L"bin\\x64",
            L"bin\\x64\\plugins",
            L"red4ext",
            L"bin\\Win64_Shipping_Client",
            L"Binaries\\Win64",
            L"OblivionRemastered\\Binaries\\Win64"
        };

        size_t rootIdx = 0;
        for (const auto& r : roots) {
            size_t thisIdx = rootIdx++;
            if (r.isolateBase || r.layers.empty() || r.virtualRoot.empty()) continue;
            std::wstring vLow = ToLowerW(r.virtualRoot);
            std::wstring owLow = ToLowerW(r.overwrite);
            if (vLow.ends_with(L"\\data") || vLow.ends_with(L"\\modules") || vLow.ends_with(L"\\mods") ||
                IsDocumentsRootLower(vLow, owLow) ||
                vLow.find(L"appdata") != std::wstring::npos || vLow.find(L"programdata") != std::wstring::npos) {
                continue;
            }
            DWORD vAttr = GetFileAttributesW(r.virtualRoot.c_str());
            if (vAttr == INVALID_FILE_ATTRIBUTES || (vAttr & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;

            // Recover cleanly if a prior session was terminated by hard power-off (both new profile-dir manifest and legacy root manifest)
            std::wstring legacyManifest = r.virtualRoot + L"\\.stratum_staged_root.txt";
            if (GetFileAttributesW(legacyManifest.c_str()) != INVALID_FILE_ATTRIBUTES) {
                CleanupStagedManifest(legacyManifest);
            }
            std::wstring manifestPath = !profileDir.empty()
                ? (profileDir + L"\\staged_root_manifest_" + std::to_wstring(thisIdx) + L".txt")
                : (r.virtualRoot + L"\\stratum_staged_root.txt");
            if (GetFileAttributesW(manifestPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
                CleanupStagedManifest(manifestPath);
            }

            std::unordered_set<std::wstring> seenRelFiles;
            std::vector<std::wstring> stagedHere;
            std::vector<std::wstring> createdDirs;

            for (const wchar_t* relSub : kStageRelDirs) {
                std::wstring relPrefix = relSub;
                // Only stage into subdirs when either relPrefix is empty or the game has the matching engine binary dir
                if (!relPrefix.empty()) {
                    bool isRedSub = (relPrefix == L"bin\\x64" || relPrefix == L"bin\\x64\\plugins" || relPrefix == L"red4ext");
                    if (isRedSub) {
                        DWORD ba = GetFileAttributesW((r.virtualRoot + L"\\bin\\x64").c_str());
                        if (ba == INVALID_FILE_ATTRIBUTES || (ba & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
                    } else {
                        DWORD ba = GetFileAttributesW((r.virtualRoot + L"\\" + relPrefix).c_str());
                        if (ba == INVALID_FILE_ATTRIBUTES || (ba & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
                    }
                }

                for (const auto& lp : r.layers) {
                    std::wstring srcDir = relPrefix.empty() ? lp : (lp + L"\\" + relPrefix);
                    WIN32_FIND_DATAW fd{};
                    HANDLE h = FindFirstFileW((srcDir + L"\\*").c_str(), &fd);
                    if (h == INVALID_HANDLE_VALUE) continue;
                    do {
                        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                        std::wstring fname = fd.cFileName;
                        std::wstring low = ToLowerW(fname);
                        if (!IsStageableRootFileName(low)) continue;
                        std::wstring relKey = relPrefix.empty() ? low : (ToLowerW(relPrefix) + L"\\" + low);
                        if (!seenRelFiles.insert(relKey).second) continue; // highest-priority layer wins

                        std::wstring dstDir = relPrefix.empty() ? r.virtualRoot : (r.virtualRoot + L"\\" + relPrefix);
                        std::wstring src = srcDir + L"\\" + fname;
                        std::wstring dst = dstDir + L"\\" + fname;
                        // Never overwrite an existing physical Steam or user file!
                        if (GetFileAttributesW(dst.c_str()) != INVALID_FILE_ATTRIBUTES) continue;

                        if (!relPrefix.empty() && !EnsureDirTrackCreated(dstDir, createdDirs)) continue;

                        bool ok = (CreateHardLinkW(dst.c_str(), src.c_str(), nullptr) != FALSE);
                        if (!ok) {
                            ok = (CopyFileW(src.c_str(), dst.c_str(), TRUE) != FALSE);
                        }
                        if (ok) {
                            stagedHere.push_back(dst);
                        }
                    } while (FindNextFileW(h, &fd));
                    FindClose(h);
                }
            }

            if (!stagedHere.empty() || !createdDirs.empty()) {
                std::ostringstream oss;
                for (const auto& s : stagedHere)  oss << WideToUtf8(s) << "\n";
                for (const auto& d : createdDirs) oss << "DIR:" << WideToUtf8(d) << "\n";
                std::string payload = oss.str();
                HANDLE hm = CreateFileW(manifestPath.c_str(), GENERIC_WRITE, 0, nullptr,
                                        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (hm != INVALID_HANDLE_VALUE) {
                    DWORD wr = 0;
                    WriteFile(hm, payload.data(), static_cast<DWORD>(payload.size()), &wr, nullptr);
                    CloseHandle(hm);
                }
                manifests.push_back(manifestPath);
                totalStaged += stagedHere.size();
            }
        }
    }

    void UnstageAll() {
        for (const auto& mp : manifests) {
            CleanupStagedManifest(mp);
        }
        manifests.clear();
        totalStaged = 0;
    }

    ~RootStageGuard() { UnstageAll(); }
};

void EnablePerMonitorDpiAwarenessHost() {
    if (HMODULE hUser = GetModuleHandleW(L"user32.dll")) {
        using FnSetDpiCtx = BOOL (WINAPI*)(HANDLE);
        if (auto fn = reinterpret_cast<FnSetDpiCtx>(GetProcAddress(hUser, "SetProcessDpiAwarenessContext"))) {
            // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = (DPI_AWARENESS_CONTEXT)-4
            fn(reinterpret_cast<HANDLE>(static_cast<intptr_t>(-4)));
        }
    }
}

void EnsureHighDpiCompatEnv() {
    wchar_t buf[512]{};
    DWORD n = GetEnvironmentVariableW(L"__COMPAT_LAYER", buf, 512);
    std::wstring cur = (n > 0 && n < 512) ? std::wstring(buf, n) : L"";
    std::wstring low = ToLowerW(cur);
    if (low.find(L"highdpiaware") == std::wstring::npos) {
        if (!cur.empty()) cur += L" ";
        cur += L"HIGHDPIAWARE";
        SetEnvironmentVariableW(L"__COMPAT_LAYER", cur.c_str());
    }
}

void AppendLogLineSimple(const std::wstring& logPath, const std::string& line) {
    if (logPath.empty()) return;
    HANDLE h = CreateFileW(logPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD wr = 0;
    WriteFile(h, line.data(), static_cast<DWORD>(line.size()), &wr, nullptr);
    CloseHandle(h);
}

struct BorderlessEnumCtx {
    std::unordered_set<DWORD> pids;
    std::unordered_map<HWND, int>* lockedCount = nullptr;
    std::wstring logPath;
};

BOOL CALLBACK BorderlessEnumProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<BorderlessEnumCtx*>(lParam);
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;
    if (GetWindow(hwnd, GW_OWNER) != nullptr) return TRUE;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0 || !ctx->pids.count(pid)) return TRUE;

    LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((exStyle & WS_EX_TOOLWINDOW) != 0) return TRUE;

    wchar_t cls[128]{};
    GetClassNameW(hwnd, cls, 128);
    if (wcscmp(cls, L"#32770") == 0 || wcscmp(cls, L"ConsoleWindowClass") == 0) return TRUE;

    RECT rc{};
    if (!GetWindowRect(hwnd, &rc)) return TRUE;
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w < 320 || h < 200) return TRUE; // Ignore tiny helper/overlay windows (e.g. ENB 50x50)

    HMONITOR hMon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hMon, &mi)) return TRUE;

    int monX = mi.rcMonitor.left;
    int monY = mi.rcMonitor.top;
    int monW = mi.rcMonitor.right - mi.rcMonitor.left;
    int monH = mi.rcMonitor.bottom - mi.rcMonitor.top;
    if (monW < 640 || monH < 480) return TRUE;

    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    constexpr LONG_PTR kChromeMask =
        WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU | WS_BORDER | WS_DLGFRAME;
    constexpr LONG_PTR kExChromeMask =
        WS_EX_DLGMODALFRAME | WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_STATICEDGE;

    bool hasChrome = (style & kChromeMask) != 0 || (exStyle & kExChromeMask) != 0;
    bool wrongRect = (std::abs(rc.left - monX) > 2 || std::abs(rc.top - monY) > 2 ||
                      std::abs(w - monW) > 2 || std::abs(h - monH) > 2);

    int& attempts = (*ctx->lockedCount)[hwnd];
    if (!hasChrome && !wrongRect) {
        if (attempts == 0) {
            attempts = -1; // logged clean once
            char logBuf[256];
            int n = std::snprintf(logBuf, sizeof(logBuf),
                                  "[STRATUM_DISPLAY_LOCK] pid=%lu already borderless HWND=0x%llX rect=(%d,%d %dx%d) mon=(%d,%d %dx%d)\r\n",
                                  static_cast<unsigned long>(pid),
                                  static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(hwnd)),
                                  static_cast<int>(rc.left), static_cast<int>(rc.top), w, h, monX, monY, monW, monH);
            if (n > 0) AppendLogLineSimple(ctx->logPath, std::string(logBuf, static_cast<size_t>(n)));
        }
        return TRUE; // Already pixel-perfect borderless on full monitor!
    }

    if (attempts < 0) attempts = 0; // Window reverted after being clean — re-lock!
    if (attempts >= 120) return TRUE; // Avoid infinite loop if a custom driver resists resize
    ++attempts;

    LONG_PTR newStyle   = (style & ~kChromeMask) | WS_POPUP | WS_VISIBLE;
    LONG_PTR newExStyle = (exStyle & ~kExChromeMask);
    SetLastError(0);
    SetWindowLongPtrW(hwnd, GWL_STYLE, newStyle);
    DWORD e1 = GetLastError();
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, newExStyle);
    SetLastError(0);
    // CRITICAL: SWP_ASYNCWINDOWPOS prevents blocking on Fallout4's busy main thread while ENB/mods load!
    BOOL okPos = SetWindowPos(hwnd, HWND_TOP, monX, monY, monW, monH,
                              SWP_FRAMECHANGED | SWP_NOOWNERZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_ASYNCWINDOWPOS);
    DWORD e2 = GetLastError();

    if (attempts == 1) {
        char logBuf[300];
        int n = std::snprintf(logBuf, sizeof(logBuf),
                              "[STRATUM_DISPLAY_LOCK] pid=%lu locked HWND=0x%llX hadChrome=%d prev=(%d,%d %dx%d) -> mon=(%d,%d %dx%d) ok=%d e1=%lu e2=%lu\r\n",
                              static_cast<unsigned long>(pid),
                              static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(hwnd)),
                              hasChrome ? 1 : 0, static_cast<int>(rc.left), static_cast<int>(rc.top), w, h,
                              monX, monY, monW, monH, okPos ? 1 : 0,
                              static_cast<unsigned long>(e1), static_cast<unsigned long>(e2));
        if (n > 0) AppendLogLineSimple(ctx->logPath, std::string(logBuf, static_cast<size_t>(n)));
    }
    return TRUE;
}

void RunBorderlessLockLoop(HANDLE hJob, DWORD rootPid, std::wstring logPath, std::atomic<bool>* stopFlag) {
    std::unordered_map<HWND, int> lockedCounts;
    DWORD selfPid = GetCurrentProcessId();
    auto startTs = std::chrono::steady_clock::now();

    while (!stopFlag->load(std::memory_order_acquire)) {
        BorderlessEnumCtx ctx;
        ctx.lockedCount = &lockedCounts;
        ctx.logPath = logPath;
        if (rootPid != 0 && rootPid != selfPid) ctx.pids.insert(rootPid);

        if (hJob) {
            std::vector<uint8_t> buf(sizeof(JOBOBJECT_BASIC_PROCESS_ID_LIST) + 64 * sizeof(ULONG_PTR));
            DWORD retLen = 0;
            if (QueryInformationJobObject(hJob, JobObjectBasicProcessIdList, buf.data(),
                                          static_cast<DWORD>(buf.size()), &retLen)) {
                auto* list = reinterpret_cast<JOBOBJECT_BASIC_PROCESS_ID_LIST*>(buf.data());
                for (DWORD i = 0; i < list->NumberOfProcessIdsInList; ++i) {
                    DWORD p = static_cast<DWORD>(list->ProcessIdList[i]);
                    if (p != 0 && p != selfPid) ctx.pids.insert(p);
                }
            }
        }

        if (!ctx.pids.empty()) {
            EnumWindows(BorderlessEnumProc, reinterpret_cast<LPARAM>(&ctx));
        }

        auto elapsedSec = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - startTs).count();
        int sleepMs = (elapsedSec < 30) ? 250 : 1500;
        for (int slept = 0; slept < sleepMs && !stopFlag->load(std::memory_order_acquire); slept += 50) {
            Sleep(50);
        }
    }
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    bool verboseLog = true;
    bool waitTree = false;
    bool cleanBase = false;
    bool lockBorderless = false;
    bool prewarmEnabled = true;
    std::wstring customCwd;
    std::wstring customLog;
    std::wstring steamAppId;

    int argIdx = 1;
    while (argIdx < argc && argv[argIdx][0] == L'-') {
        std::wstring flag = argv[argIdx];
        if (flag == L"--quiet") {
            verboseLog = false;
            ++argIdx;
        } else if (flag == L"--wait-tree") {
            waitTree = true;
            ++argIdx;
        } else if (flag == L"--clean-base") {
            cleanBase = true;
            ++argIdx;
        } else if (flag == L"--no-prewarm") {
            prewarmEnabled = false;
            ++argIdx;
        } else if (flag == L"--lock-borderless") {
            lockBorderless = true;
            waitTree = true;
            ++argIdx;
        } else if (flag == L"--cwd" && argIdx + 1 < argc) {
            customCwd = argv[argIdx + 1];
            argIdx += 2;
        } else if (flag == L"--log" && argIdx + 1 < argc) {
            customLog = argv[argIdx + 1];
            argIdx += 2;
        } else if (flag == L"--steam-appid" && argIdx + 1 < argc) {
            steamAppId = argv[argIdx + 1];
            argIdx += 2;
        } else {
            break;
        }
    }

    if (argc - argIdx < 3) {
        std::wcerr << L"Usage: StratumRun.exe [--quiet] [--wait-tree] [--clean-base] [--no-prewarm] [--lock-borderless] [--steam-appid <id>] [--cwd <dir>] [--log <file>] "
                   << L"<profile.stratum> <StratumVFS_x64.dll> <target.exe> [args...]\n";
        return 2;
    }

    if (lockBorderless) {
        EnablePerMonitorDpiAwarenessHost();
        EnsureHighDpiCompatEnv();
    }

    std::wstring profilePath = argv[argIdx++];
    std::wstring dllPath     = argv[argIdx++];
    std::wstring targetExe   = argv[argIdx++];

    std::vector<RootSpec> roots;
    ProfileSessionStats sessionStats{};
    if (!ParseProfile(profilePath, roots, cleanBase, &sessionStats)) {
        std::wcerr << L"Failed to parse profile: " << profilePath << L"\n";
        return 3;
    }

    // OneDrive / redirected Windows Documents safety mirror:
    // If a profile maps %USERPROFILE%\Documents\... while Windows CSIDL_PERSONAL points elsewhere
    // (e.g. OneDrive\Documents), mirror the exact same isolated overwrite root to the real Documents path too!
    {
        std::wstring realDocs;
        if (HMODULE hSh = LoadLibraryW(L"shell32.dll")) {
            using FnShGetFolderPathW = HRESULT (WINAPI*)(HWND, int, HANDLE, DWORD, LPWSTR);
            auto fn = reinterpret_cast<FnShGetFolderPathW>(GetProcAddress(hSh, "SHGetFolderPathW"));
            wchar_t dBuf[MAX_PATH]{};
            if (fn && SUCCEEDED(fn(nullptr, 0x0005 /* CSIDL_PERSONAL */, nullptr, 0, dBuf)) && dBuf[0] != L'\0') {
                realDocs = dBuf;
            }
            FreeLibrary(hSh);
        }
        wchar_t upBuf[MAX_PATH]{};
        DWORD upLen = GetEnvironmentVariableW(L"USERPROFILE", upBuf, MAX_PATH);
        std::wstring defaultDocs = (upLen > 0 && upLen < MAX_PATH) ? (std::wstring(upBuf, upLen) + L"\\Documents") : L"";
        if (!realDocs.empty() && !defaultDocs.empty() && ToLowerW(realDocs) != ToLowerW(defaultDocs)) {
            std::wstring defLow = ToLowerW(defaultDocs);
            std::wstring realLow = ToLowerW(realDocs);
            std::vector<RootSpec> extraRoots;
            for (const auto& r : roots) {
                std::wstring vLow = ToLowerW(r.virtualRoot);
                if (vLow.rfind(defLow + L"\\", 0) == 0) {
                    std::wstring mirrored = realDocs + r.virtualRoot.substr(defaultDocs.size());
                    bool dup = false;
                    for (const auto& ex : roots) {
                        if (ToLowerW(ex.virtualRoot) == ToLowerW(mirrored)) { dup = true; break; }
                    }
                    if (!dup) {
                        RootSpec copy = r;
                        copy.virtualRoot = mirrored;
                        extraRoots.push_back(std::move(copy));
                    }
                } else if (vLow.rfind(realLow + L"\\", 0) == 0) {
                    std::wstring mirrored = defaultDocs + r.virtualRoot.substr(realDocs.size());
                    bool dup = false;
                    for (const auto& ex : roots) {
                        if (ToLowerW(ex.virtualRoot) == ToLowerW(mirrored)) { dup = true; break; }
                    }
                    if (!dup) {
                        RootSpec copy = r;
                        copy.virtualRoot = mirrored;
                        extraRoots.push_back(std::move(copy));
                    }
                }
            }
            for (auto& er : extraRoots) roots.push_back(std::move(er));
        }
    }

    // Virtual Steam AppId context (zero writes to real Steam folder!):
    // Sets SteamAppId + SteamGameId env vars and ensures virtual steam_appid.txt in Game Root overwrite.
    if (!steamAppId.empty()) {
        SetEnvironmentVariableW(L"SteamAppId", steamAppId.c_str());
        SetEnvironmentVariableW(L"SteamGameId", steamAppId.c_str());
        for (const auto& r : roots) {
            if (r.isolateBase || r.virtualRoot.empty() || r.overwrite.empty()) continue;
            std::wstring vLow = ToLowerW(r.virtualRoot);
            std::wstring owLow = ToLowerW(r.overwrite);
            if (vLow.ends_with(L"\\data") || vLow.ends_with(L"\\modules") || vLow.ends_with(L"\\mods") ||
                IsDocumentsRootLower(vLow, owLow) || vLow.find(L"appdata") != std::wstring::npos) {
                continue;
            }
            if (GetFileAttributesW((r.virtualRoot + L"\\steam_appid.txt").c_str()) == INVALID_FILE_ATTRIBUTES) {
                CreateDirectoryW(r.overwrite.c_str(), nullptr);
                std::wstring appIdFile = r.overwrite + L"\\steam_appid.txt";
                std::string narrowId = WideToUtf8(steamAppId);
                HANDLE hf = CreateFileW(appIdFile.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (hf != INVALID_HANDLE_VALUE) {
                    DWORD wr = 0;
                    WriteFile(hf, narrowId.data(), static_cast<DWORD>(narrowId.size()), &wr, nullptr);
                    CloseHandle(hf);
                }
            }
            break;
        }
    }
    if (cleanBase) {
        std::wcout << L"[StratumRun] CLEAN TEST MODE (--clean-base): muted " << sessionStats.mutedForkLayers
                   << L" User Fork layer(s) + ForkOverwrite"
                   << (sessionStats.cleanSaveShieldActive ? L" | Save Shield ACTIVE (_CleanTest)" : L"") << L"\n";
    }

    auto t0 = std::chrono::steady_clock::now();
    std::vector<RootIndexData> indices;
    indices.reserve(roots.size());
    size_t totalLayers = 0, totalFiles = 0, totalDirs = 0;
    for (const auto& r : roots) {
        totalLayers += r.layers.size();
        indices.push_back(BuildRootIndex(r));
        totalFiles += indices.back().files.size();
        totalDirs += indices.back().dirs.size();
    }
    auto t1 = std::chrono::steady_clock::now();
    double indexMs = std::chrono::duration<double, std::milli>(t1 - t0).count();

    std::vector<uint8_t> shmData = SerializeShmV3(roots, indices, verboseLog);
    std::wcout << L"[StratumRun] Indexed " << totalLayers << L" layers, " << totalFiles
               << L" virtual entries, " << totalDirs << L" dirs in " << indexMs
               << L" ms (SHM v3=" << (shmData.size() / 1024) << L" KB)\n";

    std::wstring hotsetPath = profilePath + L".hotset.idx";
    PrewarmPlan prewarmPlan;
    if (prewarmEnabled && totalFiles >= 200) {
        prewarmPlan = BuildHyperPrewarmPlan(roots, indices, hotsetPath);
    }
    // Release host index memory immediately now that SHM v3 + PrewarmPlan are built
    indices.clear();
    indices.shrink_to_fit();

    wchar_t fullDll[MAX_PATH]{};
    GetFullPathNameW(dllPath.c_str(), MAX_PATH, fullDll, nullptr);
    wchar_t fullTarget[MAX_PATH]{};
    GetFullPathNameW(targetExe.c_str(), MAX_PATH, fullTarget, nullptr);

    wchar_t shmName[128]{};
    std::swprintf(shmName, 128, L"Local\\StratumVFS_%lu_%llu", GetCurrentProcessId(), GetTickCount64());

    HANDLE hMap = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                     static_cast<DWORD>(shmData.size()), shmName);
    if (!hMap) {
        std::wcerr << L"CreateFileMappingW failed: " << GetLastError() << L"\n";
        return 4;
    }
    void* view = MapViewOfFile(hMap, FILE_MAP_WRITE, 0, 0, shmData.size());
    if (!view) {
        std::wcerr << L"MapViewOfFile failed: " << GetLastError() << L"\n";
        CloseHandle(hMap);
        return 4;
    }
    std::memcpy(view, shmData.data(), shmData.size());
    shmData.clear();
    shmData.shrink_to_fit();

    SetEnvironmentVariableW(stratum::ENV_SHM_NAME, shmName);
    SetEnvironmentVariableW(stratum::ENV_DLL_PATH, fullDll);
    SetEnvironmentVariableW(stratum::ENV_HOTSET_PATH, hotsetPath.c_str());
    std::wstring effectiveLog;
    if (!customLog.empty()) {
        effectiveLog = customLog;
        SetEnvironmentVariableW(stratum::ENV_LOG_PATH, effectiveLog.c_str());
    } else {
        wchar_t envBuf[1024]{};
        DWORD envLen = GetEnvironmentVariableW(stratum::ENV_LOG_PATH, envBuf, 1024);
        if (envLen > 0 && envLen < 1024) {
            effectiveLog = envBuf;
        } else {
            effectiveLog = profilePath + L".vfs.log";
            SetEnvironmentVariableW(stratum::ENV_LOG_PATH, effectiveLog.c_str());
        }
    }
    std::wstring rebuildMarker = ParentDirOf(profilePath) + L"\\.fork_rebuild_needed.json";
    bool rebuildNeeded = (GetFileAttributesW(rebuildMarker.c_str()) != INVALID_FILE_ATTRIBUTES);
    AppendSessionLogHeader(effectiveLog, cleanBase, sessionStats, rebuildNeeded);

    std::wstring cmdLine = L"\"" + std::wstring(fullTarget) + L"\"";
    for (int i = argIdx; i < argc; ++i) {
        cmdLine += L" ";
        std::wstring a = argv[i];
        if (a.find(L' ') != std::wstring::npos) cmdLine += L"\"" + a + L"\"";
        else cmdLine += a;
    }

    std::wstring workDir = !customCwd.empty() ? customCwd : ParentDirOf(fullTarget);

    // Ephemeral Zero-Copy Root Staging: stage static-import Game-Root DLLs/configs (e.g. d3dx9_42.dll,
    // iphlpapi.dll, xSE PluginPreloader.xml, ENB) via NTFS hardlink BEFORE LdrpInitializeProcess resolves PE imports,
    // then remove cleanly once the entire game process tree exits!
    RootStageGuard rootStager;
    rootStager.StageForRoots(roots, ParentDirOf(profilePath));
    if (rootStager.totalStaged > 0) {
        waitTree = true; // ALWAYS wait for child game process tree before unstaging root DLLs!
        std::wcout << L"[StratumRun] Staged " << rootStager.totalStaged
                   << L" ephemeral Game-Root DLL/cfg file(s) (auto-cleanup on exit)\n";
    }

    HANDLE hJob = nullptr;
    HANDLE hIocp = nullptr;
    if (waitTree) {
        hJob = CreateJobObjectW(nullptr, nullptr);
        hIocp = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1);
        if (hJob && hIocp) {
            JOBOBJECT_ASSOCIATE_COMPLETION_PORT port{};
            port.CompletionKey = hJob;
            port.CompletionPort = hIocp;
            SetInformationJobObject(hJob, JobObjectAssociateCompletionPortInformation, &port, sizeof(port));
        }
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_SHOWNORMAL;
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
    cmdBuf.push_back(L'\0');

    if (!CreateProcessW(fullTarget, cmdBuf.data(), nullptr, nullptr, FALSE,
                        CREATE_SUSPENDED, nullptr,
                        workDir.empty() ? nullptr : workDir.c_str(), &si, &pi)) {
        std::wcerr << L"CreateProcessW failed: " << GetLastError() << L"\n";
        if (hIocp) CloseHandle(hIocp);
        if (hJob) CloseHandle(hJob);
        UnmapViewOfFile(view);
        CloseHandle(hMap);
        return 5;
    }

    bool jobAssigned = false;
    if (hJob) {
        jobAssigned = AssignProcessToJobObject(hJob, pi.hProcess) != FALSE;
    }

    if (!AttachVfsViaApc(pi.hProcess, pi.hThread, fullDll)) {
        std::wcerr << L"AttachVfsViaApc failed!\n";
        TerminateProcess(pi.hProcess, 99);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        if (hIocp) CloseHandle(hIocp);
        if (hJob) CloseHandle(hJob);
        UnmapViewOfFile(view);
        CloseHandle(hMap);
        return 6;
    }

    auto tLaunch = std::chrono::steady_clock::now();
    DWORD rootPid = pi.dwProcessId;
    std::atomic<bool> stopLockWatcher{ false };
    std::thread lockWatcherThread;
    if (lockBorderless) {
        lockWatcherThread = std::thread(RunBorderlessLockLoop, hJob, rootPid, effectiveLog, &stopLockWatcher);
    }

    // Launch game immediately (0 ms delay!), then fire Async Hyper-Prewarm across 12-16 background threads
    // so multi-core Windows Defender FCB cache + OS Standby RAM warm 11x faster ahead of single-threaded game boot!
    ResumeThread(pi.hThread);

    std::atomic<bool> stopPrewarm{ false };
    std::thread prewarmSupervisor;
    if (!prewarmPlan.paths.empty()) {
        prewarmSupervisor = std::thread([plan = std::move(prewarmPlan), effectiveLog, &stopPrewarm]() {
            ULONGLONG pwStart = GetTickCount64();
            size_t hw = std::thread::hardware_concurrency();
            size_t workers = std::min<size_t>(std::max<size_t>(4, hw ? hw : 8), 8);
            if (workers > plan.paths.size()) workers = plan.paths.size();

            std::atomic<size_t> nextIdx{ 0 };
            std::atomic<size_t> warmed{ 0 };
            std::vector<std::thread> pool;
            pool.reserve(workers);
            for (size_t w = 0; w < workers; ++w) {
                pool.emplace_back([&]() {
                    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
                    char buf[4096];
                    while (!stopPrewarm.load(std::memory_order_relaxed)) {
                        size_t i = nextIdx.fetch_add(1, std::memory_order_relaxed);
                        if (i >= plan.paths.size()) break;
                        if ((i & 255u) == 0u && (GetTickCount64() - pwStart) > 25000ULL) break;
                        HANDLE hf = CreateFileW(plan.paths[i].c_str(), GENERIC_READ,
                                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                                nullptr, OPEN_EXISTING,
                                                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
                        if (hf != INVALID_HANDLE_VALUE) {
                            DWORD rd = 0;
                            ReadFile(hf, buf, sizeof(buf), &rd, nullptr);
                            CloseHandle(hf);
                            warmed.fetch_add(1, std::memory_order_relaxed);
                        }
                    }
                });
            }
            for (auto& th : pool) th.join();
            ULONGLONG pwMs = GetTickCount64() - pwStart;
            char logBuf[256];
            int n = std::snprintf(logBuf, sizeof(logBuf),
                                  "[STRATUM_PREWARM] hotset=%zu wave=%zu queued=%zu warmed=%zu threads=%zu elapsedMs=%llu\r\n",
                                  plan.fromHotset, plan.fromHeuristic, plan.paths.size(),
                                  warmed.load(std::memory_order_relaxed), workers,
                                  static_cast<unsigned long long>(pwMs));
            if (n > 0) AppendLogLineSimple(effectiveLog, std::string(logBuf, static_cast<size_t>(n)));
        });
    }

    WaitForSingleObject(pi.hProcess, INFINITE);

    DWORD targetExit = 0;
    GetExitCodeProcess(pi.hProcess, &targetExit);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (waitTree && jobAssigned && hJob && hIocp) {
        DWORD msg = 0;
        ULONG_PTR key = 0;
        LPOVERLAPPED ov = nullptr;
        while (GetQueuedCompletionStatus(hIocp, &msg, &key, &ov, INFINITE)) {
            if (msg == JOB_OBJECT_MSG_ACTIVE_PROCESS_ZERO) break;
        }
    }

    if (prewarmSupervisor.joinable()) {
        stopPrewarm.store(true, std::memory_order_release);
        prewarmSupervisor.join();
    }
    if (lockWatcherThread.joinable()) {
        stopLockWatcher.store(true, std::memory_order_release);
        lockWatcherThread.join();
    }

    auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - tLaunch).count();
    {
        HANDLE h = CreateFileW(effectiveLog.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            char buf[256];
            int n = std::snprintf(buf, sizeof(buf),
                                  "[STRATUM_RUN_END] targetExit=0x%08lX waitTree=%d jobAssigned=%d elapsedMs=%lld\r\n",
                                  static_cast<unsigned long>(targetExit), waitTree ? 1 : 0,
                                  jobAssigned ? 1 : 0, static_cast<long long>(elapsedMs));
            if (n > 0) { DWORD wr = 0; WriteFile(h, buf, static_cast<DWORD>(n), &wr, nullptr); }
            CloseHandle(h);
        }
    }

    if (hIocp) CloseHandle(hIocp);
    if (hJob) CloseHandle(hJob);
    UnmapViewOfFile(view);
    CloseHandle(hMap);
    return static_cast<int>(targetExit);
}
