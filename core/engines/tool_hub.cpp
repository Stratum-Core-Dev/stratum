#include "tool_hub.h"
#include "../pack/pack_crypto.h"
#include "../pack/pack_json.h"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <functional>
#include <sstream>

using namespace stratum::pack;

namespace stratum::engines {

namespace {

std::string ToLowA(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

std::wstring ToLowW(std::wstring s) {
    for (wchar_t& c : s) if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    return s;
}

std::string SanitizeFolderName(const std::string& raw) {
    std::string out;
    for (unsigned char c : raw) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == ' ' || c == '-' || c == '_' || c == '.') {
            out.push_back(static_cast<char>(c));
        }
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
    if (out.empty()) out = "Tool";
    return out;
}

bool FileExistsW(const std::wstring& p) {
    DWORD a = GetFileAttributesW(ToLongPathW(p).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool DirExistsW(const std::wstring& p) {
    DWORD a = GetFileAttributesW(ToLongPathW(p).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

std::wstring FindFirstMatchingExeRec(const std::wstring& rootDir, const std::vector<std::string>& candidates, int depth = 0) {
    if (depth > 4 || !DirExistsW(rootDir)) return {};
    std::vector<std::wstring> candLow;
    for (const auto& c : candidates) candLow.push_back(ToLowW(Utf8ToWide(c)));

    std::vector<std::wstring> subDirs;
    std::wstring anyExe;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(ToLongPathW(rootDir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return {};
    do {
        if (fd.cFileName[0] == L'.' &&
            (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
        std::wstring nm = fd.cFileName;
        std::wstring full = rootDir + L"\\" + nm;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            subDirs.push_back(full);
        } else {
            std::wstring low = ToLowW(nm);
            for (const auto& cl : candLow) {
                if (low == cl) {
                    FindClose(h);
                    return full;
                }
            }
            if (anyExe.empty() && low.ends_with(L".exe") && low.find(L"unins") == std::wstring::npos) {
                anyExe = full;
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);

    for (const auto& sd : subDirs) {
        std::wstring found = FindFirstMatchingExeRec(sd, candidates, depth + 1);
        if (!found.empty()) return found;
    }
    return (depth == 0) ? anyExe : std::wstring{};
}

std::wstring FindExactCandidateExeRec(const std::wstring& dir,
                                      const std::vector<std::string>& candidates,
                                      int depth,
                                      int maxDepth) {
    if (depth > maxDepth || candidates.empty()) return {};
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(ToLongPathW(dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::vector<std::wstring> subDirs;
    do {
        if (fd.cFileName[0] == L'.' &&
            (fd.cFileName[1] == 0 || (fd.cFileName[1] == L'.' && fd.cFileName[2] == 0))) continue;
        std::wstring full = dir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (depth < maxDepth) subDirs.push_back(full);
        } else {
            std::wstring low = ToLowW(fd.cFileName);
            for (const auto& c : candidates) {
                if (low == ToLowW(Utf8ToWide(c))) {
                    FindClose(h);
                    return full;
                }
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    for (const auto& sd : subDirs) {
        std::wstring found = FindExactCandidateExeRec(sd, candidates, depth + 1, maxDepth);
        if (!found.empty()) return found;
    }
    return {};
}

struct HttpFetchRes {
    bool ok = false;
    int statusCode = 0;
    std::string body;
    std::string finalUrl;
    std::string error;
};

std::string UrlDecodeBasic(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            auto hexVal = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            int h1 = hexVal(s[i + 1]), h2 = hexVal(s[i + 2]);
            if (h1 >= 0 && h2 >= 0) {
                out.push_back(static_cast<char>((h1 << 4) | h2));
                i += 2;
                continue;
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

HttpFetchRes WinHttpFetch(const std::string& url, const std::wstring& outFilePath, int maxRedirects = 6,
                          const wchar_t* acceptHeader = L"Accept: application/vnd.github+json\r\n") {
    HttpFetchRes res;
    std::string curUrl = url;

    for (int hop = 0; hop <= maxRedirects; ++hop) {
        std::wstring wUrl = Utf8ToWide(curUrl);
        URL_COMPONENTSW uc{};
        uc.dwStructSize = sizeof(uc);
        wchar_t hostBuf[256]{};
        wchar_t pathBuf[2048]{};
        uc.lpszHostName = hostBuf;
        uc.dwHostNameLength = 256;
        uc.lpszUrlPath = pathBuf;
        uc.dwUrlPathLength = 2048;
        if (!WinHttpCrackUrl(wUrl.c_str(), static_cast<DWORD>(wUrl.size()), 0, &uc)) {
            res.error = "invalid_url";
            return res;
        }
        bool isHttps = (uc.nScheme == INTERNET_SCHEME_HTTPS);
        INTERNET_PORT port = uc.nPort ? uc.nPort : (isHttps ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT);

        HINTERNET hSess = WinHttpOpen(L"STRATUM-ToolHub/1.5 (+https://stratum-core.com)",
                                      WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                      WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!hSess) { res.error = "winhttp_open_failed"; return res; }
        WinHttpSetTimeouts(hSess, 10000, 15000, 15000, 60000);

        HINTERNET hConn = WinHttpConnect(hSess, hostBuf, port, 0);
        if (!hConn) { WinHttpCloseHandle(hSess); res.error = "winhttp_connect_failed"; return res; }

        DWORD flags = isHttps ? WINHTTP_FLAG_SECURE : 0;
        HINTERNET hReq = WinHttpOpenRequest(hConn, L"GET", pathBuf[0] ? pathBuf : L"/",
                                            nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        if (!hReq) {
            WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSess);
            res.error = "winhttp_request_failed";
            return res;
        }

        // Disable automatic redirects so we handle GitHub -> S3/CDN redirects cleanly even across HTTP/HTTPS in tests
        DWORD redirPolicy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        WinHttpSetOption(hReq, WINHTTP_OPTION_REDIRECT_POLICY, &redirPolicy, sizeof(redirPolicy));
        if (acceptHeader && acceptHeader[0]) {
            WinHttpAddRequestHeaders(hReq, acceptHeader, static_cast<DWORD>(-1), WINHTTP_ADDREQ_FLAG_ADD);
        }

        bool sent = WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) != FALSE;
        bool recvd = sent && (WinHttpReceiveResponse(hReq, nullptr) != FALSE);
        if (!recvd) {
            DWORD gle = GetLastError();
            WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSess);
            res.error = "winhttp_network_err_" + std::to_string(gle);
            return res;
        }

        DWORD status = 0;
        DWORD sz = sizeof(status);
        WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
        res.statusCode = static_cast<int>(status);

        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
            wchar_t loc[2048]{};
            DWORD locSz = sizeof(loc);
            if (WinHttpQueryHeaders(hReq, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, loc, &locSz, WINHTTP_NO_HEADER_INDEX)) {
                std::string nextUrl = WideToUtf8(loc);
                if (!nextUrl.empty() && nextUrl[0] == '/') {
                    nextUrl = (isHttps ? std::string("https://") : std::string("http://")) + WideToUtf8(hostBuf) + nextUrl;
                }
                curUrl = std::move(nextUrl);
                WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSess);
                continue;
            }
        }
        res.finalUrl = curUrl;

        if (status < 200 || status >= 300) {
            WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSess);
            res.error = "http_" + std::to_string(status);
            return res;
        }

        HANDLE hOut = INVALID_HANDLE_VALUE;
        if (!outFilePath.empty()) {
            EnsureDirectoriesW(ParentDirW(outFilePath));
            hOut = CreateFileW(ToLongPathW(outFilePath).c_str(), GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (hOut == INVALID_HANDLE_VALUE) {
                WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSess);
                res.error = "cannot_create_output_file";
                return res;
            }
        }

        std::vector<char> buf(65536);
        bool writeOk = true;
        while (true) {
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(hReq, &avail) || avail == 0) break;
            DWORD toRead = std::min<DWORD>(avail, static_cast<DWORD>(buf.size()));
            DWORD got = 0;
            if (!WinHttpReadData(hReq, buf.data(), toRead, &got) || got == 0) break;
            if (hOut != INVALID_HANDLE_VALUE) {
                DWORD wr = 0;
                if (!WriteFile(hOut, buf.data(), got, &wr, nullptr) || wr != got) {
                    writeOk = false;
                    break;
                }
            } else {
                res.body.append(buf.data(), got);
                if (res.body.size() > 8 * 1024 * 1024) break;
            }
        }
        if (hOut != INVALID_HANDLE_VALUE) CloseHandle(hOut);
        WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSess);
        res.ok = writeOk;
        if (!writeOk) res.error = "disk_write_failed";
        return res;
    }
    res.error = "too_many_redirects";
    return res;
}

std::wstring Find7ZipExeW(const std::wstring& workspaceRoot) {
    std::vector<std::wstring> cands;
    wchar_t exeBuf[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        std::wstring exeDir(exeBuf, n);
        size_t sl = exeDir.find_last_of(L"\\/");
        if (sl != std::wstring::npos) {
            exeDir = exeDir.substr(0, sl);
            cands.push_back(exeDir + L"\\7z.exe");
            cands.push_back(exeDir + L"\\7za.exe");
            cands.push_back(exeDir + L"\\tools\\7z.exe");
            cands.push_back(exeDir + L"\\tools\\7za.exe");
        }
    }
    if (!workspaceRoot.empty()) {
        cands.push_back(workspaceRoot + L"\\tools\\7z.exe");
        cands.push_back(workspaceRoot + L"\\tools\\7za.exe");
    }
    cands.push_back(L"C:\\Program Files\\7-Zip\\7z.exe");
    cands.push_back(L"C:\\Program Files (x86)\\7-Zip\\7z.exe");
    for (const auto& c : cands) {
        if (FileExistsW(c)) return c;
    }
    return {};
}

bool RunHiddenProcessW(const std::wstring& exePath, const std::wstring& cmdLine, const std::wstring& workDir, DWORD timeoutMs = 90000) {
    std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
    cmdBuf.push_back(L'\0');
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exePath.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, workDir.c_str(), &si, &pi)) {
        return false;
    }
    WaitForSingleObject(pi.hProcess, timeoutMs);
    DWORD ec = 1;
    GetExitCodeProcess(pi.hProcess, &ec);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return ec == 0;
}

bool ExtractArchiveWindows(const std::wstring& archivePath, const std::wstring& dstDir, const std::wstring& workspaceRoot = L"") {
    EnsureDirectoriesW(dstDir);
    std::string pathLow = ToLowA(WideToUtf8(archivePath));
    bool is7zOrRar = pathLow.ends_with(".7z") || pathLow.ends_with(".rar");

    wchar_t sysDir[MAX_PATH]{};
    GetSystemDirectoryW(sysDir, MAX_PATH);
    std::wstring tarExe = std::wstring(sysDir) + L"\\tar.exe";
    std::wstring szExe  = Find7ZipExeW(workspaceRoot);

    auto try7z = [&]() -> bool {
        if (szExe.empty()) return false;
        std::wstring cmd = L"\"" + szExe + L"\" x -y \"-o" + dstDir + L"\" \"" + archivePath + L"\"";
        return RunHiddenProcessW(szExe, cmd, dstDir, 120000);
    };
    auto tryTar = [&]() -> bool {
        if (!FileExistsW(tarExe)) return false;
        std::wstring cmd = L"\"" + tarExe + L"\" -xf \"" + archivePath + L"\" -C \"" + dstDir + L"\"";
        return RunHiddenProcessW(tarExe, cmd, dstDir, 90000);
    };

    if (is7zOrRar) {
        if (try7z()) return true;
        return tryTar(); // Windows 11 23H2+ bsdtar/libarchive natively extracts .7z & .rar too!
    }
    if (tryTar()) return true;
    return try7z();
}

bool MatchesAssetFilter(const std::string& assetNameLow, const std::string& filterExpr) {
    // Reject signatures, checksums, debug symbols, source tarballs, and non-Windows builds
    if (assetNameLow.ends_with(".sha256") || assetNameLow.ends_with(".sig") || assetNameLow.ends_with(".asc") ||
        assetNameLow.ends_with(".appimage") || assetNameLow.ends_with(".msi") ||
        assetNameLow.find("linux") != std::string::npos || assetNameLow.find("macos") != std::string::npos ||
        assetNameLow.find("darwin") != std::string::npos || assetNameLow.find("osx") != std::string::npos ||
        assetNameLow.find("-pdb") != std::string::npos || assetNameLow.find("symbols") != std::string::npos ||
        assetNameLow.find("python.source") != std::string::npos || assetNameLow.find("arm64") != std::string::npos) {
        return false;
    }
    if (filterExpr.empty()) {
        return assetNameLow.ends_with(".zip") || assetNameLow.ends_with(".7z") ||
               assetNameLow.ends_with(".rar") || assetNameLow.ends_with(".exe");
    }
    std::istringstream iss(filterExpr);
    std::string tok;
    while (std::getline(iss, tok, '|')) {
        std::string t = ToLowA(tok);
        if (!t.empty() && assetNameLow.find(t) != std::string::npos) return true;
    }
    return false;
}

} // namespace

std::vector<ToolHubItem> LoadToolHubCatalog(const std::wstring& workspaceRoot) {
    std::vector<ToolHubItem> out;
    std::wstring p = workspaceRoot + L"\\engines\\tools_catalog.json";
    std::string raw;
    if (!ReadUtf8File(p, raw)) return out;
    JsonValue j;
    std::string err;
    if (!ParseJson(raw, j, err) || !j.isObject()) return out;
    const JsonValue* arr = j.get("tools");
    if (!arr || !arr->isArray()) return out;

    for (const auto& item : arr->asArray()) {
        if (!item.isObject()) continue;
        ToolHubItem t;
        t.id          = item.get("id")          ? item.get("id")->asString()          : "";
        t.name        = item.get("name")        ? item.get("name")->asString()        : "";
        t.category    = item.get("category")    ? item.get("category")->asString()    : "Utility";
        t.installMode = item.get("installMode") ? item.get("installMode")->asString() : "tool_exe";
        t.githubRepo  = item.get("githubRepo")  ? item.get("githubRepo")->asString()  : "";
        t.assetMatch  = item.get("assetMatch")  ? item.get("assetMatch")->asString()  : ".zip";
        t.defaultArgs = item.get("defaultArgs") ? item.get("defaultArgs")->asString() : "";
        t.recommended = item.get("recommended") ? item.get("recommended")->asBool()   : false;
        t.homepageUrl = item.get("homepageUrl") ? item.get("homepageUrl")->asString() : "";
        t.descEn      = item.get("descEn")      ? item.get("descEn")->asString()      : "";
        t.descRu      = item.get("descRu")      ? item.get("descRu")->asString()      : "";
        if (const auto* ar = item.get("archetypes"); ar && ar->isArray()) {
            for (const auto& v : ar->asArray()) if (v.isString()) t.archetypes.push_back(ToLowA(v.asString()));
        }
        if (const auto* eg = item.get("engines"); eg && eg->isArray()) {
            for (const auto& v : eg->asArray()) if (v.isString()) t.engines.push_back(ToLowA(v.asString()));
        }
        if (const auto* ex = item.get("exeCandidates"); ex && ex->isArray()) {
            for (const auto& v : ex->asArray()) if (v.isString()) t.exeCandidates.push_back(v.asString());
        }
        if (!t.id.empty() && !t.name.empty()) out.push_back(std::move(t));
    }
    return out;
}

std::vector<ToolHubItem> ListToolHubForProfile(const std::wstring& workspaceRoot,
                                               const std::wstring& profileDir,
                                               const std::string& engineId,
                                               const std::string& archetype) {
    std::string engLow  = ToLowA(engineId);
    std::string archLow = ToLowA(archetype);
    auto all = LoadToolHubCatalog(workspaceRoot);
    std::vector<ToolHubItem> out;

    for (auto& t : all) {
        bool matchArch = t.archetypes.empty();
        for (const auto& a : t.archetypes) if (a == archLow) { matchArch = true; break; }
        if (!matchArch) continue;
        if (!t.engines.empty()) {
            bool matchEng = false;
            for (const auto& e : t.engines) if (e == engLow) { matchEng = true; break; }
            if (!matchEng) continue;
        }

        // Check installed status via .stratum_tool_meta.json
        std::wstring targetDir = (t.installMode == "mod_layer" && !profileDir.empty())
            ? (profileDir + L"\\user_fork\\" + Utf8ToWide(SanitizeFolderName(t.name)))
            : (workspaceRoot + L"\\tools\\" + Utf8ToWide(t.id));
        std::wstring metaPath = targetDir + L"\\.stratum_tool_meta.json";
        std::string mRaw;
        JsonValue mj;
        std::string mErr;
        if (ReadUtf8File(metaPath, mRaw) && ParseJson(mRaw, mj, mErr) && mj.isObject()) {
            t.installed        = true;
            t.installedVersion = mj.get("version")       ? mj.get("version")->asString()       : "";
            t.installedPath    = mj.get("installedPath") ? mj.get("installedPath")->asString() : WideToUtf8(targetDir);
        }
        out.push_back(std::move(t));
    }
    return out;
}

ToolHubInstallResult InstallToolFromHub(const std::wstring& workspaceRoot,
                                        const std::wstring& profileDir,
                                        const std::string& engineId,
                                        const std::string& archetype,
                                        const std::string& toolId,
                                        const std::string& overrideApiBase) {
    ToolHubInstallResult res;
    res.toolId = toolId;

    auto catalog = LoadToolHubCatalog(workspaceRoot);
    const ToolHubItem* found = nullptr;
    for (const auto& it : catalog) {
        if (ToLowA(it.id) == ToLowA(toolId)) { found = &it; break; }
    }
    if (!found) {
        res.error = "tool_not_in_catalog";
        return res;
    }
    res.name        = found->name;
    res.category    = found->category;
    res.installMode = found->installMode;
    res.defaultArgs = found->defaultArgs;

    if (found->githubRepo.empty()) {
        res.error = "manual_download_required";
        return res;
    }

    std::string apiBase = overrideApiBase.empty() ? "https://api.github.com" : overrideApiBase;
    while (!apiBase.empty() && apiBase.back() == '/') apiBase.pop_back();
    std::string relUrl = apiBase + "/repos/" + found->githubRepo + "/releases/latest";

    auto tryLocalProfileFallback = [&](const std::string& fallbackReason) -> bool {
        if (found->installMode != "tool_exe" || found->exeCandidates.empty()) return false;
        std::wstring localExe;
        if (!profileDir.empty()) {
            localExe = FindExactCandidateExeRec(profileDir + L"\\mods", found->exeCandidates, 0, 4);
            if (localExe.empty()) {
                localExe = FindExactCandidateExeRec(profileDir + L"\\user_fork", found->exeCandidates, 0, 4);
            }
        }
        if (localExe.empty()) {
            localExe = FindExactCandidateExeRec(workspaceRoot + L"\\tools\\" + Utf8ToWide(found->id), found->exeCandidates, 0, 3);
        }
        if (localExe.empty()) return false;

        std::wstring metaDir = workspaceRoot + L"\\tools\\" + Utf8ToWide(found->id);
        EnsureDirectoriesW(metaDir);
        res.version         = "local-profile";
        res.assetName       = WideToUtf8(localExe.substr(localExe.find_last_of(L"\\/") + 1));
        res.installedDir    = WideToUtf8(ParentDirW(localExe));
        res.resolvedExePath = WideToUtf8(localExe);

        JsonValue::Object meta;
        meta["id"]            = found->id;
        meta["name"]          = found->name;
        meta["version"]       = res.version;
        meta["assetName"]     = res.assetName;
        meta["engineId"]      = engineId;
        meta["archetype"]     = archetype;
        meta["installMode"]   = found->installMode;
        meta["installedPath"] = res.resolvedExePath;
        meta["source"]        = fallbackReason;
        WriteUtf8File(metaDir + L"\\.stratum_tool_meta.json", SerializeJson(meta, 2));
        res.ok = true;
        return true;
    };

    struct ReleaseAssetItem {
        std::string name;
        std::string url;
    };
    std::string tag = "latest";
    std::vector<ReleaseAssetItem> assetList;

    auto metaFetch = WinHttpFetch(relUrl, L"");
    if (metaFetch.ok) {
        JsonValue rj;
        std::string perr;
        if (ParseJson(metaFetch.body, rj, perr) && rj.isObject()) {
            if (rj.get("tag_name")) tag = rj.get("tag_name")->asString();
            if (const JsonValue* assets = rj.get("assets"); assets && assets->isArray()) {
                for (const auto& a : assets->asArray()) {
                    if (!a.isObject()) continue;
                    std::string nm = a.get("name")                 ? a.get("name")->asString()                 : "";
                    std::string dl = a.get("browser_download_url") ? a.get("browser_download_url")->asString() : "";
                    if (!nm.empty() && !dl.empty()) assetList.push_back({ nm, dl });
                }
            }
        }
    }

    // Fallback when api.github.com hits shared-VPN IP rate limit (HTTP 403/429) or API block:
    // Resolve latest release tag & assets directly from github.com web HTML (no 60 req/hr API rate limit!)
    if (assetList.empty() && overrideApiBase.empty() && (!metaFetch.ok || metaFetch.statusCode == 403 || metaFetch.statusCode == 429)) {
        const wchar_t* htmlAccept = L"Accept: text/html,application/xhtml+xml,*/*\r\n";
        std::string webLatestUrl = "https://github.com/" + found->githubRepo + "/releases/latest";
        auto webLatest = WinHttpFetch(webLatestUrl, L"", 6, htmlAccept);
        std::string resolvedTag;
        if (webLatest.ok && !webLatest.finalUrl.empty()) {
            size_t tpos = webLatest.finalUrl.find("/releases/tag/");
            if (tpos != std::string::npos) {
                resolvedTag = webLatest.finalUrl.substr(tpos + 14);
                size_t qpos = resolvedTag.find_first_of("?#");
                if (qpos != std::string::npos) resolvedTag.resize(qpos);
            }
        }
        if (!resolvedTag.empty()) {
            tag = resolvedTag;
            std::string expUrl = "https://github.com/" + found->githubRepo + "/releases/expanded_assets/" + resolvedTag;
            auto expFetch = WinHttpFetch(expUrl, L"", 6, htmlAccept);
            const std::string& htmlSrc = (expFetch.ok && !expFetch.body.empty()) ? expFetch.body : webLatest.body;
            std::string needle = "/releases/download/";
            size_t scan = 0;
            while ((scan = htmlSrc.find("href=\"", scan)) != std::string::npos) {
                scan += 6;
                size_t endQ = htmlSrc.find('"', scan);
                if (endQ == std::string::npos) break;
                std::string href = htmlSrc.substr(scan, endQ - scan);
                scan = endQ + 1;
                if (href.find(needle) == std::string::npos) continue;
                std::string fullDl = (!href.empty() && href[0] == '/') ? ("https://github.com" + href) : href;
                size_t slash = href.find_last_of('/');
                if (slash == std::string::npos || slash + 1 >= href.size()) continue;
                std::string nm = UrlDecodeBasic(href.substr(slash + 1));
                size_t qp = nm.find_first_of("?#");
                if (qp != std::string::npos) nm.resize(qp);
                if (!nm.empty()) assetList.push_back({ nm, fullDl });
            }
        }
    }

    res.version = tag;
    if (assetList.empty()) {
        if (tryLocalProfileFallback(!metaFetch.ok ? "github_unavailable" : "github_source_only_release")) return res;
        res.error = !metaFetch.ok ? ("github_release_fetch_failed:" + metaFetch.error) : "no_release_assets";
        return res;
    }

    // Prefer .zip matching assetMatch, then .7z / .rar / .exe (7z.exe + Win11 bsdtar supported!)
    const bool has7z = !Find7ZipExeW(workspaceRoot).empty();
    std::string chosenName, chosenUrl;
    int bestScore = -1;
    for (const auto& a : assetList) {
        const std::string& nm = a.name;
        const std::string& dl = a.url;
        if (nm.empty() || dl.empty()) continue;
        std::string low = ToLowA(nm);
        if (!MatchesAssetFilter(low, found->assetMatch)) continue;
        int score = 10;
        if (low.ends_with(".zip")) score += 50;
        else if (low.ends_with(".7z")) score += (has7z ? 45 : 35);
        else if (low.ends_with(".rar")) score += (has7z ? 35 : 25);
        else if (low.ends_with(".exe")) score += 30;
        if (low.find("x64") != std::string::npos || low.find("win64") != std::string::npos || low.find("windows") != std::string::npos) score += 20;
        if (low.find("pdb") != std::string::npos || low.find("debug") != std::string::npos || low.find("src") != std::string::npos) score -= 40;
        if (score > bestScore) {
            bestScore  = score;
            chosenName = nm;
            chosenUrl  = dl;
        }
    }

    if (chosenUrl.empty()) {
        res.error = "no_compatible_windows_archive_asset";
        return res;
    }
    res.assetName = chosenName;

    std::wstring cacheFile = workspaceRoot + L"\\cache\\toolhub\\" + Utf8ToWide(found->id + "_" + SanitizeFolderName(chosenName));
    auto dlFetch = WinHttpFetch(chosenUrl, cacheFile, 6, L"Accept: */*\r\n");
    if (!dlFetch.ok) {
        res.error = "asset_download_failed:" + dlFetch.error;
        return res;
    }

    uint64_t fSize = 0;
    std::string sha;
    if (!Sha256File(cacheFile, sha, fSize) || sha.empty() || fSize == 0) {
        res.error = "downloaded_file_empty";
        return res;
    }
    res.sha256 = sha;
    res.bytes  = fSize;

    std::wstring dstDir = (found->installMode == "mod_layer" && !profileDir.empty())
        ? (profileDir + L"\\user_fork\\" + Utf8ToWide(SanitizeFolderName(found->name)))
        : (workspaceRoot + L"\\tools\\" + Utf8ToWide(found->id));
    EnsureDirectoriesW(dstDir);

    std::string nmLow = ToLowA(chosenName);
    if (nmLow.ends_with(".exe")) {
        std::wstring dstExe = dstDir + L"\\" + Utf8ToWide(chosenName);
        if (!CopyFileW(ToLongPathW(cacheFile).c_str(), ToLongPathW(dstExe).c_str(), FALSE)) {
            res.error = "copy_exe_failed";
            return res;
        }
        res.resolvedExePath = WideToUtf8(dstExe);
    } else if (nmLow.ends_with(".zip") || nmLow.ends_with(".7z") || nmLow.ends_with(".rar")) {
        if (!ExtractArchiveWindows(cacheFile, dstDir, workspaceRoot)) {
            res.error = "archive_extract_failed";
            return res;
        }
    } else {
        res.error = "unsupported_archive_format_" + chosenName;
        return res;
    }

    res.installedDir = WideToUtf8(dstDir);
    if (found->installMode == "tool_exe") {
        if (res.resolvedExePath.empty()) {
            std::wstring exeFound = FindFirstMatchingExeRec(dstDir, found->exeCandidates, 0);
            if (!exeFound.empty()) res.resolvedExePath = WideToUtf8(exeFound);
        }
    } else {
        res.mountedLayerDir = WideToUtf8(dstDir);
    }

    // Persist install receipt for instant UI status
    JsonValue::Object meta;
    meta["id"]            = found->id;
    meta["name"]          = found->name;
    meta["version"]       = res.version;
    meta["assetName"]     = res.assetName;
    meta["sha256"]        = res.sha256;
    meta["bytes"]         = res.bytes;
    meta["engineId"]      = engineId;
    meta["archetype"]     = archetype;
    meta["installMode"]   = found->installMode;
    meta["installedPath"] = !res.resolvedExePath.empty() ? res.resolvedExePath : res.installedDir;
    WriteUtf8File(dstDir + L"\\.stratum_tool_meta.json", SerializeJson(meta, 2));

    res.ok = true;
    return res;
}

} // namespace stratum::engines
