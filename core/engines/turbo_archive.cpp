#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "turbo_archive.h"
#include "engine_doctor.h"
#include "../pack/pack_crypto.h"
#include "../pack/pack_json.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <map>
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

void DeleteDirRecW(const std::wstring& dir) {
    if (!DirExistsW(dir)) return;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(ToLongPathW(dir + L"\\*").c_str(), FindExInfoBasic, &fd,
                                FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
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

bool ReadUtf8W(const std::wstring& path, std::string& out) {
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

bool WriteAllH(HANDLE h, const void* data, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    size_t done = 0;
    while (done < len) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - done, 16 * 1024 * 1024));
        DWORD wr = 0;
        if (!WriteFile(h, p + done, chunk, &wr, nullptr) || wr != chunk) return false;
        done += wr;
    }
    return true;
}

bool WriteUtf8W(const std::wstring& path, const std::string& content) {
    EnsureDirectoriesW(ParentDirW(path));
    HANDLE h = CreateFileW(ToLongPathW(path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool ok = content.empty() || WriteAllH(h, content.data(), content.size());
    CloseHandle(h);
    return ok;
}

uint64_t GetFreeBytesForPathW(const std::wstring& path) {
    std::wstring probe = path;
    while (!probe.empty() && !DirExistsW(probe)) {
        std::wstring par = ParentDirW(probe);
        if (par == probe) break;
        probe = par;
    }
    if (probe.empty()) return 0;
    ULARGE_INTEGER avail{}, total{}, freeB{};
    if (GetDiskFreeSpaceExW(probe.c_str(), &avail, &total, &freeB)) return avail.QuadPart;
    return 0;
}

// Parse Data [root] layers & compute deterministic fingerprint (ignoring _StratumTurboPack itself)
struct DataLayersInfo {
    std::vector<std::wstring> layersHighToLow;
    bool hasTurboLayer = false;
    bool hasTurboHideFile = false;
    std::string fingerprint;
};

DataLayersInfo InspectDataLayers(const std::wstring& profilePath, const std::wstring& gameDataDir) {
    DataLayersInfo info;
    std::string raw;
    if (!ReadUtf8W(profilePath, raw)) return info;
    if (raw.size() >= 3 && (unsigned char)raw[0] == 0xEF && (unsigned char)raw[1] == 0xBB && (unsigned char)raw[2] == 0xBF) {
        raw.erase(0, 3);
    }
    std::wstring dataLow = ToLowerW(gameDataDir);
    std::istringstream iss(raw);
    std::string ln;
    bool inData = false;
    std::ostringstream fpMat;
    while (std::getline(iss, ln)) {
        if (!ln.empty() && ln.back() == '\r') ln.pop_back();
        std::string t = TrimA(ln);
        if (t.empty() || t[0] == '#' || t[0] == ';') continue;
        if (t == "[root]") { inData = false; continue; }
        if (t.rfind("virtual=", 0) == 0) {
            inData = (ToLowerW(Utf8ToWide(TrimA(t.substr(8)))) == dataLow);
            continue;
        }
        if (!inData) continue;
        if (t.rfind("layer=", 0) == 0 || t.rfind("fork_layer=", 0) == 0) {
            std::string val = TrimA(t.substr(t.find('=') + 1));
            std::wstring lw = Utf8ToWide(val);
            std::wstring lwLow = ToLowerW(lw);
            if (lwLow.find(L"_stratumturbopack") != std::wstring::npos) {
                info.hasTurboLayer = true;
                continue;
            }
            info.layersHighToLow.push_back(lw);
            fpMat << t << "\n";
        } else if (t.rfind("hide_file=", 0) == 0) {
            if (ToLowerA(t).find("_stratumturbopack") != std::string::npos) {
                info.hasTurboHideFile = true;
            }
        }
    }
    std::string mat = fpMat.str();
    info.fingerprint = Sha256Bytes(reinterpret_cast<const uint8_t*>(mat.data()), mat.size()).substr(0, 24);
    return info;
}

bool IsAsciiCleanPath(const std::wstring& w, std::string& outAscii) {
    outAscii.clear();
    if (w.empty() || w.size() > 245) return false;
    outAscii.reserve(w.size());
    for (wchar_t c : w) {
        if (c < 0x20 || c > 0x7E) return false;
        outAscii.push_back(static_cast<char>(c == L'/' ? '\\' : c));
    }
    return true;
}

bool IsExcludedTopDir(const std::string& relLow) {
    size_t sl = relLow.find('\\');
    if (sl == std::string::npos) return true; // Never pack top-level Data\* files (.esp, .ba2, .ini, etc.)
    std::string top = relLow.substr(0, sl);
    static const std::unordered_set<std::string> kExcl = {
        "f4se", "skse", "sfse", "mcm", "shadersfx", "enbseries", "reshade-shaders",
        "tools", "calientetools", "bodyslide", "video", "music", "strings",
        "nemesis_engine", "pandora_engine", "dyndolod", "edit scripts",
        "netscriptframework", "grass", "prisma", "platform", "config",
        "fomod", "docs", "readmes", "source", "scripts\\source"
    };
    if (kExcl.count(top)) return true;
    if (relLow.rfind("scripts\\source\\", 0) == 0) return true;
    if (relLow.rfind("interface\\translate_", 0) == 0) return true;
    return false;
}

// Returns: 0 = not eligible, 1 = Main asset, 2 = Texture (.dds)
int ClassifyPackableExt(const std::string& relLow) {
    size_t dot = relLow.rfind('.');
    if (dot == std::string::npos || dot + 1 >= relLow.size()) return 0;
    std::string ext = relLow.substr(dot);
    if (ext == ".dds") return 2;
    static const std::unordered_set<std::string> kMain = {
        ".nif", ".bgsm", ".bgem", ".hkx", ".tri", ".pex",
        ".fuz", ".wav", ".xwm", ".lip", ".btr", ".bto", ".btt", ".uvd", ".lod"
    };
    return kMain.count(ext) ? 1 : 0;
}

struct WinningAsset {
    std::string relAscii;   // original case ASCII relative to Data, backslash separated
    std::string relLow;     // lowercase ASCII relative to Data
    std::wstring diskPath;
    uint32_t fileSize = 0;
    int kind = 0;           // 1 = Main, 2 = DDS Texture
};

// Walk winning read-only mod layers (high -> low) to collect packable loose static assets.
// Skips overwrite\, base game dir, _StratumTurboPack, and any non-ASCII / oversized files.
void CollectWinningPackableAssets(const std::vector<std::wstring>& layersHighToLow,
                                  const std::wstring& overwriteDataDir,
                                  bool includeTextures,
                                  std::vector<WinningAsset>& outMain,
                                  std::vector<WinningAsset>& outTex,
                                  uint32_t& outSkipped) {
    outMain.clear();
    outTex.clear();
    outSkipped = 0;

    std::unordered_set<std::string> seenLower;
    seenLower.reserve(131072);

    // Record anything in Overwrite\Data as already claimed so loose CoW overrides always win!
    std::function<void(const std::wstring&, const std::wstring&, bool)> walkDir;
    walkDir = [&](const std::wstring& physDir, const std::wstring& relPrefix, bool recordOnlyOverwrite) {
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileExW(ToLongPathW(physDir + L"\\*").c_str(), FindExInfoBasic, &fd,
                                    FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            if (fd.cFileName[0] == L'.' &&
                (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
            std::wstring name = fd.cFileName;
            std::wstring childRel = relPrefix.empty() ? name : (relPrefix + L"\\" + name);
            std::wstring childFull = physDir + L"\\" + name;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                // Early prune excluded top-level directories for huge speed boost
                if (relPrefix.empty()) {
                    std::string topAsc;
                    if (IsAsciiCleanPath(name, topAsc)) {
                        std::string probe = ToLowerA(topAsc) + "\\x";
                        if (IsExcludedTopDir(probe)) continue;
                    }
                }
                walkDir(childFull, childRel, recordOnlyOverwrite);
                continue;
            }
            std::string asc;
            if (!IsAsciiCleanPath(childRel, asc)) {
                if (!recordOnlyOverwrite) ++outSkipped;
                continue;
            }
            std::string low = ToLowerA(asc);
            if (!seenLower.insert(low).second) continue; // Higher-priority layer already owns this path!
            if (recordOnlyOverwrite) continue;
            if (IsExcludedTopDir(low)) continue;

            int kind = ClassifyPackableExt(low);
            if (kind == 0) continue;
            if (kind == 2 && !includeTextures) continue;

            uint64_t sz64 = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
            if (sz64 == 0 || sz64 > 512ULL * 1024 * 1024) {
                ++outSkipped;
                continue;
            }
            WinningAsset wa;
            wa.relAscii = std::move(asc);
            wa.relLow   = std::move(low);
            wa.diskPath = std::move(childFull);
            wa.fileSize = static_cast<uint32_t>(sz64);
            wa.kind     = kind;
            if (kind == 1) outMain.push_back(std::move(wa));
            else outTex.push_back(std::move(wa));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    };

    if (!overwriteDataDir.empty() && DirExistsW(overwriteDataDir)) {
        walkDir(overwriteDataDir, L"", true);
    }
    for (const auto& layer : layersHighToLow) {
        if (!DirExistsW(layer)) continue;
        walkDir(layer, L"", false);
    }
}

// Write a minimal 55-byte TES4 ESP-FE plugin (0x0200 Light flag ONLY, NO 0x0001 ESM flag!).
// Placed at the BOTTOM of plugins.txt so its paired .ba2/.bsa archives preserve exact loose-file priority
// while consuming 0 full ESP slots!
bool WriteDummyEspFeW(const std::wstring& path, bool isSkyrimSe) {
    // TES4 header (24 bytes) + HEDR subrecord (6 + 12 = 18 bytes) + CNAM subrecord (6 + 8 = 14 bytes) = 56 bytes
    std::vector<uint8_t> buf;
    buf.reserve(64);
    auto pushU32 = [&](uint32_t v) { uint8_t b[4]; std::memcpy(b, &v, 4); buf.insert(buf.end(), b, b + 4); };
    auto pushU16 = [&](uint16_t v) { uint8_t b[2]; std::memcpy(b, &v, 2); buf.insert(buf.end(), b, b + 2); };
    auto pushF32 = [&](float v)    { uint8_t b[4]; std::memcpy(b, &v, 4); buf.insert(buf.end(), b, b + 4); };
    auto push4   = [&](const char* s) { buf.insert(buf.end(), reinterpret_cast<const uint8_t*>(s), reinterpret_cast<const uint8_t*>(s) + 4); };

    const char* author = "STRATUM"; // 8 bytes with NUL
    const uint32_t dataSize = 18u + 14u; // HEDR(18) + CNAM(14) = 32 bytes
    push4("TES4");
    pushU32(dataSize);
    pushU32(0x00000200u); // ESL Light flag ONLY (stays at bottom of load order!)
    pushU32(0u);          // formID
    pushU32(0u);          // timestamp/vc
    pushU16(isSkyrimSe ? 44u : 131u); // internal version (44 = SSE, 131 = FO4)
    pushU16(0u);

    push4("HEDR");
    pushU16(12u);
    pushF32(isSkyrimSe ? 1.70f : 0.95f);
    pushU32(0u);          // numRecords
    pushU32(0x00000800u); // nextObjectId

    push4("CNAM");
    pushU16(8u);
    buf.insert(buf.end(), reinterpret_cast<const uint8_t*>(author), reinterpret_cast<const uint8_t*>(author) + 8);

    EnsureDirectoriesW(ParentDirW(path));
    HANDLE h = CreateFileW(ToLongPathW(path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool ok = WriteAllH(h, buf.data(), buf.size());
    CloseHandle(h);
    return ok;
}

// Write one Fallout 4 BTDX v1 GNRL .ba2 archive (uncompressed: fast streaming, safe for audio & meshes alike!)
bool WriteBa2GnrlArchiveW(const std::vector<const WinningAsset*>& items,
                          const std::wstring& outPath,
                          uint64_t& outBytesWritten,
                          const std::atomic<bool>* cancelFlag,
                          const std::function<void(uint32_t)>& onFileDone) {
    outBytesWritten = 0;
    if (items.empty()) return false;

    struct EntryMeta {
        uint32_t nameHash = 0;
        uint32_t dirHash  = 0;
        char ext[4]{};
        uint64_t dataOffset = 0;
        uint32_t fileSize = 0;
    };
    std::vector<EntryMeta> metas(items.size());
    uint64_t cursor = 24ULL + static_cast<uint64_t>(items.size()) * 36ULL;
    for (size_t i = 0; i < items.size(); ++i) {
        const std::string& low = items[i]->relLow;
        size_t sl = low.rfind('\\');
        std::string dirPart  = (sl != std::string::npos) ? low.substr(0, sl) : "";
        std::string filePart = (sl != std::string::npos) ? low.substr(sl + 1) : low;
        size_t dot = filePart.rfind('.');
        std::string stemPart = (dot != std::string::npos) ? filePart.substr(0, dot) : filePart;
        std::string extPart  = (dot != std::string::npos && dot + 1 < filePart.size()) ? filePart.substr(dot + 1) : "";

        metas[i].dirHash    = CalcBa2HashA(dirPart);
        metas[i].nameHash   = CalcBa2HashA(stemPart);
        for (size_t k = 0; k < 4 && k < extPart.size(); ++k) metas[i].ext[k] = extPart[k];
        metas[i].dataOffset = cursor;
        metas[i].fileSize   = items[i]->fileSize;
        cursor += items[i]->fileSize;
    }
    uint64_t nameTableOff = cursor;

    EnsureDirectoriesW(ParentDirW(outPath));
    HANDLE hOut = CreateFileW(ToLongPathW(outPath).c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hOut == INVALID_HANDLE_VALUE) return false;

    uint8_t hdr[24]{};
    uint32_t ver = 1u;
    uint32_t cnt = static_cast<uint32_t>(items.size());
    std::memcpy(hdr + 0,  "BTDX", 4);
    std::memcpy(hdr + 4,  &ver, 4);
    std::memcpy(hdr + 8,  "GNRL", 4);
    std::memcpy(hdr + 12, &cnt, 4);
    std::memcpy(hdr + 16, &nameTableOff, 8);

    std::vector<uint8_t> tbl(items.size() * 36ULL, 0);
    for (size_t i = 0; i < items.size(); ++i) {
        uint8_t* e = tbl.data() + i * 36ULL;
        uint32_t flags = 0x00100100u;
        uint32_t packSz = 0u;
        uint32_t align = 0xBAADF00Du;
        std::memcpy(e + 0,  &metas[i].nameHash,   4);
        std::memcpy(e + 4,  metas[i].ext,         4);
        std::memcpy(e + 8,  &metas[i].dirHash,    4);
        std::memcpy(e + 12, &flags,               4);
        std::memcpy(e + 16, &metas[i].dataOffset, 8);
        std::memcpy(e + 24, &packSz,              4);
        std::memcpy(e + 28, &metas[i].fileSize,   4);
        std::memcpy(e + 32, &align,               4);
    }

    bool ok = WriteAllH(hOut, hdr, 24) && WriteAllH(hOut, tbl.data(), tbl.size());
    std::vector<uint8_t> ioBuf(4 * 1024 * 1024);
    for (size_t i = 0; i < items.size() && ok; ++i) {
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) { ok = false; break; }
        HANDLE hIn = CreateFileW(ToLongPathW(items[i]->diskPath).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (hIn == INVALID_HANDLE_VALUE) { ok = false; break; }
        uint32_t rem = items[i]->fileSize;
        while (rem > 0) {
            DWORD want = static_cast<DWORD>(std::min<size_t>(rem, ioBuf.size()));
            DWORD rd = 0;
            if (!ReadFile(hIn, ioBuf.data(), want, &rd, nullptr) || rd != want) { ok = false; break; }
            if (!WriteAllH(hOut, ioBuf.data(), rd)) { ok = false; break; }
            rem -= rd;
        }
        CloseHandle(hIn);
        if (ok && onFileDone) onFileDone(1);
    }

    std::vector<uint8_t> nt;
    if (ok) {
        nt.reserve(items.size() * 48);
        for (const auto* it : items) {
            uint16_t len = static_cast<uint16_t>(it->relAscii.size());
            uint8_t lb[2]; std::memcpy(lb, &len, 2);
            nt.insert(nt.end(), lb, lb + 2);
            nt.insert(nt.end(), it->relAscii.begin(), it->relAscii.end());
        }
        ok = WriteAllH(hOut, nt.data(), nt.size());
    }

    CloseHandle(hOut);
    if (!ok) {
        DeleteFileW(ToLongPathW(outPath).c_str());
        return false;
    }
    outBytesWritten = nameTableOff + nt.size();
    return true;
}

// Parse standard 2D DDS header into BTDX DX10 fields. Returns false for unsupported/exotic DDS (safely left loose!).
struct ParsedDdsMeta {
    uint16_t width = 0, height = 0;
    uint8_t numMips = 1, dxgiFormat = 0;
    uint32_t hdrBytes = 128;
    uint32_t pixelBytes = 0;
};

bool ParseStandardDdsForBa2(const std::wstring& path, uint32_t fileSize, ParsedDdsMeta& out) {
    if (fileSize <= 128) return false;
    HANDLE h = CreateFileW(ToLongPathW(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    uint8_t hdr[148]{};
    DWORD rd = 0;
    bool okRd = ReadFile(h, hdr, static_cast<DWORD>(std::min<uint32_t>(fileSize, 148u)), &rd, nullptr) && rd >= 128;
    CloseHandle(h);
    if (!okRd || std::memcmp(hdr, "DDS ", 4) != 0) return false;

    auto rdU32 = [&](size_t off) { uint32_t v; std::memcpy(&v, hdr + off, 4); return v; };
    uint32_t height  = rdU32(12);
    uint32_t width   = rdU32(16);
    uint32_t mipCnt  = rdU32(28);
    uint32_t pfFlags = rdU32(80);
    uint32_t caps2   = rdU32(112);
    if (width == 0 || height == 0 || width > 16384 || height > 16384) return false;
    if ((caps2 & 0x00200200u) != 0) return false; // Skip cubemaps & volume textures safely!
    if (mipCnt == 0) mipCnt = 1;
    if (mipCnt > 16) return false;

    uint32_t hdrSz = 128;
    uint8_t dxgi = 0;
    if ((pfFlags & 0x4u) != 0) { // DDPF_FOURCC
        if (std::memcmp(hdr + 84, "DXT1", 4) == 0) dxgi = 71;       // BC1_UNORM
        else if (std::memcmp(hdr + 84, "DXT3", 4) == 0) dxgi = 74;  // BC2_UNORM
        else if (std::memcmp(hdr + 84, "DXT5", 4) == 0) dxgi = 77;  // BC3_UNORM
        else if (std::memcmp(hdr + 84, "ATI1", 4) == 0 || std::memcmp(hdr + 84, "BC4U", 4) == 0) dxgi = 80;
        else if (std::memcmp(hdr + 84, "ATI2", 4) == 0 || std::memcmp(hdr + 84, "BC5U", 4) == 0) dxgi = 83;
        else if (std::memcmp(hdr + 84, "DX10", 4) == 0 && rd >= 148 && fileSize > 148) {
            hdrSz = 148;
            uint32_t fmt = rdU32(128);
            uint32_t dim = rdU32(132);
            uint32_t arr = rdU32(140);
            if (dim != 3 || arr != 1 || fmt == 0 || fmt > 115) return false; // 2D non-array only
            dxgi = static_cast<uint8_t>(fmt);
        } else return false;
    } else if ((pfFlags & 0x40u) != 0) { // DDPF_RGB uncompressed
        uint32_t bpp = rdU32(88), rM = rdU32(92), gM = rdU32(96), bM = rdU32(100), aM = rdU32(104);
        if (bpp == 32 && rM == 0x000000FFu && gM == 0x0000FF00u && bM == 0x00FF0000u && aM == 0xFF000000u) dxgi = 28; // R8G8B8A8_UNORM
        else if (bpp == 32 && bM == 0x000000FFu && gM == 0x0000FF00u && rM == 0x00FF0000u && aM == 0xFF000000u) dxgi = 87; // B8G8R8A8_UNORM
        else if (bpp == 32 && bM == 0x000000FFu && gM == 0x0000FF00u && rM == 0x00FF0000u && aM == 0) dxgi = 88; // B8G8R8X8_UNORM
        else return false;
    } else {
        return false;
    }

    out.width = static_cast<uint16_t>(width);
    out.height = static_cast<uint16_t>(height);
    out.numMips = static_cast<uint8_t>(mipCnt);
    out.dxgiFormat = dxgi;
    out.hdrBytes = hdrSz;
    out.pixelBytes = fileSize - hdrSz;
    return out.pixelBytes > 0;
}

bool WriteBa2Dx10ArchiveW(const std::vector<const WinningAsset*>& rawItems,
                          const std::wstring& outPath,
                          std::vector<std::string>& outActuallyPackedLow,
                          uint64_t& outBytesWritten,
                          const std::atomic<bool>* cancelFlag,
                          const std::function<void(uint32_t)>& onFileDone) {
    outBytesWritten = 0;
    struct ValidTex {
        const WinningAsset* asset = nullptr;
        ParsedDdsMeta dds;
        uint32_t nameHash = 0;
        uint32_t dirHash  = 0;
        uint64_t dataOffset = 0;
    };
    std::vector<ValidTex> items;
    items.reserve(rawItems.size());
    for (const auto* wa : rawItems) {
        ParsedDdsMeta dm;
        if (!ParseStandardDdsForBa2(wa->diskPath, wa->fileSize, dm)) continue;
        const std::string& low = wa->relLow;
        size_t sl = low.rfind('\\');
        std::string dirPart  = (sl != std::string::npos) ? low.substr(0, sl) : "";
        std::string filePart = (sl != std::string::npos) ? low.substr(sl + 1) : low;
        size_t dot = filePart.rfind('.');
        std::string stemPart = (dot != std::string::npos) ? filePart.substr(0, dot) : filePart;

        ValidTex vt;
        vt.asset    = wa;
        vt.dds      = dm;
        vt.dirHash  = CalcBa2HashA(dirPart);
        vt.nameHash = CalcBa2HashA(stemPart);
        items.push_back(vt);
    }
    if (items.empty()) return false;

    uint64_t cursor = 24ULL + static_cast<uint64_t>(items.size()) * 48ULL; // 24 texHdr + 1*24 chunkHdr per tex
    for (auto& vt : items) { vt.dataOffset = cursor; cursor += vt.dds.pixelBytes; }
    uint64_t nameTableOff = cursor;

    EnsureDirectoriesW(ParentDirW(outPath));
    HANDLE hOut = CreateFileW(ToLongPathW(outPath).c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hOut == INVALID_HANDLE_VALUE) return false;

    uint8_t hdr[24]{};
    uint32_t ver = 1u;
    uint32_t cnt = static_cast<uint32_t>(items.size());
    std::memcpy(hdr + 0,  "BTDX", 4);
    std::memcpy(hdr + 4,  &ver, 4);
    std::memcpy(hdr + 8,  "DX10", 4);
    std::memcpy(hdr + 12, &cnt, 4);
    std::memcpy(hdr + 16, &nameTableOff, 8);

    std::vector<uint8_t> tbl(items.size() * 48ULL, 0);
    for (size_t i = 0; i < items.size(); ++i) {
        uint8_t* th = tbl.data() + i * 48ULL;
        const auto& vt = items[i];
        uint16_t chHdrLen = 24u;
        std::memcpy(th + 0,  &vt.nameHash,   4);
        th[4] = 'd'; th[5] = 'd'; th[6] = 's'; th[7] = '\0';
        std::memcpy(th + 8,  &vt.dirHash,    4);
        th[12] = 0;
        th[13] = 1; // 1 chunk (full mip chain, uncompressed)
        std::memcpy(th + 14, &chHdrLen,      2);
        std::memcpy(th + 16, &vt.dds.height, 2);
        std::memcpy(th + 18, &vt.dds.width,  2);
        th[20] = vt.dds.numMips;
        th[21] = vt.dds.dxgiFormat;
        th[22] = 0;
        th[23] = 8; // tileMode

        uint8_t* ch = th + 24;
        uint32_t packSz = 0u;
        uint16_t startMip = 0u;
        uint16_t endMip = (vt.dds.numMips > 0) ? static_cast<uint16_t>(vt.dds.numMips - 1) : 0u;
        uint32_t align = 0xBAADF00Du;
        std::memcpy(ch + 0,  &vt.dataOffset,     8);
        std::memcpy(ch + 8,  &packSz,            4);
        std::memcpy(ch + 12, &vt.dds.pixelBytes, 4);
        std::memcpy(ch + 16, &startMip,          2);
        std::memcpy(ch + 18, &endMip,            2);
        std::memcpy(ch + 20, &align,             4);
    }

    bool ok = WriteAllH(hOut, hdr, 24) && WriteAllH(hOut, tbl.data(), tbl.size());
    std::vector<uint8_t> ioBuf(4 * 1024 * 1024);
    for (const auto& vt : items) {
        if (!ok) break;
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) { ok = false; break; }
        HANDLE hIn = CreateFileW(ToLongPathW(vt.asset->diskPath).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (hIn == INVALID_HANDLE_VALUE) { ok = false; break; }
        LARGE_INTEGER seekPos{}; seekPos.QuadPart = vt.dds.hdrBytes;
        SetFilePointerEx(hIn, seekPos, nullptr, FILE_BEGIN);
        uint32_t rem = vt.dds.pixelBytes;
        while (rem > 0) {
            DWORD want = static_cast<DWORD>(std::min<size_t>(rem, ioBuf.size()));
            DWORD rd = 0;
            if (!ReadFile(hIn, ioBuf.data(), want, &rd, nullptr) || rd != want) { ok = false; break; }
            if (!WriteAllH(hOut, ioBuf.data(), rd)) { ok = false; break; }
            rem -= rd;
        }
        CloseHandle(hIn);
        if (ok && onFileDone) onFileDone(1);
    }

    std::vector<uint8_t> nt;
    if (ok) {
        nt.reserve(items.size() * 48);
        for (const auto& vt : items) {
            uint16_t len = static_cast<uint16_t>(vt.asset->relAscii.size());
            uint8_t lb[2]; std::memcpy(lb, &len, 2);
            nt.insert(nt.end(), lb, lb + 2);
            nt.insert(nt.end(), vt.asset->relAscii.begin(), vt.asset->relAscii.end());
        }
        ok = WriteAllH(hOut, nt.data(), nt.size());
    }
    CloseHandle(hOut);
    if (!ok) {
        DeleteFileW(ToLongPathW(outPath).c_str());
        return false;
    }
    for (const auto& vt : items) outActuallyPackedLow.push_back(vt.asset->relLow);
    outBytesWritten = nameTableOff + nt.size();
    return true;
}

// Write one Skyrim SE/AE BSA v105 archive (uncompressed, sorted 64-bit hashes, 24-byte folder records, < 2 GB!)
bool WriteBsa105ArchiveW(const std::vector<const WinningAsset*>& items,
                         const std::wstring& outPath,
                         uint64_t& outBytesWritten,
                         const std::atomic<bool>* cancelFlag,
                         const std::function<void(uint32_t)>& onFileDone) {
    outBytesWritten = 0;
    if (items.empty()) return false;

    struct BsaFileItem {
        const WinningAsset* asset = nullptr;
        std::string fileNameLow;
        uint64_t hash = 0;
        uint32_t offset = 0;
    };
    struct BsaFolder {
        std::string dirLow;
        uint64_t hash = 0;
        std::vector<BsaFileItem> files;
        uint64_t recordBlockOffsetPlusFnl = 0;
    };

    std::unordered_map<std::string, size_t> folderIdxMap;
    std::vector<BsaFolder> folders;
    uint32_t fileFlags = 0;

    for (const auto* it : items) {
        const std::string& low = it->relLow;
        size_t sl = low.rfind('\\');
        std::string dirLow  = (sl != std::string::npos) ? low.substr(0, sl) : "";
        std::string fileLow = (sl != std::string::npos) ? low.substr(sl + 1) : low;
        if (dirLow.empty() || dirLow.size() > 250 || fileLow.empty()) continue;

        size_t dot = fileLow.rfind('.');
        std::string stem = (dot != std::string::npos) ? fileLow.substr(0, dot) : fileLow;
        std::string ext  = (dot != std::string::npos) ? fileLow.substr(dot) : "";

        if (ext == ".nif" || ext == ".tri" || ext == ".hkx" || ext == ".btr" || ext == ".bto") fileFlags |= 0x001u;
        else if (ext == ".dds") fileFlags |= 0x002u;
        else if (ext == ".wav" || ext == ".xwm") fileFlags |= 0x008u;
        else if (ext == ".fuz" || ext == ".lip") fileFlags |= 0x010u;
        else fileFlags |= 0x100u;

        auto mit = folderIdxMap.find(dirLow);
        size_t fi = 0;
        if (mit == folderIdxMap.end()) {
            fi = folders.size();
            folderIdxMap[dirLow] = fi;
            BsaFolder bf;
            bf.dirLow = dirLow;
            bf.hash = CalcBsa105HashA(dirLow, "");
            folders.push_back(std::move(bf));
        } else {
            fi = mit->second;
        }
        BsaFileItem bfi;
        bfi.asset = it;
        bfi.fileNameLow = fileLow;
        bfi.hash = CalcBsa105HashA(stem, ext);
        folders[fi].files.push_back(std::move(bfi));
    }
    if (folders.empty()) return false;

    // Sort folders ascending by 64-bit hash, and files within each folder ascending by 64-bit hash
    std::sort(folders.begin(), folders.end(), [](const BsaFolder& a, const BsaFolder& b) {
        if (a.hash != b.hash) return a.hash < b.hash;
        return a.dirLow < b.dirLow;
    });

    uint32_t totalFiles = 0;
    uint32_t dirNamesLen = 0;
    uint32_t fileNamesLen = 0;
    for (auto& fl : folders) {
        std::sort(fl.files.begin(), fl.files.end(), [](const BsaFileItem& a, const BsaFileItem& b) {
            if (a.hash != b.hash) return a.hash < b.hash;
            return a.fileNameLow < b.fileNameLow;
        });
        totalFiles += static_cast<uint32_t>(fl.files.size());
        dirNamesLen += static_cast<uint32_t>(fl.dirLow.size() + 1); // includes NUL
        for (const auto& f : fl.files) fileNamesLen += static_cast<uint32_t>(f.fileNameLow.size() + 1);
    }

    uint64_t folderRecsStart = 36ULL;
    uint64_t fileBlocksStart = folderRecsStart + static_cast<uint64_t>(folders.size()) * 24ULL;
    uint64_t curBlock = fileBlocksStart;
    for (auto& fl : folders) {
        fl.recordBlockOffsetPlusFnl = curBlock + fileNamesLen;
        curBlock += 1ULL + (fl.dirLow.size() + 1ULL) + static_cast<uint64_t>(fl.files.size()) * 16ULL;
    }
    uint64_t dataStart = curBlock + fileNamesLen;
    uint64_t dataCursor = dataStart;
    for (auto& fl : folders) {
        for (auto& f : fl.files) {
            if (dataCursor + f.asset->fileSize > 0xFFFFFF00ULL) return false; // 32-bit BSA offset safety
            f.offset = static_cast<uint32_t>(dataCursor);
            dataCursor += f.asset->fileSize;
        }
    }

    EnsureDirectoriesW(ParentDirW(outPath));
    HANDLE hOut = CreateFileW(ToLongPathW(outPath).c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hOut == INVALID_HANDLE_VALUE) return false;

    // 1. 36-byte Header
    uint8_t hdr[36]{};
    uint32_t ver = 105u;
    uint32_t dirOff = 36u;
    uint32_t archFlags = 0x00000013u; // IncludeDirNames(0x1) | IncludeFileNames(0x2) | RetainDirNames(0x10), uncompressed!
    uint32_t dirCnt = static_cast<uint32_t>(folders.size());
    std::memcpy(hdr + 0,  "BSA\0", 4);
    std::memcpy(hdr + 4,  &ver, 4);
    std::memcpy(hdr + 8,  &dirOff, 4);
    std::memcpy(hdr + 12, &archFlags, 4);
    std::memcpy(hdr + 16, &dirCnt, 4);
    std::memcpy(hdr + 20, &totalFiles, 4);
    std::memcpy(hdr + 24, &dirNamesLen, 4);
    std::memcpy(hdr + 28, &fileNamesLen, 4);
    std::memcpy(hdr + 32, &fileFlags, 4);

    // 2. Folder Records (24 bytes each in BSA v105)
    std::vector<uint8_t> folderTbl(folders.size() * 24ULL, 0);
    for (size_t i = 0; i < folders.size(); ++i) {
        uint8_t* p = folderTbl.data() + i * 24ULL;
        uint32_t fc = static_cast<uint32_t>(folders[i].files.size());
        uint32_t pad = 0;
        std::memcpy(p + 0,  &folders[i].hash, 8);
        std::memcpy(p + 8,  &fc, 4);
        std::memcpy(p + 12, &pad, 4);
        std::memcpy(p + 16, &folders[i].recordBlockOffsetPlusFnl, 8);
    }

    // 3. File Record Blocks + 4. Flat File Name Table
    std::vector<uint8_t> fileBlocks;
    fileBlocks.reserve(static_cast<size_t>(curBlock - fileBlocksStart));
    std::vector<uint8_t> fileNames;
    fileNames.reserve(fileNamesLen);

    for (const auto& fl : folders) {
        uint8_t lenByte = static_cast<uint8_t>(fl.dirLow.size() + 1);
        fileBlocks.push_back(lenByte);
        fileBlocks.insert(fileBlocks.end(), fl.dirLow.begin(), fl.dirLow.end());
        fileBlocks.push_back(0);
        for (const auto& f : fl.files) {
            uint8_t rec[16]{};
            uint32_t fsz = f.asset->fileSize;
            std::memcpy(rec + 0,  &f.hash, 8);
            std::memcpy(rec + 8,  &fsz, 4);
            std::memcpy(rec + 12, &f.offset, 4);
            fileBlocks.insert(fileBlocks.end(), rec, rec + 16);

            fileNames.insert(fileNames.end(), f.fileNameLow.begin(), f.fileNameLow.end());
            fileNames.push_back(0);
        }
    }

    bool ok = WriteAllH(hOut, hdr, 36) &&
              WriteAllH(hOut, folderTbl.data(), folderTbl.size()) &&
              WriteAllH(hOut, fileBlocks.data(), fileBlocks.size()) &&
              WriteAllH(hOut, fileNames.data(), fileNames.size());

    std::vector<uint8_t> ioBuf(4 * 1024 * 1024);
    for (const auto& fl : folders) {
        for (const auto& f : fl.files) {
            if (!ok) break;
            if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) { ok = false; break; }
            HANDLE hIn = CreateFileW(ToLongPathW(f.asset->diskPath).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                     nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (hIn == INVALID_HANDLE_VALUE) { ok = false; break; }
            uint32_t rem = f.asset->fileSize;
            while (rem > 0) {
                DWORD want = static_cast<DWORD>(std::min<size_t>(rem, ioBuf.size()));
                DWORD rd = 0;
                if (!ReadFile(hIn, ioBuf.data(), want, &rd, nullptr) || rd != want) { ok = false; break; }
                if (!WriteAllH(hOut, ioBuf.data(), rd)) { ok = false; break; }
                rem -= rd;
            }
            CloseHandle(hIn);
            if (ok && onFileDone) onFileDone(1);
        }
    }

    CloseHandle(hOut);
    if (!ok) {
        DeleteFileW(ToLongPathW(outPath).c_str());
        return false;
    }
    outBytesWritten = dataCursor;
    return true;
}

// Strip all existing _StratumTurboPack references from .stratum, plugins.txt, loadorder.txt
bool StripTurboFromProfileFiles(const std::wstring& profileDir,
                                const std::wstring& profilePath,
                                const std::wstring& gameDataDir) {
    // 1. Clean plugins.txt & loadorder.txt
    for (const wchar_t* fn : { L"plugins.txt", L"loadorder.txt" }) {
        std::wstring p = profileDir + L"\\profile\\AppData\\" + fn;
        std::string raw;
        if (!ReadUtf8W(p, raw)) continue;
        std::ostringstream out;
        std::istringstream iss(raw);
        std::string ln;
        bool changed = false;
        while (std::getline(iss, ln)) {
            if (!ln.empty() && ln.back() == '\r') ln.pop_back();
            std::string t = ToLowerA(TrimA(ln));
            if (t.find("stratumturbo_") != std::string::npos) {
                changed = true;
                continue;
            }
            out << ln << "\r\n";
        }
        if (changed) WriteUtf8W(p, out.str());
    }

    // 2. Clean .stratum config
    std::string sRaw;
    if (!ReadUtf8W(profilePath, sRaw)) return false;
    std::wstring dataLow = ToLowerW(gameDataDir);
    std::ostringstream sOut;
    std::istringstream iss(sRaw);
    std::string ln;
    bool inData = false;
    bool changed = false;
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
            std::string tl = ToLowerA(t);
            if ((tl.rfind("layer=", 0) == 0 || tl.rfind("hide_file=", 0) == 0) &&
                tl.find("_stratumturbopack") != std::string::npos) {
                changed = true;
                continue;
            }
        }
        sOut << ln << "\r\n";
    }
    return changed ? WriteUtf8W(profilePath, sOut.str()) : true;
}

} // namespace

// ==================== PUBLIC HASHES ====================

uint32_t CalcBa2HashA(const std::string& s) {
    static const std::array<uint32_t, 256> kCrc = []() {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            t[i] = c;
        }
        return t;
    }();
    uint32_t crc = 0;
    for (unsigned char ch : s) {
        if (ch == '/') ch = '\\';
        else if (ch >= 'A' && ch <= 'Z') ch = static_cast<unsigned char>(ch - 'A' + 'a');
        crc = (crc >> 8) ^ kCrc[(crc ^ ch) & 0xFFu];
    }
    return crc;
}

uint64_t CalcBsa105HashA(const std::string& stemIn, const std::string& extIn) {
    std::string stem = ToLowerA(stemIn);
    for (char& c : stem) if (c == '/') c = '\\';
    std::string ext = ToLowerA(extIn);
    size_t len = stem.size();
    if (len == 0) return 0;

    uint32_t h1 = static_cast<uint8_t>(stem[len - 1])
                | ((len > 2 ? static_cast<uint32_t>(static_cast<uint8_t>(stem[len - 2])) : 0u) << 8)
                | (static_cast<uint32_t>(len) << 16)
                | (static_cast<uint32_t>(static_cast<uint8_t>(stem[0])) << 24);
    if (ext == ".kf")       h1 |= 0x80u;
    else if (ext == ".nif") h1 |= 0x8000u;
    else if (ext == ".dds") h1 |= 0x8080u;
    else if (ext == ".wav") h1 |= 0x80000000u;

    uint32_t h2 = 0;
    for (size_t i = 1; i + 2 < len; ++i) h2 = h2 * 0x1003Fu + static_cast<uint8_t>(stem[i]);
    uint32_t h3 = 0;
    for (size_t i = 0; i < ext.size(); ++i) h3 = h3 * 0x1003Fu + static_cast<uint8_t>(ext[i]);
    return (static_cast<uint64_t>(h2 + h3) << 32) | h1;
}

// ==================== INSPECT / BUILD / CLEAR ====================

TurboArchiveStatus InspectTurboArchiveStatus(const std::wstring& profileDir,
                                             const std::wstring& profilePath,
                                             const std::wstring& gameDataDir,
                                             const std::string& engineId,
                                             bool scanLoose) {
    TurboArchiveStatus st;
    st.engineId = ToLowerA(engineId);
    st.applicable = (st.engineId == "fallout4" || st.engineId == "skyrimse");
    st.archiveFormat = (st.engineId == "fallout4") ? "BA2 (BTDX v1)" : (st.engineId == "skyrimse" ? "BSA (v105)" : "");
    st.freeDiskBytes = GetFreeBytesForPathW(profileDir);
    if (!st.applicable) { st.ok = true; return st; }

    DataLayersInfo dli = InspectDataLayers(profilePath, gameDataDir);
    std::wstring manifestPath = profileDir + L"\\mods_patches\\_StratumTurboPack\\turbo_manifest.json";
    std::string mRaw;
    if (dli.hasTurboLayer && dli.hasTurboHideFile && ReadUtf8W(manifestPath, mRaw)) {
        JsonValue mv; std::string jErr;
        if (ParseJson(mRaw, mv, jErr) && mv.isObject()) {
            st.active = true;
            if (auto* v = mv.get("packedFiles")) st.packedFiles = static_cast<uint32_t>(v->asUint64(0));
            if (auto* v = mv.get("archivesCreated")) st.archivesCreated = static_cast<uint32_t>(v->asUint64(0));
            if (auto* v = mv.get("packedBytes")) st.packedBytes = v->asUint64(0);
            if (auto* v = mv.get("includeTextures"); v && v->isBool()) st.includeTextures = v->asBool();
            if (auto* v = mv.get("layerFingerprint"); v && v->isString()) {
                st.stale = (v->asString() != dli.fingerprint);
            }
        }
    }

    if (scanLoose) {
        std::vector<WinningAsset> mainA, texA;
        uint32_t skipped = 0;
        CollectWinningPackableAssets(dli.layersHighToLow, profileDir + L"\\overwrite\\Data", true, mainA, texA, skipped);
        st.looseMainFiles = static_cast<uint32_t>(mainA.size());
        for (const auto& a : mainA) st.looseMainBytes += a.fileSize;
        st.looseTexFiles = static_cast<uint32_t>(texA.size());
        for (const auto& a : texA) st.looseTexBytes += a.fileSize;
    }

    st.ok = true;
    return st;
}

TurboArchiveBuildResult BuildTurboArchivePack(const std::wstring& profileDir,
                                              const std::wstring& profilePath,
                                              const std::wstring& gameDataDir,
                                              const std::string& engineId,
                                              const TurboArchiveBuildOptions& opts,
                                              const TurboProgressCb& progressCb,
                                              const std::atomic<bool>* cancelFlag) {
    auto t0 = std::chrono::steady_clock::now();
    TurboArchiveBuildResult res;
    std::string engLow = ToLowerA(engineId);
    bool isFo4 = (engLow == "fallout4");
    bool isSse = (engLow == "skyrimse");
    if (!isFo4 && !isSse) {
        res.error = "unsupported_engine";
        return res;
    }

    auto emitProg = [&](uint32_t done, uint32_t total, const std::string& phase) {
        if (progressCb) progressCb(done, total, phase);
    };

    // Always clean any prior Turbo Pack first so layer & limit scans are accurate
    emitProg(0, 100, "scanning");
    ClearTurboArchivePack(profileDir, profilePath, gameDataDir);

    DataLayersInfo dli = InspectDataLayers(profilePath, gameDataDir);
    std::vector<WinningAsset> mainAssets, texAssets;
    CollectWinningPackableAssets(dli.layersHighToLow, profileDir + L"\\overwrite\\Data",
                                 opts.includeTextures, mainAssets, texAssets, res.skippedFiles);

    if (mainAssets.empty() && texAssets.empty()) {
        res.error = "no_packable_loose_assets";
        res.status = InspectTurboArchiveStatus(profileDir, profilePath, gameDataDir, engLow, false);
        return res;
    }

    // Check disk space guardrail
    uint64_t estBytes = 0;
    for (const auto& a : mainAssets) estBytes += a.fileSize;
    for (const auto& a : texAssets)  estBytes += a.fileSize;
    uint64_t freeBytes = GetFreeBytesForPathW(profileDir);
    if (freeBytes < estBytes + opts.minFreeMarginBytes) {
        double needGb = static_cast<double>(estBytes + opts.minFreeMarginBytes) / (1024.0 * 1024.0 * 1024.0);
        double freeGb = static_cast<double>(freeBytes) / (1024.0 * 1024.0 * 1024.0);
        char buf[160];
        std::snprintf(buf, sizeof(buf), "insufficient_disk_space: need %.1f GB (with 10 GB margin), free %.1f GB", needGb, freeGb);
        res.error = buf;
        res.status = InspectTurboArchiveStatus(profileDir, profilePath, gameDataDir, engLow, false);
        return res;
    }

    // Check Fallout 4 BA2 slot budget when no native F4SE unlocker is present
    uint32_t maxMainArchives = 64;
    uint32_t maxTexArchives  = 64;
    if (isFo4) {
        EngineLimitsReport lim = InspectEngineLimits(profileDir, profilePath, gameDataDir, engLow);
        if (!lim.hasNativeBa2Unlocker) {
            maxMainArchives = (lim.ba2MainCount < 250) ? (250 - lim.ba2MainCount) : 0;
            maxTexArchives  = (lim.ba2TexCount  < 250) ? (250 - lim.ba2TexCount)  : 0;
            if (maxMainArchives == 0 && (!opts.includeTextures || maxTexArchives == 0)) {
                res.error = "ba2_limit_reached_without_unlocker";
                res.status = InspectTurboArchiveStatus(profileDir, profilePath, gameDataDir, engLow, false);
                return res;
            }
        }
    }

    uint64_t chunkCap = opts.maxChunkBytes;
    if (chunkCap == 0) chunkCap = isFo4 ? (3500ULL * 1024 * 1024) : (1700ULL * 1024 * 1024);
    if (isSse && chunkCap > 1800ULL * 1024 * 1024) chunkCap = 1800ULL * 1024 * 1024; // 32-bit BSA offset guard!

    auto splitIntoChunks = [&](const std::vector<WinningAsset>& list, uint32_t maxChunks) {
        std::vector<std::vector<const WinningAsset*>> chunks;
        if (list.empty() || maxChunks == 0) return chunks;
        std::vector<const WinningAsset*> cur;
        uint64_t curSz = 0;
        for (const auto& a : list) {
            if (!cur.empty() && (curSz + a.fileSize > chunkCap || cur.size() >= 65000)) {
                if (chunks.size() + 1 >= maxChunks) break;
                chunks.push_back(std::move(cur));
                cur.clear();
                curSz = 0;
            }
            cur.push_back(&a);
            curSz += a.fileSize;
        }
        if (!cur.empty() && chunks.size() < maxChunks) chunks.push_back(std::move(cur));
        return chunks;
    };

    auto mainChunks = splitIntoChunks(mainAssets, maxMainArchives);
    auto texChunks  = splitIntoChunks(texAssets,  maxTexArchives);

    uint32_t totalToPack = 0;
    for (const auto& c : mainChunks) totalToPack += static_cast<uint32_t>(c.size());
    for (const auto& c : texChunks)  totalToPack += static_cast<uint32_t>(c.size());

    std::wstring turboDir = profileDir + L"\\mods_patches\\_StratumTurboPack";
    EnsureDirectoriesW(turboDir);

    std::vector<std::string> createdEsps;
    std::vector<std::string> packedWhiteoutsLow;
    packedWhiteoutsLow.reserve(totalToPack);

    uint32_t doneFiles = 0;
    auto onOneFile = [&](uint32_t n) {
        doneFiles += n;
        if ((doneFiles & 255u) == 0u || doneFiles == totalToPack) {
            emitProg(doneFiles, totalToPack, "packing");
        }
    };

    size_t pairCount = std::max(mainChunks.size(), texChunks.size());
    bool ok = true;
    for (size_t idx = 0; idx < pairCount && ok; ++idx) {
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) { ok = false; res.error = "cancelled"; break; }
        char stemBuf[32];
        std::snprintf(stemBuf, sizeof(stemBuf), "StratumTurbo_%02zu", idx + 1);
        std::string stem = stemBuf;
        std::wstring stemW = Utf8ToWide(stem);
        bool wroteAnyForStem = false;

        if (idx < mainChunks.size() && !mainChunks[idx].empty()) {
            uint64_t written = 0;
            if (isFo4) {
                std::wstring outBa2 = turboDir + L"\\" + stemW + L" - Main.ba2";
                if (!WriteBa2GnrlArchiveW(mainChunks[idx], outBa2, written, cancelFlag, onOneFile)) {
                    ok = false; res.error = "write_ba2_main_failed"; break;
                }
            } else {
                std::wstring outBsa = turboDir + L"\\" + stemW + L".bsa";
                if (!WriteBsa105ArchiveW(mainChunks[idx], outBsa, written, cancelFlag, onOneFile)) {
                    ok = false; res.error = "write_bsa_main_failed"; break;
                }
            }
            for (const auto* wa : mainChunks[idx]) packedWhiteoutsLow.push_back(wa->relLow);
            res.mainFilesPacked += static_cast<uint32_t>(mainChunks[idx].size());
            res.archivesCreated++;
            res.totalBytesWritten += written;
            wroteAnyForStem = true;
        }

        if (ok && idx < texChunks.size() && !texChunks[idx].empty()) {
            uint64_t written = 0;
            if (isFo4) {
                std::wstring outBa2 = turboDir + L"\\" + stemW + L" - Textures.ba2";
                std::vector<std::string> packedTexLow;
                if (WriteBa2Dx10ArchiveW(texChunks[idx], outBa2, packedTexLow, written, cancelFlag, onOneFile)) {
                    for (auto& lp : packedTexLow) packedWhiteoutsLow.push_back(std::move(lp));
                    res.texFilesPacked += static_cast<uint32_t>(packedTexLow.size());
                    res.archivesCreated++;
                    res.totalBytesWritten += written;
                    wroteAnyForStem = true;
                }
            } else {
                std::wstring outBsa = turboDir + L"\\" + stemW + L" - Textures.bsa";
                if (!WriteBsa105ArchiveW(texChunks[idx], outBsa, written, cancelFlag, onOneFile)) {
                    ok = false; res.error = "write_bsa_tex_failed"; break;
                }
                for (const auto* wa : texChunks[idx]) packedWhiteoutsLow.push_back(wa->relLow);
                res.texFilesPacked += static_cast<uint32_t>(texChunks[idx].size());
                res.archivesCreated++;
                res.totalBytesWritten += written;
                wroteAnyForStem = true;
            }
        }

        if (ok && wroteAnyForStem) {
            std::wstring outEsp = turboDir + L"\\" + stemW + L".esp";
            if (!WriteDummyEspFeW(outEsp, isSse)) {
                ok = false; res.error = "write_dummy_esp_failed"; break;
            }
            createdEsps.push_back(stem + ".esp");
        }
    }

    if (!ok || createdEsps.empty()) {
        DeleteDirRecW(turboDir);
        if (res.error.empty()) res.error = "no_archives_created";
        res.status = InspectTurboArchiveStatus(profileDir, profilePath, gameDataDir, engLow, false);
        return res;
    }

    // Write whiteout list file (loaded cleanly by StratumRun hide_file= into zero-copy SHM v2!)
    emitProg(totalToPack, totalToPack, "wiring");
    std::wstring whiteoutPath = turboDir + L"\\turbo_whiteouts.txt";
    {
        std::ostringstream wout;
        wout << "# STRATUM Turbo Archive Compiler whiteouts (auto-generated, non-destructive)\r\n";
        for (const auto& lp : packedWhiteoutsLow) wout << lp << "\r\n";
        if (!WriteUtf8W(whiteoutPath, wout.str())) {
            DeleteDirRecW(turboDir);
            res.error = "write_whiteout_file_failed";
            return res;
        }
    }

    res.packedFiles = static_cast<uint32_t>(packedWhiteoutsLow.size());

    // Write manifest JSON
    {
        JsonValue::Object mv;
        mv["engineId"]         = engLow;
        mv["archiveFormat"]    = isFo4 ? "BA2 (BTDX v1)" : "BSA (v105)";
        mv["packedFiles"]      = static_cast<uint64_t>(res.packedFiles);
        mv["mainFilesPacked"]  = static_cast<uint64_t>(res.mainFilesPacked);
        mv["texFilesPacked"]   = static_cast<uint64_t>(res.texFilesPacked);
        mv["archivesCreated"]  = static_cast<uint64_t>(res.archivesCreated);
        mv["packedBytes"]      = res.totalBytesWritten;
        mv["includeTextures"]  = opts.includeTextures;
        mv["layerFingerprint"] = dli.fingerprint;
        WriteUtf8W(turboDir + L"\\turbo_manifest.json", SerializeJson(mv, 2));
    }

    // Wire _StratumTurboPack layer + hide_file= into .stratum Data [root]
    {
        std::string sRaw;
        if (ReadUtf8W(profilePath, sRaw)) {
            std::wstring dataLow = ToLowerW(gameDataDir);
            std::ostringstream sOut;
            std::istringstream iss(sRaw);
            std::string ln;
            bool inData = false;
            bool inserted = false;
            auto emitTurbo = [&]() {
                if (inserted) return;
                sOut << "layer=" << WideToUtf8(turboDir) << "\r\n";
                sOut << "hide_file=" << WideToUtf8(whiteoutPath) << "\r\n";
                inserted = true;
            };
            while (std::getline(iss, ln)) {
                if (!ln.empty() && ln.back() == '\r') ln.pop_back();
                std::string t = TrimA(ln);
                if (t == "[root]") {
                    if (inData && !inserted) emitTurbo();
                    inData = false;
                    sOut << ln << "\r\n";
                    continue;
                }
                if (t.rfind("virtual=", 0) == 0) {
                    inData = (ToLowerW(Utf8ToWide(TrimA(t.substr(8)))) == dataLow);
                    sOut << ln << "\r\n";
                    continue;
                }
                if (inData && t.rfind("layer=", 0) == 0 && !inserted) {
                    emitTurbo();
                }
                sOut << ln << "\r\n";
            }
            if (inData && !inserted) emitTurbo();
            WriteUtf8W(profilePath, sOut.str());
        }
    }

    // Append StratumTurbo_NN.esp at the VERY BOTTOM of plugins.txt & loadorder.txt (exact loose-file priority!)
    for (const wchar_t* fn : { L"plugins.txt", L"loadorder.txt" }) {
        std::wstring p = profileDir + L"\\profile\\AppData\\" + fn;
        std::string raw;
        ReadUtf8W(p, raw);
        bool starPrefix = (std::wstring(fn) == L"plugins.txt");
        if (!raw.empty() && raw.back() != '\n') raw += "\r\n";
        for (const auto& esp : createdEsps) {
            raw += (starPrefix ? "*" : "") + esp + "\r\n";
        }
        WriteUtf8W(p, raw);
    }

    auto t1 = std::chrono::steady_clock::now();
    res.elapsedSec = std::chrono::duration<double>(t1 - t0).count();
    res.ok = true;
    res.status = InspectTurboArchiveStatus(profileDir, profilePath, gameDataDir, engLow, false);
    emitProg(totalToPack, totalToPack, "done");
    return res;
}

bool ClearTurboArchivePack(const std::wstring& profileDir,
                           const std::wstring& profilePath,
                           const std::wstring& gameDataDir) {
    StripTurboFromProfileFiles(profileDir, profilePath, gameDataDir);
    DeleteDirRecW(profileDir + L"\\mods_patches\\_StratumTurboPack");
    return true;
}

} // namespace stratum::engines
