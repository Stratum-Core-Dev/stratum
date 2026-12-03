#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "collection_autopilot.h"
#include "nexus_client.h"
#include "string_forwarder.h"
#include "../config/config_overlay.h"
#include "../engines/engine_adapter.h"
#include "../engines/runtime_guard.h"
#include "../pack/pack_crypto.h"
#include "../pack/pack_json.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

using namespace stratum::pack;

namespace stratum::nexus {

namespace {

std::string TrimA(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

std::string ToLowerA(const std::string& s) {
    std::string out = s;
    for (char& c : out) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

std::wstring SanitizeFolderW(const std::string& nameUtf8) {
    std::string clean;
    for (unsigned char c : nameUtf8) {
        if (c < 32 || c == '<' || c == '>' || c == ':' || c == '"' || c == '/' || c == '\\' || c == '|' || c == '?' || c == '*') {
            clean.push_back('_');
        } else {
            clean.push_back(static_cast<char>(c));
        }
    }
    clean = TrimA(clean);
    while (!clean.empty() && (clean.back() == '.' || clean.back() == ' ')) clean.pop_back();
    if (clean.empty()) clean = "mod";
    return Utf8ToWide(clean);
}

bool FileExistsLocalW(const std::wstring& path) {
    DWORD a = GetFileAttributesW(ToLongPathW(path).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool DirExistsLocalW(const std::wstring& path) {
    DWORD a = GetFileAttributesW(ToLongPathW(path).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

std::wstring BaseNameW(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? path : path.substr(pos + 1);
}

bool ReadBinaryFileW(const std::wstring& path, std::vector<uint8_t>& out, size_t maxBytes = 512ULL * 1024 * 1024) {
    out.clear();
    HANDLE h = CreateFileW(ToLongPathW(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || static_cast<uint64_t>(sz.QuadPart) > maxBytes) {
        CloseHandle(h);
        return false;
    }
    out.resize(static_cast<size_t>(sz.QuadPart));
    size_t totalRead = 0;
    while (totalRead < out.size()) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(out.size() - totalRead, 64ULL * 1024 * 1024));
        DWORD rd = 0;
        if (!ReadFile(h, out.data() + totalRead, chunk, &rd, nullptr) || rd == 0) {
            CloseHandle(h);
            out.clear();
            return false;
        }
        totalRead += rd;
    }
    CloseHandle(h);
    return true;
}

bool WriteBinaryFileAtomicW(const std::wstring& path, const std::vector<uint8_t>& data) {
    EnsureDirectoriesW(ParentDirW(path));
    std::wstring tmp = path + L".tmp";
    HANDLE h = CreateFileW(ToLongPathW(tmp).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    size_t writtenTotal = 0;
    while (writtenTotal < data.size()) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(data.size() - writtenTotal, 64ULL * 1024 * 1024));
        DWORD wr = 0;
        if (!WriteFile(h, data.data() + writtenTotal, chunk, &wr, nullptr) || wr != chunk) {
            CloseHandle(h);
            DeleteFileW(ToLongPathW(tmp).c_str());
            return false;
        }
        writtenTotal += wr;
    }
    CloseHandle(h);
    if (!MoveFileExW(ToLongPathW(tmp).c_str(), ToLongPathW(path).c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(ToLongPathW(tmp).c_str());
        return false;
    }
    return true;
}

void DeleteDirRecursiveW(const std::wstring& dir) {
    if (!DirExistsLocalW(dir)) return;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(ToLongPathW(dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.cFileName[0] == L'.' &&
                (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
            std::wstring p = dir + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) DeleteDirRecursiveW(p);
            else DeleteFileW(ToLongPathW(p).c_str());
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(ToLongPathW(dir).c_str());
}

bool EndsWithPluginExtW(const std::wstring& name) {
    std::wstring low = ToLowerW(name);
    return low.ends_with(L".esp") || low.ends_with(L".esm") || low.ends_with(L".esl");
}

// ==================== PURE CLEAN-ROOM BZIP2 BIT READER & DECODER ====================
struct BzBitReader {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t bytePos = 0;
    uint32_t bitBuf = 0;
    int bitCount = 0;

    bool ReadBits(int n, uint32_t& out) {
        while (bitCount < n) {
            if (bytePos >= size) return false;
            bitBuf = (bitBuf << 8) | data[bytePos++];
            bitCount += 8;
        }
        bitCount -= n;
        out = (bitBuf >> bitCount) & ((n == 32) ? 0xFFFFFFFFu : ((1u << n) - 1u));
        return true;
    }

    bool ReadBit(uint32_t& out) {
        if (bitCount == 0) {
            if (bytePos >= size) return false;
            bitBuf = data[bytePos++];
            bitCount = 8;
        }
        --bitCount;
        out = (bitBuf >> bitCount) & 1u;
        return true;
    }
};

struct BzHuffTable {
    int minLen = 20;
    int maxLen = 0;
    std::array<int32_t, 24> limit{};
    std::array<int32_t, 24> base{};
    std::array<int32_t, 258> perm{};

    void Build(const std::vector<uint8_t>& lens, int alphaSize) {
        minLen = 20;
        maxLen = 0;
        for (int i = 0; i < alphaSize; ++i) {
            if (lens[i] < minLen) minLen = lens[i];
            if (lens[i] > maxLen) maxLen = lens[i];
        }
        if (maxLen > 20) maxLen = 20;
        if (minLen < 1)  minLen = 1;

        int pp = 0;
        for (int l = minLen; l <= maxLen; ++l) {
            for (int i = 0; i < alphaSize; ++i) {
                if (lens[i] == l) perm[pp++] = i;
            }
        }
        base.fill(0);
        limit.fill(0);
        for (int i = 0; i < alphaSize; ++i) {
            if (lens[i] + 1 < 24) base[lens[i] + 1]++;
        }
        for (int i = 1; i < 23; ++i) base[i] += base[i - 1];
        int32_t vec = 0;
        for (int i = minLen; i <= maxLen; ++i) {
            vec += (base[i + 1] - base[i]);
            limit[i] = vec - 1;
            vec <<= 1;
        }
        for (int i = minLen + 1; i <= maxLen; ++i) {
            base[i] = ((limit[i - 1] + 1) << 1) - base[i];
        }
    }

    bool Decode(BzBitReader& br, int& outSym) const {
        int zn = minLen;
        uint32_t zvecU = 0;
        if (!br.ReadBits(zn, zvecU)) return false;
        int32_t zvec = static_cast<int32_t>(zvecU);
        while (zvec > limit[zn]) {
            ++zn;
            if (zn > maxLen || zn > 20) return false;
            uint32_t b = 0;
            if (!br.ReadBit(b)) return false;
            zvec = (zvec << 1) | static_cast<int32_t>(b);
        }
        int idx = zvec - base[zn];
        if (idx < 0 || idx >= 258) return false;
        outSym = perm[idx];
        return true;
    }
};

int64_t ReadBsdiffOfftIn(const uint8_t* p) {
    int64_t y = static_cast<int64_t>(p[7] & 0x7F);
    for (int i = 6; i >= 0; --i) {
        y = (y << 8) | static_cast<int64_t>(p[i]);
    }
    if (p[7] & 0x80) y = -y;
    return y;
}

// ==================== BINARY TES4 HEADER INSPECTOR ====================
struct Tes4HeaderInfo {
    bool valid = false;
    bool isEsl = false;
    uint32_t flags = 0;
    std::vector<std::string> masters;
};

Tes4HeaderInfo ReadTes4Header(const std::wstring& filePath) {
    Tes4HeaderInfo info;
    HANDLE h = CreateFileW(ToLongPathW(filePath).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return info;

    uint8_t hdr[24]{};
    DWORD rd = 0;
    if (!ReadFile(h, hdr, 24, &rd, nullptr) || rd < 24 || std::memcmp(hdr, "TES4", 4) != 0) {
        CloseHandle(h);
        return info;
    }
    uint32_t dataSz = 0, flags = 0;
    std::memcpy(&dataSz, hdr + 4, 4);
    std::memcpy(&flags,  hdr + 8, 4);
    info.valid = true;
    info.flags = flags;
    info.isEsl = ((flags & 0x200u) != 0) || ToLowerW(filePath).ends_with(L".esl");

    if (dataSz > 0 && dataSz <= 4 * 1024 * 1024) {
        std::vector<uint8_t> buf(dataSz);
        DWORD brd = 0;
        if (ReadFile(h, buf.data(), dataSz, &brd, nullptr) && brd > 0) {
            size_t pos = 0;
            while (pos + 6 <= brd) {
                uint16_t sz = 0;
                std::memcpy(&sz, buf.data() + pos + 4, 2);
                bool isMast = (std::memcmp(buf.data() + pos, "MAST", 4) == 0);
                pos += 6;
                if (pos + sz > brd) break;
                if (isMast && sz > 1) {
                    std::string m(reinterpret_cast<const char*>(buf.data() + pos), sz);
                    while (!m.empty() && m.back() == '\0') m.pop_back();
                    if (!m.empty()) info.masters.push_back(std::move(m));
                }
                pos += sz;
            }
        }
    }
    CloseHandle(h);
    return info;
}

// Full binary TES4 record FormID + signature table inspector:
// Used to:
//   1) Guarantee NO plugin ever receives ESL flag 0x0200 if any self-owned FormID > 0x000FFF (prevents FormID aliasing CTDs!)
//   2) Quarantine outdated / un-compacted translation ESPs whose FormIDs or record signatures diverge from the collection's winning base ESP!
struct PluginFormTableInfo {
    bool valid = false;
    bool isEsm = false;
    bool isEsl = false;
    uint32_t flags = 0;
    uint32_t maxSelfLocalFormId = 0;
    std::unordered_map<uint64_t, uint32_t> forms; // canonical FormID -> 4-byte record signature
};

PluginFormTableInfo InspectPluginFormTable(const std::wstring& filePath) {
    PluginFormTableInfo info;
    std::vector<uint8_t> buf;
    if (!ReadBinaryFileW(filePath, buf, 256ULL * 1024 * 1024) || buf.size() < 24) return info;
    if (std::memcmp(buf.data(), "TES4", 4) != 0) return info;

    uint32_t dataSz = 0, flags = 0;
    std::memcpy(&dataSz, buf.data() + 4, 4);
    std::memcpy(&flags,  buf.data() + 8, 4);
    if (24ULL + dataSz > buf.size()) return info;

    info.valid = true;
    info.flags = flags;
    info.isEsm = (flags & 0x0001u) != 0;
    info.isEsl = ((flags & 0x0200u) != 0) || ToLowerW(filePath).ends_with(L".esl");

    std::vector<uint64_t> masterHashes;
    size_t pos = 24;
    size_t hdrEnd = 24 + static_cast<size_t>(dataSz);
    uint32_t nextXxxx = 0;
    while (pos + 6 <= hdrEnd) {
        uint16_t sz16 = 0;
        std::memcpy(&sz16, buf.data() + pos + 4, 2);
        bool isXxxx = (std::memcmp(buf.data() + pos, "XXXX", 4) == 0);
        bool isMast = (std::memcmp(buf.data() + pos, "MAST", 4) == 0);
        pos += 6;
        uint32_t sz = (nextXxxx > 0) ? nextXxxx : sz16;
        nextXxxx = 0;
        if (pos + sz > hdrEnd) break;
        if (isXxxx && sz == 4) {
            std::memcpy(&nextXxxx, buf.data() + pos, 4);
        } else if (isMast && sz > 1) {
            std::string m(reinterpret_cast<const char*>(buf.data() + pos), sz);
            while (!m.empty() && m.back() == '\0') m.pop_back();
            if (!m.empty()) {
                std::string ml = ToLowerA(m);
                uint64_t h = 1469598103934665603ULL;
                for (unsigned char c : ml) { h ^= c; h *= 1099511628211ULL; }
                masterHashes.push_back(h ? h : 1ULL);
            }
        }
        pos += sz;
    }

    size_t p = hdrEnd;
    while (p + 24 <= buf.size()) {
        uint32_t sig = 0, sz = 0, fid = 0;
        std::memcpy(&sig, buf.data() + p, 4);
        std::memcpy(&sz,  buf.data() + p + 4, 4);
        if (std::memcmp(&sig, "GRUP", 4) == 0) {
            p += 24;
            continue;
        }
        std::memcpy(&fid, buf.data() + p + 12, 4);
        size_t nextP = p + 24 + static_cast<size_t>(sz);
        if (nextP > buf.size()) break;
        p = nextP;

        uint8_t modIdx = static_cast<uint8_t>((fid >> 24) & 0xFFu);
        uint32_t local = fid & 0x00FFFFFFu;
        uint64_t canonKey = 0;
        if (modIdx >= masterHashes.size()) {
            if (local > info.maxSelfLocalFormId) info.maxSelfLocalFormId = local;
            canonKey = (1ULL << 63) | static_cast<uint64_t>(local);
        } else {
            canonKey = ((masterHashes[modIdx] << 24) & 0x7FFFFFFFFF000000ULL) | static_cast<uint64_t>(local);
        }
        info.forms[canonKey] = sig;
    }
    return info;
}

// Non-destructive copy of a winning Bethesda plugin with ESL Light Master bit (0x0200) enabled in TES4 header.
// HARD ENGINE GUARD: refuses to set 0x0200 if ANY self-owned record has local FormID > 0x000FFF!
// Always performs a real file copy (never hardlinks) so original mod & translation files stay 100% untouched!
bool CopyPluginWithLightFlagW(const std::wstring& srcPath, const std::wstring& dstPath, uint32_t lightFlagBit) {
    PluginFormTableInfo ft = InspectPluginFormTable(srcPath);
    if (!ft.valid || ft.maxSelfLocalFormId > 0x0FFFu) return false;

    EnsureDirectoriesW(ParentDirW(dstPath));
    if (!CopyFileW(ToLongPathW(srcPath).c_str(), ToLongPathW(dstPath).c_str(), FALSE)) return false;
    DWORD attr = GetFileAttributesW(ToLongPathW(dstPath).c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_READONLY)) {
        SetFileAttributesW(ToLongPathW(dstPath).c_str(), attr & ~FILE_ATTRIBUTE_READONLY);
    }
    HANDLE h = CreateFileW(ToLongPathW(dstPath).c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        DeleteFileW(ToLongPathW(dstPath).c_str());
        return false;
    }
    uint8_t hdr[12]{};
    DWORD rd = 0;
    bool ok = false;
    if (ReadFile(h, hdr, 12, &rd, nullptr) && rd == 12 && std::memcmp(hdr, "TES4", 4) == 0) {
        uint32_t flags = 0;
        std::memcpy(&flags, hdr + 8, 4);
        flags |= (lightFlagBit ? lightFlagBit : 0x0200u);
        LARGE_INTEGER off{};
        off.QuadPart = 8;
        DWORD wr = 0;
        if (SetFilePointerEx(h, off, nullptr, FILE_BEGIN) && WriteFile(h, &flags, 4, &wr, nullptr) && wr == 4) {
            ok = true;
        }
    }
    CloseHandle(h);
    if (!ok) DeleteFileW(ToLongPathW(dstPath).c_str());
    return ok;
}

// Recursively find first file matching exact filename (case-insensitive)
std::wstring FindFileRecursiveCI(const std::wstring& rootDir, const std::wstring& targetNameLow, int maxDepth = 4) {
    if (maxDepth < 0 || !DirExistsLocalW(rootDir)) return {};
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(ToLongPathW(rootDir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::vector<std::wstring> subDirs;
    std::wstring found;
    do {
        if (fd.cFileName[0] == L'.' &&
            (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
        std::wstring full = rootDir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            subDirs.push_back(full);
        } else if (ToLowerW(fd.cFileName) == targetNameLow) {
            found = full;
            break;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (!found.empty()) return found;
    for (const auto& sd : subDirs) {
        found = FindFileRecursiveCI(sd, targetNameLow, maxDepth - 1);
        if (!found.empty()) return found;
    }
    return {};
}

// Collect all .esp/.esm/.esl files recursively under modsDir
void IndexAllPluginsRecursive(const std::wstring& dir,
                              std::unordered_map<std::string, std::vector<std::wstring>>& outByLowName,
                              int depth = 0) {
    if (depth > 5 || !DirExistsLocalW(dir)) return;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(ToLongPathW(dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == L'.' &&
            (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
        std::wstring full = dir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (ToLowerW(fd.cFileName) != L"fomod") {
                IndexAllPluginsRecursive(full, outByLowName, depth + 1);
            }
        } else if (EndsWithPluginExtW(fd.cFileName)) {
            outByLowName[ToLowerA(WideToUtf8(fd.cFileName))].push_back(full);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

// Collect all .diff files under patchesDir -> pair(modSubFolder, relPathWithoutDiff)
void CollectDiffFilesRecursive(const std::wstring& baseDir,
                               const std::wstring& curDir,
                               std::vector<std::pair<std::wstring, std::wstring>>& outDiffs) {
    if (!DirExistsLocalW(curDir)) return;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(ToLongPathW(curDir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == L'.' &&
            (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
        std::wstring full = curDir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            CollectDiffFilesRecursive(baseDir, full, outDiffs);
        } else {
            std::wstring low = ToLowerW(fd.cFileName);
            if (low.ends_with(L".diff")) {
                std::wstring rel = full.substr(baseDir.size());
                if (!rel.empty() && rel.front() == L'\\') rel.erase(rel.begin());
                outDiffs.emplace_back(full, rel);
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

bool HasRedEngineLayoutW(const std::wstring& dir) {
    return DirExistsLocalW(dir + L"\\archive") || DirExistsLocalW(dir + L"\\bin") ||
           DirExistsLocalW(dir + L"\\r6")      || DirExistsLocalW(dir + L"\\red4ext") ||
           DirExistsLocalW(dir + L"\\engine");
}

bool HasDirectBannerlordSubModulesW(const std::wstring& dir) {
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(ToLongPathW(dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    do {
        if (fd.cFileName[0] == L'.') continue;
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            if (FileExistsLocalW(dir + L"\\" + fd.cFileName + L"\\SubModule.xml")) {
                found = true;
                break;
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return found;
}

bool IsBannerlordBlseRootDirW(const std::wstring& dir) {
    std::wstring binDir = dir + L"\\bin\\Win64_Shipping_Client";
    if (!DirExistsLocalW(binDir)) return false;
    return FileExistsLocalW(binDir + L"\\Bannerlord.BLSE.Standalone.exe") ||
           FileExistsLocalW(binDir + L"\\Bannerlord.BLSE.Launcher.exe") ||
           FileExistsLocalW(binDir + L"\\Bannerlord.BLSE.Shared.dll");
}

std::wstring UnwrapBannerlordModulesLayerW(const std::wstring& dir, int depth = 0) {
    if (HasDirectBannerlordSubModulesW(dir) || depth >= 3) return dir;
    if (DirExistsLocalW(dir + L"\\Modules") && HasDirectBannerlordSubModulesW(dir + L"\\Modules")) {
        return dir + L"\\Modules";
    }
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(ToLongPathW(dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return dir;
    std::vector<std::wstring> subDirs;
    do {
        if (fd.cFileName[0] == L'.') continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            std::wstring low = ToLowerW(fd.cFileName);
            if (low != L"fomod" && low != L"bin") subDirs.push_back(dir + L"\\" + fd.cFileName);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    for (const auto& sd : subDirs) {
        std::wstring res = UnwrapBannerlordModulesLayerW(sd, depth + 1);
        if (HasDirectBannerlordSubModulesW(res)) return res;
    }
    return dir;
}

void CopyOrHardlinkDirRecursiveW(const std::wstring& src, const std::wstring& dst) {
    EnsureDirectoriesW(dst);
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(ToLongPathW(src + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == L'.') continue;
        std::wstring sp = src + L"\\" + fd.cFileName;
        std::wstring dp = dst + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            CopyOrHardlinkDirRecursiveW(sp, dp);
        } else {
            if (!CreateHardLinkW(ToLongPathW(dp).c_str(), ToLongPathW(sp).c_str(), nullptr)) {
                CopyFileW(ToLongPathW(sp).c_str(), ToLongPathW(dp).c_str(), FALSE);
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

std::wstring PickFomodDefaultRedEngineSubdirW(const std::wstring& dir) {
    std::wstring cfgPath = dir + L"\\fomod\\ModuleConfig.xml";
    std::vector<uint8_t> raw;
    if (!ReadBinaryFileW(cfgPath, raw, 2ULL * 1024 * 1024) || raw.empty()) return {};
    std::string xml;
    if (raw.size() >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) {
        std::wstring ws;
        ws.reserve((raw.size() - 2) / 2);
        for (size_t i = 2; i + 1 < raw.size(); i += 2) {
            ws.push_back(static_cast<wchar_t>(raw[i] | (static_cast<uint16_t>(raw[i + 1]) << 8)));
        }
        xml = WideToUtf8(ws);
    } else {
        size_t off = (raw.size() >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) ? 3 : 0;
        xml.assign(reinterpret_cast<const char*>(raw.data() + off), raw.size() - off);
    }
    std::string xmlLow = ToLowerA(xml);
    size_t pos = 0;
    while ((pos = xmlLow.find("<folder", pos)) != std::string::npos) {
        size_t tagEnd = xmlLow.find('>', pos);
        if (tagEnd == std::string::npos) break;
        size_t srcPos = xmlLow.find("source=", pos);
        if (srcPos != std::string::npos && srcPos < tagEnd) {
            size_t qStart = srcPos + 7;
            if (qStart < tagEnd && (xml[qStart] == '"' || xml[qStart] == '\'')) {
                char quote = xml[qStart];
                size_t qEnd = xml.find(quote, qStart + 1);
                if (qEnd != std::string::npos && qEnd < tagEnd) {
                    std::string srcRel = TrimA(xml.substr(qStart + 1, qEnd - qStart - 1));
                    for (char& c : srcRel) if (c == '/') c = '\\';
                    while (!srcRel.empty() && srcRel.front() == '\\') srcRel.erase(srcRel.begin());
                    while (!srcRel.empty() && srcRel.back() == '\\') srcRel.pop_back();
                    if (!srcRel.empty()) {
                        std::wstring cand = dir + L"\\" + Utf8ToWide(srcRel);
                        if (HasRedEngineLayoutW(cand)) return cand;
                    }
                }
            }
        }
        pos = tagEnd + 1;
    }
    return {};
}

std::wstring UnwrapNestedRedEngineLayerW(const std::wstring& dir, int depth = 0) {
    if (HasRedEngineLayoutW(dir) || depth >= 3) return dir;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(ToLongPathW(dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return dir;
    std::vector<std::wstring> subDirs;
    bool hasFomod = false;
    do {
        if (fd.cFileName[0] == L'.') continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            std::wstring low = ToLowerW(fd.cFileName);
            if (low == L"fomod") hasFomod = true;
            else subDirs.push_back(dir + L"\\" + fd.cFileName);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (hasFomod) {
        std::wstring fomodPick = PickFomodDefaultRedEngineSubdirW(dir);
        if (!fomodPick.empty()) return fomodPick;
    }
    for (const auto& sd : subDirs) {
        if (HasRedEngineLayoutW(sd)) return sd;
    }
    for (const auto& sd : subDirs) {
        std::wstring nested = UnwrapNestedRedEngineLayerW(sd, depth + 1);
        if (nested != sd && HasRedEngineLayoutW(nested)) return nested;
    }
    return dir;
}

bool IsRootDllModDir(const std::wstring& modDir, bool& outIsScriptExtenderLoader, std::wstring& outSeLoaderName) {
    outIsScriptExtenderLoader = false;
    outSeLoaderName.clear();
    static const wchar_t* kRootMarkers[] = {
        L"iphlpapi.dll", L"xse pluginpreloader.xml", L"tbbmalloc.dll", L"tbb.dll",
        L"d3dx9_42.dll", L"d3d11.dll", L"dxgi.dll", L"dinput8.dll",
        L"bink2w64.dll", L"binkw64.dll", L"version.dll", L"winhttp.dll",
        L"d3dcompiler_46e.dll", L"enbseries.ini", L"enblocal.ini"
    };
    static const wchar_t* kSeLoaders[] = {
        L"f4se_loader.exe", L"skse64_loader.exe", L"sfse_loader.exe", L"nvse_loader.exe"
    };
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(ToLongPathW(modDir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool isRoot = false;
    bool hasVortexOverride = false;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring low = ToLowerW(fd.cFileName);
        for (const wchar_t* m : kRootMarkers) {
            if (low == m) { isRoot = true; break; }
        }
        for (const wchar_t* se : kSeLoaders) {
            if (low == se) {
                isRoot = true;
                outIsScriptExtenderLoader = true;
                outSeLoaderName = low;
                break;
            }
        }
        if (low == L"vortex_override_instructions.json") {
            hasVortexOverride = true;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);

    // Honor Vortex's official "dinput" Game-Root deployment instruction when present
    if (!isRoot && hasVortexOverride) {
        std::string raw;
        if (ReadUtf8File(modDir + L"\\vortex_override_instructions.json", raw)) {
            std::string lowRaw = ToLowerA(raw);
            if (lowRaw.find("\"dinput\"") != std::string::npos ||
                lowRaw.find("\"engineroot\"") != std::string::npos) {
                isRoot = true;
            }
        }
    }
    return isRoot;
}

std::string ExtractModIdHintFromRuleStr(const std::string& s) {
    // Pattern: "...-16423-1-0..." -> first hyphen-delimited 3..7 digit number
    for (size_t i = 0; i + 4 < s.size(); ++i) {
        if (s[i] == '-') {
            size_t j = i + 1;
            while (j < s.size() && std::isdigit(static_cast<unsigned char>(s[j]))) ++j;
            size_t dlen = j - (i + 1);
            if (dlen >= 3 && dlen <= 7 && j < s.size() && s[j] == '-') {
                return s.substr(i + 1, dlen);
            }
        }
    }
    return {};
}

// Parse .stratum sections cleanly preserving all fork_layer= and hide= entries
struct StratumFileSections {
    std::vector<std::wstring> rootLayers;
    std::vector<std::wstring> dataLayers;
    std::vector<std::wstring> forkLayers;
    std::vector<std::string>  dataHides;
    std::wstring docsVirt;
    std::wstring appDataVirt;
};

StratumFileSections ParseStratumFileSections(const std::wstring& profilePath,
                                             const std::wstring& gameRootDir,
                                             const std::wstring& gameDataDir) {
    StratumFileSections sec;
    std::string raw;
    if (!ReadUtf8File(profilePath, raw)) return sec;
    std::wstring rootLow = ToLowerW(gameRootDir);
    std::wstring dataLow = ToLowerW(gameDataDir);
    std::istringstream iss(raw);
    std::string line;
    int curSec = 0; // 1=root, 2=data, 3=docs, 4=appdata
    while (std::getline(iss, line)) {
        std::string t = TrimA(line);
        if (t.empty() || t[0] == '#') continue;
        if (t == "[root]") { curSec = 0; continue; }
        if (t.rfind("virtual=", 0) == 0) {
            std::wstring v = Utf8ToWide(TrimA(t.substr(8)));
            std::wstring vl = ToLowerW(v);
            if (vl == dataLow) curSec = 2;
            else if (vl == rootLow) curSec = 1;
            else if (vl.find(L"documents") != std::wstring::npos || vl.find(L"saved games") != std::wstring::npos ||
                     vl.find(L"\\my games\\") != std::wstring::npos ||
                     vl.find(L"\x0434\x043E\x043A\x0443\x043C\x0435\x043D\x0442\x044B") != std::wstring::npos ||
                     vl.find(L"\x0414\x043E\x043A\x0443\x043C\x0435\x043D\x0442\x044B") != std::wstring::npos) {
                curSec = 3;
                sec.docsVirt = v;
            } else if (vl.find(L"appdata") != std::wstring::npos) {
                curSec = 4;
                sec.appDataVirt = v;
            } else {
                curSec = 0;
            }
        } else if (t.rfind("layer=", 0) == 0) {
            std::wstring lp = Utf8ToWide(TrimA(t.substr(6)));
            if (curSec == 1) sec.rootLayers.push_back(lp);
            else if (curSec == 2) sec.dataLayers.push_back(lp);
        } else if (t.rfind("fork_layer=", 0) == 0) {
            if (curSec == 2) sec.forkLayers.push_back(Utf8ToWide(TrimA(t.substr(11))));
        } else if (t.rfind("hide=", 0) == 0) {
            if (curSec == 2) sec.dataHides.push_back(TrimA(t.substr(5)));
        }
    }
    return sec;
}

std::string EngineIniPrefix(const std::string& engineId) {
    std::string e = ToLowerA(engineId);
    if (e == "skyrimse") return "Skyrim";
    if (e == "starfield") return "Starfield";
    if (e == "falloutnv") return "Fallout";
    if (e == "oblivionremastered") return "Oblivion";
    return "Fallout4";
}

// Strip leading UTF-8 BOM (Windows GetPrivateProfile* fails to recognize [Display] on line 1 if BOM is present!)
std::string StripUtf8BomA(const std::string& raw) {
    if (raw.size() >= 3 &&
        static_cast<unsigned char>(raw[0]) == 0xEF &&
        static_cast<unsigned char>(raw[1]) == 0xBB &&
        static_cast<unsigned char>(raw[2]) == 0xBF) {
        return raw.substr(3);
    }
    return raw;
}

// Helper to parse an INI section/key cleanly
std::string GetIniValue(const std::string& rawIn, const std::string& targetSec, const std::string& targetKey) {
    std::string raw = StripUtf8BomA(rawIn);
    std::string tSecLow = ToLowerA(targetSec);
    std::string tKeyLow = ToLowerA(targetKey);
    std::string curSec;
    std::istringstream iss(raw);
    std::string line;
    while (std::getline(iss, line)) {
        std::string t = TrimA(line);
        if (t.empty() || t[0] == ';' || t[0] == '#') continue;
        if (t.front() == '[' && t.back() == ']') {
            curSec = ToLowerA(TrimA(t.substr(1, t.size() - 2)));
            continue;
        }
        if (curSec == tSecLow) {
            size_t eq = t.find('=');
            if (eq != std::string::npos) {
                if (ToLowerA(TrimA(t.substr(0, eq))) == tKeyLow) {
                    return TrimA(t.substr(eq + 1));
                }
            }
        }
    }
    return {};
}

std::string SetIniKeyValues(const std::string& rawIn,
                            const std::string& sectionName,
                            const std::vector<std::pair<std::string, std::string>>& kvs) {
    std::string raw = StripUtf8BomA(rawIn);
    std::string secLow = ToLowerA(sectionName);
    std::map<std::string, std::pair<std::string, std::string>> pending;
    for (const auto& kv : kvs) pending[ToLowerA(kv.first)] = kv;
    std::set<std::string> written;

    std::ostringstream out;
    std::istringstream iss(raw);
    std::string line;
    std::string curSec;
    bool foundSection = false;
    bool inTarget = false;

    auto flushPending = [&]() {
        for (const auto& kv : kvs) {
            std::string lk = ToLowerA(kv.first);
            if (!written.count(lk)) {
                out << kv.first << "=" << kv.second << "\r\n";
                written.insert(lk);
            }
        }
    };

    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string t = TrimA(line);
        if (!t.empty() && t.front() == '[' && t.back() == ']') {
            if (inTarget) flushPending();
            curSec = ToLowerA(TrimA(t.substr(1, t.size() - 2)));
            inTarget = (curSec == secLow);
            if (inTarget) foundSection = true;
            out << line << "\r\n";
            continue;
        }
        if (inTarget && !t.empty() && t[0] != ';' && t[0] != '#') {
            size_t eq = t.find('=');
            if (eq != std::string::npos) {
                std::string kLow = ToLowerA(TrimA(t.substr(0, eq)));
                auto it = pending.find(kLow);
                if (it != pending.end()) {
                    if (!written.count(kLow)) {
                        out << it->second.first << "=" << it->second.second << "\r\n";
                        written.insert(kLow);
                    }
                    continue;
                }
            }
        }
        out << line << "\r\n";
    }
    if (inTarget) {
        flushPending();
    } else if (!foundSection) {
        if (!raw.empty() && raw.back() != '\n') out << "\r\n";
        out << "[" << sectionName << "]\r\n";
        flushPending();
    }
    return out.str();
}

std::string RemoveIniKeys(const std::string& rawIn,
                          const std::string& sectionName,
                          const std::vector<std::string>& keysToRemove) {
    std::string raw = StripUtf8BomA(rawIn);
    std::string secLow = ToLowerA(sectionName);
    std::set<std::string> rmSet;
    for (const auto& k : keysToRemove) rmSet.insert(ToLowerA(k));

    std::ostringstream out;
    std::istringstream iss(raw);
    std::string line;
    bool inTarget = false;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string t = TrimA(line);
        if (!t.empty() && t.front() == '[' && t.back() == ']') {
            std::string curSec = ToLowerA(TrimA(t.substr(1, t.size() - 2)));
            inTarget = (curSec == secLow);
            out << line << "\r\n";
            continue;
        }
        if (inTarget && !t.empty() && t[0] != ';' && t[0] != '#') {
            size_t eq = t.find('=');
            if (eq != std::string::npos) {
                std::string kLow = ToLowerA(TrimA(t.substr(0, eq)));
                if (rmSet.count(kLow)) continue;
            }
        }
        out << line << "\r\n";
    }
    return out.str();
}

} // namespace

// ==================== 1. PURE CLEAN-ROOM BZIP2 DECOMPRESSOR ====================
bool Bzip2Decompress(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out) {
    out.clear();
    if (!src || srcLen < 14) return false;
    if (src[0] != 'B' || src[1] != 'Z' || src[2] != 'h') return false;
    if (src[3] < '1' || src[3] > '9') return false;
    uint32_t blockSize100k = static_cast<uint32_t>(src[3] - '0');
    uint32_t maxBlock = blockSize100k * 100000u;

    BzBitReader br{ src, srcLen, 4, 0, 0 };

    while (true) {
        uint32_t hi = 0, lo = 0;
        if (!br.ReadBits(24, hi) || !br.ReadBits(24, lo)) return false;
        uint64_t magic = (static_cast<uint64_t>(hi) << 24) | lo;

        if (magic == 0x177245385090ULL) {
            // End-of-stream marker + 32-bit combined CRC
            uint32_t crc = 0;
            br.ReadBits(32, crc);
            return true;
        }
        if (magic != 0x314159265359ULL) {
            return false;
        }

        uint32_t blockCrc = 0, randomized = 0, origPtr = 0;
        if (!br.ReadBits(32, blockCrc) || !br.ReadBit(randomized) || !br.ReadBits(24, origPtr)) return false;
        if (randomized != 0) return false;

        // Symbol bitmap
        uint32_t inUse16 = 0;
        if (!br.ReadBits(16, inUse16)) return false;
        std::array<uint8_t, 256> seqToUnseq{};
        int nInUse = 0;
        for (int i = 0; i < 16; ++i) {
            if (inUse16 & (1u << (15 - i))) {
                uint32_t mask16 = 0;
                if (!br.ReadBits(16, mask16)) return false;
                for (int j = 0; j < 16; ++j) {
                    if (mask16 & (1u << (15 - j))) {
                        seqToUnseq[nInUse++] = static_cast<uint8_t>(i * 16 + j);
                    }
                }
            }
        }
        if (nInUse == 0) return false;
        int alphaSize = nInUse + 2;
        int eobSym = alphaSize - 1;

        uint32_t nGroups = 0, nSelectors = 0;
        if (!br.ReadBits(3, nGroups) || !br.ReadBits(15, nSelectors)) return false;
        if (nGroups < 2 || nGroups > 6 || nSelectors == 0 || nSelectors > 32768) return false;

        // Decode selector MTF list
        std::vector<uint8_t> selectors(nSelectors);
        std::array<uint8_t, 6> pos{};
        for (uint32_t g = 0; g < nGroups; ++g) pos[g] = static_cast<uint8_t>(g);
        for (uint32_t i = 0; i < nSelectors; ++i) {
            uint32_t j = 0;
            while (true) {
                uint32_t b = 0;
                if (!br.ReadBit(b)) return false;
                if (b == 0) break;
                ++j;
                if (j >= nGroups) return false;
            }
            uint8_t tmp = pos[j];
            while (j > 0) { pos[j] = pos[j - 1]; --j; }
            pos[0] = tmp;
            selectors[i] = tmp;
        }

        // Decode Huffman coding tables
        std::vector<BzHuffTable> tables(nGroups);
        std::vector<uint8_t> lens(static_cast<size_t>(alphaSize));
        for (uint32_t t = 0; t < nGroups; ++t) {
            uint32_t curr = 0;
            if (!br.ReadBits(5, curr)) return false;
            for (int i = 0; i < alphaSize; ++i) {
                while (true) {
                    if (curr < 1 || curr > 20) return false;
                    uint32_t b = 0;
                    if (!br.ReadBit(b)) return false;
                    if (b == 0) break;
                    uint32_t dir = 0;
                    if (!br.ReadBit(dir)) return false;
                    if (dir == 0) ++curr; else --curr;
                }
                lens[static_cast<size_t>(i)] = static_cast<uint8_t>(curr);
            }
            tables[t].Build(lens, alphaSize);
        }

        // Decode MTF + RLE1 symbols into tt[]
        std::array<uint8_t, 256> mtf{};
        for (int i = 0; i < nInUse; ++i) mtf[i] = static_cast<uint8_t>(i);
        std::array<uint32_t, 256> unzftab{};
        std::vector<uint32_t> tt;
        tt.reserve(std::min<uint32_t>(maxBlock, 65536u));

        uint32_t groupNo = 0;
        int groupPos = 50;
        if (groupNo >= nSelectors) return false;
        const BzHuffTable* curTable = &tables[selectors[groupNo]];

        auto nextSym = [&](int& sym) -> bool {
            if (groupPos == 0) {
                ++groupNo;
                if (groupNo >= nSelectors) return false;
                curTable = &tables[selectors[groupNo]];
                groupPos = 50;
            }
            --groupPos;
            return curTable->Decode(br, sym);
        };

        int sym = 0;
        if (!nextSym(sym)) return false;
        while (sym != eobSym) {
            if (sym == 0 || sym == 1) {
                uint32_t run = 0;
                uint32_t weight = 1;
                while (sym == 0 || sym == 1) {
                    run += (sym == 0 ? weight : (weight << 1));
                    weight <<= 1;
                    if (run > maxBlock) return false;
                    if (!nextSym(sym)) return false;
                }
                uint8_t uc = seqToUnseq[mtf[0]];
                unzftab[uc] += run;
                if (tt.size() + run > maxBlock) return false;
                for (uint32_t k = 0; k < run; ++k) tt.push_back(uc);
            } else {
                int idx = sym - 1;
                if (idx >= nInUse) return false;
                uint8_t val = mtf[idx];
                std::memmove(&mtf[1], &mtf[0], static_cast<size_t>(idx));
                mtf[0] = val;
                uint8_t uc = seqToUnseq[val];
                unzftab[uc]++;
                if (tt.size() >= maxBlock) return false;
                tt.push_back(uc);
                if (!nextSym(sym)) return false;
            }
        }

        uint32_t nblock = static_cast<uint32_t>(tt.size());
        if (origPtr >= nblock && nblock > 0) return false;
        if (nblock == 0) continue;

        // Inverse BWT
        std::array<uint32_t, 256> cftab{};
        uint32_t acc = 0;
        for (int i = 0; i < 256; ++i) {
            cftab[i] = acc;
            acc += unzftab[i];
        }
        for (uint32_t i = 0; i < nblock; ++i) {
            uint8_t uc = static_cast<uint8_t>(tt[i] & 0xFFu);
            tt[cftab[uc]++] |= (i << 8);
        }

        // Emit bytes with RLE2 decoding
        uint32_t tPos = tt[origPtr] >> 8;
        int prevByte = -1;
        int runLen = 0;
        bool expectRepeat = false;

        for (uint32_t i = 0; i < nblock; ++i) {
            uint8_t b = static_cast<uint8_t>(tt[tPos] & 0xFFu);
            tPos = tt[tPos] >> 8;

            if (expectRepeat) {
                for (uint32_t r = 0; r < b; ++r) out.push_back(static_cast<uint8_t>(prevByte));
                prevByte = -1;
                runLen = 0;
                expectRepeat = false;
            } else {
                out.push_back(b);
                if (static_cast<int>(b) == prevByte) {
                    ++runLen;
                    if (runLen == 4) expectRepeat = true;
                } else {
                    prevByte = b;
                    runLen = 1;
                }
            }
        }
    }
}

// ==================== 2. PURE CLEAN-ROOM BSDIFF40 PATCHER ====================
bool ApplyBsdiff40Patch(const std::wstring& oldFilePath,
                        const std::wstring& diffFilePath,
                        const std::wstring& outFilePath,
                        std::string& outError) {
    std::vector<uint8_t> oldBuf, patchBuf;
    if (!ReadBinaryFileW(oldFilePath, oldBuf)) {
        outError = "cannot_read_old_file";
        return false;
    }
    if (!ReadBinaryFileW(diffFilePath, patchBuf) || patchBuf.size() < 32) {
        outError = "cannot_read_diff_file";
        return false;
    }
    if (std::memcmp(patchBuf.data(), "BSDIFF40", 8) != 0) {
        outError = "not_bsdiff40";
        return false;
    }

    int64_t ctrlLen = ReadBsdiffOfftIn(patchBuf.data() + 8);
    int64_t diffLen = ReadBsdiffOfftIn(patchBuf.data() + 16);
    int64_t newSize = ReadBsdiffOfftIn(patchBuf.data() + 24);
    if (ctrlLen < 0 || diffLen < 0 || newSize < 0 || newSize > 512LL * 1024 * 1024) {
        outError = "corrupt_bsdiff_header";
        return false;
    }
    if (static_cast<uint64_t>(32 + ctrlLen + diffLen) > patchBuf.size()) {
        outError = "truncated_bsdiff";
        return false;
    }

    std::vector<uint8_t> ctrl, diff, extra;
    if (!Bzip2Decompress(patchBuf.data() + 32, static_cast<size_t>(ctrlLen), ctrl)) {
        outError = "bz2_ctrl_failed";
        return false;
    }
    if (!Bzip2Decompress(patchBuf.data() + 32 + ctrlLen, static_cast<size_t>(diffLen), diff)) {
        outError = "bz2_diff_failed";
        return false;
    }
    size_t extraOff = static_cast<size_t>(32 + ctrlLen + diffLen);
    if (!Bzip2Decompress(patchBuf.data() + extraOff, patchBuf.size() - extraOff, extra)) {
        outError = "bz2_extra_failed";
        return false;
    }

    std::vector<uint8_t> newBuf(static_cast<size_t>(newSize));
    int64_t oldPos = 0, newPos = 0;
    size_t ctrlPos = 0, diffPos = 0, extraPos = 0;
    int64_t oldSize = static_cast<int64_t>(oldBuf.size());

    while (newPos < newSize) {
        if (ctrlPos + 24 > ctrl.size()) { outError = "corrupt_ctrl_stream"; return false; }
        int64_t addLen  = ReadBsdiffOfftIn(ctrl.data() + ctrlPos);
        int64_t copyLen = ReadBsdiffOfftIn(ctrl.data() + ctrlPos + 8);
        int64_t seekRel = ReadBsdiffOfftIn(ctrl.data() + ctrlPos + 16);
        ctrlPos += 24;

        if (addLen < 0 || copyLen < 0 || newPos + addLen > newSize || diffPos + static_cast<size_t>(addLen) > diff.size()) {
            outError = "corrupt_diff_bounds";
            return false;
        }
        for (int64_t k = 0; k < addLen; ++k) {
            uint8_t ob = (oldPos + k >= 0 && oldPos + k < oldSize) ? oldBuf[static_cast<size_t>(oldPos + k)] : 0;
            newBuf[static_cast<size_t>(newPos + k)] = static_cast<uint8_t>(diff[diffPos + static_cast<size_t>(k)] + ob);
        }
        newPos += addLen;
        oldPos += addLen;
        diffPos += static_cast<size_t>(addLen);

        if (newPos + copyLen > newSize || extraPos + static_cast<size_t>(copyLen) > extra.size()) {
            outError = "corrupt_extra_bounds";
            return false;
        }
        if (copyLen > 0) {
            std::memcpy(newBuf.data() + newPos, extra.data() + extraPos, static_cast<size_t>(copyLen));
            newPos += copyLen;
            extraPos += static_cast<size_t>(copyLen);
        }
        oldPos += seekRel;
    }

    if (!WriteBinaryFileAtomicW(outFilePath, newBuf)) {
        outError = "write_patched_failed";
        return false;
    }
    return true;
}

// ==================== 3. FULL NEXUS COLLECTION AUTOPILOT ====================
CollectionAutopilotResult ApplyCollectionAutopilot(const std::wstring& profileDir,
                                                   const std::wstring& profilePath,
                                                   const std::wstring& gameRootDir,
                                                   const std::wstring& gameDataDir,
                                                   const std::wstring& casDownloadsDir,
                                                   const std::wstring& manifestDir,
                                                   const std::string& engineId,
                                                   const std::string& loadOrderFormat) {
    CollectionAutopilotResult res;
    std::wstring modsDir    = profileDir + L"\\mods";
    std::wstring fomodOut   = profileDir + L"\\mods_fomod";
    std::wstring patchesOut = profileDir + L"\\mods_patches";
    std::wstring appDataDir = profileDir + L"\\profile\\AppData";
    std::wstring docsDir    = profileDir + L"\\profile\\Documents";

    EnsureDirectoriesW(appDataDir);
    EnsureDirectoriesW(docsDir);

    bool isBethesda = (loadOrderFormat == "bethesda_plugins_txt");
    bool isUnifiedRoot = (ToLowerW(gameRootDir) == ToLowerW(gameDataDir));
    StratumFileSections curSec = ParseStratumFileSections(profilePath, gameRootDir, gameDataDir);

    // 1a. Auto-extract manually supplied archives dropped into profileDir\manual_mods\ (LoversLab / Discord / Direct URLs!)
    bool unwrapBethesda = (loadOrderFormat == "bethesda_plugins_txt");
    std::wstring manualDir = profileDir + L"\\manual_mods";
    std::vector<std::wstring> extraModDirs;
    std::unordered_set<std::wstring> activeManualDirsLow;
    if (DirExistsLocalW(manualDir)) {
        EnsureDirectoriesW(modsDir);
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileExW(ToLongPathW(manualDir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.cFileName[0] == L'.') continue;
                std::wstring itemPath = manualDir + L"\\" + fd.cFileName;
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    extraModDirs.push_back(itemPath);
                    continue;
                }
                std::wstring lowFn = ToLowerW(fd.cFileName);
                bool isArc = lowFn.ends_with(L".zip") || lowFn.ends_with(L".7z") || lowFn.ends_with(L".rar");
                if (!isArc) continue;

                std::wstring stem = fd.cFileName;
                size_t dot = stem.find_last_of(L'.');
                if (dot != std::wstring::npos && dot > 0) stem = stem.substr(0, dot);
                std::wstring dstMod = modsDir + L"\\_manual_" + SanitizeFolderW(WideToUtf8(stem));
                activeManualDirsLow.insert(ToLowerW(dstMod));
                uint64_t fsz = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
                std::string markerExpected = WideToUtf8(fd.cFileName) + "|" + std::to_string(fsz);
                std::wstring markerPath = dstMod + L"\\.stratum_manual_src";
                std::string existingMarker;
                if (!DirExistsLocalW(dstMod) || !ReadUtf8File(markerPath, existingMarker) || TrimA(existingMarker) != markerExpected) {
                    DeleteDirRecursiveW(dstMod);
                    std::string exErr;
                    if (ExtractModArchive(itemPath, dstMod, unwrapBethesda, exErr)) {
                        WriteUtf8File(markerPath, markerExpected);
                        res.manualExtracted++;
                    } else {
                        res.warnings.push_back("Manual extract failed (" + WideToUtf8(fd.cFileName) + "): " + exErr);
                    }
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
    // Prune orphaned mods\_manual_* folders whose source archive was removed/replaced in manual_mods\
    // (e.g. user replaced AAF_V1-8-3.7z with AAF_V1-8-1.7z or deleted duplicate (1) downloads!)
    if (DirExistsLocalW(modsDir)) {
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileExW(ToLongPathW(modsDir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h != INVALID_HANDLE_VALUE) {
            std::vector<std::wstring> toPrune;
            do {
                if (fd.cFileName[0] == L'.' || !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                std::wstring lw = ToLowerW(fd.cFileName);
                if (lw.rfind(L"_manual_", 0) == 0) {
                    std::wstring full = modsDir + L"\\" + fd.cFileName;
                    if (FileExistsLocalW(full + L"\\.stratum_manual_src") && !activeManualDirsLow.count(ToLowerW(full))) {
                        toPrune.push_back(std::move(full));
                    }
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
            for (const auto& dead : toPrune) DeleteDirRecursiveW(dead);
        }
    }

    // 1b. Auto-discover bundled mods shipped inside collection.7z (manifest\bundled\*) — zero-copy mount!
    std::wstring bundledRoot = manifestDir.empty() ? L"" : (manifestDir + L"\\bundled");
    if (!bundledRoot.empty() && DirExistsLocalW(bundledRoot)) {
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileExW(ToLongPathW(bundledRoot + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.cFileName[0] == L'.') continue;
                std::wstring full = bundledRoot + L"\\" + fd.cFileName;
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    extraModDirs.push_back(full);
                    res.bundledMounted++;
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }

    // 1. Index installed mod folders in profileDir\mods (plus bundled & manual dirs) by fileId, modId, and lower folder name
    std::unordered_map<std::string, std::wstring> dirByFileId;
    std::unordered_map<std::string, std::wstring> dirByModId;
    std::unordered_map<std::string, std::wstring> dirByLowName;
    std::vector<std::wstring> allModDirs;

    auto indexModFolder = [&](const std::wstring& full, const std::wstring& folderName) {
        allModDirs.push_back(full);
        std::string lowNm = ToLowerA(WideToUtf8(folderName));
        dirByLowName[lowNm] = full;
        if (lowNm.rfind("_manual_", 0) == 0 && lowNm.size() > 8) {
            dirByLowName[lowNm.substr(8)] = full;
        }
        std::string dom, mn, ver;
        uint64_t mid = 0, fid = 0;
        if (ReadModNexusMeta(full, dom, mid, fid, mn, ver)) {
            if (fid > 0) dirByFileId[std::to_string(fid)] = full;
            if (mid > 0) dirByModId[std::to_string(mid)] = full;
        }
    };

    if (DirExistsLocalW(modsDir)) {
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileExW(ToLongPathW(modsDir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.cFileName[0] == L'.') continue;
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                indexModFolder(modsDir + L"\\" + fd.cFileName, fd.cFileName);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
    for (const auto& extraDir : extraModDirs) {
        indexModFolder(extraDir, BaseNameW(extraDir));
    }

    // Index CAS archives by fileId (<domain>_<fileId>_...)
    std::unordered_map<std::string, std::wstring> casByFileId;
    if (!casDownloadsDir.empty() && DirExistsLocalW(casDownloadsDir)) {
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileExW(ToLongPathW(casDownloadsDir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                std::string fn = WideToUtf8(fd.cFileName);
                size_t u1 = fn.find('_');
                if (u1 != std::string::npos) {
                    size_t u2 = fn.find('_', u1 + 1);
                    if (u2 != std::string::npos && u2 > u1 + 1) {
                        std::string fid = fn.substr(u1 + 1, u2 - u1 - 1);
                        bool allDig = true;
                        for (char c : fid) if (!std::isdigit(static_cast<unsigned char>(c))) { allDig = false; break; }
                        if (allDig) casByFileId[fid] = casDownloadsDir + L"\\" + fd.cFileName;
                    }
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }

    // 2. Load manifest\collection.json (Vortex) OR fallback to Event Horizon manifest\manifest.json!
    JsonValue manifest;
    std::string mErr;
    std::wstring manifestJsonPath = manifestDir + L"\\collection.json";
    std::string manifestRaw;
    bool hasManifest = (!manifestDir.empty() && ReadUtf8File(manifestJsonPath, manifestRaw) &&
                        ParseJson(manifestRaw, manifest, mErr) && manifest.isObject());
    bool isEventHorizonManifest = false;
    bool vortexModsEmpty = (!hasManifest || !manifest.get("mods") || !manifest.get("mods")->isArray() || manifest.get("mods")->asArray().empty());
    if (vortexModsEmpty && !manifestDir.empty()) {
        std::wstring ehPath = manifestDir + L"\\manifest.json";
        std::string ehRaw;
        JsonValue ehJson;
        std::string ehErr;
        if (ReadUtf8File(ehPath, ehRaw) && ParseJson(ehRaw, ehJson, ehErr) && ehJson.isObject() &&
            ehJson.get("mods") && ehJson.get("mods")->isArray() && !ehJson.get("mods")->asArray().empty()) {
            manifest = std::move(ehJson);
            hasManifest = true;
            isEventHorizonManifest = true;
        }
    }
    res.manifestFound = hasManifest;

    // Helper for matching Event Horizon expectedFilename against manual_mods / mods folder names
    auto normKeyAlnum = [](const std::string& s) {
        std::string o;
        o.reserve(s.size());
        for (unsigned char c : s) {
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) o.push_back(static_cast<char>(c));
            else if (c >= 'A' && c <= 'Z') o.push_back(static_cast<char>(c - 'A' + 'a'));
        }
        return o;
    };

    // 3. Replay ALL official FOMOD choices from collection.json (Vortex) OR manifest.json (Event Horizon)!
    std::unordered_map<std::wstring, std::wstring> fomodReplacementByOrigLow;
    std::unordered_map<std::string, int> manifestPosByFileId;
    std::unordered_map<std::string, int> manifestPosByModId;
    std::unordered_map<std::string, int> manifestPosByName;
    std::wstring ehMirrorDir = manifestDir.empty() ? L"" : (manifestDir + L"\\mirror");
    std::wstring ehMirrorOverlayDir = patchesOut + L"\\_eh_mirror_overrides";
    std::wstring ehWinnersOverlayDir = patchesOut + L"\\_eh_deployment_winners";
    uint32_t ehMirrorCopied = 0;
    struct EhMirrorPendingFile {
        int orderSlot = 0;
        std::wstring src;
        std::wstring dst;
    };
    std::vector<EhMirrorPendingFile> ehMirrorPending;
    // Maps normalized Event Horizon compareKey -> lowerbackslash relPath -> physical mirror source file
    std::unordered_map<std::string, std::unordered_map<std::string, std::wstring>> ehStagingSrcByKey;

    if (hasManifest) {
        bool hasEhMirror = isEventHorizonManifest && !ehMirrorDir.empty() && DirExistsLocalW(ehMirrorDir);
        if (auto* modsArr = manifest.get("mods"); modsArr && modsArr->isArray()) {
            const auto& arr = modsArr->asArray();
            std::wstring tmpFomodExt = profileDir + L"\\_tmp_fomod_ext";

            for (size_t mi = 0; mi < arr.size(); ++mi) {
                const auto& cm = arr[mi];
                if (!cm.isObject()) continue;
                std::string modName = cm.get("name") ? cm.get("name")->asString() : "";
                std::string cmpKeyLow = (cm.get("compareKey") && cm.get("compareKey")->isString())
                                      ? ToLowerA(TrimA(cm.get("compareKey")->asString())) : "";
                std::string fidStr, midStr, expectedFn, bundledSha;
                if (auto* src = cm.get("source"); src && src->isObject()) {
                    uint64_t fid = src->get("fileId") ? src->get("fileId")->asUint64() : 0;
                    uint64_t mid = src->get("modId")  ? src->get("modId")->asUint64()  : 0;
                    if (fid > 0) { fidStr = std::to_string(fid); manifestPosByFileId[fidStr] = static_cast<int>(mi); }
                    if (mid > 0) { midStr = std::to_string(mid); manifestPosByModId[midStr]  = static_cast<int>(mi); }
                    if (auto* ef = src->get("expectedFilename"); ef && ef->isString()) expectedFn = ef->asString();
                    if (src->get("bundled") && src->get("bundled")->asBool() && src->get("sha256") && src->get("sha256")->isString()) {
                        bundledSha = ToLowerA(src->get("sha256")->asString());
                    }
                    if (cmpKeyLow.empty()) {
                        if (auto* ssh = src->get("stagingSetHash"); ssh && ssh->isString() && !ssh->asString().empty()) {
                            cmpKeyLow = "external:staging:" + ToLowerA(ssh->asString());
                        } else if (!bundledSha.empty()) {
                            cmpKeyLow = "external:" + bundledSha;
                        } else if (mid > 0 && fid > 0) {
                            cmpKeyLow = "nexus:" + midStr + ":" + fidStr;
                        }
                    }
                }
                int orderSlot = static_cast<int>(mi);
                if (isEventHorizonManifest) {
                    if (auto* st = cm.get("state"); st && st->isObject()) {
                        if (auto* dp = st->get("deploymentPriority")) orderSlot = static_cast<int>(dp->asUint64(mi));
                        // Collect Event Horizon mirror\<sha256> author-baked overrides sorted by deploymentPriority!
                        if (hasEhMirror) {
                            if (auto* sfArr = st->get("stagingFiles"); sfArr && sfArr->isArray()) {
                                for (const auto& sf : sfArr->asArray()) {
                                    if (!sf.isObject()) continue;
                                    std::string sha = sf.get("sha256") ? ToLowerA(sf.get("sha256")->asString()) : "";
                                    std::string rel = sf.get("path")   ? sf.get("path")->asString() : "";
                                    if (sha.size() != 64 || rel.empty() || rel.find("..") != std::string::npos || rel[0] == '/' || rel[0] == '\\' || rel.find(':') != std::string::npos) continue;
                                    std::wstring mirSrc = ehMirrorDir + L"\\" + Utf8ToWide(sha);
                                    if (!FileExistsLocalW(mirSrc)) continue;
                                    std::string relNorm = ToLowerA(rel);
                                    for (char& c : relNorm) if (c == '/') c = '\\';
                                    if (!cmpKeyLow.empty()) ehStagingSrcByKey[cmpKeyLow][relNorm] = mirSrc;
                                    std::wstring relW = Utf8ToWide(rel);
                                    std::replace(relW.begin(), relW.end(), L'/', L'\\');
                                    ehMirrorPending.push_back(EhMirrorPendingFile{ orderSlot, mirSrc, ehMirrorOverlayDir + L"\\" + relW });
                                }
                            }
                        }
                    }
                }
                if (!fidStr.empty()) manifestPosByFileId[fidStr] = orderSlot;
                if (!midStr.empty()) manifestPosByModId[midStr]  = orderSlot;
                if (!bundledSha.empty()) manifestPosByName[bundledSha] = orderSlot;
                if (!modName.empty()) {
                    manifestPosByName[ToLowerA(WideToUtf8(SanitizeFolderW(modName)))] = orderSlot;
                }

                // Detect FOMOD choices: Vortex (choices.type == "fomod" -> choices.options) OR Event Horizon (install.fomodSelections)
                const JsonValue* optsArr = nullptr;
                if (auto* chObj = cm.get("choices"); chObj && chObj->isObject()) {
                    std::string chType = chObj->get("type") ? ToLowerA(chObj->get("type")->asString()) : "";
                    if (chType == "fomod") {
                        if (auto* oa = chObj->get("options"); oa && oa->isArray() && !oa->asArray().empty()) optsArr = oa;
                    }
                }
                if (!optsArr) {
                    if (auto* instObj = cm.get("install"); instObj && instObj->isObject()) {
                        if (auto* fs = instObj->get("fomodSelections"); fs && fs->isArray() && !fs->asArray().empty()) optsArr = fs;
                    }
                }
                if (!optsArr) continue;

                res.fomodTotal++;
                std::wstring origDir;
                if (!fidStr.empty() && dirByFileId.count(fidStr)) origDir = dirByFileId[fidStr];
                else if (!midStr.empty() && dirByModId.count(midStr)) origDir = dirByModId[midStr];
                else if (!bundledSha.empty() && dirByLowName.count(bundledSha)) origDir = dirByLowName[bundledSha];
                else if (!modName.empty()) {
                    std::string lk = ToLowerA(WideToUtf8(SanitizeFolderW(modName)));
                    if (dirByLowName.count(lk)) origDir = dirByLowName[lk];
                }
                if (origDir.empty() && (!expectedFn.empty() || !modName.empty())) {
                    std::string nk = normKeyAlnum(!expectedFn.empty() ? expectedFn : modName);
                    if (nk.size() >= 4) {
                        for (const auto& kv : dirByLowName) {
                            std::string dk = normKeyAlnum(kv.first);
                            if (dk.find(nk) != std::string::npos || (dk.size() >= 6 && nk.find(dk) != std::string::npos)) {
                                origDir = kv.second;
                                break;
                            }
                        }
                    }
                }
                if (origDir.empty()) continue;

                std::vector<stratum::config::FomodCollectionStepChoice> steps;
                uint64_t fomodHash = 1469598103934665603ULL;
                auto mixHash = [&](const std::string& s) {
                    for (unsigned char ch : s) { fomodHash ^= ch; fomodHash *= 1099511628211ULL; }
                    fomodHash ^= 0xFFu; fomodHash *= 1099511628211ULL;
                };
                bool hasEmptyStepName = false;
                for (const auto& os : optsArr->asArray()) {
                    if (!os.isObject()) continue;
                    stratum::config::FomodCollectionStepChoice sc;
                    if (auto* v = os.get("name")) sc.name = v->asString();
                    if (sc.name.empty()) hasEmptyStepName = true;
                    mixHash(sc.name);
                    if (auto* ga = os.get("groups"); ga && ga->isArray()) {
                        for (const auto& og : ga->asArray()) {
                            if (!og.isObject()) continue;
                            stratum::config::FomodCollectionGroupChoice gc;
                            if (auto* v = og.get("name")) gc.name = v->asString();
                            mixHash(gc.name);
                            if (auto* ca = og.get("choices"); ca && ca->isArray()) {
                                for (const auto& oc : ca->asArray()) {
                                    if (!oc.isObject()) continue;
                                    stratum::config::FomodCollectionChoice cc;
                                    if (auto* v = oc.get("name")) cc.name = v->asString();
                                    if (auto* v = oc.get("idx"))  cc.idx  = static_cast<int>(v->asUint64());
                                    mixHash(cc.name + ":" + std::to_string(cc.idx));
                                    gc.choices.push_back(std::move(cc));
                                }
                            }
                            sc.groups.push_back(std::move(gc));
                        }
                    }
                    steps.push_back(std::move(sc));
                }
                bool isMultiStepEmpty = (steps.size() > 1 && hasEmptyStepName);
                if (isMultiStepEmpty) mixHash("v2_positional_empty_step_fix");

                EnsureDirectoriesW(fomodOut);
                std::wstring folderStem = BaseNameW(origDir) + L"_f" + Utf8ToWide(fidStr.empty() ? std::to_string(mi) : fidStr);
                std::wstring dstDir = fomodOut + L"\\" + folderStem;
                std::wstring sigFile = dstDir + L"\\.stratum_fomod_sig";
                std::string sigExpected = std::to_string(fomodHash);
                std::string sigCur;
                if (DirExistsLocalW(dstDir)) {
                    if (ReadUtf8File(sigFile, sigCur) && TrimA(sigCur) == sigExpected) {
                        fomodReplacementByOrigLow[ToLowerW(origDir)] = dstDir;
                        res.fomodApplied++;
                        continue;
                    }
                    // Upgrade fast-path: reuse non-empty mods_fomod\<mod> already materialized by <= v1.0.6
                    // (except multi-step empty-title FOMODs like AAF, which must re-replay cleanly once!)
                    if (!isMultiStepEmpty && !FileExistsLocalW(sigFile)) {
                        WIN32_FIND_DATAW fdChk{};
                        HANDLE hChk = FindFirstFileW(ToLongPathW(dstDir + L"\\*").c_str(), &fdChk);
                        bool hasAnyContent = false;
                        if (hChk != INVALID_HANDLE_VALUE) {
                            do {
                                if (fdChk.cFileName[0] != L'.') { hasAnyContent = true; break; }
                            } while (FindNextFileW(hChk, &fdChk));
                            FindClose(hChk);
                        }
                        if (hasAnyContent) {
                            WriteUtf8File(sigFile, sigExpected);
                            fomodReplacementByOrigLow[ToLowerW(origDir)] = dstDir;
                            res.fomodApplied++;
                            continue;
                        }
                    }
                }

                // Locate fomod\ModuleConfig.xml (or re-extract clean from CAS if flattened)
                std::wstring xmlPath = FindFileRecursiveCI(origDir, L"moduleconfig.xml", 3);
                std::wstring srcBase;
                bool usedTemp = false;
                if (!xmlPath.empty()) {
                    srcBase = ParentDirW(ParentDirW(xmlPath));
                } else if (!fidStr.empty() && casByFileId.count(fidStr)) {
                    std::wstring tmpDir = tmpFomodExt + L"\\" + Utf8ToWide(fidStr);
                    DeleteDirRecursiveW(tmpDir);
                    std::string extErr;
                    if (ExtractModArchive(casByFileId[fidStr], tmpDir, false, extErr)) {
                        xmlPath = FindFileRecursiveCI(tmpDir, L"moduleconfig.xml", 3);
                        if (!xmlPath.empty()) {
                            srcBase = ParentDirW(ParentDirW(xmlPath));
                            usedTemp = true;
                        }
                    }
                }
                if (xmlPath.empty() || srcBase.empty()) continue;

                stratum::config::FomodConfig fcfg;
                if (!stratum::config::ParseFomodModuleConfigXml(xmlPath, fcfg)) {
                    if (usedTemp) DeleteDirRecursiveW(tmpFomodExt);
                    continue;
                }

                DeleteDirRecursiveW(dstDir);
                auto rr = stratum::config::ReplayFomodCollectionChoices(fcfg, steps, srcBase, dstDir);
                if (usedTemp) DeleteDirRecursiveW(tmpFomodExt);

                if (rr.ok && rr.copiedFiles > 0) {
                    WriteUtf8File(sigFile, sigExpected);
                    fomodReplacementByOrigLow[ToLowerW(origDir)] = dstDir;
                    res.fomodApplied++;
                    res.fomodFilesCopied += rr.copiedFiles;
                }
            }
            DeleteDirRecursiveW(tmpFomodExt);
        }
        // Materialize Event Horizon mirror\<sha256> files in ascending deploymentPriority so higher-priority mods always win!
        if (!ehMirrorPending.empty()) {
            std::stable_sort(ehMirrorPending.begin(), ehMirrorPending.end(),
                             [](const EhMirrorPendingFile& a, const EhMirrorPendingFile& b) { return a.orderSlot < b.orderSlot; });
            std::wstring mirSigFile = ehMirrorOverlayDir + L"\\.stratum_mirror_sig";
            std::string mirExpected = "v2|" + std::to_string(ehMirrorPending.size());
            std::string mirCur;
            if (DirExistsLocalW(ehMirrorOverlayDir) && ReadUtf8File(mirSigFile, mirCur) && TrimA(mirCur) == mirExpected) {
                ehMirrorCopied = static_cast<uint32_t>(ehMirrorPending.size());
            } else {
                DeleteDirRecursiveW(ehMirrorOverlayDir);
                for (const auto& mp : ehMirrorPending) {
                    EnsureDirectoriesW(ParentDirW(mp.dst));
                    std::wstring dstLong = ToLongPathW(mp.dst);
                    DeleteFileW(dstLong.c_str());
                    if (CreateHardLinkW(dstLong.c_str(), ToLongPathW(mp.src).c_str(), nullptr) ||
                        CopyFileW(ToLongPathW(mp.src).c_str(), dstLong.c_str(), FALSE)) {
                        ehMirrorCopied++;
                    }
                }
                if (ehMirrorCopied > 0) WriteUtf8File(mirSigFile, mirExpected);
            }
        }
    }

    // 4. Build candidate Root & Data layer lists (separating Root DLL mods like d3dx9_42.dll / xSE PluginPreloader & preserving translation layers!)
    std::vector<std::wstring> rootLayers;
    std::vector<std::wstring> dataLayers;
    std::vector<std::wstring> preservedForwarderLayers;
    std::vector<std::wstring> preservedTransLayers;
    std::unordered_set<std::wstring> seenRoot, seenData, seenPreserved;

    auto addRoot = [&](const std::wstring& p) {
        std::wstring low = ToLowerW(p);
        if (seenRoot.insert(low).second) rootLayers.push_back(p);
    };
    auto addData = [&](const std::wstring& p) {
        std::wstring low = ToLowerW(p);
        if (seenData.insert(low).second) dataLayers.push_back(p);
    };

    for (const auto& rl : curSec.rootLayers) {
        if (DirExistsLocalW(rl)) addRoot(rl);
    }

    // Detect Wabbajack / curated MO2 profiles so Auto-Translate / Auto-Fix NEVER re-sorts layers,
    // NEVER resurrects disabled -Mod folders or _WabbajackGameRoot\Data, and NEVER overwrites curated plugins.txt!
    bool isWabbajackCurated = FileExistsLocalW(profileDir + L"\\wabbajack_pkg\\_resolved_modlist.txt") ||
                              DirExistsLocalW(profileDir + L"\\mods\\_WabbajackGameRoot");
    if (!isWabbajackCurated && hasManifest) {
        if (auto* inf = manifest.get("info"); inf && inf->isObject()) {
            if (auto* src = inf->get("source"); src && src->isString() && ToLowerA(src->asString()) == "wabbajack") {
                isWabbajackCurated = true;
            }
        }
    }

    // Source layer list: start from existing .stratum data layers, plus any installed mod dirs not yet listed
    // (skip allModDirs on Wabbajack curated profiles so disabled -Mod folders & Stock Game root stay untouched!)
    std::vector<std::wstring> rawSources = curSec.dataLayers;
    if (!isWabbajackCurated) {
        for (const auto& md : allModDirs) rawSources.push_back(md);
    }

    std::wstring patchOverlayLow      = ToLowerW(patchesOut + L"\\CollectionPatches");
    std::wstring ehMirrorLow          = ToLowerW(ehMirrorOverlayDir);
    std::wstring ehWinnersLow         = ToLowerW(ehWinnersOverlayDir);
    std::wstring seScriptsLayerDir    = patchesOut + L"\\_StratumSeScripts";
    std::wstring seScriptsLow         = ToLowerW(seScriptsLayerDir);
    std::wstring lightFlagsOverlayDir = patchesOut + L"\\_StratumLightFlags";
    std::wstring lightFlagsLow        = ToLowerW(lightFlagsOverlayDir);
    std::wstring ba2DoctorDir         = patchesOut + L"\\_StratumBa2Doctor";
    std::wstring ba2DoctorLow         = ToLowerW(ba2DoctorDir);
    std::wstring transPrefixLow       = ToLowerW(profileDir + L"\\mods_translations\\");

    // Preserve any Engine Doctor BA2 CAS offload layers right below their parent mod layer!
    std::unordered_map<std::wstring, std::vector<std::wstring>> preservedBa2Offloads;
    {
        std::wstring lastModLow;
        for (const auto& dl : curSec.dataLayers) {
            std::wstring dlLow = ToLowerW(dl);
            if (dlLow.find(L"\\ba2_offload\\") != std::wstring::npos) {
                if (!lastModLow.empty() && DirExistsLocalW(dl)) {
                    preservedBa2Offloads[lastModLow].push_back(dl);
                }
            } else if (dlLow != patchOverlayLow && dlLow != ehMirrorLow && dlLow != ehWinnersLow &&
                       dlLow != seScriptsLow && dlLow != lightFlagsLow && dlLow != ba2DoctorLow) {
                lastModLow = dlLow;
            }
        }
    }

    auto hasBethesdaDataAssetsW = [](const std::wstring& dir) -> bool {
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(ToLongPathW(dir + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return false;
        bool found = false;
        do {
            if (fd.cFileName[0] == L'.') continue;
            std::wstring lw = ToLowerW(fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (lw == L"meshes" || lw == L"textures" || lw == L"scripts" || lw == L"interface" ||
                    lw == L"sound" || lw == L"music" || lw == L"materials" || lw == L"f4se" ||
                    lw == L"skse" || lw == L"sfse" || lw == L"mcm" || lw == L"vis" || lw == L"lodsettings") {
                    found = true; break;
                }
            } else {
                if (EndsWithPluginExtW(fd.cFileName) || lw.ends_with(L".ba2") || lw.ends_with(L".bsa")) {
                    found = true; break;
                }
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        return found;
    };

    for (const auto& lp : rawSources) {
        if (!DirExistsLocalW(lp)) continue;
        std::wstring lowLp = ToLowerW(lp);
        // Never allow Wabbajack Stock Game root (_WabbajackGameRoot or _WabbajackGameRoot\Data) to leak into Data mod layers!
        if (lowLp.find(L"\\_wabbajackgameroot") != std::wstring::npos) continue;
        if (lowLp == patchOverlayLow || lowLp == ehMirrorLow || lowLp == ehWinnersLow || lowLp == seScriptsLow ||
            lowLp == lightFlagsLow || lowLp == ba2DoctorLow ||
            lowLp.find(L"\\ba2_offload\\") != std::wstring::npos) continue; // Re-inserted cleanly below!
        // Preserve existing translation & String-Forwarder layers so Autopilot NEVER buries localizations!
        if (lowLp.rfind(transPrefixLow, 0) == 0) {
            if (seenPreserved.insert(lowLp).second) {
                if (lowLp.find(L"\\_stratumstringforwarder") != std::wstring::npos) {
                    preservedForwarderLayers.push_back(lp);
                } else {
                    preservedTransLayers.push_back(lp);
                }
            }
            continue;
        }
        // For split-root engines (Bethesda Data\ + Root, Bannerlord Modules\ + Root), separate Game Root DLL/BLSE mods.
        // For unified-root engines (Cyberpunk 2077 REDengine 4, etc.), every layer mounts directly over Game Root!
        bool isBannerlordEng = (ToLowerA(engineId) == "bannerlord");
        if (!isUnifiedRoot) {
            if (isBannerlordEng && IsBannerlordBlseRootDirW(lp)) {
                addRoot(lp);
                if (!DirExistsLocalW(lp + L"\\Modules") && !HasDirectBannerlordSubModulesW(lp)) {
                    continue;
                }
            }
            bool isSeLoader = false;
            std::wstring seLoaderName;
            if (!isBannerlordEng && IsRootDllModDir(lp, isSeLoader, seLoaderName)) {
                if (!isSeLoader || seLoaderName.empty() || !FileExistsLocalW(gameRootDir + L"\\" + seLoaderName)) {
                    addRoot(lp);
                }
                // HYBRID SE DUAL-MOUNT: expose Script Extender Papyrus Scripts\ into [root] Data\ cleanly
                // without dumping f4se_loader.exe / f4se_*.dll into Data\!
                if (isSeLoader) {
                    if (DirExistsLocalW(lp + L"\\Data\\Scripts")) {
                        addData(lp + L"\\Data");
                    } else if (DirExistsLocalW(lp + L"\\Scripts")) {
                        DeleteDirRecursiveW(seScriptsLayerDir);
                        CopyOrHardlinkDirRecursiveW(lp + L"\\Scripts", seScriptsLayerDir + L"\\Scripts");
                        addData(seScriptsLayerDir);
                    }
                    continue;
                }
                if (!DirExistsLocalW(lp + L"\\F4SE") && !DirExistsLocalW(lp + L"\\SKSE") &&
                    !DirExistsLocalW(lp + L"\\SFSE") && !DirExistsLocalW(lp + L"\\Scripts") &&
                    !DirExistsLocalW(lp + L"\\Interface") && !DirExistsLocalW(lp + L"\\Textures") &&
                    !DirExistsLocalW(lp + L"\\Meshes") && !DirExistsLocalW(lp + L"\\Sound")) {
                    continue;
                }
            }
        }
        std::wstring targetLayer = lp;
        auto itRep = fomodReplacementByOrigLow.find(lowLp);
        if (itRep != fomodReplacementByOrigLow.end()) {
            targetLayer = itRep->second;
        } else if (isBethesda && !hasBethesdaDataAssetsW(lp) && DirExistsLocalW(lp + L"\\Data") && hasBethesdaDataAssetsW(lp + L"\\Data")) {
            // Zero-copy unwrap nested Data folder when archive also had README/docs beside Data
            targetLayer = lp + L"\\Data";
            res.nestedLayersRecovered++;
        } else if (isUnifiedRoot && ToLowerA(engineId) == "cyberpunk2077") {
            std::wstring unwrapped = UnwrapNestedRedEngineLayerW(lp);
            if (unwrapped != lp) {
                targetLayer = unwrapped;
                res.nestedLayersRecovered++;
            }
        } else if (isBannerlordEng) {
            std::wstring unwrapped = UnwrapBannerlordModulesLayerW(lp);
            if (unwrapped != lp) {
                targetLayer = unwrapped;
                res.nestedLayersRecovered++;
            } else if (!HasDirectBannerlordSubModulesW(lp) && FileExistsLocalW(lp + L"\\SubModule.xml")) {
                // Naked Bannerlord module archive (SubModule.xml at root): wrap under <ModuleId>\ so VFS exposes Modules\<ModuleId>\SubModule.xml!
                stratum::engines::BannerlordModuleMeta bm;
                if (stratum::engines::ParseBannerlordSubModuleXml(lp + L"\\SubModule.xml", bm) && !bm.id.empty()) {
                    std::wstring wrapRoot = fomodOut + L"\\_blwrap_" + SanitizeFolderW(bm.id);
                    std::wstring wrapMod  = wrapRoot + L"\\" + SanitizeFolderW(bm.id);
                    DeleteDirRecursiveW(wrapRoot);
                    CopyOrHardlinkDirRecursiveW(lp, wrapMod);
                    targetLayer = wrapRoot;
                    res.nestedLayersRecovered++;
                }
            }
        }
        addData(targetLayer);
    }

    // 5. Recover deeply nested mod folders for Bethesda plugins listed in manifest.plugins / Event Horizon plugins.order (Zero-Copy!)
    auto getManifestPluginsArray = [&]() -> const JsonValue* {
        if (!hasManifest) return nullptr;
        if (auto* p = manifest.get("plugins")) {
            if (p->isArray()) return p;
            if (p->isObject()) {
                if (auto* ord = p->get("order"); ord && ord->isArray()) return ord;
            }
        }
        return nullptr;
    };
    if (isBethesda && hasManifest) {
        if (const JsonValue* plugsArr = getManifestPluginsArray()) {
            std::unordered_set<std::string> topPlugSet;
            for (const auto& dl : dataLayers) {
                WIN32_FIND_DATAW fd{};
                HANDLE h = FindFirstFileW(ToLongPathW(dl + L"\\*").c_str(), &fd);
                if (h != INVALID_HANDLE_VALUE) {
                    do {
                        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && EndsWithPluginExtW(fd.cFileName)) {
                            topPlugSet.insert(ToLowerA(WideToUtf8(fd.cFileName)));
                        }
                    } while (FindNextFileW(h, &fd));
                    FindClose(h);
                }
            }
            if (DirExistsLocalW(gameDataDir)) {
                WIN32_FIND_DATAW fd{};
                HANDLE h = FindFirstFileW(ToLongPathW(gameDataDir + L"\\*").c_str(), &fd);
                if (h != INVALID_HANDLE_VALUE) {
                    do {
                        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && EndsWithPluginExtW(fd.cFileName)) {
                            topPlugSet.insert(ToLowerA(WideToUtf8(fd.cFileName)));
                        }
                    } while (FindNextFileW(h, &fd));
                    FindClose(h);
                }
            }

            std::vector<std::string> missingPlugs;
            for (const auto& pl : plugsArr->asArray()) {
                if (!pl.isObject()) continue;
                if (pl.get("enabled") && !pl.get("enabled")->asBool()) continue;
                std::string nm = pl.get("name") ? TrimA(pl.get("name")->asString()) : "";
                if (!nm.empty() && !topPlugSet.count(ToLowerA(nm))) missingPlugs.push_back(nm);
            }

            if (!missingPlugs.empty()) {
                std::unordered_map<std::string, std::vector<std::wstring>> diskPlugs;
                IndexAllPluginsRecursive(modsDir, diskPlugs);
                for (const auto& nm : missingPlugs) {
                    auto it = diskPlugs.find(ToLowerA(nm));
                    if (it != diskPlugs.end() && !it->second.empty()) {
                        // Pick shortest path (least nested)
                        auto best = *std::min_element(it->second.begin(), it->second.end(),
                            [](const std::wstring& a, const std::wstring& b) { return a.size() < b.size(); });
                        std::wstring parent = ParentDirW(best);
                        if (seenData.insert(ToLowerW(parent)).second) {
                            dataLayers.push_back(parent);
                            res.nestedLayersRecovered++;
                        }
                    }
                }
            }
        }
    }

    // 6. Topological sort of Data layers using official modRules + reverse manifest priority (patches ON TOP!)
    size_t n = dataLayers.size();
    std::vector<int> baseScore(n, 0);
    std::unordered_map<std::string, std::vector<size_t>> layersByFileId, layersByModId, layersByName;

    for (size_t i = 0; i < n; ++i) {
        const auto& lp = dataLayers[i];
        std::wstring bnW = BaseNameW(lp);
        std::string bn = WideToUtf8(bnW);
        int score = static_cast<int>(i);

        // Check if mods_fomod\<OrigName>_f<fileId>
        size_t fTag = bn.rfind("_f");
        bool isFomodDir = false;
        if (fTag != std::string::npos && fTag + 2 < bn.size()) {
            std::string fidPart = bn.substr(fTag + 2);
            bool allDig = true;
            for (char c : fidPart) if (!std::isdigit(static_cast<unsigned char>(c))) { allDig = false; break; }
            if (allDig) {
                isFomodDir = true;
                std::string origMod = bn.substr(0, fTag);
                std::string origLow = ToLowerA(origMod);
                bool isBundledHex = (origLow.size() == 64);
                if (isBundledHex) {
                    for (char c : origLow) {
                        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) { isBundledHex = false; break; }
                    }
                }
                if (!isBundledHex) layersByFileId[fidPart].push_back(i);
                layersByName[origLow].push_back(i);
                if (!isBundledHex && manifestPosByFileId.count(fidPart)) score = manifestPosByFileId[fidPart];
                else if (manifestPosByName.count(origLow)) score = manifestPosByName[origLow];
                std::string dom, mn, ver; uint64_t mid = 0, fid = 0;
                if (ReadModNexusMeta(modsDir + L"\\" + Utf8ToWide(origMod), dom, mid, fid, mn, ver) && mid > 0) {
                    layersByModId[std::to_string(mid)].push_back(i);
                }
            }
        }

        if (!isFomodDir) {
            std::wstring modsPrefix = ToLowerW(modsDir + L"\\");
            std::wstring lpLow = ToLowerW(lp);
            std::wstring topModW = bnW;
            if (lpLow.rfind(modsPrefix, 0) == 0) {
                std::wstring rem = lp.substr(modsDir.size() + 1);
                size_t sl = rem.find(L'\\');
                topModW = (sl == std::wstring::npos) ? rem : rem.substr(0, sl);
            }
            std::string k = ToLowerA(WideToUtf8(topModW));
            layersByName[k].push_back(i);
            std::string dom, mn, ver; uint64_t mid = 0, fid = 0;
            if (ReadModNexusMeta(modsDir + L"\\" + topModW, dom, mid, fid, mn, ver)) {
                if (fid > 0) {
                    std::string fStr = std::to_string(fid);
                    layersByFileId[fStr].push_back(i);
                    if (manifestPosByFileId.count(fStr)) score = manifestPosByFileId[fStr];
                }
                if (mid > 0) {
                    std::string mStr = std::to_string(mid);
                    layersByModId[mStr].push_back(i);
                    if (score == static_cast<int>(i) && manifestPosByModId.count(mStr)) score = manifestPosByModId[mStr];
                }
            }
            if (manifestPosByName.count(k)) score = std::max(score, manifestPosByName[k]);
        }

        // Priority boosts so collection settings, patches, and ESLified replacements naturally override base mods
        std::string lowPath = ToLowerA(WideToUtf8(lp));
        if (lowPath.find("f4se settings") != std::string::npos ||
            lowPath.find("assorted patches") != std::string::npos ||
            lowPath.find("weapons patches") != std::string::npos ||
            lowPath.find("armors patches") != std::string::npos ||
            lowPath.find("patch repository") != std::string::npos) {
            score += 2000;
        } else if (lowPath.find("exopatch") != std::string::npos ||
                   lowPath.find("exofied") != std::string::npos ||
                   lowPath.find("eslified") != std::string::npos ||
                   lowPath.find("eslfied") != std::string::npos ||
                   lowPath.find("awkcr-free") != std::string::npos ||
                   lowPath.find("marked as light") != std::string::npos ||
                   lowPath.find("relightened") != std::string::npos) {
            score += 1000;
        }
        baseScore[i] = score;
    }

    std::vector<std::unordered_set<size_t>> adj(n);
    std::vector<int> indeg(n, 0);

    uint32_t ehWinnersCopied = 0;
    if (hasManifest) {
        std::unordered_map<std::string, std::vector<size_t>> md5ToLayers, lfnToLayers, compareKeyToLayers;
        std::vector<std::pair<std::string, std::vector<size_t>>> normLayerNames;
        normLayerNames.reserve(layersByName.size());
        for (const auto& kv : layersByName) {
            std::string stripped = kv.first;
            if (stripped.rfind("_manual_", 0) == 0) stripped = stripped.substr(8);
            std::string nk = normKeyAlnum(stripped);
            if (nk.size() >= 4) normLayerNames.emplace_back(std::move(nk), kv.second);
        }
        auto appendIdx = [](std::vector<size_t>& dst, const std::vector<size_t>& src) {
            for (size_t x : src) {
                if (std::find(dst.begin(), dst.end(), x) == dst.end()) dst.push_back(x);
            }
        };

        if (auto* modsArr = manifest.get("mods"); modsArr && modsArr->isArray()) {
            for (const auto& cm : modsArr->asArray()) {
                if (!cm.isObject()) continue;
                std::vector<size_t> idxs;
                std::string shaLow, stagingHashLow, expFn;
                uint64_t fid = 0, mid = 0;
                if (auto* src = cm.get("source"); src && src->isObject()) {
                    fid = src->get("fileId") ? src->get("fileId")->asUint64() : 0;
                    mid = src->get("modId")  ? src->get("modId")->asUint64()  : 0;
                    if (auto* sh = src->get("sha256"); sh && sh->isString()) shaLow = ToLowerA(sh->asString());
                    if (auto* ssh = src->get("stagingSetHash"); ssh && ssh->isString()) stagingHashLow = ToLowerA(ssh->asString());
                    if (auto* ef = src->get("expectedFilename"); ef && ef->isString()) expFn = ef->asString();

                    if (fid > 0 && layersByFileId.count(std::to_string(fid))) {
                        idxs = layersByFileId[std::to_string(fid)];
                    } else if (mid > 0 && layersByModId.count(std::to_string(mid))) {
                        idxs = layersByModId[std::to_string(mid)];
                    }
                    if (idxs.empty() && !shaLow.empty() && layersByName.count(shaLow)) {
                        idxs = layersByName[shaLow];
                    }
                    if (idxs.empty() && cm.get("name")) {
                        std::string lk = ToLowerA(WideToUtf8(SanitizeFolderW(cm.get("name")->asString())));
                        if (layersByName.count(lk)) idxs = layersByName[lk];
                        else if (layersByName.count("_manual_" + lk)) idxs = layersByName["_manual_" + lk];
                    }
                    if (idxs.empty() && !expFn.empty()) {
                        std::string ek = ToLowerA(WideToUtf8(SanitizeFolderW(expFn)));
                        if (layersByName.count(ek)) idxs = layersByName[ek];
                        else if (layersByName.count("_manual_" + ek)) idxs = layersByName["_manual_" + ek];
                    }
                    if (idxs.empty()) {
                        std::string probe = !expFn.empty() ? expFn : (cm.get("name") ? cm.get("name")->asString() : "");
                        std::string nk = normKeyAlnum(probe);
                        if (nk.size() >= 6) {
                            for (const auto& nl : normLayerNames) {
                                if (nl.first == nk || nl.first.find(nk) != std::string::npos ||
                                    (nl.first.size() >= 6 && nk.find(nl.first) != std::string::npos)) {
                                    idxs = nl.second;
                                    break;
                                }
                            }
                        }
                    }
                    if (!idxs.empty()) {
                        if (auto* md5 = src->get("md5"); md5 && !md5->asString().empty()) {
                            appendIdx(md5ToLayers[ToLowerA(md5->asString())], idxs);
                        }
                        if (auto* lfn = src->get("logicalFilename"); lfn && !lfn->asString().empty()) {
                            appendIdx(lfnToLayers[ToLowerA(lfn->asString())], idxs);
                        }
                        if (!shaLow.empty()) {
                            appendIdx(compareKeyToLayers["external:" + shaLow], idxs);
                        }
                        if (!stagingHashLow.empty()) {
                            appendIdx(compareKeyToLayers["external:staging:" + stagingHashLow], idxs);
                        }
                        if (mid > 0 && fid > 0) {
                            appendIdx(compareKeyToLayers["nexus:" + std::to_string(mid) + ":" + std::to_string(fid)], idxs);
                        }
                    }
                }
                if (!idxs.empty()) {
                    if (cm.get("name") && !cm.get("name")->asString().empty()) {
                        appendIdx(lfnToLayers[ToLowerA(cm.get("name")->asString())], idxs);
                    }
                    if (auto* ck = cm.get("compareKey"); ck && ck->isString() && !ck->asString().empty()) {
                        appendIdx(compareKeyToLayers[ToLowerA(TrimA(ck->asString()))], idxs);
                    }
                }
            }
        }

        auto resolveRef = [&](const JsonValue* refObj) -> std::vector<size_t> {
            if (!refObj || !refObj->isObject()) return {};
            if (auto* v = refObj->get("fileMD5"); v && !v->asString().empty()) {
                auto it = md5ToLayers.find(ToLowerA(v->asString()));
                if (it != md5ToLayers.end()) return it->second;
            }
            if (auto* v = refObj->get("logicalFileName"); v && !v->asString().empty()) {
                auto it = lfnToLayers.find(ToLowerA(v->asString()));
                if (it != lfnToLayers.end()) return it->second;
            }
            for (const char* field : { "idHint", "fileExpression" }) {
                if (auto* v = refObj->get(field); v && !v->asString().empty()) {
                    std::string mid = ExtractModIdHintFromRuleStr(v->asString());
                    if (!mid.empty() && layersByModId.count(mid)) return layersByModId[mid];
                }
            }
            return {};
        };

        auto resolveEhKey = [&](const std::string& rawKey) -> std::vector<size_t> {
            std::string k = ToLowerA(TrimA(rawKey));
            if (k.empty()) return {};
            auto it = compareKeyToLayers.find(k);
            if (it != compareKeyToLayers.end()) return it->second;
            if (k.rfind("nexus:", 0) == 0) {
                size_t c1 = k.find(':', 6);
                if (c1 != std::string::npos) {
                    std::string mStr = k.substr(6, c1 - 6);
                    std::string fStr = k.substr(c1 + 1);
                    if (!fStr.empty() && layersByFileId.count(fStr)) return layersByFileId[fStr];
                    if (!mStr.empty() && layersByModId.count(mStr)) return layersByModId[mStr];
                }
            } else if (k.rfind("external:", 0) == 0) {
                std::string rest = k.substr(9);
                if (layersByName.count(rest)) return layersByName[rest];
            }
            return {};
        };

        auto addRuleEdges = [&](const std::string& rtype, const std::vector<size_t>& srcIdxs, const std::vector<size_t>& refIdxs) {
            if (srcIdxs.empty() || refIdxs.empty()) return;
            res.modRulesResolved++;
            const auto& winners = (rtype == "after") ? srcIdxs : refIdxs;
            const auto& losers  = (rtype == "after") ? refIdxs : srcIdxs;
            for (size_t w : winners) {
                for (size_t l : losers) {
                    if (w == l) continue;
                    if (adj[w].insert(l).second) indeg[l]++;
                }
            }
        };

        // Vortex collection.json object-based modRules[]
        if (auto* rules = manifest.get("modRules"); rules && rules->isArray()) {
            for (const auto& r : rules->asArray()) {
                if (!r.isObject()) continue;
                std::string rtype = r.get("type") ? ToLowerA(r.get("type")->asString()) : "";
                if (rtype != "after" && rtype != "before") continue;
                addRuleEdges(rtype, resolveRef(r.get("source")), resolveRef(r.get("reference")));
            }
        }

        // Event Horizon manifest.json string-keyed rules[] ("nexus:<modId>:<fileId>" / "external:<sha256>" / "external:staging:<hash>")
        if (auto* ehRules = manifest.get("rules"); ehRules && ehRules->isArray()) {
            for (const auto& r : ehRules->asArray()) {
                if (!r.isObject()) continue;
                std::string rtype = r.get("type") ? ToLowerA(r.get("type")->asString()) : "";
                if (rtype != "after" && rtype != "before") continue;
                const JsonValue* sVal   = r.get("source");
                const JsonValue* refVal = r.get("reference");
                if (sVal && sVal->isString() && refVal && refVal->isString()) {
                    addRuleEdges(rtype, resolveEhKey(sVal->asString()), resolveEhKey(refVal->asString()));
                }
            }
        }

        // Event Horizon manifest.json per-file deployment.winners[] (zero-copy hardlink overlay for exact per-file conflict resolution!)
        if (isEventHorizonManifest) {
            if (auto* depObj = manifest.get("deployment"); depObj && depObj->isObject()) {
                if (auto* winArr = depObj->get("winners"); winArr && winArr->isArray() && !winArr->asArray().empty()) {
                    std::wstring winSigFile = ehWinnersOverlayDir + L"\\.stratum_winners_sig";
                    std::string winExpected = "v1|" + std::to_string(winArr->asArray().size());
                    std::string winCur;
                    if (DirExistsLocalW(ehWinnersOverlayDir) && ReadUtf8File(winSigFile, winCur) && TrimA(winCur) == winExpected) {
                        ehWinnersCopied = static_cast<uint32_t>(winArr->asArray().size());
                    } else {
                        DeleteDirRecursiveW(ehWinnersOverlayDir);
                        for (const auto& wObj : winArr->asArray()) {
                            if (!wObj.isObject()) continue;
                            std::string modKey = (wObj.get("mod") && wObj.get("mod")->isString()) ? ToLowerA(TrimA(wObj.get("mod")->asString())) : "";
                            const auto* pArr = wObj.get("paths");
                            if (modKey.empty() || !pArr || !pArr->isArray()) continue;
                            auto idxs = resolveEhKey(modKey);
                            auto itStage = ehStagingSrcByKey.find(modKey);

                            for (const auto& pv : pArr->asArray()) {
                                if (!pv.isString()) continue;
                                std::string rel = pv.asString();
                                if (rel.empty() || rel.find("..") != std::string::npos || rel[0] == '/' || rel[0] == '\\' || rel.find(':') != std::string::npos) continue;
                                std::string relNorm = ToLowerA(rel);
                                for (char& c : relNorm) if (c == '/') c = '\\';
                                std::wstring relW = Utf8ToWide(rel);
                                std::replace(relW.begin(), relW.end(), L'/', L'\\');

                                std::wstring srcFile;
                                if (itStage != ehStagingSrcByKey.end()) {
                                    auto itF = itStage->second.find(relNorm);
                                    if (itF != itStage->second.end() && FileExistsLocalW(itF->second)) srcFile = itF->second;
                                }
                                if (srcFile.empty()) {
                                    for (size_t li : idxs) {
                                        std::wstring cand = dataLayers[li] + L"\\" + relW;
                                        if (FileExistsLocalW(cand)) { srcFile = cand; break; }
                                    }
                                }
                                if (srcFile.empty()) continue;

                                std::wstring dst = ehWinnersOverlayDir + L"\\" + relW;
                                EnsureDirectoriesW(ParentDirW(dst));
                                std::wstring dstLong = ToLongPathW(dst);
                                DeleteFileW(dstLong.c_str());
                                if (CreateHardLinkW(dstLong.c_str(), ToLongPathW(srcFile).c_str(), nullptr) ||
                                    CopyFileW(ToLongPathW(srcFile).c_str(), dstLong.c_str(), FALSE)) {
                                    ehWinnersCopied++;
                                }
                            }
                        }
                        if (ehWinnersCopied > 0) WriteUtf8File(winSigFile, winExpected);
                    }
                }
            }
        }
    }

    // Kahn's topological sort breaking ties by HIGHEST baseScore FIRST (so patches & later mods sit at TOP!)
    // For Wabbajack / curated MO2 profiles (no Vortex modRules/mods[]), strictly preserve the exact top-to-bottom priority order!
    std::vector<std::wstring> sortedDataLayers;
    sortedDataLayers.reserve(n + 8);
    if (isWabbajackCurated) {
        for (size_t i = 0; i < n; ++i) {
            sortedDataLayers.push_back(dataLayers[i]);
            if (!preservedBa2Offloads.empty()) {
                auto itOff = preservedBa2Offloads.find(ToLowerW(dataLayers[i]));
                if (itOff != preservedBa2Offloads.end()) {
                    for (const auto& offDir : itOff->second) sortedDataLayers.push_back(offDir);
                }
            }
        }
    } else {
        std::vector<bool> visited(n, false);
        for (size_t step = 0; step < n; ++step) {
            size_t best = n;
            int bestSc = std::numeric_limits<int>::min();
            for (size_t i = 0; i < n; ++i) {
                if (!visited[i] && indeg[i] == 0 && baseScore[i] > bestSc) {
                    bestSc = baseScore[i];
                    best = i;
                }
            }
            if (best == n) {
                for (size_t i = 0; i < n; ++i) {
                    if (!visited[i] && baseScore[i] > bestSc) {
                        bestSc = baseScore[i];
                        best = i;
                    }
                }
                if (best != n) {
                    res.warnings.push_back("modRules cycle broken deterministically by manifest order at: " + WideToUtf8(BaseNameW(dataLayers[best])));
                }
            }
            if (best == n) break;
            visited[best] = true;
            sortedDataLayers.push_back(dataLayers[best]);
            if (!preservedBa2Offloads.empty()) {
                auto itOff = preservedBa2Offloads.find(ToLowerW(dataLayers[best]));
                if (itOff != preservedBa2Offloads.end()) {
                    for (const auto& offDir : itOff->second) sortedDataLayers.push_back(offDir);
                }
            }
            for (size_t v : adj[best]) indeg[v]--;
        }
    }

    // 7. Apply BSDIFF40 .diff binary patches from manifest\patches\ into non-destructive mods_patches\!
    bool hasCollectionPatchesAtTop = false;
    std::wstring patchesSrcDir = manifestDir + L"\\patches";
    if (!manifestDir.empty() && DirExistsLocalW(patchesSrcDir)) {
        std::vector<std::pair<std::wstring, std::wstring>> diffs;
        CollectDiffFilesRecursive(patchesSrcDir, patchesSrcDir, diffs);
        if (!diffs.empty()) {
            std::wstring patchOverlayDir = patchesOut + L"\\CollectionPatches";
            DeleteDirRecursiveW(patchOverlayDir);
            EnsureDirectoriesW(patchOverlayDir);
            bool anyPatched = false;

            for (const auto& df : diffs) {
                // df.second is "<ModPatchFolder>\<relTarget>.diff"
                size_t firstSl = df.second.find(L'\\');
                if (firstSl == std::wstring::npos) continue;
                std::wstring relWithDiff = df.second.substr(firstSl + 1);
                if (relWithDiff.size() <= 5) continue;
                std::wstring relTarget = relWithDiff.substr(0, relWithDiff.size() - 5); // strip ".diff"

                // Find current winning original file across sortedDataLayers
                std::wstring origPath;
                for (const auto& dl : sortedDataLayers) {
                    std::wstring cand = dl + L"\\" + relTarget;
                    if (FileExistsLocalW(cand)) { origPath = cand; break; }
                }
                if (origPath.empty()) continue;

                std::wstring dstPatched = patchOverlayDir + L"\\" + relTarget;
                std::string pErr;
                if (ApplyBsdiff40Patch(origPath, df.first, dstPatched, pErr)) {
                    res.patchesApplied++;
                    anyPatched = true;
                } else {
                    res.patchesFailed++;
                    res.warnings.push_back("BSDIFF failed on " + WideToUtf8(relTarget) + ": " + pErr);
                }
            }
            if (anyPatched) {
                // Mount patched overlay above base collection layers
                sortedDataLayers.insert(sortedDataLayers.begin(), patchOverlayDir);
                hasCollectionPatchesAtTop = true;
            }
        }
    }

    // 7.4 Mount Event Horizon author-baked mirror overrides & per-file deployment.winners above base layers!
    if (ehMirrorCopied > 0 && DirExistsLocalW(ehMirrorOverlayDir)) {
        auto insMir = hasCollectionPatchesAtTop ? (sortedDataLayers.begin() + 1) : sortedDataLayers.begin();
        sortedDataLayers.insert(insMir, ehMirrorOverlayDir);
        res.patchesApplied += ehMirrorCopied;
    }
    if (ehWinnersCopied > 0 && DirExistsLocalW(ehWinnersOverlayDir)) {
        auto insWin = hasCollectionPatchesAtTop ? (sortedDataLayers.begin() + 1) : sortedDataLayers.begin();
        sortedDataLayers.insert(insWin, ehWinnersOverlayDir);
    }

    // 7.5 Post-Sort Binary Translation Quarantine Gate + Re-insert Localization Layers:
    //     Compares every active translation plugin against the TRUE sorted collection base plugin (including
    //     compacted ESL replacements like Anatomy Tailor / Empowered / 4estGimp / bundled overrides).
    //     Any translation ESP with missing FormIDs, record signature mismatches, or un-compacted FormIDs (>0x0FFF)
    //     over an ESL base is safely quarantined to *.stratum_disabled so StringForwarder can forward its strings by EDID!
    std::string detectedTransLang;
    auto extractLangFromTransPath = [&](const std::wstring& p) {
        if (!detectedTransLang.empty()) return;
        std::wstring low = ToLowerW(p);
        if (low.rfind(transPrefixLow, 0) == 0) {
            std::wstring rem = p.substr(transPrefixLow.size());
            size_t sl = rem.find_first_of(L"\\/");
            std::wstring lg = (sl == std::wstring::npos) ? rem : rem.substr(0, sl);
            if (!lg.empty()) detectedTransLang = ToLowerA(WideToUtf8(lg));
        }
    };
    for (const auto& p : preservedTransLayers) extractLangFromTransPath(p);
    for (const auto& p : preservedForwarderLayers) extractLangFromTransPath(p);

    if (isBethesda && !preservedTransLayers.empty()) {
        std::unordered_map<std::string, std::wstring> winningBasePluginPath;
        for (const auto& dl : sortedDataLayers) {
            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileW(ToLongPathW(dl + L"\\*").c_str(), &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && EndsWithPluginExtW(fd.cFileName)) {
                        std::string lk = ToLowerA(WideToUtf8(fd.cFileName));
                        if (!winningBasePluginPath.count(lk)) winningBasePluginPath[lk] = dl + L"\\" + fd.cFileName;
                    }
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
        }
        for (const auto& td : preservedTransLayers) {
            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileW(ToLongPathW(td + L"\\*").c_str(), &fd);
            if (h != INVALID_HANDLE_VALUE) {
                std::vector<std::wstring> toQuarantine;
                do {
                    if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && EndsWithPluginExtW(fd.cFileName)) {
                        std::string lk = ToLowerA(WideToUtf8(fd.cFileName));
                        auto itBase = winningBasePluginPath.find(lk);
                        if (itBase != winningBasePluginPath.end()) {
                            std::wstring trFull = td + L"\\" + fd.cFileName;
                            PluginFormTableInfo trFt = InspectPluginFormTable(trFull);
                            PluginFormTableInfo bsFt = InspectPluginFormTable(itBase->second);
                            bool compat = trFt.valid && bsFt.valid && (trFt.isEsm == bsFt.isEsm);
                            if (compat && bsFt.isEsl && !trFt.isEsl && trFt.maxSelfLocalFormId > 0x0FFFu) compat = false;
                            if (compat && trFt.forms.size() != bsFt.forms.size()) compat = false;
                            if (compat) {
                                for (const auto& kv : bsFt.forms) {
                                    auto tit = trFt.forms.find(kv.first);
                                    if (tit == trFt.forms.end() || tit->second != kv.second) { compat = false; break; }
                                }
                            }
                            if (!compat) toQuarantine.push_back(std::move(trFull));
                        }
                    }
                } while (FindNextFileW(h, &fd));
                FindClose(h);
                for (const auto& qPath : toQuarantine) {
                    if (MoveFileExW(ToLongPathW(qPath).c_str(), ToLongPathW(qPath + L".stratum_disabled").c_str(), MOVEFILE_REPLACE_EXISTING)) {
                        res.translationsQuarantined++;
                    }
                }
            }
        }
    }

    if (!preservedTransLayers.empty()) {
        auto insertPos = hasCollectionPatchesAtTop ? (sortedDataLayers.begin() + 1) : sortedDataLayers.begin();
        sortedDataLayers.insert(insertPos, preservedTransLayers.begin(), preservedTransLayers.end());
    }
    if (!isBethesda && !preservedForwarderLayers.empty()) {
        sortedDataLayers.insert(sortedDataLayers.begin(), preservedForwarderLayers.begin(), preservedForwarderLayers.end());
    }
    if (!curSec.dataHides.empty() && DirExistsLocalW(ba2DoctorDir)) {
        sortedDataLayers.insert(sortedDataLayers.begin(), ba2DoctorDir);
    }

    std::wstring docsVirt = curSec.docsVirt;
    std::wstring appVirt  = curSec.appDataVirt;
    if (docsVirt.empty() || appVirt.empty()) {
        wchar_t up[MAX_PATH]{}, la[MAX_PATH]{};
        GetEnvironmentVariableW(L"USERPROFILE", up, MAX_PATH);
        GetEnvironmentVariableW(L"LOCALAPPDATA", la, MAX_PATH);
        std::wstring gameSub = (engineId == "skyrimse") ? L"Skyrim Special Edition"
                             : (engineId == "starfield") ? L"Starfield" : L"Fallout4";
        if (docsVirt.empty()) docsVirt = std::wstring(up) + L"\\Documents\\My Games\\" + gameSub;
        if (appVirt.empty())  appVirt  = std::wstring(la) + L"\\" + gameSub;
    }

    auto writeStratumProfile = [&]() {
        std::ostringstream strat;
        strat << "# STRATUM Multi-Engine Profile (Autopilot Verified)\n";
        strat << "# autopilot_schema=7\n";
        strat << "# engine=" << (engineId.empty() ? "fallout4" : engineId) << "\n\n";
        if (isUnifiedRoot) {
            strat << "[root]\n";
            strat << "virtual=" << WideToUtf8(gameRootDir) << "\n";
            strat << "overwrite=" << WideToUtf8(profileDir + L"\\overwrite\\Root") << "\n";
            strat << "fork_overwrite=" << WideToUtf8(profileDir + L"\\overwrite\\ForkData") << "\n";
            strat << "isolate=0\n";
            for (const auto& fl : curSec.forkLayers) strat << "fork_layer=" << WideToUtf8(fl) << "\n";
            for (const auto& dl : sortedDataLayers)  strat << "layer=" << WideToUtf8(dl) << "\n";
            for (const auto& hd : curSec.dataHides)  strat << "hide=" << hd << "\n";
        } else {
            strat << "[root]\n";
            strat << "virtual=" << WideToUtf8(gameRootDir) << "\n";
            strat << "overwrite=" << WideToUtf8(profileDir + L"\\overwrite\\Root") << "\n";
            strat << "isolate=0\n";
            for (const auto& rl : rootLayers) strat << "layer=" << WideToUtf8(rl) << "\n";
            strat << "\n[root]\n";
            strat << "virtual=" << WideToUtf8(gameDataDir) << "\n";
            strat << "overwrite=" << WideToUtf8(profileDir + L"\\overwrite\\Data") << "\n";
            strat << "fork_overwrite=" << WideToUtf8(profileDir + L"\\overwrite\\ForkData") << "\n";
            strat << "isolate=0\n";
            for (const auto& fl : curSec.forkLayers) strat << "fork_layer=" << WideToUtf8(fl) << "\n";
            for (const auto& dl : sortedDataLayers)  strat << "layer=" << WideToUtf8(dl) << "\n";
            for (const auto& hd : curSec.dataHides)  strat << "hide=" << hd << "\n";
        }
        strat << "\n[root]\n";
        strat << "virtual=" << WideToUtf8(docsVirt) << "\n";
        strat << "overwrite=" << WideToUtf8(docsDir) << "\n";
        strat << "isolate=1\n\n";
        strat << "[root]\n";
        strat << "virtual=" << WideToUtf8(appVirt) << "\n";
        strat << "overwrite=" << WideToUtf8(appDataDir) << "\n";
        strat << "isolate=1\n";
        WriteUtf8File(profilePath, strat.str());
    };

    // 8. Generate verified plugins.txt + loadorder.txt + EDID String Forwarder + ESL Light-Flag Overlay + Custom.ini for Bethesda engines!
    if (isBethesda) {
        std::unordered_map<std::string, std::wstring> winningPluginPath;
        std::unordered_set<std::string> winningIsTranslation;
        std::unordered_map<std::string, std::vector<std::wstring>> lowerNonTransPaths;
        for (const auto& dl : sortedDataLayers) {
            bool isTransLayer = (ToLowerW(dl).rfind(transPrefixLow, 0) == 0);
            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileW(ToLongPathW(dl + L"\\*").c_str(), &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && EndsWithPluginExtW(fd.cFileName)) {
                        std::string lk = ToLowerA(WideToUtf8(fd.cFileName));
                        std::wstring fp = dl + L"\\" + fd.cFileName;
                        if (!winningPluginPath.count(lk)) {
                            winningPluginPath[lk] = std::move(fp);
                            if (isTransLayer) winningIsTranslation.insert(lk);
                        } else if (!isTransLayer && winningIsTranslation.count(lk)) {
                            lowerNonTransPaths[lk].push_back(std::move(fp));
                        }
                    }
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
        }
        std::unordered_set<std::string> basePlugSet;
        if (DirExistsLocalW(gameDataDir)) {
            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileW(ToLongPathW(gameDataDir + L"\\*").c_str(), &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && EndsWithPluginExtW(fd.cFileName)) {
                        std::string lk = ToLowerA(WideToUtf8(fd.cFileName));
                        basePlugSet.insert(lk);
                        if (!winningPluginPath.count(lk)) winningPluginPath[lk] = gameDataDir + L"\\" + fd.cFileName;
                    }
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
        }

        static const std::unordered_set<std::string> kVanillaBase = {
            "fallout4.esm", "dlcrobot.esm", "dlcworkshop01.esm", "dlccoast.esm",
            "dlcworkshop02.esm", "dlcworkshop03.esm", "dlcnukaworld.esm",
            "skyrim.esm", "update.esm", "dawnguard.esm", "hearthfires.esm", "dragonborn.esm",
            "starfield.esm", "constellation.esm", "oldmars.esm", "sfbgs003.esm", "sfbgs004.esm",
            "sfbgs006.esm", "sfbgs007.esm", "sfbgs008.esm"
        };

        uint32_t lightFlagBit = 0x0200u;
        if (hasManifest) {
            if (auto* pObj = manifest.get("plugins"); pObj && pObj->isObject()) {
                if (auto* lfb = pObj->get("lightFlagBit")) {
                    uint64_t v = lfb->asUint64(0);
                    if (v > 0 && v <= 0xFFFFFFFFULL) lightFlagBit = static_cast<uint32_t>(v);
                }
            }
        }

        std::vector<std::string> candidates;
        std::unordered_set<std::string> seenPlug;
        std::unordered_set<std::string> manifestLightPlugs;
        bool usedCuratedPluginsTxt = false;
        std::vector<std::string> curatedDisabledPlugins;
        if (const JsonValue* plugsOrderArr = getManifestPluginsArray()) {
            for (const auto& pl : plugsOrderArr->asArray()) {
                if (!pl.isObject()) continue;
                if (pl.get("enabled") && !pl.get("enabled")->asBool()) continue;
                std::string nm = pl.get("name") ? TrimA(pl.get("name")->asString()) : "";
                std::string lk = ToLowerA(nm);
                if (nm.empty() || kVanillaBase.count(lk) || !seenPlug.insert(lk).second) continue;
                bool wantLight = (pl.get("light") && pl.get("light")->asBool()) ||
                                 (pl.get("esl")   && pl.get("esl")->asBool());
                if (wantLight) manifestLightPlugs.insert(lk);
                auto it = winningPluginPath.find(lk);
                if (it != winningPluginPath.end()) {
                    candidates.push_back(WideToUtf8(BaseNameW(it->second)));
                }
            }
            // Keep any Engine Doctor merged texture dummy ESLs (StratumBatch_*.esl) active!
            if (!curSec.dataHides.empty() && DirExistsLocalW(ba2DoctorDir)) {
                for (const auto& kv : winningPluginPath) {
                    if (kv.first.rfind("stratumbatch_", 0) == 0 && kv.first.ends_with(".esl") && seenPlug.insert(kv.first).second) {
                        candidates.push_back(WideToUtf8(BaseNameW(kv.second)));
                    }
                }
            }
        } else {
            // Prefer curated Wabbajack / MO2 plugins.txt order if available before falling back to alphabetical auto-discovery!
            std::string curatedRaw;
            std::wstring origWjPlugs = appDataDir + L"\\plugins.wabbajack_orig.txt";
            std::wstring curPlugs    = appDataDir + L"\\plugins.txt";
            if (FileExistsLocalW(origWjPlugs) && ReadUtf8File(origWjPlugs, curatedRaw) && !curatedRaw.empty()) {
                usedCuratedPluginsTxt = true;
            } else if (FileExistsLocalW(curPlugs) && ReadUtf8File(curPlugs, curatedRaw) && !curatedRaw.empty()) {
                if (curatedRaw.rfind("# Generated automatically by STRATUM Collection Autopilot", 0) != 0) {
                    usedCuratedPluginsTxt = true;
                }
            }
            if (usedCuratedPluginsTxt) {
                std::istringstream piss(curatedRaw);
                std::string pline;
                while (std::getline(piss, pline)) {
                    pline = TrimA(pline);
                    if (pline.empty() || pline[0] == '#') continue;
                    bool en = false;
                    std::string nm = pline;
                    if (!nm.empty() && nm[0] == '*') { en = true; nm = TrimA(nm.substr(1)); }
                    std::string lk = ToLowerA(nm);
                    if (nm.empty() || kVanillaBase.count(lk) || !seenPlug.insert(lk).second) continue;
                    auto it = winningPluginPath.find(lk);
                    if (it != winningPluginPath.end()) {
                        if (en) candidates.push_back(WideToUtf8(BaseNameW(it->second)));
                        else    curatedDisabledPlugins.push_back(WideToUtf8(BaseNameW(it->second)));
                    }
                }
                if (!curSec.dataHides.empty() && DirExistsLocalW(ba2DoctorDir)) {
                    for (const auto& kv : winningPluginPath) {
                        if (kv.first.rfind("stratumbatch_", 0) == 0 && kv.first.ends_with(".esl") && seenPlug.insert(kv.first).second) {
                            candidates.push_back(WideToUtf8(BaseNameW(kv.second)));
                        }
                    }
                }
            } else {
                // Fallback for collections without explicit plugins[] list: auto-discover .esm -> .esl -> .esp!
                std::vector<std::string> esms, esls, esps;
                for (const auto& kv : winningPluginPath) {
                    if (kVanillaBase.count(kv.first) || basePlugSet.count(kv.first)) continue;
                    std::string bn = WideToUtf8(BaseNameW(kv.second));
                    if (kv.first.ends_with(".esm")) esms.push_back(bn);
                    else if (kv.first.ends_with(".esl")) esls.push_back(bn);
                    else esps.push_back(bn);
                }
                std::sort(esms.begin(), esms.end());
                std::sort(esls.begin(), esls.end());
                std::sort(esps.begin(), esps.end());
                candidates.insert(candidates.end(), esms.begin(), esms.end());
                candidates.insert(candidates.end(), esls.begin(), esls.end());
                candidates.insert(candidates.end(), esps.begin(), esps.end());
            }
        }

        // Iterative binary TES4 MAST validation: prune any plugin with a missing master so game NEVER CTDs!
        std::unordered_set<std::string> enabledSet = kVanillaBase;
        for (const auto& bp : basePlugSet) enabledSet.insert(bp);
        for (const auto& c : candidates) enabledSet.insert(ToLowerA(c));

        std::unordered_map<std::string, Tes4HeaderInfo> hdrCache;
        for (const auto& c : candidates) {
            std::string lk = ToLowerA(c);
            hdrCache[lk] = ReadTes4Header(winningPluginPath[lk]);
        }

        bool changed = true;
        while (changed) {
            changed = false;
            std::vector<std::string> next;
            next.reserve(candidates.size());
            for (const auto& c : candidates) {
                std::string lk = ToLowerA(c);
                const auto& hi = hdrCache[lk];
                bool ok = true;
                for (const auto& m : hi.masters) {
                    if (!enabledSet.count(ToLowerA(m))) { ok = false; break; }
                }
                if (!ok) {
                    enabledSet.erase(lk);
                    res.pluginsDroppedMissingMaster++;
                    changed = true;
                } else {
                    next.push_back(c);
                }
            }
            candidates = std::move(next);
        }

        // Write plugins.txt + loadorder.txt before StringForwarder so enabled plugin filter is 100% up-to-date
        {
            std::ostringstream ptxt, lo;
            ptxt << (usedCuratedPluginsTxt
                        ? "# Curated load order preserved by STRATUM\r\n"
                        : "# Generated automatically by STRATUM Collection Autopilot\r\n");
            for (const auto& c : candidates) {
                ptxt << "*" << c << "\r\n";
                lo << c << "\r\n";
            }
            for (const auto& dc : curatedDisabledPlugins) {
                ptxt << dc << "\r\n";
            }
            WriteUtf8File(appDataDir + L"\\plugins.txt", ptxt.str());
            WriteUtf8File(appDataDir + L"\\loadorder.txt", lo.str());
            res.pluginsEnabled = static_cast<uint32_t>(candidates.size());
        }

        // Rebuild _StratumStringForwarder cleanly over the true sorted +ESL-compacted base plugins (using EDID + FormID!)
        // and always purge stale CellOffsetGeneratorF4SE .fco caches so worldspace cell offsets regenerate cleanly!
        DeleteDirRecursiveW(lightFlagsOverlayDir);
        DeleteDirRecursiveW(profileDir + L"\\overwrite\\Data\\CellOffsets");
        DeleteDirRecursiveW(profileDir + L"\\overwrite\\Root\\Data\\CellOffsets");
        if (!detectedTransLang.empty()) {
            std::wstring fwdDir = profileDir + L"\\mods_translations\\" + Utf8ToWide(detectedTransLang) + L"\\_StratumStringForwarder";
            DeleteDirRecursiveW(fwdDir);
            writeStratumProfile();
            std::wstring wsCacheRoot = ParentDirW(ParentDirW(profileDir)) + L"\\cache";
            auto fr = RunAutoStringForwarder(profileDir, profilePath, gameDataDir, engineId, detectedTransLang, wsCacheRoot);
            res.stringsForwarded = fr.stringsForwarded;
            if (fr.ok && fr.pluginsPatched > 0 && DirExistsLocalW(fwdDir)) {
                sortedDataLayers.insert(sortedDataLayers.begin(), fwdDir);
                for (const auto& pn : fr.patchedPlugins) {
                    std::string lk = ToLowerA(pn);
                    std::wstring fp = fwdDir + L"\\" + Utf8ToWide(pn);
                    if (FileExistsLocalW(fp)) {
                        auto prevIt = winningPluginPath.find(lk);
                        if (prevIt != winningPluginPath.end() && !winningIsTranslation.count(lk)) {
                            lowerNonTransPaths[lk].push_back(prevIt->second);
                        }
                        winningPluginPath[lk] = fp;
                        winningIsTranslation.insert(lk);
                        hdrCache[lk] = ReadTes4Header(fp);
                    }
                }
            }
        }

        // Non-destructive ESL Light-Flag Synchronizer (mods_patches\_StratumLightFlags):
        // Syncs bit 0x0200 ONLY onto ESL-safe (maxSelfLocalFormId <= 0x0FFF) copies of winning plugins!
        for (const auto& c : candidates) {
            std::string lk = ToLowerA(c);
            if (lk.ends_with(".esl")) continue;
            auto itHdr = hdrCache.find(lk);
            if (itHdr == hdrCache.end() || !itHdr->second.valid) continue;
            auto& hi = itHdr->second;
            if (hi.isEsl || (hi.flags & lightFlagBit) != 0) continue;

            bool shouldBeLight = (manifestLightPlugs.count(lk) != 0);
            if (!shouldBeLight && winningIsTranslation.count(lk)) {
                auto itLow = lowerNonTransPaths.find(lk);
                if (itLow != lowerNonTransPaths.end()) {
                    for (const auto& lp : itLow->second) {
                        if (ReadTes4Header(lp).isEsl) { shouldBeLight = true; break; }
                    }
                }
            }
            if (shouldBeLight) {
                auto itWin = winningPluginPath.find(lk);
                if (itWin != winningPluginPath.end() &&
                    CopyPluginWithLightFlagW(itWin->second, lightFlagsOverlayDir + L"\\" + Utf8ToWide(c), lightFlagBit)) {
                    hi.flags |= lightFlagBit;
                    hi.isEsl = true;
                    res.lightFlagsSynced++;
                } else {
                    res.warnings.push_back("Skipped unsafe ESL flag (>0x0FFF) on: " + c);
                }
            }
        }
        if (res.lightFlagsSynced > 0) {
            sortedDataLayers.insert(sortedDataLayers.begin(), lightFlagsOverlayDir);
        }

        for (const auto& c : candidates) {
            const auto& hi = hdrCache[ToLowerA(c)];
            if (hi.isEsl) res.pluginsEslSlots++;
            else res.pluginsFullSlots++;
        }

        // Ensure Custom.ini enables loose files + seed Prefs.ini native monitor resolution + Creation Club catalog!
        SeedDefaultBethesdaProfileInis(profileDir, gameRootDir, engineId);

        // Apply Event Horizon manifest.json -> gameIni.files[] (Fallout4.ini, Fallout4Prefs.ini, Fallout4Custom.ini),
        // preserving user's native monitor resolution in *Prefs.ini!
        if (hasManifest && isEventHorizonManifest) {
            if (auto* giObj = manifest.get("gameIni"); giObj && giObj->isObject()) {
                if (auto* fArr = giObj->get("files"); fArr && fArr->isArray()) {
                    for (const auto& fi : fArr->asArray()) {
                        if (!fi.isObject()) continue;
                        std::string fn = (fi.get("fileName") && fi.get("fileName")->isString()) ? TrimA(fi.get("fileName")->asString()) : "";
                        std::string fnLow = ToLowerA(fn);
                        if (fn.empty() || !fnLow.ends_with(".ini") || fn.find("..") != std::string::npos ||
                            fn.find('/') != std::string::npos || fn.find('\\') != std::string::npos) continue;
                        const auto* sArr = fi.get("settings");
                        if (!sArr || !sArr->isArray()) continue;

                        bool isPrefs  = (fnLow.find("prefs.ini") != std::string::npos);
                        bool isCustom = (fnLow.find("custom.ini") != std::string::npos);
                        std::map<std::string, std::vector<std::pair<std::string, std::string>>> bySec;
                        for (const auto& st : sArr->asArray()) {
                            if (!st.isObject()) continue;
                            std::string sec = st.get("section") ? TrimA(st.get("section")->asString()) : "";
                            std::string key = st.get("key")     ? TrimA(st.get("key")->asString())     : "";
                            std::string val = st.get("value")   ? st.get("value")->asString()           : "";
                            if (sec.empty() || key.empty()) continue;
                            // Strip accidental ":Section" suffix on key names (e.g. "fSunUpdateThreshold:Display")
                            size_t col = key.find(':');
                            if (col != std::string::npos && col > 0) key = key.substr(0, col);
                            std::string kLow = ToLowerA(key);
                            if (isPrefs && (kLow == "isize w" || kLow == "isize h" || kLow == "bfull screen" || kLow == "bborderless")) {
                                continue; // Keep user's native monitor resolution!
                            }
                            bySec[sec].emplace_back(key, val);
                        }
                        if (isCustom) {
                            bySec["Archive"].emplace_back("bInvalidateOlderFiles", "1");
                            bySec["Archive"].emplace_back("sResourceDataDirsFinal", "");
                        }
                        std::wstring iniPath = docsDir + L"\\" + Utf8ToWide(fn);
                        std::string curRaw;
                        ReadUtf8File(iniPath, curRaw);
                        for (const auto& kv : bySec) {
                            curRaw = SetIniKeyValues(curRaw, kv.first, kv.second);
                        }
                        WriteUtf8File(iniPath, curRaw);
                    }
                }
            }
        }

        // Sync BodySlide .tri morph LastWriteTime to matching .nif when author packed older .tri beside rebuilt .nif
        // (eliminates Anatomy "The men's body morph file is older than the body (MaleBody.tri)" false-alarm popup; 0 bytes changed!)
        for (const wchar_t* stem : { L"Meshes\\Actors\\Character\\CharacterAssets\\MaleBody",
                                     L"Meshes\\Actors\\Character\\CharacterAssets\\FemaleBody" }) {
            std::wstring winNif, winTri;
            for (const auto& dl : sortedDataLayers) {
                if (winNif.empty() && FileExistsLocalW(dl + L"\\" + stem + L".nif")) winNif = dl + L"\\" + stem + L".nif";
                if (winTri.empty() && FileExistsLocalW(dl + L"\\" + stem + L".tri")) winTri = dl + L"\\" + stem + L".tri";
                if (!winNif.empty() && !winTri.empty()) break;
            }
            if (!winNif.empty() && !winTri.empty()) {
                WIN32_FILE_ATTRIBUTE_DATA nifAttr{}, triAttr{};
                if (GetFileAttributesExW(ToLongPathW(winNif).c_str(), GetFileExInfoStandard, &nifAttr) &&
                    GetFileAttributesExW(ToLongPathW(winTri).c_str(), GetFileExInfoStandard, &triAttr) &&
                    CompareFileTime(&triAttr.ftLastWriteTime, &nifAttr.ftLastWriteTime) < 0) {
                    DWORD oldAt = GetFileAttributesW(ToLongPathW(winTri).c_str());
                    if (oldAt != INVALID_FILE_ATTRIBUTES && (oldAt & FILE_ATTRIBUTE_READONLY)) {
                        SetFileAttributesW(ToLongPathW(winTri).c_str(), oldAt & ~FILE_ATTRIBUTE_READONLY);
                    }
                    HANDLE hTri = CreateFileW(ToLongPathW(winTri).c_str(), FILE_WRITE_ATTRIBUTES,
                                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                    if (hTri != INVALID_HANDLE_VALUE) {
                        SetFileTime(hTri, nullptr, nullptr, &nifAttr.ftLastWriteTime);
                        CloseHandle(hTri);
                    }
                }
            }
        }

        SyncBethesdaCreationsCatalog(profileDir, gameDataDir, engineId);
        res.customIniWritten = true;
    } else if (ToLowerA(engineId) == "bannerlord") {
        // 8b. Mount & Blade II: Bannerlord — Unblock .NET CLR DLLs + Parse SubModule.xml + Topological Sort -> LauncherData.xml!
        stratum::engines::UnblockBannerlordModuleDlls(modsDir);
        stratum::engines::UnblockBannerlordModuleDlls(fomodOut);

        std::vector<stratum::engines::BannerlordModuleMeta> discovered;
        auto scanModulesDir = [&](const std::wstring& dir) {
            if (!DirExistsLocalW(dir)) return;
            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileW(ToLongPathW(dir + L"\\*").c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) return;
            do {
                if (fd.cFileName[0] == L'.') continue;
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                    std::wstring smXml = dir + L"\\" + fd.cFileName + L"\\SubModule.xml";
                    if (FileExistsLocalW(smXml)) {
                        stratum::engines::BannerlordModuleMeta meta;
                        if (stratum::engines::ParseBannerlordSubModuleXml(smXml, meta) &&
                            !meta.multiplayerOnly && ToLowerA(meta.id) != "multiplayer") {
                            discovered.push_back(std::move(meta));
                        }
                    }
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        };

        // Scan mod layers first (highest priority first), then official base game Modules dir
        for (const auto& dl : sortedDataLayers) scanModulesDir(dl);
        scanModulesDir(gameDataDir);

        auto sortedMods = stratum::engines::SortBannerlordModules(discovered);
        std::vector<stratum::engines::LoadOrderEntry> loEntries;
        int ord = 0;
        for (const auto& bm : sortedMods) {
            loEntries.push_back(stratum::engines::LoadOrderEntry{ bm.id, true, ++ord });
        }
        auto ad = stratum::engines::CreateAdapterById("bannerlord");
        if (ad && !loEntries.empty()) {
            ad->WriteLoadOrder(ad->ProfileLoadOrderPath(profileDir), loEntries);
            res.pluginsEnabled = static_cast<uint32_t>(loEntries.size());
        }
    }

    // 9. Write final verified .stratum profile!
    writeStratumProfile();
    res.rootLayersMounted = static_cast<uint32_t>(rootLayers.size());
    res.dataLayersTotal   = static_cast<uint32_t>(sortedDataLayers.size());

    res.ok = true;
    return res;
}

// ==================== 4. PHYSICAL MONITOR & GAME DISPLAY SETTINGS ====================
void DetectNativeMonitorResolution(uint32_t& outWidth, uint32_t& outHeight) {
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm) && dm.dmPelsWidth >= 640 && dm.dmPelsHeight >= 480) {
        outWidth  = dm.dmPelsWidth;
        outHeight = dm.dmPelsHeight;
        return;
    }
    int w = GetSystemMetrics(SM_CXSCREEN);
    int h = GetSystemMetrics(SM_CYSCREEN);
    outWidth  = (w >= 640) ? static_cast<uint32_t>(w) : 1920u;
    outHeight = (h >= 480) ? static_cast<uint32_t>(h) : 1080u;
}

std::wstring EnsureAndNormalizeProfileSavesDir(const std::wstring& profileDir,
                                               const std::string& engineId) {
    std::wstring docsDir  = profileDir + L"\\profile\\Documents";
    std::wstring savesDir = docsDir + L"\\Saves";
    EnsureDirectoriesW(savesDir);

    std::string engLow = ToLowerA(engineId);
    if (engLow != "fallout4" && engLow != "skyrimse" && engLow != "starfield" && engLow != "falloutnv") {
        return savesDir;
    }

    auto normalizeFile = [&](const std::wstring& iniPath, bool setExplicitSaves) {
        if (!FileExistsLocalW(iniPath)) return;
        std::string raw;
        if (!ReadUtf8File(iniPath, raw)) return;
        std::string sp = TrimA(GetIniValue(raw, "General", "sLocalSavePath"));
        if (sp.empty()) return;
        std::string spClean = sp;
        for (char& c : spClean) if (c == '/') c = '\\';
        while (!spClean.empty() && spClean.back() == '\\') spClean.pop_back();
        std::string spLow = ToLowerA(spClean);
        if (spLow == "saves" || spLow.empty()) return;

        // Normalize foreign MO2 / portable-runtime isolated save subdirs (__MO_Saves\, __*\, etc.)
        bool isForeignIsolated = (spLow.rfind("__", 0) == 0);
        if (!isForeignIsolated) return;

        // Safely migrate any existing saves from docsDir\<foreignSub>\ -> docsDir\Saves\ (never overwrite existing!)
        if (spClean.find("..") == std::string::npos && spClean.find(':') == std::string::npos &&
            !spClean.empty() && spClean.front() != '\\') {
            std::wstring oldDir = docsDir + L"\\" + Utf8ToWide(spClean);
            if (DirExistsLocalW(oldDir)) {
                WIN32_FIND_DATAW fd{};
                HANDLE h = FindFirstFileW(ToLongPathW(oldDir + L"\\*").c_str(), &fd);
                if (h != INVALID_HANDLE_VALUE) {
                    do {
                        if (fd.cFileName[0] == L'.' || (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                        std::wstring src = oldDir + L"\\" + fd.cFileName;
                        std::wstring dst = savesDir + L"\\" + fd.cFileName;
                        CopyFileW(ToLongPathW(src).c_str(), ToLongPathW(dst).c_str(), TRUE);
                    } while (FindNextFileW(h, &fd));
                    FindClose(h);
                }
            }
        }

        std::string next = setExplicitSaves
            ? SetIniKeyValues(raw, "General", { { "sLocalSavePath", "Saves\\" } })
            : RemoveIniKeys(raw, "General", { "sLocalSavePath" });
        WriteUtf8File(iniPath, next);
    };

    std::string prefix = EngineIniPrefix(engLow);
    normalizeFile(docsDir + L"\\" + Utf8ToWide(prefix) + L"Custom.ini", true);
    normalizeFile(docsDir + L"\\" + Utf8ToWide(prefix) + L".ini", false);
    return savesDir;
}

void SeedDefaultBethesdaProfileInis(const std::wstring& profileDir,
                                    const std::wstring& gameRootDir,
                                    const std::string& engineId) {
    std::wstring docsDir = profileDir + L"\\profile\\Documents";
    EnsureDirectoriesW(docsDir);
    EnsureAndNormalizeProfileSavesDir(profileDir, engineId);
    std::string prefix = EngineIniPrefix(engineId);
    std::wstring customIni = docsDir + L"\\" + Utf8ToWide(prefix) + L"Custom.ini";
    std::wstring prefsIni  = docsDir + L"\\" + Utf8ToWide(prefix) + L"Prefs.ini";

    // 1. Always ensure Archive Invalidation in *Custom.ini (and strip UTF-8 BOM if present)
    std::string curCustom;
    ReadUtf8File(customIni, curCustom);
    std::string nextCustom = SetIniKeyValues(curCustom, "Archive", {
        { "bInvalidateOlderFiles", "1" },
        { "sResourceDataDirsFinal", "" }
    });

    // 2. If *Prefs.ini doesn't exist yet, seed native monitor resolution + Borderless Lock!
    uint32_t natW = 1920, natH = 1080;
    DetectNativeMonitorResolution(natW, natH);

    if (!FileExistsLocalW(prefsIni)) {
        std::string seedRaw;
        // Try game's own High.ini as rich baseline if available
        if (FileExistsLocalW(gameRootDir + L"\\High.ini")) {
            ReadUtf8File(gameRootDir + L"\\High.ini", seedRaw);
        }
        std::string nextPrefs = SetIniKeyValues(seedRaw, "Display", {
            { "iSize W", std::to_string(natW) },
            { "iSize H", std::to_string(natH) },
            { "bBorderless", "1" },
            { "bFull Screen", "0" },
            { "bTopMostWindow", "0" },
            { "bMaximizeWindow", "0" },
            { "iLocation X", "0" },
            { "iLocation Y", "0" },
            { "iPresentInterval", "1" }
        });
        nextPrefs = SetIniKeyValues(nextPrefs, "Stratum", {
            { "bStratumLockBorderless", "1" }
        });
        WriteUtf8File(prefsIni, nextPrefs);
        nextCustom = SetIniKeyValues(nextCustom, "Display", {
            { "iLocation X", "0" },
            { "iLocation Y", "0" }
        });
    } else {
        // Heal UTF-8 BOM on existing *Prefs.ini (BOM before [Display] causes Fallout4.exe to ignore bBorderless!)
        std::string curPrefs;
        if (ReadUtf8File(prefsIni, curPrefs)) {
            bool hadBom = (curPrefs.size() >= 3 &&
                           static_cast<unsigned char>(curPrefs[0]) == 0xEF &&
                           static_cast<unsigned char>(curPrefs[1]) == 0xBB &&
                           static_cast<unsigned char>(curPrefs[2]) == 0xBF);
            if (hadBom) {
                WriteUtf8File(prefsIni, StripUtf8BomA(curPrefs));
            }
            // If Prefs is borderless/fullscreen, normalize negative/offscreen iLocation X/Y in *Custom.ini
            std::string bf = GetIniValue(curPrefs, "Display", "bFull Screen");
            std::string bb = GetIniValue(curPrefs, "Display", "bBorderless");
            bool isNonWindowed = (bf == "1" || ToLowerA(bf) == "true" || bb == "1" || ToLowerA(bb) == "true");
            if (isNonWindowed) {
                std::string cx = GetIniValue(nextCustom, "Display", "iLocation X");
                std::string cy = GetIniValue(nextCustom, "Display", "iLocation Y");
                if ((!cx.empty() && cx != "0") || (!cy.empty() && cy != "0")) {
                    nextCustom = SetIniKeyValues(nextCustom, "Display", {
                        { "iLocation X", "0" },
                        { "iLocation Y", "0" }
                    });
                }
            }
        }
    }
    WriteUtf8File(customIni, nextCustom);

    // 3. Also seed Creation Club / Creations catalog into isolated profile\AppData so FO4 AE / Skyrim AE never re-download Creations!
    SyncBethesdaCreationsCatalog(profileDir, gameRootDir.empty() ? L"" : (gameRootDir + L"\\Data"), engineId);
}

uint32_t SyncBethesdaCreationsCatalog(const std::wstring& profileDir,
                                      const std::wstring& gameDataDir,
                                      const std::string& engineId,
                                      const std::wstring& hostLocalAppDataOverride) {
    std::string engLow = ToLowerA(engineId);
    if (engLow != "fallout4" && engLow != "skyrimse" && engLow != "starfield") return 0;

    std::wstring profAppDir = profileDir + L"\\profile\\AppData";
    EnsureDirectoriesW(profAppDir);

    std::wstring hostAppDir = hostLocalAppDataOverride;
    if (hostAppDir.empty()) {
        wchar_t la[MAX_PATH]{};
        if (GetEnvironmentVariableW(L"LOCALAPPDATA", la, MAX_PATH) > 0) {
            std::wstring gameSub = (engLow == "skyrimse") ? L"Skyrim Special Edition"
                                 : (engLow == "starfield") ? L"Starfield" : L"Fallout4";
            hostAppDir = std::wstring(la) + L"\\" + gameSub;
        }
    }

    auto getFileSizeW = [](const std::wstring& p, uint64_t& outSz) -> bool {
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (!GetFileAttributesExW(ToLongPathW(p).c_str(), GetFileExInfoStandard, &fad)) return false;
        if (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return false;
        outSz = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
        return true;
    };

    uint32_t actions = 0;
    if (!hostAppDir.empty() && DirExistsLocalW(hostAppDir)) {
        // Sync ContentCatalog.txt & DLCList.txt whenever host copy is larger (replaces missing or partial interrupted catalogs!)
        for (const wchar_t* fn : { L"ContentCatalog.txt", L"DLCList.txt" }) {
            std::wstring src = hostAppDir + L"\\" + fn;
            std::wstring dst = profAppDir + L"\\" + fn;
            uint64_t srcSz = 0, dstSz = 0;
            if (getFileSizeW(src, srcSz) && srcSz > 0) {
                bool dstOk = getFileSizeW(dst, dstSz);
                if (!dstOk || srcSz > dstSz) {
                    DWORD attr = GetFileAttributesW(ToLongPathW(dst).c_str());
                    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_READONLY)) {
                        SetFileAttributesW(ToLongPathW(dst).c_str(), attr & ~FILE_ATTRIBUTE_READONLY);
                    }
                    if (CopyFileW(ToLongPathW(src).c_str(), ToLongPathW(dst).c_str(), FALSE)) actions++;
                }
            }
        }
        // Seed UserDownloadedContent.txt if missing in isolated AppData
        std::wstring srcUdc = hostAppDir + L"\\UserDownloadedContent.txt";
        std::wstring dstUdc = profAppDir + L"\\UserDownloadedContent.txt";
        uint64_t udcSz = 0;
        if (!FileExistsLocalW(dstUdc) && getFileSizeW(srcUdc, udcSz) && udcSz > 0) {
            if (CopyFileW(ToLongPathW(srcUdc).c_str(), ToLongPathW(dstUdc).c_str(), FALSE)) actions++;
        }
    }

    // Purge duplicate or interrupted (0-byte / partial) cc* files in overwrite\Data when full file already exists in gameDataDir!
    std::wstring ovData = profileDir + L"\\overwrite\\Data";
    if (!gameDataDir.empty() && DirExistsLocalW(ovData) && DirExistsLocalW(gameDataDir)) {
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileExW(ToLongPathW(ovData + L"\\cc*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h != INVALID_HANDLE_VALUE) {
            std::vector<std::wstring> deadCc;
            do {
                if (fd.cFileName[0] == L'.' || (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                std::wstring lw = ToLowerW(fd.cFileName);
                if (!lw.ends_with(L".ba2") && !lw.ends_with(L".esl") && !lw.ends_with(L".esm")) continue;
                uint64_t ovSz = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
                uint64_t gmSz = 0;
                if (getFileSizeW(gameDataDir + L"\\" + fd.cFileName, gmSz) && gmSz > 0 && ovSz <= gmSz) {
                    deadCc.push_back(ovData + L"\\" + fd.cFileName);
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
            for (const auto& p : deadCc) {
                if (DeleteFileW(ToLongPathW(p).c_str())) actions++;
            }
        }
    }
    return actions;
}

GameDisplaySettings ReadProfileDisplaySettings(const std::wstring& profileDir,
                                               const std::wstring& gameRootDir,
                                               const std::string& engineId) {
    GameDisplaySettings s;
    s.engineId = engineId.empty() ? "fallout4" : engineId;
    DetectNativeMonitorResolution(s.nativeWidth, s.nativeHeight);
    s.width  = s.nativeWidth;
    s.height = s.nativeHeight;

    std::wstring docsDir = profileDir + L"\\profile\\Documents";
    std::string prefix = EngineIniPrefix(s.engineId);
    s.prefsIniPath  = docsDir + L"\\" + Utf8ToWide(prefix) + L"Prefs.ini";
    s.customIniPath = docsDir + L"\\" + Utf8ToWide(prefix) + L"Custom.ini";
    s.savesDir      = docsDir + L"\\Saves";

    std::string prefsRaw;
    if (ReadUtf8File(s.prefsIniPath, prefsRaw)) {
        std::string sw = GetIniValue(prefsRaw, "Display", "iSize W");
        std::string sh = GetIniValue(prefsRaw, "Display", "iSize H");
        std::string bf = GetIniValue(prefsRaw, "Display", "bFull Screen");
        std::string bb = GetIniValue(prefsRaw, "Display", "bBorderless");
        std::string pv = GetIniValue(prefsRaw, "Display", "iPresentInterval");
        std::string sm = GetIniValue(prefsRaw, "Display", "iShadowMapResolution");
        std::string lk = GetIniValue(prefsRaw, "Stratum", "bStratumLockBorderless");

        if (!sw.empty()) { int v = std::atoi(sw.c_str()); if (v >= 640 && v <= 15360) s.width = static_cast<uint32_t>(v); }
        if (!sh.empty()) { int v = std::atoi(sh.c_str()); if (v >= 480 && v <= 8640)  s.height = static_cast<uint32_t>(v); }
        bool isFull = (bf == "1" || ToLowerA(bf) == "true");
        bool isBord = (bb == "1" || ToLowerA(bb) == "true");
        if (isFull && !isBord) s.mode = "fullscreen";
        else if (isBord)       s.mode = "borderless";
        else                   s.mode = "windowed";

        if (!lk.empty()) s.lockBorderless = (lk == "1" || ToLowerA(lk) == "true");
        else             s.lockBorderless = (s.mode == "borderless");

        if (!pv.empty()) s.vsync = (pv != "0" && ToLowerA(pv) != "false");
        if (!sm.empty()) {
            int smv = std::atoi(sm.c_str());
            if (smv <= 1024) s.preset = "low";
            else if (smv <= 2048) s.preset = "medium";
            else if (smv <= 3072) s.preset = "high";
            else s.preset = "ultra";
        }
    } else if (!gameRootDir.empty()) {
        s.mode = "borderless";
        s.lockBorderless = true;
    }

    std::string custRaw;
    if (ReadUtf8File(s.customIniPath, custRaw)) {
        std::string inv = GetIniValue(custRaw, "Archive", "bInvalidateOlderFiles");
        if (!inv.empty()) s.looseFilesEnabled = (inv == "1" || ToLowerA(inv) == "true");
        std::string fv = GetIniValue(custRaw, "Display", "fDefaultWorldFOV");
        if (!fv.empty()) {
            int fvi = static_cast<int>(std::atof(fv.c_str()));
            if (fvi >= 60 && fvi <= 120) s.fov = fvi;
        }
    }

    s.ok = true;
    return s;
}

bool WriteProfileDisplaySettings(const std::wstring& profileDir,
                                 const std::wstring& gameRootDir,
                                 const std::string& engineId,
                                 const GameDisplaySettings& cfg,
                                 std::string& outError,
                                 const std::wstring& profilePath) {
    std::wstring docsDir = profileDir + L"\\profile\\Documents";
    if (!EnsureDirectoriesW(docsDir)) { outError = "mkdir_docs_failed"; return false; }

    std::string prefix = EngineIniPrefix(engineId.empty() ? "fallout4" : engineId);
    std::wstring prefsIni  = docsDir + L"\\" + Utf8ToWide(prefix) + L"Prefs.ini";
    std::wstring customIni = docsDir + L"\\" + Utf8ToWide(prefix) + L"Custom.ini";
    std::wstring baseIni   = docsDir + L"\\" + Utf8ToWide(prefix) + L".ini";

    uint32_t w = std::clamp<uint32_t>(cfg.width, 640, 15360);
    uint32_t h = std::clamp<uint32_t>(cfg.height, 480, 8640);
    std::string mode = ToLowerA(cfg.mode);
    std::string fullStr = (mode == "fullscreen") ? "1" : "0";
    std::string bordStr = (mode == "borderless") ? "1" : "0";
    std::string vsyncStr = cfg.vsync ? "1" : "0";
    std::string lockStr = (mode == "borderless" && cfg.lockBorderless) ? "1" : "0";

    // Graphics preset tuning (safe Display/Shadow/Godrays parameters that never corrupt saves!)
    std::string pre = ToLowerA(cfg.preset);
    std::string shRes = "2048", shDist = "14000.0000", godQ = "1", aoOn = "1", decQty = "3";
    if (pre == "low")         { shRes = "1024"; shDist = "3000.0000";  godQ = "0"; aoOn = "0"; decQty = "1"; }
    else if (pre == "medium") { shRes = "2048"; shDist = "7000.0000";  godQ = "1"; aoOn = "1"; decQty = "2"; }
    else if (pre == "high")   { shRes = "2048"; shDist = "14000.0000"; godQ = "2"; aoOn = "1"; decQty = "3"; }
    else if (pre == "ultra")  { shRes = "4096"; shDist = "20000.0000"; godQ = "3"; aoOn = "1"; decQty = "3"; }

    std::string prefsRaw;
    ReadUtf8File(prefsIni, prefsRaw);
    prefsRaw = SetIniKeyValues(prefsRaw, "Display", {
        { "iSize W", std::to_string(w) },
        { "iSize H", std::to_string(h) },
        { "bFull Screen", fullStr },
        { "bBorderless", bordStr },
        { "bTopMostWindow", "0" },
        { "bMaximizeWindow", "0" },
        { "iLocation X", "0" },
        { "iLocation Y", "0" },
        { "iPresentInterval", vsyncStr },
        { "iShadowMapResolution", shRes },
        { "fDirShadowDistance", shDist },
        { "fShadowDistance", shDist },
        { "bVolumetricLightingEnable", (pre == "low") ? "0" : "1" },
        { "iVolumetricLightingQuality", godQ },
        { "bSAOEnable", aoOn }
    });
    prefsRaw = SetIniKeyValues(prefsRaw, "Decals", {
        { "uMaxDecals", (pre == "low") ? "100" : ((pre == "ultra") ? "1000" : "500") }
    });
    prefsRaw = SetIniKeyValues(prefsRaw, "Stratum", {
        { "bStratumLockBorderless", lockStr }
    });
    (void)decQty;
    if (!WriteUtf8File(prefsIni, prefsRaw)) { outError = "write_prefs_failed"; return false; }

    int fov = std::clamp<int>(cfg.fov, 60, 120);
    std::string fovStr = std::to_string(fov) + ".0000";
    std::string custRaw;
    ReadUtf8File(customIni, custRaw);
    // Strip any conflicting window/resolution overrides from *Custom.ini so *Prefs.ini always takes effect!
    custRaw = RemoveIniKeys(custRaw, "Display", {
        "bFull Screen", "bBorderless", "bTopMostWindow", "bMaximizeWindow", "iSize W", "iSize H"
    });
    custRaw = SetIniKeyValues(custRaw, "Archive", {
        { "bInvalidateOlderFiles", cfg.looseFilesEnabled ? "1" : "0" },
        { "sResourceDataDirsFinal", "" }
    });
    std::vector<std::pair<std::string, std::string>> custDisplay = {
        { "fDefaultWorldFOV", fovStr },
        { "fDefault1stPersonFOV", fovStr }
    };
    if (mode != "windowed") {
        // Reset off-screen window coordinates (e.g. iLocation X=-93) in *Custom.ini for fullscreen/borderless!
        custDisplay.push_back({ "iLocation X", "0" });
        custDisplay.push_back({ "iLocation Y", "0" });
    }
    custRaw = SetIniKeyValues(custRaw, "Display", custDisplay);
    if (!WriteUtf8File(customIni, custRaw)) { outError = "write_custom_failed"; return false; }

    // Also strip conflicting window-mode overrides from *Base.ini (e.g. Fallout4.ini) if present in profile\Documents
    if (FileExistsLocalW(baseIni)) {
        std::string baseRaw;
        if (ReadUtf8File(baseIni, baseRaw)) {
            std::string nextBase = RemoveIniKeys(baseRaw, "Display", {
                "bFull Screen", "bBorderless", "bTopMostWindow", "bMaximizeWindow", "iSize W", "iSize H"
            });
            if (mode != "windowed") {
                std::string bx = GetIniValue(nextBase, "Display", "iLocation X");
                std::string by = GetIniValue(nextBase, "Display", "iLocation Y");
                if ((!bx.empty() && bx != "0") || (!by.empty() && by != "0")) {
                    nextBase = SetIniKeyValues(nextBase, "Display", {
                        { "iLocation X", "0" },
                        { "iLocation Y", "0" }
                    });
                }
            }
            if (nextBase != baseRaw) WriteUtf8File(baseIni, nextBase);
        }
    }

    // Sync HighFPSPhysicsFix.ini non-destructively into overwrite\Data\F4SE\Plugins\ whenever the profile uses HighFPSPhysicsFix!
    // This makes HighFPSPhysicsFix.dll enforce Fullscreen/Borderless/Resolution/OffsetX/OffsetY natively inside CreateWindowEx.
    std::wstring hfpsRel = L"F4SE\\Plugins\\HighFPSPhysicsFix.ini";
    std::wstring hfpsIni = profileDir + L"\\overwrite\\Data\\" + hfpsRel;
    if (!FileExistsLocalW(hfpsIni) && !profilePath.empty() && !gameRootDir.empty()) {
        auto sec = ParseStratumFileSections(profilePath, gameRootDir, gameRootDir + L"\\Data");
        std::wstring winningHfps;
        for (const auto& fl : sec.forkLayers) {
            if (FileExistsLocalW(fl + L"\\" + hfpsRel)) { winningHfps = fl + L"\\" + hfpsRel; break; }
        }
        if (winningHfps.empty()) {
            for (const auto& dl : sec.dataLayers) {
                if (FileExistsLocalW(dl + L"\\" + hfpsRel)) { winningHfps = dl + L"\\" + hfpsRel; break; }
            }
        }
        if (!winningHfps.empty()) {
            EnsureDirectoriesW(profileDir + L"\\overwrite\\Data\\F4SE\\Plugins");
            CopyFileW(ToLongPathW(winningHfps).c_str(), ToLongPathW(hfpsIni).c_str(), FALSE);
        }
    }
    if (FileExistsLocalW(hfpsIni)) {
        std::string hRaw;
        if (ReadUtf8File(hfpsIni, hRaw)) {
            uint32_t natW = 1920, natH = 1080;
            DetectNativeMonitorResolution(natW, natH);
            std::vector<std::pair<std::string, std::string>> hDisp = {
                { "Fullscreen", (mode == "fullscreen") ? "true" : "false" },
                { "Borderless", (mode == "borderless") ? "true" : "false" }
            };
            if (mode == "borderless") {
                hDisp.push_back({ "Resolution", std::to_string(w) + "x" + std::to_string(h) });
                hDisp.push_back({ "BorderlessUpscale", (cfg.lockBorderless && (w != natW || h != natH)) ? "true" : "false" });
            }
            std::string hNext = SetIniKeyValues(hRaw, "Display", hDisp);
            if (mode != "windowed") {
                hNext = SetIniKeyValues(hNext, "Window", {
                    { "AutoCenter", "false" },
                    { "OffsetX", "0" },
                    { "OffsetY", "0" }
                });
            }
            WriteUtf8File(hfpsIni, hNext);
        }
    }

    return true;
}

// ==================== 5. STANDALONE ESL LIGHT-FLAG OVERLAY SYNC ====================
uint32_t SyncProfileLightFlagsOverlay(const std::wstring& profileDir,
                                      const std::wstring& profilePath,
                                      const std::wstring& gameDataDir,
                                      const std::wstring& manifestDir,
                                      const std::string& engineId) {
    std::string engLow = ToLowerA(engineId);
    if (engLow != "fallout4" && engLow != "skyrimse" && engLow != "starfield" && engLow != "falloutnv") return 0;

    std::string stratRaw;
    if (!ReadUtf8File(profilePath, stratRaw)) return 0;

    std::wstring dataLow = ToLowerW(gameDataDir);
    std::wstring lightOverlayDir = profileDir + L"\\mods_patches\\_StratumLightFlags";
    std::wstring lightOverlayLow = ToLowerW(lightOverlayDir);
    std::wstring transPrefixLow  = ToLowerW(profileDir + L"\\mods_translations\\");

    // 1. Collect active data layers in top-down priority order (skipping stale _StratumLightFlags)
    std::vector<std::wstring> dataLayers;
    {
        std::istringstream iss(stratRaw);
        std::string ln;
        bool inData = false;
        while (std::getline(iss, ln)) {
            if (!ln.empty() && ln.back() == '\r') ln.pop_back();
            std::string t = TrimA(ln);
            if (t == "[root]") { inData = false; continue; }
            if (t.rfind("virtual=", 0) == 0) {
                inData = (ToLowerW(Utf8ToWide(TrimA(t.substr(8)))) == dataLow);
                continue;
            }
            if (!inData) continue;
            if (t.rfind("layer=", 0) == 0 || t.rfind("fork_layer=", 0) == 0) {
                size_t eq = t.find('=');
                std::wstring lp = Utf8ToWide(TrimA(t.substr(eq + 1)));
                std::wstring lpLow = ToLowerW(lp);
                if (lpLow == lightOverlayLow || lpLow.find(L"_stratumlightflags") != std::wstring::npos) continue;
                if (DirExistsLocalW(lp)) dataLayers.push_back(std::move(lp));
            }
        }
    }

    // 2. Read enabled plugins from plugins.txt (if present)
    std::unordered_set<std::string> enabledPlugs;
    {
        std::string ptRaw;
        if (ReadUtf8File(profileDir + L"\\profile\\AppData\\plugins.txt", ptRaw)) {
            std::istringstream iss(ptRaw);
            std::string ln;
            while (std::getline(iss, ln)) {
                std::string t = TrimA(ln);
                if (!t.empty() && t[0] == '*') enabledPlugs.insert(ToLowerA(TrimA(t.substr(1))));
            }
        }
    }

    // 3. Load manifest light plugin list & lightFlagBit (Event Horizon manifest.json or Vortex collection.json)
    uint32_t lightFlagBit = 0x0200u;
    std::unordered_set<std::string> manifestLightPlugs;
    if (!manifestDir.empty()) {
        JsonValue man;
        std::string raw, err;
        bool loaded = (ReadUtf8File(manifestDir + L"\\manifest.json", raw) && ParseJson(raw, man, err) && man.isObject());
        if (!loaded) {
            raw.clear(); err.clear();
            loaded = (ReadUtf8File(manifestDir + L"\\collection.json", raw) && ParseJson(raw, man, err) && man.isObject());
        }
        if (loaded) {
            const JsonValue* plugsArr = nullptr;
            if (auto* p = man.get("plugins")) {
                if (p->isArray()) plugsArr = p;
                else if (p->isObject()) {
                    if (auto* lfb = p->get("lightFlagBit")) {
                        uint64_t v = lfb->asUint64(0);
                        if (v > 0 && v <= 0xFFFFFFFFULL) lightFlagBit = static_cast<uint32_t>(v);
                    }
                    if (auto* ord = p->get("order"); ord && ord->isArray()) plugsArr = ord;
                }
            }
            if (plugsArr) {
                for (const auto& pl : plugsArr->asArray()) {
                    if (!pl.isObject()) continue;
                    if (pl.get("enabled") && !pl.get("enabled")->asBool()) continue;
                    bool wantLight = (pl.get("light") && pl.get("light")->asBool()) ||
                                     (pl.get("esl")   && pl.get("esl")->asBool());
                    if (!wantLight) continue;
                    std::string nm = pl.get("name") ? TrimA(pl.get("name")->asString()) : "";
                    if (!nm.empty()) manifestLightPlugs.insert(ToLowerA(nm));
                }
            }
        }
    }

    // 4. Find winning plugins & lower non-translation plugins
    std::unordered_map<std::string, std::wstring> winningPath;
    std::unordered_map<std::string, std::string>  winningOrigName;
    std::unordered_set<std::string> winningIsTrans;
    std::unordered_map<std::string, std::vector<std::wstring>> lowerNonTrans;
    for (const auto& dl : dataLayers) {
        bool isTrans = (ToLowerW(dl).rfind(transPrefixLow, 0) == 0);
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(ToLongPathW(dl + L"\\*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && EndsWithPluginExtW(fd.cFileName)) {
                    std::string orig = WideToUtf8(fd.cFileName);
                    std::string lk   = ToLowerA(orig);
                    if (!enabledPlugs.empty() && !enabledPlugs.count(lk)) continue;
                    std::wstring fp = dl + L"\\" + fd.cFileName;
                    if (!winningPath.count(lk)) {
                        winningPath[lk] = std::move(fp);
                        winningOrigName[lk] = std::move(orig);
                        if (isTrans) winningIsTrans.insert(lk);
                    } else if (!isTrans && winningIsTrans.count(lk)) {
                        lowerNonTrans[lk].push_back(std::move(fp));
                    }
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }

    // 5. Regenerate mods_patches\_StratumLightFlags cleanly
    DeleteDirRecursiveW(lightOverlayDir);
    uint32_t synced = 0;
    for (const auto& kv : winningPath) {
        const std::string& lk = kv.first;
        if (lk.ends_with(".esl")) continue;
        bool cand = (manifestLightPlugs.count(lk) != 0) || (winningIsTrans.count(lk) != 0);
        if (!cand) continue;
        Tes4HeaderInfo hi = ReadTes4Header(kv.second);
        if (!hi.valid || hi.isEsl || (hi.flags & lightFlagBit) != 0) continue;

        bool needLight = (manifestLightPlugs.count(lk) != 0);
        if (!needLight && winningIsTrans.count(lk)) {
            auto itLow = lowerNonTrans.find(lk);
            if (itLow != lowerNonTrans.end()) {
                for (const auto& lp : itLow->second) {
                    if (ReadTes4Header(lp).isEsl) { needLight = true; break; }
                }
            }
        }
        if (needLight) {
            if (CopyPluginWithLightFlagW(kv.second, lightOverlayDir + L"\\" + Utf8ToWide(winningOrigName[lk]), lightFlagBit)) {
                synced++;
            }
        }
    }

    // 6. Update .stratum cleanly (strip stale _StratumLightFlags, mount fresh at index 0 if synced > 0)
    std::ostringstream out;
    std::istringstream iss(stratRaw);
    std::string line;
    bool inDataSec = false;
    bool inserted  = false;
    auto emitLight = [&]() {
        if (inserted || synced == 0) return;
        out << "layer=" << WideToUtf8(lightOverlayDir) << "\r\n";
        inserted = true;
    };
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string t = TrimA(line);
        if (t == "[root]") {
            if (inDataSec && !inserted) emitLight();
            inDataSec = false;
            out << line << "\r\n";
            continue;
        }
        if (t.rfind("virtual=", 0) == 0) {
            inDataSec = (ToLowerW(Utf8ToWide(TrimA(t.substr(8)))) == dataLow);
            out << line << "\r\n";
            continue;
        }
        if (inDataSec && t.rfind("layer=", 0) == 0) {
            std::wstring lpLow = ToLowerW(Utf8ToWide(TrimA(t.substr(6))));
            if (lpLow == lightOverlayLow || lpLow.find(L"_stratumlightflags") != std::wstring::npos) continue;
            if (!inserted) emitLight();
            out << line << "\r\n";
            continue;
        }
        out << line << "\r\n";
    }
    if (inDataSec && !inserted) emitLight();
    WriteUtf8File(profilePath, out.str());
    return synced;
}

bool NeedsPreLaunchCollectionAutopilot(const std::wstring& profileDir,
                                       const std::wstring& profilePath,
                                       const std::wstring& manifestDir) {
    bool hasManifestFile = !manifestDir.empty() &&
                           (FileExistsLocalW(manifestDir + L"\\manifest.json") ||
                            FileExistsLocalW(manifestDir + L"\\collection.json"));
    if (hasManifestFile) {
        std::string stratRaw;
        if (!ReadUtf8File(profilePath, stratRaw) || stratRaw.find("# autopilot_schema=7") == std::string::npos) {
            return true;
        }
    }

    std::wstring manualDir = profileDir + L"\\manual_mods";
    std::wstring modsDir   = profileDir + L"\\mods";
    std::unordered_set<std::wstring> activeManualDirsLow;
    if (DirExistsLocalW(manualDir)) {
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileExW(ToLongPathW(manualDir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h != INVALID_HANDLE_VALUE) {
            bool pendingExtract = false;
            do {
                if (fd.cFileName[0] == L'.' || (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                std::wstring lowFn = ToLowerW(fd.cFileName);
                if (!lowFn.ends_with(L".zip") && !lowFn.ends_with(L".7z") && !lowFn.ends_with(L".rar")) continue;
                std::wstring stem = fd.cFileName;
                size_t dot = stem.find_last_of(L'.');
                if (dot != std::wstring::npos && dot > 0) stem = stem.substr(0, dot);
                std::wstring dstMod = modsDir + L"\\_manual_" + SanitizeFolderW(WideToUtf8(stem));
                activeManualDirsLow.insert(ToLowerW(dstMod));
                uint64_t fsz = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
                std::string markerExpected = WideToUtf8(fd.cFileName) + "|" + std::to_string(fsz);
                std::string existingMarker;
                if (!DirExistsLocalW(dstMod) || !ReadUtf8File(dstMod + L"\\.stratum_manual_src", existingMarker) || TrimA(existingMarker) != markerExpected) {
                    pendingExtract = true;
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
            if (pendingExtract) return true;
        }
    }

    if (DirExistsLocalW(modsDir)) {
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileExW(ToLongPathW(modsDir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h != INVALID_HANDLE_VALUE) {
            bool hasOrphan = false;
            do {
                if (fd.cFileName[0] == L'.' || !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                if (ToLowerW(fd.cFileName).rfind(L"_manual_", 0) == 0) {
                    std::wstring full = modsDir + L"\\" + fd.cFileName;
                    if (FileExistsLocalW(full + L"\\.stratum_manual_src") && !activeManualDirsLow.count(ToLowerW(full))) {
                        hasOrphan = true;
                        break;
                    }
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
            if (hasOrphan) return true;
        }
    }

    return false;
}

} // namespace stratum::nexus
