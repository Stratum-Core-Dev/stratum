#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "translation_engine.h"
#include "nexus_client.h"
#include "../pack/pack_crypto.h"
#include "../pack/pack_json.h"
#include "../version.h"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <ctime>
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

uint64_t JsonToUint64(const JsonValue* v) {
    if (!v || v->isNull()) return 0;
    if (v->isString()) {
        std::string s = TrimA(v->asString());
        if (s.empty()) return 0;
        char* end = nullptr;
        unsigned long long val = std::strtoull(s.c_str(), &end, 10);
        return (end && end != s.c_str()) ? static_cast<uint64_t>(val) : 0;
    }
    return v->asUint64(0);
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

struct ParsedUrlT {
    bool ok = false;
    bool isHttps = true;
    std::wstring host;
    INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
    std::wstring pathAndQuery;
};

ParsedUrlT SplitUrlT(const std::string& urlUtf8) {
    ParsedUrlT out;
    std::wstring w = Utf8ToWide(TrimA(urlUtf8));
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t hostBuf[512]{}, pathBuf[2048]{}, extraBuf[1024]{};
    uc.lpszHostName      = hostBuf;  uc.dwHostNameLength  = 512;
    uc.lpszUrlPath       = pathBuf;  uc.dwUrlPathLength   = 2048;
    uc.lpszExtraInfo     = extraBuf; uc.dwExtraInfoLength = 1024;
    if (!WinHttpCrackUrl(w.c_str(), static_cast<DWORD>(w.size()), 0, &uc)) return out;
    out.ok = true;
    out.isHttps = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    out.host = hostBuf;
    out.port = uc.nPort;
    out.pathAndQuery = std::wstring(pathBuf) + std::wstring(extraBuf);
    if (out.pathAndQuery.empty()) out.pathAndQuery = L"/";
    return out;
}

std::string ResolveBaseApiT(const std::string& customApiHost) {
    if (!customApiHost.empty()) {
        std::string h = TrimA(customApiHost);
        while (!h.empty() && h.back() == '/') h.pop_back();
        return h;
    }
    return "https://api.nexusmods.com";
}

struct HttpResT {
    bool ok = false;
    DWORD status = 0;
    std::string body;
    std::string error;
};

HttpResT HttpJsonT(const std::string& method,
                   const std::string& url,
                   const std::string& apiKey,
                   const std::string& reqBody = "") {
    HttpResT res;
    auto u = SplitUrlT(url);
    if (!u.ok) { res.error = "invalid_url"; return res; }
    HINTERNET hSess = WinHttpOpen(L"STRATUM/1.0.0 (Windows x64)", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSess) { res.error = "winhttp_open_failed"; return res; }
    WinHttpSetTimeouts(hSess, 15000, 15000, 30000, 60000);
    HINTERNET hConn = WinHttpConnect(hSess, u.host.c_str(), u.port, 0);
    if (!hConn) { WinHttpCloseHandle(hSess); res.error = "winhttp_connect_failed"; return res; }
    DWORD flags = u.isHttps ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hReq = WinHttpOpenRequest(hConn, Utf8ToWide(method).c_str(), u.pathAndQuery.c_str(),
                                        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hReq) { WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSess); res.error = "winhttp_req_failed"; return res; }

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
    if (!reqBody.empty()) hdrs += L"Content-Type: application/json\r\n";
    WinHttpAddRequestHeaders(hReq, hdrs.c_str(), static_cast<DWORD>(hdrs.size()), WINHTTP_ADDREQ_FLAG_ADD);

    LPVOID bPtr = reqBody.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(reqBody.data());
    DWORD bLen  = static_cast<DWORD>(reqBody.size());
    if (!WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, bPtr, bLen, bLen, 0) ||
        !WinHttpReceiveResponse(hReq, nullptr)) {
        res.error = "network_error_" + std::to_string(GetLastError());
        WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSess);
        return res;
    }

    DWORD st = 0, stSz = sizeof(st);
    WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &st, &stSz, WINHTTP_NO_HEADER_INDEX);
    res.status = st;

    DWORD avail = 0;
    while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
        std::vector<char> buf(avail);
        DWORD rd = 0;
        if (!WinHttpReadData(hReq, buf.data(), avail, &rd) || rd == 0) break;
        res.body.append(buf.data(), rd);
        if (res.body.size() > 32 * 1024 * 1024) break;
    }
    res.ok = (st >= 200 && st < 300);
    if (!res.ok) {
        if (st == 401) res.error = "invalid_api_key";
        else if (st == 403) res.error = "nexus_premium_required";
        else if (st == 429) res.error = "rate_limit_exceeded";
        else res.error = "http_" + std::to_string(st);
    }
    WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSess);
    return res;
}

// Language keyword table for anti-false-positive verification & title stripping
struct LangKeywords {
    std::string nexusName;
    std::vector<std::string> markers; // lowercase ASCII & UTF-8 markers
};

LangKeywords GetLangKeywords(const std::string& langCode) {
    std::string lc = ToLowerA(TrimA(langCode));
    if (lc == "uk" || lc == "ua") return { "Ukrainian", { "ukrainian", "ukr", "ua", "uk", "translation", "\xD1\x83\xD0\xBA\xD1\x80", "\xD0\xBF\xD0\xB5\xD1\x80\xD0\xB5\xD0\xBA\xD0\xBB\xD0\xB0\xD0\xB4", "\xD0\xBB\xD0\xBE\xD0\xBA\xD0\xB0\xD0\xBB\xD1\x96\xD0\xB7" } };
    if (lc == "be" || lc == "by") return { "Belarusian", { "belarusian", "belorussian", "bel", "by", "be", "translation", "\xD0\xB1\xD0\xB5\xD0\xBB\xD0\xB0\xD1\x80\xD1\x83\xD1\x81", "\xD0\xBF\xD0\xB5\xD1\x80\xD0\xB0\xD0\xBA\xD0\xBB\xD0\xB0\xD0\xB4" } };
    if (lc == "ro" || lc == "ro-md" || lc == "md") return { "Romanian", { "romanian", "romana", "rom\xC3\xA2n\xC4\x83", "moldovan", "ro", "md", "traducere", "translation" } };
    if (lc == "kk" || lc == "kz") return { "Kazakh", { "kazakh", "qazaq", "kaz", "kz", "kk", "translation", "\xD2\x9B\xD0\xB0\xD0\xB7\xD0\xB0\xD2\x9B", "\xD0\xB0\xD1\x83\xD0\xB4\xD0\xB0\xD1\x80\xD0\xBC\xD0\xB0" } };
    if (lc == "uz")    return { "Uzbek", { "uzbek", "ozbek", "uzb", "uz", "tarjima", "translation" } };
    if (lc == "pt-br" || lc == "br") return { "Portuguese (BR)", { "portuguese", "portugues", "portugu\xC3\xAAs", "brazilian", "pt-br", "ptbr", "br", "pt", "traducao", "tradu\xC3\xA7\xC3\xA3o", "translation" } };
    if (lc == "pt" || lc == "pt-pt") return { "Portuguese", { "portuguese", "portugues", "portugu\xC3\xAAs", "pt-pt", "ptpt", "pt", "traducao", "tradu\xC3\xA7\xC3\xA3o", "translation" } };
    if (lc == "de")    return { "German",   { "german", "deutsch", "ger", "de", "translation", "ubersetz", "\xC3\xBC" "bersetz" } };
    if (lc == "pl")    return { "Polish",   { "polish", "polski", "polska", "pl", "translation", "spolszczenie", "tlumaczenie" } };
    if (lc == "fr")    return { "French",   { "french", "francais", "fran\xC3\xA7" "ais", "fr", "vf", "traduction", "translation" } };
    if (lc == "es")    return { "Spanish",  { "spanish", "espanol", "espa\xC3\xB1" "ol", "es", "esp", "traduccion", "traducci\xC3\xB3" "n", "translation" } };
    if (lc == "it")    return { "Italian",  { "italian", "italiano", "ita", "it", "traduzione", "translation" } };
    if (lc == "cs" || lc == "cz") return { "Czech", { "czech", "cestina", "\xC4\x8D" "e\xC5\xA1tina", "cz", "cs", "preklad", "p\xC5\x99" "eklad", "translation" } };
    if (lc == "bg")    return { "Bulgarian", { "bulgarian", "bg", "bgr", "translation", "\xD0\xB1\xD1\x8A\xD0\xBB\xD0\xB3\xD0\xB0\xD1\x80", "\xD0\xBF\xD1\x80\xD0\xB5\xD0\xB2\xD0\xBE\xD0\xB4" } };
    if (lc == "tr")    return { "Turkish",  { "turkish", "turkce", "t\xC3\xBCrk\xC3\xA7" "e", "tr", "ceviri", "\xC3\xA7" "eviri", "yama", "translation" } };
    if (lc == "az")    return { "Azerbaijani", { "azerbaijani", "azeri", "az", "tercume", "t\xC9\x99rc\xC3\xBCm\xC9\x99", "translation" } };
    if (lc == "ka" || lc == "ge") return { "Georgian", { "georgian", "kartuli", "ka", "ge", "geo", "translation", "\xE1\x83\xA5\xE1\x83\x90\xE1\x83\xA0\xE1\x83\x97\xE1\x83\xA3\xE1\x83\x9A\xE1\x83\x98" } };
    if (lc == "ko" || lc == "kr") return { "Korean", { "korean", "kor", "kr", "ko", "translation", "\xED\x95\x9C\xEA\xB5\xAD\xEC\x96\xB4", "\xED\x95\x9C\xEA\xB8\x80", "\xEB\xB2\x88\xEC\x97\xAD" } };
    if (lc == "zh-tw" || lc == "tw" || lc == "cht") return { "Traditional Chinese", { "chinese", "traditional", "cht", "tc", "tw", "hk", "zh-tw", "translation", "\xE7\xB9\x81\xE4\xB8\xAD", "\xE7\xB9\x81\xE9\xAB\x94", "\xE6\xBC\xA2\xE5\x8C\x96", "\xE4\xB8\xAD\xE6\x96\x87", "\xE7\xBF\xBB\xE8\xAD\xAF" } };
    if (lc == "zh-cn" || lc == "zh") return { "Chinese", { "chinese", "cn", "chs", "sc", "zh", "translation", "\xE6\xB1\x89\xE5\x8C\x96", "\xE4\xB8\xAD\xE6\x96\x87", "\xE7\xBF\xBB\xE8\xAF\x91" } };
    if (lc == "ja" || lc == "jp")    return { "Japanese", { "japanese", "jp", "jpn", "ja", "translation", "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E" } };
    // Default: Russian ("ru")
    return { "Russian", {
        "russian", "rus", "ru", "translation", "translate", "localized", "localization",
        "\xD1\x80\xD1\x83\xD1\x81",        // рус
        "\xD0\xBF\xD0\xB5\xD1\x80\xD0\xB5\xD0\xB2\xD0\xBE\xD0\xB4", // перевод
        "\xD0\xBB\xD0\xBE\xD0\xBA\xD0\xB0\xD0\xBB\xD0\xB8\xD0\xB7"  // локализ
    }};
}

bool ContainsTokenCI(const std::string& haystackLow, const std::string& tok) {
    if (tok.empty()) return false;
    // Non-ASCII UTF-8 substring check directly
    bool isAscii = true;
    for (unsigned char c : tok) if (c >= 128) { isAscii = false; break; }
    if (!isAscii) return haystackLow.find(tok) != std::string::npos;

    size_t pos = 0;
    while ((pos = haystackLow.find(tok, pos)) != std::string::npos) {
        bool leftOk  = (pos == 0 || !std::isalnum(static_cast<unsigned char>(haystackLow[pos - 1])));
        size_t endP  = pos + tok.size();
        bool rightOk = (endP >= haystackLow.size() || !std::isalnum(static_cast<unsigned char>(haystackLow[endP])));
        if (leftOk && rightOk) return true;
        pos += 1;
    }
    return false;
}

bool HasTranslationCue(const std::string& modName, const LangKeywords& lk, bool fromTransTag) {
    if (fromTransTag) return true;
    std::string low = ToLowerA(modName);
    for (const auto& m : lk.markers) {
        if (ContainsTokenCI(low, m)) return true;
    }
    return false;
}

// Normalize mod title by stripping language words, dotted version numbers (e.g. 2.2.2a / 2.6.1), brackets & punctuation
std::string NormalizeModTitleForMatch(const std::string& raw, const LangKeywords& lk) {
    std::string low = ToLowerA(raw);
    // Pre-strip dotted version spans like "2.2.2a", "v2.1.6", "1.10.163" BEFORE punctuation splitting
    // (preserves standalone game/sequel numbers like "Fallout 4" or "Sim Settlements 2"!)
    std::string scrubbed;
    scrubbed.reserve(low.size());
    for (size_t i = 0; i < low.size(); ) {
        size_t j = i;
        if (low[j] == 'v' && j + 1 < low.size() && std::isdigit(static_cast<unsigned char>(low[j + 1])) &&
            (j == 0 || !std::isalnum(static_cast<unsigned char>(low[j - 1])))) {
            ++j;
        }
        if (j < low.size() && std::isdigit(static_cast<unsigned char>(low[j])) &&
            (i == 0 || !std::isalnum(static_cast<unsigned char>(low[i - 1])))) {
            size_t k = j;
            int dots = 0;
            while (k < low.size() && std::isdigit(static_cast<unsigned char>(low[k]))) ++k;
            while (k + 1 < low.size() && low[k] == '.' && std::isdigit(static_cast<unsigned char>(low[k + 1]))) {
                ++dots;
                ++k;
                while (k < low.size() && std::isdigit(static_cast<unsigned char>(low[k]))) ++k;
            }
            if (dots >= 1) {
                // Consume optional trailing revision letter (e.g., 2.2.2a, 3.8.1a)
                if (k < low.size() && std::isalpha(static_cast<unsigned char>(low[k])) &&
                    (k + 1 >= low.size() || !std::isalnum(static_cast<unsigned char>(low[k + 1])))) {
                    ++k;
                }
                scrubbed.push_back(' ');
                i = k;
                continue;
            }
        }
        scrubbed.push_back(low[i++]);
    }
    low = std::move(scrubbed);
    // Tokenize on non-alphanumeric ASCII (skip UTF-8 Cyrillic/CJK words used for "Перевод на русский")
    std::vector<std::string> tokens;
    std::string cur;
    for (size_t i = 0; i < low.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(low[i]);
        if (std::isalnum(c)) {
            cur.push_back(static_cast<char>(c));
        } else {
            if (!cur.empty()) { tokens.push_back(cur); cur.clear(); }
        }
    }
    if (!cur.empty()) tokens.push_back(cur);

    static const std::unordered_set<std::string> kStopWords = {
        "russian", "rus", "ru", "translation", "translate", "translated", "localization", "localisation",
        "ukrainian", "ukr", "ua", "uk", "belarusian", "bel", "by", "be",
        "romanian", "romana", "moldovan", "ro", "md", "traducere",
        "kazakh", "qazaq", "kaz", "kz", "kk", "uzbek", "ozbek", "uzb", "uz", "tarjima",
        "portuguese", "portugues", "brazilian", "ptbr", "ptpt", "pt", "br", "traducao",
        "german", "deutsch", "ger", "de", "polish", "polski", "pl", "spolszczenie",
        "french", "francais", "fr", "vf", "traduction", "spanish", "espanol", "es", "traduccion",
        "italian", "italiano", "ita", "it", "traduzione",
        "czech", "cestina", "cz", "cs", "preklad", "bulgarian", "bgr", "bg",
        "turkish", "turkce", "tr", "ceviri", "yama", "azerbaijani", "azeri", "az", "tercume",
        "georgian", "kartuli", "ka", "geo", "korean", "kor", "kr", "ko",
        "chinese", "traditional", "cn", "chs", "cht", "sc", "tc", "tw", "hk", "zh",
        "japanese", "jp", "jpn", "ja",
        "se", "ae", "og", "ng", "fo4", "fallout4", "sse", "skyrim", "fixed", "updated", "fix", "patch", "version", "ver"
    };

    std::unordered_set<std::string> stop = kStopWords;
    for (const auto& m : lk.markers) {
        bool asciiOnly = true;
        for (unsigned char c : m) if (c >= 128) { asciiOnly = false; break; }
        if (asciiOnly) stop.insert(m);
    }

    std::string out;
    for (const auto& tk : tokens) {
        if (stop.count(tk)) continue;
        // Skip version-like tokens: pure digits or "v" + digits (e.g., "v1", "2", "43", "v25", "163")
        bool isVer = false;
        if (tk.size() >= 1 && std::isdigit(static_cast<unsigned char>(tk[0]))) {
            // Keep iconic numbers that are part of game/mod names like "4", "2", "3", "2077", "88", "120" ONLY if preceded by non-digit word?
            // Actually strip multi-part version chunks only if tk starts with 'v' + digit or >= 3 digits not 2077/3000/1911/2019
            bool allDig = true;
            for (char ch : tk) if (!std::isdigit(static_cast<unsigned char>(ch))) { allDig = false; break; }
            if (allDig && tk.size() >= 2 && tk != "2077" && tk != "3000" && tk != "2019" && tk != "88" && tk != "28" && tk != "120" && tk != "64" && tk != "92" && tk != "02" && tk != "03") {
                isVer = true;
            }
        } else if (tk.size() >= 2 && tk[0] == 'v' && std::isdigit(static_cast<unsigned char>(tk[1]))) {
            isVer = true;
        }
        if (isVer) continue;
        if (!out.empty()) out.push_back(' ');
        out += tk;
    }
    return out;
}

// Ultra-generic framework modIds that almost every mod lists in Requirements (prevent false linking unless title also matches!)
bool IsGenericFrameworkModId(const std::string& domainLow, uint64_t modId) {
    if (domainLow == "fallout4") {
        // F4SE(42147), Address Library(47327), MCM(21497), HUDFramework(20309), Buffout4(47359), RobCo(69798),
        // Workshop Framework(35004), LooksMenu(12631), CBBE(15), UFO4P(4598), BakaFramework(43627), XDI(27216)
        // Note: UFO4P, MCM, LooksMenu, Workshop Framework, XDI DO have direct translations — we ONLY treat F4SE & Address Library & Buffout4 as generic frameworks!
        return (modId == 42147 || modId == 47327 || modId == 47359 || modId == 43627 || modId == 69798);
    }
    if (domainLow == "skyrimspecialedition") {
        return (modId == 30379 || modId == 32444 || modId == 17230 || modId == 12604);
    }
    if (domainLow == "cyberpunk2077") {
        return (modId == 107 || modId == 2380 || modId == 4197 || modId == 4198 || modId == 1511);
    }
    return false;
}

// Popular base mods that hundreds of unrelated mods list as a Requirement (e.g. Custom Camera requiring MCM,
// Gas Masks requiring HUDFramework). They CAN be translated directly, but ONLY when the translation title overlaps!
bool IsSharedPrerequisiteModId(const std::string& domainLow, uint64_t modId) {
    if (domainLow == "fallout4") {
        return (modId == 21497 || modId == 20309 || modId == 12631 || modId == 15 ||
                modId == 4598  || modId == 35004 || modId == 27216);
    }
    if (domainLow == "skyrimspecialedition") {
        return (modId == 266 || modId == 12604 || modId == 53000 || modId == 19080);
    }
    return false;
}

void QuarantineNativeDllsRecW(const std::wstring& dir, std::vector<std::string>& outWarnings) {
    if (!DirExistsW(dir)) return;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(ToLongPathW(dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == L'.' &&
            (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
        std::wstring full = dir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            QuarantineNativeDllsRecW(full, outWarnings);
        } else {
            std::string fnLow = ToLowerA(WideToUtf8(fd.cFileName));
            if (fnLow.ends_with(".dll")) {
                MoveFileExW(ToLongPathW(full).c_str(), ToLongPathW(full + L".stratum_disabled").c_str(), MOVEFILE_REPLACE_EXISTING);
                outWarnings.push_back("Quarantined " + WideToUtf8(fd.cFileName) + " (native DLL blocked in translation layer)");
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

struct IndexedTransMod {
    uint64_t modId = 0;
    std::string name;
    std::string version;
    uint64_t downloads = 0;
    uint64_t endorsements = 0;
    bool fromTransTag = false;
    std::vector<uint64_t> requiredModIds;
};

static constexpr uint64_t kTransIndexCacheTtlSec = 86400; // 24 hours

bool LoadCachedTransIndex(const std::wstring& cacheFile, std::vector<IndexedTransMod>& outMods) {
    std::string raw, err;
    JsonValue j;
    if (!ReadUtf8File(cacheFile, raw) || !ParseJson(raw, j, err) || !j.isObject()) return false;
    uint64_t ts = j.get("ts") ? j.get("ts")->asUint64() : 0;
    uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    if (now > ts && (now - ts) > kTransIndexCacheTtlSec) return false;
    auto* arr = j.get("mods");
    if (!arr || !arr->isArray()) return false;
    outMods.clear();
    for (const auto& it : arr->asArray()) {
        if (!it.isObject()) continue;
        IndexedTransMod m;
        m.modId        = it.get("modId") ? it.get("modId")->asUint64() : 0;
        m.name         = it.get("name") ? it.get("name")->asString() : "";
        m.version      = it.get("version") ? it.get("version")->asString() : "";
        m.downloads    = it.get("downloads") ? it.get("downloads")->asUint64() : 0;
        m.endorsements = it.get("endorsements") ? it.get("endorsements")->asUint64() : 0;
        m.fromTransTag = it.get("fromTransTag") && it.get("fromTransTag")->asBool();
        if (auto* ra = it.get("reqs"); ra && ra->isArray()) {
            for (const auto& r : ra->asArray()) {
                uint64_t rid = r.asUint64();
                if (rid > 0) m.requiredModIds.push_back(rid);
            }
        }
        if (m.modId > 0 && !m.name.empty()) outMods.push_back(std::move(m));
    }
    return !outMods.empty();
}

void SaveCachedTransIndex(const std::wstring& cacheFile, const std::vector<IndexedTransMod>& mods) {
    EnsureDirectoriesW(ParentDirW(cacheFile));
    JsonValue::Array arr;
    arr.reserve(mods.size());
    for (const auto& m : mods) {
        JsonValue::Object o;
        o["modId"]        = m.modId;
        o["name"]         = m.name;
        o["version"]      = m.version;
        o["downloads"]    = m.downloads;
        o["endorsements"] = m.endorsements;
        o["fromTransTag"] = m.fromTransTag;
        JsonValue::Array ra;
        for (uint64_t rid : m.requiredModIds) ra.push_back(rid);
        o["reqs"] = std::move(ra);
        arr.push_back(std::move(o));
    }
    JsonValue::Object root;
    root["ts"]   = static_cast<uint64_t>(std::time(nullptr));
    root["mods"] = std::move(arr);
    WriteUtf8File(cacheFile, SerializeJson(root, 0));
}

// Parse Binary TES4 header (flags: ESL/ESM, HEDR.numRecords, and MAST masters) for anti-CTD & anti-save-corruption guards
struct Tes4HeaderInfo {
    bool valid = false;
    bool isEsl = false;
    bool isEsm = false;
    uint32_t numRecords = 0;
    std::vector<std::string> masters;
};

Tes4HeaderInfo ReadTes4HeaderInfo(const std::wstring& filePath) {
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
    info.valid = true;
    uint32_t dataSz = 0, flags = 0;
    std::memcpy(&dataSz, hdr + 4, 4);
    std::memcpy(&flags,  hdr + 8, 4);
    info.isEsm = (flags & 0x00000001u) != 0;
    info.isEsl = (flags & 0x00000200u) != 0;
    if (dataSz > 0 && dataSz <= 4 * 1024 * 1024) {
        std::vector<uint8_t> buf(dataSz);
        DWORD brd = 0;
        if (ReadFile(h, buf.data(), dataSz, &brd, nullptr) && brd > 0) {
            size_t pos = 0;
            while (pos + 6 <= brd) {
                uint16_t sz = 0;
                std::memcpy(&sz, buf.data() + pos + 4, 2);
                bool isHedr = (std::memcmp(buf.data() + pos, "HEDR", 4) == 0);
                bool isMast = (std::memcmp(buf.data() + pos, "MAST", 4) == 0);
                pos += 6;
                if (pos + sz > brd) break;
                if (isHedr && sz >= 8) {
                    std::memcpy(&info.numRecords, buf.data() + pos + 4, 4);
                } else if (isMast && sz > 1) {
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

} // namespace

std::string LangCodeToNexusLanguage(const std::string& langCode) {
    return GetLangKeywords(langCode).nexusName;
}

TranslationScanResult ScanProfileTranslations(const std::string& apiKey,
                                              const std::wstring& profileDir,
                                              const std::wstring& profilePath,
                                              const std::wstring& /*gameDataDir*/,
                                              const std::string& engineId,
                                              const std::string& langCode,
                                              const std::wstring& cacheRoot,
                                              bool bypassCache,
                                              const std::string& customApiHost) {
    TranslationScanResult res;
    res.language   = langCode.empty() ? "ru" : langCode;
    res.domainName = EngineIdToNexusDomain(engineId.empty() ? "fallout4" : engineId);
    LangKeywords lk = GetLangKeywords(res.language);

    // 1. Collect all installed mods in profileDir\mods (plus already-mounted .stratum layers)
    struct InstalledModEntry {
        std::string folderName;
        std::string modName;
        std::string version;
        std::string normTitle;
        uint64_t modId = 0;
    };
    std::vector<InstalledModEntry> installed;
    std::unordered_map<uint64_t, size_t> installedByModId;
    std::unordered_map<std::string, size_t> installedByNormTitle;
    std::unordered_set<uint64_t> alreadyInstalledTransIds;

    // Track already installed translations in profileDir\mods_translations\<lang>\*
    std::wstring transDir = profileDir + L"\\mods_translations\\" + Utf8ToWide(res.language);
    if (DirExistsW(transDir)) {
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(ToLongPathW(transDir + L"\\*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.cFileName[0] == L'.' || !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                std::string d, mn, ver; uint64_t mid = 0, fid = 0;
                if (ReadModNexusMeta(transDir + L"\\" + fd.cFileName, d, mid, fid, mn, ver) && mid > 0) {
                    alreadyInstalledTransIds.insert(mid);
                    res.installedTransCount++;
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }

    // Read installed mod folders from profileDir\mods and/or .stratum layers
    std::vector<std::wstring> scanDirs;
    std::unordered_set<std::wstring> seenScan;
    std::wstring modsDir = profileDir + L"\\mods";
    if (DirExistsW(modsDir)) {
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileExW(ToLongPathW(modsDir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.cFileName[0] == L'.' || !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                std::wstring full = modsDir + L"\\" + fd.cFileName;
                if (seenScan.insert(ToLowerW(full)).second) scanDirs.push_back(full);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
    // Also read .stratum layer= entries (for MO2/Vortex migrated or custom profiles where mods live outside profileDir\mods!)
    std::string stratRaw;
    if (ReadUtf8File(profilePath, stratRaw)) {
        std::istringstream iss(stratRaw);
        std::string ln;
        while (std::getline(iss, ln)) {
            std::string t = TrimA(ln);
            if (t.rfind("layer=", 0) == 0 || t.rfind("fork_layer=", 0) == 0) {
                size_t eq = t.find('=');
                std::wstring lp = Utf8ToWide(TrimA(t.substr(eq + 1)));
                std::wstring low = ToLowerW(lp);
                if (low.find(L"mods_translations") != std::wstring::npos ||
                    low.find(L"mods_patches") != std::wstring::npos ||
                    low.find(L"mods_fomod") != std::wstring::npos) continue;
                if (DirExistsW(lp) && seenScan.insert(low).second) scanDirs.push_back(lp);
            }
        }
    }

    for (const auto& dir : scanDirs) {
        size_t sl = dir.find_last_of(L"\\/");
        std::string folderName = WideToUtf8((sl == std::wstring::npos) ? dir : dir.substr(sl + 1));
        std::string dom, mn, ver;
        uint64_t mid = 0, fid = 0;
        ReadModNexusMeta(dir, dom, mid, fid, mn, ver);
        if (mn.empty()) mn = folderName;
        // Skip mods that are already clearly translations in target language
        if (HasTranslationCue(mn, lk, false)) continue;

        InstalledModEntry e;
        e.folderName = folderName;
        e.modName    = mn;
        e.version    = ver;
        e.modId      = mid;
        e.normTitle  = NormalizeModTitleForMatch(mn, lk);

        size_t idx = installed.size();
        installed.push_back(std::move(e));
        if (mid > 0 && !installedByModId.count(mid)) installedByModId[mid] = idx;
        if (installed[idx].normTitle.size() >= 5 && !installedByNormTitle.count(installed[idx].normTitle)) {
            installedByNormTitle[installed[idx].normTitle] = idx;
        }
    }
    res.scannedInstalledMods = static_cast<uint32_t>(installed.size());

    // 2. Load or fetch Nexus v2 GraphQL translation index (cached 24h to save quota!)
    std::wstring cacheFile = cacheRoot.empty()
        ? L""
        : (cacheRoot + L"\\nexus_trans_index_" + Utf8ToWide(res.domainName) + L"_" + Utf8ToWide(res.language) + L".json");

    std::vector<IndexedTransMod> indexMods;
    if (!bypassCache && !cacheFile.empty() && LoadCachedTransIndex(cacheFile, indexMods)) {
        res.fromCache = true;
    } else {
        std::unordered_map<uint64_t, IndexedTransMod> byId;
        std::string gqlUrl = ResolveBaseApiT(customApiHost) + "/v2/graphql";

        static const char* kLangQuery =
            "query GetLangMods($dom: String!, $lang: String!, $count: Int!, $offset: Int!) {"
            "  mods("
            "    filter: { gameDomainName: [{ value: $dom, op: EQUALS }], languageName: [{ value: $lang, op: EQUALS }] }"
            "    sort: [{ downloads: { direction: DESC } }]"
            "    count: $count offset: $offset"
            "  ) {"
            "    totalCount"
            "    nodes {"
            "      modId name version downloads endorsements"
            "      modRequirements { nexusRequirements(count: 10) { nodes { modId } } }"
            "    }"
            "  }"
            "}";

        // Fetch up to 1,500 most-downloaded translations dynamically respecting Nexus GraphQL's server page cap (usually 50/page)
        constexpr int kPageSize = 50;
        constexpr int kMaxPages = 30;
        int totalKnown = kPageSize;
        int curOffset = 0;
        for (int page = 0; page < kMaxPages && curOffset < totalKnown; ++page) {
            JsonValue::Object vars;
            vars["dom"]    = res.domainName;
            vars["lang"]   = lk.nexusName;
            vars["count"]  = kPageSize;
            vars["offset"] = curOffset;
            JsonValue::Object payload;
            payload["query"]     = std::string(kLangQuery);
            payload["variables"] = std::move(vars);

            auto rep = HttpJsonT("POST", gqlUrl, apiKey, SerializeJson(payload, 0));
            if (!rep.ok) {
                if (page == 0) { res.error = rep.error; return res; }
                break; // Keep already fetched pages cleanly!
            }
            JsonValue j; std::string perr;
            if (!ParseJson(rep.body, j, perr) || !j.isObject()) break;
            auto* data = j.get("data");
            auto* modsObj = data ? data->get("mods") : nullptr;
            if (!modsObj || !modsObj->isObject()) break;
            if (auto* tc = modsObj->get("totalCount")) totalKnown = static_cast<int>(JsonToUint64(tc));
            auto* nodes = modsObj->get("nodes");
            if (!nodes || !nodes->isArray() || nodes->asArray().empty()) break;

            int gotCount = static_cast<int>(nodes->asArray().size());
            curOffset += gotCount;

            for (const auto& nd : nodes->asArray()) {
                if (!nd.isObject()) continue;
                uint64_t mid = JsonToUint64(nd.get("modId"));
                if (mid == 0) continue;
                IndexedTransMod im;
                im.modId        = mid;
                im.name         = nd.get("name") ? nd.get("name")->asString() : "";
                im.version      = nd.get("version") ? nd.get("version")->asString() : "";
                im.downloads    = JsonToUint64(nd.get("downloads"));
                im.endorsements = JsonToUint64(nd.get("endorsements"));
                if (auto* mr = nd.get("modRequirements"); mr && mr->isObject()) {
                    if (auto* nr = mr->get("nexusRequirements"); nr && nr->isObject()) {
                        if (auto* rnodes = nr->get("nodes"); rnodes && rnodes->isArray()) {
                            for (const auto& rn : rnodes->asArray()) {
                                if (rn.isObject() && rn.get("modId")) {
                                    uint64_t rmid = JsonToUint64(rn.get("modId"));
                                    if (rmid > 0) im.requiredModIds.push_back(rmid);
                                }
                            }
                        }
                    }
                }
                byId[mid] = std::move(im);
            }
            if (curOffset >= totalKnown) break;
        }

        // Supplement with up to 4 pages (200 mods) of tag="Translation" + name=*<Language>* (catches mods whose languageName wasn't set!)
        static const char* kTagQuery =
            "query GetTagTrans($dom: String!, $lang: String!, $offset: Int!) {"
            "  mods("
            "    filter: { gameDomainName: [{ value: $dom, op: EQUALS }], tag: [{ value: \"Translation\", op: EQUALS }], name: [{ value: $lang, op: WILDCARD }] }"
            "    sort: [{ downloads: { direction: DESC } }]"
            "    count: 50 offset: $offset"
            "  ) {"
            "    totalCount"
            "    nodes {"
            "      modId name version downloads endorsements"
            "      modRequirements { nexusRequirements(count: 10) { nodes { modId } } }"
            "    }"
            "  }"
            "}";
        int tagOffset = 0;
        int tagTotal = 50;
        for (int tp = 0; tp < 4 && tagOffset < tagTotal; ++tp) {
            JsonValue::Object vars;
            vars["dom"]    = res.domainName;
            vars["lang"]   = lk.nexusName;
            vars["offset"] = tagOffset;
            JsonValue::Object payload;
            payload["query"]     = std::string(kTagQuery);
            payload["variables"] = std::move(vars);
            auto rep = HttpJsonT("POST", gqlUrl, apiKey, SerializeJson(payload, 0));
            JsonValue j; std::string perr;
            if (!rep.ok || !ParseJson(rep.body, j, perr) || !j.isObject()) break;
            auto* data = j.get("data");
            auto* modsObj = data ? data->get("mods") : nullptr;
            if (!modsObj || !modsObj->isObject()) break;
            if (auto* tc = modsObj->get("totalCount")) tagTotal = static_cast<int>(JsonToUint64(tc));
            auto* nodes = modsObj->get("nodes");
            if (!nodes || !nodes->isArray() || nodes->asArray().empty()) break;
            tagOffset += static_cast<int>(nodes->asArray().size());
            for (const auto& nd : nodes->asArray()) {
                if (!nd.isObject()) continue;
                uint64_t mid = JsonToUint64(nd.get("modId"));
                if (mid == 0) continue;
                if (byId.count(mid)) { byId[mid].fromTransTag = true; continue; }
                IndexedTransMod im;
                im.modId        = mid;
                im.name         = nd.get("name") ? nd.get("name")->asString() : "";
                im.version      = nd.get("version") ? nd.get("version")->asString() : "";
                im.downloads    = JsonToUint64(nd.get("downloads"));
                im.endorsements = JsonToUint64(nd.get("endorsements"));
                im.fromTransTag = true;
                if (auto* mr = nd.get("modRequirements"); mr && mr->isObject()) {
                    if (auto* nr = mr->get("nexusRequirements"); nr && nr->isObject()) {
                        if (auto* rnodes = nr->get("nodes"); rnodes && rnodes->isArray()) {
                            for (const auto& rn : rnodes->asArray()) {
                                if (rn.isObject() && rn.get("modId")) {
                                    uint64_t rmid = JsonToUint64(rn.get("modId"));
                                    if (rmid > 0) im.requiredModIds.push_back(rmid);
                                }
                            }
                        }
                    }
                }
                byId[mid] = std::move(im);
            }
            if (tagOffset >= tagTotal) break;
        }

        indexMods.reserve(byId.size());
        for (auto& kv : byId) indexMods.push_back(std::move(kv.second));
        if (!cacheFile.empty() && !indexMods.empty()) {
            SaveCachedTransIndex(cacheFile, indexMods);
        }
    }
    res.indexedTranslations = static_cast<uint32_t>(indexMods.size());

    // 3. Cross-match indexed translations against installed profile mods (pick best candidate per source mod!)
    std::unordered_map<size_t, TranslationCandidate> bestByInstalledIdx;
    auto considerCandidate = [&](size_t instIdx, const IndexedTransMod& tm, const std::string& matchType, int baseConf) {
        const auto& src = installed[instIdx];
        if (src.modId > 0 && src.modId == tm.modId) return; // Same mod, not a separate translation!

        bool verMatch = false;
        if (!src.version.empty() && !tm.version.empty()) {
            std::string sv = ToLowerA(src.version), tv = ToLowerA(tm.version);
            if (!sv.empty() && sv[0] == 'v') sv.erase(sv.begin());
            if (!tv.empty() && tv[0] == 'v') tv.erase(tv.begin());
            verMatch = (sv == tv || ToLowerA(tm.name).find(sv) != std::string::npos);
        }

        int conf = baseConf + (verMatch ? 12 : 0);
        if (conf > 100) conf = 100;

        auto it = bestByInstalledIdx.find(instIdx);
        if (it != bestByInstalledIdx.end()) {
            // Keep existing if strictly higher confidence, or same confidence and higher downloads
            if (it->second.confidence > conf) return;
            if (it->second.confidence == conf && it->second.downloads >= tm.downloads) return;
        }

        TranslationCandidate cand;
        cand.sourceModFolder  = src.folderName;
        cand.sourceModName    = src.modName;
        cand.sourceVersion    = src.version;
        cand.sourceModId      = src.modId;
        cand.domainName       = res.domainName;
        cand.language         = res.language;
        cand.transModId       = tm.modId;
        cand.transModName     = tm.name;
        cand.transVersion     = tm.version;
        cand.downloads        = tm.downloads;
        cand.endorsements     = tm.endorsements;
        cand.matchType        = matchType;
        cand.confidence       = conf;
        cand.versionMatches   = verMatch;
        cand.alreadyInstalled = (alreadyInstalledTransIds.count(tm.modId) > 0);
        cand.nexusUrl         = "https://www.nexusmods.com/" + res.domainName + "/mods/" + std::to_string(tm.modId);
        bestByInstalledIdx[instIdx] = std::move(cand);
    };

    for (const auto& tm : indexMods) {
        if (!HasTranslationCue(tm.name, lk, tm.fromTransTag)) continue;
        std::string normT = NormalizeModTitleForMatch(tm.name, lk);

        // Tier A: Exact Nexus requirement modId match!
        bool matchedById = false;
        size_t nonFrameworkReqCount = 0;
        for (uint64_t reqId : tm.requiredModIds) {
            if (!IsGenericFrameworkModId(res.domainName, reqId)) nonFrameworkReqCount++;
        }
        for (uint64_t reqId : tm.requiredModIds) {
            if (IsGenericFrameworkModId(res.domainName, reqId)) continue;
            auto it = installedByModId.find(reqId);
            if (it != installedByModId.end()) {
                // If a translation requires > 1 non-framework mod (e.g. a mega patch requiring UFO4P + SS2),
                // prefer matching the one whose title overlaps with normT. If it requires ONLY 1 real mod
                // (even alongside F4SE/AddressLibrary), match cleanly even if translation title is purely Cyrillic!
                const auto& src = installed[it->second];
                bool titleOverlap = (!normT.empty() && !src.normTitle.empty() &&
                    (normT.find(src.normTitle) != std::string::npos || src.normTitle.find(normT) != std::string::npos));
                bool isSharedReq = IsSharedPrerequisiteModId(res.domainName, reqId);
                if ((!isSharedReq && nonFrameworkReqCount <= 1) || titleOverlap) {
                    considerCandidate(it->second, tm, "mod_id", titleOverlap ? 88 : 82);
                    matchedById = true;
                }
            }
        }

        // Tier B: Clean normalized title match (for translations where uploader left Requirements empty!)
        if (!matchedById && normT.size() >= 5) {
            auto it = installedByNormTitle.find(normT);
            if (it != installedByNormTitle.end()) {
                considerCandidate(it->second, tm, "title_match", 84);
            }
        }
    }

    res.candidates.reserve(bestByInstalledIdx.size());
    for (auto& kv : bestByInstalledIdx) res.candidates.push_back(std::move(kv.second));
    std::sort(res.candidates.begin(), res.candidates.end(), [](const TranslationCandidate& a, const TranslationCandidate& b) {
        if (a.alreadyInstalled != b.alreadyInstalled) return !a.alreadyInstalled; // Uninstalled first
        if (a.confidence != b.confidence) return a.confidence > b.confidence;
        return a.downloads > b.downloads;
    });

    res.matchedCount = static_cast<uint32_t>(res.candidates.size());
    res.ok = true;
    return res;
}

bool ResolveBestTranslationFile(const std::string& apiKey,
                                const std::string& domainName,
                                uint64_t transModId,
                                const std::string& preferredSourceVersion,
                                bool preferOldGenFo4,
                                uint64_t& outFileId,
                                std::string& outFileName,
                                std::string& outVersion,
                                std::string& outError,
                                const std::string& customApiHost,
                                uint32_t* outHttpStatus) {
    outFileId = 0;
    outFileName.clear();
    outVersion.clear();
    if (outHttpStatus) *outHttpStatus = 0;

    std::string url = ResolveBaseApiT(customApiHost) + "/v1/games/" + ToLowerA(domainName) +
                      "/mods/" + std::to_string(transModId) + "/files.json";
    auto rep = HttpJsonT("GET", url, apiKey);
    if (outHttpStatus) *outHttpStatus = rep.status;
    if (!rep.ok) {
        outError = rep.error;
        return false;
    }

    JsonValue j; std::string perr;
    if (!ParseJson(rep.body, j, perr) || !j.isObject()) {
        outError = "bad_files_json";
        return false;
    }
    auto* files = j.get("files");
    if (!files || !files->isArray() || files->asArray().empty()) {
        outError = "no_files_found";
        return false;
    }

    std::string prefVerLow = ToLowerA(TrimA(preferredSourceVersion));
    while (!prefVerLow.empty() && prefVerLow[0] == 'v') prefVerLow.erase(prefVerLow.begin());
    std::string prefVerDashed = prefVerLow;
    for (char& ch : prefVerDashed) if (ch == '.') ch = '-';

    int bestScore = -100000;
    uint64_t bestTs = 0;

    for (const auto& f : files->asArray()) {
        if (!f.isObject()) continue;
        std::string cat = f.get("category_name") ? ToLowerA(f.get("category_name")->asString()) : "";
        if (cat == "deleted" || cat == "archived") continue;
        uint64_t fid = JsonToUint64(f.get("file_id"));
        if (fid == 0) continue;

        std::string name = f.get("name") ? f.get("name")->asString() : "";
        std::string fn   = f.get("file_name") ? f.get("file_name")->asString() : name;
        std::string ver  = f.get("version") ? f.get("version")->asString() : "";
        uint64_t ts      = JsonToUint64(f.get("uploaded_timestamp"));
        bool isPrimary   = f.get("is_primary") && f.get("is_primary")->asBool();

        std::string verLow = ToLowerA(TrimA(ver));
        while (!verLow.empty() && verLow[0] == 'v') verLow.erase(verLow.begin());
        std::string lowAll = ToLowerA(name + " " + fn + " " + ver);

        bool verExactMatch = false;
        if (prefVerLow.size() >= 3) {
            verExactMatch = (verLow == prefVerLow)
                         || (verLow.rfind(prefVerLow + "-", 0) == 0)
                         || (verLow.rfind(prefVerLow + ".", 0) == 0)
                         || (lowAll.find(prefVerLow) != std::string::npos)
                         || (prefVerDashed.find('-') != std::string::npos && lowAll.find(prefVerDashed) != std::string::npos);
        }
        // Only consider OLD_VERSION files when they match the exact installed mod version (crucial for pinned Old-Gen collections like A StoryWealth!)
        if (cat == "old_version" && !verExactMatch) continue;

        int score = 0;
        if (cat == "main") score += 60;
        else if (cat == "update") score += 20;
        else if (cat == "optional") score += 10;
        if (isPrimary) score += 20;
        if (verExactMatch) score += 120;

        if (preferOldGenFo4) {
            if (lowAll.find("old-gen") != std::string::npos || lowAll.find("oldgen") != std::string::npos ||
                ContainsTokenCI(lowAll, "og") || lowAll.find("1.10.163") != std::string::npos) {
                score += 40;
            }
            if (lowAll.find("next-gen") != std::string::npos || lowAll.find("nextgen") != std::string::npos ||
                ContainsTokenCI(lowAll, "ng") || lowAll.find("1.10.984") != std::string::npos ||
                ContainsTokenCI(lowAll, "ae")) {
                score -= 35;
            }
        }

        if (score > bestScore || (score == bestScore && ts > bestTs)) {
            bestScore   = score;
            bestTs      = ts;
            outFileId   = fid;
            outFileName = fn.empty() ? ("trans_" + std::to_string(fid) + ".zip") : fn;
            outVersion  = ver;
        }
    }

    if (outFileId == 0) {
        outError = "no_eligible_main_file";
        return false;
    }
    return true;
}

bool MountTranslationLayersSafe(const std::wstring& profileDir,
                                const std::wstring& profilePath,
                                const std::wstring& gameDataDir,
                                const std::vector<std::wstring>& newTransDirs,
                                bool isBethesda,
                                uint32_t& outMountedCount,
                                std::vector<std::string>& outWarnings) {
    outMountedCount = 0;
    if (newTransDirs.empty()) return true;

    // 1. If Bethesda, load active plugins set so we never mount a translation .esp with a missing master!
    std::unordered_set<std::string> activePlugins = {
        "fallout4.esm", "dlcrobot.esm", "dlcworkshop01.esm", "dlccoast.esm",
        "dlcworkshop02.esm", "dlcworkshop03.esm", "dlcnukaworld.esm",
        "skyrim.esm", "update.esm", "dawnguard.esm", "hearthfires.esm", "dragonborn.esm",
        "starfield.esm"
    };
    if (isBethesda) {
        std::string ptRaw;
        if (ReadUtf8File(profileDir + L"\\profile\\AppData\\plugins.txt", ptRaw)) {
            std::istringstream iss(ptRaw);
            std::string ln;
            while (std::getline(iss, ln)) {
                std::string t = TrimA(ln);
                if (!t.empty() && t[0] == '*') activePlugins.insert(ToLowerA(TrimA(t.substr(1))));
            }
        }
        if (DirExistsW(gameDataDir)) {
            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileW(ToLongPathW(gameDataDir + L"\\*").c_str(), &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                        std::string fn = ToLowerA(WideToUtf8(fd.cFileName));
                        if (fn.ends_with(".esp") || fn.ends_with(".esm") || fn.ends_with(".esl")) activePlugins.insert(fn);
                    }
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
        }
    }

    // Build map of winning base collection plugins (TES4 HEDR numRecords & ESL/ESM flags) to block outdated translations!
    std::unordered_map<std::string, Tes4HeaderInfo> basePluginMeta;
    if (isBethesda) {
        std::string stratRaw;
        if (ReadUtf8File(profilePath, stratRaw)) {
            std::istringstream iss(stratRaw);
            std::string ln;
            while (std::getline(iss, ln)) {
                std::string t = TrimA(ln);
                if (t.rfind("layer=", 0) != 0 && t.rfind("fork_layer=", 0) != 0) continue;
                size_t eq = t.find('=');
                std::wstring lp = Utf8ToWide(TrimA(t.substr(eq + 1)));
                if (ToLowerW(lp).find(L"mods_translations") != std::wstring::npos) continue;
                if (!DirExistsW(lp)) continue;
                WIN32_FIND_DATAW fd{};
                HANDLE h = FindFirstFileW(ToLongPathW(lp + L"\\*").c_str(), &fd);
                if (h != INVALID_HANDLE_VALUE) {
                    do {
                        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                        std::string fnLow = ToLowerA(WideToUtf8(fd.cFileName));
                        if ((fnLow.ends_with(".esp") || fnLow.ends_with(".esm") || fnLow.ends_with(".esl")) && !basePluginMeta.count(fnLow)) {
                            auto bi = ReadTes4HeaderInfo(lp + L"\\" + fd.cFileName);
                            if (bi.valid) basePluginMeta[fnLow] = std::move(bi);
                        }
                    } while (FindNextFileW(h, &fd));
                    FindClose(h);
                }
            }
        }
    }

    // Build set of existing base r6\scripts\<ModFolder> dirs for non-Bethesda (Cyberpunk 2077 REDScript) orphan shield!
    std::unordered_set<std::string> baseRedscriptDirs;
    if (!isBethesda) {
        std::string stratRaw;
        if (ReadUtf8File(profilePath, stratRaw)) {
            std::istringstream iss(stratRaw);
            std::string ln;
            while (std::getline(iss, ln)) {
                std::string t = TrimA(ln);
                if (t.rfind("layer=", 0) != 0 && t.rfind("fork_layer=", 0) != 0) continue;
                size_t eq = t.find('=');
                std::wstring lp = Utf8ToWide(TrimA(t.substr(eq + 1)));
                if (ToLowerW(lp).find(L"mods_translations") != std::wstring::npos) continue;
                std::wstring rsRoot = lp + L"\\r6\\scripts";
                if (!DirExistsW(rsRoot)) continue;
                WIN32_FIND_DATAW fd{};
                HANDLE h = FindFirstFileW(ToLongPathW(rsRoot + L"\\*").c_str(), &fd);
                if (h != INVALID_HANDLE_VALUE) {
                    do {
                        if (fd.cFileName[0] == L'.') continue;
                        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                            baseRedscriptDirs.insert(ToLowerA(WideToUtf8(fd.cFileName)));
                        }
                    } while (FindNextFileW(h, &fd));
                    FindClose(h);
                }
            }
        }
    }

    std::vector<std::wstring> safeDirs;
    for (const auto& td : newTransDirs) {
        if (!DirExistsW(td)) continue;
        // Safety Shield: never allow a translation archive to drop or override native script-extender DLLs!
        QuarantineNativeDllsRecW(td, outWarnings);
        // Layer-5 Cyberpunk REDScript Shield: quarantine orphan localization-only .reds overlays when the base mod
        // in the collection has NO matching r6\scripts\<ModFolder> (e.g. CET Lua mod vs REDScript rewrite translation!).
        if (!isBethesda && !baseRedscriptDirs.empty()) {
            std::wstring trRsRoot = td + L"\\r6\\scripts";
            if (DirExistsW(trRsRoot)) {
                WIN32_FIND_DATAW fd{};
                HANDLE h = FindFirstFileW(ToLongPathW(trRsRoot + L"\\*").c_str(), &fd);
                if (h != INVALID_HANDLE_VALUE) {
                    do {
                        if (fd.cFileName[0] == L'.') continue;
                        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                        std::wstring modSub = fd.cFileName;
                        std::string modSubLow = ToLowerA(WideToUtf8(modSub));
                        if (baseRedscriptDirs.count(modSubLow)) continue;
                        // Collect all .reds under trRsRoot\modSub; if ALL of them are localization-only patches, quarantine!
                        std::vector<std::wstring> redsFiles;
                        bool allLocOnly = true;
                        std::vector<std::wstring> stack = { trRsRoot + L"\\" + modSub };
                        while (!stack.empty()) {
                            std::wstring cur = stack.back();
                            stack.pop_back();
                            WIN32_FIND_DATAW sfd{};
                            HANDLE sh = FindFirstFileW(ToLongPathW(cur + L"\\*").c_str(), &sfd);
                            if (sh == INVALID_HANDLE_VALUE) continue;
                            do {
                                if (sfd.cFileName[0] == L'.') continue;
                                std::wstring fp = cur + L"\\" + sfd.cFileName;
                                if (sfd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                                    stack.push_back(fp);
                                } else {
                                    std::string fl = ToLowerA(WideToUtf8(fp));
                                    if (fl.ends_with(".reds")) {
                                        redsFiles.push_back(fp);
                                        if (fl.find("localization") == std::string::npos &&
                                            fl.find("ru-ru") == std::string::npos &&
                                            fl.find("russian") == std::string::npos &&
                                            fl.find("locale") == std::string::npos &&
                                            fl.find("lang") == std::string::npos) {
                                            allLocOnly = false;
                                        }
                                    }
                                }
                            } while (FindNextFileW(sh, &sfd));
                            FindClose(sh);
                        }
                        if (!redsFiles.empty() && allLocOnly) {
                            for (const auto& rf : redsFiles) {
                                MoveFileExW(ToLongPathW(rf).c_str(), ToLongPathW(rf + L".stratum_disabled").c_str(), MOVEFILE_REPLACE_EXISTING);
                            }
                            outWarnings.push_back("Quarantined " + WideToUtf8(modSub) + " REDScript localization (no base r6/scripts/" + WideToUtf8(modSub) + ")");
                        }
                    } while (FindNextFileW(h, &fd));
                    FindClose(h);
                }
            }
        }
        if (isBethesda) {
            // Check every top-level .esp/.esm/.esl in this translation layer for:
            //   1) Missing MAST masters (prevents CTD on startup)
            //   2) ESL/ESM flag mismatch against base collection (preserves 254-slot ESLification & FormID space!)
            //   3) HEDR.numRecords version skew > 0.5% (prevents old v2 translation ESPs downgrading v3 mods & corrupting saves!)
            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileW(ToLongPathW(td + L"\\*").c_str(), &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                    std::wstring fnW = fd.cFileName;
                    std::string fnLow = ToLowerA(WideToUtf8(fnW));
                    if (fnLow.ends_with(".esp") || fnLow.ends_with(".esm") || fnLow.ends_with(".esl")) {
                        std::wstring full = td + L"\\" + fnW;
                        auto ti = ReadTes4HeaderInfo(full);
                        std::string reason;
                        if (ti.valid) {
                            for (const auto& m : ti.masters) {
                                if (!activePlugins.count(ToLowerA(m))) {
                                    reason = "missing master: " + m;
                                    break;
                                }
                            }
                            if (reason.empty()) {
                                auto bit = basePluginMeta.find(fnLow);
                                if (bit != basePluginMeta.end()) {
                                    const auto& bi = bit->second;
                                    if (ti.isEsl != bi.isEsl || ti.isEsm != bi.isEsm) {
                                        reason = "ESL/ESM flag mismatch";
                                    } else if (bi.numRecords > 0) {
                                        int64_t diff = static_cast<int64_t>(ti.numRecords) - static_cast<int64_t>(bi.numRecords);
                                        if (diff < 0) diff = -diff;
                                        int64_t tol = std::max<int64_t>(3, static_cast<int64_t>(bi.numRecords) / 200);
                                        if (diff > tol) {
                                            reason = "outdated version: " + std::to_string(ti.numRecords) + " vs " + std::to_string(bi.numRecords) + " records";
                                        }
                                    }
                                }
                            }
                        }
                        if (!reason.empty()) {
                            MoveFileExW(ToLongPathW(full).c_str(), ToLongPathW(full + L".stratum_disabled").c_str(), MOVEFILE_REPLACE_EXISTING);
                            outWarnings.push_back("Quarantined " + WideToUtf8(fnW) + " (" + reason + ")");
                        }
                    }
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
        }
        safeDirs.push_back(td);
    }

    if (safeDirs.empty()) return true;

    // 2. Insert safe translation layers right at the TOP of [root] Data (below fork_layer= and CollectionPatches, ABOVE base mods!)
    std::string raw;
    if (!ReadUtf8File(profilePath, raw)) return false;
    std::wstring dataLow = ToLowerW(gameDataDir);

    std::unordered_set<std::wstring> addingLow;
    for (const auto& d : safeDirs) addingLow.insert(ToLowerW(d));

    std::ostringstream out;
    std::istringstream iss(raw);
    std::string line;
    bool inDataSec = false;
    bool inserted = false;

    auto emitTrans = [&]() {
        if (inserted) return;
        for (const auto& d : safeDirs) {
            out << "layer=" << WideToUtf8(d) << "\r\n";
            outMountedCount++;
        }
        inserted = true;
    };

    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string t = TrimA(line);
        if (t == "[root]") {
            if (inDataSec && !inserted) emitTrans();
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
            std::wstring lp = Utf8ToWide(TrimA(t.substr(6)));
            std::wstring lpLow = ToLowerW(lp);
            if (addingLow.count(lpLow)) continue; // Deduplicate
            // Keep CollectionPatches at #0, insert translations right after CollectionPatches (or at #0 if none)
            if (lpLow.find(L"collectionpatches") != std::wstring::npos) {
                out << line << "\r\n";
                emitTrans();
                continue;
            }
            if (!inserted) emitTrans();
            out << line << "\r\n";
            continue;
        }
        out << line << "\r\n";
    }
    if (inDataSec && !inserted) emitTrans();

    // Invalidate any cached CellOffsetGeneratorF4SE .fco files whenever translation plugins are mounted!
    if (isBethesda) {
        DeleteDirRecW(profileDir + L"\\overwrite\\Data\\CellOffsets");
        DeleteDirRecW(profileDir + L"\\overwrite\\Root\\Data\\CellOffsets");
    }

    return WriteUtf8File(profilePath, out.str());
}

bool ClearProfileTranslations(const std::wstring& profileDir,
                              const std::wstring& profilePath,
                              const std::wstring& gameDataDir,
                              uint32_t& outRemovedCount) {
    outRemovedCount = 0;
    std::string raw;
    if (!ReadUtf8File(profilePath, raw)) return false;
    std::wstring dataLow = ToLowerW(gameDataDir);
    std::wstring transPrefix = ToLowerW(profileDir + L"\\mods_translations");

    std::ostringstream out;
    std::istringstream iss(raw);
    std::string line;
    bool inDataSec = false;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string t = TrimA(line);
        if (t == "[root]") { inDataSec = false; out << line << "\r\n"; continue; }
        if (t.rfind("virtual=", 0) == 0) {
            inDataSec = (ToLowerW(Utf8ToWide(TrimA(t.substr(8)))) == dataLow);
            out << line << "\r\n";
            continue;
        }
        if (inDataSec && t.rfind("layer=", 0) == 0) {
            std::wstring lpLow = ToLowerW(Utf8ToWide(TrimA(t.substr(6))));
            if (lpLow.rfind(transPrefix, 0) == 0) {
                outRemovedCount++;
                continue;
            }
        }
        out << line << "\r\n";
    }
    WriteUtf8File(profilePath, out.str());
    DeleteDirRecW(profileDir + L"\\mods_translations");
    DeleteDirRecW(profileDir + L"\\overwrite\\Data\\CellOffsets");
    DeleteDirRecW(profileDir + L"\\overwrite\\Root\\Data\\CellOffsets");
    return true;
}

} // namespace stratum::nexus
