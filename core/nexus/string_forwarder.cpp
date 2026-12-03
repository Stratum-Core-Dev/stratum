#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "string_forwarder.h"
#include "nexus_client.h"
#include "../pack/pack_crypto.h"
#include "../pack/pack_json.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstring>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>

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

bool DirExistsW(const std::wstring& path) {
    DWORD a = GetFileAttributesW(ToLongPathW(path).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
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

bool ReadWholeFileBytes(const std::wstring& path, std::vector<uint8_t>& out) {
    out.clear();
    HANDLE h = CreateFileW(ToLongPathW(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER li{};
    if (!GetFileSizeEx(h, &li) || li.QuadPart <= 0 || li.QuadPart > 1024LL * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    out.resize(static_cast<size_t>(li.QuadPart));
    size_t done = 0;
    while (done < out.size()) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(out.size() - done, 64 * 1024 * 1024));
        DWORD rd = 0;
        if (!ReadFile(h, out.data() + done, chunk, &rd, nullptr) || rd == 0) break;
        done += rd;
    }
    CloseHandle(h);
    out.resize(done);
    return !out.empty();
}

bool WriteWholeFileBytes(const std::wstring& path, const std::vector<uint8_t>& data) {
    EnsureDirectoriesW(ParentDirW(path));
    HANDLE h = CreateFileW(ToLongPathW(path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    size_t done = 0;
    bool ok = true;
    while (done < data.size()) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(data.size() - done, 64 * 1024 * 1024));
        DWORD wr = 0;
        if (!WriteFile(h, data.data() + done, chunk, &wr, nullptr) || wr != chunk) { ok = false; break; }
        done += wr;
    }
    CloseHandle(h);
    return ok;
}

inline uint16_t RdU16(const uint8_t* p) { uint16_t v; std::memcpy(&v, p, 2); return v; }
inline uint32_t RdU32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }
inline uint64_t RdU64(const uint8_t* p) { uint64_t v; std::memcpy(&v, p, 8); return v; }
inline uint32_t Sig4(const char s[4]) { uint32_t v; std::memcpy(&v, s, 4); return v; }

inline void PushU16(std::vector<uint8_t>& out, uint16_t v) {
    uint8_t b[2]; std::memcpy(b, &v, 2); out.insert(out.end(), b, b + 2);
}
inline void PushU32(std::vector<uint8_t>& out, uint32_t v) {
    uint8_t b[4]; std::memcpy(b, &v, 4); out.insert(out.end(), b, b + 4);
}
inline void PatchU32(std::vector<uint8_t>& out, size_t off, uint32_t v) {
    std::memcpy(out.data() + off, &v, 4);
}

// ==================== CLEAN-ROOM RFC 1950 / RFC 1951 ZLIB INFLATE (0 EXTERNAL DLLs) ====================
struct InflateBitReader {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t pos = 0;
    uint32_t bitBuf = 0;
    int bitCnt = 0;

    bool EnsureBits(int n) {
        while (bitCnt < n) {
            if (pos >= size) return false;
            bitBuf |= static_cast<uint32_t>(data[pos++]) << bitCnt;
            bitCnt += 8;
        }
        return true;
    }
    uint32_t ReadBits(int n) {
        if (n == 0) return 0;
        if (!EnsureBits(n)) return 0;
        uint32_t v = bitBuf & ((1u << n) - 1u);
        bitBuf >>= n;
        bitCnt -= n;
        return v;
    }
    void AlignByte() {
        bitBuf = 0;
        bitCnt = 0;
    }
};

struct HuffTable {
    static constexpr int kMaxBits = 15;
    std::array<int, kMaxBits + 1> counts{};
    std::vector<uint16_t> symbols;

    bool Build(const uint8_t* lengths, int numSyms) {
        counts.fill(0);
        int maxLen = 0;
        for (int i = 0; i < numSyms; ++i) {
            if (lengths[i] > kMaxBits) return false;
            counts[lengths[i]]++;
            if (lengths[i] > maxLen) maxLen = lengths[i];
        }
        if (counts[0] == numSyms) { symbols.clear(); return true; }
        int left = 1;
        for (int len = 1; len <= kMaxBits; ++len) {
            left <<= 1;
            left -= counts[len];
            if (left < 0) return false;
        }
        std::array<int, kMaxBits + 1> offs{};
        for (int len = 1; len < kMaxBits; ++len) offs[len + 1] = offs[len] + counts[len];
        symbols.assign(static_cast<size_t>(numSyms), 0);
        for (int i = 0; i < numSyms; ++i) {
            if (lengths[i] != 0) symbols[static_cast<size_t>(offs[lengths[i]]++)] = static_cast<uint16_t>(i);
        }
        return true;
    }

    int Decode(InflateBitReader& br) const {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            if (!br.EnsureBits(1)) return -1;
            code |= static_cast<int>(br.ReadBits(1));
            int count = counts[len];
            if (code - count < first) {
                size_t idx = static_cast<size_t>(index + (code - first));
                return idx < symbols.size() ? static_cast<int>(symbols[idx]) : -1;
            }
            index += count;
            first += count;
            first <<= 1;
            code <<= 1;
        }
        return -1;
    }
};

bool ZlibInflate(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out, size_t maxOutBytes = 64 * 1024 * 1024) {
    out.clear();
    if (!src || srcLen < 6) return false;
    uint8_t cmf = src[0], flg = src[1];
    if ((cmf & 0x0F) != 8) return false;
    if (((static_cast<uint32_t>(cmf) << 8) | flg) % 31 != 0) return false;
    size_t start = 2;
    if (flg & 0x20) {
        if (srcLen < 10) return false;
        start += 4;
    }

    InflateBitReader br{ src + start, srcLen - start, 0, 0, 0 };

    static constexpr uint16_t kLenBase[29] = {
        3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258
    };
    static constexpr uint8_t kLenExtra[29] = {
        0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0
    };
    static constexpr uint16_t kDistBase[30] = {
        1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,
        1025,1537,2049,3073,4097,6145,8193,12289,16385,24577
    };
    static constexpr uint8_t kDistExtra[30] = {
        0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13
    };
    static constexpr uint8_t kClOrder[19] = {
        16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15
    };

    HuffTable fixedLit, fixedDist;
    bool fixedBuilt = false;

    for (;;) {
        if (!br.EnsureBits(3)) return false;
        uint32_t bfinal = br.ReadBits(1);
        uint32_t btype  = br.ReadBits(2);
        if (btype == 0) {
            br.AlignByte();
            if (br.pos + 4 > br.size) return false;
            uint16_t len  = RdU16(br.data + br.pos);
            uint16_t nlen = RdU16(br.data + br.pos + 2);
            br.pos += 4;
            if ((len ^ 0xFFFFu) != nlen || br.pos + len > br.size) return false;
            if (out.size() + len > maxOutBytes) return false;
            out.insert(out.end(), br.data + br.pos, br.data + br.pos + len);
            br.pos += len;
        } else if (btype == 1 || btype == 2) {
            HuffTable dynLit, dynDist;
            const HuffTable* litT = nullptr;
            const HuffTable* distT = nullptr;
            if (btype == 1) {
                if (!fixedBuilt) {
                    uint8_t ll[288], dl[32];
                    for (int i = 0; i <= 143; ++i) ll[i] = 8;
                    for (int i = 144; i <= 255; ++i) ll[i] = 9;
                    for (int i = 256; i <= 279; ++i) ll[i] = 7;
                    for (int i = 280; i <= 287; ++i) ll[i] = 8;
                    for (int i = 0; i < 32; ++i) dl[i] = 5;
                    fixedLit.Build(ll, 288);
                    fixedDist.Build(dl, 32);
                    fixedBuilt = true;
                }
                litT = &fixedLit;
                distT = &fixedDist;
            } else {
                if (!br.EnsureBits(14)) return false;
                int hlit  = static_cast<int>(br.ReadBits(5)) + 257;
                int hdist = static_cast<int>(br.ReadBits(5)) + 1;
                int hclen = static_cast<int>(br.ReadBits(4)) + 4;
                if (hlit > 288 || hdist > 32) return false;
                uint8_t clLens[19]{};
                for (int i = 0; i < hclen; ++i) clLens[kClOrder[i]] = static_cast<uint8_t>(br.ReadBits(3));
                HuffTable clTab;
                if (!clTab.Build(clLens, 19)) return false;
                uint8_t allLens[322]{};
                int idx = 0, total = hlit + hdist;
                while (idx < total) {
                    int sym = clTab.Decode(br);
                    if (sym < 0) return false;
                    if (sym < 16) {
                        allLens[idx++] = static_cast<uint8_t>(sym);
                    } else if (sym == 16) {
                        if (idx == 0) return false;
                        int rep = static_cast<int>(br.ReadBits(2)) + 3;
                        uint8_t prev = allLens[idx - 1];
                        while (rep-- > 0 && idx < total) allLens[idx++] = prev;
                    } else if (sym == 17) {
                        int rep = static_cast<int>(br.ReadBits(3)) + 3;
                        while (rep-- > 0 && idx < total) allLens[idx++] = 0;
                    } else if (sym == 18) {
                        int rep = static_cast<int>(br.ReadBits(7)) + 11;
                        while (rep-- > 0 && idx < total) allLens[idx++] = 0;
                    } else {
                        return false;
                    }
                }
                if (!dynLit.Build(allLens, hlit) || !dynDist.Build(allLens + hlit, hdist)) return false;
                litT = &dynLit;
                distT = &dynDist;
            }

            for (;;) {
                int sym = litT->Decode(br);
                if (sym < 0) return false;
                if (sym < 256) {
                    if (out.size() >= maxOutBytes) return false;
                    out.push_back(static_cast<uint8_t>(sym));
                } else if (sym == 256) {
                    break;
                } else {
                    int li = sym - 257;
                    if (li < 0 || li >= 29) return false;
                    size_t length = kLenBase[li] + br.ReadBits(kLenExtra[li]);
                    int di = distT->Decode(br);
                    if (di < 0 || di >= 30) return false;
                    size_t dist = kDistBase[di] + br.ReadBits(kDistExtra[di]);
                    if (dist == 0 || dist > out.size() || out.size() + length > maxOutBytes) return false;
                    size_t copyPos = out.size() - dist;
                    for (size_t k = 0; k < length; ++k) out.push_back(out[copyPos + k]);
                }
            }
        } else {
            return false;
        }
        if (bfinal) break;
    }
    return true;
}

// ==================== STRINGS / DLSTRINGS / ILSTRINGS + BA2 / BSA READER ====================
struct PluginStringTables {
    std::unordered_map<uint32_t, std::string> strings;   // .STRINGS (null-terminated)
    std::unordered_map<uint32_t, std::string> dlstrings; // .DLSTRINGS (len-prefixed)
    std::unordered_map<uint32_t, std::string> ilstrings; // .ILSTRINGS (len-prefixed)

    bool empty() const { return strings.empty() && dlstrings.empty() && ilstrings.empty(); }
};

void ParseStringsTableBytes(const std::vector<uint8_t>& buf, bool lengthPrefixed, std::unordered_map<uint32_t, std::string>& outMap) {
    if (buf.size() < 8) return;
    uint32_t count = RdU32(buf.data());
    size_t dataStart = 8 + static_cast<size_t>(count) * 8;
    if (dataStart > buf.size()) return;

    for (uint32_t i = 0; i < count; ++i) {
        uint32_t id  = RdU32(buf.data() + 8 + static_cast<size_t>(i) * 8);
        uint32_t rel = RdU32(buf.data() + 8 + static_cast<size_t>(i) * 8 + 4);
        size_t pos = dataStart + rel;
        if (pos >= buf.size()) continue;
        std::string val;
        if (lengthPrefixed) {
            if (pos + 4 > buf.size()) continue;
            uint32_t slen = RdU32(buf.data() + pos);
            pos += 4;
            if (pos + slen > buf.size()) slen = static_cast<uint32_t>(buf.size() - pos);
            val.assign(reinterpret_cast<const char*>(buf.data() + pos), slen);
            while (!val.empty() && val.back() == '\0') val.pop_back();
        } else {
            size_t end = pos;
            while (end < buf.size() && buf[end] != 0) ++end;
            val.assign(reinterpret_cast<const char*>(buf.data() + pos), end - pos);
        }
        if (!val.empty()) outMap[id] = std::move(val);
    }
}

std::vector<std::string> GetLangStringSuffixes(const std::string& langCode) {
    std::string lc = ToLowerA(TrimA(langCode));
    if (lc == "ru") return { "_ru", "_russian" };
    if (lc == "de") return { "_de", "_german" };
    if (lc == "pl") return { "_pl", "_polish" };
    if (lc == "fr") return { "_fr", "_french" };
    if (lc == "es") return { "_es", "_spanish" };
    if (lc == "zh-cn" || lc == "zh" || lc == "cn") return { "_cn", "_chinese", "_zh" };
    if (lc == "ja" || lc == "jp") return { "_ja", "_jp", "_japanese" };
    return { "_ru", "_russian" };
}

bool MatchStringsFilename(const std::string& relLow,
                          const std::vector<std::string>& langSuffixes,
                          std::string& outPluginStemLow,
                          int& outKind) {
    // Expects "strings\<stem>_<lang>.strings" / ".dlstrings" / ".ilstrings"
    size_t sl = relLow.find_last_of("\\/");
    std::string base = (sl == std::string::npos) ? relLow : relLow.substr(sl + 1);
    std::string ext;
    if (base.ends_with(".dlstrings"))      { outKind = 1; ext = ".dlstrings"; }
    else if (base.ends_with(".ilstrings")) { outKind = 2; ext = ".ilstrings"; }
    else if (base.ends_with(".strings"))   { outKind = 0; ext = ".strings"; }
    else return false;

    std::string stem = base.substr(0, base.size() - ext.size());
    for (const auto& sfx : langSuffixes) {
        if (stem.size() > sfx.size() && stem.ends_with(sfx)) {
            outPluginStemLow = stem.substr(0, stem.size() - sfx.size());
            return true;
        }
    }
    return false;
}

void ExtractStringsFromBa2(const std::wstring& ba2Path,
                           const std::vector<std::string>& langSuffixes,
                           std::unordered_map<std::string, PluginStringTables>& outByStem) {
    HANDLE h = CreateFileW(ToLongPathW(ba2Path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;

    auto readAt = [&](uint64_t off, void* dst, DWORD len) -> bool {
        LARGE_INTEGER li{}; li.QuadPart = static_cast<LONGLONG>(off);
        if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) return false;
        DWORD rd = 0;
        return ReadFile(h, dst, len, &rd, nullptr) && rd == len;
    };

    uint8_t hdr[24]{};
    if (!readAt(0, hdr, 24) || std::memcmp(hdr, "BTDX", 4) != 0 || std::memcmp(hdr + 8, "GNRL", 4) != 0) {
        CloseHandle(h);
        return;
    }
    uint32_t numFiles = RdU32(hdr + 12);
    uint64_t nameTableOff = RdU64(hdr + 16);
    if (numFiles == 0 || numFiles > 500000 || nameTableOff < 24) {
        CloseHandle(h);
        return;
    }

    LARGE_INTEGER fsz{};
    GetFileSizeEx(h, &fsz);
    if (nameTableOff >= static_cast<uint64_t>(fsz.QuadPart)) { CloseHandle(h); return; }
    size_t nameBytes = static_cast<size_t>(static_cast<uint64_t>(fsz.QuadPart) - nameTableOff);
    if (nameBytes > 64 * 1024 * 1024) { CloseHandle(h); return; }

    std::vector<uint8_t> nameBuf(nameBytes);
    if (!readAt(nameTableOff, nameBuf.data(), static_cast<DWORD>(nameBytes))) { CloseHandle(h); return; }

    size_t np = 0;
    for (uint32_t i = 0; i < numFiles && np + 2 <= nameBuf.size(); ++i) {
        uint16_t nlen = RdU16(nameBuf.data() + np);
        np += 2;
        if (np + nlen > nameBuf.size()) break;
        std::string nm(reinterpret_cast<const char*>(nameBuf.data() + np), nlen);
        np += nlen;

        std::string low = ToLowerA(nm);
        if (low.find("strings") == std::string::npos) continue;
        std::string stemLow; int kind = 0;
        if (!MatchStringsFilename(low, langSuffixes, stemLow, kind)) continue;

        uint8_t ent[36]{};
        if (!readAt(24 + static_cast<uint64_t>(i) * 36, ent, 36)) continue;
        uint64_t dataOff  = RdU64(ent + 16);
        uint32_t packed   = RdU32(ent + 24);
        uint32_t unpacked = RdU32(ent + 28);
        if (unpacked == 0 || unpacked > 64 * 1024 * 1024) continue;

        std::vector<uint8_t> raw;
        if (packed == 0) {
            raw.resize(unpacked);
            if (!readAt(dataOff, raw.data(), unpacked)) continue;
        } else {
            std::vector<uint8_t> comp(packed);
            if (!readAt(dataOff, comp.data(), packed)) continue;
            if (!ZlibInflate(comp.data(), comp.size(), raw, 64 * 1024 * 1024)) continue;
        }

        auto& tbl = outByStem[stemLow];
        if (kind == 0) ParseStringsTableBytes(raw, false, tbl.strings);
        else if (kind == 1) ParseStringsTableBytes(raw, true, tbl.dlstrings);
        else ParseStringsTableBytes(raw, true, tbl.ilstrings);
    }
    CloseHandle(h);
}

void ExtractStringsFromBsa(const std::wstring& bsaPath,
                           const std::vector<std::string>& langSuffixes,
                           std::unordered_map<std::string, PluginStringTables>& outByStem) {
    HANDLE h = CreateFileW(ToLongPathW(bsaPath).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;

    auto readAt = [&](uint64_t off, void* dst, DWORD len) -> bool {
        LARGE_INTEGER li{}; li.QuadPart = static_cast<LONGLONG>(off);
        if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) return false;
        DWORD rd = 0;
        return ReadFile(h, dst, len, &rd, nullptr) && rd == len;
    };

    uint8_t hdr[36]{};
    if (!readAt(0, hdr, 36) || std::memcmp(hdr, "BSA\0", 4) != 0) { CloseHandle(h); return; }
    uint32_t ver          = RdU32(hdr + 4);
    uint32_t hdrOff       = RdU32(hdr + 8);
    uint32_t archiveFlags = RdU32(hdr + 12);
    uint32_t folderCount  = RdU32(hdr + 16);
    uint32_t fileCount    = RdU32(hdr + 20);
    uint32_t totFldrLen   = RdU32(hdr + 24);
    uint32_t totFileLen   = RdU32(hdr + 28);
    if ((ver != 104 && ver != 105) || folderCount == 0 || fileCount == 0 || fileCount > 500000) { CloseHandle(h); return; }

    size_t fRecSz = (ver == 105) ? 24 : 16;
    std::vector<uint8_t> fRecs(static_cast<size_t>(folderCount) * fRecSz);
    if (!readAt(hdrOff, fRecs.data(), static_cast<DWORD>(fRecs.size()))) { CloseHandle(h); return; }

    bool hasDirNames  = (archiveFlags & 0x001) != 0;
    bool hasFileNames = (archiveFlags & 0x002) != 0;
    bool defComp      = (archiveFlags & 0x004) != 0;
    bool embedNames   = (archiveFlags & 0x100) != 0;
    if (!hasFileNames) { CloseHandle(h); return; }

    // File blocks follow immediately after folder records; file name table follows all file blocks!
    uint64_t fileBlocksStart = hdrOff + fRecs.size();
    uint64_t fileNameTableOff = fileBlocksStart + (hasDirNames ? (totFldrLen + folderCount) : 0) + static_cast<uint64_t>(fileCount) * 16;
    std::vector<uint8_t> fnTable(totFileLen);
    if (!readAt(fileNameTableOff, fnTable.data(), totFileLen)) { CloseHandle(h); return; }

    std::vector<std::string> fileNames;
    fileNames.reserve(fileCount);
    size_t fnPos = 0;
    while (fnPos < fnTable.size() && fileNames.size() < fileCount) {
        size_t end = fnPos;
        while (end < fnTable.size() && fnTable[end] != 0) ++end;
        fileNames.emplace_back(reinterpret_cast<const char*>(fnTable.data() + fnPos), end - fnPos);
        fnPos = end + 1;
    }

    uint64_t curBlockOff = fileBlocksStart;
    size_t globalFileIdx = 0;
    for (uint32_t fi = 0; fi < folderCount; ++fi) {
        uint32_t cnt = RdU32(fRecs.data() + fi * fRecSz + 8);
        std::string folderName;
        if (hasDirNames) {
            uint8_t nlen = 0;
            if (!readAt(curBlockOff, &nlen, 1)) break;
            curBlockOff += 1;
            if (nlen > 0) {
                std::string tmp(nlen, '\0');
                if (!readAt(curBlockOff, tmp.data(), nlen)) break;
                while (!tmp.empty() && tmp.back() == '\0') tmp.pop_back();
                folderName = std::move(tmp);
                curBlockOff += nlen;
            }
        }
        std::vector<uint8_t> entries(static_cast<size_t>(cnt) * 16);
        if (!entries.empty() && !readAt(curBlockOff, entries.data(), static_cast<DWORD>(entries.size()))) break;
        curBlockOff += entries.size();

        bool isStringsDir = (ToLowerA(folderName) == "strings");
        for (uint32_t j = 0; j < cnt && globalFileIdx < fileNames.size(); ++j, ++globalFileIdx) {
            if (!isStringsDir) continue;
            std::string stemLow; int kind = 0;
            if (!MatchStringsFilename(ToLowerA(fileNames[globalFileIdx]), langSuffixes, stemLow, kind)) continue;

            uint32_t szField = RdU32(entries.data() + j * 16 + 8);
            uint32_t dataOff = RdU32(entries.data() + j * 16 + 12);
            bool comp = defComp ^ ((szField & 0x40000000u) != 0);
            uint32_t dataSz = szField & 0x3FFFFFFFu;
            if (dataSz == 0 || dataSz > 64 * 1024 * 1024) continue;

            uint64_t readOff = dataOff;
            if (embedNames) {
                uint8_t elen = 0;
                if (!readAt(readOff, &elen, 1)) continue;
                readOff += 1 + elen;
                if (dataSz <= static_cast<uint32_t>(1 + elen)) continue;
                dataSz -= static_cast<uint32_t>(1 + elen);
            }

            std::vector<uint8_t> raw;
            if (!comp) {
                raw.resize(dataSz);
                if (!readAt(readOff, raw.data(), dataSz)) continue;
            } else if (ver == 104 && dataSz > 4) {
                uint32_t unpSz = 0;
                if (!readAt(readOff, &unpSz, 4)) continue;
                std::vector<uint8_t> cbuf(dataSz - 4);
                if (!readAt(readOff + 4, cbuf.data(), dataSz - 4)) continue;
                if (!ZlibInflate(cbuf.data(), cbuf.size(), raw, 64 * 1024 * 1024)) continue;
            } else {
                continue; // v105 LZ4-compressed entries (Skyrim - Interface.bsa is uncompressed!)
            }

            auto& tbl = outByStem[stemLow];
            if (kind == 0) ParseStringsTableBytes(raw, false, tbl.strings);
            else if (kind == 1) ParseStringsTableBytes(raw, true, tbl.dlstrings);
            else ParseStringsTableBytes(raw, true, tbl.ilstrings);
        }
    }
    CloseHandle(h);
}

void LoadLooseStringsFromDir(const std::wstring& dir,
                             const std::vector<std::string>& langSuffixes,
                             std::unordered_map<std::string, PluginStringTables>& outByStem) {
    std::wstring sdir = dir + L"\\Strings";
    if (!DirExistsW(sdir)) return;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(ToLongPathW(sdir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::string nmLow = ToLowerA(WideToUtf8(fd.cFileName));
        std::string stemLow; int kind = 0;
        if (!MatchStringsFilename(nmLow, langSuffixes, stemLow, kind)) continue;
        std::vector<uint8_t> raw;
        if (!ReadWholeFileBytes(sdir + L"\\" + fd.cFileName, raw)) continue;
        auto& tbl = outByStem[stemLow];
        if (kind == 0) ParseStringsTableBytes(raw, false, tbl.strings);
        else if (kind == 1) ParseStringsTableBytes(raw, true, tbl.dlstrings);
        else ParseStringsTableBytes(raw, true, tbl.ilstrings);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

// ==================== CANONICAL FORMID STRING DICTIONARY ====================
struct StringKey {
    uint32_t masterId = 0;
    uint32_t localFormId = 0;
    uint32_t recSig = 0;
    uint32_t subSig = 0;
    uint16_t occIdx = 0;
    bool operator==(const StringKey& o) const {
        return masterId == o.masterId && localFormId == o.localFormId &&
               recSig == o.recSig && subSig == o.subSig && occIdx == o.occIdx;
    }
};

struct StringKeyHash {
    size_t operator()(const StringKey& k) const {
        uint64_t h1 = (static_cast<uint64_t>(k.masterId) << 32) | k.localFormId;
        uint64_t h2 = (static_cast<uint64_t>(k.recSig) << 32) | (static_cast<uint64_t>(k.subSig) << 8) | k.occIdx;
        h1 ^= h2 * 0x9E3779B97F4A7C15ULL;
        h1 ^= (h1 >> 30);
        h1 *= 0xBF58476D1CE4E5B9ULL;
        h1 ^= (h1 >> 27);
        return static_cast<size_t>(h1);
    }
};

// EditorID-based key so ESL-compacted / FormID-renumbered replacements (Anatomy Tailor, 4estGimp, Empowered, etc.)
// inherit 100% of localized strings from quarantined un-compacted translations without FormID aliasing!
struct EdidStringKey {
    uint32_t masterId = 0;
    uint32_t recSig = 0;
    uint64_t edidHash = 0;
    uint32_t subSig = 0;
    uint16_t occIdx = 0;
    bool operator==(const EdidStringKey& o) const {
        return masterId == o.masterId && recSig == o.recSig && edidHash == o.edidHash &&
               subSig == o.subSig && occIdx == o.occIdx;
    }
};

struct EdidStringKeyHash {
    size_t operator()(const EdidStringKey& k) const {
        uint64_t h = k.edidHash;
        h ^= ((static_cast<uint64_t>(k.masterId) << 32) | k.recSig) * 0x9E3779B97F4A7C15ULL;
        h ^= ((static_cast<uint64_t>(k.subSig) << 16) | k.occIdx) * 0xBF58476D1CE4E5B9ULL;
        h ^= (h >> 30);
        h *= 0x94D049BB133111EBULL;
        return static_cast<size_t>(h ^ (h >> 31));
    }
};

uint64_t HashEdidLower(const char* ptr, size_t len) {
    while (len > 0 && ptr[len - 1] == '\0') --len;
    if (len == 0) return 0;
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = static_cast<unsigned char>(ptr[i]);
        if (c >= 'A' && c <= 'Z') c = static_cast<unsigned char>(c - 'A' + 'a');
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h ? h : 1ULL;
}

struct StringDict {
    std::unordered_map<std::string, uint32_t> masterToId;
    std::vector<std::string> idToMaster;
    std::unordered_map<StringKey, std::string, StringKeyHash> entries;
    std::unordered_map<EdidStringKey, std::string, EdidStringKeyHash> edidEntries;

    uint32_t InternMaster(const std::string& lowerName) {
        auto it = masterToId.find(lowerName);
        if (it != masterToId.end()) return it->second;
        uint32_t id = static_cast<uint32_t>(idToMaster.size());
        idToMaster.push_back(lowerName);
        masterToId[lowerName] = id;
        return id;
    }
};

// Whitelisted human-display subrecords per record type (NEVER touches EDID, paths, scripts, or keywords!)
// Returns: 0 = not translatable, 1 = .STRINGS table, 2 = .DLSTRINGS table, 3 = .ILSTRINGS table
int ClassifyTranslatableSubrecord(uint32_t recSig, uint32_t subSig) {
    static const uint32_t sFULL = Sig4("FULL");
    static const uint32_t sSHRT = Sig4("SHRT");
    static const uint32_t sDESC = Sig4("DESC");
    static const uint32_t sNNAM = Sig4("NNAM");
    static const uint32_t sCNAM = Sig4("CNAM");
    static const uint32_t sNAM1 = Sig4("NAM1");
    static const uint32_t sITXT = Sig4("ITXT");
    static const uint32_t sRNAM = Sig4("RNAM");

    if (subSig == sFULL) {
        static const std::unordered_set<uint32_t> kFullRecs = {
            Sig4("WEAP"), Sig4("ARMO"), Sig4("AMMO"), Sig4("ALCH"), Sig4("MISC"), Sig4("KEYM"),
            Sig4("BOOK"), Sig4("NOTE"), Sig4("INGR"), Sig4("OMOD"), Sig4("CMPO"), Sig4("CONT"),
            Sig4("ACTI"), Sig4("DOOR"), Sig4("FURN"), Sig4("FLOR"), Sig4("LIGH"), Sig4("TERM"),
            Sig4("NPC_"), Sig4("RACE"), Sig4("FACT"), Sig4("CLAS"), Sig4("PERK"), Sig4("SPEL"),
            Sig4("MGEF"), Sig4("ENCH"), Sig4("QUST"), Sig4("LCTN"), Sig4("CELL"),
            Sig4("EXPL"), Sig4("PROJ"), Sig4("HAZD"), Sig4("MESG"), Sig4("AVIF"), Sig4("SHOU"),
            Sig4("WOOP"), Sig4("DIAL")
        };
        return kFullRecs.count(recSig) ? 1 : 0;
    }
    if (subSig == sSHRT) return (recSig == Sig4("NPC_")) ? 1 : 0;
    if (subSig == sDESC) {
        static const std::unordered_set<uint32_t> kDescRecs = {
            Sig4("BOOK"), Sig4("PERK"), Sig4("MGEF"), Sig4("ALCH"), Sig4("ARMO"), Sig4("WEAP"),
            Sig4("OMOD"), Sig4("LSCR"), Sig4("MESG"), Sig4("AVIF"), Sig4("SHOU"), Sig4("WOOP")
        };
        return kDescRecs.count(recSig) ? 2 : 0;
    }
    if (subSig == sNNAM) return (recSig == Sig4("QUST")) ? 1 : 0;
    if (subSig == sCNAM) return (recSig == Sig4("QUST")) ? 2 : 0;
    if (subSig == sNAM1) return (recSig == Sig4("INFO")) ? 3 : 0;
    if (subSig == sITXT) return (recSig == Sig4("MESG") || recSig == Sig4("TERM")) ? 1 : 0;
    if (subSig == sRNAM) {
        static const std::unordered_set<uint32_t> kRnamRecs = {
            Sig4("ACTI"), Sig4("CONT"), Sig4("DOOR"), Sig4("FURN"), Sig4("INFO"), Sig4("TERM")
        };
        return kRnamRecs.count(recSig) ? 1 : 0;
    }
    return 0;
}

bool HasNonAsciiUtf8(const std::string& s) {
    for (unsigned char c : s) {
        if (c >= 0xC0) return true;
    }
    return false;
}

bool IsNonLatinTargetLang(const std::string& langCode) {
    std::string lc = ToLowerA(langCode);
    return (lc == "ru" || lc == "zh-cn" || lc == "zh" || lc == "cn" || lc == "ja" || lc == "jp");
}

// Parse TES4 header of a plugin to extract localized flag + master filename table
bool ParseTes4Header(const std::vector<uint8_t>& buf,
                     bool& outLocalized,
                     std::vector<std::string>& outMasters,
                     size_t& outFirstRecordOff) {
    outLocalized = false;
    outMasters.clear();
    outFirstRecordOff = 0;
    if (buf.size() < 24 || std::memcmp(buf.data(), "TES4", 4) != 0) return false;
    uint32_t dataSz = RdU32(buf.data() + 4);
    uint32_t flags  = RdU32(buf.data() + 8);
    if (24 + static_cast<size_t>(dataSz) > buf.size()) return false;
    outLocalized = (flags & 0x00000080u) != 0;
    outFirstRecordOff = 24 + static_cast<size_t>(dataSz);

    size_t pos = 24;
    size_t end = outFirstRecordOff;
    uint32_t nextXxxx = 0;
    while (pos + 6 <= end) {
        uint32_t ssig = RdU32(buf.data() + pos);
        uint16_t sz16 = RdU16(buf.data() + pos + 4);
        pos += 6;
        uint32_t sz = (nextXxxx > 0) ? nextXxxx : sz16;
        nextXxxx = 0;
        if (pos + sz > end) break;
        if (ssig == Sig4("XXXX") && sz == 4) {
            nextXxxx = RdU32(buf.data() + pos);
        } else if (ssig == Sig4("MAST") && sz > 1) {
            std::string m(reinterpret_cast<const char*>(buf.data() + pos), sz);
            while (!m.empty() && m.back() == '\0') m.pop_back();
            if (!m.empty()) outMasters.push_back(ToLowerA(m));
        }
        pos += sz;
    }
    return true;
}

uint32_t ResolveCanonicalMasterId(uint32_t formId,
                                  const std::vector<uint32_t>& masterIds,
                                  uint32_t selfMasterId) {
    uint8_t idx = static_cast<uint8_t>((formId >> 24) & 0xFFu);
    if (idx < masterIds.size()) return masterIds[idx];
    return selfMasterId;
}

// Extract localized strings from an ESM/ESP/ESL into StringDict
uint32_t IngestPluginIntoDict(const std::wstring& pluginPath,
                              const std::string& pluginNameLow,
                              const PluginStringTables* strTables,
                              bool requireNonAscii,
                              StringDict& dict) {
    std::vector<uint8_t> buf;
    if (!ReadWholeFileBytes(pluginPath, buf)) return 0;

    bool localized = false;
    std::vector<std::string> masters;
    size_t pos = 0;
    if (!ParseTes4Header(buf, localized, masters, pos)) return 0;
    if (localized && (!strTables || strTables->empty())) return 0;

    std::vector<uint32_t> masterIds;
    masterIds.reserve(masters.size());
    for (const auto& m : masters) masterIds.push_back(dict.InternMaster(m));
    uint32_t selfId = dict.InternMaster(pluginNameLow);

    uint32_t added = 0;
    std::vector<uint8_t> decomp;
    static const uint32_t sGRUP = Sig4("GRUP");
    static const uint32_t sXXXX = Sig4("XXXX");
    static const uint32_t sLAND = Sig4("LAND");
    static const uint32_t sNAVM = Sig4("NAVM");
    static const uint32_t sREFR = Sig4("REFR");
    static const uint32_t sACHR = Sig4("ACHR");

    while (pos + 24 <= buf.size()) {
        uint32_t sig = RdU32(buf.data() + pos);
        uint32_t sz  = RdU32(buf.data() + pos + 4);
        if (sig == sGRUP) {
            pos += 24;
            continue;
        }
        uint32_t flags  = RdU32(buf.data() + pos + 8);
        uint32_t formId = RdU32(buf.data() + pos + 12);
        size_t dataPos = pos + 24;
        if (dataPos + sz > buf.size()) break;
        pos = dataPos + sz;

        // Fast-skip geometry/reference records that never carry dictionary strings
        if (sig == sLAND || sig == sNAVM || sig == sREFR || sig == sACHR) continue;
        if (sz < 6) continue;

        const uint8_t* subData = buf.data() + dataPos;
        size_t subLen = sz;
        if ((flags & 0x00040000u) != 0) {
            if (sz < 10) continue;
            uint32_t expSz = RdU32(subData);
            if (expSz == 0 || expSz > 32 * 1024 * 1024) continue;
            if (!ZlibInflate(subData + 4, sz - 4, decomp, 32 * 1024 * 1024)) continue;
            subData = decomp.data();
            subLen  = decomp.size();
        }

        uint32_t mId = ResolveCanonicalMasterId(formId, masterIds, selfId);
        uint32_t localId = formId & 0x00FFFFFFu;

        std::unordered_map<uint32_t, uint16_t> occCount;
        uint64_t recEdidHash = 0;
        static const uint32_t sEDID = Sig4("EDID");
        size_t sp = 0;
        uint32_t nextXxxx = 0;
        while (sp + 6 <= subLen) {
            uint32_t ssig = RdU32(subData + sp);
            uint16_t sl16 = RdU16(subData + sp + 4);
            sp += 6;
            uint32_t sl = (nextXxxx > 0) ? nextXxxx : sl16;
            nextXxxx = 0;
            if (sp + sl > subLen) break;
            if (ssig == sXXXX && sl == 4) {
                nextXxxx = RdU32(subData + sp);
                sp += sl;
                continue;
            }
            if (ssig == sEDID && sl > 0 && recEdidHash == 0) {
                recEdidHash = HashEdidLower(reinterpret_cast<const char*>(subData + sp), sl);
            }

            int kind = ClassifyTranslatableSubrecord(sig, ssig);
            if (kind > 0 && sl > 0) {
                uint16_t occ = occCount[ssig]++;
                std::string text;
                if (localized) {
                    if (sl == 4 && strTables) {
                        uint32_t strId = RdU32(subData + sp);
                        if (strId != 0) {
                            const auto& tbl = (kind == 1) ? strTables->strings
                                            : (kind == 2) ? strTables->dlstrings
                                                          : strTables->ilstrings;
                            auto it = tbl.find(strId);
                            if (it != tbl.end()) text = it->second;
                        }
                    }
                } else {
                    text.assign(reinterpret_cast<const char*>(subData + sp), sl);
                    while (!text.empty() && text.back() == '\0') text.pop_back();
                }

                if (!text.empty() && (!requireNonAscii || HasNonAsciiUtf8(text))) {
                    if (recEdidHash != 0) {
                        EdidStringKey ek{ mId, sig, recEdidHash, ssig, occ };
                        dict.edidEntries[ek] = text;
                    }
                    StringKey sk{ mId, localId, sig, ssig, occ };
                    dict.entries[sk] = std::move(text);
                    added++;
                }
            }
            sp += sl;
        }
    }
    return added;
}

// ==================== FAST BINARY BASE-GAME DICTIONARY CACHE ====================
bool LoadBaseDictCache(const std::wstring& cachePath, uint64_t expectedSigHash, StringDict& dict) {
    std::vector<uint8_t> buf;
    if (!ReadWholeFileBytes(cachePath, buf) || buf.size() < 20) return false;
    if (std::memcmp(buf.data(), "STSF", 4) != 0) return false;
    uint32_t ver = RdU32(buf.data() + 4);
    uint64_t sig = RdU64(buf.data() + 8);
    if (ver != 3 || sig != expectedSigHash) return false;

    size_t p = 16;
    if (p + 4 > buf.size()) return false;
    uint32_t mCnt = RdU32(buf.data() + p); p += 4;
    std::vector<uint32_t> remap(mCnt, 0);
    for (uint32_t i = 0; i < mCnt; ++i) {
        if (p + 2 > buf.size()) return false;
        uint16_t nl = RdU16(buf.data() + p); p += 2;
        if (p + nl > buf.size()) return false;
        std::string nm(reinterpret_cast<const char*>(buf.data() + p), nl); p += nl;
        remap[i] = dict.InternMaster(nm);
    }
    if (p + 4 > buf.size()) return false;
    uint32_t eCnt = RdU32(buf.data() + p); p += 4;
    dict.entries.reserve(eCnt);
    for (uint32_t i = 0; i < eCnt; ++i) {
        if (p + 22 > buf.size()) return false;
        uint32_t oldMid = RdU32(buf.data() + p);
        uint32_t locId  = RdU32(buf.data() + p + 4);
        uint32_t recSig = RdU32(buf.data() + p + 8);
        uint32_t subSig = RdU32(buf.data() + p + 12);
        uint16_t occ    = RdU16(buf.data() + p + 16);
        uint32_t slen   = RdU32(buf.data() + p + 18);
        p += 22;
        if (p + slen > buf.size() || oldMid >= mCnt) return false;
        StringKey sk{ remap[oldMid], locId, recSig, subSig, occ };
        dict.entries.emplace(sk, std::string(reinterpret_cast<const char*>(buf.data() + p), slen));
        p += slen;
    }
    return !dict.entries.empty();
}

void SaveBaseDictCache(const std::wstring& cachePath, uint64_t sigHash, const StringDict& dict) {
    std::vector<uint8_t> out;
    out.reserve(dict.entries.size() * 52 + 4096);
    const char magic[4] = { 'S', 'T', 'S', 'F' };
    out.insert(out.end(), magic, magic + 4);
    PushU32(out, 3);
    uint8_t hb[8]; std::memcpy(hb, &sigHash, 8); out.insert(out.end(), hb, hb + 8);

    PushU32(out, static_cast<uint32_t>(dict.idToMaster.size()));
    for (const auto& m : dict.idToMaster) {
        PushU16(out, static_cast<uint16_t>(m.size()));
        out.insert(out.end(), m.begin(), m.end());
    }
    PushU32(out, static_cast<uint32_t>(dict.entries.size()));
    for (const auto& kv : dict.entries) {
        PushU32(out, kv.first.masterId);
        PushU32(out, kv.first.localFormId);
        PushU32(out, kv.first.recSig);
        PushU32(out, kv.first.subSig);
        PushU16(out, kv.first.occIdx);
        PushU32(out, static_cast<uint32_t>(kv.second.size()));
        out.insert(out.end(), kv.second.begin(), kv.second.end());
    }
    WriteWholeFileBytes(cachePath, out);
}

// ==================== FALLUI / COMPLEX SORTER ICON TAG PREFIX PRESERVATION ====================
// Splits leading icon tags like "[Resource] Acid", "[Aid] [Chem] Stimpak", "{Weapon} 10mm Pistol", "|Ammo| .38 Round"
void SplitLeadingSorterTags(const std::string& fullStr, std::string& outPrefix, std::string& outCore) {
    outPrefix.clear();
    outCore = fullStr;
    size_t pos = 0;
    while (pos < fullStr.size()) {
        size_t ws = pos;
        while (ws < fullStr.size() && (fullStr[ws] == ' ' || fullStr[ws] == '\t')) ++ws;
        if (ws >= fullStr.size()) break;
        char openCh = fullStr[ws];
        char closeCh = 0;
        if (openCh == '[') closeCh = ']';
        else if (openCh == '{') closeCh = '}';
        else if (openCh == '|') closeCh = '|';
        else break;

        size_t closePos = fullStr.find(closeCh, ws + 1);
        if (closePos == std::string::npos || closePos - ws > 48) break;
        size_t after = closePos + 1;
        while (after < fullStr.size() && (fullStr[after] == ' ' || fullStr[after] == '\t')) ++after;
        if (after >= fullStr.size()) break; // Never treat entire string as a tag!
        pos = after;
    }
    if (pos > 0) {
        outPrefix = fullStr.substr(0, pos);
        outCore   = fullStr.substr(pos);
    }
}

// ==================== RECURSIVE TES4 GRUP + RECORD BINARY REWRITER ====================
struct RewriteCtx {
    const StringDict* dict = nullptr;
    const std::vector<uint32_t>* masterIds = nullptr;
    uint32_t selfMasterId = 0;
    bool nonLatinTarget = true;
    bool insideWrldGrup = false;
    uint32_t stringsForwarded = 0;
    uint32_t sorterTagsPreserved = 0;
};

// Pure Previs / Precombine / LOD world-geometry optimization plugins (PPF, PRP, FOLIP, *Previs*, IvyWorld_*)
// carry baked visibility/mesh cell overrides and precomputed WRLD OFST tables — never rewrite them for UI text!
bool IsWorldGeometryOptimizationPlugin(const std::string& lowName) {
    if (lowName == "ppf.esm" || lowName == "prp.esp") return true;
    if (lowName.find("previs") != std::string::npos ||
        lowName.find("precombine") != std::string::npos ||
        lowName.find("folip") != std::string::npos ||
        lowName.rfind("ivyworld_", 0) == 0) {
        return true;
    }
    // Match standalone "prp" token (e.g. "0_vault120_prp.esp", "prp-vault88-template-patch.esp", "necessity - prp81.esp")
    size_t pos = 0;
    while ((pos = lowName.find("prp", pos)) != std::string::npos) {
        bool leftOk  = (pos == 0) || !std::isalpha(static_cast<unsigned char>(lowName[pos - 1]));
        size_t aft   = pos + 3;
        bool rightOk = (aft >= lowName.size()) || !std::isalpha(static_cast<unsigned char>(lowName[aft]));
        if (leftOk && rightOk) return true;
        pos += 3;
    }
    return false;
}

bool RewriteRecord(const uint8_t* recBytes, size_t recTotalLen, RewriteCtx& ctx, std::vector<uint8_t>& outBuf) {
    if (recTotalLen < 24) return false;
    uint32_t sig    = RdU32(recBytes);
    uint32_t sz     = RdU32(recBytes + 4);
    uint32_t flags  = RdU32(recBytes + 8);
    uint32_t formId = RdU32(recBytes + 12);
    if (24 + static_cast<size_t>(sz) != recTotalLen) return false;

    static const uint32_t sLAND = Sig4("LAND");
    static const uint32_t sNAVM = Sig4("NAVM");
    static const uint32_t sREFR = Sig4("REFR");
    static const uint32_t sACHR = Sig4("ACHR");
    static const uint32_t sWRLD = Sig4("WRLD");
    static const uint32_t sCELL = Sig4("CELL");
    static const uint32_t sXXXX = Sig4("XXXX");
    static const uint32_t sFULL = Sig4("FULL");
    static const uint32_t sEDID = Sig4("EDID");

    // Never decompress or touch exterior CELLs (inside WRLD GRUP) or WRLD/LAND/NAVM/REFR/ACHR geometry records!
    if (sig == sLAND || sig == sNAVM || sig == sREFR || sig == sACHR || sig == sWRLD ||
        (ctx.insideWrldGrup && sig == sCELL) || sz < 6) {
        outBuf.insert(outBuf.end(), recBytes, recBytes + recTotalLen);
        return false;
    }

    const uint8_t* subData = recBytes + 24;
    size_t subLen = sz;
    std::vector<uint8_t> decomp;
    bool wasCompressed = (flags & 0x00040000u) != 0;
    if (wasCompressed) {
        if (sz < 10) { outBuf.insert(outBuf.end(), recBytes, recBytes + recTotalLen); return false; }
        uint32_t expSz = RdU32(subData);
        if (expSz == 0 || expSz > 32 * 1024 * 1024 || !ZlibInflate(subData + 4, sz - 4, decomp, 32 * 1024 * 1024)) {
            outBuf.insert(outBuf.end(), recBytes, recBytes + recTotalLen);
            return false;
        }
        subData = decomp.data();
        subLen  = decomp.size();
    }

    uint32_t mId = ResolveCanonicalMasterId(formId, *ctx.masterIds, ctx.selfMasterId);
    uint32_t localId = formId & 0x00FFFFFFu;

    // Pass 1: inspect subrecords to see if anything in this record actually changes (fast zero-copy skip!)
    bool recordModified = false;
    std::vector<uint8_t> rebuiltSubs;
    std::unordered_map<uint32_t, uint16_t> occCount;
    uint64_t recEdidHash = 0;

    size_t sp = 0;
    uint32_t nextXxxx = 0;
    size_t pendingXxxxStart = std::string::npos;

    auto ensureRebuiltInit = [&](size_t upTo) {
        if (!recordModified) {
            recordModified = true;
            rebuiltSubs.reserve(subLen + 128);
            rebuiltSubs.insert(rebuiltSubs.end(), subData, subData + upTo);
        }
    };

    while (sp + 6 <= subLen) {
        size_t subHdrStart = sp;
        uint32_t ssig = RdU32(subData + sp);
        uint16_t sl16 = RdU16(subData + sp + 4);
        sp += 6;
        uint32_t sl = (nextXxxx > 0) ? nextXxxx : sl16;
        bool hadXxxx = (nextXxxx > 0);
        nextXxxx = 0;
        if (sp + sl > subLen) {
            if (recordModified) rebuiltSubs.insert(rebuiltSubs.end(), subData + subHdrStart, subData + subLen);
            break;
        }
        if (ssig == sXXXX && sl == 4) {
            nextXxxx = RdU32(subData + sp);
            pendingXxxxStart = subHdrStart;
            if (recordModified) rebuiltSubs.insert(rebuiltSubs.end(), subData + subHdrStart, subData + sp + sl);
            sp += sl;
            continue;
        }
        if (ssig == sEDID && sl > 0 && recEdidHash == 0) {
            recEdidHash = HashEdidLower(reinterpret_cast<const char*>(subData + sp), sl);
        }

        int kind = ClassifyTranslatableSubrecord(sig, ssig);
        bool replaced = false;
        if (kind > 0 && sl > 0 && !hadXxxx) {
            uint16_t occ = occCount[ssig]++;
            std::string curText(reinterpret_cast<const char*>(subData + sp), sl);
            while (!curText.empty() && curText.back() == '\0') curText.pop_back();

            if (!curText.empty()) {
                std::string prefix, core;
                if (ssig == sFULL) SplitLeadingSorterTags(curText, prefix, core);
                else core = curText;

                // Never overwrite text that is already written in target Cyrillic/CJK script!
                bool alreadyLocalized = (ctx.nonLatinTarget && HasNonAsciiUtf8(core));
                if (!alreadyLocalized) {
                    const std::string* locPtr = nullptr;
                    if (recEdidHash != 0) {
                        EdidStringKey ek{ mId, sig, recEdidHash, ssig, occ };
                        auto eit = ctx.dict->edidEntries.find(ek);
                        if (eit != ctx.dict->edidEntries.end() && !eit->second.empty()) {
                            locPtr = &eit->second;
                        }
                    }
                    // Fallback to canonical FormID match for master overrides (Fallout4.esm/DLCs whose FormIDs never compact)
                    // or records without an EDID (e.g. INFO dialogue lines / interior CELLs).
                    if (!locPtr && (recEdidHash == 0 || mId != ctx.selfMasterId)) {
                        StringKey sk{ mId, localId, sig, ssig, occ };
                        auto dit = ctx.dict->entries.find(sk);
                        if (dit != ctx.dict->entries.end() && !dit->second.empty()) {
                            locPtr = &dit->second;
                        }
                    }
                    if (locPtr) {
                        const std::string& loc = *locPtr;
                        bool locQualifies = (!ctx.nonLatinTarget || HasNonAsciiUtf8(loc));
                        if (locQualifies && loc != core) {
                            std::string finalStr;
                            if (!prefix.empty() && loc[0] != '[' && loc[0] != '{' && loc[0] != '|') {
                                finalStr = prefix + loc;
                                ctx.sorterTagsPreserved++;
                            } else {
                                finalStr = loc;
                            }
                            if (finalStr.size() + 1 <= 65534) {
                                ensureRebuiltInit(subHdrStart);
                                PushU32(rebuiltSubs, ssig);
                                PushU16(rebuiltSubs, static_cast<uint16_t>(finalStr.size() + 1));
                                rebuiltSubs.insert(rebuiltSubs.end(), finalStr.begin(), finalStr.end());
                                rebuiltSubs.push_back(0);
                                ctx.stringsForwarded++;
                                replaced = true;
                            }
                        }
                    }
                }
            }
        }

        if (!replaced && recordModified) {
            rebuiltSubs.insert(rebuiltSubs.end(), subData + subHdrStart, subData + sp + sl);
        }
        (void)pendingXxxxStart;
        pendingXxxxStart = std::string::npos;
        sp += sl;
    }

    if (!recordModified) {
        outBuf.insert(outBuf.end(), recBytes, recBytes + recTotalLen);
        return false;
    }

    // Write clean updated record (uncompressed — 100% valid & faster for Creation Engine!)
    uint8_t newHdr[24];
    std::memcpy(newHdr, recBytes, 24);
    uint32_t newSz = static_cast<uint32_t>(rebuiltSubs.size());
    uint32_t newFlags = flags & ~0x00040000u;
    std::memcpy(newHdr + 4, &newSz, 4);
    std::memcpy(newHdr + 8, &newFlags, 4);
    outBuf.insert(outBuf.end(), newHdr, newHdr + 24);
    outBuf.insert(outBuf.end(), rebuiltSubs.begin(), rebuiltSubs.end());
    return true;
}

bool RewriteRangeRecursive(const uint8_t* buf, size_t start, size_t end, RewriteCtx& ctx, std::vector<uint8_t>& outBuf) {
    static const uint32_t sGRUP = Sig4("GRUP");
    static const uint32_t sWRLD = Sig4("WRLD");
    bool anyMod = false;
    size_t pos = start;
    while (pos + 24 <= end) {
        uint32_t sig = RdU32(buf + pos);
        uint32_t sz  = RdU32(buf + pos + 4);
        if (sig == sGRUP) {
            if (sz < 24 || pos + sz > end) {
                outBuf.insert(outBuf.end(), buf + pos, buf + end);
                break;
            }
            uint32_t gLabel = RdU32(buf + pos + 8);
            uint32_t gType  = RdU32(buf + pos + 12);
            bool enterWrld  = (gType == 0 && gLabel == sWRLD) || (gType == 1);
            // Fast-path: top-level WRLD GRUP contains ONLY WRLD + exterior CELL/LAND/REFR/NAVM records — copy untouched!
            if (gType == 0 && gLabel == sWRLD) {
                outBuf.insert(outBuf.end(), buf + pos, buf + pos + sz);
                pos += sz;
                continue;
            }
            bool prevWrld = ctx.insideWrldGrup;
            if (enterWrld) ctx.insideWrldGrup = true;
            size_t outGrupStart = outBuf.size();
            outBuf.insert(outBuf.end(), buf + pos, buf + pos + 24);
            bool childMod = RewriteRangeRecursive(buf, pos + 24, pos + sz, ctx, outBuf);
            ctx.insideWrldGrup = prevWrld;
            uint32_t newGrupSz = static_cast<uint32_t>(outBuf.size() - outGrupStart);
            PatchU32(outBuf, outGrupStart + 4, newGrupSz);
            if (childMod) anyMod = true;
            pos += sz;
        } else {
            size_t recTotal = 24 + static_cast<size_t>(sz);
            if (pos + recTotal > end) {
                outBuf.insert(outBuf.end(), buf + pos, buf + end);
                break;
            }
            if (RewriteRecord(buf + pos, recTotal, ctx, outBuf)) anyMod = true;
            pos += recTotal;
        }
    }
    return anyMod;
}

// Whenever ANY record in a plugin changes byte size (even a WEAP/QUST record before GRUP "WRLD"),
// precomputed file-offset tables stored in WRLD -> OFST subrecords (including >64KB XXXX+OFST pairs)
// become stale and cause Creation Engine / CellOffsetGeneratorF4SE to seek to wrong exterior CELL offsets!
// Stripping WRLD -> OFST (matching xEdit save semantics) guarantees dynamic/fresh cell offset resolution.
void StripAllWrldOfstInPlugin(std::vector<uint8_t>& pluginBytes, size_t firstOff) {
    static const uint32_t sGRUP = Sig4("GRUP");
    static const uint32_t sWRLD = Sig4("WRLD");
    static const uint32_t sXXXX = Sig4("XXXX");
    static const uint32_t sOFST = Sig4("OFST");

    // 1. O(top-level GRUPs) check: does this plugin even contain a top-level WRLD GRUP?
    bool hasWrldGrup = false;
    for (size_t p = firstOff; p + 24 <= pluginBytes.size(); ) {
        uint32_t sig = RdU32(pluginBytes.data() + p);
        uint32_t sz  = RdU32(pluginBytes.data() + p + 4);
        if (sig == sGRUP) {
            if (sz < 24 || p + sz > pluginBytes.size()) break;
            if (RdU32(pluginBytes.data() + p + 12) == 0 && RdU32(pluginBytes.data() + p + 8) == sWRLD) {
                hasWrldGrup = true;
                break;
            }
            p += sz;
        } else {
            if (p + 24 + static_cast<size_t>(sz) > pluginBytes.size()) break;
            p += 24 + static_cast<size_t>(sz);
        }
    }
    if (!hasWrldGrup) return;

    // 2. Walk top-level GRUPs and strip OFST (plus any preceding XXXX size prefix) from WRLD records
    std::vector<uint8_t> cleaned;
    cleaned.reserve(pluginBytes.size());
    cleaned.insert(cleaned.end(), pluginBytes.begin(), pluginBytes.begin() + firstOff);

    bool anyOfstStripped = false;
    size_t pos = firstOff;
    while (pos + 24 <= pluginBytes.size()) {
        uint32_t sig = RdU32(pluginBytes.data() + pos);
        uint32_t sz  = RdU32(pluginBytes.data() + pos + 4);
        if (sig == sGRUP) {
            if (sz < 24 || pos + sz > pluginBytes.size()) {
                cleaned.insert(cleaned.end(), pluginBytes.begin() + pos, pluginBytes.end());
                break;
            }
            if (RdU32(pluginBytes.data() + pos + 12) == 0 && RdU32(pluginBytes.data() + pos + 8) == sWRLD) {
                size_t outGrupStart = cleaned.size();
                cleaned.insert(cleaned.end(), pluginBytes.begin() + pos, pluginBytes.begin() + pos + 24);
                size_t cpos = pos + 24;
                size_t cend = pos + sz;
                while (cpos + 24 <= cend) {
                    uint32_t csig = RdU32(pluginBytes.data() + cpos);
                    uint32_t csz  = RdU32(pluginBytes.data() + cpos + 4);
                    if (csig == sGRUP) {
                        if (csz < 24 || cpos + csz > cend) {
                            cleaned.insert(cleaned.end(), pluginBytes.begin() + cpos, pluginBytes.begin() + cend);
                            break;
                        }
                        cleaned.insert(cleaned.end(), pluginBytes.begin() + cpos, pluginBytes.begin() + cpos + csz);
                        cpos += csz;
                    } else {
                        size_t recTotal = 24 + static_cast<size_t>(csz);
                        if (cpos + recTotal > cend) {
                            cleaned.insert(cleaned.end(), pluginBytes.begin() + cpos, pluginBytes.begin() + cend);
                            break;
                        }
                        if (csig == sWRLD && csz >= 6) {
                            uint32_t cflags = RdU32(pluginBytes.data() + cpos + 8);
                            const uint8_t* subData = pluginBytes.data() + cpos + 24;
                            size_t subLen = csz;
                            std::vector<uint8_t> decomp;
                            bool okRec = true;
                            if ((cflags & 0x00040000u) != 0) {
                                if (csz < 10) okRec = false;
                                else {
                                    uint32_t expSz = RdU32(subData);
                                    if (expSz == 0 || expSz > 32 * 1024 * 1024 ||
                                        !ZlibInflate(subData + 4, csz - 4, decomp, 32 * 1024 * 1024)) {
                                        okRec = false;
                                    } else {
                                        subData = decomp.data();
                                        subLen  = decomp.size();
                                    }
                                }
                            }
                            if (!okRec) {
                                cleaned.insert(cleaned.end(), pluginBytes.begin() + cpos, pluginBytes.begin() + cpos + recTotal);
                            } else {
                                bool wrldStripped = false;
                                std::vector<uint8_t> newSubs;
                                newSubs.reserve(subLen);
                                size_t sp = 0;
                                uint32_t nextXxxx = 0;
                                size_t heldXxxxStart = std::string::npos;
                                size_t heldXxxxEnd   = std::string::npos;
                                while (sp + 6 <= subLen) {
                                    size_t shStart = sp;
                                    uint32_t ssig = RdU32(subData + sp);
                                    uint16_t sl16 = RdU16(subData + sp + 4);
                                    sp += 6;
                                    uint32_t sl = (nextXxxx > 0) ? nextXxxx : sl16;
                                    nextXxxx = 0;
                                    if (sp + sl > subLen) {
                                        if (heldXxxxStart != std::string::npos) {
                                            newSubs.insert(newSubs.end(), subData + heldXxxxStart, subData + heldXxxxEnd);
                                            heldXxxxStart = std::string::npos;
                                        }
                                        newSubs.insert(newSubs.end(), subData + shStart, subData + subLen);
                                        break;
                                    }
                                    if (ssig == sXXXX && sl == 4) {
                                        if (heldXxxxStart != std::string::npos) {
                                            newSubs.insert(newSubs.end(), subData + heldXxxxStart, subData + heldXxxxEnd);
                                        }
                                        nextXxxx      = RdU32(subData + sp);
                                        heldXxxxStart = shStart;
                                        heldXxxxEnd   = sp + sl;
                                        sp += sl;
                                        continue;
                                    }
                                    if (ssig == sOFST) {
                                        // Drop both held XXXX (if >64KB OFST) and OFST itself!
                                        heldXxxxStart = std::string::npos;
                                        heldXxxxEnd   = std::string::npos;
                                        wrldStripped  = true;
                                        anyOfstStripped = true;
                                    } else {
                                        if (heldXxxxStart != std::string::npos) {
                                            newSubs.insert(newSubs.end(), subData + heldXxxxStart, subData + heldXxxxEnd);
                                            heldXxxxStart = std::string::npos;
                                            heldXxxxEnd   = std::string::npos;
                                        }
                                        newSubs.insert(newSubs.end(), subData + shStart, subData + sp + sl);
                                    }
                                    sp += sl;
                                }
                                if (heldXxxxStart != std::string::npos) {
                                    newSubs.insert(newSubs.end(), subData + heldXxxxStart, subData + heldXxxxEnd);
                                }
                                if (!wrldStripped) {
                                    cleaned.insert(cleaned.end(), pluginBytes.begin() + cpos, pluginBytes.begin() + cpos + recTotal);
                                } else {
                                    uint8_t newHdr[24];
                                    std::memcpy(newHdr, pluginBytes.data() + cpos, 24);
                                    uint32_t newSz = static_cast<uint32_t>(newSubs.size());
                                    uint32_t newFlags = cflags & ~0x00040000u;
                                    std::memcpy(newHdr + 4, &newSz, 4);
                                    std::memcpy(newHdr + 8, &newFlags, 4);
                                    cleaned.insert(cleaned.end(), newHdr, newHdr + 24);
                                    cleaned.insert(cleaned.end(), newSubs.begin(), newSubs.end());
                                }
                            }
                        } else {
                            cleaned.insert(cleaned.end(), pluginBytes.begin() + cpos, pluginBytes.begin() + cpos + recTotal);
                        }
                        cpos += recTotal;
                    }
                }
                uint32_t newGrupSz = static_cast<uint32_t>(cleaned.size() - outGrupStart);
                PatchU32(cleaned, outGrupStart + 4, newGrupSz);
            } else {
                cleaned.insert(cleaned.end(), pluginBytes.begin() + pos, pluginBytes.begin() + pos + sz);
            }
            pos += sz;
        } else {
            size_t recTotal = 24 + static_cast<size_t>(sz);
            if (pos + recTotal > pluginBytes.size()) {
                cleaned.insert(cleaned.end(), pluginBytes.begin() + pos, pluginBytes.end());
                break;
            }
            cleaned.insert(cleaned.end(), pluginBytes.begin() + pos, pluginBytes.begin() + pos + recTotal);
            pos += recTotal;
        }
    }

    if (anyOfstStripped) {
        pluginBytes = std::move(cleaned);
    }
}

bool ForwardStringsForPlugin(const std::wstring& srcPath,
                             const std::string& pluginNameLow,
                             const std::wstring& dstPath,
                             StringDict& dict,
                             bool nonLatinTarget,
                             uint32_t& outStringsForwarded,
                             uint32_t& outTagsPreserved) {
    if (IsWorldGeometryOptimizationPlugin(pluginNameLow)) return false;

    std::vector<uint8_t> buf;
    if (!ReadWholeFileBytes(srcPath, buf)) return false;

    bool localized = false;
    std::vector<std::string> masters;
    size_t firstOff = 0;
    if (!ParseTes4Header(buf, localized, masters, firstOff)) return false;
    if (localized) return false; // Never rewrite a localized master (it reads from .STRINGS natively!)

    std::vector<uint32_t> masterIds;
    masterIds.reserve(masters.size());
    for (const auto& m : masters) masterIds.push_back(dict.InternMaster(m));
    uint32_t selfId = dict.InternMaster(pluginNameLow);

    RewriteCtx ctx;
    ctx.dict           = &dict;
    ctx.masterIds      = &masterIds;
    ctx.selfMasterId   = selfId;
    ctx.nonLatinTarget = nonLatinTarget;

    std::vector<uint8_t> outBuf;
    outBuf.reserve(buf.size() + buf.size() / 8 + 4096);
    outBuf.insert(outBuf.end(), buf.begin(), buf.begin() + firstOff);

    bool modified = RewriteRangeRecursive(buf.data(), firstOff, buf.size(), ctx, outBuf);
    if (!modified || ctx.stringsForwarded == 0) return false;

    // Strip any stale prebaked WRLD -> OFST cell offset tables since record byte offsets shifted!
    StripAllWrldOfstInPlugin(outBuf, firstOff);

    if (!WriteWholeFileBytes(dstPath, outBuf)) return false;
    outStringsForwarded += ctx.stringsForwarded;
    outTagsPreserved    += ctx.sorterTagsPreserved;
    return true;
}

// Mount _StratumStringForwarder at index #0 (VERY TOP) of [root] Data in .stratum
bool MountForwarderLayerAtTop(const std::wstring& profilePath,
                              const std::wstring& gameDataDir,
                              const std::wstring& forwarderDir) {
    std::string raw;
    if (!ReadUtf8File(profilePath, raw)) return false;
    std::wstring dataLow = ToLowerW(gameDataDir);
    std::wstring fwdLow  = ToLowerW(forwarderDir);

    std::ostringstream out;
    std::istringstream iss(raw);
    std::string line;
    bool inDataSec = false;
    bool inserted  = false;

    auto emitFwd = [&]() {
        if (inserted) return;
        out << "layer=" << WideToUtf8(forwarderDir) << "\r\n";
        inserted = true;
    };

    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string t = TrimA(line);
        if (t == "[root]") {
            if (inDataSec && !inserted) emitFwd();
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
            if (lpLow == fwdLow || lpLow.find(L"_stratumstringforwarder") != std::wstring::npos) continue;
            if (!inserted) emitFwd();
            out << line << "\r\n";
            continue;
        }
        out << line << "\r\n";
    }
    if (inDataSec && !inserted) emitFwd();
    return WriteUtf8File(profilePath, out.str());
}

} // namespace

StringForwardResult RunAutoStringForwarder(const std::wstring& profileDir,
                                           const std::wstring& profilePath,
                                           const std::wstring& gameDataDir,
                                           const std::string& engineId,
                                           const std::string& langCode,
                                           const std::wstring& cacheRoot) {
    auto t0 = std::chrono::steady_clock::now();
    StringForwardResult res;
    res.language = langCode.empty() ? "ru" : langCode;

    std::string engLow = ToLowerA(engineId);
    bool isBethesda = (engLow == "fallout4" || engLow == "skyrimse" || engLow == "starfield" || engLow == "falloutnv");
    if (!isBethesda) {
        res.ok = true;
        res.error = "non_bethesda_skip";
        return res;
    }

    auto langSuffixes = GetLangStringSuffixes(res.language);
    bool nonLatin = IsNonLatinTargetLang(res.language);
    StringDict dict;

    // 1. Collect official base game ESMs + DLCs in gameDataDir and load (or cache) their localized string dictionaries!
    std::vector<std::wstring> baseEsms;
    uint64_t baseSigHash = 1469598103934665603ULL;
    if (DirExistsW(gameDataDir)) {
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(ToLongPathW(gameDataDir + L"\\*.esm").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                std::wstring full = gameDataDir + L"\\" + fd.cFileName;
                baseEsms.push_back(full);
                uint64_t fsz = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
                uint64_t mt  = (static_cast<uint64_t>(fd.ftLastWriteTime.dwHighDateTime) << 32) | fd.ftLastWriteTime.dwLowDateTime;
                baseSigHash ^= fsz; baseSigHash *= 1099511628211ULL;
                baseSigHash ^= mt;  baseSigHash *= 1099511628211ULL;
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
    std::sort(baseEsms.begin(), baseEsms.end());

    std::wstring cachePath = cacheRoot.empty()
        ? L""
        : (cacheRoot + L"\\stratum_base_strings_" + Utf8ToWide(engLow) + L"_" + Utf8ToWide(res.language) + L".bin");

    if (!cachePath.empty() && LoadBaseDictCache(cachePath, baseSigHash, dict)) {
        res.baseDictionariesLoaded = static_cast<uint32_t>(baseEsms.size());
    } else if (!baseEsms.empty()) {
        std::unordered_map<std::string, PluginStringTables> strByStem;
        LoadLooseStringsFromDir(gameDataDir, langSuffixes, strByStem);
        // Extract from official .ba2 (Fallout 4 / Starfield) and .bsa (Skyrim SE)
        WIN32_FIND_DATAW fd{};
        HANDLE hBa2 = FindFirstFileW(ToLongPathW(gameDataDir + L"\\*.ba2").c_str(), &fd);
        if (hBa2 != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                std::string low = ToLowerA(WideToUtf8(fd.cFileName));
                if (low.find("textures") != std::string::npos || low.find("voices") != std::string::npos ||
                    low.find("meshes") != std::string::npos || low.find("sounds") != std::string::npos) continue;
                ExtractStringsFromBa2(gameDataDir + L"\\" + fd.cFileName, langSuffixes, strByStem);
            } while (FindNextFileW(hBa2, &fd));
            FindClose(hBa2);
        }
        HANDLE hBsa = FindFirstFileW(ToLongPathW(gameDataDir + L"\\*.bsa").c_str(), &fd);
        if (hBsa != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                std::string low = ToLowerA(WideToUtf8(fd.cFileName));
                if (low.find("textures") != std::string::npos || low.find("voices") != std::string::npos ||
                    low.find("meshes") != std::string::npos || low.find("sounds") != std::string::npos) continue;
                ExtractStringsFromBsa(gameDataDir + L"\\" + fd.cFileName, langSuffixes, strByStem);
            } while (FindNextFileW(hBsa, &fd));
            FindClose(hBsa);
        }

        for (const auto& esmPath : baseEsms) {
            size_t sl = esmPath.find_last_of(L"\\/");
            std::string fnLow = ToLowerA(WideToUtf8(sl == std::wstring::npos ? esmPath : esmPath.substr(sl + 1)));
            std::string stemLow = fnLow.size() > 4 ? fnLow.substr(0, fnLow.size() - 4) : fnLow;
            auto sit = strByStem.find(stemLow);
            const PluginStringTables* tbl = (sit != strByStem.end()) ? &sit->second : nullptr;
            if (IngestPluginIntoDict(esmPath, fnLow, tbl, nonLatin, dict) > 0) {
                res.baseDictionariesLoaded++;
            }
        }
        if (!cachePath.empty() && !dict.entries.empty()) {
            SaveBaseDictCache(cachePath, baseSigHash, dict);
        }
    }

    // 2. Ingest ALL downloaded translation ESP/ESM/ESL files in mods_translations\<lang>\
    //    INCLUDING safely extracting ONLY localized strings from quarantined *.stratum_disabled files
    //    (so outdated/un-ESLified translations STILL donate their Russian strings to fresh ESLified base plugins!)
    std::wstring transLangDir = profileDir + L"\\mods_translations\\" + Utf8ToWide(res.language);
    std::wstring fwdOutDir    = transLangDir + L"\\_StratumStringForwarder";
    if (DirExistsW(transLangDir)) {
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileExW(ToLongPathW(transLangDir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.cFileName[0] == L'.' || !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                std::wstring dName = fd.cFileName;
                if (ToLowerW(dName) == L"_stratumstringforwarder") continue;
                std::wstring fullDir = transLangDir + L"\\" + dName;

                // Load any loose Strings inside this translation folder
                std::unordered_map<std::string, PluginStringTables> localStr;
                LoadLooseStringsFromDir(fullDir, langSuffixes, localStr);

                WIN32_FIND_DATAW f2{};
                HANDLE h2 = FindFirstFileW(ToLongPathW(fullDir + L"\\*").c_str(), &f2);
                if (h2 != INVALID_HANDLE_VALUE) {
                    do {
                        if (f2.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                        std::string fn = WideToUtf8(f2.cFileName);
                        std::string fnLow = ToLowerA(fn);
                        std::string logicalPlugin;
                        if (fnLow.ends_with(".esp") || fnLow.ends_with(".esm") || fnLow.ends_with(".esl")) {
                            logicalPlugin = fnLow;
                        } else if (fnLow.ends_with(".esp.stratum_disabled") ||
                                   fnLow.ends_with(".esm.stratum_disabled") ||
                                   fnLow.ends_with(".esl.stratum_disabled")) {
                            logicalPlugin = fnLow.substr(0, fnLow.size() - 17); // strip ".stratum_disabled"
                        } else {
                            continue;
                        }
                        std::string stemLow = logicalPlugin.size() > 4 ? logicalPlugin.substr(0, logicalPlugin.size() - 4) : logicalPlugin;
                        auto sit = localStr.find(stemLow);
                        const PluginStringTables* tbl = (sit != localStr.end()) ? &sit->second : nullptr;
                        if (IngestPluginIntoDict(fullDir + L"\\" + f2.cFileName, logicalPlugin, tbl, nonLatin, dict) > 0) {
                            res.transDictionariesLoaded++;
                        }
                    } while (FindNextFileW(h2, &f2));
                    FindClose(h2);
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }

    res.totalKnownStrings = static_cast<uint32_t>(dict.entries.size());
    if (dict.entries.empty()) {
        res.ok = true;
        res.elapsedMs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
        return res;
    }

    // 3. Build winning active plugin map from plugins.txt + .stratum layers (EXCLUDING _StratumStringForwarder itself!)
    std::unordered_set<std::string> enabledPlugins;
    {
        std::string ptRaw;
        if (ReadUtf8File(profileDir + L"\\profile\\AppData\\plugins.txt", ptRaw)) {
            std::istringstream iss(ptRaw);
            std::string ln;
            while (std::getline(iss, ln)) {
                std::string t = TrimA(ln);
                if (!t.empty() && t[0] == '*') enabledPlugins.insert(ToLowerA(TrimA(t.substr(1))));
            }
        }
    }

    struct WinningPlugin {
        std::string origName;
        std::string lowerName;
        std::wstring fullPath;
        bool fromTransLayer = false;
    };
    std::unordered_map<std::string, WinningPlugin> winningMap;
    {
        std::string stratRaw;
        if (ReadUtf8File(profilePath, stratRaw)) {
            std::istringstream iss(stratRaw);
            std::string ln;
            bool inData = false;
            std::wstring dataLow = ToLowerW(gameDataDir);
            while (std::getline(iss, ln)) {
                std::string t = TrimA(ln);
                if (t == "[root]") { inData = false; continue; }
                if (t.rfind("virtual=", 0) == 0) {
                    inData = (ToLowerW(Utf8ToWide(TrimA(t.substr(8)))) == dataLow);
                    continue;
                }
                if (!inData || (t.rfind("layer=", 0) != 0 && t.rfind("fork_layer=", 0) != 0)) continue;
                size_t eq = t.find('=');
                std::wstring lp = Utf8ToWide(TrimA(t.substr(eq + 1)));
                std::wstring lpLow = ToLowerW(lp);
                if (lpLow.find(L"_stratumstringforwarder") != std::wstring::npos ||
                    lpLow.find(L"_stratumlightflags") != std::wstring::npos) continue;
                if (!DirExistsW(lp)) continue;
                bool isTrans = (lpLow.find(L"mods_translations") != std::wstring::npos);

                WIN32_FIND_DATAW fd{};
                HANDLE h = FindFirstFileW(ToLongPathW(lp + L"\\*").c_str(), &fd);
                if (h != INVALID_HANDLE_VALUE) {
                    do {
                        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                        std::string fn = WideToUtf8(fd.cFileName);
                        std::string fnLow = ToLowerA(fn);
                        if (!fnLow.ends_with(".esp") && !fnLow.ends_with(".esm") && !fnLow.ends_with(".esl")) continue;
                        if (!enabledPlugins.empty() && !enabledPlugins.count(fnLow)) continue;
                        if (!winningMap.count(fnLow)) {
                            winningMap[fnLow] = WinningPlugin{ fn, fnLow, lp + L"\\" + fd.cFileName, isTrans };
                        }
                    } while (FindNextFileW(h, &fd));
                    FindClose(h);
                }
            }
        }
    }

    // 4. Clean previous _StratumStringForwarder output & rewrite ONLY plugins that gain forwarded localized strings!
    DeleteDirRecW(fwdOutDir);
    EnsureDirectoriesW(fwdOutDir);

    for (const auto& kv : winningMap) {
        const auto& wp = kv.second;
        // Skip plugins already supplied directly by an active translation mod (unless it's a sorter/patch!)
        if (wp.fromTransLayer) continue;
        res.pluginsScanned++;

        std::wstring dst = fwdOutDir + L"\\" + Utf8ToWide(wp.origName);
        uint32_t fwdBefore = res.stringsForwarded;
        if (ForwardStringsForPlugin(wp.fullPath, wp.lowerName, dst, dict, nonLatin, res.stringsForwarded, res.sorterTagsPreserved)) {
            if (res.stringsForwarded > fwdBefore) {
                res.pluginsPatched++;
                res.patchedPlugins.push_back(wp.origName);
            }
        }
    }

    if (res.pluginsPatched > 0) {
        MountForwarderLayerAtTop(profilePath, gameDataDir, fwdOutDir);
        res.outputDir = WideToUtf8(fwdOutDir);
    } else {
        DeleteDirRecW(fwdOutDir);
    }

    // Invalidate any cached CellOffsetGeneratorF4SE .fco files whenever _StratumStringForwarder updates plugin layouts!
    DeleteDirRecW(profileDir + L"\\overwrite\\Data\\CellOffsets");
    DeleteDirRecW(profileDir + L"\\overwrite\\Root\\Data\\CellOffsets");

    res.ok = true;
    res.elapsedMs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
    return res;
}

} // namespace stratum::nexus
