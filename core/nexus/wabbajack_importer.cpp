#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include "wabbajack_importer.h"
#include "nexus_client.h"
#include "../version.h"
#include "../engines/engine_adapter.h"
#include "../engines/runtime_guard.h"
#include "../pack/pack_crypto.h"
#include "../pack/pack_json.h"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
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

uint64_t GetJsonU64(const JsonValue& obj, const char* key, uint64_t def = 0) {
    auto* v = obj.get(key);
    if (!v) return def;
    if (v->isString()) {
        try { return std::stoull(v->asString()); } catch (...) { return def; }
    }
    return v->asUint64(def);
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
    std::vector<std::wstring> cands;
    wchar_t modPath[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, modPath, MAX_PATH) > 0) {
        std::wstring exeDir = ParentDirW(modPath);
        if (!exeDir.empty()) {
            cands.push_back(exeDir + L"\\7z.exe");
            cands.push_back(exeDir + L"\\7za.exe");
            cands.push_back(exeDir + L"\\tools\\7z.exe");
            std::wstring parDir = ParentDirW(exeDir);
            if (!parDir.empty() && parDir != exeDir) {
                cands.push_back(parDir + L"\\tools\\7z.exe");
                cands.push_back(parDir + L"\\tools\\7za.exe");
            }
        }
    }
    cands.push_back(L"C:\\Program Files\\7-Zip\\7z.exe");
    cands.push_back(L"C:\\Program Files (x86)\\7-Zip\\7z.exe");
    for (const auto& c : cands) {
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

std::string StripQuotesA(std::string s) {
    s = TrimA(s);
    while (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\''))) {
        s = TrimA(s.substr(1, s.size() - 2));
    }
    return s;
}

std::string ExtractMetaUrlA(const std::string& meta) {
    if (meta.empty()) return "";
    std::istringstream iss(meta);
    std::string line;
    std::string fallback;
    while (std::getline(iss, line)) {
        line = TrimA(line);
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = ToLowerA(TrimA(line.substr(0, eq)));
        std::string v = StripQuotesA(line.substr(eq + 1));
        if (v.rfind("https://", 0) != 0 && v.rfind("http://", 0) != 0) continue;
        if (k == "manualurl") return v;
        if (k == "directurl" || k == "url") {
            if (fallback.empty()) fallback = v;
        }
    }
    return fallback;
}

std::string NormArchiveKeyA(const std::string& s) {
    std::string nm = s;
    std::string lw = ToLowerA(nm);
    for (const char* ext : { ".tar.gz", ".7z", ".zip", ".rar", ".fomod", ".exe" }) {
        size_t el = std::strlen(ext);
        if (lw.size() > el && lw.compare(lw.size() - el, el, ext) == 0) {
            nm.resize(nm.size() - el);
            lw.resize(lw.size() - el);
            break;
        }
    }
    std::string out;
    out.reserve(nm.size());
    for (unsigned char c : nm) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out.push_back(static_cast<char>(c));
        else if (c >= 'A' && c <= 'Z') out.push_back(static_cast<char>(c - 'A' + 'a'));
    }
    return out;
}

struct LocalArchiveIndex {
    struct Entry {
        std::wstring fullPath;
        std::string normKey;
        uint64_t sizeBytes = 0;
    };
    std::unordered_map<std::string, Entry> byExactLow;
    std::unordered_map<uint64_t, std::vector<Entry>> bySize;
    std::vector<Entry> all;

    void ScanDir(const std::wstring& dir) {
        if (dir.empty() || !DirExistsLocalW(dir)) return;
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(ToLongPathW(dir + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            if (fd.cFileName[0] == L'.' || (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            std::wstring fnW(fd.cFileName);
            std::string fnU8 = WideToUtf8(fnW);
            std::string low = ToLowerA(fnU8);
            if (low.ends_with(".part") || low.ends_with(".tmp") || low.ends_with(".crdownload") || low.ends_with(".meta")) continue;
            uint64_t sz = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
            if (sz == 0) continue;
            Entry e;
            e.fullPath  = dir + L"\\" + fnW;
            e.normKey   = NormArchiveKeyA(fnU8);
            e.sizeBytes = sz;
            if (!byExactLow.count(low)) byExactLow[low] = e;
            if (sz >= 1024) bySize[sz].push_back(e);
            all.push_back(std::move(e));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }

    bool FindMatch(const std::string& expectedName, uint64_t expectedSize, std::wstring& outPath) const {
        if (expectedName.empty()) return false;
        std::string low = ToLowerA(expectedName);
        if (auto it = byExactLow.find(low); it != byExactLow.end()) {
            // Exact filename match (if expectedSize > 0, accept exact size or when manual/browser download might differ slightly? Always accept exact filename if non-empty!)
            if (expectedSize == 0 || it->second.sizeBytes == expectedSize) {
                outPath = it->second.fullPath;
                return true;
            }
        }
        // Exact byte-size match (handles LoversLab/GoogleDrive renamed downloads, e.g. missing numeric prefix!)
        if (expectedSize >= 4096) {
            if (auto itSz = bySize.find(expectedSize); itSz != bySize.end() && !itSz->second.empty()) {
                if (itSz->second.size() == 1) {
                    outPath = itSz->second[0].fullPath;
                    return true;
                }
                std::string wantKey = NormArchiveKeyA(expectedName);
                for (const auto& cand : itSz->second) {
                    if (!wantKey.empty() && !cand.normKey.empty() &&
                        (cand.normKey.find(wantKey) != std::string::npos || wantKey.find(cand.normKey) != std::string::npos)) {
                        outPath = cand.fullPath;
                        return true;
                    }
                }
            }
        }
        // Normalized alphanumeric filename match (handles LoversLab numeric prefixes like 1387286231_UAPv2.6.64-1.7z vs UAPv2.6.64-1.7z)
        std::string wantKey = NormArchiveKeyA(expectedName);
        if (wantKey.size() >= 8) {
            for (const auto& cand : all) {
                if (cand.normKey.size() >= 8 &&
                    (cand.normKey.find(wantKey) != std::string::npos || wantKey.find(cand.normKey) != std::string::npos)) {
                    outPath = cand.fullPath;
                    return true;
                }
            }
        }
        return false;
    }
};

// Parse .wabbajack modlist JSON (shared by Inspect & Install)
bool ParseWabbajackModlistJson(const JsonValue& root,
                               const std::wstring& wjPath,
                               const std::wstring& workspaceRoot,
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

    std::string slug = "wj_" + SanitizeSlugA(outInfo.name, "modlist");
    std::wstring profileDlDir = stratum::engines::ResolveProfilesRoot(workspaceRoot) + L"\\" + Utf8ToWide(slug) + L"\\downloads";
    outInfo.downloadsDestDir  = !optionalDownloadsDir.empty() ? optionalDownloadsDir : profileDlDir;

    LocalArchiveIndex localIdx;
    localIdx.ScanDir(optionalDownloadsDir);
    localIdx.ScanDir(profileDlDir);

    // Parse Archives[]
    if (auto* arr = root.get("Archives"); arr && arr->isArray()) {
        outInfo.archives.reserve(arr->asArray().size());
        for (const auto& a : arr->asArray()) {
            if (!a.isObject()) continue;
            WabbajackArchiveInfo ai;
            ai.hashBase64 = GetJsonStr(a, "Hash");
            ai.name       = GetJsonStr(a, "Name");
            ai.sizeBytes  = GetJsonU64(a, "Size");
            std::string metaStr = GetJsonStr(a, "Meta");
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
                    if (ai.url.empty()) ai.url = ExtractMetaUrlA(metaStr);
                    outInfo.cdnArchiveCount++;
                    outInfo.totalDownloadBytes += ai.sizeBytes;
                } else if (tp.find("http") != std::string::npos) {
                    ai.sourceType = "http";
                    ai.url        = GetJsonStr(*st, "Url");
                    if (ai.url.empty()) ai.url = ExtractMetaUrlA(metaStr);
                    outInfo.httpArchiveCount++;
                    outInfo.totalDownloadBytes += ai.sizeBytes;
                } else {
                    ai.sourceType = "manual";
                    ai.url        = GetJsonStr(*st, "Url");
                    if (ai.url.empty()) ai.url = GetJsonStr(*st, "URL");
                    if (ai.url.empty()) ai.url = GetJsonStr(*st, "Uri");
                    if (ai.url.empty()) ai.url = GetJsonStr(*st, "ManualUrl");
                    if (tp.find("googledrive") != std::string::npos) {
                        std::string gdId = GetJsonStr(*st, "Id");
                        if (!gdId.empty()) {
                            ai.url = "https://drive.usercontent.google.com/download?id=" + gdId + "&export=download&confirm=t";
                        }
                        if (ai.prompt.empty()) ai.prompt = "Google Drive — скачается автоматически или нажмите «Все равно скачать»";
                    }
                    if (ai.url.empty()) ai.url = ExtractMetaUrlA(metaStr);
                    // Upgrade plain http:// LoversLab links to https:// for browser safety policy
                    if (ai.url.rfind("http://www.loverslab.com/", 0) == 0) {
                        ai.url.replace(0, 7, "https://");
                    } else if (ai.url.rfind("http://loverslab.com/", 0) == 0) {
                        ai.url.replace(0, 7, "https://www.");
                    }
                    std::string pr = StripQuotesA(GetJsonStr(*st, "Prompt"));
                    if (!pr.empty()) ai.prompt = pr;
                    outInfo.manualArchiveCount++;
                    outInfo.totalDownloadBytes += ai.sizeBytes;
                }
            } else {
                ai.sourceType = "manual";
                ai.url        = ExtractMetaUrlA(metaStr);
                outInfo.manualArchiveCount++;
            }

            // Check local downloads index (both optionalDownloadsDir and profile\downloads!)
            if (!ai.name.empty() && ai.sourceType != "game_file") {
                std::wstring matchedPath;
                if (localIdx.FindMatch(ai.name, ai.sizeBytes, matchedPath)) {
                    ai.foundLocally = true;
                    ai.localPath    = matchedPath;
                }
            }

            if (ai.sourceType == "manual") {
                WabbajackManualItem mi;
                mi.name       = !ai.prompt.empty() ? ai.prompt : (!ai.modName.empty() ? ai.modName : ai.name);
                mi.fileName   = ai.name;
                mi.url        = ai.url;
                mi.prompt     = ai.prompt;
                mi.sourceType = ai.sourceType;
                mi.sizeBytes  = ai.sizeBytes;
                mi.downloaded = ai.foundLocally;
                outInfo.manualItems.push_back(std::move(mi));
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

// ==================== CLEAN-ROOM RFC 1952 GZIP / RFC 1951 DEFLATE INFLATE + 4-THREAD CHUNKED ARCHIVE DOWNLOADER ====================
struct WjBitReader {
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

struct WjHuffTable {
    static constexpr int kMaxBits = 15;
    std::array<int, kMaxBits + 1> counts{};
    std::vector<uint16_t> symbols;

    bool Build(const uint8_t* lengths, int numSyms) {
        counts.fill(0);
        for (int i = 0; i < numSyms; ++i) {
            if (lengths[i] > kMaxBits) return false;
            counts[lengths[i]]++;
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

    int Decode(WjBitReader& br) const {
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

bool InflateRawDeflateLocal(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out, size_t maxOutBytes = 32 * 1024 * 1024) {
    out.clear();
    if (!src || srcLen == 0) return false;
    WjBitReader br{ src, srcLen, 0, 0, 0 };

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

    WjHuffTable fixedLit, fixedDist;
    bool fixedBuilt = false;

    for (;;) {
        if (!br.EnsureBits(3)) return false;
        uint32_t bfinal = br.ReadBits(1);
        uint32_t btype  = br.ReadBits(2);
        if (btype == 0) {
            br.AlignByte();
            if (br.pos + 4 > br.size) return false;
            uint16_t len  = static_cast<uint16_t>(br.data[br.pos] | (static_cast<uint16_t>(br.data[br.pos + 1]) << 8));
            uint16_t nlen = static_cast<uint16_t>(br.data[br.pos + 2] | (static_cast<uint16_t>(br.data[br.pos + 3]) << 8));
            br.pos += 4;
            if ((len ^ 0xFFFFu) != nlen || br.pos + len > br.size) return false;
            if (out.size() + len > maxOutBytes) return false;
            out.insert(out.end(), br.data + br.pos, br.data + br.pos + len);
            br.pos += len;
        } else if (btype == 1 || btype == 2) {
            WjHuffTable dynLit, dynDist;
            const WjHuffTable* litT = nullptr;
            const WjHuffTable* distT = nullptr;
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
                WjHuffTable clTab;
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

bool GzipDecompressLocal(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out) {
    out.clear();
    if (!src || srcLen == 0) return false;
    // If server already returned uncompressed JSON text, pass through cleanly
    size_t skipWs = 0;
    while (skipWs < srcLen && (src[skipWs] == ' ' || src[skipWs] == '\t' || src[skipWs] == '\r' || src[skipWs] == '\n')) ++skipWs;
    if (skipWs < srcLen && (src[skipWs] == '{' || src[skipWs] == '[')) {
        out.assign(src, src + srcLen);
        return true;
    }
    if (srcLen < 18 || src[0] != 0x1F || src[1] != 0x8B || src[2] != 0x08) return false;
    uint8_t flg = src[3];
    size_t pos = 10;
    if (flg & 0x04) { // FEXTRA
        if (pos + 2 > srcLen) return false;
        uint16_t xlen = static_cast<uint16_t>(src[pos] | (static_cast<uint16_t>(src[pos + 1]) << 8));
        pos += 2 + xlen;
    }
    if (flg & 0x08) { // FNAME
        while (pos < srcLen && src[pos] != 0) ++pos;
        if (pos >= srcLen) return false;
        ++pos;
    }
    if (flg & 0x10) { // FCOMMENT
        while (pos < srcLen && src[pos] != 0) ++pos;
        if (pos >= srcLen) return false;
        ++pos;
    }
    if (flg & 0x02) { // FHCRC
        pos += 2;
    }
    if (pos + 8 > srcLen) return false;
    return InflateRawDeflateLocal(src + pos, srcLen - pos - 8, out);
}

// RFC 1950 Zlib inflate (wraps InflateRawDeflateLocal)
bool ZlibInflateLocal(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out, size_t maxOutBytes = 128 * 1024 * 1024) {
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
    return InflateRawDeflateLocal(src + start, srcLen - start, out, maxOutBytes);
}

// Clean-room LZ4 block decompressor (for Skyrim SE v105 .bsa archives)
bool Lz4BlockDecompressLocal(const uint8_t* src, size_t srcLen, uint32_t expectedUnpacked, std::vector<uint8_t>& out) {
    out.clear();
    if (!src || expectedUnpacked > 128 * 1024 * 1024) return false;
    out.reserve(expectedUnpacked);
    size_t ip = 0;
    while (ip < srcLen) {
        uint8_t token = src[ip++];
        size_t litLen = token >> 4;
        if (litLen == 15) {
            while (ip < srcLen) {
                uint8_t add = src[ip++];
                litLen += add;
                if (add != 255) break;
            }
        }
        if (ip + litLen > srcLen || out.size() + litLen > expectedUnpacked + 65536) return false;
        out.insert(out.end(), src + ip, src + ip + litLen);
        ip += litLen;
        if (ip >= srcLen) break;
        if (ip + 2 > srcLen) return false;
        uint16_t offset = static_cast<uint16_t>(src[ip] | (static_cast<uint16_t>(src[ip + 1]) << 8));
        ip += 2;
        if (offset == 0 || offset > out.size()) return false;
        size_t matchLen = (token & 0x0F) + 4;
        if ((token & 0x0F) == 15) {
            while (ip < srcLen) {
                uint8_t add = src[ip++];
                matchLen += add;
                if (add != 255) break;
            }
        }
        if (out.size() + matchLen > expectedUnpacked + 65536) return false;
        size_t copyPos = out.size() - offset;
        for (size_t k = 0; k < matchLen; ++k) out.push_back(out[copyPos + k]);
    }
    return true;
}

// ==================== CLEAN-ROOM LAZY INDEXED BETHESDA .BA2 (GNRL/DX10) & .BSA (v103/104/105) EXTRACTOR ====================
inline uint16_t RdLe16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8)); }
inline uint32_t RdLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
inline uint64_t RdLe64(const uint8_t* p) {
    return static_cast<uint64_t>(RdLe32(p)) | (static_cast<uint64_t>(RdLe32(p + 4)) << 32);
}
inline void WrLe32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFF);
}

std::string NormalizeBethesdaMemberKey(std::string s) {
    for (char& c : s) {
        if (c == '/') c = '\\';
        else if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    while (!s.empty() && s.front() == '\\') s.erase(s.begin());
    return s;
}

bool IsBethesdaArchivePathW(const std::wstring& p) {
    std::wstring lw = ToLowerW(p);
    return lw.ends_with(L".ba2") || lw.ends_with(L".bsa");
}

struct BethesdaArchiveIndex {
    struct ChunkRef {
        uint64_t offset = 0;
        uint32_t packedSize = 0;
        uint32_t unpackedSize = 0;
    };
    struct Entry {
        bool isDx10 = false;
        bool isBsa = false;
        bool bsaCompressed = false;
        bool bsaLz4 = false;
        bool bsaEmbedName = false;
        uint64_t offset = 0;
        uint32_t packedSize = 0;
        uint32_t unpackedSize = 0;
        // DX10 texture metadata
        uint16_t width = 0;
        uint16_t height = 0;
        uint8_t  numMips = 0;
        uint8_t  dxgiFmt = 0;
        bool     isCubemap = false;
        std::vector<ChunkRef> chunks;
    };

    bool valid = false;
    std::wstring archivePath;
    std::unordered_map<std::string, Entry> entries;
    std::unordered_map<std::string, std::wstring> extractedCache;

    bool OpenAndIndex(const std::wstring& path) {
        archivePath = path;
        valid = false;
        entries.clear();
        HANDLE h = CreateFileW(ToLongPathW(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;

        auto readAt = [&](uint64_t off, void* dst, DWORD len) -> bool {
            LARGE_INTEGER li{}; li.QuadPart = static_cast<LONGLONG>(off);
            if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) return false;
            size_t got = 0;
            uint8_t* p = static_cast<uint8_t*>(dst);
            while (got < len) {
                DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - got, 32ULL * 1024 * 1024));
                DWORD rd = 0;
                if (!ReadFile(h, p + got, chunk, &rd, nullptr) || rd == 0) return false;
                got += rd;
            }
            return true;
        };

        LARGE_INTEGER fsz{};
        if (!GetFileSizeEx(h, &fsz) || fsz.QuadPart < 24) { CloseHandle(h); return false; }
        uint64_t fileTotalBytes = static_cast<uint64_t>(fsz.QuadPart);

        uint8_t magic[12]{};
        if (!readAt(0, magic, 12)) { CloseHandle(h); return false; }

        if (std::memcmp(magic, "BTDX", 4) == 0) {
            uint8_t hdr[24]{};
            if (!readAt(0, hdr, 24)) { CloseHandle(h); return false; }
            uint32_t ver = RdLe32(hdr + 4);
            bool isGnrl = (std::memcmp(hdr + 8, "GNRL", 4) == 0);
            bool isDx10 = (std::memcmp(hdr + 8, "DX10", 4) == 0);
            uint32_t numFiles = RdLe32(hdr + 12);
            uint64_t nameTableOff = RdLe64(hdr + 16);
            if ((!isGnrl && !isDx10) || (ver != 1 && ver != 7 && ver != 8) || numFiles == 0 || numFiles > 500000 ||
                nameTableOff < 24 || nameTableOff >= fileTotalBytes) {
                CloseHandle(h);
                return false;
            }

            // Read name table once
            uint64_t nameBytes = fileTotalBytes - nameTableOff;
            if (nameBytes > 128ULL * 1024 * 1024) { CloseHandle(h); return false; }
            std::vector<uint8_t> nameBuf(static_cast<size_t>(nameBytes));
            if (!readAt(nameTableOff, nameBuf.data(), static_cast<DWORD>(nameBytes))) { CloseHandle(h); return false; }

            std::vector<std::string> names;
            names.reserve(numFiles);
            size_t np = 0;
            for (uint32_t i = 0; i < numFiles && np + 2 <= nameBuf.size(); ++i) {
                uint16_t nlen = RdLe16(nameBuf.data() + np);
                np += 2;
                if (np + nlen > nameBuf.size()) break;
                names.emplace_back(reinterpret_cast<const char*>(nameBuf.data() + np), nlen);
                np += nlen;
            }
            if (names.size() != numFiles) { CloseHandle(h); return false; }

            entries.reserve(numFiles);
            if (isGnrl) {
                size_t recBytes = static_cast<size_t>(numFiles) * 36;
                std::vector<uint8_t> recs(recBytes);
                if (!readAt(24, recs.data(), static_cast<DWORD>(recBytes))) { CloseHandle(h); return false; }
                for (uint32_t i = 0; i < numFiles; ++i) {
                    const uint8_t* r = recs.data() + static_cast<size_t>(i) * 36;
                    Entry e;
                    e.offset       = RdLe64(r + 16);
                    e.packedSize   = RdLe32(r + 24);
                    e.unpackedSize = RdLe32(r + 28);
                    entries[NormalizeBethesdaMemberKey(names[i])] = std::move(e);
                }
            } else { // DX10
                uint64_t cur = 24;
                uint8_t thdr[24]{};
                uint8_t ch[24]{};
                for (uint32_t i = 0; i < numFiles; ++i) {
                    if (!readAt(cur, thdr, 24)) { CloseHandle(h); return false; }
                    cur += 24;
                    uint8_t numChunks = thdr[13];
                    Entry e;
                    e.isDx10    = true;
                    e.height    = RdLe16(thdr + 16);
                    e.width     = RdLe16(thdr + 18);
                    e.numMips   = thdr[20];
                    e.dxgiFmt   = thdr[21];
                    e.isCubemap = (thdr[22] != 0);
                    e.chunks.reserve(numChunks);
                    for (uint8_t c = 0; c < numChunks; ++c) {
                        if (!readAt(cur, ch, 24)) { CloseHandle(h); return false; }
                        cur += 24;
                        ChunkRef cr;
                        cr.offset       = RdLe64(ch + 0);
                        cr.packedSize   = RdLe32(ch + 8);
                        cr.unpackedSize = RdLe32(ch + 12);
                        e.chunks.push_back(cr);
                    }
                    entries[NormalizeBethesdaMemberKey(names[i])] = std::move(e);
                }
            }
            valid = true;
            CloseHandle(h);
            return true;
        }

        if (std::memcmp(magic, "BSA\0", 4) == 0) {
            uint8_t hdr[36]{};
            if (!readAt(0, hdr, 36)) { CloseHandle(h); return false; }
            uint32_t ver          = RdLe32(hdr + 4);
            uint32_t hdrOff       = RdLe32(hdr + 8);
            uint32_t archiveFlags = RdLe32(hdr + 12);
            uint32_t folderCount  = RdLe32(hdr + 16);
            uint32_t fileCount    = RdLe32(hdr + 20);
            uint32_t totFldrLen   = RdLe32(hdr + 24);
            uint32_t totFileLen   = RdLe32(hdr + 28);
            if ((ver != 103 && ver != 104 && ver != 105) || folderCount == 0 || fileCount == 0 || fileCount > 500000) {
                CloseHandle(h);
                return false;
            }
            bool hasDirNames  = (archiveFlags & 0x001) != 0;
            bool hasFileNames = (archiveFlags & 0x002) != 0;
            bool defComp      = (archiveFlags & 0x004) != 0;
            bool embedNames   = (ver >= 104) && ((archiveFlags & 0x100) != 0);
            if (!hasFileNames) { CloseHandle(h); return false; }

            size_t fRecSz = (ver == 105) ? 24 : 16;
            std::vector<uint8_t> fRecs(static_cast<size_t>(folderCount) * fRecSz);
            if (!readAt(hdrOff, fRecs.data(), static_cast<DWORD>(fRecs.size()))) { CloseHandle(h); return false; }

            uint64_t fileBlocksStart  = hdrOff + fRecs.size();
            uint64_t fileNameTableOff = fileBlocksStart + (hasDirNames ? (totFldrLen + folderCount) : 0) + static_cast<uint64_t>(fileCount) * 16;
            if (fileNameTableOff + totFileLen > fileTotalBytes) { CloseHandle(h); return false; }
            std::vector<uint8_t> fnTable(totFileLen);
            if (!readAt(fileNameTableOff, fnTable.data(), totFileLen)) { CloseHandle(h); return false; }

            std::vector<std::string> fileNames;
            fileNames.reserve(fileCount);
            size_t fnPos = 0;
            while (fnPos < fnTable.size() && fileNames.size() < fileCount) {
                size_t end = fnPos;
                while (end < fnTable.size() && fnTable[end] != 0) ++end;
                fileNames.emplace_back(reinterpret_cast<const char*>(fnTable.data() + fnPos), end - fnPos);
                fnPos = end + 1;
            }

            entries.reserve(fileCount);
            uint64_t curBlockOff = fileBlocksStart;
            size_t globalFileIdx = 0;
            for (uint32_t fi = 0; fi < folderCount; ++fi) {
                uint32_t cnt = RdLe32(fRecs.data() + fi * fRecSz + 8);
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
                std::vector<uint8_t> fEnts(static_cast<size_t>(cnt) * 16);
                if (!fEnts.empty() && !readAt(curBlockOff, fEnts.data(), static_cast<DWORD>(fEnts.size()))) break;
                curBlockOff += fEnts.size();

                for (uint32_t j = 0; j < cnt && globalFileIdx < fileNames.size(); ++j, ++globalFileIdx) {
                    uint32_t szField = RdLe32(fEnts.data() + j * 16 + 8);
                    uint32_t dataOff = RdLe32(fEnts.data() + j * 16 + 12);
                    Entry e;
                    e.isBsa         = true;
                    e.bsaCompressed = defComp ^ ((szField & 0x40000000u) != 0);
                    e.bsaLz4        = (ver == 105);
                    e.bsaEmbedName  = embedNames;
                    e.offset        = dataOff;
                    e.packedSize    = szField & 0x3FFFFFFFu;
                    std::string fullRel = folderName.empty() ? fileNames[globalFileIdx] : (folderName + "\\" + fileNames[globalFileIdx]);
                    entries[NormalizeBethesdaMemberKey(fullRel)] = std::move(e);
                }
            }
            valid = !entries.empty();
            CloseHandle(h);
            return valid;
        }

        CloseHandle(h);
        return false;
    }

    bool ExtractMember(const std::string& rawMemberRel, const std::wstring& outDir, std::wstring& outFilePath) {
        if (!valid) return false;
        std::string key = NormalizeBethesdaMemberKey(rawMemberRel);
        auto itC = extractedCache.find(key);
        if (itC != extractedCache.end()) {
            if (itC->second.empty()) return false;
            outFilePath = itC->second;
            return true;
        }
        auto itE = entries.find(key);
        if (itE == entries.end()) return false;
        const Entry& e = itE->second;

        HANDLE h = CreateFileW(ToLongPathW(archivePath).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        auto readAt = [&](uint64_t off, void* dst, DWORD len) -> bool {
            LARGE_INTEGER li{}; li.QuadPart = static_cast<LONGLONG>(off);
            if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) return false;
            size_t got = 0;
            uint8_t* p = static_cast<uint8_t*>(dst);
            while (got < len) {
                DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - got, 32ULL * 1024 * 1024));
                DWORD rd = 0;
                if (!ReadFile(h, p + got, chunk, &rd, nullptr) || rd == 0) return false;
                got += rd;
            }
            return true;
        };

        std::vector<uint8_t> outBytes;
        bool ok = false;

        if (!e.isBsa && !e.isDx10) {
            // BA2 GNRL
            if (e.packedSize == 0) {
                outBytes.resize(e.unpackedSize);
                ok = (e.unpackedSize == 0) || readAt(e.offset, outBytes.data(), e.unpackedSize);
            } else {
                std::vector<uint8_t> comp(e.packedSize);
                if (readAt(e.offset, comp.data(), e.packedSize)) {
                    ok = ZlibInflateLocal(comp.data(), comp.size(), outBytes, std::max<size_t>(e.unpackedSize + 4096, 64ULL * 1024 * 1024));
                }
            }
        } else if (e.isDx10) {
            // BA2 DX10 -> reconstruct exact DDS header + decompressed mip chunks
            uint8_t dds[148]{};
            bool useDx10Hdr = false;
            uint32_t pitchOrLin = 0;
            bool isBlock = false;
            uint32_t blockBytes = 16;
            uint32_t fourCC = 0;
            uint32_t pfFlags = 0x4; // DDPF_FOURCC
            uint32_t rgbBits = 0, rMask = 0, gMask = 0, bMask = 0, aMask = 0;

            switch (e.dxgiFmt) {
                case 71: isBlock = true; blockBytes = 8;  fourCC = 0x31545844; break; // BC1_UNORM -> DXT1
                case 74: isBlock = true; blockBytes = 16; fourCC = 0x33545844; break; // BC2_UNORM -> DXT3
                case 77: isBlock = true; blockBytes = 16; fourCC = 0x35545844; break; // BC3_UNORM -> DXT5
                case 80: isBlock = true; blockBytes = 8;  fourCC = 0x55344342; break; // BC4_UNORM -> BC4U
                case 83: isBlock = true; blockBytes = 16; fourCC = 0x32495441; break; // BC5_UNORM -> ATI2
                case 87: pfFlags = 0x41; rgbBits = 32; rMask = 0x00FF0000; gMask = 0x0000FF00; bMask = 0x000000FF; aMask = 0xFF000000; break; // B8G8R8A8_UNORM
                case 88: pfFlags = 0x40; rgbBits = 32; rMask = 0x00FF0000; gMask = 0x0000FF00; bMask = 0x000000FF; break; // B8G8R8X8_UNORM
                case 28: pfFlags = 0x41; rgbBits = 32; rMask = 0x000000FF; gMask = 0x0000FF00; bMask = 0x00FF0000; aMask = 0xFF000000; break; // R8G8B8A8_UNORM
                case 61: pfFlags = 0x20000; rgbBits = 8; rMask = 0xFF; break; // R8_UNORM
                default:
                    useDx10Hdr = true;
                    fourCC = 0x30315844; // "DX10"
                    isBlock = (e.dxgiFmt == 72 || e.dxgiFmt == 75 || e.dxgiFmt == 78 || e.dxgiFmt == 81 ||
                               e.dxgiFmt == 84 || e.dxgiFmt == 95 || e.dxgiFmt == 96 || e.dxgiFmt == 98 || e.dxgiFmt == 99);
                    blockBytes = (e.dxgiFmt == 72 || e.dxgiFmt == 81) ? 8 : 16;
                    break;
            }
            if (isBlock) {
                uint32_t bw = std::max<uint32_t>(1, (e.width + 3u) / 4u);
                uint32_t bh = std::max<uint32_t>(1, (e.height + 3u) / 4u);
                pitchOrLin = bw * bh * blockBytes;
            } else {
                pitchOrLin = static_cast<uint32_t>(e.width) * (rgbBits ? (rgbBits / 8u) : 4u);
            }
            std::memcpy(dds, "DDS ", 4);
            WrLe32(dds + 4, 124);
            uint32_t ddsFlags = 0x00001007u | (e.numMips > 1 ? 0x00020000u : 0u) | (isBlock ? 0x00080000u : 0x00000008u);
            WrLe32(dds + 8,  ddsFlags);
            WrLe32(dds + 12, e.height);
            WrLe32(dds + 16, e.width);
            WrLe32(dds + 20, pitchOrLin);
            WrLe32(dds + 24, 1);
            WrLe32(dds + 28, e.numMips);
            WrLe32(dds + 76, 32);
            WrLe32(dds + 80, pfFlags);
            WrLe32(dds + 84, fourCC);
            WrLe32(dds + 88, rgbBits);
            WrLe32(dds + 92, rMask);
            WrLe32(dds + 96, gMask);
            WrLe32(dds + 100, bMask);
            WrLe32(dds + 104, aMask);
            WrLe32(dds + 108, 0x00001000u | (e.numMips > 1 ? 0x00400008u : 0u));
            WrLe32(dds + 112, e.isCubemap ? 0x0000FE00u : 0u);
            size_t hdrLen = 128;
            if (useDx10Hdr) {
                WrLe32(dds + 128, e.dxgiFmt);
                WrLe32(dds + 132, 3); // D3D10_RESOURCE_DIMENSION_TEXTURE2D
                WrLe32(dds + 136, e.isCubemap ? 4u : 0u);
                WrLe32(dds + 140, 1);
                WrLe32(dds + 144, 0);
                hdrLen = 148;
            }
            outBytes.assign(dds, dds + hdrLen);
            ok = true;
            for (const auto& cr : e.chunks) {
                if (cr.packedSize == 0) {
                    size_t prev = outBytes.size();
                    outBytes.resize(prev + cr.unpackedSize);
                    if (cr.unpackedSize > 0 && !readAt(cr.offset, outBytes.data() + prev, cr.unpackedSize)) { ok = false; break; }
                } else {
                    std::vector<uint8_t> comp(cr.packedSize), rawChunk;
                    if (!readAt(cr.offset, comp.data(), cr.packedSize) ||
                        !ZlibInflateLocal(comp.data(), comp.size(), rawChunk, std::max<size_t>(cr.unpackedSize + 4096, 64ULL * 1024 * 1024))) {
                        ok = false; break;
                    }
                    outBytes.insert(outBytes.end(), rawChunk.begin(), rawChunk.end());
                }
            }
        } else {
            // BSA v103/104/105
            uint64_t readOff = e.offset;
            uint32_t dataSz  = e.packedSize;
            if (e.bsaEmbedName) {
                uint8_t elen = 0;
                if (readAt(readOff, &elen, 1) && dataSz > static_cast<uint32_t>(1 + elen)) {
                    readOff += 1 + elen;
                    dataSz  -= static_cast<uint32_t>(1 + elen);
                } else {
                    CloseHandle(h);
                    extractedCache[key] = L"";
                    return false;
                }
            }
            if (!e.bsaCompressed) {
                outBytes.resize(dataSz);
                ok = (dataSz == 0) || readAt(readOff, outBytes.data(), dataSz);
            } else if (dataSz > 4) {
                uint32_t unpSz = 0;
                if (readAt(readOff, &unpSz, 4)) {
                    std::vector<uint8_t> comp(dataSz - 4);
                    if (readAt(readOff + 4, comp.data(), dataSz - 4)) {
                        if (e.bsaLz4) ok = Lz4BlockDecompressLocal(comp.data(), comp.size(), unpSz, outBytes);
                        else          ok = ZlibInflateLocal(comp.data(), comp.size(), outBytes, std::max<size_t>(unpSz + 4096, 64ULL * 1024 * 1024));
                    }
                }
            }
        }
        CloseHandle(h);

        if (!ok) {
            extractedCache[key] = L"";
            return false;
        }

        std::wstring dstPath = outDir + L"\\" + Utf8ToWide(key);
        EnsureDirectoriesW(ParentDirW(dstPath));
        HANDLE hw = CreateFileW(ToLongPathW(dstPath).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hw == INVALID_HANDLE_VALUE) {
            extractedCache[key] = L"";
            return false;
        }
        size_t put = 0;
        bool wrOk = true;
        while (put < outBytes.size()) {
            DWORD chunk = static_cast<DWORD>(std::min<size_t>(outBytes.size() - put, 16ULL * 1024 * 1024));
            DWORD wr = 0;
            if (!WriteFile(hw, outBytes.data() + put, chunk, &wr, nullptr) || wr == 0) { wrOk = false; break; }
            put += wr;
        }
        CloseHandle(hw);
        if (!wrOk) {
            DeleteFileW(ToLongPathW(dstPath).c_str());
            extractedCache[key] = L"";
            return false;
        }
        extractedCache[key] = dstPath;
        outFilePath = dstPath;
        return true;
    }
};

// One-pass recursive file scanner for O(1) RAM case-insensitive lookup inside extracted mod archives
void IndexExtractedDirFilesW(const std::wstring& rootDir,
                             const std::wstring& relPrefix,
                             std::unordered_map<std::wstring, std::wstring>& outMap) {
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(ToLongPathW(rootDir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == L'.' && (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
        std::wstring name(fd.cFileName);
        std::wstring full = rootDir + L"\\" + name;
        std::wstring rel  = relPrefix.empty() ? name : (relPrefix + L"\\" + name);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            IndexExtractedDirFilesW(full, rel, outMap);
        } else {
            outMap[ToLowerW(rel)] = full;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

struct ParsedHttpEndpoint {
    bool ok = false;
    bool isHttps = true;
    std::wstring host;
    INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
    std::string encodedBasePath; // starts with '/', no trailing '/'
};

std::string EncodeRawPathCharsA(const std::string& path) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(path.size() + 16);
    for (unsigned char c : path) {
        if (c == ' ') out += "%20";
        else if (c == '\'') out += "%27";
        else if (c == '#') out += "%23";
        else if (c == '[') out += "%5B";
        else if (c == ']') out += "%5D";
        else if (c >= 0x80 || c < 0x20) {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0xF]);
            out.push_back(kHex[c & 0xF]);
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

ParsedHttpEndpoint ParseChunkedBaseUrl(const std::string& rawUrl) {
    ParsedHttpEndpoint ep;
    std::string u = TrimA(rawUrl);
    if (u.rfind("https://", 0) == 0) {
        ep.isHttps = true;
        ep.port = INTERNET_DEFAULT_HTTPS_PORT;
        u = u.substr(8);
    } else if (u.rfind("http://", 0) == 0) {
        ep.isHttps = false;
        ep.port = INTERNET_DEFAULT_HTTP_PORT;
        u = u.substr(7);
    } else {
        return ep;
    }
    size_t sl = u.find('/');
    std::string hostPort = (sl == std::string::npos) ? u : u.substr(0, sl);
    std::string path     = (sl == std::string::npos) ? "" : u.substr(sl);
    size_t colon = hostPort.rfind(':');
    if (colon != std::string::npos) {
        std::string portStr = hostPort.substr(colon + 1);
        int pv = std::atoi(portStr.c_str());
        if (pv > 0 && pv <= 65535) {
            ep.port = static_cast<INTERNET_PORT>(pv);
            hostPort.resize(colon);
        }
    }
    if (hostPort.empty()) return ep;
    while (!path.empty() && path.back() == '/') path.pop_back();
    ep.host = Utf8ToWide(hostPort);
    ep.encodedBasePath = EncodeRawPathCharsA(path);
    ep.ok = true;
    return ep;
}

bool HttpGetBytesKeepAlive(HINTERNET hConnect,
                           bool isHttps,
                           const std::wstring& pathAndQuery,
                           std::vector<uint8_t>& outBytes,
                           const std::atomic<bool>& cancelFlag,
                           std::string& outErr) {
    outBytes.clear();
    DWORD flags = isHttps ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hReq = WinHttpOpenRequest(hConnect, L"GET", pathAndQuery.c_str(),
                                        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hReq) { outErr = "winhttp_req_" + std::to_string(GetLastError()); return false; }
    DWORD redir = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(hReq, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof(redir));

    if (!WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(hReq, nullptr)) {
        outErr = "winhttp_send_" + std::to_string(GetLastError());
        WinHttpCloseHandle(hReq);
        return false;
    }

    DWORD status = 0, stLen = sizeof(status);
    WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &stLen, WINHTTP_NO_HEADER_INDEX);
    if (status < 200 || status >= 300) {
        outErr = "http_" + std::to_string(status);
        WinHttpCloseHandle(hReq);
        return false;
    }

    uint8_t buf[65536];
    while (true) {
        if (cancelFlag.load()) {
            outErr = "cancelled";
            WinHttpCloseHandle(hReq);
            return false;
        }
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hReq, &avail)) {
            outErr = "read_avail_" + std::to_string(GetLastError());
            WinHttpCloseHandle(hReq);
            return false;
        }
        if (avail == 0) break;
        DWORD toRead = static_cast<DWORD>(std::min<size_t>(avail, sizeof(buf)));
        DWORD rd = 0;
        if (!WinHttpReadData(hReq, buf, toRead, &rd)) {
            outErr = "read_data_" + std::to_string(GetLastError());
            WinHttpCloseHandle(hReq);
            return false;
        }
        if (rd == 0) break;
        outBytes.insert(outBytes.end(), buf, buf + rd);
    }
    WinHttpCloseHandle(hReq);
    return true;
}

// Generic chunked-archive downloader (<State.Url>/definition.json.gz + <State.Url>/parts/<Index>)
// Zero hardcoded hostnames — strictly reads State.Url from the user's .wabbajack manifest (BYOF).
bool DownloadChunkedArchiveToFile(const std::string& baseUrl,
                                  const std::wstring& destPath,
                                  const std::atomic<bool>& cancelFlag,
                                  std::function<void(uint64_t done, uint64_t total, double speedMBs)> onProgress,
                                  std::string& outError) {
    auto ep = ParseChunkedBaseUrl(baseUrl);
    if (!ep.ok) { outError = "invalid_chunked_url"; return false; }

    std::wstring ua = Utf8ToWide(std::string("STRATUM/") + STRATUM_VERSION_STR + " (Windows x64)");
    HINTERNET hSession = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) { outError = "winhttp_open_failed"; return false; }
    WinHttpSetTimeouts(hSession, 15000, 15000, 30000, 120000);

    HINTERNET hConnect = WinHttpConnect(hSession, ep.host.c_str(), ep.port, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        outError = "winhttp_connect_failed";
        return false;
    }

    // 1. Fetch & gunzip <baseUrl>/definition.json.gz (with 3 retries)
    std::wstring defPath = Utf8ToWide(ep.encodedBasePath + "/definition.json.gz");
    std::vector<uint8_t> defGz;
    bool gotDef = false;
    for (int attempt = 0; attempt < 3 && !cancelFlag.load(); ++attempt) {
        if (HttpGetBytesKeepAlive(hConnect, ep.isHttps, defPath, defGz, cancelFlag, outError)) {
            gotDef = true;
            break;
        }
        Sleep(300u * static_cast<DWORD>(attempt + 1));
    }
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    if (!gotDef) {
        if (outError.empty()) outError = "definition_fetch_failed";
        return false;
    }

    std::vector<uint8_t> defJsonBytes;
    if (!GzipDecompressLocal(defGz.data(), defGz.size(), defJsonBytes)) {
        outError = "definition_gunzip_failed";
        return false;
    }

    JsonValue defRoot;
    std::string parseErr;
    std::string defJsonStr(reinterpret_cast<const char*>(defJsonBytes.data()), defJsonBytes.size());
    if (!ParseJson(defJsonStr, defRoot, parseErr) || !defRoot.isObject()) {
        outError = "definition_json_invalid";
        return false;
    }

    struct ChunkPart {
        uint64_t index  = 0;
        uint64_t offset = 0;
        uint64_t size   = 0;
    };
    std::vector<ChunkPart> parts;
    uint64_t totalSize = GetJsonU64(defRoot, "Size");
    if (auto* pArr = defRoot.get("Parts"); pArr && pArr->isArray()) {
        parts.reserve(pArr->asArray().size());
        for (const auto& po : pArr->asArray()) {
            if (!po.isObject()) continue;
            ChunkPart cp;
            cp.index  = GetJsonU64(po, "Index");
            cp.offset = GetJsonU64(po, "Offset");
            cp.size   = GetJsonU64(po, "Size");
            parts.push_back(cp);
        }
    }
    if (parts.empty()) {
        outError = "definition_no_parts";
        return false;
    }
    std::sort(parts.begin(), parts.end(), [](const ChunkPart& a, const ChunkPart& b) {
        return a.offset < b.offset;
    });
    if (totalSize == 0) {
        for (const auto& p : parts) totalSize += p.size;
    }

    // 2. Pre-create and pre-size <destPath>.part
    EnsureDirectoriesW(ParentDirW(destPath));
    std::wstring tmpPath = destPath + L".part";
    HANDLE hFile = CreateFileW(ToLongPathW(tmpPath).c_str(), GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        outError = "cannot_create_chunked_file";
        return false;
    }
    if (totalSize > 0) {
        LARGE_INTEGER li{};
        li.QuadPart = static_cast<LONGLONG>(totalSize);
        if (SetFilePointerEx(hFile, li, nullptr, FILE_BEGIN)) {
            SetEndOfFile(hFile);
        }
    }

    // 3. Stream all parts concurrently across up to 4 keep-alive WinHTTP workers
    const size_t workerCount = std::min<size_t>(4, parts.size());
    std::atomic<size_t> nextPartIdx{0};
    std::atomic<uint64_t> doneBytes{0};
    std::atomic<bool> anyFailed{false};
    std::mutex fileMu, errMu, progMu;
    std::string firstErr;
    auto t0 = std::chrono::steady_clock::now();
    auto lastProgEmit = t0;

    auto workerFn = [&]() {
        HINTERNET wSess = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                      WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!wSess) {
            std::lock_guard<std::mutex> lk(errMu);
            if (firstErr.empty()) firstErr = "worker_session_failed";
            anyFailed.store(true);
            return;
        }
        WinHttpSetTimeouts(wSess, 15000, 15000, 30000, 120000);
        HINTERNET wConn = WinHttpConnect(wSess, ep.host.c_str(), ep.port, 0);
        if (!wConn) {
            WinHttpCloseHandle(wSess);
            std::lock_guard<std::mutex> lk(errMu);
            if (firstErr.empty()) firstErr = "worker_connect_failed";
            anyFailed.store(true);
            return;
        }

        std::vector<uint8_t> chunkBuf;
        while (!cancelFlag.load() && !anyFailed.load()) {
            size_t i = nextPartIdx.fetch_add(1);
            if (i >= parts.size()) break;
            const ChunkPart& part = parts[i];
            std::wstring partPath = Utf8ToWide(ep.encodedBasePath + "/parts/" + std::to_string(part.index));

            bool partOk = false;
            std::string pErr;
            for (int attempt = 0; attempt < 3 && !cancelFlag.load() && !anyFailed.load(); ++attempt) {
                if (HttpGetBytesKeepAlive(wConn, ep.isHttps, partPath, chunkBuf, cancelFlag, pErr)) {
                    if (part.size == 0 || chunkBuf.size() == part.size) {
                        partOk = true;
                        break;
                    }
                    pErr = "part_size_mismatch_" + std::to_string(part.index);
                }
                // Re-establish keep-alive connection on retry
                WinHttpCloseHandle(wConn);
                Sleep(250u * static_cast<DWORD>(attempt + 1));
                wConn = WinHttpConnect(wSess, ep.host.c_str(), ep.port, 0);
                if (!wConn) { pErr = "worker_reconnect_failed"; break; }
            }
            if (!partOk) {
                std::lock_guard<std::mutex> lk(errMu);
                if (firstErr.empty()) firstErr = "part_" + std::to_string(part.index) + "_" + pErr;
                anyFailed.store(true);
                break;
            }

            {
                std::lock_guard<std::mutex> lk(fileMu);
                LARGE_INTEGER li{};
                li.QuadPart = static_cast<LONGLONG>(part.offset);
                if (!SetFilePointerEx(hFile, li, nullptr, FILE_BEGIN)) {
                    std::lock_guard<std::mutex> elk(errMu);
                    if (firstErr.empty()) firstErr = "chunk_seek_failed";
                    anyFailed.store(true);
                    break;
                }
                size_t put = 0;
                while (put < chunkBuf.size()) {
                    DWORD toWrite = static_cast<DWORD>(std::min<size_t>(chunkBuf.size() - put, 4ULL * 1024 * 1024));
                    DWORD wr = 0;
                    if (!WriteFile(hFile, chunkBuf.data() + put, toWrite, &wr, nullptr) || wr == 0) {
                        std::lock_guard<std::mutex> elk(errMu);
                        if (firstErr.empty()) firstErr = "chunk_write_failed";
                        anyFailed.store(true);
                        break;
                    }
                    put += wr;
                }
            }
            if (anyFailed.load()) break;

            uint64_t nowDone = doneBytes.fetch_add(chunkBuf.size()) + chunkBuf.size();
            if (onProgress) {
                std::lock_guard<std::mutex> plk(progMu);
                auto nowTp = std::chrono::steady_clock::now();
                if (std::chrono::duration_cast<std::chrono::milliseconds>(nowTp - lastProgEmit).count() >= 250 ||
                    (totalSize > 0 && nowDone >= totalSize)) {
                    lastProgEmit = nowTp;
                    double sec = std::max(0.05, std::chrono::duration<double>(nowTp - t0).count());
                    double spd = (static_cast<double>(nowDone) / (1024.0 * 1024.0)) / sec;
                    onProgress(nowDone, totalSize, spd);
                }
            }
        }

        if (wConn) WinHttpCloseHandle(wConn);
        if (wSess) WinHttpCloseHandle(wSess);
    };

    std::vector<std::thread> workers;
    workers.reserve(workerCount);
    for (size_t w = 0; w < workerCount; ++w) workers.emplace_back(workerFn);
    for (auto& th : workers) if (th.joinable()) th.join();

    CloseHandle(hFile);

    if (cancelFlag.load()) {
        DeleteFileW(ToLongPathW(tmpPath).c_str());
        outError = "cancelled";
        return false;
    }
    if (anyFailed.load()) {
        DeleteFileW(ToLongPathW(tmpPath).c_str());
        outError = firstErr.empty() ? "chunked_download_failed" : firstErr;
        return false;
    }
    if (totalSize > 0 && FileSizeLocalW(tmpPath) != totalSize) {
        DeleteFileW(ToLongPathW(tmpPath).c_str());
        outError = "chunked_final_size_mismatch";
        return false;
    }
    if (!MoveFileExW(ToLongPathW(tmpPath).c_str(), ToLongPathW(destPath).c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(ToLongPathW(tmpPath).c_str());
        outError = "chunked_rename_failed";
        return false;
    }
    return true;
}

// Map a Wabbajack directive's MO2-relative `To` path -> STRATUM isolated profile destination path!
struct MappedDest {
    std::wstring fullPath;
    bool isGameRootMod = false;
    bool isModlistTxt = false;
    bool isActivePluginsTxt = false;
    std::wstring modFolderDir; // Non-empty when path sits inside profile\mods\<ModName>\...
};

// Write a valid 24-byte empty BTDX v1 BA2 archive stub (0 files, GNRL or DX10) so Fallout4.ini's
// sResourceStartUpArchiveList / SResourceArchiveList never errors when CreateBSA contents are unpacked loose!
bool WriteEmptyBa2StubW(const std::wstring& path) {
    EnsureDirectoriesW(ParentDirW(path));
    std::wstring low = ToLowerW(path);
    bool isTex = (low.find(L"textures") != std::wstring::npos);
    uint8_t hdr[24]{};
    hdr[0] = 'B'; hdr[1] = 'T'; hdr[2] = 'D'; hdr[3] = 'X';
    uint32_t ver = 1;
    std::memcpy(hdr + 4, &ver, 4);
    const char* tp = isTex ? "DX10" : "GNRL";
    std::memcpy(hdr + 8, tp, 4);
    uint32_t fcnt = 0;
    std::memcpy(hdr + 12, &fcnt, 4);
    uint64_t nameOff = 24;
    std::memcpy(hdr + 16, &nameOff, 8);
    HANDLE h = CreateFileW(ToLongPathW(path).c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    BOOL ok = WriteFile(h, hdr, sizeof(hdr), &wr, nullptr);
    CloseHandle(h);
    return ok && wr == sizeof(hdr);
}

// Clean-room native C++20 BTDX v1 (GNRL + DX10) BA2 packer for Wabbajack CreateBSA directives.
// Eliminates loose-over-BA2 priority inversions (e.g. Stock Game vanilla scripts overriding mod .ba2 archives!).
bool WriteAllBa2W(HANDLE h, const void* data, size_t len) {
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

bool PackCreateBsaToBa2W(const JsonValue& dirObj,
                         const std::wstring& srcBaseDir,
                         const std::wstring& outBa2Path,
                         uint32_t& outPackedFiles) {
    outPackedFiles = 0;
    const auto* stObj = dirObj.get("State");
    const auto* fsArr = dirObj.get("FileStates");
    if (!stObj || !stObj->isObject() || !fsArr || !fsArr->isArray()) return false;
    uint64_t ba2Type = GetJsonU64(*stObj, "Type", 0); // 0=GNRL, 1=DX10
    uint32_t ba2Ver  = static_cast<uint32_t>(GetJsonU64(*stObj, "Version", 1));
    if (ba2Ver == 0) ba2Ver = 1;

    EnsureDirectoriesW(ParentDirW(outBa2Path));
    if (ba2Type == 0) {
        struct GnrlItem {
            std::string relPath;
            std::wstring diskPath;
            uint32_t nameHash = 0, dirHash = 0, flags = 0x00100100u, align = 0xBAADF00Du, fileSize = 0;
            char ext[4]{};
            uint64_t dataOffset = 0;
        };
        std::vector<GnrlItem> items;
        items.reserve(fsArr->asArray().size());
        for (const auto& fs : fsArr->asArray()) {
            if (!fs.isObject()) continue;
            std::string rp = GetJsonStr(fs, "Path");
            if (rp.empty()) continue;
            for (char& c : rp) if (c == '/') c = '\\';
            std::wstring full = srcBaseDir + L"\\" + Utf8ToWide(rp);
            WIN32_FILE_ATTRIBUTE_DATA fad{};
            if (!GetFileAttributesExW(ToLongPathW(full).c_str(), GetFileExInfoStandard, &fad) ||
                (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                continue;
            }
            uint64_t sz64 = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
            GnrlItem it;
            it.relPath  = rp;
            it.diskPath = std::move(full);
            it.nameHash = static_cast<uint32_t>(GetJsonU64(fs, "NameHash", 0));
            it.dirHash  = static_cast<uint32_t>(GetJsonU64(fs, "DirHash", 0));
            it.flags    = static_cast<uint32_t>(GetJsonU64(fs, "Flags", 0x00100100u));
            it.align    = static_cast<uint32_t>(GetJsonU64(fs, "Align", 0xBAADF00Du));
            it.fileSize = static_cast<uint32_t>(sz64);
            std::string ext = GetJsonStr(fs, "Extension");
            for (size_t k = 0; k < 4 && k < ext.size(); ++k) it.ext[k] = ext[k];
            items.push_back(std::move(it));
        }

        uint64_t cursor = 24ULL + static_cast<uint64_t>(items.size()) * 36ULL;
        for (auto& it : items) { it.dataOffset = cursor; cursor += it.fileSize; }
        uint64_t nameTableOff = cursor;

        HANDLE hOut = CreateFileW(ToLongPathW(outBa2Path).c_str(), GENERIC_WRITE, 0, nullptr,
                                  CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hOut == INVALID_HANDLE_VALUE) return false;

        uint8_t hdr[24]{};
        std::memcpy(hdr, "BTDX", 4);
        std::memcpy(hdr + 4, &ba2Ver, 4);
        std::memcpy(hdr + 8, "GNRL", 4);
        uint32_t cnt = static_cast<uint32_t>(items.size());
        std::memcpy(hdr + 12, &cnt, 4);
        std::memcpy(hdr + 16, &nameTableOff, 8);

        std::vector<uint8_t> tbl(items.size() * 36ULL, 0);
        for (size_t i = 0; i < items.size(); ++i) {
            uint8_t* e = tbl.data() + i * 36ULL;
            const auto& it = items[i];
            std::memcpy(e + 0,  &it.nameHash,   4);
            std::memcpy(e + 4,  it.ext,         4);
            std::memcpy(e + 8,  &it.dirHash,    4);
            std::memcpy(e + 12, &it.flags,      4);
            std::memcpy(e + 16, &it.dataOffset, 8);
            uint32_t packSz = 0;
            std::memcpy(e + 24, &packSz,        4);
            std::memcpy(e + 28, &it.fileSize,   4);
            std::memcpy(e + 32, &it.align,      4);
        }

        bool ok = WriteAllBa2W(hOut, hdr, 24) && (tbl.empty() || WriteAllBa2W(hOut, tbl.data(), tbl.size()));
        std::vector<uint8_t> buf(4 * 1024 * 1024);
        for (const auto& it : items) {
            if (!ok) break;
            if (it.fileSize > 0) {
                HANDLE hIn = CreateFileW(ToLongPathW(it.diskPath).c_str(), GENERIC_READ, FILE_SHARE_READ,
                                         nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
                if (hIn == INVALID_HANDLE_VALUE) { ok = false; break; }
                uint32_t rem = it.fileSize;
                while (rem > 0) {
                    DWORD want = static_cast<DWORD>(std::min<size_t>(rem, buf.size()));
                    DWORD rd = 0;
                    if (!ReadFile(hIn, buf.data(), want, &rd, nullptr) || rd != want) { ok = false; break; }
                    if (!WriteAllBa2W(hOut, buf.data(), rd)) { ok = false; break; }
                    rem -= rd;
                }
                CloseHandle(hIn);
            }
        }
        if (ok) {
            std::vector<uint8_t> nt;
            nt.reserve(items.size() * 48);
            for (const auto& it : items) {
                uint16_t len = static_cast<uint16_t>(it.relPath.size());
                uint8_t lb[2]; std::memcpy(lb, &len, 2);
                nt.insert(nt.end(), lb, lb + 2);
                nt.insert(nt.end(), it.relPath.begin(), it.relPath.end());
            }
            ok = nt.empty() || WriteAllBa2W(hOut, nt.data(), nt.size());
        }
        CloseHandle(hOut);
        if (ok) outPackedFiles = cnt;
        return ok;
    } else if (ba2Type == 1) {
        struct Dx10ChunkSpec { uint64_t dataOffset = 0; uint32_t fullSz = 0; uint16_t startMip = 0, endMip = 0; uint32_t align = 0xBAADF00Du; };
        struct Dx10Item {
            std::string relPath;
            std::wstring diskPath;
            uint32_t nameHash = 0, dirHash = 0, ddsHdrSize = 128, pixelBytes = 0;
            char ext[4]{ 'd', 'd', 's', '\0' };
            uint8_t unk0C = 0, numMips = 1, pixelFmt = 0, isCubeMap = 0, tileMode = 8;
            uint16_t chunkHdrLen = 24, height = 0, width = 0;
            std::vector<Dx10ChunkSpec> chunks;
        };
        std::vector<Dx10Item> items;
        items.reserve(fsArr->asArray().size());
        uint64_t tableBytes = 0;
        for (const auto& fs : fsArr->asArray()) {
            if (!fs.isObject()) continue;
            std::string rp = GetJsonStr(fs, "Path");
            if (rp.empty()) continue;
            for (char& c : rp) if (c == '/') c = '\\';
            std::wstring full = srcBaseDir + L"\\" + Utf8ToWide(rp);
            HANDLE hIn = CreateFileW(ToLongPathW(full).c_str(), GENERIC_READ, FILE_SHARE_READ,
                                     nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (hIn == INVALID_HANDLE_VALUE) continue;
            LARGE_INTEGER fsz{};
            uint8_t ddsHdr[148]{};
            DWORD rd = 0;
            bool goodDds = GetFileSizeEx(hIn, &fsz) && fsz.QuadPart >= 128 &&
                           ReadFile(hIn, ddsHdr, 128, &rd, nullptr) && rd == 128 &&
                           std::memcmp(ddsHdr, "DDS ", 4) == 0;
            uint32_t hdrSz = 128;
            if (goodDds && std::memcmp(ddsHdr + 84, "DX10", 4) == 0) {
                hdrSz = 148;
                if (fsz.QuadPart < 148) goodDds = false;
            }
            CloseHandle(hIn);
            if (!goodDds) continue;

            Dx10Item it;
            it.relPath     = rp;
            it.diskPath    = std::move(full);
            it.nameHash    = static_cast<uint32_t>(GetJsonU64(fs, "NameHash", 0));
            it.dirHash     = static_cast<uint32_t>(GetJsonU64(fs, "DirHash", 0));
            it.unk0C       = static_cast<uint8_t>(GetJsonU64(fs, "Unk8", 0));
            it.chunkHdrLen = static_cast<uint16_t>(GetJsonU64(fs, "ChunkHdrLen", 24));
            it.height      = static_cast<uint16_t>(GetJsonU64(fs, "Height", 0));
            it.width       = static_cast<uint16_t>(GetJsonU64(fs, "Width", 0));
            it.numMips     = static_cast<uint8_t>(GetJsonU64(fs, "NumMips", 1));
            it.pixelFmt    = static_cast<uint8_t>(GetJsonU64(fs, "PixelFormat", 0));
            it.isCubeMap   = static_cast<uint8_t>(GetJsonU64(fs, "IsCubeMap", 0));
            it.tileMode    = static_cast<uint8_t>(GetJsonU64(fs, "TileMode", 8));
            it.ddsHdrSize  = hdrSz;
            it.pixelBytes  = static_cast<uint32_t>(fsz.QuadPart - hdrSz);

            uint64_t sumChunks = 0;
            if (auto* chArr = fs.get("Chunks"); chArr && chArr->isArray() && !chArr->asArray().empty()) {
                for (const auto& ch : chArr->asArray()) {
                    if (!ch.isObject()) continue;
                    Dx10ChunkSpec cs;
                    cs.fullSz   = static_cast<uint32_t>(GetJsonU64(ch, "FullSz", 0));
                    cs.startMip = static_cast<uint16_t>(GetJsonU64(ch, "StartMip", 0));
                    cs.endMip   = static_cast<uint16_t>(GetJsonU64(ch, "EndMip", 0));
                    cs.align    = static_cast<uint32_t>(GetJsonU64(ch, "Align", 0xBAADF00Du));
                    sumChunks  += cs.fullSz;
                    it.chunks.push_back(cs);
                }
            }
            if (it.chunks.empty() || sumChunks != it.pixelBytes) {
                it.chunks.clear();
                Dx10ChunkSpec cs;
                cs.fullSz   = it.pixelBytes;
                cs.startMip = 0;
                cs.endMip   = (it.numMips > 0) ? static_cast<uint16_t>(it.numMips - 1) : 0;
                cs.align    = 0xBAADF00Du;
                it.chunks.push_back(cs);
            }
            tableBytes += 24ULL + static_cast<uint64_t>(it.chunks.size()) * 24ULL;
            items.push_back(std::move(it));
        }

        uint64_t cursor = 24ULL + tableBytes;
        for (auto& it : items) {
            for (auto& ch : it.chunks) { ch.dataOffset = cursor; cursor += ch.fullSz; }
        }
        uint64_t nameTableOff = cursor;

        HANDLE hOut = CreateFileW(ToLongPathW(outBa2Path).c_str(), GENERIC_WRITE, 0, nullptr,
                                  CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hOut == INVALID_HANDLE_VALUE) return false;

        uint8_t hdr[24]{};
        std::memcpy(hdr, "BTDX", 4);
        std::memcpy(hdr + 4, &ba2Ver, 4);
        std::memcpy(hdr + 8, "DX10", 4);
        uint32_t cnt = static_cast<uint32_t>(items.size());
        std::memcpy(hdr + 12, &cnt, 4);
        std::memcpy(hdr + 16, &nameTableOff, 8);

        std::vector<uint8_t> tbl;
        tbl.reserve(static_cast<size_t>(tableBytes));
        for (const auto& it : items) {
            uint8_t th[24]{};
            std::memcpy(th + 0,  &it.nameHash,    4);
            std::memcpy(th + 4,  it.ext,          4);
            std::memcpy(th + 8,  &it.dirHash,     4);
            th[12] = it.unk0C;
            th[13] = static_cast<uint8_t>(it.chunks.size());
            std::memcpy(th + 14, &it.chunkHdrLen, 2);
            std::memcpy(th + 16, &it.height,      2);
            std::memcpy(th + 18, &it.width,       2);
            th[20] = it.numMips;
            th[21] = it.pixelFmt;
            th[22] = it.isCubeMap;
            th[23] = it.tileMode;
            tbl.insert(tbl.end(), th, th + 24);
            for (const auto& ch : it.chunks) {
                uint8_t cb[24]{};
                std::memcpy(cb + 0,  &ch.dataOffset, 8);
                uint32_t packSz = 0;
                std::memcpy(cb + 8,  &packSz,        4);
                std::memcpy(cb + 12, &ch.fullSz,     4);
                std::memcpy(cb + 16, &ch.startMip,   2);
                std::memcpy(cb + 18, &ch.endMip,     2);
                std::memcpy(cb + 20, &ch.align,      4);
                tbl.insert(tbl.end(), cb, cb + 24);
            }
        }

        bool ok = WriteAllBa2W(hOut, hdr, 24) && (tbl.empty() || WriteAllBa2W(hOut, tbl.data(), tbl.size()));
        std::vector<uint8_t> buf(4 * 1024 * 1024);
        for (const auto& it : items) {
            if (!ok) break;
            HANDLE hIn = CreateFileW(ToLongPathW(it.diskPath).c_str(), GENERIC_READ, FILE_SHARE_READ,
                                     nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (hIn == INVALID_HANDLE_VALUE) { ok = false; break; }
            LARGE_INTEGER seekPos{};
            seekPos.QuadPart = it.ddsHdrSize;
            SetFilePointerEx(hIn, seekPos, nullptr, FILE_BEGIN);
            uint32_t rem = it.pixelBytes;
            while (rem > 0) {
                DWORD want = static_cast<DWORD>(std::min<size_t>(rem, buf.size()));
                DWORD rd = 0;
                if (!ReadFile(hIn, buf.data(), want, &rd, nullptr) || rd != want) { ok = false; break; }
                if (!WriteAllBa2W(hOut, buf.data(), rd)) { ok = false; break; }
                rem -= rd;
            }
            CloseHandle(hIn);
        }
        if (ok) {
            std::vector<uint8_t> nt;
            nt.reserve(items.size() * 48);
            for (const auto& it : items) {
                uint16_t len = static_cast<uint16_t>(it.relPath.size());
                uint8_t lb[2]; std::memcpy(lb, &len, 2);
                nt.insert(nt.end(), lb, lb + 2);
                nt.insert(nt.end(), it.relPath.begin(), it.relPath.end());
            }
            ok = nt.empty() || WriteAllBa2W(hOut, nt.data(), nt.size());
        }
        CloseHandle(hOut);
        if (ok) outPackedFiles = cnt;
        return ok;
    }
    return false;
}

// Detect whether _WabbajackGameRoot holds a full standalone Stock Game executable (e.g. downgraded Fallout4.exe 1.10.163)
std::wstring FindStockGameExeW(const std::wstring& stockRoot, const std::string& engineId) {
    std::string e = ToLowerA(engineId);
    std::vector<std::wstring> cands;
    if (e == "fallout4")       cands = { L"Fallout4.exe", L"Fallout4VR.exe" };
    else if (e == "skyrimse")  cands = { L"SkyrimSE.exe", L"SkyrimVR.exe" };
    else if (e == "starfield") cands = { L"Starfield.exe" };
    else if (e == "falloutnv") cands = { L"FalloutNV.exe" };
    else if (e == "cyberpunk2077") cands = { L"bin\\x64\\Cyberpunk2077.exe" };
    else if (e == "oblivionremastered") cands = { L"OblivionRemastered\\Binaries\\Win64\\OblivionRemastered-Win64-Shipping.exe" };
    for (const auto& rel : cands) {
        std::wstring full = stockRoot + L"\\" + rel;
        if (FileExistsLocalW(full)) return full;
    }
    return {};
}

std::string ReadPeFileVersionDynamicA(const std::wstring& exePath) {
    HMODULE hVer = LoadLibraryW(L"version.dll");
    if (!hVer) return {};
    using FnGetSz = DWORD (WINAPI*)(LPCWSTR, LPDWORD);
    using FnGetInf = BOOL (WINAPI*)(LPCWSTR, DWORD, DWORD, LPVOID);
    using FnQuery = BOOL (WINAPI*)(LPCVOID, LPCWSTR, LPVOID*, PUINT);
    auto fnSz = reinterpret_cast<FnGetSz>(GetProcAddress(hVer, "GetFileVersionInfoSizeW"));
    auto fnInf = reinterpret_cast<FnGetInf>(GetProcAddress(hVer, "GetFileVersionInfoW"));
    auto fnQ = reinterpret_cast<FnQuery>(GetProcAddress(hVer, "VerQueryValueW"));
    std::string out;
    if (fnSz && fnInf && fnQ) {
        DWORD dummy = 0;
        DWORD sz = fnSz(exePath.c_str(), &dummy);
        if (sz > 0 && sz < 4 * 1024 * 1024) {
            std::vector<uint8_t> buf(sz);
            if (fnInf(exePath.c_str(), 0, sz, buf.data())) {
                VS_FIXEDFILEINFO* fi = nullptr;
                UINT flen = 0;
                if (fnQ(buf.data(), L"\\", reinterpret_cast<LPVOID*>(&fi), &flen) && fi && flen >= sizeof(VS_FIXEDFILEINFO)) {
                    out = std::to_string(HIWORD(fi->dwFileVersionMS)) + "." +
                          std::to_string(LOWORD(fi->dwFileVersionMS)) + "." +
                          std::to_string(HIWORD(fi->dwFileVersionLS)) + "." +
                          std::to_string(LOWORD(fi->dwFileVersionLS));
                }
            }
        }
    }
    FreeLibrary(hVer);
    return out;
}

MappedDest MapWabbajackToStratum(const std::string& toRelRaw,
                                 const std::wstring& profileDir,
                                 const std::string& engineId,
                                 const std::string& selectedProfileLower = "") {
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

    // 3. profiles\<ProfName>\<File> -> active profile goes to profile\AppData & Documents; alternate profiles archived cleanly!
    if (low.rfind("profiles\\", 0) == 0) {
        size_t sl1 = rel.find('\\', 9);
        if (sl1 != std::string::npos && sl1 + 1 < rel.size()) {
            std::string profName = rel.substr(9, sl1 - 9);
            std::string profLow  = ToLowerA(profName);
            std::string sub      = rel.substr(sl1 + 1);
            std::string subLow   = ToLowerA(sub);
            if (!selectedProfileLower.empty() && profLow != selectedProfileLower) {
                md.fullPath = profileDir + L"\\wabbajack_profiles\\" + Utf8ToWide(profName) + L"\\" + Utf8ToWide(sub);
                return md;
            }
            if (subLow == "modlist.txt") {
                md.isModlistTxt = true;
                md.fullPath = profileDir + L"\\wabbajack_pkg\\_resolved_modlist.txt";
                return md;
            }
            if (subLow == "plugins.txt" || subLow == "loadorder.txt") {
                if (subLow == "plugins.txt") md.isActivePluginsTxt = true;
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

    // 4b. TEMP_BSA_FILES\<TempID>\<Member> -> temporary staging dir for native C++20 BTDX BA2 packing in Pass 3C!
    if (low.rfind("temp_bsa_files\\", 0) == 0) {
        md.fullPath = profileDir + L"\\wabbajack_tmp\\bsa_" + Utf8ToWide(rel.substr(15));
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

    return ParseWabbajackModlistJson(root, wabbajackPath, workspaceRoot, optionalDownloadsDir, outInfo);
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

    // Reuse already-extracted wabbajack_pkg on resume if file size + mtime match (saves 20-30s on 50,000 Octodiff patches!)
    std::string pkgSig;
    {
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (GetFileAttributesExW(ToLongPathW(wabbajackPath).c_str(), GetFileExInfoStandard, &fad)) {
            uint64_t sz = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
            uint64_t mt = (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) | fad.ftLastWriteTime.dwLowDateTime;
            pkgSig = std::to_string(sz) + ":" + std::to_string(mt);
        }
    }
    std::string prevSig;
    bool pkgReady = !pkgSig.empty() && FileExistsLocalW(pkgDir + L"\\modlist") &&
                    ReadLargeUtf8FileW(pkgDir + L"\\.stratum_wj_sig", prevSig) && TrimA(prevSig) == pkgSig;
    if (!pkgReady) {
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
        if (!pkgSig.empty()) WriteUtf8File(pkgDir + L"\\.stratum_wj_sig", pkgSig);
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
    ParseWabbajackModlistJson(root, wabbajackPath, workspaceRoot, optionalDownloadsDir, info);

    std::wstring effectiveDlDir = !optionalDownloadsDir.empty() ? optionalDownloadsDir : dlDir;
    EnsureDirectoriesW(effectiveDlDir);
    prog.downloadsDestDir = WideToUtf8(effectiveDlDir);
    prog.manualItems      = info.manualItems;

    // Pre-scan Directives to:
    //  (a) Detect BTDX .ba2 CreateBSA directives for native Pass 3C packing (preventing loose vanilla files overriding mod .ba2s!),
    //      and map non-BA2 CreateBSA (e.g. legacy .bsa) TempID -> parent mod folder as loose fallback.
    //  (b) Identify which archive hashes actually feed mods/profiles/GameRoot/TEMP_BSA_FILES (skipping ModOrganizer2 binary archives!)
    auto* dirsArrPre = root.get("Directives");
    std::unordered_map<std::string, std::string> tempBsaToModRel;
    std::unordered_set<std::string> nativePackBa2TempIds;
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
                std::string normLow = ToLowerA(normTo);
                const auto* stObj = d.get("State");
                bool isBa2State = stObj && stObj->isObject() &&
                                  (ToLowerA(GetJsonStr(*stObj, "$type")).find("ba2state") != std::string::npos ||
                                   ToLowerA(GetJsonStr(*stObj, "HeaderMagic")) == "btdx");
                if (!tid.empty() && normLow.ends_with(".ba2") && isBa2State) {
                    nativePackBa2TempIds.insert(tid);
                } else {
                    size_t sl = normTo.find_last_of('\\');
                    if (!tid.empty() && sl != std::string::npos && sl > 0) {
                        tempBsaToModRel[tid] = normTo.substr(0, sl);
                    }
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
    std::vector<size_t> manualPendingIndices;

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
            bool gotNexus = false;
            std::string lastErr;
            for (int attempt = 0; attempt < 3 && !cancelFlag.load(); ++attempt) {
                std::string dlUrl, dlErr;
                uint32_t httpStatus = 0;
                if (!ResolveNexusDownloadUrl(apiKey, a.nexusDomain, a.nexusModId, a.nexusFileId, dlUrl, dlErr,
                                             customApiHost, "", "", &httpStatus)) {
                    // WABBAJACK TOKEN-BUG SHIELD: IMMEDIATE HALT ON 401/403/429 (ZERO RETRIES)!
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
                    lastErr = "Nexus " + a.name + ": " + dlErr;
                    if (httpStatus == 404) break;
                    Sleep(500u * static_cast<DWORD>(attempt + 1));
                    continue;
                }
                std::string dErr;
                if (DownloadUrlToFile(dlUrl, dstArch, cancelFlag, nullptr, dErr)) {
                    archivePathByHash[a.hashBase64] = dstArch;
                    prog.archivesDownloaded++;
                    prog.totalDownloadedBytes += FileSizeLocalW(dstArch);
                    gotNexus = true;
                    break;
                }
                lastErr = "Download " + a.name + ": " + dErr;
                Sleep(500u * static_cast<DWORD>(attempt + 1));
            }
            if (!gotNexus && !cancelFlag.load()) {
                prog.archivesFailed++;
                if (prog.errors.size() < 40) prog.errors.push_back(lastErr);
            }
        } else if (a.sourceType == "http") {
            bool gotHttp = false;
            std::string dErr;
            for (int attempt = 0; attempt < 3 && !cancelFlag.load(); ++attempt) {
                if (DownloadUrlToFile(a.url, dstArch, cancelFlag, nullptr, dErr)) {
                    archivePathByHash[a.hashBase64] = dstArch;
                    prog.archivesDownloaded++;
                    prog.totalDownloadedBytes += FileSizeLocalW(dstArch);
                    gotHttp = true;
                    break;
                }
                Sleep(500u * static_cast<DWORD>(attempt + 1));
            }
            if (!gotHttp && !cancelFlag.load()) {
                prog.archivesFailed++;
                if (prog.errors.size() < 40) prog.errors.push_back("HTTP " + a.name + ": " + dErr);
            }
        } else if (a.sourceType == "wabbajack_cdn") {
            // Native 4-thread chunked archive downloader (<State.Url>/definition.json.gz + /parts/0..N)
            std::string dErr;
            auto onChunkProg = [&](uint64_t done, uint64_t tot, double spdMBs) {
                char mbBuf[128]{};
                double doneMB = static_cast<double>(done) / (1024.0 * 1024.0);
                double totMB  = static_cast<double>(tot)  / (1024.0 * 1024.0);
                if (totMB >= 1024.0) {
                    std::snprintf(mbBuf, sizeof(mbBuf), " (%.2f / %.2f GB • %.1f MB/s)", doneMB / 1024.0, totMB / 1024.0, spdMBs);
                } else if (totMB > 0.1) {
                    std::snprintf(mbBuf, sizeof(mbBuf), " (%.1f / %.1f MB • %.1f MB/s)", doneMB, totMB, spdMBs);
                } else {
                    std::snprintf(mbBuf, sizeof(mbBuf), " (%.1f MB • %.1f MB/s)", doneMB, spdMBs);
                }
                prog.message = "Загрузка " + a.name + mbBuf;
                emit();
            };
            if (DownloadChunkedArchiveToFile(a.url, dstArch, cancelFlag, onChunkProg, dErr)) {
                archivePathByHash[a.hashBase64] = dstArch;
                prog.archivesDownloaded++;
                prog.totalDownloadedBytes += FileSizeLocalW(dstArch);
            } else {
                prog.archivesFailed++;
                prog.errors.push_back("ChunkedArchive " + a.name + ": " + dErr);
            }
        } else {
            // Manual / LoversLab / Google Drive download — re-checked in Step 2b after parallel Download Browser session!
            manualPendingIndices.push_back(i);
            prog.manualMissing.push_back(a.name + (a.url.empty() ? "" : (" -> " + a.url)));
        }
    }

    // Step 2b: Re-scan local downloads folders for manual/CDN archives downloaded in parallel via STRATUM Download Browser!
    if (!manualPendingIndices.empty()) {
        LocalArchiveIndex freshIdx;
        freshIdx.ScanDir(optionalDownloadsDir);
        freshIdx.ScanDir(dlDir);
        prog.manualMissing.clear();
        prog.manualItems.clear();
        for (size_t idx : manualPendingIndices) {
            auto& a = info.archives[idx];
            std::wstring matchedPath;
            if (freshIdx.FindMatch(a.name, a.sizeBytes, matchedPath)) {
                a.foundLocally = true;
                a.localPath    = matchedPath;
                archivePathByHash[a.hashBase64] = matchedPath;
                prog.archivesReused++;
            } else {
                prog.manualMissing.push_back(a.name + (a.url.empty() ? "" : (" -> " + a.url)));
                WabbajackManualItem mi;
                mi.name       = !a.prompt.empty() ? a.prompt : (!a.modName.empty() ? a.modName : a.name);
                mi.fileName   = a.name;
                mi.url        = a.url;
                mi.prompt     = a.prompt;
                mi.sourceType = a.sourceType;
                mi.sizeBytes  = a.sizeBytes;
                mi.downloaded = false;
                if (mi.sourceType == "wabbajack_cdn" && mi.prompt.empty()) {
                    mi.prompt = "Закрытый Wabbajack CDN — укажите локальную папку downloads Wabbajack или скопируйте архив вручную";
                }
                prog.manualItems.push_back(std::move(mi));
            }
        }
        // Pause cleanly BEFORE Materializing if manual/external files are still missing so we don't fail thousands of directives!
        if (!prog.manualMissing.empty()) {
            size_t browserMissing = 0, cdnMissing = 0;
            for (const auto& mi : prog.manualItems) {
                if (mi.sourceType == "wabbajack_cdn") cdnMissing++;
                else browserMissing++;
            }
            prog.state = "MANUAL_REQUIRED";
            prog.message = "Скачано Nexus/HTTP: " + std::to_string(prog.archivesDownloaded) +
                           ", найдено локально: " + std::to_string(prog.archivesReused) + ".";
            if (browserMissing > 0) {
                prog.message += " Осталось ручных во встроенном браузере: " + std::to_string(browserMissing) + ".";
            }
            if (cdnMissing > 0) {
                prog.message += " Закрытых Wabbajack CDN: " + std::to_string(cdnMissing) + " (укажите папку downloads Wabbajack или скопируйте туда).";
            }
            prog.message += " После добавления нажмите «Продолжить установку»!";
            outFinal = prog;
            emit();
            return true;
        }
    }

    // Step 3: Archive-Grouped Streaming Materialization (peak temp disk ~3 GB instead of 250+ GB!)
    // Extracts ONE top archive at a time -> applies all FromArchive & PatchedFromArchive directives -> immediately deletes its temp folder!
    prog.state = "MATERIALIZING";
    auto* dirsArr = root.get("Directives");
    size_t totalDirs = (dirsArr && dirsArr->isArray()) ? dirsArr->asArray().size() : 0;
    prog.totalItems = static_cast<uint32_t>(totalDirs);
    prog.currentIndex = 0;
    prog.message = "Группировка директив по архивам...";
    emit();

    DeleteDirRecursiveLocalW(tmpDir);
    EnsureDirectoriesW(tmpDir);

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

    struct PreparedDirective {
        size_t origIdx = 0;
        std::string toRel;
        std::string typeLow;
    };
    std::vector<PreparedDirective> inlineDirectives;
    std::vector<std::string> archiveGroupOrder;
    std::unordered_map<std::string, std::vector<PreparedDirective>> archiveGroups;
    size_t skippedToolDirs = 0;

    if (dirsArr && dirsArr->isArray()) {
        const auto& dList = dirsArr->asArray();
        for (size_t i = 0; i < dList.size(); ++i) {
            const auto& d = dList[i];
            if (!d.isObject()) continue;
            std::string toRel = GetJsonStr(d, "To");
            if (toRel.empty()) continue;

            std::string normTo = toRel;
            for (char& c : normTo) if (c == '/') c = '\\';
            while (!normTo.empty() && normTo.front() == '\\') normTo.erase(normTo.begin());
            std::string lowTo = ToLowerA(normTo);
            if (lowTo.rfind("temp_bsa_files\\", 0) == 0) {
                size_t sl2 = normTo.find('\\', 15);
                if (sl2 != std::string::npos) {
                    std::string tid = ToLowerA(normTo.substr(15, sl2 - 15));
                    auto itMod = tempBsaToModRel.find(tid);
                    if (itMod != tempBsaToModRel.end()) {
                        toRel = itMod->second + "\\" + normTo.substr(sl2 + 1);
                        normTo = toRel;
                        for (char& c : normTo) if (c == '/') c = '\\';
                        lowTo = ToLowerA(normTo);
                    }
                }
            }
            bool usefulDest =
                lowTo.rfind("mods\\", 0) == 0 ||
                lowTo.rfind("profiles\\", 0) == 0 ||
                lowTo.rfind("game folder files\\", 0) == 0 ||
                lowTo.rfind("stock game\\", 0) == 0 ||
                lowTo.rfind("temp_bsa_files\\", 0) == 0 ||
                lowTo.rfind("overwrite\\", 0) == 0;
            if (hasAnyArchiveDirective && !usefulDest) {
                skippedToolDirs++;
                continue;
            }

            PreparedDirective pd;
            pd.origIdx = i;
            pd.toRel   = std::move(toRel);
            pd.typeLow = ToLowerA(GetJsonStr(d, "$type"));

            auto* ahp = d.get("ArchiveHashPath");
            if (ahp && ahp->isArray() && !ahp->asArray().empty() &&
                (pd.typeLow.find("patchedfromarchive") != std::string::npos ||
                 pd.typeLow.find("fromarchive") != std::string::npos ||
                 pd.typeLow.find("transformedtexture") != std::string::npos)) {
                std::string hashKey = ahp->asArray()[0].asString();
                auto itG = archiveGroups.find(hashKey);
                if (itG == archiveGroups.end()) {
                    archiveGroupOrder.push_back(hashKey);
                    archiveGroups[hashKey].push_back(std::move(pd));
                } else {
                    itG->second.push_back(std::move(pd));
                }
            } else {
                inlineDirectives.push_back(std::move(pd));
            }
        }
    }

    size_t activeTotalDirs = inlineDirectives.size();
    for (const auto& hk : archiveGroupOrder) activeTotalDirs += archiveGroups[hk].size();
    prog.totalItems = static_cast<uint32_t>(std::max<size_t>(1, activeTotalDirs));
    size_t processedDirs = 0;

    // Detect MO2 selected_profile from ModOrganizer.ini (if multi-profile Wabbajack list) so profiles never collide!
    std::string selectedProfileLower;
    if (dirsArr && dirsArr->isArray()) {
        std::string firstSeenProfLow;
        for (const auto& d : dirsArr->asArray()) {
            if (!d.isObject()) continue;
            std::string toRel = GetJsonStr(d, "To");
            std::string norm = toRel;
            for (char& c : norm) if (c == '/') c = '\\';
            while (!norm.empty() && norm.front() == '\\') norm.erase(norm.begin());
            std::string low = ToLowerA(norm);
            if (low == "modorganizer.ini" && selectedProfileLower.empty()) {
                std::wstring srcBlob = pkgDir + L"\\" + Utf8ToWide(GetJsonStr(d, "SourceDataID"));
                std::string moIni;
                if (ReadLargeUtf8FileW(srcBlob, moIni)) {
                    std::istringstream iss(moIni);
                    std::string line;
                    while (std::getline(iss, line)) {
                        std::string t = TrimA(line);
                        std::string tl = ToLowerA(t);
                        if (tl.rfind("selected_profile=", 0) == 0) {
                            std::string val = TrimA(t.substr(17));
                            if (ToLowerA(val).rfind("@bytearray(", 0) == 0 && val.back() == ')') {
                                val = TrimA(val.substr(11, val.size() - 12));
                            }
                            if (!val.empty()) {
                                selectedProfileLower = ToLowerA(val);
                                break;
                            }
                        }
                    }
                }
            } else if (firstSeenProfLow.empty() && low.rfind("profiles\\", 0) == 0) {
                size_t sl1 = norm.find('\\', 9);
                if (sl1 != std::string::npos && sl1 > 9) {
                    firstSeenProfLow = ToLowerA(norm.substr(9, sl1 - 9));
                }
            }
        }
        if (selectedProfileLower.empty() && !firstSeenProfLow.empty()) {
            selectedProfileLower = firstSeenProfLow;
        }
    }

    auto registerDest = [&](const std::string& toRel) -> MappedDest {
        MappedDest dest = MapWabbajackToStratum(toRel, profileDir, info.engineId, selectedProfileLower);
        if (dest.isGameRootMod) hasGameRootFiles = true;
        if (dest.isModlistTxt)  resolvedModlistPath = dest.fullPath;
        if (!dest.modFolderDir.empty() && seenModDirs.insert(ToLowerW(dest.modFolderDir)).second) {
            discoveredModDirs.push_back(dest.modFolderDir);
        }
        return dest;
    };

    struct PendingBa2Pack {
        size_t origIdx = 0;
        std::string tempId;
        std::string toRel;
        std::wstring outPath;
    };
    std::vector<PendingBa2Pack> pendingNativeBa2s;

    // Pass 3A: Fast inline / remapped-inline / createbsa directives (< 1 sec)
    if (dirsArr && dirsArr->isArray()) {
        const auto& dList = dirsArr->asArray();
        for (const auto& pd : inlineDirectives) {
            if (cancelFlag.load()) {
                DeleteDirRecursiveLocalW(tmpDir);
                prog.state = "CANCELLED";
                prog.message = "Установка Wabbajack отменена.";
                outFinal = prog;
                emit();
                return false;
            }
            const auto& d = dList[pd.origIdx];
            MappedDest dest = registerDest(pd.toRel);
            if (pd.typeLow.find("createbsa") != std::string::npos) {
                std::string tid = ToLowerA(GetJsonStr(d, "TempID"));
                if (!tid.empty() && nativePackBa2TempIds.count(tid)) {
                    pendingNativeBa2s.push_back(PendingBa2Pack{ pd.origIdx, tid, pd.toRel, dest.fullPath });
                } else {
                    if (dest.isGameRootMod && ToLowerW(dest.fullPath).ends_with(L".ba2") && !FileExistsLocalW(dest.fullPath)) {
                        WriteEmptyBa2StubW(dest.fullPath);
                    }
                    prog.directivesApplied++;
                }
            } else if (pd.typeLow.find("remappedinlinefile") != std::string::npos) {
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
                    if (WriteUtf8File(dest.fullPath, txt)) {
                        if (dest.isActivePluginsTxt) {
                            WriteUtf8File(profileDir + L"\\profile\\AppData\\plugins.wabbajack_orig.txt", txt);
                        }
                        prog.directivesApplied++;
                    } else {
                        prog.directivesFailed++;
                    }
                } else {
                    prog.directivesFailed++;
                }
            } else if (pd.typeLow.find("inlinefile") != std::string::npos) {
                std::wstring srcBlob = pkgDir + L"\\" + Utf8ToWide(GetJsonStr(d, "SourceDataID"));
                if (FileExistsLocalW(srcBlob) && CopyOrHardlinkFileW(srcBlob, dest.fullPath)) {
                    if (dest.isActivePluginsTxt) {
                        CopyOrHardlinkFileW(srcBlob, profileDir + L"\\profile\\AppData\\plugins.wabbajack_orig.txt");
                    }
                    prog.directivesApplied++;
                } else {
                    prog.directivesFailed++;
                }
            }
            processedDirs++;
            if ((processedDirs & 63) == 0) {
                prog.currentIndex = static_cast<uint32_t>(processedDirs);
                prog.currentItem  = pd.toRel;
                prog.message      = "Запись конфигов и встроенных файлов...";
                emit();
            }
        }

        // Pass 3B: Streaming Archive-by-Archive Extraction -> Apply Directives -> Immediate Temp Cleanup!
        const size_t totalGroups = archiveGroupOrder.size();
        for (size_t gIdx = 0; gIdx < totalGroups; ++gIdx) {
            if (cancelFlag.load()) {
                DeleteDirRecursiveLocalW(tmpDir);
                prog.state = "CANCELLED";
                prog.message = "Установка Wabbajack отменена.";
                outFinal = prog;
                emit();
                return false;
            }
            const std::string& hashKey = archiveGroupOrder[gIdx];
            const auto& grp = archiveGroups[hashKey];
            std::string archDisp = hashKey;
            auto itInfo = archiveInfoByHash.find(hashKey);
            if (itInfo != archiveInfoByHash.end() && !itInfo->second.name.empty()) {
                archDisp = itInfo->second.name;
            }

            prog.currentIndex = static_cast<uint32_t>(processedDirs);
            prog.currentItem  = archDisp;
            prog.message      = "Архив [" + std::to_string(gIdx + 1) + "/" + std::to_string(totalGroups) + "] " +
                                archDisp + " (" + std::to_string(grp.size()) + " файлов)";
            emit();

            auto itPath = archivePathByHash.find(hashKey);
            if (itPath == archivePathByHash.end() || !FileExistsLocalW(itPath->second)) {
                prog.directivesFailed += static_cast<uint32_t>(grp.size());
                processedDirs += grp.size();
                continue;
            }

            const std::wstring& topArchivePath = itPath->second;
            std::wstring curArchTmp = tmpDir + L"\\cur";
            DeleteDirRecursiveLocalW(curArchTmp);
            EnsureDirectoriesW(curArchTmp);

            // Scoped caches ONLY for this single archive — freed immediately after this loop iteration!
            std::wstring topExtractedDir;
            bool topExtractAttempted = false;
            bool topExtractOk = false;
            std::unordered_map<std::string, std::wstring> nestedArchiveDirs;
            std::unordered_map<std::wstring, std::unordered_map<std::wstring, std::wstring>> dirFileMaps;
            std::unordered_map<std::wstring, std::unique_ptr<BethesdaArchiveIndex>> bethReaders;
            std::unordered_map<std::wstring, std::wstring> bethOutDirs;
            uint32_t localSubCounter = 0;

            auto lookupInDirFast = [&](const std::wstring& dir, const std::wstring& relPart, std::wstring& outFound) -> bool {
                if (dir.empty()) return false;
                auto itM = dirFileMaps.find(dir);
                if (itM == dirFileMaps.end()) {
                    std::unordered_map<std::wstring, std::wstring> fMap;
                    IndexExtractedDirFilesW(dir, L"", fMap);
                    itM = dirFileMaps.emplace(dir, std::move(fMap)).first;
                }
                std::wstring clean = relPart;
                for (wchar_t& c : clean) if (c == L'/') c = L'\\';
                while (!clean.empty() && clean.front() == L'\\') clean.erase(clean.begin());
                auto itF = itM->second.find(ToLowerW(clean));
                if (itF != itM->second.end()) {
                    outFound = itF->second;
                    return true;
                }
                return FindFileInsensitiveW(dir, clean, outFound);
            };

            auto extractFromBethesdaFast = [&](const std::wstring& bethPath, const std::string& innerRel, std::wstring& outFound) -> bool {
                std::wstring key = ToLowerW(bethPath);
                auto itR = bethReaders.find(key);
                if (itR == bethReaders.end()) {
                    auto rdr = std::make_unique<BethesdaArchiveIndex>();
                    rdr->OpenAndIndex(bethPath);
                    itR = bethReaders.emplace(key, std::move(rdr)).first;
                    bethOutDirs[key] = curArchTmp + L"\\ba2_" + std::to_wstring(++localSubCounter);
                }
                if (!itR->second || !itR->second->valid) return false;
                return itR->second->ExtractMember(innerRel, bethOutDirs[key], outFound);
            };

            auto resolveSourceInCurrentArchive = [&](const JsonValue& ahpArr, std::wstring& outFile) -> bool {
                if (!ahpArr.isArray() || ahpArr.asArray().empty()) return false;
                if (ahpArr.asArray().size() == 1) {
                    outFile = topArchivePath;
                    return true;
                }
                if (IsBethesdaArchivePathW(topArchivePath)) {
                    std::wstring curFile = topArchivePath;
                    for (size_t k = 1; k < ahpArr.asArray().size(); ++k) {
                        std::string relUtf8 = ahpArr.asArray()[k].asString();
                        if (!IsBethesdaArchivePathW(curFile)) return false;
                        std::wstring extFile;
                        if (!extractFromBethesdaFast(curFile, relUtf8, extFile)) return false;
                        curFile = extFile;
                        if (k + 1 == ahpArr.asArray().size()) {
                            outFile = curFile;
                            return true;
                        }
                    }
                    return false;
                }

                if (!topExtractAttempted) {
                    topExtractAttempted = true;
                    topExtractedDir = curArchTmp + L"\\top";
                    EnsureDirectoriesW(topExtractedDir);
                    std::string errStr;
                    topExtractOk = ExtractModArchive(topArchivePath, topExtractedDir, false, errStr);
                }
                if (!topExtractOk) return false;

                std::wstring curDir = topExtractedDir;
                for (size_t k = 1; k < ahpArr.asArray().size(); ++k) {
                    std::string relUtf8 = ahpArr.asArray()[k].asString();
                    std::wstring relPart = Utf8ToWide(relUtf8);
                    std::wstring found;
                    if (!lookupInDirFast(curDir, relPart, found)) return false;
                    if (k + 1 == ahpArr.asArray().size()) {
                        outFile = found;
                        return true;
                    }
                    if (IsBethesdaArchivePathW(found)) {
                        std::wstring curBeth = found;
                        for (size_t m = k + 1; m < ahpArr.asArray().size(); ++m) {
                            std::string innerRel = ahpArr.asArray()[m].asString();
                            std::wstring extractedInner;
                            if (!extractFromBethesdaFast(curBeth, innerRel, extractedInner)) return false;
                            if (m + 1 == ahpArr.asArray().size()) {
                                outFile = extractedInner;
                                return true;
                            }
                            if (!IsBethesdaArchivePathW(extractedInner)) return false;
                            curBeth = extractedInner;
                        }
                        return false;
                    }
                    std::string nestKey = std::to_string(k) + "|" + WideToUtf8(found);
                    auto itN = nestedArchiveDirs.find(nestKey);
                    if (itN != nestedArchiveDirs.end()) {
                        if (itN->second.empty()) return false;
                        curDir = itN->second;
                    } else {
                        std::wstring nestDir = curArchTmp + L"\\sub_" + std::to_wstring(++localSubCounter);
                        EnsureDirectoriesW(nestDir);
                        std::string nErr;
                        if (!ExtractModArchive(found, nestDir, false, nErr)) {
                            nestedArchiveDirs[nestKey] = L"";
                            RemoveDirectoryW(ToLongPathW(nestDir).c_str());
                            return false;
                        }
                        nestedArchiveDirs[nestKey] = nestDir;
                        curDir = nestDir;
                    }
                }
                return false;
            };

            for (const auto& pd : grp) {
                if (cancelFlag.load()) {
                    bethReaders.clear();
                    DeleteDirRecursiveLocalW(tmpDir);
                    prog.state = "CANCELLED";
                    prog.message = "Установка Wabbajack отменена.";
                    outFinal = prog;
                    emit();
                    return false;
                }
                const auto& d = dList[pd.origIdx];
                MappedDest dest = registerDest(pd.toRel);
                auto* ahp = d.get("ArchiveHashPath");

                if (pd.typeLow.find("patchedfromarchive") != std::string::npos) {
                    std::wstring basisFile;
                    std::wstring patchBlob = pkgDir + L"\\" + Utf8ToWide(GetJsonStr(d, "PatchID"));
                    std::string patchErr;
                    if (ahp && resolveSourceInCurrentArchive(*ahp, basisFile) && FileExistsLocalW(patchBlob) &&
                        ApplyOctodiffPatchFile(basisFile, patchBlob, dest.fullPath, patchErr)) {
                        prog.directivesApplied++;
                        prog.directivesPatched++;
                    } else {
                        prog.directivesFailed++;
                        if (prog.errors.size() < 40) {
                            prog.errors.push_back("Octodiff " + pd.toRel + ": " + (patchErr.empty() ? "missing_source_or_patch" : patchErr));
                        }
                    }
                } else {
                    std::wstring srcFile;
                    if (ahp && resolveSourceInCurrentArchive(*ahp, srcFile) && CopyOrHardlinkFileW(srcFile, dest.fullPath)) {
                        prog.directivesApplied++;
                    } else {
                        prog.directivesFailed++;
                    }
                }

                processedDirs++;
                if ((processedDirs & 127) == 0) {
                    prog.currentIndex = static_cast<uint32_t>(processedDirs);
                    prog.currentItem  = pd.toRel;
                    emit();
                }
            }

            // IMMEDIATELY release RAM indexes & wipe this archive's temp folder before extracting the next archive!
            // (Hardlinked files in mods\ remain 100% intact on NTFS with 0 extra bytes!)
            bethReaders.clear();
            dirFileMaps.clear();
            nestedArchiveDirs.clear();
            DeleteDirRecursiveLocalW(curArchTmp);
        }
    }
    (void)skippedToolDirs;

    // Pass 3C: Natively pack all BTDX .ba2 CreateBSA directives from wabbajack_tmp\bsa_<TempID>\ and wipe staging immediately!
    if (!pendingNativeBa2s.empty() && dirsArr && dirsArr->isArray()) {
        const auto& dList = dirsArr->asArray();
        for (size_t bi = 0; bi < pendingNativeBa2s.size(); ++bi) {
            if (cancelFlag.load()) {
                DeleteDirRecursiveLocalW(tmpDir);
                prog.state = "CANCELLED";
                prog.message = "Установка Wabbajack отменена.";
                outFinal = prog;
                emit();
                return false;
            }
            const auto& pb = pendingNativeBa2s[bi];
            prog.currentItem = pb.toRel;
            prog.message = "Упаковка BA2 [" + std::to_string(bi + 1) + "/" + std::to_string(pendingNativeBa2s.size()) + "] " + pb.toRel;
            emit();
            std::wstring stageDir = tmpDir + L"\\bsa_" + Utf8ToWide(pb.tempId);
            uint32_t packedCnt = 0;
            if (PackCreateBsaToBa2W(dList[pb.origIdx], stageDir, pb.outPath, packedCnt)) {
                prog.directivesApplied++;
            } else {
                prog.directivesFailed++;
                if (prog.errors.size() < 40) prog.errors.push_back("CreateBSA BA2 pack failed: " + pb.toRel);
            }
            DeleteDirRecursiveLocalW(stageDir);
        }
    }

    // Final cleanup of temporary staging dir
    DeleteDirRecursiveLocalW(tmpDir);

    // Step 4: Build isolated STRATUM .stratum profile in EXACT MO2 modlist.txt priority order!
    prog.state = "MOUNTING";
    prog.message = "Сборка изолированного VFS-профиля STRATUM...";
    emit();

    std::vector<std::wstring> orderedModLayers;
    std::unordered_set<std::wstring> addedMods;
    std::unordered_set<std::wstring> disabledMods;
    bool hadModlistEntries = false;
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
                    if (mName.ends_with("_separator") || ToLowerA(mName) == "_wabbajackgameroot") continue;
                    std::wstring mDir = profileDir + L"\\mods\\" + Utf8ToWide(mName);
                    if (DirExistsLocalW(mDir) && addedMods.insert(ToLowerW(mDir)).second) {
                        orderedModLayers.push_back(mDir);
                        hadModlistEntries = true;
                    }
                } else if (line[0] == '-') {
                    std::string mName = TrimA(line.substr(1));
                    std::wstring mDir = profileDir + L"\\mods\\" + Utf8ToWide(mName);
                    disabledMods.insert(ToLowerW(mDir));
                }
            }
        }
    }
    // Only append discovered mod folders when no modlist.txt existed (or not explicitly disabled/separator/StockGame!)
    if (!hadModlistEntries) {
        for (const auto& md : discoveredModDirs) {
            std::wstring lowMd = ToLowerW(md);
            if (lowMd.ends_with(L"_separator") || lowMd.find(L"\\_wabbajackgameroot") != std::wstring::npos) continue;
            if (disabledMods.count(lowMd)) continue;
            if (DirExistsLocalW(md) && addedMods.insert(lowMd).second) {
                orderedModLayers.push_back(md);
            }
        }
    }

    // Detect standalone Wabbajack Stock Game (e.g. downgraded Fallout4.exe 1.10.163 inside _WabbajackGameRoot)!
    // When Stock Game is present, point .stratum virtual game root directly to _WabbajackGameRoot so Windows launches
    // the exact downgraded executable & isolated Data (0 Steam NextGen bleed, 0 F4SE mismatch)!
    std::wstring stockGameDir = profileDir + L"\\mods\\_WabbajackGameRoot";
    std::wstring stockGameExe = (hasGameRootFiles && DirExistsLocalW(stockGameDir))
                                    ? FindStockGameExeW(stockGameDir, info.engineId)
                                    : L"";
    bool usingStockGame = !stockGameExe.empty();
    std::wstring effectiveGameDir = usingStockGame ? stockGameDir : gameDir;

    // Collect MO2 Root Builder layers (<ActiveMod>\Root -> Game Root [root], highest-priority first!)
    std::vector<std::wstring> rootBuilderLayers;
    for (const auto& md : orderedModLayers) {
        std::wstring rb = md + L"\\Root";
        if (DirExistsLocalW(rb)) rootBuilderLayers.push_back(rb);
    }

    // Build base .stratum via the engine's native adapter, then inject Root Builder & non-Stock Game Root layers!
    std::string stratumText = adapter->BuildStratumProfile(slug, profileDir, effectiveGameDir, orderedModLayers);
    {
        std::string injectRootLines;
        for (const auto& rb : rootBuilderLayers) {
            injectRootLines += "layer=" + WideToUtf8(rb) + "\n";
        }
        if (!usingStockGame && hasGameRootFiles && DirExistsLocalW(stockGameDir)) {
            injectRootLines += "layer=" + WideToUtf8(stockGameDir) + "\n";
        }
        if (!injectRootLines.empty()) {
            std::string rootMarker = "virtual=" + WideToUtf8(effectiveGameDir) + "\n";
            size_t pos = stratumText.find(rootMarker);
            if (pos != std::string::npos) {
                size_t isoPos = stratumText.find("isolate=0\n", pos);
                if (isoPos != std::string::npos) {
                    stratumText.insert(isoPos + 10, injectRootLines);
                }
            }
        }
    }
    WriteUtf8File(profilePath, stratumText);

    // Save provenance manifest (use Stock Game's actual runtime EXE version when Stock Game downgrader was applied!)
    std::string runtimeGameVer = usingStockGame ? ReadPeFileVersionDynamicA(stockGameExe) : info.expectedGameVersion;
    if (runtimeGameVer.empty()) runtimeGameVer = info.expectedGameVersion;
    if (!runtimeGameVer.empty()) {
        EnsureDirectoriesW(profileDir + L"\\manifest");
        JsonValue::Object colInfo;
        colInfo["name"]   = info.name;
        colInfo["author"] = info.author;
        colInfo["source"] = "wabbajack";
        JsonValue::Array gvs;
        gvs.push_back(runtimeGameVer);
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
