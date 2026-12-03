#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include "wabbajack_importer.h"
#include "nexus_client.h"
#include "../engines/engine_adapter.h"
#include "../engines/runtime_guard.h"
#include "../pack/pack_crypto.h"
#include "../pack/pack_json.h"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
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
    std::string o = s;
    for (char& c : o) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return o;
}

bool FileExistsLocalW(const std::wstring& p) {
    DWORD a = GetFileAttributesW(ToLongPathW(p).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool DirExistsLocalW(const std::wstring& p) {
    DWORD a = GetFileAttributesW(ToLongPathW(p).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

uint64_t FileSizeLocalW(const std::wstring& p) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(ToLongPathW(p).c_str(), GetFileExInfoStandard, &fad)) return 0;
    return (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
}

void DeleteDirRecursiveLocalW(const std::wstring& dir) {
    if (!DirExistsLocalW(dir)) return;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(ToLongPathW(dir + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.cFileName[0] == L'.') continue;
            std::wstring full = dir + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) DeleteDirRecursiveLocalW(full);
            else {
                SetFileAttributesW(ToLongPathW(full).c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(ToLongPathW(full).c_str());
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(ToLongPathW(dir).c_str());
}

std::string SanitizeSlugA(const std::string& raw, const std::string& fallback) {
    std::string out;
    for (unsigned char c : raw) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-') out.push_back(static_cast<char>(c));
        else if (c >= 'A' && c <= 'Z') out.push_back(static_cast<char>(c - 'A' + 'a'));
        else if (c == ' ' || c == '.') {
            if (!out.empty() && out.back() != '_') out.push_back('_');
        }
    }
    while (!out.empty() && out.back() == '_') out.pop_back();
    if (out.size() > 40) out.resize(40);
    return out.empty() ? fallback : out;
}

std::string ReplaceAllA(std::string s, const std::string& from, const std::string& to) {
    if (from.empty()) return s;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

std::string GetJsonStr(const JsonValue& obj, const char* key) {
    auto* v = obj.get(key);
    return (v && v->isString()) ? v->asString() : "";
}

uint64_t GetJsonU64(const JsonValue& obj, const char* key) {
    auto* v = obj.get(key);
    if (!v) return 0;
    if (v->isString()) {
        try { return std::stoull(v->asString()); } catch (...) { return 0; }
    }
    return v->asUint64();
}

// Run hidden tar.exe or 7z.exe command and wait for exit
bool RunHiddenProcessW(const std::wstring& cmdLine) {
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> buf(cmdLine.begin(), cmdLine.end());
    buf.push_back(L'\0');
    if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        return false;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code == 0;
}

std::wstring Find7zOrTarW(bool& outIs7z) {
    static const wchar_t* k7zCands[] = {
        L"C:\\Program Files\\7-Zip\\7z.exe",
        L"C:\\Program Files (x86)\\7-Zip\\7z.exe",
        L"D:\\StratumWorkspace\\tools\\7z.exe"
    };
    for (const wchar_t* c : k7zCands) {
        if (FileExistsLocalW(c)) { outIs7z = true; return c; }
    }
    outIs7z = false;
    return L"tar.exe";
}

// Fast targeted extraction of ONLY `modlist` JSON from a .wabbajack ZIP container (sub-second even for 200 MB packages!)
bool ExtractSingleMemberFromZip(const std::wstring& zipPath, const std::wstring& memberName, const std::wstring& outDir) {
    EnsureDirectoriesW(outDir);
    bool is7z = false;
    std::wstring tool = Find7zOrTarW(is7z);
    if (is7z) {
        std::wstring cmd = L"\"" + tool + L"\" e -y \"" + zipPath + L"\" \"" + memberName + L"\" -o\"" + outDir + L"\"";
        if (RunHiddenProcessW(cmd) && FileExistsLocalW(outDir + L"\\" + memberName)) return true;
    }
    std::wstring tarCmd = L"tar.exe -xf \"" + zipPath + L"\" -C \"" + outDir + L"\" \"" + memberName + L"\"";
    if (RunHiddenProcessW(tarCmd) && FileExistsLocalW(outDir + L"\\" + memberName)) return true;
    return false;
}

// Read entire binary file cleanly (supports large 300 MB+ Wabbajack modlist JSONs!)
bool ReadLargeUtf8FileW(const std::wstring& path, std::string& out) {
    out.clear();
    HANDLE h = CreateFileW(ToLongPathW(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > (768LL * 1024 * 1024)) {
        CloseHandle(h);
        return false;
    }
    out.resize(static_cast<size_t>(sz.QuadPart));
    size_t got = 0;
    while (got < out.size()) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(out.size() - got, 64ULL * 1024 * 1024));
        DWORD rd = 0;
        if (!ReadFile(h, out.data() + got, chunk, &rd, nullptr) || rd == 0) {
            CloseHandle(h);
            out.clear();
            return false;
        }
        got += rd;
    }
    CloseHandle(h);
    if (out.size() >= 3 && static_cast<unsigned char>(out[0]) == 0xEF &&
        static_cast<unsigned char>(out[1]) == 0xBB && static_cast<unsigned char>(out[2]) == 0xBF) {
        out.erase(0, 3);
    }
    return true;
}

bool CopyOrHardlinkFileW(const std::wstring& src, const std::wstring& dst) {
    EnsureDirectoriesW(ParentDirW(dst));
    std::wstring dstLong = ToLongPathW(dst);
    std::wstring srcLong = ToLongPathW(src);
    DeleteFileW(dstLong.c_str());
    if (CreateHardLinkW(dstLong.c_str(), srcLong.c_str(), nullptr)) return true;
    return CopyFileW(srcLong.c_str(), dstLong.c_str(), FALSE) != FALSE;
}

// Case-insensitive relative file resolution inside an extracted archive staging directory
bool FindFileInsensitiveW(const std::wstring& baseDir, const std::wstring& relPath, std::wstring& outFull) {
    std::wstring cleanRel = relPath;
    for (wchar_t& c : cleanRel) if (c == L'/') c = L'\\';
    while (!cleanRel.empty() && cleanRel.front() == L'\\') cleanRel.erase(cleanRel.begin());
    std::wstring direct = baseDir + L"\\" + cleanRel;
    if (FileExistsLocalW(direct)) {
        outFull = direct;
        return true;
    }
    // Walk component-by-component case-insensitively (Win32 NTFS is usually CI, handles quirky slash/whitespace edge cases)
    std::wstring cur = baseDir;
    size_t pos = 0;
    while (pos < cleanRel.size()) {
        size_t sl = cleanRel.find(L'\\', pos);
        std::wstring seg = (sl == std::wstring::npos) ? cleanRel.substr(pos) : cleanRel.substr(pos, sl - pos);
        pos = (sl == std::wstring::npos) ? cleanRel.size() : sl + 1;
        if (seg.empty()) continue;
        std::wstring segLow = ToLowerW(seg);
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(ToLongPathW(cur + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return false;
        bool matched = false;
        do {
            if (ToLowerW(fd.cFileName) == segLow) {
                cur += L"\\" + std::wstring(fd.cFileName);
                matched = true;
                break;
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        if (!matched) return false;
    }
    if (FileExistsLocalW(cur)) {
        outFull = cur;
        return true;
    }
    return false;
}

// Parse .wabbajack modlist JSON (shared by Inspect & Install)
bool ParseWabbajackModlistJson(const JsonValue& root,
                               const std::wstring& wjPath,
                               const std::wstring& optionalDownloadsDir,
                               WabbajackModlistInfo& outInfo) {
    outInfo = WabbajackModlistInfo{};
    outInfo.filePath         = wjPath;
    outInfo.name             = GetJsonStr(root, "Name");
    outInfo.author           = GetJsonStr(root, "Author");
    outInfo.version          = GetJsonStr(root, "Version");
    outInfo.description      = GetJsonStr(root, "Description");
    outInfo.website          = GetJsonStr(root, "Website");
    outInfo.readme           = GetJsonStr(root, "Readme");
    outInfo.wabbajackVersion = GetJsonStr(root, "WabbajackVersion");
    outInfo.wabbajackGame    = GetJsonStr(root, "GameType");
    outInfo.engineId         = WabbajackGameToEngineId(outInfo.wabbajackGame);

    if (outInfo.name.empty()) {
        size_t sl = wjPath.find_last_of(L"\\/");
        std::wstring bn = (sl == std::wstring::npos) ? wjPath : wjPath.substr(sl + 1);
        if (ToLowerW(bn).ends_with(L".wabbajack")) bn.resize(bn.size() - 10);
        outInfo.name = WideToUtf8(bn);
    }

    // Parse Archives[]
    if (auto* arr = root.get("Archives"); arr && arr->isArray()) {
        outInfo.archives.reserve(arr->asArray().size());
        for (const auto& a : arr->asArray()) {
            if (!a.isObject()) continue;
            WabbajackArchiveInfo ai;
            ai.hashBase64 = GetJsonStr(a, "Hash");
            ai.name       = GetJsonStr(a, "Name");
            ai.sizeBytes  = GetJsonU64(a, "Size");
            auto* st = a.get("State");
            if (st && st->isObject()) {
                std::string tp = ToLowerA(GetJsonStr(*st, "$type"));
                if (tp.find("nexus") != std::string::npos) {
                    ai.sourceType  = "nexus";
                    std::string gn = GetJsonStr(*st, "GameName");
                    std::string eid = gn.empty() ? outInfo.engineId : WabbajackGameToEngineId(gn);
                    ai.nexusDomain = EngineIdToNexusDomain(eid);
                    ai.nexusModId  = GetJsonU64(*st, "ModID");
                    ai.nexusFileId = GetJsonU64(*st, "FileID");
                    ai.modName     = GetJsonStr(*st, "Name");
                    ai.version     = GetJsonStr(*st, "Version");
                    if (ai.modName.empty()) ai.modName = ai.name;
                    outInfo.nexusArchiveCount++;
                    outInfo.totalDownloadBytes += ai.sizeBytes;
                } else if (tp.find("gamefilesource") != std::string::npos) {
                    ai.sourceType  = "game_file";
                    ai.gameFileRel = GetJsonStr(*st, "GameFile");
                    ai.gameVersion = GetJsonStr(*st, "GameVersion");
                    if (outInfo.expectedGameVersion.empty() && !ai.gameVersion.empty()) {
                        outInfo.expectedGameVersion = ai.gameVersion;
                    }
                    outInfo.gameFileCount++;
                } else if (tp.find("wabbajackcdn") != std::string::npos) {
                    ai.sourceType = "wabbajack_cdn";
                    ai.url        = GetJsonStr(*st, "Url");
                    outInfo.cdnArchiveCount++;
                    outInfo.totalDownloadBytes += ai.sizeBytes;
                } else if (tp.find("http") != std::string::npos) {
                    ai.sourceType = "http";
                    ai.url        = GetJsonStr(*st, "Url");
                    outInfo.httpArchiveCount++;
                    outInfo.totalDownloadBytes += ai.sizeBytes;
                } else {
                    ai.sourceType = "manual";
                    ai.url        = GetJsonStr(*st, "Url");
                    ai.prompt     = GetJsonStr(*st, "Prompt");
                    outInfo.manualArchiveCount++;
                    outInfo.totalDownloadBytes += ai.sizeBytes;
                }
            } else {
                ai.sourceType = "manual";
                outInfo.manualArchiveCount++;
            }

            // Check optional local downloads folder for instant reuse!
            if (!optionalDownloadsDir.empty() && !ai.name.empty() && ai.sourceType != "game_file") {
                std::wstring cand = optionalDownloadsDir + L"\\" + Utf8ToWide(ai.name);
                if (FileExistsLocalW(cand)) {
                    ai.foundLocally = true;
                    ai.localPath = cand;
                }
            }
            outInfo.archives.push_back(std::move(ai));
        }
    }

    // Summarize Directives[]
    if (auto* dirs = root.get("Directives"); dirs && dirs->isArray()) {
        for (const auto& d : dirs->asArray()) {
            if (!d.isObject()) continue;
            outInfo.directives.total++;
            std::string tp = ToLowerA(GetJsonStr(d, "$type"));
            if (tp.find("patchedfromarchive") != std::string::npos)      outInfo.directives.patchedFromArchive++;
            else if (tp.find("fromarchive") != std::string::npos)        outInfo.directives.fromArchive++;
            else if (tp.find("remappedinlinefile") != std::string::npos) outInfo.directives.remappedInlineFile++;
            else if (tp.find("inlinefile") != std::string::npos)         outInfo.directives.inlineFile++;
            else                                                         outInfo.directives.other++;
        }
    }

    outInfo.ok = true;
    return true;
}

// Map a Wabbajack directive's MO2-relative `To` path -> STRATUM isolated profile destination path!
struct MappedDest {
    std::wstring fullPath;
    bool isGameRootMod = false;
    bool isModlistTxt = false;
    std::wstring modFolderDir; // Non-empty when path sits inside profile\mods\<ModName>\...
};

MappedDest MapWabbajackToStratum(const std::string& toRelRaw,
                                 const std::wstring& profileDir,
                                 const std::string& engineId) {
    MappedDest md;
    std::string rel = toRelRaw;
    for (char& c : rel) if (c == '/') c = '\\';
    while (!rel.empty() && rel.front() == '\\') rel.erase(rel.begin());
    std::string low = ToLowerA(rel);

    // 1. mods\<ModName>\<SubPath> -> <profileDir>\mods\<ModName>\<SubPath>
    if (low.rfind("mods\\", 0) == 0) {
        std::string rest = rel.substr(5);
        size_t sl = rest.find('\\');
        std::string modName = (sl == std::string::npos) ? rest : rest.substr(0, sl);
        md.modFolderDir = profileDir + L"\\mods\\" + Utf8ToWide(modName);
        md.fullPath = profileDir + L"\\mods\\" + Utf8ToWide(rest);
        return md;
    }

    // 2. Game Folder Files\<SubPath> or Stock Game\<SubPath> -> isolated _WabbajackGameRoot (zero Steam pollution!)
    if (low.rfind("game folder files\\", 0) == 0) {
        md.isGameRootMod = true;
        md.fullPath = profileDir + L"\\mods\\_WabbajackGameRoot\\" + Utf8ToWide(rel.substr(18));
        return md;
    }
    if (low.rfind("stock game\\", 0) == 0) {
        md.isGameRootMod = true;
        md.fullPath = profileDir + L"\\mods\\_WabbajackGameRoot\\" + Utf8ToWide(rel.substr(11));
        return md;
    }

    // 3. profiles\<ProfName>\<File> -> plugins.txt / loadorder.txt / *.ini / modlist.txt!
    if (low.rfind("profiles\\", 0) == 0) {
        size_t sl1 = rel.find('\\', 9);
        if (sl1 != std::string::npos && sl1 + 1 < rel.size()) {
            std::string sub = rel.substr(sl1 + 1);
            std::string subLow = ToLowerA(sub);
            if (subLow == "modlist.txt") {
                md.isModlistTxt = true;
                md.fullPath = profileDir + L"\\wabbajack_pkg\\_resolved_modlist.txt";
                return md;
            }
            if (subLow == "plugins.txt" || subLow == "loadorder.txt") {
                md.fullPath = profileDir + L"\\profile\\AppData\\" + Utf8ToWide(sub);
                return md;
            }
            if (subLow.ends_with(".ini")) {
                md.fullPath = profileDir + L"\\profile\\Documents\\" + Utf8ToWide(sub);
                return md;
            }
        }
    }

    // 4. overwrite\<SubPath> -> <profileDir>\overwrite\Data (or Root for unified engines)
    if (low.rfind("overwrite\\", 0) == 0) {
        bool unified = (ToLowerA(engineId) == "cyberpunk2077");
        md.fullPath = profileDir + (unified ? L"\\overwrite\\Root\\" : L"\\overwrite\\Data\\") + Utf8ToWide(rel.substr(10));
        return md;
    }

    // 5. Fallback: store cleanly inside wabbajack_extra
    md.fullPath = profileDir + L"\\wabbajack_extra\\" + Utf8ToWide(rel);
    return md;
}

} // namespace

std::string WabbajackGameToEngineId(const std::string& wjGame) {
    std::string g = ToLowerA(TrimA(wjGame));
    if (g == "skyrimspecialedition" || g == "skyrimse" || g == "skyrimvr" || g == "enderalspecialedition") return "skyrimse";
    if (g == "fallout4" || g == "fallout4vr")               return "fallout4";
    if (g == "cyberpunk2077")                                return "cyberpunk2077";
    if (g == "starfield")                                    return "starfield";
    if (g == "falloutnewvegas")                              return "falloutnv";
    if (g == "mountandblade2bannerlord" || g == "bannerlord")return "bannerlord";
    if (g == "baldursgate3" || g == "bg3")                   return "bg3";
    if (g == "witcher3")                                     return "witcher3";
    if (g == "stardewvalley")                                return "stardewvalley";
    if (g == "oblivionremastered")                           return "oblivionremastered";
    if (g == "kingdomcomedeliverance2")                      return "kcd2";
    if (g == "eldenring")                                    return "eldenring";
    if (g == "stalker2heartofchornobyl" || g == "stalker2")  return "stalker2";
    return "skyrimse";
}

// ==================== PURE C++20 OCTODIFF ("OCTODELTA" v1) STREAMING PATCH ENGINE ====================
bool ApplyOctodiffPatchFile(const std::wstring& basisFilePath,
                            const std::wstring& deltaFilePath,
                            const std::wstring& outputFilePath,
                            std::string& outError) {
    HANDLE hBasis = CreateFileW(ToLongPathW(basisFilePath).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hBasis == INVALID_HANDLE_VALUE) {
        outError = "octodiff_open_basis_failed";
        return false;
    }
    HANDLE hDelta = CreateFileW(ToLongPathW(deltaFilePath).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hDelta == INVALID_HANDLE_VALUE) {
        CloseHandle(hBasis);
        outError = "octodiff_open_delta_failed";
        return false;
    }
    EnsureDirectoriesW(ParentDirW(outputFilePath));
    HANDLE hOut = CreateFileW(ToLongPathW(outputFilePath).c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hOut == INVALID_HANDLE_VALUE) {
        CloseHandle(hDelta);
        CloseHandle(hBasis);
        outError = "octodiff_open_output_failed";
        return false;
    }

    auto readExact = [](HANDLE h, void* dst, size_t n) -> bool {
        uint8_t* p = static_cast<uint8_t*>(dst);
        size_t got = 0;
        while (got < n) {
            DWORD chunk = static_cast<DWORD>(std::min<size_t>(n - got, 16ULL * 1024 * 1024));
            DWORD rd = 0;
            if (!ReadFile(h, p + got, chunk, &rd, nullptr) || rd == 0) return false;
            got += rd;
        }
        return true;
    };
    auto writeExact = [](HANDLE h, const void* src, size_t n) -> bool {
        const uint8_t* p = static_cast<const uint8_t*>(src);
        size_t put = 0;
        while (put < n) {
            DWORD chunk = static_cast<DWORD>(std::min<size_t>(n - put, 16ULL * 1024 * 1024));
            DWORD wr = 0;
            if (!WriteFile(h, p + put, chunk, &wr, nullptr) || wr == 0) return false;
            put += wr;
        }
        return true;
    };

    bool ok = false;
    do {
        // 1. Magic "OCTODELTA" (9 bytes) + version byte 0x01
        char magic[9]{};
        if (!readExact(hDelta, magic, 9) || std::memcmp(magic, "OCTODELTA", 9) != 0) {
            outError = "octodiff_bad_magic";
            break;
        }
        uint8_t ver = 0;
        if (!readExact(hDelta, &ver, 1) || ver != 0x01) {
            outError = "octodiff_unsupported_version";
            break;
        }

        // 2. .NET BinaryReader.ReadString(): 7-bit LEB128 byte length + UTF-8 hash algorithm name
        uint32_t algLen = 0;
        int shift = 0;
        bool lebOk = false;
        for (int i = 0; i < 5; ++i) {
            uint8_t b = 0;
            if (!readExact(hDelta, &b, 1)) break;
            algLen |= static_cast<uint32_t>(b & 0x7F) << shift;
            if ((b & 0x80) == 0) { lebOk = true; break; }
            shift += 7;
        }
        if (!lebOk || algLen > 128) {
            outError = "octodiff_bad_alg_name";
            break;
        }
        std::string algName(algLen, '\0');
        if (algLen > 0 && !readExact(hDelta, algName.data(), algLen)) {
            outError = "octodiff_truncated_alg_name";
            break;
        }

        // 3. int32 hashLength + expectedHash bytes + ">>>" EndOfMetadata
        int32_t hashLen = 0;
        if (!readExact(hDelta, &hashLen, 4) || hashLen < 0 || hashLen > 256) {
            outError = "octodiff_bad_hash_len";
            break;
        }
        std::vector<uint8_t> expectedHash(static_cast<size_t>(hashLen));
        if (hashLen > 0 && !readExact(hDelta, expectedHash.data(), static_cast<size_t>(hashLen))) {
            outError = "octodiff_truncated_hash";
            break;
        }
        char eom[3]{};
        if (!readExact(hDelta, eom, 3) || std::memcmp(eom, ">>>", 3) != 0) {
            outError = "octodiff_bad_end_of_metadata";
            break;
        }

        // 4. Stream command loop (0x60 Copy from basis, 0x80 Literal data from delta)
        constexpr size_t kBufSize = 1024 * 1024; // 1 MB streaming buffer
        std::vector<uint8_t> buf(kBufSize);
        bool loopOk = true;
        while (true) {
            uint8_t cmd = 0;
            DWORD rd = 0;
            if (!ReadFile(hDelta, &cmd, 1, &rd, nullptr)) {
                outError = "octodiff_read_cmd_failed";
                loopOk = false;
                break;
            }
            if (rd == 0) break; // clean EOF!

            if (cmd == 0x60) { // CopyCommand: int64 start, int64 length
                int64_t start = 0, len = 0;
                if (!readExact(hDelta, &start, 8) || !readExact(hDelta, &len, 8) || start < 0 || len < 0) {
                    outError = "octodiff_bad_copy_cmd";
                    loopOk = false;
                    break;
                }
                LARGE_INTEGER li{};
                li.QuadPart = start;
                if (!SetFilePointerEx(hBasis, li, nullptr, FILE_BEGIN)) {
                    outError = "octodiff_seek_basis_failed";
                    loopOk = false;
                    break;
                }
                int64_t rem = len;
                while (rem > 0) {
                    size_t chunk = static_cast<size_t>(std::min<int64_t>(rem, static_cast<int64_t>(kBufSize)));
                    if (!readExact(hBasis, buf.data(), chunk) || !writeExact(hOut, buf.data(), chunk)) {
                        outError = "octodiff_copy_io_failed";
                        loopOk = false;
                        break;
                    }
                    rem -= static_cast<int64_t>(chunk);
                }
                if (!loopOk) break;
            } else if (cmd == 0x80) { // DataCommand: int64 length + raw bytes
                int64_t len = 0;
                if (!readExact(hDelta, &len, 8) || len < 0) {
                    outError = "octodiff_bad_data_cmd";
                    loopOk = false;
                    break;
                }
                int64_t rem = len;
                while (rem > 0) {
                    size_t chunk = static_cast<size_t>(std::min<int64_t>(rem, static_cast<int64_t>(kBufSize)));
                    if (!readExact(hDelta, buf.data(), chunk) || !writeExact(hOut, buf.data(), chunk)) {
                        outError = "octodiff_data_io_failed";
                        loopOk = false;
                        break;
                    }
                    rem -= static_cast<int64_t>(chunk);
                }
                if (!loopOk) break;
            } else {
                outError = "octodiff_unknown_cmd_" + std::to_string(cmd);
                loopOk = false;
                break;
            }
        }
        ok = loopOk;
    } while (false);

    CloseHandle(hOut);
    CloseHandle(hDelta);
    CloseHandle(hBasis);
    if (!ok) DeleteFileW(ToLongPathW(outputFilePath).c_str());
    return ok;
}

// ==================== FAST .WABBAJACK INSPECTOR ====================
bool InspectWabbajackFile(const std::wstring& wabbajackPath,
                          const std::wstring& workspaceRoot,
                          const std::wstring& optionalDownloadsDir,
                          WabbajackModlistInfo& outInfo) {
    outInfo = WabbajackModlistInfo{};
    if (!FileExistsLocalW(wabbajackPath)) {
        outInfo.error = "file_not_found";
        return false;
    }
    std::wstring tmpDir = workspaceRoot + L"\\cache\\wj_inspect_" + std::to_wstring(GetTickCount64());
    EnsureDirectoriesW(tmpDir);

    bool extracted = ExtractSingleMemberFromZip(wabbajackPath, L"modlist", tmpDir);
    if (!extracted) {
        std::string exErr;
        extracted = ExtractModArchive(wabbajackPath, tmpDir, false, exErr) && FileExistsLocalW(tmpDir + L"\\modlist");
    }
    if (!extracted) {
        DeleteDirRecursiveLocalW(tmpDir);
        outInfo.error = "missing_modlist_in_wabbajack";
        return false;
    }

    std::string raw;
    bool readOk = ReadLargeUtf8FileW(tmpDir + L"\\modlist", raw);
    DeleteDirRecursiveLocalW(tmpDir);
    if (!readOk || raw.empty()) {
        outInfo.error = "failed_to_read_modlist_json";
        return false;
    }

    JsonValue root;
    std::string perr;
    if (!ParseJson(raw, root, perr) || !root.isObject()) {
        outInfo.error = "invalid_modlist_json: " + perr;
        return false;
    }

    return ParseWabbajackModlistJson(root, wabbajackPath, optionalDownloadsDir, outInfo);
}

// ==================== FULL NATIVE .WABBAJACK INSTALLER INTO ISOLATED STRATUM VFS ====================
bool InstallWabbajackModlist(const std::wstring& wabbajackPath,
                             const std::wstring& workspaceRoot,
                             const std::wstring& gameDirOverride,
                             const std::wstring& optionalDownloadsDir,
                             const std::string& apiKey,
                             const std::atomic<bool>& cancelFlag,
                             std::function<void(const WabbajackInstallProgress&)> onProgress,
                             WabbajackInstallProgress& outFinal,
                             const std::string& customApiHost) {
    WabbajackInstallProgress prog;
    auto emit = [&]() { if (onProgress) onProgress(prog); };

    if (!FileExistsLocalW(wabbajackPath)) {
        prog.state = "ERROR";
        prog.message = "Файл .wabbajack не найден на диске.";
        prog.errors.push_back("file_not_found");
        outFinal = prog;
        emit();
        return false;
    }

    // Step 1: Extract full .wabbajack package into isolated profile directory
    prog.state = "EXTRACTING_PKG";
    prog.message = "Распаковка пакета .wabbajack (modlist + встроенные патчи)...";
    emit();

    WabbajackModlistInfo quickInfo;
    if (!InspectWabbajackFile(wabbajackPath, workspaceRoot, optionalDownloadsDir, quickInfo)) {
        prog.state = "ERROR";
        prog.message = "Не удалось прочитать .wabbajack: " + quickInfo.error;
        prog.errors.push_back(quickInfo.error);
        outFinal = prog;
        emit();
        return false;
    }

    prog.modlistName = quickInfo.name;
    prog.engineId    = quickInfo.engineId;

    // Resolve installed game directory
    auto adapter = stratum::engines::CreateAdapterById(quickInfo.engineId, workspaceRoot);
    std::wstring gameDir = gameDirOverride;
    if (gameDir.empty()) {
        auto games = stratum::engines::DiscoverAllGames(workspaceRoot);
        for (const auto& g : games) {
            if (g.engineId == adapter->Id() && g.detected && !g.installDir.empty()) {
                gameDir = g.installDir;
                break;
            }
        }
    }
    if (gameDir.empty() || !DirExistsLocalW(gameDir)) {
        prog.state = "ERROR";
        prog.message = "Не найдена установленная игра (" + adapter->DisplayName() + "). Укажите путь к игре или установите её.";
        prog.errors.push_back("game_not_detected");
        outFinal = prog;
        emit();
        return false;
    }

    std::string slug = "wj_" + SanitizeSlugA(quickInfo.name, "modlist");
    std::wstring profilesRoot = stratum::engines::ResolveProfilesRoot(workspaceRoot);
    std::wstring profileDir  = profilesRoot + L"\\" + Utf8ToWide(slug);
    std::wstring profilePath = profilesRoot + L"\\" + Utf8ToWide(slug) + L".stratum";
    std::wstring pkgDir      = profileDir + L"\\wabbajack_pkg";
    std::wstring dlDir       = profileDir + L"\\downloads";
    std::wstring tmpDir      = profileDir + L"\\wabbajack_tmp";
    prog.profileId = "custom-" + slug;

    EnsureDirectoriesW(profileDir + L"\\mods");
    EnsureDirectoriesW(profileDir + L"\\overwrite\\Root");
    EnsureDirectoriesW(profileDir + L"\\overwrite\\Data");
    EnsureDirectoriesW(profileDir + L"\\overwrite\\ForkData");
    EnsureDirectoriesW(profileDir + L"\\profile\\Documents");
    EnsureDirectoriesW(profileDir + L"\\profile\\AppData");
    EnsureDirectoriesW(profileDir + L"\\user_fork");
    EnsureDirectoriesW(dlDir);
    DeleteDirRecursiveLocalW(pkgDir);
    EnsureDirectoriesW(pkgDir);

    std::string exErr;
    if (!ExtractModArchive(wabbajackPath, pkgDir, false, exErr) || !FileExistsLocalW(pkgDir + L"\\modlist")) {
        prog.state = "ERROR";
        prog.message = "Ошибка распаковки .wabbajack: " + exErr;
        prog.errors.push_back(exErr);
        outFinal = prog;
        emit();
        return false;
    }

    std::string modlistRaw;
    JsonValue root;
    std::string perr;
    if (!ReadLargeUtf8FileW(pkgDir + L"\\modlist", modlistRaw) || !ParseJson(modlistRaw, root, perr) || !root.isObject()) {
        prog.state = "ERROR";
        prog.message = "Ошибка разбора modlist JSON: " + perr;
        prog.errors.push_back(perr);
        outFinal = prog;
        emit();
        return false;
    }

    WabbajackModlistInfo info;
    ParseWabbajackModlistJson(root, wabbajackPath, optionalDownloadsDir, info);

    // Pre-scan Directives to:
    //  (a) Map CreateBSA TempID -> parent mod folder (so TEMP_BSA_FILES\<TempID>\... materializes directly as VFS loose files!)
    //  (b) Identify which archive hashes actually feed mods/profiles/GameRoot/TEMP_BSA_FILES (skipping ModOrganizer2 binary archives!)
    auto* dirsArrPre = root.get("Directives");
    std::unordered_map<std::string, std::string> tempBsaToModRel;
    std::unordered_set<std::string> neededArchiveHashes;
    bool hasAnyArchiveDirective = false;
    if (dirsArrPre && dirsArrPre->isArray()) {
        for (const auto& d : dirsArrPre->asArray()) {
            if (!d.isObject()) continue;
            std::string tp = ToLowerA(GetJsonStr(d, "$type"));
            std::string toRel = GetJsonStr(d, "To");
            if (tp.find("createbsa") != std::string::npos) {
                std::string tid = ToLowerA(GetJsonStr(d, "TempID"));
                std::string normTo = toRel;
                for (char& c : normTo) if (c == '/') c = '\\';
                size_t sl = normTo.find_last_of('\\');
                if (!tid.empty() && sl != std::string::npos && sl > 0) {
                    tempBsaToModRel[tid] = normTo.substr(0, sl);
                }
            }
        }
        for (const auto& d : dirsArrPre->asArray()) {
            if (!d.isObject()) continue;
            auto* ahp = d.get("ArchiveHashPath");
            if (!ahp || !ahp->isArray() || ahp->asArray().empty()) continue;
            std::string toLow = ToLowerA(GetJsonStr(d, "To"));
            for (char& c : toLow) if (c == '/') c = '\\';
            while (!toLow.empty() && toLow.front() == '\\') toLow.erase(toLow.begin());
            bool usefulDest =
                toLow.rfind("mods\\", 0) == 0 ||
                toLow.rfind("profiles\\", 0) == 0 ||
                toLow.rfind("game folder files\\", 0) == 0 ||
                toLow.rfind("stock game\\", 0) == 0 ||
                toLow.rfind("temp_bsa_files\\", 0) == 0 ||
                toLow.rfind("overwrite\\", 0) == 0;
            if (usefulDest) {
                hasAnyArchiveDirective = true;
                neededArchiveHashes.insert(ahp->asArray()[0].asString());
            }
        }
    }

    // Step 2: Resolve & Download Archives (with Wabbajack Token-Bug Shield!)
    prog.state = "DOWNLOADING";
    prog.totalItems = static_cast<uint32_t>(info.archives.size());
    prog.currentIndex = 0;
    emit();

    std::unordered_map<std::string, std::wstring> archivePathByHash;
    std::unordered_map<std::string, WabbajackArchiveInfo> archiveInfoByHash;

    for (size_t i = 0; i < info.archives.size(); ++i) {
        if (cancelFlag.load()) {
            prog.state = "CANCELLED";
            prog.message = "Установка Wabbajack отменена пользователем.";
            outFinal = prog;
            emit();
            return false;
        }
        auto& a = info.archives[i];
        prog.currentIndex = static_cast<uint32_t>(i + 1);
        prog.currentItem = a.name;
        prog.message = "Архивы: " + a.name;
        emit();

        archiveInfoByHash[a.hashBase64] = a;

        // Skip archives that ONLY feed Mod Organizer 2 / unrelated tooling binaries (STRATUM VFS doesn't need MO2!)
        if (hasAnyArchiveDirective && !neededArchiveHashes.count(a.hashBase64)) {
            continue;
        }

        // GameFileSource -> direct file inside gameDir (zero download!)
        if (a.sourceType == "game_file") {
            std::wstring rel = Utf8ToWide(a.gameFileRel);
            for (wchar_t& c : rel) if (c == L'/') c = L'\\';
            while (!rel.empty() && rel.front() == L'\\') rel.erase(rel.begin());
            std::wstring gPath = gameDir + L"\\" + rel;
            if (FileExistsLocalW(gPath)) {
                archivePathByHash[a.hashBase64] = gPath;
                prog.archivesReused++;
            } else {
                prog.archivesFailed++;
                prog.errors.push_back("Отсутствует базовый файл игры: " + a.gameFileRel);
            }
            continue;
        }

        // Check existing local downloads (user's optional folder OR profile\downloads\)
        std::wstring dstArch = dlDir + L"\\" + Utf8ToWide(a.name);
        if (a.foundLocally && FileExistsLocalW(a.localPath)) {
            archivePathByHash[a.hashBase64] = a.localPath;
            prog.archivesReused++;
            continue;
        }
        if (FileExistsLocalW(dstArch) && (a.sizeBytes == 0 || FileSizeLocalW(dstArch) == a.sizeBytes)) {
            archivePathByHash[a.hashBase64] = dstArch;
            prog.archivesReused++;
            continue;
        }

        if (a.sourceType == "nexus") {
            if (apiKey.empty() && customApiHost.empty()) {
                prog.state = "AUTH_REQUIRED";
                prog.message = "Для скачивания модов с Nexus Mods укажите Personal API Key.";
                outFinal = prog;
                emit();
                return false;
            }
            std::string dlUrl, dlErr;
            uint32_t httpStatus = 0;
            if (!ResolveNexusDownloadUrl(apiKey, a.nexusDomain, a.nexusModId, a.nexusFileId, dlUrl, dlErr,
                                         customApiHost, "", "", &httpStatus)) {
                // WABBAJACK TOKEN-BUG SHIELD: IMMEDIATE HALT ON 401/403/429!
                if (httpStatus == 401) {
                    prog.state = "AUTH_REQUIRED";
                    prog.message = "Nexus отклонил API-ключ (401). Загрузка остановлена (защита от бана).";
                    outFinal = prog; emit(); return false;
                }
                if (httpStatus == 403) {
                    prog.state = "PREMIUM_REQUIRED";
                    prog.message = "Для автозагрузки Nexus архивов требуется Nexus Premium, либо положите архивы в локальную папку downloads.";
                    outFinal = prog; emit(); return false;
                }
                if (httpStatus == 429) {
                    prog.state = "RATE_LIMITED";
                    prog.message = "Достигнут лимит API Nexus (429). Загрузка приостановлена без спама.";
                    outFinal = prog; emit(); return false;
                }
                prog.archivesFailed++;
                prog.errors.push_back("Nexus " + a.name + ": " + dlErr);
                continue;
            }
            std::string dErr;
            if (DownloadUrlToFile(dlUrl, dstArch, cancelFlag, nullptr, dErr)) {
                archivePathByHash[a.hashBase64] = dstArch;
                prog.archivesDownloaded++;
                prog.totalDownloadedBytes += FileSizeLocalW(dstArch);
            } else {
                prog.archivesFailed++;
                prog.errors.push_back("Download " + a.name + ": " + dErr);
            }
        } else if (a.sourceType == "http") {
            std::string dErr;
            if (DownloadUrlToFile(a.url, dstArch, cancelFlag, nullptr, dErr)) {
                archivePathByHash[a.hashBase64] = dstArch;
                prog.archivesDownloaded++;
                prog.totalDownloadedBytes += FileSizeLocalW(dstArch);
            } else {
                prog.archivesFailed++;
                prog.errors.push_back("HTTP " + a.name + ": " + dErr);
            }
        } else if (a.sourceType == "wabbajack_cdn") {
            // Respect third-party infrastructure: STRATUM never leeches third-party Wabbajack CDN bandwidth!
            // If the user already has this archive in their local downloads folder, it was reused above;
            // otherwise list it cleanly under manualMissing so the user can supply their local copy.
            prog.manualMissing.push_back(a.name + " (требуется локальная копия в папке downloads — STRATUM не использует чужой CDN)");
        } else {
            // Manual download needed
            prog.manualMissing.push_back(a.name + (a.url.empty() ? "" : (" -> " + a.url)));
        }
    }

    // Step 3: Materialize Directives (InlineFile, RemappedInlineFile, FromArchive, PatchedFromArchive [Octodiff])
    prog.state = "MATERIALIZING";
    auto* dirsArr = root.get("Directives");
    size_t totalDirs = (dirsArr && dirsArr->isArray()) ? dirsArr->asArray().size() : 0;
    prog.totalItems = static_cast<uint32_t>(totalDirs);
    prog.currentIndex = 0;
    prog.message = "Раскладка файлов и применение бинарных патчей Octodiff...";
    emit();

    DeleteDirRecursiveLocalW(tmpDir);
    EnsureDirectoriesW(tmpDir);

    // Lazy per-archive extraction cache (each archive extracted AT MOST ONCE!)
    std::unordered_map<std::string, std::wstring> extractedArchiveDirs;
    uint32_t extractCounter = 0;
    auto resolveArchiveSourceFile = [&](const JsonValue& ahpArr, std::wstring& outFile) -> bool {
        if (!ahpArr.isArray() || ahpArr.asArray().empty()) return false;
        std::string hashKey = ahpArr.asArray()[0].asString();
        auto itPath = archivePathByHash.find(hashKey);
        if (itPath == archivePathByHash.end() || !FileExistsLocalW(itPath->second)) return false;

        // Direct game file (ArchiveHashPath has only [hash], no internal member!)
        if (ahpArr.asArray().size() == 1) {
            outFile = itPath->second;
            return true;
        }

        // Extract top archive once into tmpDir\arch_<N>
        std::wstring baseDir;
        auto itEx = extractedArchiveDirs.find(hashKey);
        if (itEx != extractedArchiveDirs.end()) {
            baseDir = itEx->second;
        } else {
            baseDir = tmpDir + L"\\arch_" + std::to_wstring(++extractCounter);
            EnsureDirectoriesW(baseDir);
            std::string errStr;
            if (!ExtractModArchive(itPath->second, baseDir, false, errStr)) {
                return false;
            }
            extractedArchiveDirs[hashKey] = baseDir;
        }

        // Walk ArchiveHashPath[1..N-1] (supports nested archives inside archives!)
        std::wstring curDir = baseDir;
        for (size_t k = 1; k < ahpArr.asArray().size(); ++k) {
            std::wstring relPart = Utf8ToWide(ahpArr.asArray()[k].asString());
            std::wstring found;
            if (!FindFileInsensitiveW(curDir, relPart, found)) return false;
            if (k + 1 == ahpArr.asArray().size()) {
                outFile = found;
                return true;
            }
            // Nested sub-archive!
            std::string nestKey = hashKey + "|" + std::to_string(k) + "|" + WideToUtf8(found);
            auto itN = extractedArchiveDirs.find(nestKey);
            if (itN != extractedArchiveDirs.end()) {
                curDir = itN->second;
            } else {
                std::wstring nestDir = tmpDir + L"\\arch_" + std::to_wstring(++extractCounter);
                EnsureDirectoriesW(nestDir);
                std::string nErr;
                if (!ExtractModArchive(found, nestDir, false, nErr)) return false;
                extractedArchiveDirs[nestKey] = nestDir;
                curDir = nestDir;
            }
        }
        return false;
    };

    bool hasGameRootFiles = false;
    std::wstring resolvedModlistPath;
    std::vector<std::wstring> discoveredModDirs;
    std::unordered_set<std::wstring> seenModDirs;

    std::string gameBack   = WideToUtf8(gameDir);
    std::string gameDbl    = ReplaceAllA(gameBack, "\\", "\\\\");
    std::string gameFwd    = ReplaceAllA(gameBack, "\\", "/");
    std::string mo2Back    = WideToUtf8(profileDir);
    std::string mo2Dbl     = ReplaceAllA(mo2Back, "\\", "\\\\");
    std::string mo2Fwd     = ReplaceAllA(mo2Back, "\\", "/");
    std::string dlBack     = WideToUtf8(dlDir);
    std::string dlDbl      = ReplaceAllA(dlBack, "\\", "\\\\");
    std::string dlFwd      = ReplaceAllA(dlBack, "\\", "/");

    if (dirsArr && dirsArr->isArray()) {
        const auto& dList = dirsArr->asArray();
        for (size_t i = 0; i < dList.size(); ++i) {
            if (cancelFlag.load()) {
                DeleteDirRecursiveLocalW(tmpDir);
                prog.state = "CANCELLED";
                prog.message = "Установка Wabbajack отменена.";
                outFinal = prog;
                emit();
                return false;
            }
            const auto& d = dList[i];
            if (!d.isObject()) continue;

            std::string toRel = GetJsonStr(d, "To");
            if (toRel.empty()) continue;

            // Redirect TEMP_BSA_FILES\<TempID>\<inner> directly into the target CreateBSA mod's VFS loose files!
            {
                std::string normTo = toRel;
                for (char& c : normTo) if (c == '/') c = '\\';
                std::string lowTo = ToLowerA(normTo);
                if (lowTo.rfind("temp_bsa_files\\", 0) == 0) {
                    size_t sl2 = normTo.find('\\', 15);
                    if (sl2 != std::string::npos) {
                        std::string tid = ToLowerA(normTo.substr(15, sl2 - 15));
                        auto itMod = tempBsaToModRel.find(tid);
                        if (itMod != tempBsaToModRel.end()) {
                            toRel = itMod->second + "\\" + normTo.substr(sl2 + 1);
                        }
                    }
                }
            }

            if ((i & 63) == 0 || i + 1 == dList.size()) {
                prog.currentIndex = static_cast<uint32_t>(i + 1);
                prog.currentItem = toRel;
                emit();
            }

            MappedDest dest = MapWabbajackToStratum(toRel, profileDir, info.engineId);
            if (dest.isGameRootMod) hasGameRootFiles = true;
            if (dest.isModlistTxt)  resolvedModlistPath = dest.fullPath;
            if (!dest.modFolderDir.empty() && seenModDirs.insert(ToLowerW(dest.modFolderDir)).second) {
                discoveredModDirs.push_back(dest.modFolderDir);
            }

            std::string tp = ToLowerA(GetJsonStr(d, "$type"));
            if (tp.find("createbsa") != std::string::npos) {
                // Target files were already redirected as native VFS loose files inside dest.modFolderDir!
                prog.directivesApplied++;
            } else if (tp.find("remappedinlinefile") != std::string::npos) {
                std::wstring srcBlob = pkgDir + L"\\" + Utf8ToWide(GetJsonStr(d, "SourceDataID"));
                std::string txt;
                if (ReadLargeUtf8FileW(srcBlob, txt)) {
                    txt = ReplaceAllA(txt, "{--||GAME_PATH_MAGIC_BACK||--}",        gameBack);
                    txt = ReplaceAllA(txt, "{--||GAME_PATH_MAGIC_DOUBLE_BACK||--}", gameDbl);
                    txt = ReplaceAllA(txt, "{--||GAME_PATH_MAGIC_FORWARD||--}",     gameFwd);
                    txt = ReplaceAllA(txt, "{--||MO2_PATH_MAGIC_BACK||--}",         mo2Back);
                    txt = ReplaceAllA(txt, "{--||MO2_PATH_MAGIC_DOUBLE_BACK||--}",  mo2Dbl);
                    txt = ReplaceAllA(txt, "{--||MO2_PATH_MAGIC_FORWARD||--}",      mo2Fwd);
                    txt = ReplaceAllA(txt, "{--||DOWNLOAD_PATH_MAGIC_BACK||--}",    dlBack);
                    txt = ReplaceAllA(txt, "{--||DOWNLOAD_PATH_MAGIC_DOUBLE_BACK||--}", dlDbl);
                    txt = ReplaceAllA(txt, "{--||DOWNLOAD_PATH_MAGIC_FORWARD||--}", dlFwd);
                    EnsureDirectoriesW(ParentDirW(dest.fullPath));
                    if (WriteUtf8File(dest.fullPath, txt)) prog.directivesApplied++;
                    else prog.directivesFailed++;
                } else {
                    prog.directivesFailed++;
                }
            } else if (tp.find("inlinefile") != std::string::npos) {
                std::wstring srcBlob = pkgDir + L"\\" + Utf8ToWide(GetJsonStr(d, "SourceDataID"));
                if (FileExistsLocalW(srcBlob) && CopyOrHardlinkFileW(srcBlob, dest.fullPath)) {
                    prog.directivesApplied++;
                } else {
                    prog.directivesFailed++;
                }
            } else if (tp.find("patchedfromarchive") != std::string::npos) {
                auto* ahp = d.get("ArchiveHashPath");
                std::wstring basisFile;
                std::wstring patchBlob = pkgDir + L"\\" + Utf8ToWide(GetJsonStr(d, "PatchID"));
                std::string patchErr;
                if (ahp && resolveArchiveSourceFile(*ahp, basisFile) && FileExistsLocalW(patchBlob) &&
                    ApplyOctodiffPatchFile(basisFile, patchBlob, dest.fullPath, patchErr)) {
                    prog.directivesApplied++;
                    prog.directivesPatched++;
                } else {
                    prog.directivesFailed++;
                    prog.errors.push_back("Octodiff " + toRel + ": " + (patchErr.empty() ? "missing_source_or_patch" : patchErr));
                }
            } else if (tp.find("fromarchive") != std::string::npos || tp.find("transformedtexture") != std::string::npos) {
                auto* ahp = d.get("ArchiveHashPath");
                std::wstring srcFile;
                if (ahp && resolveArchiveSourceFile(*ahp, srcFile) && CopyOrHardlinkFileW(srcFile, dest.fullPath)) {
                    prog.directivesApplied++;
                } else {
                    prog.directivesFailed++;
                }
            }
        }
    }

    // Cleanup temporary archive extraction staging dir
    DeleteDirRecursiveLocalW(tmpDir);

    // Step 4: Build isolated STRATUM .stratum profile in EXACT MO2 modlist.txt priority order!
    prog.state = "MOUNTING";
    prog.message = "Сборка изолированного VFS-профиля STRATUM...";
    emit();

    std::vector<std::wstring> orderedModLayers;
    std::unordered_set<std::wstring> addedMods;
    if (!resolvedModlistPath.empty() && FileExistsLocalW(resolvedModlistPath)) {
        std::string mlRaw;
        if (ReadLargeUtf8FileW(resolvedModlistPath, mlRaw)) {
            std::istringstream iss(mlRaw);
            std::string line;
            while (std::getline(iss, line)) {
                line = TrimA(line);
                if (line.empty() || line[0] == '#') continue;
                if (line[0] == '+') {
                    std::string mName = TrimA(line.substr(1));
                    if (mName.ends_with("_separator")) continue;
                    std::wstring mDir = profileDir + L"\\mods\\" + Utf8ToWide(mName);
                    if (DirExistsLocalW(mDir) && addedMods.insert(ToLowerW(mDir)).second) {
                        orderedModLayers.push_back(mDir);
                    }
                }
            }
        }
    }
    // Append any discovered mod folders that weren't explicitly listed in modlist.txt
    for (const auto& md : discoveredModDirs) {
        if (DirExistsLocalW(md) && addedMods.insert(ToLowerW(md)).second) {
            orderedModLayers.push_back(md);
        }
    }

    // Build base .stratum via the engine's native adapter, then inject Game Root layer (_WabbajackGameRoot) if present!
    std::string stratumText = adapter->BuildStratumProfile(slug, profileDir, gameDir, orderedModLayers);
    if (hasGameRootFiles && DirExistsLocalW(profileDir + L"\\mods\\_WabbajackGameRoot")) {
        std::string gameRootLayerLine = "layer=" + WideToUtf8(profileDir + L"\\mods\\_WabbajackGameRoot") + "\n";
        std::string rootMarker = "virtual=" + WideToUtf8(gameDir) + "\n";
        size_t pos = stratumText.find(rootMarker);
        if (pos != std::string::npos) {
            size_t isoPos = stratumText.find("isolate=0\n", pos);
            if (isoPos != std::string::npos) {
                stratumText.insert(isoPos + 10, gameRootLayerLine);
            }
        }
    }
    WriteUtf8File(profilePath, stratumText);

    // Save provenance manifest (including expectedGameVersion for STRATUM Pre-Flight Guard!)
    if (!info.expectedGameVersion.empty()) {
        EnsureDirectoriesW(profileDir + L"\\manifest");
        JsonValue::Object colInfo;
        colInfo["name"]   = info.name;
        colInfo["author"] = info.author;
        colInfo["source"] = "wabbajack";
        JsonValue::Array gvs;
        gvs.push_back(info.expectedGameVersion);
        colInfo["gameVersions"] = std::move(gvs);
        JsonValue::Object wrap;
        wrap["info"] = std::move(colInfo);
        WriteUtf8File(profileDir + L"\\manifest\\collection.json", SerializeJson(wrap, 2));
    }

    if (info.engineId == "bannerlord") {
        stratum::engines::UnblockBannerlordModuleDlls(profileDir + L"\\mods");
    }

    prog.layersMounted = static_cast<uint32_t>(orderedModLayers.size() + (hasGameRootFiles ? 1 : 0));
    prog.state = prog.manualMissing.empty() ? "DONE" : "MANUAL_REQUIRED";
    prog.message = "Wabbajack «" + info.name + "» установлен в STRATUM VFS: " +
                   std::to_string(prog.layersMounted) + " слоёв, " +
                   std::to_string(prog.directivesApplied) + " файлов (" +
                   std::to_string(prog.directivesPatched) + " Octodiff-патчей).";
    outFinal = prog;
    emit();
    return true;
}

} // namespace stratum::nexus
