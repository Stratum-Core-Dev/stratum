#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "engine_doctor.h"
#include "../nexus/collection_autopilot.h"
#include "../pack/pack_crypto.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

using namespace stratum::pack;

namespace stratum::engines {

namespace {

std::string TrimA(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

std::string ToLowerA(const std::string& s) {
    std::string o = s;
    for (char& c : o) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return o;
}

std::wstring ToLowerW(const std::wstring& s) {
    std::wstring o = s;
    for (wchar_t& c : o) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        else if (c > 127) c = static_cast<wchar_t>(std::towlower(c));
    }
    return o;
}

bool DirExistsW(const std::wstring& p) {
    DWORD a = GetFileAttributesW(ToLongPathW(p).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool FileExistsW(const std::wstring& p, uint64_t* outSize = nullptr) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(ToLongPathW(p).c_str(), GetFileExInfoStandard, &fad)) return false;
    if (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return false;
    if (outSize) *outSize = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
    return true;
}

void DeleteDirRecW(const std::wstring& dir) {
    if (!DirExistsW(dir)) return;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(ToLongPathW(dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.cFileName[0] == L'.' &&
                (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
            std::wstring p = dir + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) DeleteDirRecW(p);
            else DeleteFileW(ToLongPathW(p).c_str());
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(ToLongPathW(dir).c_str());
}

bool ReadUtf8LocalW(const std::wstring& path, std::string& out) {
    out.clear();
    HANDLE h = CreateFileW(ToLongPathW(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || sz.QuadPart > 64 * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    out.resize(static_cast<size_t>(sz.QuadPart));
    DWORD done = 0;
    while (done < out.size()) {
        DWORD rd = 0;
        if (!ReadFile(h, out.data() + done, static_cast<DWORD>(out.size() - done), &rd, nullptr) || rd == 0) break;
        done += rd;
    }
    CloseHandle(h);
    out.resize(done);
    return true;
}

bool WriteUtf8LocalW(const std::wstring& path, const std::string& content) {
    EnsureDirectoriesW(ParentDirW(path));
    HANDLE h = CreateFileW(ToLongPathW(path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    bool ok = content.empty() || (WriteFile(h, content.data(), static_cast<DWORD>(content.size()), &wr, nullptr) && wr == content.size());
    CloseHandle(h);
    return ok;
}

bool WriteBytesLocalW(const std::wstring& path, const uint8_t* data, size_t len) {
    EnsureDirectoriesW(ParentDirW(path));
    HANDLE h = CreateFileW(ToLongPathW(path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    size_t done = 0;
    bool ok = true;
    while (done < len) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - done, 32 * 1024 * 1024));
        DWORD wr = 0;
        if (!WriteFile(h, data + done, chunk, &wr, nullptr) || wr != chunk) { ok = false; break; }
        done += wr;
    }
    CloseHandle(h);
    return ok;
}

inline uint16_t RdU16(const uint8_t* p) { uint16_t v; std::memcpy(&v, p, 2); return v; }
inline uint32_t RdU32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }
inline uint64_t RdU64(const uint8_t* p) { uint64_t v; std::memcpy(&v, p, 8); return v; }

bool ReadExactAt(HANDLE h, uint64_t offset, void* dst, size_t len) {
    LARGE_INTEGER li{};
    li.QuadPart = static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) return false;
    uint8_t* out = static_cast<uint8_t*>(dst);
    size_t done = 0;
    while (done < len) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - done, 32 * 1024 * 1024));
        DWORD rd = 0;
        if (!ReadFile(h, out + done, chunk, &rd, nullptr) || rd == 0) return false;
        done += rd;
    }
    return true;
}

std::wstring SanitizeStemW(const std::string& s) {
    std::wstring w = Utf8ToWide(s);
    for (wchar_t& c : w) {
        if (c == L'<' || c == L'>' || c == L':' || c == L'"' || c == L'/' || c == L'\\' || c == L'|' || c == L'?' || c == L'*') c = L'_';
    }
    while (!w.empty() && (w.back() == L' ' || w.back() == L'.')) w.pop_back();
    if (w.size() > 48) w.resize(48);
    return w.empty() ? L"ba2" : w;
}

// ==================== CLEAN-ROOM RFC 1950 / RFC 1951 ZLIB INFLATE (0 EXTERNAL DLLs) ====================
struct InflateBits {
    const uint8_t* data = nullptr;
    size_t size = 0, pos = 0;
    uint32_t bitBuf = 0;
    int bitCnt = 0;

    bool Ensure(int n) {
        while (bitCnt < n) {
            if (pos >= size) return false;
            bitBuf |= static_cast<uint32_t>(data[pos++]) << bitCnt;
            bitCnt += 8;
        }
        return true;
    }
    uint32_t Read(int n) {
        if (n == 0) return 0;
        if (!Ensure(n)) return 0;
        uint32_t v = bitBuf & ((1u << n) - 1u);
        bitBuf >>= n;
        bitCnt -= n;
        return v;
    }
    void Align() {
        int drop = bitCnt & 7;
        bitBuf >>= drop;
        bitCnt -= drop;
    }
};

struct InflateHuff {
    static constexpr int kMax = 15;
    std::array<int, kMax + 1> counts{};
    std::vector<uint16_t> syms;

    bool Build(const uint8_t* lens, int n) {
        counts.fill(0);
        for (int i = 0; i < n; ++i) {
            if (lens[i] > kMax) return false;
            counts[lens[i]]++;
        }
        if (counts[0] == n) { syms.clear(); return true; }
        int left = 1;
        for (int l = 1; l <= kMax; ++l) {
            left = (left << 1) - counts[l];
            if (left < 0) return false;
        }
        std::array<int, kMax + 1> offs{};
        for (int l = 1; l < kMax; ++l) offs[l + 1] = offs[l] + counts[l];
        syms.assign(static_cast<size_t>(n), 0);
        for (int i = 0; i < n; ++i) {
            if (lens[i] != 0) syms[static_cast<size_t>(offs[lens[i]]++)] = static_cast<uint16_t>(i);
        }
        return true;
    }

    int Decode(InflateBits& br) const {
        int code = 0, first = 0, idx = 0;
        for (int l = 1; l <= kMax; ++l) {
            if (!br.Ensure(1)) return -1;
            code |= static_cast<int>(br.Read(1));
            int cnt = counts[l];
            if (code - cnt < first) {
                size_t k = static_cast<size_t>(idx + (code - first));
                return k < syms.size() ? static_cast<int>(syms[k]) : -1;
            }
            idx += cnt;
            first = (first + cnt) << 1;
            code <<= 1;
        }
        return -1;
    }
};

bool ZlibInflateClean(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out, size_t expectedHint, size_t maxBytes = 256ULL * 1024 * 1024) {
    out.clear();
    if (!src || srcLen < 2) return false;
    size_t start = 0;
    // Support standard RFC 1950 2-byte zlib header (0x78 ...) as well as raw deflate fallback
    uint8_t cmf = src[0], flg = src[1];
    if ((cmf & 0x0F) == 8 && (((static_cast<uint32_t>(cmf) << 8) | flg) % 31 == 0)) {
        start = 2;
        if (flg & 0x20) {
            if (srcLen < 6) return false;
            start += 4;
        }
    }
    if (expectedHint > 0 && expectedHint <= maxBytes) out.reserve(expectedHint);
    InflateBits br{ src + start, srcLen - start, 0, 0, 0 };

    static constexpr uint16_t kLenB[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
    static constexpr uint8_t  kLenE[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
    static constexpr uint16_t kDstB[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
    static constexpr uint8_t  kDstE[30] = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };
    static constexpr uint8_t  kClOrd[19]= { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };

    InflateHuff fixLit, fixDst;
    bool fixReady = false;

    for (;;) {
        if (!br.Ensure(3)) return false;
        uint32_t bfinal = br.Read(1);
        uint32_t btype  = br.Read(2);
        if (btype == 0) {
            br.Align();
            if (!br.Ensure(32)) return false;
            uint16_t len  = static_cast<uint16_t>(br.Read(16));
            uint16_t nlen = static_cast<uint16_t>(br.Read(16));
            if ((len ^ 0xFFFFu) != nlen || out.size() + len > maxBytes) return false;
            for (uint16_t k = 0; k < len; ++k) {
                if (!br.Ensure(8)) return false;
                out.push_back(static_cast<uint8_t>(br.Read(8)));
            }
        } else if (btype == 1 || btype == 2) {
            InflateHuff dynLit, dynDst;
            const InflateHuff* litT = nullptr;
            const InflateHuff* dstT = nullptr;
            if (btype == 1) {
                if (!fixReady) {
                    uint8_t ll[288], dl[32];
                    for (int i = 0; i <= 143; ++i) ll[i] = 8;
                    for (int i = 144; i <= 255; ++i) ll[i] = 9;
                    for (int i = 256; i <= 279; ++i) ll[i] = 7;
                    for (int i = 280; i <= 287; ++i) ll[i] = 8;
                    for (int i = 0; i < 32; ++i) dl[i] = 5;
                    fixLit.Build(ll, 288);
                    fixDst.Build(dl, 32);
                    fixReady = true;
                }
                litT = &fixLit; dstT = &fixDst;
            } else {
                if (!br.Ensure(14)) return false;
                int hlit  = static_cast<int>(br.Read(5)) + 257;
                int hdist = static_cast<int>(br.Read(5)) + 1;
                int hclen = static_cast<int>(br.Read(4)) + 4;
                if (hlit > 288 || hdist > 32) return false;
                uint8_t cl[19]{};
                for (int i = 0; i < hclen; ++i) cl[kClOrd[i]] = static_cast<uint8_t>(br.Read(3));
                InflateHuff clT;
                if (!clT.Build(cl, 19)) return false;
                uint8_t lens[320]{};
                int idx = 0, tot = hlit + hdist;
                while (idx < tot) {
                    int s = clT.Decode(br);
                    if (s < 0) return false;
                    if (s < 16) lens[idx++] = static_cast<uint8_t>(s);
                    else if (s == 16) {
                        if (idx == 0) return false;
                        int rep = static_cast<int>(br.Read(2)) + 3;
                        uint8_t pv = lens[idx - 1];
                        while (rep-- > 0 && idx < tot) lens[idx++] = pv;
                    } else if (s == 17) {
                        int rep = static_cast<int>(br.Read(3)) + 3;
                        while (rep-- > 0 && idx < tot) lens[idx++] = 0;
                    } else if (s == 18) {
                        int rep = static_cast<int>(br.Read(7)) + 11;
                        while (rep-- > 0 && idx < tot) lens[idx++] = 0;
                    } else return false;
                }
                if (!dynLit.Build(lens, hlit) || !dynDst.Build(lens + hlit, hdist)) return false;
                litT = &dynLit; dstT = &dynDst;
            }
            for (;;) {
                int s = litT->Decode(br);
                if (s < 0) return false;
                if (s < 256) {
                    if (out.size() >= maxBytes) return false;
                    out.push_back(static_cast<uint8_t>(s));
                } else if (s == 256) {
                    break;
                } else {
                    int li = s - 257;
                    if (li < 0 || li >= 29) return false;
                    size_t length = kLenB[li] + br.Read(kLenE[li]);
                    int di = dstT->Decode(br);
                    if (di < 0 || di >= 30) return false;
                    size_t dist = kDstB[di] + br.Read(kDstE[di]);
                    if (dist == 0 || dist > out.size() || out.size() + length > maxBytes) return false;
                    size_t cp = out.size() - dist;
                    for (size_t k = 0; k < length; ++k) out.push_back(out[cp + k]);
                }
            }
        } else return false;
        if (bfinal) break;
    }
    return true;
}

// ==================== PROFILE DATA SECTION PARSER ====================
struct DataSectionView {
    std::vector<std::wstring> layers; // ordered top-down (fork_layer + layer)
    std::unordered_set<std::wstring> hiddenLower;
};

DataSectionView ParseDataSection(const std::wstring& profilePath, const std::wstring& gameDataDir) {
    DataSectionView view;
    std::string raw;
    if (!ReadUtf8LocalW(profilePath, raw)) return view;
    std::wstring dataLow = ToLowerW(gameDataDir);
    std::istringstream iss(raw);
    std::string ln;
    bool inData = false;
    std::vector<std::wstring> forks, bases;
    while (std::getline(iss, ln)) {
        std::string t = TrimA(ln);
        if (t.empty() || t[0] == '#' || t[0] == ';') continue;
        if (t == "[root]") { inData = false; continue; }
        size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string k = TrimA(t.substr(0, eq));
        std::string v = TrimA(t.substr(eq + 1));
        if (k == "virtual") {
            inData = (ToLowerW(Utf8ToWide(v)) == dataLow);
            continue;
        }
        if (!inData) continue;
        if (k == "fork_layer") forks.push_back(Utf8ToWide(v));
        else if (k == "layer") bases.push_back(Utf8ToWide(v));
        else if (k == "hide") {
            std::wstring hw = ToLowerW(Utf8ToWide(v));
            for (wchar_t& c : hw) if (c == L'/') c = L'\\';
            while (!hw.empty() && hw.front() == L'\\') hw.erase(hw.begin());
            while (!hw.empty() && hw.back() == L'\\')  hw.pop_back();
            if (!hw.empty()) view.hiddenLower.insert(std::move(hw));
        }
    }
    view.layers = std::move(forks);
    view.layers.insert(view.layers.end(), bases.begin(), bases.end());
    return view;
}

// Check if a full .esp is 100%-safe to flag ESL (0x0200) on ANY profile (including non-collection modpacks):
//   1) Valid TES4, not already .esl / 0x0200 / 0x0001 ESM
//   2) Every self-owned record has local FormID <= 0x0FFF (and >= 0x0800 if HEDR version < 1.0)
//   3) Zero self-owned interior/worldspace CELL or WRLD records (avoids Fallout 4 ESL cell previs/lighting bug!)
//   4) No Sound\Voice\<Plugin>\ or FaceGenData\FaceGeom\<Plugin>\ folders in active layers (hardcoded FormID filenames!)
bool IsPluginSafeForGeneralAutoEsl(const std::wstring& pluginPath,
                                   const std::string& pluginNameOrig,
                                   const std::vector<std::wstring>& allDirs) {
    std::string lowName = ToLowerA(pluginNameOrig);
    if (!lowName.ends_with(".esp")) return false;

    // Asset FormID folder check
    std::wstring voiceRel = L"\\sound\\voice\\" + Utf8ToWide(pluginNameOrig);
    std::wstring faceRel  = L"\\meshes\\actors\\character\\facegendata\\facegeom\\" + Utf8ToWide(pluginNameOrig);
    for (const auto& d : allDirs) {
        if (DirExistsW(d + voiceRel) || DirExistsW(d + faceRel)) return false;
    }

    HANDLE h = CreateFileW(ToLongPathW(pluginPath).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER fsz{};
    if (!GetFileSizeEx(h, &fsz) || fsz.QuadPart < 24 || fsz.QuadPart > 64LL * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    std::vector<uint8_t> buf(static_cast<size_t>(fsz.QuadPart));
    DWORD rd = 0;
    bool readOk = ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &rd, nullptr) && rd == buf.size();
    CloseHandle(h);
    if (!readOk || std::memcmp(buf.data(), "TES4", 4) != 0) return false;

    uint32_t dataSz = RdU32(buf.data() + 4);
    uint32_t flags  = RdU32(buf.data() + 8);
    if ((flags & 0x0201u) != 0 || 24ULL + dataSz > buf.size()) return false;

    float hdrVersion = 1.0f;
    uint32_t numMasters = 0;
    size_t pos = 24, hdrEnd = 24 + dataSz;
    uint32_t nextXxxx = 0;
    while (pos + 6 <= hdrEnd) {
        uint16_t sz16 = RdU16(buf.data() + pos + 4);
        bool isXxxx = (std::memcmp(buf.data() + pos, "XXXX", 4) == 0);
        bool isHedr = (std::memcmp(buf.data() + pos, "HEDR", 4) == 0);
        bool isMast = (std::memcmp(buf.data() + pos, "MAST", 4) == 0);
        pos += 6;
        uint32_t sz = (nextXxxx > 0) ? nextXxxx : sz16;
        nextXxxx = 0;
        if (pos + sz > hdrEnd) break;
        if (isXxxx && sz == 4) nextXxxx = RdU32(buf.data() + pos);
        else if (isHedr && sz >= 4) std::memcpy(&hdrVersion, buf.data() + pos, 4);
        else if (isMast && sz > 1) numMasters++;
        pos += sz;
    }

    size_t p = hdrEnd;
    while (p + 24 <= buf.size()) {
        if (std::memcmp(buf.data() + p, "GRUP", 4) == 0) { p += 24; continue; }
        bool isCellOrWrld = (std::memcmp(buf.data() + p, "CELL", 4) == 0 ||
                             std::memcmp(buf.data() + p, "WRLD", 4) == 0);
        uint32_t sz  = RdU32(buf.data() + p + 4);
        uint32_t fid = RdU32(buf.data() + p + 12);
        if (p + 24 + sz > buf.size()) return false;
        p += 24 + sz;

        uint8_t modIdx = static_cast<uint8_t>((fid >> 24) & 0xFFu);
        if (modIdx >= numMasters) {
            uint32_t local = fid & 0x00FFFFFFu;
            if (local > 0x0FFFu) return false;
            if (hdrVersion < 0.999f && local < 0x0800u) return false;
            if (isCellOrWrld) return false;
        }
    }
    return true;
}

bool IsVanillaOrCcBa2(const std::string& lowName) {
    if (lowName.rfind("fallout4 - ", 0) == 0 || lowName.rfind("dlcrobot", 0) == 0 ||
        lowName.rfind("dlcworkshop", 0) == 0 || lowName.rfind("dlccoast", 0) == 0 ||
        lowName.rfind("dlcnukaworld", 0) == 0 || lowName.rfind("dlcultrahighresolution", 0) == 0 ||
        lowName.rfind("starfield - ", 0) == 0 || lowName.rfind("stratumbatch_", 0) == 0) {
        return true;
    }
    if (lowName.rfind("cc", 0) == 0 && lowName.size() >= 10) return true;
    return false;
}

int ClassifyBa2Header(const std::wstring& path, uint64_t& outSize, uint32_t* outBtdxVer = nullptr) {
    outSize = 0;
    if (outBtdxVer) *outBtdxVer = 0;
    HANDLE h = CreateFileW(ToLongPathW(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return 0;
    LARGE_INTEGER sz{};
    GetFileSizeEx(h, &sz);
    outSize = static_cast<uint64_t>(sz.QuadPart);
    uint8_t hdr[16]{};
    DWORD rd = 0;
    bool ok = ReadFile(h, hdr, 16, &rd, nullptr) && rd >= 12;
    CloseHandle(h);
    if (!ok || std::memcmp(hdr, "BTDX", 4) != 0) return 0;
    uint32_t ver = RdU32(hdr + 4);
    if (ver != 1 && ver != 7 && ver != 8) return 0;
    if (outBtdxVer) *outBtdxVer = ver;
    if (std::memcmp(hdr + 8, "GNRL", 4) == 0) return 1;
    if (std::memcmp(hdr + 8, "DX10", 4) == 0) return 2;
    return 0;
}

bool ReadBa2CanonicalNameList(const std::wstring& path, std::vector<std::string>& outCanonPaths) {
    outCanonPaths.clear();
    HANDLE h = CreateFileW(ToLongPathW(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    GetFileSizeEx(h, &sz);
    uint64_t fsz = static_cast<uint64_t>(sz.QuadPart);
    uint8_t hdr[24]{};
    if (!ReadExactAt(h, 0, hdr, 24) || std::memcmp(hdr, "BTDX", 4) != 0) {
        CloseHandle(h);
        return false;
    }
    uint32_t numFiles = RdU32(hdr + 12);
    uint64_t ntOff    = RdU64(hdr + 16);
    if (numFiles == 0) { CloseHandle(h); return true; }
    if (ntOff >= fsz || fsz - ntOff > 32ULL * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    std::vector<uint8_t> ntBuf(static_cast<size_t>(fsz - ntOff));
    bool rdOk = ReadExactAt(h, ntOff, ntBuf.data(), ntBuf.size());
    CloseHandle(h);
    if (!rdOk) return false;

    outCanonPaths.reserve(numFiles);
    size_t np = 0;
    for (uint32_t i = 0; i < numFiles; ++i) {
        if (np + 2 > ntBuf.size()) return false;
        uint16_t len = RdU16(ntBuf.data() + np); np += 2;
        if (np + len > ntBuf.size()) return false;
        std::string s(reinterpret_cast<const char*>(ntBuf.data() + np), len);
        np += len;
        s = ToLowerA(s);
        for (char& c : s) if (c == '/') c = '\\';
        while (!s.empty() && s.front() == '\\') s.erase(s.begin());
        if (!s.empty()) outCanonPaths.push_back(std::move(s));
    }
    return true;
}

bool CheckPluginIsLightOnDisk(const std::wstring& path) {
    if (ToLowerW(path).ends_with(L".esl")) return true;
    HANDLE h = CreateFileW(ToLongPathW(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    uint8_t hdr[12]{};
    DWORD rd = 0;
    bool ok = ReadFile(h, hdr, 12, &rd, nullptr) && rd == 12 && std::memcmp(hdr, "TES4", 4) == 0;
    CloseHandle(h);
    if (!ok) return false;
    return (RdU32(hdr + 8) & 0x0200u) != 0;
}

void DetectNativeBa2Unlocker(const std::vector<std::wstring>& allDataDirs, bool& outFound, std::string& outName) {
    outFound = false;
    outName.clear();
    std::unordered_map<std::string, std::wstring> winF4se;
    for (const auto& d : allDataDirs) {
        std::wstring pdir = d + L"\\F4SE\\Plugins";
        if (!DirExistsW(pdir)) continue;
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(ToLongPathW(pdir + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            std::string lk = ToLowerA(WideToUtf8(fd.cFileName));
            if (!winF4se.count(lk)) winF4se[lk] = pdir + L"\\" + fd.cFileName;
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }

    if (winF4se.count("addictol.dll")) {
        bool enabled = true; // Addictol enables bArchiveLimits = true by default!
        if (winF4se.count("addictol.toml")) {
            std::string toml;
            if (ReadUtf8LocalW(winF4se["addictol.toml"], toml)) {
                std::istringstream iss(toml);
                std::string ln;
                while (std::getline(iss, ln)) {
                    std::string t = TrimA(ln);
                    if (t.empty() || t[0] == '#') continue;
                    if (ToLowerA(t).find("barchivelimits") != std::string::npos && ToLowerA(t).find("false") != std::string::npos) {
                        enabled = false;
                    }
                }
            }
        }
        if (enabled) { outFound = true; outName = "Addictol"; return; }
    }
    for (const auto& kv : winF4se) {
        if (kv.first.find("archivelimitbreaker") != std::string::npos && kv.first.ends_with(".dll")) {
            outFound = true; outName = "Archive Limit Breaker"; return;
        }
    }
    if (winF4se.count("buffout4.dll")) {
        bool enabled = true;
        if (winF4se.count("buffout4.toml")) {
            std::string toml;
            if (ReadUtf8LocalW(winF4se["buffout4.toml"], toml)) {
                std::istringstream iss(toml);
                std::string ln;
                while (std::getline(iss, ln)) {
                    std::string t = TrimA(ln);
                    if (t.empty() || t[0] == '#') continue;
                    if (ToLowerA(t).find("archivelimit") != std::string::npos && ToLowerA(t).find("false") != std::string::npos) {
                        enabled = false;
                    }
                }
            }
        }
        if (enabled) { outFound = true; outName = "Buffout 4"; return; }
    }
}

bool WriteDummyEslFile(const std::wstring& eslPath) {
    // Minimal 42-byte valid Bethesda ESL master (TES4 flags = 0x0201 ESM|ESL, HEDR 1.0, 0 records -> 0 full slots!)
    static constexpr uint8_t kDummyEsl[42] = {
        'T','E','S','4',  0x12,0x00,0x00,0x00,  0x01,0x02,0x00,0x00,  0x00,0x00,0x00,0x00,
        0x00,0x00,0x00,0x00,  0x00,0x00,0x00,0x00,
        'H','E','D','R',  0x0C,0x00,  0x00,0x00,0x80,0x3F,  0x00,0x00,0x00,0x00,  0x00,0x08,0x00,0x00
    };
    return WriteBytesLocalW(eslPath, kDummyEsl, sizeof(kDummyEsl));
}

} // namespace

// ==================== MODULE 1: CLEAN-ROOM BTDX GNRL BA2 UNPACKER ====================
bool UnpackGnrlBa2ToDir(const std::wstring& ba2Path,
                        const std::wstring& outDir,
                        uint32_t& outFilesExtracted,
                        std::string& outError) {
    outFilesExtracted = 0;
    outError.clear();

    std::wstring okMarker = outDir + L"\\.stratum_ba2_ok";
    std::string prevCnt;
    if (FileExistsW(okMarker) && ReadUtf8LocalW(okMarker, prevCnt)) {
        outFilesExtracted = static_cast<uint32_t>(std::strtoul(TrimA(prevCnt).c_str(), nullptr, 10));
        return true;
    }

    HANDLE h = CreateFileW(ToLongPathW(ba2Path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) { outError = "open_ba2_failed"; return false; }

    LARGE_INTEGER fszLi{};
    GetFileSizeEx(h, &fszLi);
    uint64_t fileSize = static_cast<uint64_t>(fszLi.QuadPart);

    uint8_t hdr[24]{};
    if (!ReadExactAt(h, 0, hdr, 24) || std::memcmp(hdr, "BTDX", 4) != 0 || std::memcmp(hdr + 8, "GNRL", 4) != 0) {
        CloseHandle(h);
        outError = "not_gnrl_ba2";
        return false;
    }
    uint32_t ver = RdU32(hdr + 4);
    if (ver != 1 && ver != 7 && ver != 8) {
        CloseHandle(h);
        outError = "unsupported_ba2_version";
        return false;
    }
    uint32_t numFiles = RdU32(hdr + 12);
    uint64_t nameTableOff = RdU64(hdr + 16);
    if (numFiles == 0) {
        CloseHandle(h);
        EnsureDirectoriesW(outDir);
        WriteUtf8LocalW(okMarker, "0");
        return true;
    }
    if (24ULL + static_cast<uint64_t>(numFiles) * 36ULL > fileSize || nameTableOff >= fileSize) {
        CloseHandle(h);
        outError = "corrupt_ba2_table";
        return false;
    }

    std::vector<uint8_t> table(static_cast<size_t>(numFiles) * 36);
    if (!ReadExactAt(h, 24, table.data(), table.size())) {
        CloseHandle(h);
        outError = "read_table_failed";
        return false;
    }

    uint64_t ntBytes = fileSize - nameTableOff;
    if (ntBytes > 64ULL * 1024 * 1024) {
        CloseHandle(h);
        outError = "nametable_too_large";
        return false;
    }
    std::vector<uint8_t> ntBuf(static_cast<size_t>(ntBytes));
    if (!ReadExactAt(h, nameTableOff, ntBuf.data(), ntBuf.size())) {
        CloseHandle(h);
        outError = "read_nametable_failed";
        return false;
    }

    std::vector<std::string> names(numFiles);
    size_t np = 0;
    for (uint32_t i = 0; i < numFiles; ++i) {
        if (np + 2 > ntBuf.size()) { CloseHandle(h); outError = "truncated_nametable"; return false; }
        uint16_t len = RdU16(ntBuf.data() + np);
        np += 2;
        if (np + len > ntBuf.size()) { CloseHandle(h); outError = "truncated_name"; return false; }
        names[i].assign(reinterpret_cast<const char*>(ntBuf.data() + np), len);
        np += len;
    }

    DeleteDirRecW(outDir);
    EnsureDirectoriesW(outDir);

    std::vector<uint8_t> rawBuf, unpacked;
    for (uint32_t i = 0; i < numFiles; ++i) {
        const uint8_t* rec = table.data() + static_cast<size_t>(i) * 36;
        uint64_t dataOff    = RdU64(rec + 16);
        uint32_t packedSz   = RdU32(rec + 24);
        uint32_t unpackedSz = RdU32(rec + 28);
        uint64_t readSz     = (packedSz > 0) ? packedSz : unpackedSz;
        if (dataOff + readSz > fileSize || unpackedSz > 256ULL * 1024 * 1024) {
            CloseHandle(h);
            outError = "invalid_entry_bounds";
            return false;
        }

        std::string rel = names[i];
        for (char& c : rel) if (c == '/') c = '\\';
        while (!rel.empty() && rel.front() == '\\') rel.erase(rel.begin());
        if (rel.empty() || rel.find("..") != std::string::npos || rel.find(':') != std::string::npos) continue;

        rawBuf.resize(static_cast<size_t>(readSz));
        if (readSz > 0 && !ReadExactAt(h, dataOff, rawBuf.data(), rawBuf.size())) {
            CloseHandle(h);
            outError = "read_payload_failed";
            return false;
        }

        std::wstring dstFile = outDir + L"\\" + Utf8ToWide(rel);
        if (packedSz > 0) {
            if (!ZlibInflateClean(rawBuf.data(), rawBuf.size(), unpacked, unpackedSz)) {
                CloseHandle(h);
                outError = "zlib_inflate_failed";
                return false;
            }
            if (!WriteBytesLocalW(dstFile, unpacked.data(), unpacked.size())) {
                CloseHandle(h);
                outError = "write_loose_failed";
                return false;
            }
        } else {
            if (!WriteBytesLocalW(dstFile, rawBuf.data(), rawBuf.size())) {
                CloseHandle(h);
                outError = "write_loose_failed";
                return false;
            }
        }
        outFilesExtracted++;
    }

    CloseHandle(h);
    WriteUtf8LocalW(okMarker, std::to_string(outFilesExtracted));
    return true;
}

// ==================== MODULE 2: CLEAN-ROOM ZERO-RECOMPRESSION DX10 BA2 BATCH SPLICER ====================
bool MergeDx10Ba2Archives(const std::vector<std::wstring>& srcBa2PathsHighToLow,
                          const std::wstring& outBa2Path,
                          uint32_t& outTexturesMerged,
                          std::string& outError) {
    outTexturesMerged = 0;
    outError.clear();
    if (srcBa2PathsHighToLow.empty()) { outError = "empty_batch"; return false; }

    struct SrcChunkRef {
        uint64_t srcDataOffset = 0;
        uint64_t newDataOffset = 0;
        uint32_t packedSize = 0;
        uint32_t unpackedSize = 0;
        uint8_t  rawTail[8]{}; // startMip(2) + endMip(2) + align(4)
    };
    struct MergedTexEntry {
        size_t srcFileIdx = 0;
        uint8_t texHdr[24]{};
        std::vector<SrcChunkRef> chunks;
        std::string origPath;
    };

    std::vector<HANDLE> srcHandles(srcBa2PathsHighToLow.size(), INVALID_HANDLE_VALUE);
    auto closeAll = [&]() {
        for (HANDLE& sh : srcHandles) {
            if (sh != INVALID_HANDLE_VALUE) { CloseHandle(sh); sh = INVALID_HANDLE_VALUE; }
        }
    };

    uint32_t outVersion = 0;
    std::unordered_set<std::string> seenCanonPaths;
    std::vector<MergedTexEntry> kept;

    for (size_t si = 0; si < srcBa2PathsHighToLow.size(); ++si) {
        HANDLE h = CreateFileW(ToLongPathW(srcBa2PathsHighToLow[si]).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        srcHandles[si] = h;

        LARGE_INTEGER fszLi{};
        GetFileSizeEx(h, &fszLi);
        uint64_t fsz = static_cast<uint64_t>(fszLi.QuadPart);
        uint8_t hdr[24]{};
        if (!ReadExactAt(h, 0, hdr, 24) || std::memcmp(hdr, "BTDX", 4) != 0 || std::memcmp(hdr + 8, "DX10", 4) != 0) continue;

        uint32_t ver = RdU32(hdr + 4);
        if (ver != 1 && ver != 7 && ver != 8) continue;
        // NEVER mix BTDX v1 (zlib) and BTDX v7/v8 (LZ4/AE) chunks inside the same merged BA2!
        if (outVersion == 0) outVersion = ver;
        else if (ver != outVersion) continue;

        uint32_t numFiles = RdU32(hdr + 12);
        uint64_t ntOff    = RdU64(hdr + 16);
        if (numFiles == 0 || ntOff >= fsz || fsz - ntOff > 64ULL * 1024 * 1024) continue;

        std::vector<uint8_t> ntBuf(static_cast<size_t>(fsz - ntOff));
        if (!ReadExactAt(h, ntOff, ntBuf.data(), ntBuf.size())) continue;

        std::vector<std::string> names(numFiles);
        size_t np = 0;
        bool ntValid = true;
        for (uint32_t i = 0; i < numFiles; ++i) {
            if (np + 2 > ntBuf.size()) { ntValid = false; break; }
            uint16_t len = RdU16(ntBuf.data() + np); np += 2;
            if (np + len > ntBuf.size()) { ntValid = false; break; }
            names[i].assign(reinterpret_cast<const char*>(ntBuf.data() + np), len);
            np += len;
        }
        if (!ntValid) continue;

        uint64_t curOff = 24;
        for (uint32_t i = 0; i < numFiles; ++i) {
            uint8_t th[24]{};
            if (curOff + 24 > fsz || !ReadExactAt(h, curOff, th, 24)) break;
            curOff += 24;
            uint8_t nChunks    = th[13];
            uint16_t chHdrSize = RdU16(th + 14);
            if (chHdrSize != 24 || curOff + static_cast<uint64_t>(nChunks) * 24ULL > fsz) break;

            std::vector<uint8_t> chRaw(static_cast<size_t>(nChunks) * 24);
            if (nChunks > 0 && !ReadExactAt(h, curOff, chRaw.data(), chRaw.size())) break;
            curOff += chRaw.size();

            std::string canon = ToLowerA(names[i]);
            for (char& c : canon) if (c == '/') c = '\\';
            while (!canon.empty() && canon.front() == '\\') canon.erase(canon.begin());
            if (canon.empty() || !seenCanonPaths.insert(canon).second) continue;

            MergedTexEntry me;
            me.srcFileIdx = si;
            std::memcpy(me.texHdr, th, 24);
            me.origPath = names[i];
            me.chunks.resize(nChunks);
            bool chunksOk = true;
            for (uint8_t ci = 0; ci < nChunks; ++ci) {
                const uint8_t* cp = chRaw.data() + static_cast<size_t>(ci) * 24;
                SrcChunkRef cr;
                cr.srcDataOffset = RdU64(cp);
                cr.packedSize    = RdU32(cp + 8);
                cr.unpackedSize  = RdU32(cp + 12);
                std::memcpy(cr.rawTail, cp + 16, 8);
                uint64_t rawLen = (cr.packedSize > 0) ? cr.packedSize : cr.unpackedSize;
                if (cr.srcDataOffset + rawLen > fsz) { chunksOk = false; break; }
                me.chunks[ci] = cr;
            }
            if (chunksOk) kept.push_back(std::move(me));
        }
    }

    if (kept.empty()) {
        closeAll();
        outError = "no_valid_dx10_entries";
        return false;
    }

    // Compute exact new chunk data offsets and nameTableOffset
    uint64_t tableBytes = 0;
    for (const auto& me : kept) {
        tableBytes += 24ULL + static_cast<uint64_t>(me.chunks.size()) * 24ULL;
    }
    uint64_t payloadCursor = 24ULL + tableBytes;
    for (auto& me : kept) {
        for (auto& ch : me.chunks) {
            ch.newDataOffset = payloadCursor;
            payloadCursor += (ch.packedSize > 0) ? ch.packedSize : ch.unpackedSize;
        }
    }
    uint64_t nameTableOff = payloadCursor;

    EnsureDirectoriesW(ParentDirW(outBa2Path));
    HANDLE hOut = CreateFileW(ToLongPathW(outBa2Path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hOut == INVALID_HANDLE_VALUE) {
        closeAll();
        outError = "create_merged_ba2_failed";
        return false;
    }

    auto writeAll = [&](const void* data, size_t len) -> bool {
        const uint8_t* ptr = static_cast<const uint8_t*>(data);
        size_t done = 0;
        while (done < len) {
            DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - done, 16 * 1024 * 1024));
            DWORD wr = 0;
            if (!WriteFile(hOut, ptr + done, chunk, &wr, nullptr) || wr != chunk) return false;
            done += wr;
        }
        return true;
    };

    // 1. Write 24-byte BTDX DX10 header
    uint8_t outHdr[24]{};
    std::memcpy(outHdr, "BTDX", 4);
    std::memcpy(outHdr + 4, &outVersion, 4);
    std::memcpy(outHdr + 8, "DX10", 4);
    uint32_t totalTex = static_cast<uint32_t>(kept.size());
    std::memcpy(outHdr + 12, &totalTex, 4);
    std::memcpy(outHdr + 16, &nameTableOff, 8);

    // 2. Build & write entry + chunk header table
    std::vector<uint8_t> outTable;
    outTable.reserve(static_cast<size_t>(tableBytes));
    for (const auto& me : kept) {
        outTable.insert(outTable.end(), me.texHdr, me.texHdr + 24);
        for (const auto& ch : me.chunks) {
            uint8_t cb[24]{};
            std::memcpy(cb,      &ch.newDataOffset, 8);
            std::memcpy(cb + 8,  &ch.packedSize,    4);
            std::memcpy(cb + 12, &ch.unpackedSize,  4);
            std::memcpy(cb + 16, ch.rawTail,        8);
            outTable.insert(outTable.end(), cb, cb + 24);
        }
    }

    bool ok = writeAll(outHdr, 24) && writeAll(outTable.data(), outTable.size());

    // 3. Zero-recompression raw chunk payload splice
    std::vector<uint8_t> xferBuf(4 * 1024 * 1024);
    for (const auto& me : kept) {
        if (!ok) break;
        HANDLE hSrc = srcHandles[me.srcFileIdx];
        for (const auto& ch : me.chunks) {
            uint64_t rem = (ch.packedSize > 0) ? ch.packedSize : ch.unpackedSize;
            uint64_t pos = ch.srcDataOffset;
            while (rem > 0) {
                size_t step = static_cast<size_t>(std::min<uint64_t>(rem, xferBuf.size()));
                if (!ReadExactAt(hSrc, pos, xferBuf.data(), step) || !writeAll(xferBuf.data(), step)) {
                    ok = false; break;
                }
                pos += step;
                rem -= step;
            }
            if (!ok) break;
        }
    }

    // 4. Write trailing name table
    if (ok) {
        std::vector<uint8_t> outNt;
        outNt.reserve(kept.size() * 48);
        for (const auto& me : kept) {
            uint16_t len = static_cast<uint16_t>(me.origPath.size());
            uint8_t lb[2]; std::memcpy(lb, &len, 2);
            outNt.insert(outNt.end(), lb, lb + 2);
            outNt.insert(outNt.end(), me.origPath.begin(), me.origPath.end());
        }
        ok = writeAll(outNt.data(), outNt.size());
    }

    CloseHandle(hOut);
    closeAll();
    if (!ok) {
        DeleteFileW(ToLongPathW(outBa2Path).c_str());
        outError = "write_merged_ba2_failed";
        return false;
    }
    outTexturesMerged = totalTex;
    return true;
}

// ==================== PRE-FLIGHT ENGINE LIMITS SCANNER (<25 ms) ====================
EngineLimitsReport InspectEngineLimits(const std::wstring& profileDir,
                                       const std::wstring& profilePath,
                                       const std::wstring& gameDataDir,
                                       const std::string& engineId) {
    EngineLimitsReport rep;
    rep.engineId = ToLowerA(engineId);
    rep.applicable = (rep.engineId == "fallout4" || rep.engineId == "skyrimse" ||
                      rep.engineId == "starfield" || rep.engineId == "falloutnv");
    rep.isBa2Engine = (rep.engineId == "fallout4" || rep.engineId == "starfield");
    rep.maxStdioUnlocked = true;
    if (!rep.applicable) { rep.ok = true; return rep; }

    DataSectionView dv = ParseDataSection(profilePath, gameDataDir);
    rep.hiddenBa2Count = 0;
    for (const auto& hw : dv.hiddenLower) {
        if (hw.ends_with(L".ba2")) rep.hiddenBa2Count++;
    }

    std::vector<std::wstring> scanDirs;
    std::wstring owData = profileDir + L"\\overwrite\\Data";
    if (DirExistsW(owData)) scanDirs.push_back(owData);
    for (const auto& dl : dv.layers) {
        if (DirExistsW(dl)) scanDirs.push_back(dl);
    }
    if (!gameDataDir.empty() && DirExistsW(gameDataDir)) scanDirs.push_back(gameDataDir);

    // 1. Scan winning top-level .esp/.esm/.esl and .ba2/.bsa files (respecting hide= whiteouts!)
    std::unordered_map<std::string, std::wstring> winPlugs;
    std::unordered_map<std::string, std::string>  winPlugOrig;
    std::unordered_set<std::string> baseGamePlugs;
    std::unordered_set<std::string> seenArchives;

    for (const auto& d : scanDirs) {
        bool isBaseGame = (!gameDataDir.empty() && ToLowerW(d) == ToLowerW(gameDataDir));
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileExW(ToLongPathW(d + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            std::wstring fnW = fd.cFileName;
            std::wstring lwW = ToLowerW(fnW);
            if (dv.hiddenLower.count(lwW)) continue;

            std::string orig = WideToUtf8(fnW);
            std::string lk   = ToLowerA(orig);
            if (lk.ends_with(".esp") || lk.ends_with(".esm") || lk.ends_with(".esl")) {
                if (isBaseGame) baseGamePlugs.insert(lk);
                if (!winPlugs.count(lk)) {
                    winPlugs[lk]     = d + L"\\" + fnW;
                    winPlugOrig[lk]  = orig;
                }
            } else if (lk.ends_with(".ba2") && seenArchives.insert(lk).second) {
                uint64_t sz = 0;
                int kind = ClassifyBa2Header(d + L"\\" + fnW, sz);
                if (kind == 1) rep.ba2MainCount++;
                else if (kind == 2) rep.ba2TexCount++;
            } else if (lk.ends_with(".bsa") && seenArchives.insert(lk).second) {
                rep.bsaCount++;
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }

    // 2. Determine active plugins (base ESMs + Creation Club + *enabled in plugins.txt)
    std::unordered_set<std::string> activePlugs;
    static const std::unordered_set<std::string> kImplicitMasters = {
        "fallout4.esm", "dlcrobot.esm", "dlcworkshop01.esm", "dlccoast.esm",
        "dlcworkshop02.esm", "dlcworkshop03.esm", "dlcnukaworld.esm",
        "skyrim.esm", "update.esm", "dawnguard.esm", "hearthfires.esm", "dragonborn.esm",
        "starfield.esm", "constellation.esm", "oldmars.esm"
    };
    for (const auto& bp : baseGamePlugs) {
        if (kImplicitMasters.count(bp) || bp.rfind("cc", 0) == 0 || bp.ends_with(".esl")) {
            activePlugs.insert(bp);
        }
    }
    std::string ptRaw;
    if (ReadUtf8LocalW(profileDir + L"\\profile\\AppData\\plugins.txt", ptRaw)) {
        std::istringstream iss(ptRaw);
        std::string ln;
        while (std::getline(iss, ln)) {
            std::string t = TrimA(ln);
            if (!t.empty() && t[0] == '*') activePlugs.insert(ToLowerA(TrimA(t.substr(1))));
        }
    } else {
        for (const auto& kv : winPlugs) activePlugs.insert(kv.first);
    }

    for (const auto& lk : activePlugs) {
        auto it = winPlugs.find(lk);
        if (it == winPlugs.end()) continue;
        if (CheckPluginIsLightOnDisk(it->second)) {
            rep.lightPlugins++;
        } else {
            rep.fullPlugins++;
            if (!baseGamePlugs.count(lk) && lk.ends_with(".esp")) {
                if (IsPluginSafeForGeneralAutoEsl(it->second, winPlugOrig[lk], scanDirs)) {
                    rep.safeAutoEslCandidates++;
                }
            }
        }
    }

    if (rep.engineId == "fallout4") {
        DetectNativeBa2Unlocker(scanDirs, rep.hasNativeBa2Unlocker, rep.nativeUnlockerName);
    }

    bool fullExceeded = (rep.fullPlugins > rep.fullPluginLimit);
    bool ba2ExceededWithoutUnlocker = (rep.engineId == "fallout4" && !rep.hasNativeBa2Unlocker &&
                                      (rep.ba2MainCount > rep.ba2MainLimit || rep.ba2TexCount > rep.ba2TexLimit));
    rep.needsDoctorFix = fullExceeded || ba2ExceededWithoutUnlocker;
    rep.canDoctorFix   = (rep.safeAutoEslCandidates > 0) ||
                         (rep.engineId == "fallout4" && !rep.hasNativeBa2Unlocker &&
                          (rep.ba2MainCount > 245 || rep.ba2TexCount > 245));
    rep.ok = true;
    return rep;
}

// ==================== RESET VFS BA2 OFFLOAD & BATCH MERGE ====================
bool ResetEngineDoctorBa2Fixes(const std::wstring& profileDir,
                               const std::wstring& profilePath,
                               const std::wstring& gameDataDir) {
    std::wstring docPatchDir = profileDir + L"\\mods_patches\\_StratumBa2Doctor";
    DeleteDirRecW(docPatchDir);

    // Strip *StratumBatch_*.esl from plugins.txt and loadorder.txt
    for (const wchar_t* fn : { L"plugins.txt", L"loadorder.txt" }) {
        std::wstring p = profileDir + L"\\profile\\AppData\\" + fn;
        std::string raw;
        if (!ReadUtf8LocalW(p, raw)) continue;
        std::ostringstream out;
        std::istringstream iss(raw);
        std::string ln;
        while (std::getline(iss, ln)) {
            if (!ln.empty() && ln.back() == '\r') ln.pop_back();
            std::string low = ToLowerA(TrimA(ln));
            if (low.find("stratumbatch_") != std::string::npos) continue;
            out << ln << "\r\n";
        }
        WriteUtf8LocalW(p, out.str());
    }

    // Strip _StratumBa2Doctor, cas_cache\ba2_offload\*, and hide=*.ba2 from .stratum
    std::string sRaw;
    if (!ReadUtf8LocalW(profilePath, sRaw)) return false;
    std::wstring dataLow = ToLowerW(gameDataDir);
    std::ostringstream sOut;
    std::istringstream iss(sRaw);
    std::string ln;
    bool inData = false;
    while (std::getline(iss, ln)) {
        if (!ln.empty() && ln.back() == '\r') ln.pop_back();
        std::string t = TrimA(ln);
        if (t == "[root]") { inData = false; sOut << ln << "\r\n"; continue; }
        if (t.rfind("virtual=", 0) == 0) {
            inData = (ToLowerW(Utf8ToWide(TrimA(t.substr(8)))) == dataLow);
            sOut << ln << "\r\n";
            continue;
        }
        if (inData) {
            std::string low = ToLowerA(t);
            if (low.rfind("layer=", 0) == 0 &&
                (low.find("_stratumba2doctor") != std::string::npos || low.find("\\ba2_offload\\") != std::string::npos)) {
                continue;
            }
            if (low.rfind("hide=", 0) == 0 && low.ends_with(".ba2")) {
                continue;
            }
        }
        sOut << ln << "\r\n";
    }
    return WriteUtf8LocalW(profilePath, sOut.str());
}

// ==================== 4-MODULE PRE-FLIGHT ENGINE DOCTOR AUTO-FIX ====================
EngineDoctorFixResult RunEngineDoctorAutoFix(const std::wstring& workspaceRoot,
                                             const std::wstring& profileDir,
                                             const std::wstring& profilePath,
                                             const std::wstring& gameRootDir,
                                             const std::wstring& gameDataDir,
                                             const std::string& engineId,
                                             const EngineDoctorFixOptions& opts) {
    EngineDoctorFixResult res;
    std::string engLow = ToLowerA(engineId);
    EngineLimitsReport before = InspectEngineLimits(profileDir, profilePath, gameDataDir, engLow);
    if (!before.applicable) {
        res.ok = true;
        res.after = before;
        return res;
    }

    DataSectionView dv = ParseDataSection(profilePath, gameDataDir);
    std::vector<std::wstring> scanDirs;
    std::wstring owData = profileDir + L"\\overwrite\\Data";
    if (DirExistsW(owData)) scanDirs.push_back(owData);
    for (const auto& dl : dv.layers) if (DirExistsW(dl)) scanDirs.push_back(dl);
    if (!gameDataDir.empty() && DirExistsW(gameDataDir)) scanDirs.push_back(gameDataDir);

    // ---- MODULE 4: SAFE AUTO-ESL (0x0200) IN mods_patches\_StratumLightFlags ----
    if (opts.fixAutoEsl && (before.fullPlugins > opts.targetFullPluginCap || opts.forceBa2FixEvenWithUnlocker) && before.safeAutoEslCandidates > 0) {
        std::wstring lightDir = profileDir + L"\\mods_patches\\_StratumLightFlags";
        EnsureDirectoriesW(lightDir);

        std::unordered_map<std::string, std::wstring> winPlugs;
        std::unordered_map<std::string, std::string>  winOrig;
        std::unordered_set<std::string> basePlugs;
        for (const auto& d : scanDirs) {
            bool isBase = (!gameDataDir.empty() && ToLowerW(d) == ToLowerW(gameDataDir));
            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileW(ToLongPathW(d + L"\\*").c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) continue;
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                std::string orig = WideToUtf8(fd.cFileName);
                std::string lk   = ToLowerA(orig);
                if (lk.ends_with(".esp") || lk.ends_with(".esm") || lk.ends_with(".esl")) {
                    if (isBase) basePlugs.insert(lk);
                    if (!winPlugs.count(lk)) { winPlugs[lk] = d + L"\\" + fd.cFileName; winOrig[lk] = orig; }
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }

        uint32_t curFull = before.fullPlugins;
        uint32_t goalCap = opts.forceBa2FixEvenWithUnlocker ? 0u : opts.targetFullPluginCap;
        for (const auto& kv : winPlugs) {
            if (curFull <= goalCap) break;
            if (basePlugs.count(kv.first) || !kv.first.ends_with(".esp")) continue;
            if (CheckPluginIsLightOnDisk(kv.second)) continue;
            if (!IsPluginSafeForGeneralAutoEsl(kv.second, winOrig[kv.first], scanDirs)) continue;

            std::wstring dst = lightDir + L"\\" + Utf8ToWide(winOrig[kv.first]);
            if (CopyFileW(ToLongPathW(kv.second).c_str(), ToLongPathW(dst).c_str(), FALSE)) {
                DWORD attr = GetFileAttributesW(ToLongPathW(dst).c_str());
                if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_READONLY)) {
                    SetFileAttributesW(ToLongPathW(dst).c_str(), attr & ~FILE_ATTRIBUTE_READONLY);
                }
                HANDLE hf = CreateFileW(ToLongPathW(dst).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                bool patched = false;
                if (hf != INVALID_HANDLE_VALUE) {
                    uint8_t hdr[12]{};
                    DWORD rd = 0, wr = 0;
                    if (ReadFile(hf, hdr, 12, &rd, nullptr) && rd == 12 && std::memcmp(hdr, "TES4", 4) == 0) {
                        uint32_t fl = RdU32(hdr + 8) | 0x0200u;
                        LARGE_INTEGER off{}; off.QuadPart = 8;
                        if (SetFilePointerEx(hf, off, nullptr, FILE_BEGIN) && WriteFile(hf, &fl, 4, &wr, nullptr) && wr == 4) {
                            patched = true;
                        }
                    }
                    CloseHandle(hf);
                }
                if (patched) {
                    res.eslFlaggedCount++;
                    if (curFull > 0) --curFull;
                } else {
                    DeleteFileW(ToLongPathW(dst).c_str());
                }
            }
        }
    }

    // ---- MODULES 1 & 2: VIRTUAL BA2 OFFLOADER (GNRL) & ZERO-COPY TEXTURE BATCH SPLICER (DX10) ----
    bool runBa2Fix = (engLow == "fallout4") && (opts.forceBa2FixEvenWithUnlocker || !before.hasNativeBa2Unlocker);
    std::unordered_map<std::wstring, std::vector<std::wstring>> extraAfterLayer; // lowerLayerPath -> unpacked cache dirs
    std::vector<std::wstring> newTopDoctorLayers;
    if (res.eslFlaggedCount > 0) {
        newTopDoctorLayers.push_back(profileDir + L"\\mods_patches\\_StratumLightFlags");
    }
    std::vector<std::string> newHiddenBa2Names;
    std::vector<std::string> newDummyEsls;

    if (runBa2Fix && (before.ba2MainCount > opts.targetMainBa2Cap || before.ba2TexCount > opts.targetTexBa2Cap)) {
        struct Ba2Cand {
            std::string fileNameOrig;
            std::string fileNameLow;
            std::wstring fullPath;
            std::wstring parentLayerLow;
            size_t priorityRank = 0; // smaller = higher priority!
            uint64_t sizeBytes = 0;
            uint32_t btdxVer = 1;
            int kind = 0; // 1 = GNRL, 2 = DX10
        };

        std::unordered_set<std::string> seenBa2;
        std::vector<Ba2Cand> gnrlModCands, dx10ModCands;
        for (size_t li = 0; li < dv.layers.size(); ++li) {
            const auto& dl = dv.layers[li];
            if (!DirExistsW(dl)) continue;
            std::wstring dlLow = ToLowerW(dl);
            if (dlLow.find(L"_stratumba2doctor") != std::wstring::npos) continue;

            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileW(ToLongPathW(dl + L"\\*.ba2").c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) continue;
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                std::wstring lwW = ToLowerW(fd.cFileName);
                if (dv.hiddenLower.count(lwW)) continue;
                std::string orig = WideToUtf8(fd.cFileName);
                std::string lk   = ToLowerA(orig);
                if (!seenBa2.insert(lk).second) continue;
                if (IsVanillaOrCcBa2(lk)) continue;

                uint64_t sz = 0;
                uint32_t bVer = 1;
                int kind = ClassifyBa2Header(dl + L"\\" + fd.cFileName, sz, &bVer);
                if (kind == 1) gnrlModCands.push_back(Ba2Cand{ orig, lk, dl + L"\\" + fd.cFileName, dlLow, li, sz, bVer, 1 });
                else if (kind == 2) dx10ModCands.push_back(Ba2Cand{ orig, lk, dl + L"\\" + fd.cFileName, dlLow, li, sz, bVer, 2 });
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }

        // Module 1: Unpack smallest GNRL Main.ba2 archives into CAS cache & mount right beside their parent mod!
        // SAFETY INVARIANT: In Creation Engine, ANY loose file overrides ALL .ba2 archives (including PRP - Main.ba2!).
        // Therefore, NEVER unpack a Main.ba2 that contains Precombined/Vis data OR collides with any higher-priority .ba2!
        if (opts.offloadMainBa2 && before.ba2MainCount > opts.targetMainBa2Cap && !gnrlModCands.empty()) {
            uint32_t needDrop = before.ba2MainCount - opts.targetMainBa2Cap;
            // Index internal paths of GNRL archives from highest priority (smallest priorityRank) downwards
            std::sort(gnrlModCands.begin(), gnrlModCands.end(),
                      [](const Ba2Cand& a, const Ba2Cand& b) { return a.priorityRank < b.priorityRank; });
            std::unordered_set<std::string> seenHigherBa2Paths;
            std::unordered_set<std::string> safeLooseOffloadNames;
            for (const auto& c : gnrlModCands) {
                std::vector<std::string> paths;
                bool okList = ReadBa2CanonicalNameList(c.fullPath, paths);
                bool safeToUnpack = okList;
                for (const auto& p : paths) {
                    if (p.rfind("meshes\\precombined\\", 0) == 0 || p.rfind("vis\\", 0) == 0 ||
                        seenHigherBa2Paths.count(p) != 0) {
                        safeToUnpack = false;
                    }
                }
                for (const auto& p : paths) seenHigherBa2Paths.insert(p);
                if (safeToUnpack) safeLooseOffloadNames.insert(c.fileNameLow);
            }

            std::sort(gnrlModCands.begin(), gnrlModCands.end(),
                      [](const Ba2Cand& a, const Ba2Cand& b) { return a.sizeBytes < b.sizeBytes; });

            std::wstring offloadRoot = workspaceRoot + L"\\cas_cache\\ba2_offload";
            EnsureDirectoriesW(offloadRoot);

            for (const auto& c : gnrlModCands) {
                if (res.mainBa2Offloaded >= needDrop) break;
                if (c.sizeBytes > 128ULL * 1024 * 1024) continue;
                if (!safeLooseOffloadNames.count(c.fileNameLow)) continue;

                std::string keyMaterial = WideToUtf8(c.fullPath) + "|" + std::to_string(c.sizeBytes);
                std::string hHex = Sha256Bytes(reinterpret_cast<const uint8_t*>(keyMaterial.data()), keyMaterial.size()).substr(0, 16);
                std::string stem = c.fileNameOrig.substr(0, c.fileNameOrig.size() - 4);
                std::wstring dstCache = offloadRoot + L"\\" + Utf8ToWide(hHex) + L"_" + SanitizeStemW(stem);

                uint32_t extCnt = 0;
                std::string uErr;
                if (UnpackGnrlBa2ToDir(c.fullPath, dstCache, extCnt, uErr)) {
                    extraAfterLayer[c.parentLayerLow].push_back(dstCache);
                    newHiddenBa2Names.push_back(c.fileNameOrig);
                    res.mainBa2Offloaded++;
                    res.mainFilesExtracted += extCnt;
                } else {
                    res.notes.push_back("gnrl_skip:" + c.fileNameOrig + ":" + uErr);
                }
            }
            if (res.mainBa2Offloaded > 0) {
                stratum::nexus::SeedDefaultBethesdaProfileInis(profileDir, gameRootDir, engLow);
            }
        }

        // Module 2: Zero-recompression splice DX10 Textures.ba2 into StratumBatch_XX - Textures.ba2 + dummy ESL!
        // SAFETY INVARIANTS:
        //  1) Group strictly by matching BTDX version (NEVER mix v1 zlib chunks with v7/v8 LZ4 chunks!).
        //  2) Merge LOWEST-priority layers first (largest priorityRank) and place StratumBatch_XX.esl at the TOP of
        //     mod plugins (right after .esm masters) so merged base textures NEVER overwrite higher-priority HD mods!
        if (opts.mergeTexBa2 && before.ba2TexCount > opts.targetTexBa2Cap && dx10ModCands.size() >= 2) {
            uint32_t needReduce = before.ba2TexCount - opts.targetTexBa2Cap;
            std::sort(dx10ModCands.begin(), dx10ModCands.end(),
                      [](const Ba2Cand& a, const Ba2Cand& b) {
                          if (a.btdxVer != b.btdxVer) return a.btdxVer < b.btdxVer;
                          return a.priorityRank > b.priorityRank; // lowest priority first!
                      });

            std::wstring docDir = profileDir + L"\\mods_patches\\_StratumBa2Doctor";
            EnsureDirectoriesW(docDir);

            uint32_t batchNum = 1;
            while (FileExistsW(docDir + L"\\StratumBatch_" + (batchNum < 10 ? L"0" : L"") + std::to_wstring(batchNum) + L".esl")) {
                ++batchNum;
            }

            size_t cursor = 0;
            uint32_t netReduced = 0;
            while (netReduced < needReduce && cursor + 1 < dx10ModCands.size()) {
                std::vector<Ba2Cand> batch;
                uint64_t batchBytes = 0;
                uint32_t batchVer = dx10ModCands[cursor].btdxVer;
                while (cursor < dx10ModCands.size() && batch.size() < 64) {
                    const auto& cand = dx10ModCands[cursor];
                    if (cand.btdxVer != batchVer) break;
                    if (!batch.empty() && batchBytes + cand.sizeBytes > 1600ULL * 1024 * 1024) break;
                    batch.push_back(cand);
                    batchBytes += cand.sizeBytes;
                    ++cursor;
                    if (batch.size() >= 2 && (netReduced + static_cast<uint32_t>(batch.size()) - 1) >= needReduce) break;
                }
                if (batch.size() < 2) {
                    if (batch.size() == 1) continue;
                    break;
                }

                // Sort HIGHEST priority layer first inside this batch so higher layer wins duplicate paths!
                std::sort(batch.begin(), batch.end(),
                          [](const Ba2Cand& a, const Ba2Cand& b) { return a.priorityRank < b.priorityRank; });

                std::vector<std::wstring> srcPaths;
                srcPaths.reserve(batch.size());
                for (const auto& b : batch) srcPaths.push_back(b.fullPath);

                char tag[32];
                std::snprintf(tag, sizeof(tag), "StratumBatch_%02u", batchNum++);
                std::wstring outBa2 = docDir + L"\\" + Utf8ToWide(tag) + L" - Textures.ba2";
                std::wstring outEsl = docDir + L"\\" + Utf8ToWide(tag) + L".esl";

                uint32_t mergedTex = 0;
                std::string mErr;
                if (MergeDx10Ba2Archives(srcPaths, outBa2, mergedTex, mErr) && WriteDummyEslFile(outEsl)) {
                    for (const auto& b : batch) newHiddenBa2Names.push_back(b.fileNameOrig);
                    newDummyEsls.push_back(std::string(tag) + ".esl");
                    res.texBa2Merged += static_cast<uint32_t>(batch.size());
                    res.texBatchesCreated++;
                    netReduced += static_cast<uint32_t>(batch.size()) - 1u;
                }
            }
            if (res.texBatchesCreated > 0) {
                newTopDoctorLayers.push_back(docDir);
            }
        }
    }

    // Rewrite .stratum & plugins.txt if any VFS fix was materialized!
    if (!newTopDoctorLayers.empty() || !extraAfterLayer.empty() || !newHiddenBa2Names.empty()) {
        std::string sRaw;
        if (ReadUtf8LocalW(profilePath, sRaw)) {
            std::wstring dataLow = ToLowerW(gameDataDir);
            std::unordered_set<std::wstring> dedupTopLow;
            for (const auto& tl : newTopDoctorLayers) dedupTopLow.insert(ToLowerW(tl));

            std::ostringstream sOut;
            std::istringstream iss(sRaw);
            std::string ln;
            bool inData = false;
            bool topInserted = false;
            auto emitTopAndHides = [&]() {
                if (topInserted) return;
                for (const auto& tl : newTopDoctorLayers) sOut << "layer=" << WideToUtf8(tl) << "\r\n";
                for (const auto& hn : newHiddenBa2Names)  sOut << "hide=" << hn << "\r\n";
                topInserted = true;
            };

            while (std::getline(iss, ln)) {
                if (!ln.empty() && ln.back() == '\r') ln.pop_back();
                std::string t = TrimA(ln);
                if (t == "[root]") {
                    if (inData && !topInserted) emitTopAndHides();
                    inData = false;
                    sOut << ln << "\r\n";
                    continue;
                }
                if (t.rfind("virtual=", 0) == 0) {
                    inData = (ToLowerW(Utf8ToWide(TrimA(t.substr(8)))) == dataLow);
                    sOut << ln << "\r\n";
                    continue;
                }
                if (inData && t.rfind("layer=", 0) == 0) {
                    std::wstring lpW = Utf8ToWide(TrimA(t.substr(6)));
                    std::wstring lpLow = ToLowerW(lpW);
                    if (dedupTopLow.count(lpLow)) continue;
                    if (!topInserted) emitTopAndHides();
                    sOut << ln << "\r\n";
                    auto itEx = extraAfterLayer.find(lpLow);
                    if (itEx != extraAfterLayer.end()) {
                        for (const auto& exDir : itEx->second) {
                            sOut << "layer=" << WideToUtf8(exDir) << "\r\n";
                        }
                    }
                    continue;
                }
                sOut << ln << "\r\n";
            }
            if (inData && !topInserted) emitTopAndHides();
            WriteUtf8LocalW(profilePath, sOut.str());
        }
    }

    if (!newDummyEsls.empty()) {
        // Insert StratumBatch_XX.esl right after .esm masters (BEFORE .esp mods!) so merged base textures never overwrite unmerged HD mods!
        for (const wchar_t* fn : { L"plugins.txt", L"loadorder.txt" }) {
            std::wstring p = profileDir + L"\\profile\\AppData\\" + fn;
            std::string raw;
            ReadUtf8LocalW(p, raw);
            bool starPrefix = (std::wstring(fn) == L"plugins.txt");
            std::string rawLow = ToLowerA(raw);
            std::vector<std::string> toAdd;
            for (const auto& esl : newDummyEsls) {
                if (rawLow.find(ToLowerA(esl)) == std::string::npos) {
                    toAdd.push_back((starPrefix ? "*" : "") + esl);
                }
            }
            if (!toAdd.empty()) {
                std::vector<std::string> lines;
                std::istringstream iss(raw);
                std::string ln;
                size_t insertIdx = 0;
                while (std::getline(iss, ln)) {
                    if (!ln.empty() && ln.back() == '\r') ln.pop_back();
                    std::string t = ToLowerA(TrimA(ln));
                    lines.push_back(ln);
                    if (!t.empty() && (t[0] == '#' || t.ends_with(".esm"))) {
                        insertIdx = lines.size();
                    }
                }
                lines.insert(lines.begin() + static_cast<ptrdiff_t>(insertIdx), toAdd.begin(), toAdd.end());
                std::ostringstream out;
                for (const auto& l : lines) out << l << "\r\n";
                WriteUtf8LocalW(p, out.str());
            }
        }
    }

    res.after = InspectEngineLimits(profileDir, profilePath, gameDataDir, engLow);
    res.ok = true;
    return res;
}

} // namespace stratum::engines
