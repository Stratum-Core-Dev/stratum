#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include "runtime_guard.h"
#include "engine_adapter.h"
#include "../version.h"
#include "../nexus/nexus_client.h"
#include "../pack/pack_crypto.h"
#include "../pack/pack_json.h"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <set>
#include <sstream>

using namespace stratum::pack;
using namespace stratum::nexus;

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

bool FileExistsLocalW(const std::wstring& p) {
    DWORD a = GetFileAttributesW(ToLongPathW(p).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool DirExistsLocalW(const std::wstring& p) {
    DWORD a = GetFileAttributesW(ToLongPathW(p).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

uint64_t JsonToU64(const JsonValue* v) {
    if (!v) return 0;
    if (v->isString()) {
        try { return std::stoull(v->asString()); } catch (...) { return 0; }
    }
    return v->asUint64();
}

std::vector<int> ParseVersionParts(const std::string& raw) {
    std::vector<int> parts;
    std::string s = TrimA(raw);
    if (!s.empty() && (s[0] == 'v' || s[0] == 'V' || s[0] == 'e' || s[0] == 'E')) s.erase(s.begin());
    int cur = 0;
    bool inNum = false;
    for (char c : s) {
        if (c >= '0' && c <= '9') {
            cur = cur * 10 + (c - '0');
            inNum = true;
        } else if (c == '.' || c == '_' || c == '-') {
            if (inNum) {
                parts.push_back(cur);
                cur = 0;
                inNum = false;
            }
            if (parts.size() >= 4) break;
        } else {
            if (inNum) {
                parts.push_back(cur);
                inNum = false;
            }
            break;
        }
    }
    if (inNum && parts.size() < 4) parts.push_back(cur);
    return parts;
}

std::string NormalizeShortVersion(const std::string& raw) {
    auto p = ParseVersionParts(raw);
    while (p.size() > 2 && p.back() == 0) p.pop_back();
    std::ostringstream oss;
    for (size_t i = 0; i < p.size(); ++i) {
        if (i) oss << ".";
        oss << p[i];
    }
    return oss.str();
}

struct ParsedProfileRoots {
    std::vector<std::wstring> rootLayers;
    std::vector<std::wstring> dataLayers;
    std::wstring gameRootVirt;
    std::wstring modsRootVirt;
};

ParsedProfileRoots ParseProfileLayers(const std::wstring& profilePath, const std::string& modsMountRel) {
    ParsedProfileRoots res;
    std::string raw;
    if (!ReadUtf8File(profilePath, raw)) return res;
    std::string mountLow = ToLowerA(modsMountRel);

    std::istringstream iss(raw);
    std::string line;
    bool inRoot = false;
    bool iso = false;
    std::string curVirt;
    std::vector<std::wstring> curLayers;

    auto flush = [&]() {
        if (!inRoot || curVirt.empty() || iso) {
            curLayers.clear();
            return;
        }
        std::string vLow = ToLowerA(curVirt);
        while (vLow.size() > 3 && vLow.back() == '\\') vLow.pop_back();
        if (mountLow.empty()) {
            res.gameRootVirt = Utf8ToWide(curVirt);
            res.modsRootVirt = res.gameRootVirt;
            for (const auto& l : curLayers) {
                res.rootLayers.push_back(l);
                res.dataLayers.push_back(l);
            }
        } else if (vLow.ends_with("\\" + mountLow)) {
            res.modsRootVirt = Utf8ToWide(curVirt);
            for (const auto& l : curLayers) res.dataLayers.push_back(l);
        } else {
            res.gameRootVirt = Utf8ToWide(curVirt);
            for (const auto& l : curLayers) res.rootLayers.push_back(l);
        }
        curLayers.clear();
    };

    while (std::getline(iss, line)) {
        line = TrimA(line);
        if (line.empty() || line[0] == '#') continue;
        if (line == "[root]") {
            flush();
            inRoot = true;
            iso = false;
            curVirt.clear();
            continue;
        }
        if (!inRoot) continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = ToLowerA(TrimA(line.substr(0, eq)));
        std::string v = TrimA(line.substr(eq + 1));
        if (k == "virtual") curVirt = v;
        else if (k == "isolate") iso = (v == "1" || ToLowerA(v) == "true");
        else if (k == "layer" && !v.empty()) curLayers.push_back(Utf8ToWide(v));
    }
    flush();
    return res;
}

std::string DetectStorefront(const std::wstring& gameDir) {
    if (gameDir.empty()) return "Custom";
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(ToLongPathW(gameDir + L"\\goggame-*.info").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        FindClose(h);
        return "GOG";
    }
    std::wstring low = ToLowerW(gameDir);
    if (low.find(L"steamapps\\common") != std::wstring::npos || FileExistsLocalW(gameDir + L"\\steam_api64.dll") ||
        FileExistsLocalW(gameDir + L"\\bin\\x64\\steam_api64.dll") ||
        FileExistsLocalW(gameDir + L"\\bin\\Win64_Shipping_Client\\steam_api64.dll")) {
        return "Steam";
    }
    return "Custom";
}

void ScanDirForSeRuntimeDll(const std::wstring& dir,
                            const std::string& dllPrefix,
                            std::string& outTargetGameVer,
                            std::string& outDllVersion) {
    if (dllPrefix.empty() || !DirExistsLocalW(dir)) return;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(ToLongPathW(dir + L"\\*.dll").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::string fn = WideToUtf8(fd.cFileName);
        std::string extracted = ExtractTargetVersionFromSeDll(fn, dllPrefix);
        if (!extracted.empty()) {
            outTargetGameVer = extracted;
            std::string fv = ReadPeFileVersion(dir + L"\\" + fd.cFileName);
            if (!fv.empty()) outDllVersion = fv;
            break;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

uint32_t CountDllsInDir(const std::wstring& dir, bool recursive) {
    if (!DirExistsLocalW(dir)) return 0;
    uint32_t count = 0;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(ToLongPathW(dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (fd.cFileName[0] == L'.') continue;
        std::wstring full = dir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (recursive) count += CountDllsInDir(full, true);
        } else {
            if (ToLowerW(fd.cFileName).ends_with(L".dll")) ++count;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return count;
}

void CollectAddressLibVersionsInDir(const std::wstring& pluginsDir, std::vector<std::string>& outVersions) {
    if (!DirExistsLocalW(pluginsDir)) return;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(ToLongPathW(pluginsDir + L"\\version*.bin").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::string fn = ToLowerA(WideToUtf8(fd.cFileName));
        // e.g. versionlib-1-6-1170-0.bin or version-1-10-163-0.bin (All-in-One ships 30+ versions!)
        size_t dash = fn.find('-');
        size_t dot = fn.rfind(".bin");
        if (dash != std::string::npos && dot != std::string::npos && dot > dash + 1) {
            std::string ver = fn.substr(dash + 1, dot - dash - 1);
            for (char& c : ver) if (c == '-') c = '.';
            if (!ParseVersionParts(ver).empty()) {
                outVersions.push_back(NormalizeShortVersion(ver));
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

uint32_t CountOrUnblockZoneIdRecursive(const std::wstring& dir, bool doUnblock) {
    if (!DirExistsLocalW(dir)) return 0;
    uint32_t count = 0;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(ToLongPathW(dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (fd.cFileName[0] == L'.') continue;
        std::wstring full = dir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            count += CountOrUnblockZoneIdRecursive(full, doUnblock);
        } else if (ToLowerW(fd.cFileName).ends_with(L".dll")) {
            std::wstring ads = ToLongPathW(full + L":Zone.Identifier");
            if (GetFileAttributesW(ads.c_str()) != INVALID_FILE_ATTRIBUTES) {
                if (doUnblock) {
                    if (DeleteFileW(ads.c_str())) ++count;
                } else {
                    ++count;
                }
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return count;
}

struct SimpleHttpReply {
    bool ok = false;
    uint32_t status = 0;
    std::string body;
    std::string error;
};

SimpleHttpReply HttpGetJsonRG(const std::string& url, const std::string& apiKey) {
    SimpleHttpReply rep;
    std::wstring wurl = Utf8ToWide(url);
    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256]{};
    wchar_t path[2048]{};
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath  = path; uc.dwUrlPathLength  = 2048;
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) {
        rep.error = "bad_url";
        return rep;
    }

    std::wstring ua = Utf8ToWide(std::string("STRATUM/") + STRATUM_VERSION_STR);
    HINTERNET hSess = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, nullptr, nullptr, 0);
    if (!hSess) { rep.error = "winhttp_open"; return rep; }
    WinHttpSetTimeouts(hSess, 15000, 15000, 30000, 30000);

    HINTERNET hConn = WinHttpConnect(hSess, host, uc.nPort, 0);
    if (!hConn) { WinHttpCloseHandle(hSess); rep.error = "winhttp_connect"; return rep; }

    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hReq = WinHttpOpenRequest(hConn, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hReq) { WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSess); rep.error = "winhttp_req"; return rep; }

    std::wstring hdrs = L"Accept: application/json\r\nApplication-Name: STRATUM\r\nApplication-Version: " + Utf8ToWide(STRATUM_VERSION_STR) + L"\r\n";
    if (!apiKey.empty()) {
        std::string ak = TrimA(apiKey);
        if (ak.rfind("Bearer ", 0) == 0 || ak.rfind("bearer ", 0) == 0) {
            hdrs += L"Authorization: " + Utf8ToWide(ak) + L"\r\n";
        } else {
            hdrs += L"apikey: " + Utf8ToWide(ak) + L"\r\n";
        }
    }
    WinHttpAddRequestHeaders(hReq, hdrs.c_str(), static_cast<DWORD>(hdrs.size()), WINHTTP_ADDREQ_FLAG_ADD);

    if (!WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) ||
        !WinHttpReceiveResponse(hReq, nullptr)) {
        rep.error = "http_send_failed";
        WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSess);
        return rep;
    }

    DWORD status = 0, stSz = sizeof(status);
    WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &stSz, nullptr);
    rep.status = status;

    DWORD avail = 0;
    while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
        std::string chunk(avail, '\0');
        DWORD rd = 0;
        if (!WinHttpReadData(hReq, chunk.data(), avail, &rd) || rd == 0) break;
        chunk.resize(rd);
        rep.body += chunk;
    }

    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hSess);
    rep.ok = (status >= 200 && status < 300);
    if (!rep.ok) rep.error = "http_" + std::to_string(status);
    return rep;
}

bool MoveDirContentsUp(const std::wstring& childDir, const std::wstring& parentDir) {
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(ToLongPathW(childDir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    do {
        if (fd.cFileName[0] == L'.') continue;
        std::wstring src = childDir + L"\\" + fd.cFileName;
        std::wstring dst = parentDir + L"\\" + fd.cFileName;
        if (!MoveFileExW(ToLongPathW(src).c_str(), ToLongPathW(dst).c_str(), MOVEFILE_REPLACE_EXISTING)) {
            ok = false;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    RemoveDirectoryW(ToLongPathW(childDir).c_str());
    return ok;
}

void UnwrapSingleNestedFolder(const std::wstring& dir) {
    for (int depth = 0; depth < 3; ++depth) {
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(ToLongPathW(dir + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        std::vector<std::wstring> subDirs;
        int fileCount = 0;
        do {
            if (fd.cFileName[0] == L'.') continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                std::wstring low = ToLowerW(fd.cFileName);
                // Do NOT unwrap actual game layout roots like Data, bin, red4ext, Modules, OblivionRemastered
                if (low == L"data" || low == L"bin" || low == L"red4ext" || low == L"r6" ||
                    low == L"modules" || low == L"oblivionremastered") {
                    FindClose(h);
                    return;
                }
                subDirs.push_back(dir + L"\\" + fd.cFileName);
            } else {
                ++fileCount;
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        if (fileCount == 0 && subDirs.size() == 1) {
            MoveDirContentsUp(subDirs[0], dir);
        } else {
            return;
        }
    }
}

void DeleteDirectoryRecursiveW(const std::wstring& dir) {
    if (!DirExistsLocalW(dir)) return;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(ToLongPathW(dir + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.cFileName[0] == L'.') continue;
            std::wstring full = dir + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                DeleteDirectoryRecursiveW(full);
            } else {
                SetFileAttributesW(ToLongPathW(full).c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(ToLongPathW(full).c_str());
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(ToLongPathW(dir).c_str());
}

void CopyDirRecursiveNoOverwrite(const std::wstring& src, const std::wstring& dst, bool overwriteSeFiles) {
    EnsureDirectoriesW(dst);
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(ToLongPathW(src + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == L'.') continue;
        std::wstring sp = src + L"\\" + fd.cFileName;
        std::wstring dp = dst + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            std::wstring low = ToLowerW(fd.cFileName);
            if (low == L"src" || low == L"data") continue; // Data scripts stay in VFS Data root!
            CopyDirRecursiveNoOverwrite(sp, dp, overwriteSeFiles);
        } else {
            std::wstring low = ToLowerW(fd.cFileName);
            if (low == L".stratum_meta.json" || low.ends_with(L".txt") || low.ends_with(L".md")) continue;
            CopyFileW(ToLongPathW(sp).c_str(), ToLongPathW(dp).c_str(), overwriteSeFiles ? FALSE : TRUE);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

// Mount _StratumScriptExtender cleanly into .stratum (Root + optional Data\Scripts) while preserving top priority order
bool MountScriptExtenderLayerInProfile(const std::wstring& profilePath,
                                       const std::string& modsMountRel,
                                       const std::wstring& seRootDir,
                                       const std::wstring& seDataDir) {
    std::string raw;
    if (!ReadUtf8File(profilePath, raw)) return false;

    std::string mountLow = ToLowerA(modsMountRel);
    std::string seRootUtf8 = WideToUtf8(seRootDir);
    std::string seDataUtf8 = WideToUtf8(seDataDir);
    std::string seRootLow = ToLowerA(seRootUtf8);
    std::string seDataLow = ToLowerA(seDataUtf8);

    struct Block {
        std::vector<std::string> headerLines;
        std::vector<std::string> layers;
        bool isRootBlock = false;
        bool iso = false;
        std::string virt;
    };
    std::vector<Block> blocks;
    blocks.push_back(Block{}); // preamble

    std::istringstream iss(raw);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string tr = TrimA(line);
        if (tr == "[root]") {
            Block b;
            b.isRootBlock = true;
            b.headerLines.push_back("[root]");
            blocks.push_back(std::move(b));
            continue;
        }
        Block& cur = blocks.back();
        if (!cur.isRootBlock) {
            cur.headerLines.push_back(line);
            continue;
        }
        size_t eq = tr.find('=');
        if (eq != std::string::npos) {
            std::string k = ToLowerA(TrimA(tr.substr(0, eq)));
            std::string v = TrimA(tr.substr(eq + 1));
            if (k == "virtual") { cur.virt = v; cur.headerLines.push_back(line); continue; }
            if (k == "isolate") { cur.iso = (v == "1" || ToLowerA(v) == "true"); cur.headerLines.push_back(line); continue; }
            if (k == "layer") {
                std::string vl = ToLowerA(v);
                if (vl == seRootLow || (!seDataLow.empty() && vl == seDataLow)) continue; // deduplicate
                cur.layers.push_back(v);
                continue;
            }
        }
        cur.headerLines.push_back(line);
    }

    bool mountedRoot = false;
    for (auto& b : blocks) {
        if (!b.isRootBlock || b.iso || b.virt.empty()) continue;
        std::string vLow = ToLowerA(b.virt);
        while (vLow.size() > 3 && vLow.back() == '\\') vLow.pop_back();
        bool isModsBlock = mountLow.empty() ? true : vLow.ends_with("\\" + mountLow);

        if (mountLow.empty()) {
            // Unified root (Cyberpunk): keep translations above, insert SE layer cleanly right after mods_translations
            size_t insertIdx = 0;
            while (insertIdx < b.layers.size() && ToLowerA(b.layers[insertIdx]).find("\\mods_translations\\") != std::string::npos) {
                ++insertIdx;
            }
            b.layers.insert(b.layers.begin() + static_cast<std::ptrdiff_t>(insertIdx), seRootUtf8);
            mountedRoot = true;
            break;
        } else if (!isModsBlock && !mountedRoot) {
            // Game Root block (Bethesda / Bannerlord): mount SE at top so RootStageGuard picks it up!
            b.layers.insert(b.layers.begin(), seRootUtf8);
            mountedRoot = true;
        } else if (isModsBlock && !seDataUtf8.empty()) {
            // Data block (Bethesda): mount _StratumScriptExtender\Data below StringForwarder / CollectionPatches / Translations
            size_t insertIdx = 0;
            while (insertIdx < b.layers.size()) {
                std::string ll = ToLowerA(b.layers[insertIdx]);
                if (ll.find("_stratumstringforwarder") != std::string::npos ||
                    ll.find("collectionpatches") != std::string::npos ||
                    ll.find("\\mods_translations\\") != std::string::npos) {
                    ++insertIdx;
                } else {
                    break;
                }
            }
            b.layers.insert(b.layers.begin() + static_cast<std::ptrdiff_t>(insertIdx), seDataUtf8);
        }
    }

    if (!mountedRoot) return false;

    std::ostringstream oss;
    for (size_t i = 0; i < blocks.size(); ++i) {
        for (const auto& hl : blocks[i].headerLines) oss << hl << "\n";
        for (const auto& ly : blocks[i].layers) oss << "layer=" << ly << "\n";
        if (blocks[i].isRootBlock && i + 1 < blocks.size()) oss << "\n";
    }
    return WriteUtf8File(profilePath, oss.str());
}

} // namespace

ScriptExtenderSpec GetScriptExtenderSpec(const std::string& engineId) {
    std::string e = ToLowerA(engineId);
    ScriptExtenderSpec s;
    s.engineId = e;
    if (e == "fallout4" || e == "fo4") {
        s.supported = true;
        s.name = "F4SE";
        s.nexusDomain = "fallout4";
        s.nexusModId = 42147;
        s.loaderExeRel = "f4se_loader.exe";
        s.runtimeDllPrefix = "f4se_";
        s.pluginSubdirRel = "F4SE\\Plugins";
        s.versionPinnedDll = true;
    } else if (e == "skyrimse" || e == "sse") {
        s.supported = true;
        s.name = "SKSE64";
        s.nexusDomain = "skyrimspecialedition";
        s.nexusModId = 30379;
        s.loaderExeRel = "skse64_loader.exe";
        s.runtimeDllPrefix = "skse64_";
        s.pluginSubdirRel = "SKSE\\Plugins";
        s.versionPinnedDll = true;
    } else if (e == "starfield" || e == "sf") {
        s.supported = true;
        s.name = "SFSE";
        s.nexusDomain = "starfield";
        s.nexusModId = 106;
        s.loaderExeRel = "sfse_loader.exe";
        s.runtimeDllPrefix = "sfse_";
        s.pluginSubdirRel = "SFSE\\Plugins";
        s.versionPinnedDll = true;
    } else if (e == "falloutnv" || e == "fnv") {
        s.supported = true;
        s.name = "xNVSE";
        s.nexusDomain = "newvegas";
        s.nexusModId = 67883;
        s.loaderExeRel = "nvse_loader.exe";
        s.runtimeDllPrefix = "nvse_";
        s.pluginSubdirRel = "NVSE\\Plugins";
        s.versionPinnedDll = false;
    } else if (e == "cyberpunk2077" || e == "cp77") {
        s.supported = true;
        s.name = "RED4ext";
        s.nexusDomain = "cyberpunk2077";
        s.nexusModId = 2380;
        s.proxyDllRel = "red4ext\\RED4ext.dll";
        s.runtimeDllPrefix = "red4ext";
        s.pluginSubdirRel = "red4ext\\plugins";
        s.versionPinnedDll = false;
    } else if (e == "bannerlord" || e == "m&b2") {
        s.supported = true;
        s.name = "BLSE";
        s.nexusDomain = "mountandblade2bannerlord";
        s.nexusModId = 5068;
        s.loaderExeRel = "bin\\Win64_Shipping_Client\\Bannerlord.BLSE.Standalone.exe";
        s.runtimeDllPrefix = "bannerlord.blse";
        s.pluginSubdirRel = "";
        s.versionPinnedDll = false;
    } else if (e == "oblivionremastered" || e == "obr") {
        s.supported = true;
        s.name = "OBSE64";
        s.nexusDomain = "oblivionremastered";
        s.nexusModId = 282;
        s.loaderExeRel = "OblivionRemastered\\Binaries\\Win64\\obse64_loader.exe";
        s.runtimeDllPrefix = "obse64_";
        s.pluginSubdirRel = "OBSE\\Plugins";
        s.versionPinnedDll = true;
    }
    return s;
}

bool VersionsMatchSemantic(const std::string& a, const std::string& b) {
    auto pa = ParseVersionParts(a);
    auto pb = ParseVersionParts(b);
    if (pa.empty() || pb.empty()) return true;
    while (pa.size() < 4) pa.push_back(0);
    while (pb.size() < 4) pb.push_back(0);
    // Match on major.minor.patch (ignore 4th build digit differences like 1.6.1170.0 vs 1.6.1170 or 2.5 vs 2.5.0.0)
    return pa[0] == pb[0] && pa[1] == pb[1] && pa[2] == pb[2];
}

std::string ExtractTargetVersionFromSeDll(const std::string& dllFileName, const std::string& prefix) {
    std::string low = ToLowerA(dllFileName);
    std::string pref = ToLowerA(prefix);
    if (!low.ends_with(".dll") || low.rfind(pref, 0) != 0) return {};
    std::string mid = low.substr(pref.size(), low.size() - pref.size() - 4);
    if (mid.empty() || !std::isdigit(static_cast<unsigned char>(mid[0]))) return {};
    // Convert underscores to dots (e.g. "1_6_1170" -> "1.6.1170")
    std::string ver;
    for (char c : mid) {
        if (c == '_') ver.push_back('.');
        else if (c >= '0' && c <= '9') ver.push_back(c);
        else return {};
    }
    if (ParseVersionParts(ver).size() < 2) return {};
    return ver;
}

uint32_t UnblockBannerlordModuleDlls(const std::wstring& rootDir) {
    return CountOrUnblockZoneIdRecursive(rootDir, true);
}

RuntimePreflightReport InspectProfileRuntime(const std::wstring& workspaceRoot,
                                             const std::string& engineId,
                                             const std::wstring& gameDir,
                                             const std::wstring& profileDir,
                                             const std::wstring& profilePath) {
    RuntimePreflightReport rep;
    rep.engineId = ToLowerA(engineId);
    rep.gameDir = gameDir;

    auto adapter = CreateAdapterById(rep.engineId, workspaceRoot);
    ScriptExtenderSpec spec = GetScriptExtenderSpec(rep.engineId);
    rep.seName = spec.supported ? spec.name : adapter->ScriptExtenderName();
    rep.seNexusDomain = spec.nexusDomain;
    rep.seNexusModId = spec.nexusModId;
    rep.canAutoInstallSe = spec.supported && spec.nexusModId > 0;
    if (spec.nexusModId > 0 && !spec.nexusDomain.empty()) {
        rep.seNexusUrl = "https://www.nexusmods.com/" + spec.nexusDomain + "/mods/" + std::to_string(spec.nexusModId);
    }

    // 1. Validate game dir & read exact binary version
    std::wstring mainExe, prefLauncher;
    bool physSeFound = false;
    bool validDir = !gameDir.empty() && adapter->ValidateInstallDir(gameDir, mainExe, prefLauncher, physSeFound);
    if (!validDir) {
        rep.ok = false;
        rep.readyToLaunch = false;
        rep.issues.push_back(RuntimeIssue{
            "error", "GAME_DIR_MISSING", "none",
            "Папка игры не найдена",
            "Проверьте путь к установленной игре (" + adapter->DisplayName() + ")."
        });
        return rep;
    }

    rep.mainExePath = mainExe;
    rep.effectiveLauncherExe = prefLauncher;
    rep.gameFileVersion = ReadPeFileVersion(mainExe);
    rep.gameVersion = DetectSemanticGameVersion(rep.engineId, gameDir, mainExe);
    rep.storefront = DetectStorefront(gameDir);

    // 2. Parse collection.json target gameVersions (if profile came from a Nexus collection)
    if (!profileDir.empty()) {
        std::string colRaw;
        JsonValue colJ;
        std::string jerr;
        if (ReadUtf8File(profileDir + L"\\manifest\\collection.json", colRaw) && ParseJson(colRaw, colJ, jerr) && colJ.isObject()) {
            if (auto* info = colJ.get("info"); info && info->isObject()) {
                if (auto* gv = info->get("gameVersions"); gv && gv->isArray() && !gv->asArray().empty()) {
                    if (gv->asArray()[0].isString()) {
                        rep.collectionGameVersion = NormalizeShortVersion(gv->asArray()[0].asString());
                    }
                }
            }
        }
    }

    // 3. Scan .stratum layers (both Game Root layers and Mods/Data layers)
    ParsedProfileRoots parsed = ParseProfileLayers(profilePath, adapter->ModsMountRelative());

    // Count native SE DLL plugins & locate ALL Address Library .bin files (All-in-One ships 30+ versions!)
    std::vector<std::string> allAddrLibVers;
    for (const auto& dl : parsed.dataLayers) {
        if (!spec.pluginSubdirRel.empty()) {
            std::wstring pdir = dl + L"\\" + Utf8ToWide(spec.pluginSubdirRel);
            rep.sePluginCount += CountDllsInDir(pdir, rep.engineId == "cyberpunk2077");
            if (rep.engineId == "fallout4" || rep.engineId == "skyrimse") {
                CollectAddressLibVersionsInDir(pdir, allAddrLibVers);
            }
        } else if (rep.engineId == "bannerlord") {
            // Count Bannerlord DLL modules
            rep.sePluginCount += CountDllsInDir(dl, true);
        }
    }
    if (!allAddrLibVers.empty()) {
        for (const auto& v : allAddrLibVers) {
            if (!rep.gameVersion.empty() && VersionsMatchSemantic(rep.gameVersion, v)) {
                rep.addressLibVersion = v;
                break;
            }
        }
        if (rep.addressLibVersion.empty()) rep.addressLibVersion = allAddrLibVers.back();
    }
    if (rep.engineId == "cyberpunk2077" && rep.sePluginCount == 0) {
        // Also check CET .asi/.lua presence
        for (const auto& rl : parsed.rootLayers) {
            if (FileExistsLocalW(rl + L"\\bin\\x64\\plugins\\cyber_engine_tweaks.asi")) {
                rep.sePluginCount = std::max<uint32_t>(rep.sePluginCount, 1);
                break;
            }
        }
    }
    rep.seRequired = (rep.sePluginCount > 0);

    // 4. Detect Script Extender in Game Root OR in VFS Root layers!
    std::wstring loaderRelW = Utf8ToWide(spec.loaderExeRel);
    std::wstring proxyRelW  = Utf8ToWide(spec.proxyDllRel);

    auto checkDirHasSe = [&](const std::wstring& base) -> bool {
        if (!loaderRelW.empty() && FileExistsLocalW(base + L"\\" + loaderRelW)) return true;
        if (!proxyRelW.empty() && FileExistsLocalW(base + L"\\" + proxyRelW)) return true;
        return false;
    };

    if (spec.supported && checkDirHasSe(gameDir)) {
        rep.seLocation = "game_root";
        rep.seLayerPath = gameDir;
        if (!loaderRelW.empty()) {
            rep.effectiveLauncherExe = gameDir + L"\\" + loaderRelW;
            std::string lver = ReadPeFileVersion(rep.effectiveLauncherExe);
            if (!lver.empty()) rep.seVersion = lver;
        }
        std::wstring dllDir = gameDir;
        if (!loaderRelW.empty()) {
            size_t sl = loaderRelW.find_last_of(L"\\/");
            if (sl != std::wstring::npos) dllDir = gameDir + L"\\" + loaderRelW.substr(0, sl);
        }
        ScanDirForSeRuntimeDll(dllDir, spec.runtimeDllPrefix, rep.seTargetGameVersion, rep.seVersion);
    } else if (spec.supported) {
        for (const auto& rl : parsed.rootLayers) {
            if (checkDirHasSe(rl)) {
                rep.seLocation = "vfs_layer";
                rep.seLayerPath = rl;
                if (!loaderRelW.empty()) {
                    // StratumRun's RootStageGuard hardlinks the loader into gameDir before launch!
                    rep.effectiveLauncherExe = gameDir + L"\\" + loaderRelW;
                    std::string lver = ReadPeFileVersion(rl + L"\\" + loaderRelW);
                    if (!lver.empty()) rep.seVersion = lver;
                }
                std::wstring dllDir = rl;
                if (!loaderRelW.empty()) {
                    size_t sl = loaderRelW.find_last_of(L"\\/");
                    if (sl != std::wstring::npos) dllDir = rl + L"\\" + loaderRelW.substr(0, sl);
                }
                ScanDirForSeRuntimeDll(dllDir, spec.runtimeDllPrefix, rep.seTargetGameVersion, rep.seVersion);
                // Read .stratum_meta.json version fallback (for RED4ext / BLSE)
                if (rep.seVersion.empty()) {
                    std::string dm, mn, mv; uint64_t mid = 0, fid = 0;
                    if (ReadModNexusMeta(rl, dm, mid, fid, mn, mv) && !mv.empty()) rep.seVersion = mv;
                }
                break;
            }
        }
    }

    // 5. Evaluate Script Extender presence & version compatibility
    if (spec.supported && rep.seLocation == "missing") {
        if (rep.seRequired) {
            rep.readyToLaunch = false;
            rep.issues.push_back(RuntimeIssue{
                "error", "SE_MISSING", rep.canAutoInstallSe ? "install_se" : "open_nexus_se",
                rep.seName + " не установлен",
                "В профиле найдено " + std::to_string(rep.sePluginCount) + " DLL-плагинов " + rep.seName +
                ", но сам загрузчик " + rep.seName + " отсутствует. Нажмите «Установить " + rep.seName + "», чтобы STRATUM автоматически подобрал версию под " + rep.gameVersion + "."
            });
        } else if (rep.engineId != "bannerlord") {
            rep.issues.push_back(RuntimeIssue{
                "info", "SE_OPTIONAL_MISSING", rep.canAutoInstallSe ? "install_se" : "none",
                rep.seName + " не установлен (опционально)",
                "Сейчас в сборке нет нативных DLL-плагинов, но вы можете установить " + rep.seName + " в 1 клик."
            });
        }
    } else if (spec.supported && spec.versionPinnedDll && !rep.seTargetGameVersion.empty() && !rep.gameVersion.empty()) {
        if (!VersionsMatchSemantic(rep.gameVersion, rep.seTargetGameVersion)) {
            rep.seMatchesGame = false;
            rep.readyToLaunch = false;
            rep.issues.push_back(RuntimeIssue{
                "error", "SE_VERSION_MISMATCH", rep.canAutoInstallSe ? "install_se" : "open_nexus_se",
                "Несовпадение версий " + rep.seName + " и игры",
                "Установлен " + rep.seName + " для версии игры " + rep.seTargetGameVersion +
                ", а ваша игра имеет версию " + rep.gameVersion + ". Нажмите «Установить " + rep.seName + "» под текущую версию."
            });
        }
    }

    // 6. Evaluate Game Version vs Address Library & Collection target version
    if (!rep.addressLibVersion.empty() && !rep.gameVersion.empty()) {
        if (!VersionsMatchSemantic(rep.gameVersion, rep.addressLibVersion)) {
            rep.versionMatchesExpected = false;
            rep.readyToLaunch = false;
            rep.issues.push_back(RuntimeIssue{
                "error", "GAME_VERSION_MISMATCH", "none",
                "Версия игры не совпадает с Address Library сборки",
                "Ваша игра: " + rep.gameVersion + ", а сборка и Address Library собраны под " + rep.addressLibVersion +
                ". Запуск без даунгрейда/обновления приведёт к ошибке REL/ID.h."
            });
        }
    } else if (!rep.collectionGameVersion.empty() && !rep.gameVersion.empty()) {
        if (!VersionsMatchSemantic(rep.gameVersion, rep.collectionGameVersion)) {
            // If SE runtime DLL already matches the installed game version cleanly, downgrade to warning instead of hard block
            bool seAlreadyAligned = (rep.seLocation != "missing" && rep.seMatchesGame && !rep.seTargetGameVersion.empty());
            rep.versionMatchesExpected = seAlreadyAligned;
            if (!seAlreadyAligned) rep.readyToLaunch = false;
            rep.issues.push_back(RuntimeIssue{
                seAlreadyAligned ? "warning" : "error",
                "GAME_VERSION_MISMATCH", "none",
                "Версия игры отличается от указанной в коллекции",
                "Установлена версия " + rep.gameVersion + ", в манифесте коллекции указана " + rep.collectionGameVersion + "."
            });
        }
    }

    // 7. Address Library warning for heavy Bethesda SE setups
    if ((rep.engineId == "fallout4" || rep.engineId == "skyrimse") && rep.sePluginCount >= 3 && rep.addressLibVersion.empty()) {
        rep.issues.push_back(RuntimeIssue{
            "warning", "ADDRLIB_MISSING", "none",
            "Не найдена библиотека Address Library",
            "В профиле " + std::to_string(rep.sePluginCount) + " DLL-плагинов " + rep.seName +
            ", но файл Address Library (version*.bin) не обнаружен в слоях."
        });
    }

    // 8. Bannerlord NTFS Zone.Identifier DLL lock check!
    if (rep.engineId == "bannerlord" && !profileDir.empty()) {
        rep.bannerlordBlockedDllCount = CountOrUnblockZoneIdRecursive(profileDir + L"\\mods", false)
                                      + CountOrUnblockZoneIdRecursive(profileDir + L"\\mods_fomod", false);
        if (rep.bannerlordBlockedDllCount > 0) {
            rep.issues.push_back(RuntimeIssue{
                "warning", "BANNERLORD_DLLS_BLOCKED", "unblock_dlls",
                "Обнаружены заблокированные Windows DLL (" + std::to_string(rep.bannerlordBlockedDllCount) + ")",
                "Bannerlord (.NET CLR) блокирует DLL с меткой Zone.Identifier (ошибка 0x80131515). STRATUM снимет блокировку в 1 клик."
            });
        }
    }

    return rep;
}

bool SelectBestSeFileFromJson(const std::string& filesJsonBody,
                              const ScriptExtenderSpec& spec,
                              const std::string& gameVersion,
                              const std::string& storefront,
                              uint64_t& outFileId,
                              std::string& outFileName,
                              std::string& outVersion,
                              std::string& outError) {
    outFileId = 0;
    outFileName.clear();
    outVersion.clear();

    JsonValue j;
    std::string perr;
    if (!ParseJson(filesJsonBody, j, perr) || !j.isObject()) {
        outError = "bad_files_json";
        return false;
    }
    auto* files = j.get("files");
    if (!files || !files->isArray() || files->asArray().empty()) {
        outError = "no_files_found";
        return false;
    }

    std::string shortVer = NormalizeShortVersion(gameVersion); // e.g. "1.6.1170" or "1.10.163"
    std::string verUnd = shortVer;
    for (char& c : verUnd) if (c == '.') c = '_';
    std::string verDash = shortVer;
    for (char& c : verDash) if (c == '.') c = '-';
    bool wantGog = (ToLowerA(storefront) == "gog");

    int bestScore = -1000000;
    uint64_t bestTs = 0;

    for (const auto& f : files->asArray()) {
        if (!f.isObject()) continue;
        std::string cat = f.get("category_name") ? ToLowerA(f.get("category_name")->asString()) : "";
        if (cat == "deleted" || cat == "archived") continue;
        uint64_t fid = JsonToU64(f.get("file_id"));
        if (fid == 0) continue;

        std::string name = f.get("name") ? f.get("name")->asString() : "";
        std::string fn   = f.get("file_name") ? f.get("file_name")->asString() : name;
        std::string desc = f.get("description") ? f.get("description")->asString() : "";
        std::string ver  = f.get("version") ? f.get("version")->asString() : "";
        uint64_t ts      = JsonToU64(f.get("uploaded_timestamp"));
        bool isPrimary   = f.get("is_primary") && f.get("is_primary")->asBool();

        std::string hay = ToLowerA(name + " " + fn + " " + desc + " " + ver);

        // Skip source/SDK/PDB-only archives
        if (hay.find("pdb") != std::string::npos || hay.find("debug symbol") != std::string::npos ||
            hay.find("source code") != std::string::npos || hay.find("vortex") != std::string::npos) {
            continue;
        }
        // Skip VR builds for non-VR SkyrimSE/Fallout4
        if (hay.find(" vr ") != std::string::npos || hay.find("sksevr") != std::string::npos ||
            hay.find("f4sevr") != std::string::npos) {
            continue;
        }

        bool mentionsVer = false;
        if (shortVer.size() >= 3) {
            mentionsVer = (hay.find(shortVer) != std::string::npos) ||
                          (hay.find(verUnd) != std::string::npos) ||
                          (hay.find(verDash) != std::string::npos);
        }

        // For old-version files: only allow if it explicitly matches our installed game version!
        if (cat == "old_version" && !mentionsVer) continue;

        int score = 0;
        if (cat == "main") score += 60;
        else if (cat == "update") score += 20;
        else if (cat == "optional") score += 10;
        if (isPrimary) score += 25;

        if (spec.versionPinnedDll && mentionsVer) {
            score += 1000;
        }

        bool isGogBuild = (hay.find("gog") != std::string::npos);
        bool isSteamBuild = (hay.find("steam") != std::string::npos);
        bool isEpicBuild = (hay.find("epic") != std::string::npos || hay.find("egs") != std::string::npos);
        if (isEpicBuild) score -= 800;
        if (wantGog) {
            if (isGogBuild) score += 300;
            else if (isSteamBuild) score -= 500;
        } else {
            if (isSteamBuild) score += 150;
            if (isGogBuild) score -= 500;
        }

        // For Bannerlord BLSE: prefer Standalone/Universal main build over source/module-only patches
        if (spec.engineId == "bannerlord") {
            if (hay.find("blse") != std::string::npos) score += 50;
        }

        if (score > bestScore || (score == bestScore && ts > bestTs)) {
            bestScore = score;
            bestTs = ts;
            outFileId = fid;
            outFileName = fn.empty() ? name : fn;
            outVersion = ver;
        }
    }

    if (outFileId == 0) {
        outError = "no_matching_se_file";
        return false;
    }
    return true;
}

bool AutoInstallScriptExtender(const std::wstring& workspaceRoot,
                               const std::string& engineId,
                               const std::wstring& gameDir,
                               const std::wstring& profileDir,
                               const std::wstring& profilePath,
                               bool installToGameRoot,
                               SeInstallResult& outResult,
                               const std::string& customApiHost) {
    outResult = SeInstallResult{};
    ScriptExtenderSpec spec = GetScriptExtenderSpec(engineId);
    if (!spec.supported || spec.nexusModId == 0) {
        outResult.state = "ERROR";
        outResult.error = "unsupported_engine_se";
        outResult.message = "Авто-установка Script Extender не поддерживается для движка " + engineId;
        return false;
    }

    outResult.seName = spec.name;
    outResult.modId = spec.nexusModId;
    outResult.nexusUrl = "https://www.nexusmods.com/" + spec.nexusDomain + "/mods/" + std::to_string(spec.nexusModId);

    std::string apiKey = LoadNexusApiKey(workspaceRoot);
    if (apiKey.empty() && customApiHost.empty()) {
        outResult.state = "AUTH_REQUIRED";
        outResult.error = "missing_nexus_api_key";
        outResult.message = "Укажите Nexus API Key в разделе «Коллекции Nexus» для авто-установки " + spec.name + ".";
        return false;
    }

    auto adapter = CreateAdapterById(engineId, workspaceRoot);
    std::wstring mainExe, prefLauncher;
    bool seFound = false;
    if (!adapter->ValidateInstallDir(gameDir, mainExe, prefLauncher, seFound)) {
        outResult.state = "ERROR";
        outResult.error = "invalid_game_dir";
        outResult.message = "Не удалось найти исполняемый файл игры в указанной папке.";
        return false;
    }

    std::string gameVer = DetectSemanticGameVersion(engineId, gameDir, mainExe);
    std::string storefront = DetectStorefront(gameDir);

    std::string baseApi = customApiHost.empty() ? "https://api.nexusmods.com" : customApiHost;
    while (!baseApi.empty() && baseApi.back() == '/') baseApi.pop_back();
    std::string filesUrl = baseApi + "/v1/games/" + spec.nexusDomain + "/mods/" + std::to_string(spec.nexusModId) + "/files.json";

    auto rep = HttpGetJsonRG(filesUrl, apiKey);
    if (rep.status == 401) {
        outResult.state = "AUTH_REQUIRED";
        outResult.error = "nexus_401";
        outResult.message = "Nexus отклонил API-ключ (401). Проверьте ключ в настройках.";
        return false;
    }
    if (!rep.ok) {
        outResult.state = "ERROR";
        outResult.error = rep.error;
        outResult.message = "Не удалось получить список файлов " + spec.name + " с Nexus (" + rep.error + ").";
        return false;
    }

    uint64_t fid = 0;
    std::string fname, fver, selErr;
    if (!SelectBestSeFileFromJson(rep.body, spec, gameVer, storefront, fid, fname, fver, selErr)) {
        outResult.state = "ERROR";
        outResult.error = selErr;
        outResult.message = "Не найдена сборка " + spec.name + " под версию игры " + gameVer + ".";
        return false;
    }
    outResult.fileId = fid;
    outResult.fileName = fname;
    outResult.version = fver;

    std::string dlUrl, dlErr;
    uint32_t dlStatus = 0;
    if (!ResolveNexusDownloadUrl(apiKey, spec.nexusDomain, spec.nexusModId, fid, dlUrl, dlErr, customApiHost, "", "", &dlStatus)) {
        if (dlStatus == 403) {
            outResult.state = "PREMIUM_REQUIRED";
            outResult.error = "nexus_403_free_account";
            outResult.message = "Для 1-клик скачивания " + spec.name + " требуется Nexus Premium, либо скачайте файл вручную по ссылке: " + outResult.nexusUrl;
        } else if (dlStatus == 401) {
            outResult.state = "AUTH_REQUIRED";
            outResult.error = "nexus_401";
            outResult.message = "Nexus отклонил API-ключ (401).";
        } else {
            outResult.state = "ERROR";
            outResult.error = dlErr;
            outResult.message = "Не удалось получить ссылку на скачивание " + spec.name + " (" + dlErr + ").";
        }
        return false;
    }

    std::wstring dlDir = profileDir + L"\\downloads";
    EnsureDirectoriesW(dlDir);
    std::string ext = ".7z";
    std::string lowFn = ToLowerA(fname);
    if (lowFn.ends_with(".zip")) ext = ".zip";
    else if (lowFn.ends_with(".rar")) ext = ".rar";
    std::wstring archPath = dlDir + L"\\se_" + std::to_wstring(spec.nexusModId) + L"_" + std::to_wstring(fid) + Utf8ToWide(ext);

    std::atomic<bool> cancelFlag{ false };
    std::string dErr;
    if (!DownloadUrlToFile(dlUrl, archPath, cancelFlag, nullptr, dErr)) {
        outResult.state = "ERROR";
        outResult.error = dErr;
        outResult.message = "Ошибка загрузки архива " + spec.name + ": " + dErr;
        return false;
    }

    std::wstring seDir = profileDir + L"\\mods\\_StratumScriptExtender";
    DeleteDirectoryRecursiveW(seDir);
    EnsureDirectoriesW(seDir);

    std::string exErr;
    if (!ExtractModArchive(archPath, seDir, false, exErr)) {
        outResult.state = "ERROR";
        outResult.error = exErr;
        outResult.message = "Не удалось распаковать архив " + spec.name + ": " + exErr;
        return false;
    }
    UnwrapSingleNestedFolder(seDir);

    // Unblock any downloaded DLLs (essential for Bannerlord BLSE!)
    UnblockBannerlordModuleDlls(seDir);

    // Record Nexus provenance for future version detection
    std::string sha;
    uint64_t archSz = 0;
    Sha256File(archPath, sha, archSz);
    WriteModNexusMeta(seDir, spec.nexusDomain, spec.nexusModId, fid, spec.name, fver, sha);

    outResult.installedDir = seDir;
    if (!spec.loaderExeRel.empty()) {
        outResult.stagedLoaderExe = gameDir + L"\\" + Utf8ToWide(spec.loaderExeRel);
    }

    if (installToGameRoot) {
        CopyDirRecursiveNoOverwrite(seDir, gameDir, true);
        outResult.copiedToGameRoot = true;
    }

    std::wstring seDataDir;
    if (DirExistsLocalW(seDir + L"\\Data") && !adapter->ModsMountRelative().empty()) {
        seDataDir = seDir + L"\\Data";
    }
    outResult.mountedInVfs = MountScriptExtenderLayerInProfile(profilePath, adapter->ModsMountRelative(), seDir, seDataDir);

    outResult.ok = true;
    outResult.state = "DONE";
    outResult.message = spec.name + " " + fver + " успешно установлен в изолированный слой профиля (под версию игры " + gameVer + "). Папка Steam осталась чистой!";
    return true;
}

} // namespace stratum::engines
