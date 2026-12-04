#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include "nexus_client.h"

#include "../pack/pack_crypto.h"
#include "../pack/pack_json.h"
#include "../version.h"

#include <bcrypt.h>
#include <winhttp.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <sstream>

using namespace stratum::pack;

namespace stratum::nexus {

namespace {

std::mutex g_rlMu;
NexusRateLimits g_lastRl;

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

std::string UrlDecodeA(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '%' && i + 2 < in.size()) {
            unsigned v = static_cast<unsigned>(std::strtoul(in.substr(i + 1, 2).c_str(), nullptr, 16));
            out.push_back(static_cast<char>(v));
            i += 2;
        } else if (in[i] == '+') {
            out.push_back(' ');
        } else {
            out.push_back(in[i]);
        }
    }
    return out;
}

std::string UrlEncodeParamA(const std::string& in) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : in) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

std::string LocalTimestampStr() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%04u-%02u-%02u %02u:%02u:%02u",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
}

struct ParsedUrl {
    bool ok = false;
    bool isHttps = true;
    std::wstring host;
    INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
    std::wstring pathAndQuery;
};

ParsedUrl SplitUrl(const std::string& urlUtf8) {
    ParsedUrl out;
    std::wstring w = Utf8ToWide(TrimA(urlUtf8));
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t hostBuf[512]{};
    wchar_t pathBuf[2048]{};
    wchar_t extraBuf[1024]{};
    uc.lpszHostName      = hostBuf;
    uc.dwHostNameLength  = 512;
    uc.lpszUrlPath       = pathBuf;
    uc.dwUrlPathLength   = 2048;
    uc.lpszExtraInfo     = extraBuf;
    uc.dwExtraInfoLength = 1024;
    if (!WinHttpCrackUrl(w.c_str(), static_cast<DWORD>(w.size()), 0, &uc)) return out;
    out.ok = true;
    out.isHttps = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    out.host = hostBuf;
    out.port = uc.nPort;
    out.pathAndQuery = std::wstring(pathBuf) + std::wstring(extraBuf);
    if (out.pathAndQuery.empty()) out.pathAndQuery = L"/";
    return out;
}

std::string ResolveApiBaseUrl(const std::string& customApiHost) {
    if (!customApiHost.empty()) {
        std::string h = TrimA(customApiHost);
        while (!h.empty() && h.back() == '/') h.pop_back();
        return h;
    }
    return "https://api.nexusmods.com";
}

std::string QueryCustomHeaderA(HINTERNET hReq, const wchar_t* headerName) {
    wchar_t buf[256]{};
    DWORD len = sizeof(buf);
    if (WinHttpQueryHeaders(hReq, WINHTTP_QUERY_CUSTOM, headerName, buf, &len, WINHTTP_NO_HEADER_INDEX)) {
        return TrimA(WideToUtf8(std::wstring(buf, len / sizeof(wchar_t))));
    }
    return {};
}

void CaptureRateLimitHeaders(HINTERNET hReq) {
    std::string dLim = QueryCustomHeaderA(hReq, L"X-RL-Daily-Limit");
    std::string dRem = QueryCustomHeaderA(hReq, L"X-RL-Daily-Remaining");
    std::string hLim = QueryCustomHeaderA(hReq, L"X-RL-Hourly-Limit");
    std::string hRem = QueryCustomHeaderA(hReq, L"X-RL-Hourly-Remaining");
    std::string dRst = QueryCustomHeaderA(hReq, L"X-RL-Daily-Reset");
    std::string hRst = QueryCustomHeaderA(hReq, L"X-RL-Hourly-Reset");
    if (!dRem.empty() || !hRem.empty()) {
        std::lock_guard<std::mutex> lk(g_rlMu);
        g_lastRl.known = true;
        if (!dLim.empty()) g_lastRl.dailyLimit      = std::atoi(dLim.c_str());
        if (!dRem.empty()) g_lastRl.dailyRemaining  = std::atoi(dRem.c_str());
        if (!hLim.empty()) g_lastRl.hourlyLimit     = std::atoi(hLim.c_str());
        if (!hRem.empty()) g_lastRl.hourlyRemaining = std::atoi(hRem.c_str());
        if (!dRst.empty()) g_lastRl.dailyReset      = dRst;
        if (!hRst.empty()) g_lastRl.hourlyReset     = hRst;
    }
}

struct HttpReply {
    bool ok = false;
    DWORD statusCode = 0;
    std::string body;
    std::string error;
};

// Shared thread-safe WinHTTP sessions for automatic TCP Keep-Alive & TLS session reuse
// across parallel Nexus API and CDN download workers (MSDN: session handles are thread-safe).
HINTERNET GetSharedWinHttpSession(bool forDownload) {
    auto createSess = [](DWORD recvTimeoutMs) -> HINTERNET {
        std::wstring ua = Utf8ToWide(std::string("STRATUM/") + STRATUM_VERSION_STR + " (Windows x64)");
        HINTERNET h = WinHttpOpen(ua.c_str(),
                                  WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (h) {
            WinHttpSetTimeouts(h, 15000, 15000, 30000, recvTimeoutMs);
            DWORD maxConns = 8;
            WinHttpSetOption(h, WINHTTP_OPTION_MAX_CONNS_PER_SERVER, &maxConns, sizeof(maxConns));
#ifdef WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL
            DWORD http2 = WINHTTP_PROTOCOL_FLAG_HTTP2;
            WinHttpSetOption(h, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, &http2, sizeof(http2));
#endif
        }
        return h;
    };
    if (forDownload) {
        static HINTERNET s_dlSession = createSess(120000);
        return s_dlSession;
    }
    static HINTERNET s_apiSession = createSess(60000);
    return s_apiSession;
}

HttpReply WinHttpJsonRequest(const std::string& methodUtf8,
                             const std::string& fullUrl,
                             const std::string& apiKey,
                             const std::string& reqBodyUtf8 = "",
                             const std::string& extraHeader = "") {
    HttpReply rep;
    auto u = SplitUrl(fullUrl);
    if (!u.ok) { rep.error = "invalid_url"; return rep; }

    HINTERNET hSession = GetSharedWinHttpSession(false);
    if (!hSession) { rep.error = "winhttp_open_failed"; return rep; }

    HINTERNET hConnect = WinHttpConnect(hSession, u.host.c_str(), u.port, 0);
    if (!hConnect) {
        rep.error = "winhttp_connect_failed";
        return rep;
    }

    DWORD flags = u.isHttps ? WINHTTP_FLAG_SECURE : 0;
    std::wstring methodW = Utf8ToWide(methodUtf8);
    HINTERNET hReq = WinHttpOpenRequest(hConnect, methodW.c_str(), u.pathAndQuery.c_str(),
                                        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hReq) {
        WinHttpCloseHandle(hConnect);
        rep.error = "winhttp_request_failed";
        return rep;
    }

    // Always identify client cleanly per Nexus Mods API ToS!
    std::wstring hdrs = L"Accept: application/json\r\nApplication-Name: STRATUM\r\nApplication-Version: " +
                        Utf8ToWide(STRATUM_VERSION_STR) + L"\r\n";
    if (!apiKey.empty()) {
        std::string ak = TrimA(apiKey);
        if (ak.rfind("Bearer ", 0) == 0 || ak.rfind("bearer ", 0) == 0) {
            hdrs += L"Authorization: Bearer " + Utf8ToWide(TrimA(ak.substr(7))) + L"\r\n";
        } else {
            hdrs += L"apikey: " + Utf8ToWide(ak) + L"\r\n";
        }
    }
    if (!reqBodyUtf8.empty()) {
        if (extraHeader.find("Content-Type:") == std::string::npos &&
            extraHeader.find("content-type:") == std::string::npos) {
            hdrs += L"Content-Type: application/json\r\n";
        }
    }
    if (!extraHeader.empty()) {
        hdrs += Utf8ToWide(extraHeader) + L"\r\n";
    }
    WinHttpAddRequestHeaders(hReq, hdrs.c_str(), static_cast<DWORD>(hdrs.size()), WINHTTP_ADDREQ_FLAG_ADD);

    LPVOID bodyPtr = reqBodyUtf8.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(reqBodyUtf8.data());
    DWORD  bodyLen = static_cast<DWORD>(reqBodyUtf8.size());
    BOOL sent = WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, bodyPtr, bodyLen, bodyLen, 0);
    if (!sent || !WinHttpReceiveResponse(hReq, nullptr)) {
        DWORD le = GetLastError();
        WinHttpCloseHandle(hReq);
        WinHttpCloseHandle(hConnect);
        rep.error = "network_error_" + std::to_string(le);
        return rep;
    }

    DWORD status = 0, stSize = sizeof(status);
    WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &stSize, WINHTTP_NO_HEADER_INDEX);
    rep.statusCode = status;
    CaptureRateLimitHeaders(hReq);

    std::string data;
    DWORD avail = 0;
    while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
        std::vector<char> buf(avail);
        DWORD rd = 0;
        if (!WinHttpReadData(hReq, buf.data(), avail, &rd) || rd == 0) break;
        data.append(buf.data(), rd);
        if (data.size() > 32 * 1024 * 1024) break;
    }
    rep.body = std::move(data);
    rep.ok = (status >= 200 && status < 300);
    if (!rep.ok) {
        if (status == 429) rep.error = "rate_limit_exceeded";
        else if (status == 401) rep.error = "invalid_api_key";
        else rep.error = "http_" + std::to_string(status);
    }

    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConnect);
    return rep;
}

// ==================== LOCAL METADATA CACHE (PROTECTS NEXUS DAILY/HOURLY QUOTA) ====================
std::mutex g_cacheMu;
static constexpr uint64_t kMetaCacheTtlSec = 1800; // 30 minutes

bool ReadCacheEntry(const std::wstring& cacheRoot, const std::string& cacheKey, std::string& outBody) {
    if (cacheRoot.empty()) return false;
    std::lock_guard<std::mutex> lk(g_cacheMu);
    std::string raw;
    JsonValue j;
    std::string err;
    if (!ReadUtf8File(cacheRoot + L"\\nexus_meta_cache.json", raw) || !ParseJson(raw, j, err) || !j.isObject()) {
        return false;
    }
    auto* ent = j.get(cacheKey);
    if (!ent || !ent->isObject()) return false;
    uint64_t ts = ent->get("ts") ? ent->get("ts")->asUint64() : 0;
    uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    if (now > ts && (now - ts) > kMetaCacheTtlSec) return false;
    if (auto* b = ent->get("body"); b && b->isString()) {
        outBody = b->asString();
        return true;
    }
    return false;
}

void WriteCacheEntry(const std::wstring& cacheRoot, const std::string& cacheKey, const std::string& body) {
    if (cacheRoot.empty() || body.empty()) return;
    std::lock_guard<std::mutex> lk(g_cacheMu);
    EnsureDirectoriesW(cacheRoot);
    std::wstring cacheFile = cacheRoot + L"\\nexus_meta_cache.json";
    JsonValue j = JsonValue::Object{};
    std::string raw, err;
    if (ReadUtf8File(cacheFile, raw)) {
        JsonValue parsed;
        if (ParseJson(raw, parsed, err) && parsed.isObject()) j = std::move(parsed);
    }
    auto& obj = std::get<JsonValue::Object>(j.data);
    JsonValue::Object ent;
    ent["ts"]   = static_cast<uint64_t>(std::time(nullptr));
    ent["body"] = body;
    obj[cacheKey] = std::move(ent);
    WriteUtf8File(cacheFile, SerializeJson(j, 0));
}

bool RunHiddenTool(const std::wstring& cmdLine, DWORD& outExitCode) {
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> buf(cmdLine.begin(), cmdLine.end());
    buf.push_back(L'\0');
    outExitCode = 1;
    if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        return false;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &outExitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return outExitCode == 0;
}

bool MoveDirContentsUp(const std::wstring& srcSubDir, const std::wstring& dstParentDir) {
    std::wstring pat = ToLongPathW(srcSubDir + L"\\*");
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(pat.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return false;
    do {
        if (fd.cFileName[0] == L'.' &&
            (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
        std::wstring s = srcSubDir + L"\\" + fd.cFileName;
        std::wstring d = dstParentDir + L"\\" + fd.cFileName;
        MoveFileExW(ToLongPathW(s).c_str(), ToLongPathW(d).c_str(), MOVEFILE_REPLACE_EXISTING);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    RemoveDirectoryW(ToLongPathW(srcSubDir).c_str());
    return true;
}

bool LooksLikeBethesdaDataRoot(const std::wstring& dir) {
    static const wchar_t* kMarkers[] = { L"textures", L"meshes", L"scripts", L"sound", L"interface", L"materials", L"f4se", L"skse", L"mcm" };
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(ToLongPathW(dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool hit = false;
    do {
        if (fd.cFileName[0] == L'.') continue;
        std::wstring low = ToLowerW(fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            for (const wchar_t* m : kMarkers) {
                if (low == m) { hit = true; break; }
            }
        } else {
            if (low.ends_with(L".esp") || low.ends_with(L".esm") || low.ends_with(L".esl") ||
                low.ends_with(L".ba2") || low.ends_with(L".bsa")) hit = true;
        }
        if (hit) break;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return hit;
}

void NormalizeExtractedModLayout(const std::wstring& modDir, bool unwrapBethesdaDataDir) {
    if (!unwrapBethesdaDataDir) return;
    // Never flatten a FOMOD root — fomod/ModuleConfig.xml expects relative paths from the archive root!
    if (GetFileAttributesW(ToLongPathW(modDir + L"\\fomod\\ModuleConfig.xml").c_str()) != INVALID_FILE_ATTRIBUTES) {
        return;
    }
    for (int pass = 0; pass < 3; ++pass) {
        if (LooksLikeBethesdaDataRoot(modDir)) return;
        if (GetFileAttributesW(ToLongPathW(modDir + L"\\fomod\\ModuleConfig.xml").c_str()) != INVALID_FILE_ATTRIBUTES) return;

        std::vector<std::wstring> subDirs;
        uint32_t nonDocFiles = 0;
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(ToLongPathW(modDir + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            if (fd.cFileName[0] == L'.' &&
                (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
            std::wstring low = ToLowerW(fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                subDirs.push_back(fd.cFileName);
            } else {
                if (!low.ends_with(L".txt") && !low.ends_with(L".md") && low != L".stratum_meta.json") {
                    ++nonDocFiles;
                }
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);

        std::wstring dataChild;
        for (const auto& d : subDirs) {
            if (ToLowerW(d) == L"data") { dataChild = modDir + L"\\" + d; break; }
        }
        if (!dataChild.empty()) {
            MoveDirContentsUp(dataChild, modDir);
            continue;
        }
        if (subDirs.size() == 1 && nonDocFiles == 0 && ToLowerW(subDirs[0]) != L"fomod") {
            std::wstring onlyChild = modDir + L"\\" + subDirs[0];
            if (LooksLikeBethesdaDataRoot(onlyChild) ||
                GetFileAttributesW(ToLongPathW(onlyChild + L"\\Data").c_str()) != INVALID_FILE_ATTRIBUTES ||
                GetFileAttributesW(ToLongPathW(onlyChild + L"\\fomod\\ModuleConfig.xml").c_str()) != INVALID_FILE_ATTRIBUTES) {
                MoveDirContentsUp(onlyChild, modDir);
                continue;
            }
        }
        break;
    }
}

std::wstring RegReadDefaultStr(HKEY root, const std::wstring& subKey) {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(root, subKey.c_str(), 0, KEY_READ, &hk) != ERROR_SUCCESS) return {};
    wchar_t buf[1024]{};
    DWORD sz = sizeof(buf), type = 0;
    LSTATUS st = RegQueryValueExW(hk, nullptr, nullptr, &type, reinterpret_cast<LPBYTE>(buf), &sz);
    RegCloseKey(hk);
    if (st != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) return {};
    return buf;
}

bool RegWriteStr(HKEY root, const std::wstring& subKey, const wchar_t* valueName, const std::wstring& val) {
    HKEY hk = nullptr;
    if (RegCreateKeyExW(root, subKey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &hk, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    DWORD bytes = static_cast<DWORD>((val.size() + 1) * sizeof(wchar_t));
    LSTATUS st = RegSetValueExW(hk, valueName, 0, REG_SZ, reinterpret_cast<const BYTE*>(val.c_str()), bytes);
    RegCloseKey(hk);
    return st == ERROR_SUCCESS;
}

} // namespace

// ==================== URL PARSERS ====================
bool ParseNexusCollectionUrl(const std::string& input,
                             std::string& outDomain,
                             std::string& outSlug,
                             int& outRevision) {
    outDomain.clear();
    outSlug.clear();
    outRevision = 0;
    std::string s = TrimA(input);
    if (s.empty()) return false;

    size_t q = s.find_first_of("?#");
    if (q != std::string::npos) s = s.substr(0, q);
    while (!s.empty() && s.back() == '/') s.pop_back();

    size_t schemePos = s.find("://");
    if (schemePos != std::string::npos) {
        size_t slash = s.find('/', schemePos + 3);
        if (slash == std::string::npos) return false;
        s = s.substr(slash + 1);
    } else if (ToLowerA(s).find("nexusmods.com/") != std::string::npos) {
        size_t p = ToLowerA(s).find("nexusmods.com/");
        s = s.substr(p + 14);
    }

    std::vector<std::string> segs;
    std::istringstream iss(s);
    std::string part;
    while (std::getline(iss, part, '/')) {
        part = TrimA(part);
        if (!part.empty()) segs.push_back(part);
    }

    for (size_t i = 0; i < segs.size(); ++i) {
        if (ToLowerA(segs[i]) == "collections" && i >= 1 && i + 1 < segs.size()) {
            outDomain = ToLowerA(segs[i - 1]);
            outSlug   = segs[i + 1];
            if (i + 3 < segs.size() && ToLowerA(segs[i + 2]) == "revisions") {
                outRevision = std::atoi(segs[i + 3].c_str());
            }
            return !outDomain.empty() && !outSlug.empty();
        }
    }
    if (segs.size() == 2) {
        outDomain = ToLowerA(segs[0]);
        outSlug   = segs[1];
        return !outDomain.empty() && !outSlug.empty();
    }
    return false;
}

bool ParseNxmUrl(const std::string& nxmUrl, NxmLinkInfo& outInfo) {
    outInfo = NxmLinkInfo{};
    std::string s = TrimA(nxmUrl);
    if (ToLowerA(s).rfind("nxm://", 0) != 0) return false;
    s = s.substr(6);

    std::string pathPart = s;
    std::string qsPart;
    size_t q = s.find('?');
    if (q != std::string::npos) {
        pathPart = s.substr(0, q);
        qsPart   = s.substr(q + 1);
    }

    std::vector<std::string> segs;
    std::istringstream iss(pathPart);
    std::string seg;
    while (std::getline(iss, seg, '/')) {
        seg = TrimA(seg);
        if (!seg.empty()) segs.push_back(seg);
    }
    // nxm://<domain>/mods/<modId>/files/<fileId>
    if (segs.size() < 5 || ToLowerA(segs[1]) != "mods" || ToLowerA(segs[3]) != "files") return false;
    outInfo.domainName = ToLowerA(segs[0]);
    outInfo.modId      = std::strtoull(segs[2].c_str(), nullptr, 10);
    outInfo.fileId     = std::strtoull(segs[4].c_str(), nullptr, 10);

    size_t pos = 0;
    while (pos < qsPart.size()) {
        size_t amp = qsPart.find('&', pos);
        std::string pair = (amp == std::string::npos) ? qsPart.substr(pos) : qsPart.substr(pos, amp - pos);
        size_t eq = pair.find('=');
        if (eq != std::string::npos) {
            std::string k = ToLowerA(UrlDecodeA(pair.substr(0, eq)));
            std::string v = UrlDecodeA(pair.substr(eq + 1));
            if (k == "key")          outInfo.key     = v;
            else if (k == "expires") outInfo.expires = v;
            else if (k == "user_id") outInfo.userId  = std::strtoull(v.c_str(), nullptr, 10);
        }
        if (amp == std::string::npos) break;
        pos = amp + 1;
    }

    outInfo.valid = !outInfo.domainName.empty() && outInfo.modId > 0 && outInfo.fileId > 0;
    return outInfo.valid;
}

// ==================== SAFE HKCU NXM:// PROTOCOL HANDLER (ZERO WAR WITH MO2/VORTEX!) ====================
NxmHandlerStatus GetNxmHandlerStatus(const std::wstring& workspaceRoot, const std::wstring& regBaseOverride) {
    NxmHandlerStatus st;
    std::wstring baseKey = regBaseOverride.empty() ? L"Software\\Classes\\nxm" : regBaseOverride;
    std::wstring curCmd = RegReadDefaultStr(HKEY_CURRENT_USER, baseKey + L"\\shell\\open\\command");
    st.currentCommand = WideToUtf8(curCmd);
    st.registeredToStratum = (ToLowerA(st.currentCommand).find("stratumui.exe") != std::string::npos);

    std::string raw;
    JsonValue j;
    std::string err;
    if (ReadUtf8File(workspaceRoot + L"\\stratum.nxm_backup.json", raw) && ParseJson(raw, j, err) && j.isObject()) {
        if (auto* v = j.get("previousCommand")) st.previousCommand = v->asString();
    }
    return st;
}

bool SetNxmHandlerEnabled(const std::wstring& workspaceRoot,
                          const std::wstring& stratumUiExePath,
                          bool enable,
                          std::string& outError,
                          const std::wstring& regBaseOverride) {
    std::wstring baseKey = regBaseOverride.empty() ? L"Software\\Classes\\nxm" : regBaseOverride;
    std::wstring cmdKey  = baseKey + L"\\shell\\open\\command";
    std::wstring bakFile = workspaceRoot + L"\\stratum.nxm_backup.json";

    if (enable) {
        std::wstring existing = RegReadDefaultStr(HKEY_CURRENT_USER, cmdKey);
        std::string existingUtf8 = WideToUtf8(existing);
        if (!existingUtf8.empty() && ToLowerA(existingUtf8).find("stratumui.exe") == std::string::npos) {
            JsonValue::Object bak;
            bak["previousCommand"] = existingUtf8;
            bak["savedAt"]         = LocalTimestampStr();
            WriteUtf8File(bakFile, SerializeJson(bak, 2));
        }

        std::wstring targetCmd = L"\"" + stratumUiExePath + L"\" --nxm \"%1\"";
        bool ok = RegWriteStr(HKEY_CURRENT_USER, baseKey, nullptr, L"URL:STRATUM Nexus Mod Link") &&
                  RegWriteStr(HKEY_CURRENT_USER, baseKey, L"URL Protocol", L"") &&
                  RegWriteStr(HKEY_CURRENT_USER, cmdKey, nullptr, targetCmd);
        if (!ok) { outError = "registry_write_failed"; return false; }
        return true;
    } else {
        std::string raw, err;
        JsonValue j;
        std::string prevCmd;
        if (ReadUtf8File(bakFile, raw) && ParseJson(raw, j, err) && j.isObject() && j.get("previousCommand")) {
            prevCmd = j.get("previousCommand")->asString();
        }
        if (!prevCmd.empty()) {
            if (!RegWriteStr(HKEY_CURRENT_USER, cmdKey, nullptr, Utf8ToWide(prevCmd))) {
                outError = "registry_restore_failed";
                return false;
            }
        } else {
            RegDeleteTreeW(HKEY_CURRENT_USER, baseKey.c_str());
        }
        DeleteFileW(bakFile.c_str());
        return true;
    }
}

// ==================== DOMAIN MAPPING & KEYS ====================
std::string NexusDomainToEngineId(const std::string& domainName) {
    std::string d = ToLowerA(domainName);
    if (d == "fallout4")                  return "fallout4";
    if (d == "skyrimspecialedition")      return "skyrimse";
    if (d == "cyberpunk2077")             return "cyberpunk2077";
    if (d == "baldursgate3")              return "bg3";
    if (d == "starfield")                 return "starfield";
    if (d == "newvegas")                  return "falloutnv";
    if (d == "witcher3")                  return "witcher3";
    if (d == "stalker2heartofchornobyl")  return "stalker2";
    if (d == "stardewvalley")             return "stardewvalley";
    if (d == "mountandblade2bannerlord")  return "bannerlord";
    if (d == "oblivionremastered")        return "oblivionremastered";
    if (d == "hogwartslegacy")            return "hogwartslegacy";
    if (d == "kingdomcomedeliverance2")   return "kcd2";
    if (d == "eldenring")                 return "eldenring";
    return d;
}

std::string EngineIdToNexusDomain(const std::string& engineId) {
    std::string e = ToLowerA(engineId);
    if (e == "fallout4")           return "fallout4";
    if (e == "skyrimse")           return "skyrimspecialedition";
    if (e == "cyberpunk2077")      return "cyberpunk2077";
    if (e == "bg3")                return "baldursgate3";
    if (e == "starfield")          return "starfield";
    if (e == "falloutnv")          return "newvegas";
    if (e == "witcher3")           return "witcher3";
    if (e == "stalker2")           return "stalker2heartofchornobyl";
    if (e == "stardewvalley")      return "stardewvalley";
    if (e == "bannerlord")         return "mountandblade2bannerlord";
    if (e == "oblivionremastered") return "oblivionremastered";
    if (e == "hogwartslegacy")     return "hogwartslegacy";
    if (e == "kcd2")               return "kingdomcomedeliverance2";
    if (e == "eldenring")          return "eldenring";
    return e;
}

std::string ResolveOAuthBaseUrl(const std::string& customOAuthHost) {
    if (!customOAuthHost.empty()) {
        std::string h = TrimA(customOAuthHost);
        while (!h.empty() && h.back() == '/') h.pop_back();
        return h;
    }
    return "https://users.nexusmods.com";
}

std::string Base64UrlEncode(const uint8_t* data, size_t len) {
    static constexpr char kTab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < len) v |= static_cast<uint32_t>(data[i + 1]) << 8;
        if (i + 2 < len) v |= static_cast<uint32_t>(data[i + 2]);
        out.push_back(kTab[(v >> 18) & 0x3F]);
        out.push_back(kTab[(v >> 12) & 0x3F]);
        if (i + 1 < len) out.push_back(kTab[(v >> 6) & 0x3F]);
        if (i + 2 < len) out.push_back(kTab[v & 0x3F]);
    }
    return out;
}

bool Base64UrlDecode(const std::string& in, std::string& out) {
    out.clear();
    auto valOf = [](unsigned char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '-' || c == '+') return 62;
        if (c == '_' || c == '/') return 63;
        return -1;
    };
    uint32_t buf = 0;
    int bits = 0;
    for (unsigned char c : in) {
        if (c == '=' || c == ' ' || c == '\r' || c == '\n') continue;
        int v = valOf(c);
        if (v < 0) return false;
        buf = (buf << 6) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((buf >> bits) & 0xFF));
        }
    }
    return !out.empty();
}

std::string RandomHexBytes(size_t numBytes) {
    std::vector<uint8_t> raw(numBytes, 0);
    if (BCryptGenRandom(nullptr, raw.data(), static_cast<ULONG>(raw.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        // Deterministic fallback impossible unless CNG broken, mix tick + counter
        uint64_t seed = static_cast<uint64_t>(GetTickCount64()) ^ reinterpret_cast<uintptr_t>(raw.data());
        for (size_t i = 0; i < numBytes; ++i) {
            seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
            raw[i] = static_cast<uint8_t>((seed >> 32) & 0xFFu);
        }
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(numBytes * 2);
    for (uint8_t b : raw) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0x0F]);
    }
    return out;
}

std::string GeneratePkceVerifier() {
    // 32 random bytes -> 64 hex chars (RFC 7636 requires 43..128 unreserved chars)
    return RandomHexBytes(32);
}

std::string ComputePkceChallengeS256(const std::string& codeVerifier) {
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    uint8_t digest[32]{};
    bool ok = false;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0) {
        if (BCryptCreateHash(hAlg, &hHash, nullptr, 0, nullptr, 0, 0) == 0) {
            if (BCryptHashData(hHash,
                               reinterpret_cast<PUCHAR>(const_cast<char*>(codeVerifier.data())),
                               static_cast<ULONG>(codeVerifier.size()), 0) == 0 &&
                BCryptFinishHash(hHash, digest, 32, 0) == 0) {
                ok = true;
            }
            BCryptDestroyHash(hHash);
        }
        BCryptCloseAlgorithmProvider(hAlg, 0);
    }
    return ok ? Base64UrlEncode(digest, 32) : "";
}

std::string GenerateOAuthState() {
    return RandomHexBytes(16);
}

bool DecodeNexusJwtUserClaims(const std::string& jwt,
                              uint64_t& outUserId,
                              std::string& outUsername,
                              bool& outIsPremium,
                              bool& outIsSupporter) {
    outUserId = 0;
    outUsername.clear();
    outIsPremium = false;
    outIsSupporter = false;

    size_t d1 = jwt.find('.');
    if (d1 == std::string::npos) return false;
    size_t d2 = jwt.find('.', d1 + 1);
    if (d2 == std::string::npos || d2 <= d1 + 1) return false;

    std::string payloadJson;
    if (!Base64UrlDecode(jwt.substr(d1 + 1, d2 - d1 - 1), payloadJson)) return false;

    JsonValue j;
    std::string err;
    if (!ParseJson(payloadJson, j, err) || !j.isObject()) return false;

    const JsonValue* userObj = j.get("user");
    if (userObj && userObj->isObject()) {
        if (auto* id = userObj->get("id")) outUserId = id->asUint64();
        if (auto* un = userObj->get("username")) outUsername = un->asString();
        if (auto* roles = userObj->get("membership_roles"); roles && roles->isArray()) {
            for (const auto& r : roles->asArray()) {
                std::string rl = ToLowerA(r.asString());
                if (rl == "premium" || rl == "lifetimepremium") outIsPremium = true;
                if (rl == "supporter") outIsSupporter = true;
            }
        }
    } else {
        if (auto* sub = j.get("sub")) {
            if (sub->isString()) outUserId = std::strtoull(sub->asString().c_str(), nullptr, 10);
            else outUserId = sub->asUint64();
        }
        if (auto* nm = j.get("name")) outUsername = nm->asString();
        if (auto* roles = j.get("membership_roles"); roles && roles->isArray()) {
            for (const auto& r : roles->asArray()) {
                std::string rl = ToLowerA(r.asString());
                if (rl == "premium" || rl == "lifetimepremium") outIsPremium = true;
                if (rl == "supporter") outIsSupporter = true;
            }
        }
    }
    return !outUsername.empty() || outUserId > 0;
}

std::string BuildNexusOAuthAuthorizeUrl(const std::string& clientId,
                                        const std::string& redirectUri,
                                        const std::string& state,
                                        const std::string& codeChallenge,
                                        const std::string& scope,
                                        const std::string& customOAuthHost) {
    std::string cid = TrimA(clientId).empty() ? std::string(kDefaultNexusOAuthClientId) : TrimA(clientId);
    std::ostringstream oss;
    oss << ResolveOAuthBaseUrl(customOAuthHost) << "/oauth/authorize"
        << "?client_id=" << UrlEncodeParamA(cid)
        << "&response_type=code"
        << "&scope=" << UrlEncodeParamA(scope)
        << "&redirect_uri=" << UrlEncodeParamA(redirectUri)
        << "&state=" << UrlEncodeParamA(state)
        << "&code_challenge_method=S256"
        << "&code_challenge=" << UrlEncodeParamA(codeChallenge);
    return oss.str();
}

bool ParseOAuthTokenResponse(const std::string& body,
                             const std::string& clientId,
                             const std::string& fallbackRefresh,
                             NexusOAuthTokens& outTokens,
                             std::string& outError) {
    JsonValue j;
    std::string err;
    if (!ParseJson(body, j, err) || !j.isObject()) {
        outError = "bad_oauth_token_json";
        return false;
    }
    std::string at = j.get("access_token") ? TrimA(j.get("access_token")->asString()) : "";
    if (at.empty()) {
        outError = j.get("error") ? j.get("error")->asString() : "missing_access_token";
        return false;
    }
    std::string rt = j.get("refresh_token") ? TrimA(j.get("refresh_token")->asString()) : "";
    if (rt.empty()) rt = fallbackRefresh;
    uint64_t expIn = j.get("expires_in") ? j.get("expires_in")->asUint64(21600) : 21600;
    if (expIn == 0) expIn = 21600;

    outTokens = NexusOAuthTokens{};
    outTokens.valid        = true;
    outTokens.clientId     = clientId;
    outTokens.accessToken  = at;
    outTokens.refreshToken = rt;
    outTokens.expiresAt    = static_cast<uint64_t>(std::time(nullptr)) + expIn;
    DecodeNexusJwtUserClaims(at, outTokens.userId, outTokens.username, outTokens.isPremium, outTokens.isSupporter);
    return true;
}

bool ExchangeNexusOAuthCode(const std::string& clientId,
                            const std::string& redirectUri,
                            const std::string& code,
                            const std::string& codeVerifier,
                            NexusOAuthTokens& outTokens,
                            std::string& outError,
                            const std::string& customOAuthHost) {
    outTokens = NexusOAuthTokens{};
    std::string cid = TrimA(clientId).empty() ? std::string(kDefaultNexusOAuthClientId) : TrimA(clientId);
    std::string form = "grant_type=authorization_code"
                       "&redirect_uri=" + UrlEncodeParamA(redirectUri) +
                       "&client_id=" + UrlEncodeParamA(cid) +
                       "&code=" + UrlEncodeParamA(code) +
                       "&code_verifier=" + UrlEncodeParamA(codeVerifier);
    std::string url = ResolveOAuthBaseUrl(customOAuthHost) + "/oauth/token";
    auto rep = WinHttpJsonRequest("POST", url, "", form, "Content-Type: application/x-www-form-urlencoded");
    if (!rep.ok) {
        outError = rep.error.empty() ? ("http_" + std::to_string(rep.statusCode)) : rep.error;
        if (!rep.body.empty()) {
            JsonValue ej; std::string perr;
            if (ParseJson(rep.body, ej, perr) && ej.isObject() && ej.get("error")) {
                outError = ej.get("error")->asString();
            }
        }
        return false;
    }
    return ParseOAuthTokenResponse(rep.body, cid, "", outTokens, outError);
}

bool RefreshNexusOAuthToken(const std::string& clientId,
                            const std::string& refreshToken,
                            NexusOAuthTokens& outTokens,
                            std::string& outError,
                            const std::string& customOAuthHost) {
    outTokens = NexusOAuthTokens{};
    if (TrimA(refreshToken).empty()) { outError = "missing_refresh_token"; return false; }
    std::string cid = TrimA(clientId).empty() ? std::string(kDefaultNexusOAuthClientId) : TrimA(clientId);
    std::string form = "grant_type=refresh_token"
                       "&client_id=" + UrlEncodeParamA(cid) +
                       "&refresh_token=" + UrlEncodeParamA(TrimA(refreshToken));
    std::string url = ResolveOAuthBaseUrl(customOAuthHost) + "/oauth/token";
    auto rep = WinHttpJsonRequest("POST", url, "", form, "Content-Type: application/x-www-form-urlencoded");
    if (!rep.ok) {
        outError = (rep.statusCode >= 400 && rep.statusCode < 500) ? "oauth_revoked" : rep.error;
        return false;
    }
    return ParseOAuthTokenResponse(rep.body, cid, TrimA(refreshToken), outTokens, outError);
}

bool SaveNexusOAuthTokens(const std::wstring& workspaceRoot, const NexusOAuthTokens& tokens) {
    JsonValue::Object o;
    // Preserve any existing legacy apiKey cleanly in case user switches modes, while marking authMode="oauth"
    std::string raw, err;
    JsonValue prev;
    if (ReadUtf8File(workspaceRoot + L"\\stratum.nexus.json", raw) && ParseJson(raw, prev, err) && prev.isObject()) {
        if (auto* ak = prev.get("apiKey"); ak && !TrimA(ak->asString()).empty()) {
            o["apiKey"] = TrimA(ak->asString());
        }
    }
    o["authMode"]          = std::string("oauth");
    o["oauthClientId"]     = tokens.clientId.empty() ? std::string(kDefaultNexusOAuthClientId) : tokens.clientId;
    o["oauthAccessToken"]  = tokens.accessToken;
    o["oauthRefreshToken"] = tokens.refreshToken;
    o["oauthExpiresAt"]    = tokens.expiresAt;
    o["oauthUserId"]       = tokens.userId;
    o["oauthUsername"]     = tokens.username;
    o["oauthIsPremium"]    = tokens.isPremium;
    o["oauthIsSupporter"]  = tokens.isSupporter;
    return WriteUtf8File(workspaceRoot + L"\\stratum.nexus.json", SerializeJson(o, 2));
}

NexusOAuthTokens LoadNexusOAuthTokens(const std::wstring& workspaceRoot) {
    NexusOAuthTokens t;
    std::string raw, err;
    JsonValue j;
    if (!ReadUtf8File(workspaceRoot + L"\\stratum.nexus.json", raw) || !ParseJson(raw, j, err) || !j.isObject()) {
        return t;
    }
    std::string at = j.get("oauthAccessToken") ? TrimA(j.get("oauthAccessToken")->asString()) : "";
    if (at.empty()) return t;
    t.valid        = true;
    t.clientId     = j.get("oauthClientId")     ? TrimA(j.get("oauthClientId")->asString())     : std::string(kDefaultNexusOAuthClientId);
    t.accessToken  = at;
    t.refreshToken = j.get("oauthRefreshToken") ? TrimA(j.get("oauthRefreshToken")->asString()) : "";
    t.expiresAt    = j.get("oauthExpiresAt")    ? j.get("oauthExpiresAt")->asUint64()           : 0;
    t.userId       = j.get("oauthUserId")       ? j.get("oauthUserId")->asUint64()              : 0;
    t.username     = j.get("oauthUsername")     ? j.get("oauthUsername")->asString()            : "";
    t.isPremium    = j.get("oauthIsPremium")    && j.get("oauthIsPremium")->asBool();
    t.isSupporter  = j.get("oauthIsSupporter")  && j.get("oauthIsSupporter")->asBool();
    if (t.username.empty()) {
        DecodeNexusJwtUserClaims(t.accessToken, t.userId, t.username, t.isPremium, t.isSupporter);
    }
    return t;
}

bool ClearNexusOAuthTokens(const std::wstring& workspaceRoot) {
    return DeleteFileW((workspaceRoot + L"\\stratum.nexus.json").c_str()) != FALSE;
}

bool SaveNexusApiKey(const std::wstring& workspaceRoot, const std::string& apiKey) {
    JsonValue::Object o;
    o["authMode"] = std::string("apikey");
    o["apiKey"]   = TrimA(apiKey);
    return WriteUtf8File(workspaceRoot + L"\\stratum.nexus.json", SerializeJson(o, 2));
}

std::string GetNexusAuthMode(const std::wstring& workspaceRoot) {
    std::string raw, err;
    JsonValue j;
    if (!ReadUtf8File(workspaceRoot + L"\\stratum.nexus.json", raw) || !ParseJson(raw, j, err) || !j.isObject()) {
        return "none";
    }
    std::string mode = j.get("authMode") ? ToLowerA(TrimA(j.get("authMode")->asString())) : "";
    std::string at   = j.get("oauthAccessToken") ? TrimA(j.get("oauthAccessToken")->asString()) : "";
    std::string ak   = j.get("apiKey") ? TrimA(j.get("apiKey")->asString()) : "";
    if (mode == "oauth" && !at.empty()) return "oauth";
    if (!ak.empty()) return "apikey";
    if (!at.empty()) return "oauth";
    return "none";
}

std::string LoadNexusApiKey(const std::wstring& workspaceRoot, const std::string& customOAuthHost) {
    std::string raw;
    JsonValue j;
    std::string err;
    if (!ReadUtf8File(workspaceRoot + L"\\stratum.nexus.json", raw) || !ParseJson(raw, j, err) || !j.isObject()) {
        return {};
    }
    std::string mode = j.get("authMode") ? ToLowerA(TrimA(j.get("authMode")->asString())) : "";
    std::string at   = j.get("oauthAccessToken") ? TrimA(j.get("oauthAccessToken")->asString()) : "";
    if (mode == "oauth" && !at.empty()) {
        uint64_t expAt = j.get("oauthExpiresAt") ? j.get("oauthExpiresAt")->asUint64() : 0;
        uint64_t now   = static_cast<uint64_t>(std::time(nullptr));
        if (expAt > 0 && now + 60 >= expAt) {
            std::string rt  = j.get("oauthRefreshToken") ? TrimA(j.get("oauthRefreshToken")->asString()) : "";
            std::string cid = j.get("oauthClientId") ? TrimA(j.get("oauthClientId")->asString()) : std::string(kDefaultNexusOAuthClientId);
            if (!rt.empty()) {
                NexusOAuthTokens refreshed;
                std::string rErr;
                if (RefreshNexusOAuthToken(cid, rt, refreshed, rErr, customOAuthHost)) {
                    SaveNexusOAuthTokens(workspaceRoot, refreshed);
                    return "Bearer " + refreshed.accessToken;
                }
                if (rErr == "oauth_revoked") {
                    // User revoked access on Nexus Mods -> treat as logged out!
                    ClearNexusOAuthTokens(workspaceRoot);
                    return {};
                }
            }
        }
        return "Bearer " + at;
    }
    return j.get("apiKey") ? TrimA(j.get("apiKey")->asString()) : "";
}

std::string MaskApiKey(const std::string& apiKey) {
    if (apiKey.empty()) return "";
    if (apiKey.rfind("Bearer ", 0) == 0 || apiKey.rfind("bearer ", 0) == 0) {
        std::string tok = TrimA(apiKey.substr(7));
        if (tok.size() <= 6) return "OAuth2 ••••••";
        return "OAuth2 ••••" + tok.substr(tok.size() - 4);
    }
    if (apiKey.size() <= 6) return "••••••";
    return "••••••••-" + apiKey.substr(apiKey.size() - 4);
}

NexusRateLimits GetLastRateLimits() {
    std::lock_guard<std::mutex> lk(g_rlMu);
    return g_lastRl;
}

// ==================== NEXUS API CALLS ====================
NexusUserInfo ValidateNexusApiKey(const std::string& apiKey, const std::string& customApiHost) {
    NexusUserInfo u;
    std::string key = TrimA(apiKey);
    if (key.empty()) { u.error = "empty_api_key"; return u; }

    std::string url = ResolveApiBaseUrl(customApiHost) + "/v1/users/validate.json";
    auto rep = WinHttpJsonRequest("GET", url, key);
    u.rateLimits = GetLastRateLimits();
    if (!rep.ok) {
        u.error = rep.error;
        return u;
    }
    JsonValue j;
    std::string err;
    if (!ParseJson(rep.body, j, err) || !j.isObject()) {
        u.error = "bad_response_json";
        return u;
    }
    u.valid       = true;
    u.userId      = j.get("user_id")      ? j.get("user_id")->asUint64()      : 0;
    u.name        = j.get("name")         ? j.get("name")->asString()         : "";
    u.isPremium   = j.get("is_premium")   && j.get("is_premium")->asBool();
    u.isSupporter = j.get("is_supporter") && j.get("is_supporter")->asBool();
    u.profileUrl  = j.get("profile_url")  ? j.get("profile_url")->asString()  : "";
    return u;
}

NexusCollectionInfo FetchNexusCollection(const std::string& apiKey,
                                         const std::string& domainName,
                                         const std::string& slug,
                                         int revision,
                                         const std::string& customApiHost,
                                         const std::wstring& cacheRoot,
                                         bool bypassCache) {
    NexusCollectionInfo out;
    out.domainName = ToLowerA(domainName);
    out.slug       = slug;
    out.engineId   = NexusDomainToEngineId(out.domainName);

    std::string cacheKey = "col:" + out.domainName + ":" + slug + ":" + std::to_string(revision);
    std::string rawResp;
    if (!bypassCache && ReadCacheEntry(cacheRoot, cacheKey, rawResp)) {
        out.fromCache = true;
    } else {
        static const char* kQuery =
            "query GetCollectionRevision($slug: String!, $revision: Int, $domainName: String, $viewAdultContent: Boolean) {"
            "  collectionRevision(slug: $slug, revision: $revision, domainName: $domainName, viewAdultContent: $viewAdultContent) {"
            "    revisionNumber fileSize downloadLink"
            "    collection { name summary user { name } tileImage { url } }"
            "    externalResources { name resourceType resourceUrl instructions }"
            "    modFiles {"
            "      optional fileId"
            "      file { fileId name uri size version mod { modId name game { domainName } } }"
            "    }"
            "  }"
            "}";

        JsonValue::Object vars;
        vars["slug"]             = slug;
        vars["domainName"]       = out.domainName;
        vars["viewAdultContent"] = true;
        if (revision > 0) vars["revision"] = revision;

        JsonValue::Object payload;
        payload["query"]     = std::string(kQuery);
        payload["variables"] = std::move(vars);

        std::string url = ResolveApiBaseUrl(customApiHost) + "/v2/graphql";
        auto rep = WinHttpJsonRequest("POST", url, TrimA(apiKey), SerializeJson(payload, 0));
        if (!rep.ok) {
            out.error = rep.error;
            return out;
        }
        rawResp = std::move(rep.body);
        WriteCacheEntry(cacheRoot, cacheKey, rawResp);
    }

    JsonValue j;
    std::string err;
    if (!ParseJson(rawResp, j, err) || !j.isObject()) {
        out.error = "bad_graphql_json";
        return out;
    }
    auto* dataObj = j.get("data");
    auto* revObj  = dataObj ? dataObj->get("collectionRevision") : nullptr;
    if (!revObj || !revObj->isObject()) {
        out.error = "collection_not_found";
        return out;
    }

    out.revisionNumber = static_cast<int>(revObj->get("revisionNumber") ? revObj->get("revisionNumber")->asUint64() : 1);
    if (auto* dl = revObj->get("downloadLink"); dl && dl->isString()) {
        out.downloadLink = dl->asString();
    }
    if (auto* col = revObj->get("collection"); col && col->isObject()) {
        if (auto* v = col->get("name"))    out.name    = v->asString();
        if (auto* v = col->get("summary")) out.summary = v->asString();
        if (auto* usr = col->get("user"); usr && usr->isObject()) {
            if (auto* v = usr->get("name")) out.author = v->asString();
        }
        if (auto* img = col->get("tileImage"); img && img->isObject()) {
            if (auto* v = img->get("url")) out.tileImageUrl = v->asString();
        }
    }
    if (out.name.empty()) out.name = slug;

    if (auto* extArr = revObj->get("externalResources"); extArr && extArr->isArray()) {
        for (const auto& item : extArr->asArray()) {
            if (!item.isObject()) continue;
            NexusExternalResource er;
            if (auto* v = item.get("name"); v && v->isString()) er.name = v->asString();
            if (auto* v = item.get("resourceType"); v && v->isString()) er.resourceType = ToLowerA(v->asString());
            if (auto* v = item.get("resourceUrl"); v && v->isString()) er.resourceUrl = v->asString();
            if (auto* v = item.get("instructions"); v && v->isString()) er.instructions = v->asString();
            if (!er.name.empty() || !er.resourceUrl.empty()) {
                out.externalResources.push_back(std::move(er));
            }
        }
    }

    if (auto* mf = revObj->get("modFiles"); mf && mf->isArray()) {
        for (const auto& item : mf->asArray()) {
            if (!item.isObject()) continue;
            auto* f = item.get("file");
            if (!f || !f->isObject()) continue;
            NexusCollectionMod m;
            m.optional   = item.get("optional") && item.get("optional")->asBool();
            m.fileId     = f->get("fileId") ? f->get("fileId")->asUint64() : 0;
            if (m.fileId == 0 && item.get("fileId")) m.fileId = item.get("fileId")->asUint64();
            m.fileName   = f->get("uri") ? f->get("uri")->asString() : "";
            if (m.fileName.empty() && f->get("name")) m.fileName = f->get("name")->asString();
            m.version    = f->get("version") ? f->get("version")->asString() : "";
            uint64_t rawSz = f->get("size") ? f->get("size")->asUint64() : 0;
            m.sizeBytes  = rawSz * 1024ULL;
            m.domainName = out.domainName;
            if (auto* modObj = f->get("mod"); modObj && modObj->isObject()) {
                m.modId   = modObj->get("modId") ? modObj->get("modId")->asUint64() : 0;
                m.modName = modObj->get("name")  ? modObj->get("name")->asString()  : "";
                if (auto* gm = modObj->get("game"); gm && gm->isObject()) {
                    if (auto* dn = gm->get("domainName"); dn && !dn->asString().empty()) {
                        m.domainName = ToLowerA(dn->asString());
                    }
                }
            }
            if (m.modName.empty()) m.modName = m.fileName;
            if (m.modId > 0 && m.fileId > 0) {
                out.totalSizeBytes += m.sizeBytes;
                out.mods.push_back(std::move(m));
            }
        }
    }
    out.ok = true;
    return out;
}

bool ResolveNexusDownloadUrl(const std::string& apiKey,
                             const std::string& domainName,
                             uint64_t modId,
                             uint64_t fileId,
                             std::string& outDownloadUrl,
                             std::string& outError,
                             const std::string& customApiHost,
                             const std::string& nxmKey,
                             const std::string& nxmExpires,
                             uint32_t* outHttpStatus) {
    outDownloadUrl.clear();
    if (outHttpStatus) *outHttpStatus = 0;

    std::string url = ResolveApiBaseUrl(customApiHost) + "/v1/games/" + ToLowerA(domainName) +
                      "/mods/" + std::to_string(modId) + "/files/" + std::to_string(fileId) + "/download_link.json";
    // Free-user Nexus ToS flow: pass key & expires from manual nxm:// browser click!
    if (!nxmKey.empty() && !nxmExpires.empty()) {
        url += "?key=" + UrlEncodeParamA(nxmKey) + "&expires=" + UrlEncodeParamA(nxmExpires);
    }

    auto rep = WinHttpJsonRequest("GET", url, TrimA(apiKey));
    if (outHttpStatus) *outHttpStatus = rep.statusCode;
    if (!rep.ok) {
        if (rep.statusCode == 403) {
            std::string bodyLow = ToLowerA(TrimA(rep.body));
            if (bodyLow.find("premium") != std::string::npos ||
                bodyLow.find("free user") != std::string::npos ||
                bodyLow.find("nxm://") != std::string::npos) {
                outError = "nexus_premium_required";
            } else if (bodyLow.empty() ||
                       bodyLow.find("deleted") != std::string::npos ||
                       bodyLow.find("removed") != std::string::npos ||
                       bodyLow.find("wastebin") != std::string::npos ||
                       bodyLow.find("hidden") != std::string::npos ||
                       bodyLow.find("archived") != std::string::npos ||
                       bodyLow.find("not published") != std::string::npos ||
                       bodyLow.find("unavailable") != std::string::npos) {
                outError = "mod_unavailable_403";
            } else {
                outError = "nexus_premium_required";
            }
        }
        else if (rep.statusCode == 401) outError = "invalid_api_key";
        else if (rep.statusCode == 429) outError = "rate_limit_exceeded";
        else                            outError = rep.error;
        return false;
    }
    JsonValue j;
    std::string err;
    if (!ParseJson(rep.body, j, err) || !j.isArray() || j.asArray().empty()) {
        outError = "no_download_mirrors";
        return false;
    }
    for (const auto& m : j.asArray()) {
        if (m.isObject() && m.get("URI") && !m.get("URI")->asString().empty()) {
            outDownloadUrl = m.get("URI")->asString();
            return true;
        }
    }
    outError = "empty_mirror_uri";
    return false;
}

bool FetchNexusModInfoCached(const std::string& apiKey,
                             const std::string& domainName,
                             uint64_t modId,
                             const std::wstring& cacheRoot,
                             std::string& outModName,
                             std::string& outLatestVersion,
                             bool& outFromCache,
                             std::string& outError,
                             const std::string& customApiHost) {
    outFromCache = false;
    std::string dom = ToLowerA(domainName);
    std::string cKey = "mod:" + dom + ":" + std::to_string(modId);
    std::string rawResp;
    if (ReadCacheEntry(cacheRoot, cKey, rawResp)) {
        outFromCache = true;
    } else {
        std::string url = ResolveApiBaseUrl(customApiHost) + "/v1/games/" + dom + "/mods/" + std::to_string(modId) + ".json";
        auto rep = WinHttpJsonRequest("GET", url, TrimA(apiKey));
        if (!rep.ok) {
            outError = rep.error;
            return false;
        }
        rawResp = std::move(rep.body);
        WriteCacheEntry(cacheRoot, cKey, rawResp);
    }

    JsonValue j;
    std::string err;
    if (!ParseJson(rawResp, j, err) || !j.isObject()) {
        outError = "bad_mod_json";
        return false;
    }
    outModName       = j.get("name")    ? j.get("name")->asString()    : "";
    outLatestVersion = j.get("version") ? j.get("version")->asString() : "";
    return true;
}

bool WriteModNexusMeta(const std::wstring& modDir,
                       const std::string& domainName,
                       uint64_t modId,
                       uint64_t fileId,
                       const std::string& modName,
                       const std::string& version,
                       const std::string& archiveSha256) {
    JsonValue::Object o;
    o["source"]        = "nexus";
    o["domainName"]    = ToLowerA(domainName);
    o["modId"]         = modId;
    o["fileId"]        = fileId;
    o["modName"]       = modName;
    o["version"]       = version;
    o["archiveSha256"] = archiveSha256;
    o["installedAt"]   = LocalTimestampStr();
    return WriteUtf8File(modDir + L"\\.stratum_meta.json", SerializeJson(o, 2));
}

bool ReadModNexusMeta(const std::wstring& modDir,
                      std::string& outDomainName,
                      uint64_t& outModId,
                      uint64_t& outFileId,
                      std::string& outModName,
                      std::string& outVersion) {
    std::string raw, err;
    JsonValue j;
    if (!ReadUtf8File(modDir + L"\\.stratum_meta.json", raw) || !ParseJson(raw, j, err) || !j.isObject()) {
        return false;
    }
    outDomainName = j.get("domainName") ? j.get("domainName")->asString() : "";
    outModId      = j.get("modId")      ? j.get("modId")->asUint64()      : 0;
    outFileId     = j.get("fileId")     ? j.get("fileId")->asUint64()     : 0;
    outModName    = j.get("modName")    ? j.get("modName")->asString()    : "";
    outVersion    = j.get("version")    ? j.get("version")->asString()    : "";
    return !outDomainName.empty() && outModId > 0;
}

bool DownloadUrlToFile(const std::string& url,
                       const std::wstring& destPath,
                       const std::atomic<bool>& cancelFlag,
                       std::function<void(uint64_t downloaded, uint64_t total, double speedMBs)> onProgress,
                       std::string& outError) {
    auto u = SplitUrl(url);
    if (!u.ok) { outError = "invalid_download_url"; return false; }

    EnsureDirectoriesW(ParentDirW(destPath));
    std::wstring tmpPath = destPath + L".part";

    HINTERNET hSession = GetSharedWinHttpSession(true);
    if (!hSession) { outError = "winhttp_open_failed"; return false; }

    HINTERNET hConnect = WinHttpConnect(hSession, u.host.c_str(), u.port, 0);
    if (!hConnect) { outError = "winhttp_connect_failed"; return false; }

    DWORD flags = u.isHttps ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hReq = WinHttpOpenRequest(hConnect, L"GET", u.pathAndQuery.c_str(),
                                        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hReq) {
        WinHttpCloseHandle(hConnect);
        outError = "winhttp_req_failed";
        return false;
    }

    DWORD redir = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(hReq, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof(redir));

    if (!WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(hReq, nullptr)) {
        outError = "download_send_failed_" + std::to_string(GetLastError());
        WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConnect);
        return false;
    }

    DWORD status = 0, stLen = sizeof(status);
    WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &stLen, WINHTTP_NO_HEADER_INDEX);
    if (status < 200 || status >= 300) {
        outError = "download_http_" + std::to_string(status);
        WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConnect);
        return false;
    }

    uint64_t totalBytes = 0;
    wchar_t clBuf[64]{};
    DWORD clLen = sizeof(clBuf);
    if (WinHttpQueryHeaders(hReq, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, clBuf, &clLen, WINHTTP_NO_HEADER_INDEX)) {
        totalBytes = _wcstoui64(clBuf, nullptr, 10);
    }

    HANDLE hFile = CreateFileW(ToLongPathW(tmpPath).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        outError = "cannot_create_file";
        WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConnect);
        return false;
    }

    std::vector<uint8_t> buf(256 * 1024);
    uint64_t doneBytes = 0;
    auto t0 = std::chrono::steady_clock::now();
    bool ok = true;

    while (true) {
        if (cancelFlag.load()) { ok = false; outError = "cancelled"; break; }
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hReq, &avail)) { ok = false; outError = "read_avail_error"; break; }
        if (avail == 0) break;
        DWORD toRead = static_cast<DWORD>(std::min<size_t>(avail, buf.size()));
        DWORD rd = 0;
        if (!WinHttpReadData(hReq, buf.data(), toRead, &rd)) { ok = false; outError = "read_data_error"; break; }
        if (rd == 0) break;
        DWORD wr = 0;
        if (!WriteFile(hFile, buf.data(), rd, &wr, nullptr) || wr != rd) {
            ok = false; outError = "disk_write_error"; break;
        }
        doneBytes += wr;
        if (onProgress) {
            double sec = std::max(0.05, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
            onProgress(doneBytes, totalBytes, (static_cast<double>(doneBytes) / (1024.0 * 1024.0)) / sec);
        }
    }

    CloseHandle(hFile);
    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConnect);

    if (!ok) {
        DeleteFileW(ToLongPathW(tmpPath).c_str());
        return false;
    }
    if (!MoveFileExW(ToLongPathW(tmpPath).c_str(), ToLongPathW(destPath).c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(ToLongPathW(tmpPath).c_str());
        outError = "rename_part_failed";
        return false;
    }
    return true;
}

bool ExtractModArchive(const std::wstring& archivePath,
                       const std::wstring& destModDir,
                       bool unwrapBethesdaDataDir,
                       std::string& outError) {
    if (!EnsureDirectoriesW(destModDir)) {
        outError = "mkdir_dest_failed";
        return false;
    }

    std::wstring sevenZip;
    std::vector<std::wstring> szCands;
    wchar_t modPath[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, modPath, MAX_PATH) > 0) {
        std::wstring exeDir = ParentDirW(modPath);
        if (!exeDir.empty()) {
            szCands.push_back(exeDir + L"\\7z.exe");
            szCands.push_back(exeDir + L"\\7za.exe");
            szCands.push_back(exeDir + L"\\tools\\7z.exe");
            std::wstring parDir = ParentDirW(exeDir);
            if (!parDir.empty() && parDir != exeDir) {
                szCands.push_back(parDir + L"\\tools\\7z.exe");
                szCands.push_back(parDir + L"\\tools\\7za.exe");
            }
        }
    }
    szCands.push_back(L"C:\\Program Files\\7-Zip\\7z.exe");
    szCands.push_back(L"C:\\Program Files (x86)\\7-Zip\\7z.exe");
    for (const auto& c : szCands) {
        if (GetFileAttributesW(c.c_str()) != INVALID_FILE_ATTRIBUTES) { sevenZip = c; break; }
    }

    DWORD exitCode = 1;
    bool extracted = false;
    if (!sevenZip.empty()) {
        std::wstring cmd = L"\"" + sevenZip + L"\" x -y -o\"" + destModDir + L"\" \"" + archivePath + L"\"";
        extracted = RunHiddenTool(cmd, exitCode);
    }

    if (!extracted) {
        wchar_t sysDir[MAX_PATH]{};
        GetSystemDirectoryW(sysDir, MAX_PATH);
        std::wstring tarExe = std::wstring(sysDir) + L"\\tar.exe";
        std::wstring cmd = L"\"" + tarExe + L"\" -xf \"" + archivePath + L"\" -C \"" + destModDir + L"\"";
        extracted = RunHiddenTool(cmd, exitCode);
    }

    if (!extracted) {
        outError = "extract_failed_code_" + std::to_string(exitCode);
        return false;
    }

    NormalizeExtractedModLayout(destModDir, unwrapBethesdaDataDir);
    return true;
}

bool DownloadCollectionManifestArchive(const std::string& apiKey,
                                       const std::string& downloadLink,
                                       const std::wstring& outManifestDir,
                                       std::string& outError,
                                       const std::string& customApiHost,
                                       const std::atomic<bool>* cancelFlag,
                                       std::function<void(uint64_t downloaded, uint64_t total, double speedMBs)> onProgress) {
    std::string link = TrimA(downloadLink);
    if (link.empty()) {
        outError = "empty_download_link";
        return false;
    }
    std::string fullUrl = (link.rfind("http://", 0) == 0 || link.rfind("https://", 0) == 0)
        ? link
        : (ResolveApiBaseUrl(customApiHost) + (link.front() == '/' ? link : ("/" + link)));

    auto rep = WinHttpJsonRequest("GET", fullUrl, TrimA(apiKey));
    if (!rep.ok) {
        outError = rep.error;
        return false;
    }

    std::string cdnUrl;
    JsonValue j;
    std::string err;
    if (ParseJson(rep.body, j, err) && j.isObject()) {
        if (auto* arr = j.get("download_links"); arr && arr->isArray() && !arr->asArray().empty()) {
            const auto& first = arr->asArray()[0];
            if (first.isObject()) {
                if (auto* u = first.get("URI"); u && u->isString()) cdnUrl = u->asString();
                else if (auto* u2 = first.get("uri"); u2 && u2->isString()) cdnUrl = u2->asString();
            }
        }
    }
    if (cdnUrl.empty()) {
        outError = "no_manifest_cdn_uri";
        return false;
    }

    EnsureDirectoriesW(outManifestDir);
    std::wstring archivePath = outManifestDir + L"\\collection_manifest.7z";
    std::atomic<bool> localNoCancel{ false };
    const std::atomic<bool>& effCancel = cancelFlag ? *cancelFlag : localNoCancel;
    if (!DownloadUrlToFile(cdnUrl, archivePath, effCancel, std::move(onProgress), outError)) {
        return false;
    }
    return ExtractModArchive(archivePath, outManifestDir, false, outError);
}

bool ForwardNxmToRunningInstance(const std::wstring& workspaceRoot, const std::string& nxmUrl) {
    std::string raw, err;
    JsonValue j;
    if (!ReadUtf8File(workspaceRoot + L"\\ui\\active_session.json", raw) || !ParseJson(raw, j, err) || !j.isObject()) {
        return false;
    }
    uint64_t port = j.get("port") ? j.get("port")->asUint64() : 0;
    std::string tok = j.get("token") ? j.get("token")->asString() : "";
    if (port == 0 || tok.empty()) return false;

    JsonValue::Object payload;
    payload["nxmUrl"] = nxmUrl;
    std::string url = "http://127.0.0.1:" + std::to_string(port) + "/api/nexus/nxm";
    auto rep = WinHttpJsonRequest("POST", url, "", SerializeJson(payload, 0), "X-Stratum-Token: " + tok);
    return rep.ok;
}

} // namespace stratum::nexus
