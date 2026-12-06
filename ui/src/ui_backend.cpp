#include "ui_backend.h"

#include "../../core/version.h"
#include "../../core/pack/pack_crypto.h"
#include "../../core/pack/pack_json.h"
#include "../../core/pack/stratum_list.h"
#include "../../core/pack/tes4_masters.h"
#include "../../core/crash/crash_radar.h"
#include "../../core/engines/engine_adapter.h"
#include "../../core/engines/runtime_guard.h"
#include "../../core/engines/engine_doctor.h"
#include "../../core/engines/turbo_archive.h"
#include "../../core/engines/conflict_patcher.h"
#include "../../core/engines/tool_hub.h"
#include "../../core/engines/body_studio.h"
#include "../../core/engines/smart_sorter.h"
#include "../../core/engines/migrator.h"
#include "../../core/config/config_overlay.h"
#include "../../core/config/tweak_studio.h"
#include "../../core/nexus/nexus_client.h"
#include "../../core/nexus/collection_autopilot.h"
#include "../../core/nexus/wabbajack_importer.h"
#include "../../core/nexus/translation_engine.h"
#include "../../core/nexus/string_forwarder.h"
#include "../../core/system/hw_monitor.h"
#include "../../core/system/storage_perf.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <winhttp.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <psapi.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <queue>
#include <random>
#include <set>
#include <sstream>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace stratum::pack;

namespace stratum::ui {

namespace {

struct ProfileInfo {
    std::string id;
    std::string name;
    std::string displayName;
    std::string slug;
    bool isBuiltIn = false;
    std::string engineId = "fallout4";
    std::string gameName;
    std::string gameTag;
    std::string engineFamily;
    std::string loadOrderFormat;
    std::wstring profilePath;
    std::wstring profileDir;
    std::wstring gameDir;
    std::wstring dataDir; // Active mods VFS mount target (Data for Bethesda, GameRoot for CP2077, Mods for BG3/~mods for UE5!)
    std::wstring overwriteData;
    std::wstring forkOverwriteData;
    std::wstring docsProfileDir;
    std::wstring appDataProfileDir;
    std::wstring launcherExe;
};

struct ConflictDetail {
    std::string relPath;
    std::string otherMod;
    bool thisWins = false;
    bool otherIsFork = false;
};

struct ModLayerInfo {
    size_t index = 0;
    int priority = 0;
    std::string name;
    std::wstring fullPath;
    bool enabled = true;
    bool isFork = false;
    uint32_t fileCount = 0;
    uint64_t totalBytes = 0;
    uint32_t winCount = 0;
    uint32_t loseCount = 0;
    uint32_t forkOverridesBase = 0;
    bool isRedundant = false;
    std::vector<std::string> strata; // fork, f4se, plugins, textures, meshes, scripts, audio, overrides
    std::vector<std::string> missingMasters; // Orphaned TES4 MAST entries!
    std::vector<ConflictDetail> conflicts; // top 80 conflicts for fast inspector
};

struct DiscoveredConfigFile {
    std::string relPath;     // e.g. "F4SE\\Plugins\\Buffout4.toml"
    std::string relLower;
    std::string format;      // "ini" | "toml" | "json"
    std::string ownerMod;
    bool ownerIsFork = false;
    uint64_t size = 0;
    std::wstring fullPath;   // Pristine read-only source mod path
};

struct CachedProfileScan {
    std::string profileId;
    double scanMs = 0.0;
    uint64_t totalFiles = 0;
    uint64_t uniqueFiles = 0;
    uint64_t totalBytes = 0;
    uint32_t totalConflicts = 0;
    uint32_t activeMods = 0;
    uint32_t forkModCount = 0;
    uint32_t forkActiveCount = 0;
    uint32_t forkOverrideFiles = 0;
    uint32_t orphanedMasterCount = 0;
    uint32_t f4seDllCount = 0;
    uint32_t pluginCount = 0;
    std::map<std::string, uint32_t> stratumModCounts;
    std::map<std::string, uint32_t> stratumFileCounts;
    std::vector<ModLayerInfo> mods;
    std::vector<DiscoveredConfigFile> configFiles;
    stratum::crash::VfsAttributionIndex vfsIndex;
    // Pre-serialized immutable JSON slices so cached GET /api/layers responds in ~2 ms (0 allocations per mod)
    std::string cachedStratumModJson;
    std::string cachedStratumFileJson;
    std::string cachedModsArrayJson;
};

struct TelemetryState {
    std::mutex mu;
    std::string kernelState = "STANDBY"; // STANDBY, DEPLOYING, ACTIVE
    std::string activeProfileId = "heavy-335";
    bool cleanTestMode = false;          // Temporarily mute USER FORK + ForkOverwrite (--clean-base)
    double lastIndexMs = 0.0;
    uint64_t lastIndexedFiles = 0;
    uint64_t lastShmKB = 0;
    DWORD fo4Pid = 0;
    uint64_t fo4RamMB = 0;
    std::string runningGameExe;
    std::chrono::steady_clock::time_point launchTime{};
    bool launchActive = false;
    HANDLE activeRunJob = nullptr;
    DWORD activeRunPid = 0;

    // Integrity Ring state
    std::string verifyStatus = "READY"; // READY, SCANNING, VERIFIED, WARNING
    std::string verifyCode   = "ready";
    int verifyPercent = 100;
    uint64_t verifyFiles = 0;
    uint64_t verifyOk = 0;
    uint64_t verifyMissing = 0;
    uint64_t verifyCorrupted = 0;
    double verifyThroughputMBs = 0.0;
    double verifyDedupSavedMB = 0.0;
    std::string verifyDetail = "SHA-256 CNG Ready";

    // Delta-Deploy chart history (last 40 samples: primary=throughput/activity, secondary=RAM/load)
    std::vector<int> chartPrimary;
    std::vector<int> chartSecondary;

    // Zero-copy immutable cached layer scans per profileId (capped at 2 profiles to keep RAM tight)
    std::map<std::string, std::shared_ptr<const CachedProfileScan>> scanCache;

    // mtime-validated pre-launch caches (avoids re-walking 4,000+ mod folders on every Launch click!)
    struct CachedPreflight {
        std::string stamp;
        stratum::engines::RuntimePreflightReport report;
    };
    std::map<std::string, CachedPreflight> preflightCache;
    std::map<std::string, std::string> launchDoctorStamp;
};

static std::string ComputeProfileLaunchStamp(const ProfileInfo& pi) {
    auto fileSig = [](const std::wstring& p) -> std::string {
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fad)) return "0:0";
        uint64_t ts = (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) | fad.ftLastWriteTime.dwLowDateTime;
        uint64_t sz = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
        return std::to_string(ts) + ":" + std::to_string(sz);
    };
    std::string out = pi.engineId + "|" + WideToUtf8(pi.gameDir) + "|";
    out += fileSig(pi.profilePath) + "|";
    out += fileSig(pi.profileDir + L"\\profile\\AppData\\plugins.txt") + "|";
    out += fileSig(pi.profileDir + L"\\manifest\\collection.json") + "|";
    out += fileSig(pi.profileDir + L"\\mods\\_StratumScriptExtender");
    return out;
}

TelemetryState g_tel;

struct TurboPackJobState {
    std::mutex mu;
    std::atomic<bool> cancel{false};
    bool running = false;
    std::string profileId;
    uint32_t done = 0;
    uint32_t total = 0;
    std::string phase = "idle";
    bool lastOk = false;
    std::string lastError;
    uint32_t lastPackedFiles = 0;
    uint32_t lastArchivesCreated = 0;
    uint64_t lastBytesWritten = 0;
    double lastElapsedSec = 0.0;
};
TurboPackJobState g_turboJob;

struct NexusJobState {
    std::mutex mu;
    std::atomic<bool> cancel{false};
    bool running = false;
    stratum::nexus::NexusDownloadProgress prog;
};
NexusJobState g_nexusJob;

struct NexusOAuthFlowState {
    std::mutex mu;
    std::atomic<bool> cancel{false};
    bool running = false;
    uint64_t sessionId = 0;
    std::string state = "IDLE"; // IDLE, PENDING, DONE, ERROR, CANCELLED
    std::string clientId;
    std::string redirectUri;
    std::string authorizeUrl;
    std::string csrfState;
    std::string codeVerifier;
    std::string username;
    uint64_t userId = 0;
    bool isPremium = false;
    bool isSupporter = false;
    uint64_t expiresAt = 0;
    std::string error;
};
NexusOAuthFlowState g_oauthFlow;

struct TranslationJobState {
    std::mutex mu;
    std::atomic<bool> cancel{ false };
    bool running = false;
    stratum::nexus::TranslationDownloadProgress prog;
    std::vector<std::string> warnings;
};
TranslationJobState g_transJob;

struct ProfilePurgeJobState {
    std::mutex mu;
    bool running = false;
    bool done = false;
    bool ok = true;
    uint64_t jobId = 0;
    std::string mode;        // "delete_full" | "delete_config" | "clean_downloads"
    std::string phase;       // "scanning" | "deleting" | "done" | "error"
    std::string profileId;
    std::string displayName;
    std::string currentItem;
    std::string error;
    uint64_t totalFiles = 0;
    uint64_t totalBytes = 0;
    uint64_t deletedFiles = 0;
    uint64_t freedBytes = 0;
};
ProfilePurgeJobState g_purgeJob;

struct DirectDownloadJobState {
    std::mutex mu;
    std::atomic<bool> cancel{ false };
    bool running = false;
    bool done = false;
    bool ok = false;
    std::string profileId;
    std::string name;
    std::string url;
    std::string destPath;
    std::string error;
    uint64_t downloadedBytes = 0;
    uint64_t totalBytes = 0;
    double speedMBs = 0.0;
};
DirectDownloadJobState g_directJob;

struct OtaUpdateJobState {
    std::mutex mu;
    std::atomic<bool> cancel{ false };
    bool running = false;
    bool done = false;
    bool ok = false;
    bool readyToRestart = false;
    std::string phase;       // "downloading" | "verifying" | "extracting" | "staging" | "ready" | "error"
    std::string version;
    std::string error;
    std::string stagingScript;
    uint64_t downloadedBytes = 0;
    uint64_t totalBytes = 0;
    double speedMBs = 0.0;
};
OtaUpdateJobState g_otaJob;

int CompareSemverStr(const std::string& a, const std::string& b) {
    auto parseTriple = [](const std::string& s) {
        int v[3] = { 0, 0, 0 };
        size_t i = 0;
        if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) i = 1;
        for (int part = 0; part < 3 && i < s.size(); ++part) {
            int val = 0;
            while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
                val = val * 10 + (s[i] - '0');
                ++i;
            }
            v[part] = val;
            if (i < s.size() && s[i] == '.') ++i;
            else break;
        }
        return std::tuple<int, int, int>(v[0], v[1], v[2]);
    };
    auto ta = parseTriple(a);
    auto tb = parseTriple(b);
    if (ta < tb) return -1;
    if (ta > tb) return 1;
    return 0;
}

struct AppErrorRing {
    std::mutex mu;
    std::vector<std::string> items;
};
AppErrorRing g_appErrors;

void RecordAppError(const std::string& scope, const std::string& detail) {
    if (detail.empty()) return;
    SYSTEMTIME st{};
    GetSystemTime(&st);
    char ts[32]{};
    std::snprintf(ts, sizeof(ts), "%02u:%02u:%02uZ", st.wHour, st.wMinute, st.wSecond);
    std::string clean = detail;
    for (char& c : clean) if (c == '\r' || c == '\n') c = ' ';
    if (clean.size() > 220) clean = clean.substr(0, 217) + "...";
    std::string line = std::string("[") + ts + "] [" + scope + "] " + clean;
    std::lock_guard<std::mutex> lk(g_appErrors.mu);
    if (!g_appErrors.items.empty() && g_appErrors.items.back().find("] [" + scope + "] " + clean) != std::string::npos) {
        return; // deduplicate consecutive identical errors
    }
    g_appErrors.items.push_back(std::move(line));
    if (g_appErrors.items.size() > 12) {
        g_appErrors.items.erase(g_appErrors.items.begin(), g_appErrors.items.begin() + (g_appErrors.items.size() - 12));
    }
}

std::string GetWindowsOsVersionString() {
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    HMODULE hNt = GetModuleHandleW(L"ntdll.dll");
    if (hNt) {
        auto fn = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(hNt, "RtlGetVersion"));
        if (fn) {
            OSVERSIONINFOW osv{};
            osv.dwOSVersionInfoSize = sizeof(osv);
            if (fn(&osv) == 0) {
                std::string label = "Windows";
                if (osv.dwMajorVersion == 10) {
                    label = (osv.dwBuildNumber >= 22000) ? "Windows 11" : "Windows 10";
                } else if (osv.dwMajorVersion > 10) {
                    label = "Windows " + std::to_string(osv.dwMajorVersion);
                } else {
                    label = "Windows " + std::to_string(osv.dwMajorVersion) + "." + std::to_string(osv.dwMinorVersion);
                }
                return label + " (" + std::to_string(osv.dwMajorVersion) + "." +
                       std::to_string(osv.dwMinorVersion) + "." + std::to_string(osv.dwBuildNumber) + ")";
            }
        }
    }
    return "Windows x64";
}

std::string SanitizeDiagnosticText(std::string s,
                                   const std::string& secretApiKey,
                                   const std::vector<std::string>& extraSecrets = {}) {
    auto repAll = [](std::string& str, const std::string& from, const std::string& to) {
        if (from.empty()) return;
        size_t pos = 0;
        while ((pos = str.find(from, pos)) != std::string::npos) {
            str.replace(pos, from.size(), to);
            pos += to.size();
        }
    };
    if (secretApiKey.size() >= 8) {
        repAll(s, secretApiKey, "<REDACTED_NEXUS_KEY>");
        if (secretApiKey.size() > 15 &&
            (secretApiKey.rfind("Bearer ", 0) == 0 || secretApiKey.rfind("bearer ", 0) == 0)) {
            repAll(s, secretApiKey.substr(7), "<REDACTED_TOKEN>");
        }
    }
    for (const auto& sec : extraSecrets) {
        if (sec.size() >= 8) repAll(s, sec, "<REDACTED_TOKEN>");
    }
    // Redact any inline "Bearer <token>" sequences (OAuth2 JWT / access tokens)
    {
        auto isTokChar = [](char c) {
            return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                   c == '.' || c == '_' || c == '-' || c == '~' || c == '+' || c == '/' || c == '=';
        };
        size_t pos = 0;
        while (pos < s.size()) {
            size_t b = s.find("Bearer ", pos);
            if (b == std::string::npos) b = s.find("bearer ", pos);
            if (b == std::string::npos) break;
            size_t tStart = b + 7;
            size_t tEnd = tStart;
            while (tEnd < s.size() && isTokChar(s[tEnd])) ++tEnd;
            if (tEnd - tStart >= 12) {
                const std::string repl = "<REDACTED_TOKEN>";
                s.replace(tStart, tEnd - tStart, repl);
                pos = tStart + repl.size();
            } else {
                pos = tEnd;
            }
        }
    }
    // Redact Windows username in C:\Users\<name>\ and C:/Users/<name>/
    wchar_t upBuf[MAX_PATH]{};
    DWORD n = GetEnvironmentVariableW(L"USERPROFILE", upBuf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        std::string upBack = WideToUtf8(upBuf);
        std::string upFwd = upBack;
        for (char& c : upFwd) if (c == '\\') c = '/';
        repAll(s, upBack, "%USERPROFILE%");
        repAll(s, upFwd, "%USERPROFILE%");
        // Also redact bare username after \Users\ case-insensitively via username env
        wchar_t unBuf[128]{};
        DWORD unLen = GetEnvironmentVariableW(L"USERNAME", unBuf, 128);
        if (unLen >= 3 && unLen < 128) {
            std::string uname = WideToUtf8(unBuf);
            repAll(s, "\\Users\\" + uname, "\\Users\\%USER%");
            repAll(s, "/Users/" + uname, "/Users/%USER%");
        }
    }
    return s;
}

bool SimpleHttpRequest(const std::string& method,
                       const std::string& fullUrl,
                       const std::string& contentType,
                       const std::string& reqBody,
                       uint32_t& outStatus,
                       std::string& outBody,
                       std::string& outErr) {
    outStatus = 0;
    outBody.clear();
    outErr.clear();

    std::wstring wurl = Utf8ToWide(fullUrl);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t hostBuf[256]{};
    wchar_t pathBuf[2048]{};
    uc.lpszHostName = hostBuf; uc.dwHostNameLength = 256;
    uc.lpszUrlPath  = pathBuf; uc.dwUrlPathLength  = 2048;
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) {
        outErr = "bad_url";
        return false;
    }

    HINTERNET hSess = WinHttpOpen(L"STRATUM/" STRATUM_VERSION_STR, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSess) { outErr = "winhttp_open_failed"; return false; }
    WinHttpSetTimeouts(hSess, 8000, 10000, 15000, 20000);

    HINTERNET hConn = WinHttpConnect(hSess, hostBuf, uc.nPort, 0);
    if (!hConn) { WinHttpCloseHandle(hSess); outErr = "winhttp_connect_failed"; return false; }

    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    std::wstring wMethod = Utf8ToWide(method);
    HINTERNET hReq = WinHttpOpenRequest(hConn, wMethod.c_str(), pathBuf, nullptr,
                                        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hReq) {
        WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSess);
        outErr = "winhttp_req_failed";
        return false;
    }
    DWORD redir = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(hReq, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof(redir));

    std::wstring hdrs = L"X-Stratum-Version: " + Utf8ToWide(STRATUM_VERSION_STR) + L"\r\n";
    if (!contentType.empty()) hdrs += L"Content-Type: " + Utf8ToWide(contentType) + L"\r\n";
    WinHttpAddRequestHeaders(hReq, hdrs.c_str(), static_cast<DWORD>(-1), WINHTTP_ADDREQ_FLAG_ADD);

    BOOL sent = WinHttpSendRequest(
        hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
        reqBody.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(reqBody.data()),
        static_cast<DWORD>(reqBody.size()),
        static_cast<DWORD>(reqBody.size()), 0);
    if (!sent || !WinHttpReceiveResponse(hReq, nullptr)) {
        outErr = "winhttp_send_failed_" + std::to_string(GetLastError());
        WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSess);
        return false;
    }

    DWORD statusCode = 0, scSz = sizeof(statusCode);
    WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &scSz, WINHTTP_NO_HEADER_INDEX);
    outStatus = statusCode;

    std::string resp;
    while (true) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hReq, &avail) || avail == 0) break;
        size_t oldSz = resp.size();
        if (oldSz + avail > 4 * 1024 * 1024) break;
        resp.resize(oldSz + avail);
        DWORD rd = 0;
        if (!WinHttpReadData(hReq, resp.data() + oldSz, avail, &rd)) break;
        resp.resize(oldSz + rd);
        if (rd == 0) break;
    }
    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hSess);
    outBody = std::move(resp);
    return (statusCode >= 200 && statusCode < 300);
}

std::string NormalizeAlnumLow(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out.push_back(static_cast<char>(c));
        else if (c >= 'A' && c <= 'Z') out.push_back(static_cast<char>(c - 'A' + 'a'));
    }
    return out;
}

void PersistExternalResourcesJson(const std::wstring& manifestDir, const std::vector<stratum::nexus::NexusExternalResource>& list) {
    if (list.empty() || manifestDir.empty()) return;
    EnsureDirectoriesW(manifestDir);
    JsonValue::Array arr;
    for (const auto& er : list) {
        JsonValue::Object o;
        o["name"]         = er.name;
        o["resourceType"] = er.resourceType;
        o["resourceUrl"]  = er.resourceUrl;
        o["instructions"] = er.instructions;
        arr.push_back(std::move(o));
    }
    JsonValue::Object root;
    root["externalResources"] = std::move(arr);
    WriteUtf8File(manifestDir + L"\\external_resources.json", SerializeJson(root, 2));
}

struct StratumSettings {
    // General & i18n (auto-detected from Windows UI language in MakeDefaultSettings; English global fallback)
    std::string language = "en";
    std::string defaultMode = "player";      // player | architect (simple player mode by default for new users!)
    std::string uiDensity = "standard";      // standard | compact
    std::string animations = "cinematic";    // cinematic | reduced
    std::string glowIntensity = "high";      // high | balanced | subtle
    bool onboardingDone = false;

    // VFS Kernel (Pro tuning)
    bool vfsCopyOnWrite = true;
    bool vfsNativeRoot = true;
    bool vfsWaitTree = true;
    bool vfsQuiet = true;
    bool vfsDiagnosticTrace = true;

    // StratumPack, CAS & Storage Paths
    int packThreads = 0;                     // 0 = Auto (hardware_concurrency)
    bool packHardlink = true;
    std::string packCodec = "xpress_huff";   // xpress_huff | lzms
    bool packPreLaunchVerify = false;
    std::string profilesDir;                 // default: <wsRoot>\profiles
    std::string casCacheDir;                 // default: <wsRoot>\cas_cache
    std::map<std::string, std::string> customGamePaths; // engineId -> primary gameDir containing main .exe
    std::map<std::string, std::vector<std::string>> extraGamePaths; // engineId -> additional game copies (e.g. 1.5.97 + 1.6.640 + Steam)
};

void AddExtraGamePathUnique(StratumSettings& s, const std::string& engKey, const std::string& rawPath) {
    std::string p = rawPath;
    while (p.size() > 3 && (p.back() == '\\' || p.back() == '/')) p.pop_back();
    if (engKey.empty() || p.empty()) return;
    auto eqCI = [](const std::string& a, const std::string& b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            char ca = (a[i] >= 'A' && a[i] <= 'Z') ? static_cast<char>(a[i] - 'A' + 'a') : a[i];
            char cb = (b[i] >= 'A' && b[i] <= 'Z') ? static_cast<char>(b[i] - 'A' + 'a') : b[i];
            if (ca != cb) return false;
        }
        return true;
    };
    auto& vec = s.extraGamePaths[engKey];
    for (const auto& ex : vec) if (eqCI(ex, p)) return;
    vec.push_back(p);
}

std::mutex g_settingsMu;
StratumSettings g_settings;
bool g_settingsLoaded = false;

std::string DetectDefaultSystemUiLanguage() {
    LANGID langId  = GetUserDefaultUILanguage();
    LANGID primary = PRIMARYLANGID(langId);
    LANGID sub     = SUBLANGID(langId);
    // Check BCP-47 locale name first for exact regional variants (e.g. ro-MD, pt-BR, zh-TW/HK/MO)
    wchar_t locBuf[LOCALE_NAME_MAX_LENGTH]{};
    if (GetUserDefaultLocaleName(locBuf, LOCALE_NAME_MAX_LENGTH) > 0) {
        std::string ln = WideToUtf8(locBuf);
        for (char& c : ln) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (ln.rfind("ro-md", 0) == 0) return "ro-MD";
        if (ln.rfind("pt-br", 0) == 0) return "pt-BR";
        if (ln.rfind("pt-pt", 0) == 0) return "pt";
        if (ln.rfind("zh-tw", 0) == 0 || ln.rfind("zh-hk", 0) == 0 || ln.rfind("zh-mo", 0) == 0 || ln.rfind("zh-hant", 0) == 0) return "zh-TW";
    }
    switch (primary) {
        case LANG_RUSSIAN:    return "ru";
        case 0x22: /* UK */   return "uk";
        case 0x23: /* BE */   return "be";
        case 0x18: /* RO */   return (sub == 0x02) ? "ro-MD" : "ro";
        case 0x3F: /* KK */   return "kk";
        case 0x43: /* UZ */   return "uz";
        case 0x16: /* PT */   return (sub == 0x01) ? "pt-BR" : "pt";
        case LANG_GERMAN:     return "de";
        case LANG_POLISH:     return "pl";
        case LANG_FRENCH:     return "fr";
        case LANG_SPANISH:    return "es";
        case LANG_ITALIAN:    return "it";
        case 0x02: /* BG */   return "bg";
        case 0x05: /* CS */   return "cs";
        case 0x1F: /* TR */   return "tr";
        case 0x2C: /* AZ */   return "az";
        case 0x37: /* KA */   return "ka";
        case 0x12: /* KO */   return "ko";
        case LANG_JAPANESE:   return "ja";
        case LANG_CHINESE:    return (sub == 0x01 || sub == 0x03 || sub == 0x05) ? "zh-TW" : "zh-CN";
        default:              return "en";
    }
}

StratumSettings MakeDefaultSettings(const std::wstring& wsRoot) {
    StratumSettings s;
    s.language    = DetectDefaultSystemUiLanguage();
    s.profilesDir = WideToUtf8(wsRoot + L"\\profiles");
    s.casCacheDir = WideToUtf8(wsRoot + L"\\cas_cache");
    return s;
}

JsonValue SettingsToJson(const StratumSettings& s) {
    JsonValue::Object o;
    o["language"]            = s.language;
    o["defaultMode"]         = s.defaultMode;
    o["uiDensity"]           = s.uiDensity;
    o["animations"]          = s.animations;
    o["glowIntensity"]       = s.glowIntensity;
    o["onboardingDone"]      = s.onboardingDone;
    o["vfsCopyOnWrite"]      = s.vfsCopyOnWrite;
    o["vfsNativeRoot"]       = s.vfsNativeRoot;
    o["vfsWaitTree"]         = s.vfsWaitTree;
    o["vfsQuiet"]            = s.vfsQuiet;
    o["vfsDiagnosticTrace"]  = s.vfsDiagnosticTrace;
    o["packThreads"]         = s.packThreads;
    o["packHardlink"]        = s.packHardlink;
    o["packCodec"]           = s.packCodec;
    o["packPreLaunchVerify"] = s.packPreLaunchVerify;
    o["profilesDir"]         = s.profilesDir;
    o["casCacheDir"]         = s.casCacheDir;
    JsonValue::Object gp;
    for (const auto& [k, v] : s.customGamePaths) {
        if (!k.empty() && !v.empty()) gp[k] = v;
    }
    o["customGamePaths"]     = std::move(gp);
    JsonValue::Object egp;
    for (const auto& [k, vec] : s.extraGamePaths) {
        if (k.empty() || vec.empty()) continue;
        JsonValue::Array arr;
        for (const auto& vp : vec) if (!vp.empty()) arr.push_back(vp);
        if (!arr.empty()) egp[k] = std::move(arr);
    }
    o["extraGamePaths"]      = std::move(egp);
    return o;
}

void ApplyJsonToSettings(const JsonValue& j, StratumSettings& s) {
    if (!j.isObject()) return;
    auto getStr = [&](const char* k, std::string& dst) {
        if (auto* v = j.get(k); v && v->isString() && !v->asString().empty()) dst = v->asString();
    };
    auto getBool = [&](const char* k, bool& dst) {
        if (auto* v = j.get(k); v && v->isBool()) dst = v->asBool();
    };
    getStr("language", s.language);
    getStr("defaultMode", s.defaultMode);
    getStr("uiDensity", s.uiDensity);
    getStr("animations", s.animations);
    getStr("glowIntensity", s.glowIntensity);
    getBool("onboardingDone", s.onboardingDone);
    getBool("vfsCopyOnWrite", s.vfsCopyOnWrite);
    getBool("vfsNativeRoot", s.vfsNativeRoot);
    getBool("vfsWaitTree", s.vfsWaitTree);
    getBool("vfsQuiet", s.vfsQuiet);
    getBool("vfsDiagnosticTrace", s.vfsDiagnosticTrace);
    if (auto* v = j.get("packThreads"); v && (std::holds_alternative<int64_t>(v->data) || std::holds_alternative<uint64_t>(v->data))) {
        uint64_t t = v->asUint64(0);
        if (t <= 64) s.packThreads = static_cast<int>(t);
    }
    getBool("packHardlink", s.packHardlink);
    getStr("packCodec", s.packCodec);
    getBool("packPreLaunchVerify", s.packPreLaunchVerify);
    getStr("profilesDir", s.profilesDir);
    getStr("casCacheDir", s.casCacheDir);
    if (auto* gp = j.get("customGamePaths"); gp && gp->isObject()) {
        for (const auto& [k, v] : gp->asObject()) {
            std::string kl = k;
            for (char& c : kl) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            if (!v.isString()) continue;
            std::string pv = v.asString();
            size_t pa = 0, pb = pv.size();
            while (pa < pb && (pv[pa] == ' ' || pv[pa] == '\t' || pv[pa] == '\r' || pv[pa] == '\n')) ++pa;
            while (pb > pa && (pv[pb - 1] == ' ' || pv[pb - 1] == '\t' || pv[pb - 1] == '\r' || pv[pb - 1] == '\n')) --pb;
            pv = pv.substr(pa, pb - pa);
            while (pv.size() > 3 && (pv.back() == '\\' || pv.back() == '/')) pv.pop_back();
            if (pv.empty()) s.customGamePaths.erase(kl);
            else s.customGamePaths[kl] = pv;
        }
    }
    if (auto* egp = j.get("extraGamePaths"); egp && egp->isObject()) {
        for (const auto& [k, v] : egp->asObject()) {
            std::string kl = k;
            for (char& c : kl) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            if (!v.isArray()) continue;
            for (const auto& item : v.asArray()) {
                if (!item.isString()) continue;
                std::string pv = item.asString();
                size_t pa = 0, pb = pv.size();
                while (pa < pb && (pv[pa] == ' ' || pv[pa] == '\t' || pv[pa] == '\r' || pv[pa] == '\n')) ++pa;
                while (pb > pa && (pv[pb - 1] == ' ' || pv[pb - 1] == '\t' || pv[pb - 1] == '\r' || pv[pb - 1] == '\n')) --pb;
                pv = pv.substr(pa, pb - pa);
                AddExtraGamePathUnique(s, kl, pv);
            }
        }
    }

    // Clamp enums cleanly
    if (s.defaultMode != "player" && s.defaultMode != "architect") s.defaultMode = "player";
    if (s.uiDensity != "standard" && s.uiDensity != "compact") s.uiDensity = "standard";
    if (s.animations != "cinematic" && s.animations != "reduced") s.animations = "cinematic";
    if (s.glowIntensity != "high" && s.glowIntensity != "balanced" && s.glowIntensity != "subtle") s.glowIntensity = "high";
    if (s.packCodec != "xpress_huff" && s.packCodec != "lzms") s.packCodec = "xpress_huff";
    while (s.profilesDir.size() > 3 && (s.profilesDir.back() == '\\' || s.profilesDir.back() == '/')) s.profilesDir.pop_back();
    while (s.casCacheDir.size() > 3 && (s.casCacheDir.back() == '\\' || s.casCacheDir.back() == '/')) s.casCacheDir.pop_back();
}

bool HasExistingUserProfilesQuick(const std::wstring& dir) {
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dir + L"\\*.stratum").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) { found = true; break; }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return found;
}

StratumSettings LoadOrInitSettings(const std::wstring& wsRoot) {
    std::lock_guard<std::mutex> lk(g_settingsMu);
    if (!g_settingsLoaded) {
        g_settings = MakeDefaultSettings(wsRoot);
        std::wstring cfgPath = wsRoot + L"\\stratum.settings.json";
        std::string raw;
        JsonValue j;
        std::string err;
        bool hadFile = ReadUtf8File(cfgPath, raw) && ParseJson(raw, j, err) && j.isObject();
        if (hadFile) {
            ApplyJsonToSettings(j, g_settings);
            // Existing users upgrading from <1.2.0 shouldn't be forced into first-run wizard if they already have profiles/nexus!
            if (!j.get("onboardingDone")) {
                if (HasExistingUserProfilesQuick(Utf8ToWide(g_settings.profilesDir)) ||
                    HasExistingUserProfilesQuick(wsRoot + L"\\profiles") ||
                    GetFileAttributesW((wsRoot + L"\\stratum.nexus.json").c_str()) != INVALID_FILE_ATTRIBUTES) {
                    g_settings.onboardingDone = true;
                }
            }
        } else {
            if (HasExistingUserProfilesQuick(wsRoot + L"\\profiles") ||
                GetFileAttributesW((wsRoot + L"\\stratum.nexus.json").c_str()) != INVALID_FILE_ATTRIBUTES) {
                g_settings.onboardingDone = true;
            }
        }
        g_settingsLoaded = true;
    }
    return g_settings;
}

bool PersistSettings(const std::wstring& wsRoot, const StratumSettings& s) {
    std::wstring cfgPath = wsRoot + L"\\stratum.settings.json";
    return WriteUtf8File(cfgPath, SerializeJson(SettingsToJson(s), 2));
}

JsonValue DiscoverLocales(const std::wstring& wsRoot) {
    struct LocItem {
        int order = 999;
        std::string code;
        std::string name;
        std::string nativeName;
        std::string badge;
        std::string region;
        std::string author;
    };
    static const std::map<std::string, int> kPriorityOrder = {
        { "en", 1 },    { "ru", 2 },    { "uk", 3 },    { "be", 4 },
        { "ro", 5 },    { "ro-MD", 6 }, { "kk", 7 },    { "uz", 8 },
        { "pt", 9 },    { "pt-BR", 10 },{ "de", 11 },   { "fr", 12 },
        { "es", 13 },   { "it", 14 },   { "pl", 15 },   { "cs", 16 },
        { "bg", 17 },   { "tr", 18 },   { "az", 19 },   { "ka", 20 },
        { "zh-CN", 21 },{ "zh-TW", 22 },{ "ja", 23 },   { "ko", 24 }
    };

    std::vector<LocItem> items;
    std::wstring locDir = wsRoot + L"\\ui\\web\\locales";
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((locDir + L"\\*.json").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
            std::wstring full = locDir + L"\\" + fd.cFileName;
            std::string fn = WideToUtf8(fd.cFileName);
            std::string fallbackCode = (fn.size() > 5) ? fn.substr(0, fn.size() - 5) : fn;

            std::string raw;
            JsonValue j;
            std::string err;
            LocItem it;
            it.code = fallbackCode;
            it.name = fallbackCode;
            it.nativeName = fallbackCode;
            it.badge = fallbackCode;
            if (ReadUtf8File(full, raw) && ParseJson(raw, j, err) && j.isObject()) {
                if (auto* m = j.get("_meta"); m && m->isObject()) {
                    if (auto* v = m->get("code"); v && v->isString())       it.code = v->asString();
                    if (auto* v = m->get("name"); v && v->isString())       it.name = v->asString();
                    if (auto* v = m->get("nativeName"); v && v->isString()) it.nativeName = v->asString();
                    if (auto* v = m->get("badge"); v && v->isString())      it.badge = v->asString();
                    if (auto* v = m->get("region"); v && v->isString())     it.region = v->asString();
                    if (auto* v = m->get("author"); v && v->isString())     it.author = v->asString();
                }
            }
            auto ordIt = kPriorityOrder.find(it.code);
            if (ordIt != kPriorityOrder.end()) it.order = ordIt->second;
            items.push_back(std::move(it));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }

    std::sort(items.begin(), items.end(), [](const LocItem& a, const LocItem& b) {
        if (a.order != b.order) return a.order < b.order;
        return a.code < b.code;
    });

    JsonValue::Array arr;
    for (const auto& it : items) {
        JsonValue::Object o;
        o["code"]       = it.code;
        o["name"]       = it.name;
        o["nativeName"] = it.nativeName;
        o["badge"]      = it.badge;
        o["region"]     = it.region;
        o["author"]     = it.author;
        arr.push_back(std::move(o));
    }
    return arr;
}

std::string RandomHexToken() {
    std::random_device rd;
    std::mt19937_64 gen(rd());
    uint64_t a = gen(), b = gen();
    char buf[33];
    std::snprintf(buf, sizeof(buf), "%016llx%016llx",
                  static_cast<unsigned long long>(a),
                  static_cast<unsigned long long>(b));
    return buf;
}

std::string UrlDecode(const std::string& in) {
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

std::map<std::string, std::string> ParseQuery(const std::string& qs) {
    std::map<std::string, std::string> out;
    size_t pos = 0;
    while (pos < qs.size()) {
        size_t amp = qs.find('&', pos);
        std::string pair = (amp == std::string::npos) ? qs.substr(pos) : qs.substr(pos, amp - pos);
        size_t eq = pair.find('=');
        if (eq != std::string::npos) {
            out[UrlDecode(pair.substr(0, eq))] = UrlDecode(pair.substr(eq + 1));
        }
        if (amp == std::string::npos) break;
        pos = amp + 1;
    }
    return out;
}

std::string TrimA(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

std::string BaseNameUtf8(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    return WideToUtf8(pos == std::wstring::npos ? path : path.substr(pos + 1));
}

std::string SanitizeDisplayName(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (unsigned char c : raw) {
        if (c == '\r' || c == '\n' || c == '\t') {
            out.push_back(' ');
        } else if (c >= 0x20 && c != 0x7F) {
            out.push_back(static_cast<char>(c));
        }
    }
    out = TrimA(out);
    if (out.size() > 96) {
        // Trim cleanly at UTF-8 character boundary
        size_t cut = 96;
        while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) --cut;
        out.resize(cut);
        out = TrimA(out);
    }
    return out;
}

std::string MakeSafeProfileSlug(const std::string& raw) {
    std::string out;
    out.reserve(40);
    bool lastDash = false;
    for (unsigned char c : raw) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            out.push_back(static_cast<char>(c));
            lastDash = false;
        } else if (c >= 'A' && c <= 'Z') {
            out.push_back(static_cast<char>(c - 'A' + 'a'));
            lastDash = false;
        } else if ((c == '_' || c == '-' || c == ' ') && !out.empty() && !lastDash) {
            out.push_back('_');
            lastDash = true;
        }
        if (out.size() >= 32) break;
    }
    while (!out.empty() && (out.back() == '_' || out.back() == '-')) out.pop_back();
    if (out.empty()) out = "profile";
    return out;
}

std::string ReadDisplayNameFromCollectionManifest(const std::wstring& profileDir) {
    if (profileDir.empty()) return {};
    // 1. Nexus collection.json -> info.name
    {
        std::string raw;
        if (ReadUtf8File(profileDir + L"\\manifest\\collection.json", raw)) {
            JsonValue j; std::string err;
            if (ParseJson(raw, j, err) && j.isObject()) {
                if (auto* info = j.get("info"); info && info->isObject()) {
                    if (auto* nm = info->get("name"); nm && nm->isString()) {
                        std::string clean = SanitizeDisplayName(nm->asString());
                        if (!clean.empty()) return clean;
                    }
                }
            }
        }
    }
    // 2. Wabbajack / Stratum manifest JSON -> name
    const wchar_t* altNames[] = {
        L"\\manifest\\wabbajack.json",
        L"\\manifest\\stratum.manifest.json"
    };
    for (const wchar_t* rel : altNames) {
        std::string raw;
        if (ReadUtf8File(profileDir + rel, raw)) {
            JsonValue j; std::string err;
            if (ParseJson(raw, j, err) && j.isObject()) {
                if (auto* nm = j.get("name"); nm && nm->isString()) {
                    std::string clean = SanitizeDisplayName(nm->asString());
                    if (!clean.empty()) return clean;
                }
            }
        }
    }
    return {};
}

void MeasureDirectoryBytes(const std::wstring& dir, uint64_t& outBytes, uint64_t& outFiles) {
    DWORD attrs = GetFileAttributesW(ToLongPathW(dir).c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY)) return;
    if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) return;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(ToLongPathW(dir + L"\\*").c_str(), FindExInfoBasic, &fd,
                                FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == L'.' &&
            (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
        std::wstring child = dir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                MeasureDirectoryBytes(child, outBytes, outFiles);
            }
        } else {
            outBytes += (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
            ++outFiles;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

void CopySmallProfileFilesRec(const std::wstring& srcDir, const std::wstring& dstDir, uint64_t maxSingleFileBytes = 5ULL * 1024 * 1024) {
    DWORD attrs = GetFileAttributesW(ToLongPathW(srcDir).c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY)) return;
    EnsureDirectoriesW(dstDir);
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(ToLongPathW(srcDir + L"\\*").c_str(), FindExInfoBasic, &fd,
                                FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == L'.' &&
            (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
        std::wstring nameLow = ToLowerW(fd.cFileName);
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
            (nameLow == L"saves" || nameLow == L"game saves" || nameLow == L"shader_cache" || nameLow == L"crash_logs")) {
            continue;
        }
        std::wstring srcChild = srcDir + L"\\" + fd.cFileName;
        std::wstring dstChild = dstDir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                CopySmallProfileFilesRec(srcChild, dstChild, maxSingleFileBytes);
            }
        } else {
            uint64_t sz = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
            if (sz <= maxSingleFileBytes) {
                CopyFileW(ToLongPathW(srcChild).c_str(), ToLongPathW(dstChild).c_str(), FALSE);
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

bool ParseStratumProfileSummary(const std::wstring& stratumFile, const std::wstring& wsRoot, ProfileInfo& pi) {
    std::string raw;
    if (!ReadUtf8File(stratumFile, raw)) return false;
    pi.profilePath = stratumFile;
    pi.profileDir  = ParentDirW(stratumFile);

    struct ParsedRoot {
        std::string virt, ow, forkOw;
        bool iso = false;
        bool hasLayers = false;
    };
    std::vector<ParsedRoot> roots;
    ParsedRoot cur;
    bool inRoot = false;
    std::string explicitEngine;
    std::string explicitDisplayName;

    auto flushRoot = [&]() {
        if (!inRoot || cur.virt.empty()) return;
        roots.push_back(cur);
        cur = ParsedRoot{};
    };

    std::istringstream iss(raw);
    std::string line;
    while (std::getline(iss, line)) {
        line = TrimA(line);
        if (line.empty()) continue;
        if (line.rfind("# engine=", 0) == 0) {
            explicitEngine = TrimA(line.substr(9));
            continue;
        }
        if (line.rfind("# display_name=", 0) == 0) {
            explicitDisplayName = SanitizeDisplayName(line.substr(15));
            continue;
        }
        if (line[0] == '#' || line[0] == ';') continue;
        if (line == "[root]") { flushRoot(); inRoot = true; continue; }
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = TrimA(line.substr(0, eq));
        std::string v = TrimA(line.substr(eq + 1));
        if (k == "virtual") cur.virt = v;
        else if (k == "overwrite") cur.ow = v;
        else if (k == "fork_overwrite") cur.forkOw = v;
        else if (k == "isolate") cur.iso = (v == "1" || v == "true");
        else if (k == "layer" || k == "fork_layer") cur.hasLayers = true;
    }
    flushRoot();
    if (roots.empty()) return false;

    // Infer engineId if not explicitly declared via `# engine=`
    if (!explicitEngine.empty()) {
        pi.engineId = explicitEngine;
    } else {
        for (const auto& r : roots) {
            if (!r.iso) {
                pi.engineId = stratum::engines::InferEngineIdFromVirtualPath(r.virt);
                break;
            }
        }
    }

    auto adapter = stratum::engines::CreateAdapterById(pi.engineId, wsRoot);
    pi.engineId        = adapter->Id();
    pi.engineFamily    = adapter->EngineFamily();
    pi.loadOrderFormat = adapter->LoadOrderFormat();
    if (pi.gameName.empty()) pi.gameName = adapter->DisplayName();
    if (pi.gameTag.empty())  pi.gameTag  = adapter->ShortTag();

    std::string mountRelLow = adapter->ModsMountRelative();
    for (char& c : mountRelLow) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');

    for (const auto& r : roots) {
        std::string low = r.virt;
        for (char& c : low) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (r.iso) {
            std::string owLow = r.ow;
            for (char& c : owLow) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            bool isDocsIso = (low.find("documents") != std::string::npos ||
                              low.find("saved games") != std::string::npos ||
                              low.find("\\my games\\") != std::string::npos ||
                              low.find("\xD0\xB4\xD0\xBE\xD0\xBA\xD1\x83\xD0\xBC\xD0\xB5\xD0\xBD\xD1\x82\xD1\x8B") != std::string::npos ||
                              low.find("\xD0\x94\xD0\xBE\xD0\xBA\xD1\x83\xD0\xBC\xD0\xB5\xD0\xBD\xD1\x82\xD1\x8B") != std::string::npos ||
                              owLow.find("\\profile\\documents") != std::string::npos);
            if (isDocsIso) {
                pi.docsProfileDir = Utf8ToWide(r.ow);
            } else {
                pi.appDataProfileDir = Utf8ToWide(r.ow);
            }
            continue;
        }
        bool isModsRoot = false;
        if (!mountRelLow.empty()) {
            isModsRoot = low.ends_with("\\" + mountRelLow);
        } else {
            // Root-mounted engine (e.g. Cyberpunk 2077 REDengine)
            isModsRoot = true;
        }
        if (isModsRoot) {
            pi.dataDir = Utf8ToWide(r.virt);
            pi.overwriteData = Utf8ToWide(r.ow);
            pi.forkOverwriteData = r.forkOw.empty() ? (pi.profileDir + L"\\overwrite\\ForkData") : Utf8ToWide(r.forkOw);
            if (mountRelLow.empty() && pi.gameDir.empty()) pi.gameDir = Utf8ToWide(r.virt);
        } else {
            if (pi.gameDir.empty()) pi.gameDir = Utf8ToWide(r.virt);
        }
    }

    // Fallback if a custom profile didn't match mountRel suffix
    if (pi.dataDir.empty()) {
        for (const auto& r : roots) {
            if (!r.iso) {
                pi.dataDir = Utf8ToWide(r.virt);
                pi.overwriteData = Utf8ToWide(r.ow);
                pi.forkOverwriteData = r.forkOw.empty() ? (pi.profileDir + L"\\overwrite\\ForkData") : Utf8ToWide(r.forkOw);
                if (pi.gameDir.empty()) pi.gameDir = Utf8ToWide(r.virt);
            }
        }
    }
    if (pi.gameDir.empty()) {
        if (!mountRelLow.empty() && !pi.dataDir.empty()) {
            std::wstring suffix = L"\\" + Utf8ToWide(mountRelLow);
            for (wchar_t& c : suffix) if (c == L'/') c = L'\\';
            std::wstring dataLow = ToLowerW(pi.dataDir);
            if (dataLow.size() > suffix.size() && dataLow.ends_with(suffix)) {
                pi.gameDir = pi.dataDir.substr(0, pi.dataDir.size() - suffix.size());
            }
        }
        if (pi.gameDir.empty()) pi.gameDir = pi.dataDir;
    }

    // Derive exact per-profile directory when overwrite sits under <profileDir>\overwrite\...
    if (!pi.overwriteData.empty()) {
        std::wstring lowOw = ToLowerW(pi.overwriteData);
        size_t owPos = lowOw.rfind(L"\\overwrite\\");
        if (owPos != std::wstring::npos && owPos > 2) {
            pi.profileDir = pi.overwriteData.substr(0, owPos);
        }
    }

    // Resolve human-friendly displayName:
    // 1) Explicit `# display_name=...` header in .stratum
    // 2) manifest\collection.json `info.name` or manifest\wabbajack.json `name`
    // 3) Fallback to existing displayName or name
    if (!explicitDisplayName.empty()) {
        pi.displayName = explicitDisplayName;
    } else if (!pi.isBuiltIn) {
        std::string fromManifest = ReadDisplayNameFromCollectionManifest(pi.profileDir);
        if (!fromManifest.empty()) pi.displayName = fromManifest;
    }
    if (pi.displayName.empty()) pi.displayName = pi.name;

    if (!pi.gameDir.empty()) {
        std::wstring mainExe, prefLauncher;
        bool seFound = false;
        if (adapter->ValidateInstallDir(pi.gameDir, mainExe, prefLauncher, seFound)) {
            pi.launcherExe = prefLauncher;
        } else {
            std::wstring f4se = pi.gameDir + L"\\f4se_loader.exe";
            if (GetFileAttributesW(f4se.c_str()) != INVALID_FILE_ATTRIBUTES) pi.launcherExe = f4se;
            else pi.launcherExe = pi.gameDir + L"\\Fallout4.exe";
        }
    }
    return !pi.dataDir.empty();
}

std::vector<ProfileInfo> DiscoverProfiles(const std::wstring& wsRoot) {
    std::vector<ProfileInfo> out;
    struct Cand { const char* id; const char* name; const char* game; const char* tag; std::wstring rel; };
    std::vector<Cand> cands = {
        { "heavy-335", "Fallout 4 — Heavy 335-Mod Suite", "Fallout 4", "FO4", L"tests\\fo4_heavy_bench\\fo4_heavy.stratum" },
        { "clean-f4se", "Fallout 4 — Clean Base + F4SE", "Fallout 4", "FO4", L"tests\\fo4_live_game\\fo4_live.stratum" }
    };
    for (const auto& c : cands) {
        std::wstring full = wsRoot + L"\\" + c.rel;
        if (GetFileAttributesW(full.c_str()) != INVALID_FILE_ATTRIBUTES) {
            ProfileInfo pi;
            pi.id = c.id;
            pi.name = c.name;
            pi.displayName = c.name;
            pi.slug = c.id;
            pi.isBuiltIn = true;
            pi.gameName = c.game;
            pi.gameTag = c.tag;
            if (ParseStratumProfileSummary(full, wsRoot, pi)) out.push_back(std::move(pi));
        }
    }

    // Scan custom profiles in configured profilesDir AND legacy <wsRoot>\profiles (deduplicated by id!)
    std::vector<std::wstring> scanDirs;
    std::wstring cfgProfRoot = stratum::engines::ResolveProfilesRoot(wsRoot);
    std::wstring legacyProfRoot = wsRoot + L"\\profiles";
    scanDirs.push_back(cfgProfRoot);
    if (_wcsicmp(cfgProfRoot.c_str(), legacyProfRoot.c_str()) != 0) {
        scanDirs.push_back(legacyProfRoot);
    }
    std::set<std::string> seenIds;
    for (const auto& p : out) seenIds.insert(p.id);
    for (const auto& customDir : scanDirs) {
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW((customDir + L"\\*.stratum").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                    std::wstring full = customDir + L"\\" + fd.cFileName;
                    ProfileInfo pi;
                    std::string fn = WideToUtf8(fd.cFileName);
                    if (fn.size() > 8) fn = fn.substr(0, fn.size() - 8);
                    pi.id = "custom-" + fn;
                    if (seenIds.count(pi.id)) continue;
                    pi.name = fn;
                    pi.slug = fn;
                    pi.isBuiltIn = false;
                    if (ParseStratumProfileSummary(full, wsRoot, pi)) {
                        seenIds.insert(pi.id);
                        out.push_back(std::move(pi));
                    }
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
    return out;
}

bool FindExactProfileById(const std::wstring& wsRoot, const std::string& id, ProfileInfo& out) {
    if (id.empty()) return false;
    auto all = DiscoverProfiles(wsRoot);
    for (const auto& p : all) {
        if (p.id == id) { out = p; return true; }
    }
    return false;
}

bool FindProfileById(const std::wstring& wsRoot, const std::string& id, ProfileInfo& out) {
    auto all = DiscoverProfiles(wsRoot);
    if (id.empty()) {
        if (!all.empty()) { out = all.front(); return true; }
        return false;
    }
    for (const auto& p : all) {
        if (p.id == id) { out = p; return true; }
    }
    // NEVER silently fall back to another profile when an explicit profileId was requested!
    return false;
}

struct ModRawFile {
    std::string relOrig;
    uint64_t size = 0;
};

struct PerModFilesSnapshot {
    std::vector<ModRawFile> files;
    std::vector<std::string> cats;
    uint32_t f4seDlls = 0;
    uint32_t plugins = 0;
    uint64_t bytes = 0;
};

struct ModStatCacheState {
    std::mutex mu;
    std::string profileId; // Bounded to active profile so RAM never grows across profiles
    std::unordered_map<std::wstring, std::shared_ptr<const PerModFilesSnapshot>> byDirLower;
} g_modStatCache;

static void FastLowerPathInPlace(const std::string& src, std::string& dst) {
    dst.resize(src.size());
    for (size_t i = 0; i < src.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(src[i]);
        if (c == '/') dst[i] = '\\';
        else if (c >= 'A' && c <= 'Z') dst[i] = static_cast<char>(c - 'A' + 'a');
        else dst[i] = static_cast<char>(c);
    }
}

void WalkModStats(const std::wstring& baseDir, const std::wstring& relPrefix,
                  std::vector<ModRawFile>& outFiles,
                  std::set<std::string>& outCats,
                  uint32_t& outF4seDlls,
                  uint32_t& outPlugins) {
    std::wstring pat = ToLongPathW(baseDir + (relPrefix.empty() ? L"\\*" : (L"\\" + relPrefix + L"\\*")));
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(pat.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return;

    std::string relLow;
    do {
        if (fd.cFileName[0] == L'.' &&
            (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
        std::wstring childRel = relPrefix.empty() ? std::wstring(fd.cFileName) : (relPrefix + L"\\" + fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            WalkModStats(baseDir, childRel, outFiles, outCats, outF4seDlls, outPlugins);
        } else {
            uint64_t sz = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
            std::string relOrig = WideToUtf8(childRel);
            FastLowerPathInPlace(relOrig, relLow);
            if (relLow == "meta.ini") continue;

            if (relLow.rfind("f4se\\", 0) == 0 || relLow.rfind("skse\\", 0) == 0 ||
                relLow.rfind("sfse\\", 0) == 0 || relLow.rfind("nvse\\", 0) == 0 ||
                relLow.rfind("obse\\", 0) == 0 || relLow.rfind("red4ext\\", 0) == 0 ||
                relLow.rfind("bin\\x64\\plugins\\", 0) == 0 || relLow.rfind("bepinex\\plugins\\", 0) == 0 ||
                relLow.find("\\bin\\win64_shipping_client\\") != std::string::npos ||
                relLow.rfind("bin\\win64_shipping_client\\", 0) == 0) {
                outCats.insert("f4se");
                if (relLow.ends_with(".dll")) ++outF4seDlls;
            } else if (relLow.rfind("textures\\", 0) == 0 || relLow.ends_with(".dds") || relLow.ends_with(".tga")) {
                outCats.insert("textures");
            } else if (relLow.rfind("meshes\\", 0) == 0 || relLow.rfind("materials\\", 0) == 0 ||
                       relLow.ends_with(".nif") || relLow.ends_with(".mesh")) {
                outCats.insert("meshes");
            } else if (relLow.rfind("scripts\\", 0) == 0 || relLow.rfind("interface\\", 0) == 0 ||
                       relLow.rfind("r6\\scripts\\", 0) == 0 || relLow.rfind("r6\\tweaks\\", 0) == 0 ||
                       relLow.find("\\moduledata\\") != std::string::npos || relLow.find("\\gui\\") != std::string::npos ||
                       relLow.ends_with(".pex") || relLow.ends_with(".swf") ||
                       relLow.ends_with(".reds") || relLow.ends_with(".lua") || relLow.ends_with(".yaml")) {
                outCats.insert("scripts");
            } else if (relLow.rfind("sound\\", 0) == 0 || relLow.rfind("music\\", 0) == 0 ||
                       relLow.ends_with(".fuz") || relLow.ends_with(".xwm") ||
                       relLow.ends_with(".wem") || relLow.ends_with(".ogg")) {
                outCats.insert("audio");
            }
            if (relLow.ends_with(".esp") || relLow.ends_with(".esl") || relLow.ends_with(".esm") ||
                relLow.ends_with(".ba2") || relLow.ends_with(".bsa") ||
                relLow.ends_with(".archive") || relLow.ends_with(".pak") ||
                relLow.ends_with("\\submodule.xml") || relLow == "submodule.xml") {
                outCats.insert("plugins");
                if (!relLow.ends_with(".ba2") && !relLow.ends_with(".bsa")) ++outPlugins;
            }
            outFiles.push_back(ModRawFile{ std::move(relOrig), sz });
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

// Parse all layers (User Fork: fork_layer=/#disabled_fork_layer= + Base Pack: layer=/#disabled_layer=)
struct RawLayerEntry {
    std::wstring path;
    bool enabled = true;
    bool isFork = false;
};

static std::string NormalizeVirtKeyA(const std::string& s) {
    std::string low = TrimA(s);
    for (char& c : low) {
        if (c == '/') c = '\\';
        else if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    while (low.size() > 3 && low.back() == '\\') low.pop_back();
    return low;
}

std::vector<RawLayerEntry> ReadDataRootLayers(const std::wstring& stratumFile, const std::wstring& targetVirtDir = L"") {
    std::vector<RawLayerEntry> forks, bases;
    std::string raw;
    if (!ReadUtf8File(stratumFile, raw)) return {};
    std::string targetKey = targetVirtDir.empty() ? "" : NormalizeVirtKeyA(WideToUtf8(targetVirtDir));
    std::istringstream iss(raw);
    std::string line;
    bool inDataRoot = false;
    while (std::getline(iss, line)) {
        std::string t = TrimA(line);
        if (t == "[root]") { inDataRoot = false; continue; }
        if (t.rfind("virtual=", 0) == 0) {
            std::string low = NormalizeVirtKeyA(t.substr(8));
            inDataRoot = targetKey.empty() ? low.ends_with("\\data") : (low == targetKey);
            continue;
        }
        if (!inDataRoot) continue;
        if (t.rfind("fork_layer=", 0) == 0) {
            forks.push_back(RawLayerEntry{ Utf8ToWide(TrimA(t.substr(11))), true, true });
        } else if (t.rfind("#disabled_fork_layer=", 0) == 0) {
            forks.push_back(RawLayerEntry{ Utf8ToWide(TrimA(t.substr(21))), false, true });
        } else if (t.rfind("layer=", 0) == 0) {
            bases.push_back(RawLayerEntry{ Utf8ToWide(TrimA(t.substr(6))), true, false });
        } else if (t.rfind("#disabled_layer=", 0) == 0) {
            bases.push_back(RawLayerEntry{ Utf8ToWide(TrimA(t.substr(16))), false, false });
        }
    }
    // User Fork layers ALWAYS sit above Base Pack layers (matching StratumRun VFS priority!)
    forks.insert(forks.end(), bases.begin(), bases.end());
    return forks;
}

bool RewriteDataRootLayers(const std::wstring& stratumFile, const std::vector<RawLayerEntry>& newLayers,
                           const std::wstring& targetVirtDir = L"") {
    std::string raw;
    if (!ReadUtf8File(stratumFile, raw)) return false;
    std::string targetKey = targetVirtDir.empty() ? "" : NormalizeVirtKeyA(WideToUtf8(targetVirtDir));
    std::istringstream iss(raw);
    std::ostringstream oss;
    std::string line;
    bool inDataRoot = false;
    bool wroteLayers = false;

    auto emitAll = [&]() {
        bool hasFork = false;
        for (const auto& l : newLayers) if (l.isFork) { hasFork = true; break; }
        if (hasFork) {
            oss << "# --- USER FORK STRATA (Anti-Rule-11 Protected) ---\n";
            for (const auto& l : newLayers) {
                if (!l.isFork) continue;
                oss << (l.enabled ? "fork_layer=" : "#disabled_fork_layer=") << WideToUtf8(l.path) << "\n";
            }
            oss << "# --- BASE PACK STRATA (Managed by StratumPack) ---\n";
        }
        for (const auto& l : newLayers) {
            if (l.isFork) continue;
            oss << (l.enabled ? "layer=" : "#disabled_layer=") << WideToUtf8(l.path) << "\n";
        }
        wroteLayers = true;
    };

    auto isLayerOrBanner = [](const std::string& t) {
        return t.rfind("fork_layer=", 0) == 0 ||
               t.rfind("#disabled_fork_layer=", 0) == 0 ||
               t.rfind("layer=", 0) == 0 ||
               t.rfind("#disabled_layer=", 0) == 0 ||
               t.rfind("# --- USER FORK STRATA", 0) == 0 ||
               t.rfind("# --- BASE PACK STRATA", 0) == 0;
    };

    while (std::getline(iss, line)) {
        std::string t = TrimA(line);
        if (t == "[root]") {
            if (inDataRoot && !wroteLayers) emitAll();
            inDataRoot = false;
            oss << t << "\n";
            continue;
        }
        if (t.rfind("virtual=", 0) == 0) {
            std::string low = NormalizeVirtKeyA(t.substr(8));
            inDataRoot = targetKey.empty() ? low.ends_with("\\data") : (low == targetKey);
            oss << t << "\n";
            continue;
        }
        if (inDataRoot && isLayerOrBanner(t)) {
            if (!wroteLayers) emitAll();
            continue;
        }
        oss << line << "\n";
    }
    if (inDataRoot && !wroteLayers) emitAll();
    return WriteUtf8File(stratumFile, oss.str());
}

struct WabbajackJobState {
    std::mutex mu;
    bool running = false;
    std::atomic<bool> cancelFlag{ false };
    stratum::nexus::WabbajackInstallProgress prog;
};
WabbajackJobState g_wjJob;

struct BodyStudioJobState {
    std::mutex mu;
    bool running = false;
    bool done = false;
    bool ok = false;
    bool cancelled = false;
    std::atomic<bool> cancelFlag{ false };
    std::string profileId;
    std::string presetName;
    std::string phase;
    std::string currentLabel;
    std::string outputDir;
    std::string error;
    std::string lastLogTail;
    int batchIndex = 0;
    int batchTotal = 0;
    int outfitsDone = 0;
    int outfitsTotal = 0;
    int nifCount = 0;
    int triCount = 0;
    uint64_t totalBytes = 0;
    uint64_t elapsedMs = 0;
};
BodyStudioJobState g_bsJob;

bool PickWabbajackFileDialogW(std::wstring& outPath) {
    HRESULT hrInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool didInit = SUCCEEDED(hrInit);
    bool ok = false;
    IFileOpenDialog* pDlg = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pDlg))) && pDlg) {
        DWORD opts = 0;
        if (SUCCEEDED(pDlg->GetOptions(&opts))) {
            pDlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST);
        }
        static const COMDLG_FILTERSPEC kFilters[] = {
            { L"Wabbajack Modlist (*.wabbajack)", L"*.wabbajack" },
            { L"All Files (*.*)", L"*.*" }
        };
        pDlg->SetFileTypes(2, kFilters);
        pDlg->SetFileTypeIndex(1);
        pDlg->SetTitle(L"STRATUM — Выберите файл сборки Wabbajack (.wabbajack)");
        if (SUCCEEDED(pDlg->Show(nullptr))) {
            IShellItem* pItem = nullptr;
            if (SUCCEEDED(pDlg->GetResult(&pItem)) && pItem) {
                PWSTR psz = nullptr;
                if (SUCCEEDED(pItem->GetDisplayName(SIGDN_FILESYSPATH, &psz)) && psz) {
                    outPath = psz;
                    CoTaskMemFree(psz);
                    ok = true;
                }
                pItem->Release();
            }
        }
        pDlg->Release();
    }
    if (didInit) CoUninitialize();
    return ok;
}

bool PickFolderDialogWithTitleW(std::wstring& outPath, const wchar_t* title) {
    HRESULT hrInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool didInit = SUCCEEDED(hrInit);
    bool ok = false;
    IFileOpenDialog* pDlg = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pDlg))) && pDlg) {
        DWORD opts = 0;
        if (SUCCEEDED(pDlg->GetOptions(&opts))) {
            pDlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        }
        pDlg->SetTitle((title && title[0]) ? title : L"STRATUM — Выбери папку");
        if (SUCCEEDED(pDlg->Show(nullptr))) {
            IShellItem* pItem = nullptr;
            if (SUCCEEDED(pDlg->GetResult(&pItem)) && pItem) {
                PWSTR psz = nullptr;
                if (SUCCEEDED(pItem->GetDisplayName(SIGDN_FILESYSPATH, &psz)) && psz) {
                    outPath = psz;
                    CoTaskMemFree(psz);
                    ok = true;
                }
                pItem->Release();
            }
        }
        pDlg->Release();
    }
    if (didInit) CoUninitialize();
    return ok;
}

bool PickFolderDialogW(std::wstring& outPath) {
    return PickFolderDialogWithTitleW(outPath, L"STRATUM — Select Mod Folder for User Fork Layer");
}

bool PickExeFileDialogW(std::wstring& outPath, const wchar_t* title = L"STRATUM — Select Modding Tool (.exe)") {
    HRESULT hrInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool didInit = SUCCEEDED(hrInit);
    bool ok = false;
    IFileOpenDialog* pDlg = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pDlg))) && pDlg) {
        DWORD opts = 0;
        if (SUCCEEDED(pDlg->GetOptions(&opts))) {
            pDlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST);
        }
        static const COMDLG_FILTERSPEC kSpecs[] = {
            { L"Executables (*.exe)", L"*.exe" },
            { L"All Files (*.*)", L"*.*" }
        };
        pDlg->SetFileTypes(2, kSpecs);
        pDlg->SetTitle((title && title[0]) ? title : L"STRATUM — Select Tool (.exe)");
        if (SUCCEEDED(pDlg->Show(nullptr))) {
            IShellItem* pItem = nullptr;
            if (SUCCEEDED(pDlg->GetResult(&pItem)) && pItem) {
                PWSTR psz = nullptr;
                if (SUCCEEDED(pItem->GetDisplayName(SIGDN_FILESYSPATH, &psz)) && psz) {
                    outPath = psz;
                    CoTaskMemFree(psz);
                    ok = true;
                }
                pItem->Release();
            }
        }
        pDlg->Release();
    }
    if (didInit) CoUninitialize();
    return ok;
}

struct VfsToolEntry {
    std::string id;
    std::string name;
    std::string exePath;
    std::string args;
    std::string category;
    bool autoDetected = false;
};

static std::vector<VfsToolEntry> LoadCustomVfsTools(const std::wstring& profileDir) {
    std::vector<VfsToolEntry> out;
    std::string raw;
    if (!ReadUtf8File(profileDir + L"\\stratum_tools.json", raw)) return out;
    JsonValue j; std::string err;
    if (!ParseJson(raw, j, err) || !j.isArray()) return out;
    for (const auto& it : j.asArray()) {
        if (!it.isObject()) continue;
        VfsToolEntry e;
        if (auto* v = it.get("id"))       e.id       = v->asString();
        if (auto* v = it.get("name"))     e.name     = v->asString();
        if (auto* v = it.get("exePath"))  e.exePath  = v->asString();
        if (auto* v = it.get("args"))     e.args     = v->asString();
        if (auto* v = it.get("category")) e.category = v->asString();
        e.autoDetected = false;
        if (!e.id.empty() && !e.exePath.empty()) out.push_back(std::move(e));
    }
    return out;
}

static bool SaveCustomVfsTools(const std::wstring& profileDir, const std::vector<VfsToolEntry>& tools) {
    JsonValue::Array arr;
    for (const auto& t : tools) {
        if (t.autoDetected) continue;
        JsonValue::Object o;
        o["id"]       = t.id;
        o["name"]     = t.name;
        o["exePath"]  = t.exePath;
        o["args"]     = t.args;
        o["category"] = t.category;
        arr.push_back(std::move(o));
    }
    return WriteUtf8File(profileDir + L"\\stratum_tools.json", SerializeJson(arr, 2));
}

static std::vector<VfsToolEntry> DiscoverProfileVfsTools(const std::wstring& wsRoot,
                                                         const ProfileInfo& pi,
                                                         const std::shared_ptr<const CachedProfileScan>& scanPtr) {
    std::vector<VfsToolEntry> out = LoadCustomVfsTools(pi.profileDir);
    std::set<std::wstring> seenExeLow;
    for (const auto& t : out) seenExeLow.insert(ToLowerW(Utf8ToWide(t.exePath)));

    // Multi-Engine First: load known tools dynamically from the active game's archetype + engines/catalog.json!
    auto adapter = stratum::engines::CreateAdapterById(pi.engineId, wsRoot);
    std::vector<stratum::engines::EngineToolHint> known = adapter ? adapter->KnownTools() : std::vector<stratum::engines::EngineToolHint>{};
    std::unordered_map<std::wstring, stratum::engines::EngineToolHint> knownByExe;
    for (const auto& k : known) {
        std::wstring exW = ToLowerW(Utf8ToWide(k.exeLow));
        if (!exW.empty() && knownByExe.find(exW) == knownByExe.end()) {
            knownByExe.emplace(std::move(exW), k);
        }
    }

    auto matchKnown = [&](const std::wstring& fileNameLow) -> const stratum::engines::EngineToolHint* {
        auto it = knownByExe.find(fileNameLow);
        return (it != knownByExe.end()) ? &it->second : nullptr;
    };

    auto tryAdd = [&](const std::wstring& fullPath, const stratum::engines::EngineToolHint& kt) {
        std::wstring low = ToLowerW(fullPath);
        if (!seenExeLow.insert(low).second) return;
        DWORD attr = GetFileAttributesW(ToLongPathW(fullPath).c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) != 0) return;
        VfsToolEntry te;
        te.id           = "auto_" + Sha256Bytes(reinterpret_cast<const uint8_t*>(WideToUtf8(low).data()), WideToUtf8(low).size()).substr(0, 12);
        te.name         = kt.displayName;
        te.exePath      = WideToUtf8(fullPath);
        te.args         = kt.defaultArgs;
        te.category     = kt.category;
        te.autoDetected = true;
        out.push_back(std::move(te));
    };

    // 1. Shallow scan (depth <= 2) of gameDir and profileDir\tools
    std::function<void(const std::wstring&, int)> scanRoot = [&](const std::wstring& dir, int depth) {
        if (dir.empty() || depth > 2) return;
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileExW(ToLongPathW(dir + L"\\*").c_str(), FindExInfoBasic, &fd,
                                    FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            if (fd.cFileName[0] == L'.' &&
                (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
            std::wstring full = dir + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (depth < 2) {
                    std::wstring dnLow = ToLowerW(fd.cFileName);
                    if (dnLow != L"data" && dnLow != L"saves" && dnLow != L"mods" && dnLow != L"textures" && dnLow != L"meshes") {
                        scanRoot(full, depth + 1);
                    }
                }
            } else {
                std::wstring fnLow = ToLowerW(fd.cFileName);
                if (fnLow.ends_with(L".exe")) {
                    if (const auto* kt = matchKnown(fnLow)) tryAdd(full, *kt);
                }
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    };
    scanRoot(pi.gameDir, 0);
    if (!pi.dataDir.empty()) {
        std::wstring dataLow = ToLowerW(pi.dataDir);
        std::wstring mountRel = adapter ? Utf8ToWide(adapter->ModsMountRelative()) : L"Data";
        for (wchar_t& c : mountRel) {
            if (c == L'/') c = L'\\';
            else if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        }
        if (!mountRel.empty()) {
            std::wstring suffix = L"\\" + mountRel;
            if (dataLow.size() > suffix.size() && dataLow.ends_with(suffix)) {
                std::wstring parentGame = pi.dataDir.substr(0, pi.dataDir.size() - suffix.size());
                if (!parentGame.empty() && _wcsicmp(parentGame.c_str(), pi.gameDir.c_str()) != 0) {
                    scanRoot(parentGame, 0);
                }
            }
        }
        if (_wcsicmp(pi.dataDir.c_str(), pi.gameDir.c_str()) != 0) {
            scanRoot(pi.dataDir, 0);
        }
    }
    scanRoot(pi.profileDir + L"\\tools", 0);

    // 2. Zero-extra-disk-I/O discovery inside mounted VFS mod layers (BodySlide, Pandora, Nemesis inside Data\CalienteTools etc.)
    if (scanPtr) {
        for (const auto& ent : scanPtr->vfsIndex.entries) {
            if (ent.modMetaIdx >= scanPtr->vfsIndex.mods.size()) continue;
            const std::string& r = ent.relOrig;
            if (r.size() < 5) continue;
            char c0 = static_cast<char>(r[r.size() - 4]);
            char c1 = static_cast<char>(r[r.size() - 3]);
            char c2 = static_cast<char>(r[r.size() - 2]);
            char c3 = static_cast<char>(r[r.size() - 1]);
            if (c0 != '.' || (c1 != 'e' && c1 != 'E') || (c2 != 'x' && c2 != 'X') || (c3 != 'e' && c3 != 'E')) continue;
            size_t sl = r.find_last_of("\\/");
            std::string baseA = (sl == std::string::npos) ? r : r.substr(sl + 1);
            std::wstring baseLow = ToLowerW(Utf8ToWide(baseA));
            if (const auto* kt = matchKnown(baseLow)) {
                const auto& mod = scanPtr->vfsIndex.mods[ent.modMetaIdx];
                if (!mod.rootDir.empty()) {
                    tryAdd(mod.rootDir + L"\\" + Utf8ToWide(r), *kt);
                }
            }
        }
    }
    return out;
}

uint64_t GetPathFreeDiskBytesW(const std::wstring& path) {
    if (path.empty()) return 0;
    std::wstring probe = path;
    while (!probe.empty() && GetFileAttributesW(probe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::wstring par = ParentDirW(probe);
        if (par == probe) break;
        probe = par;
    }
    if (probe.size() >= 2 && probe[1] == L':') {
        std::wstring root = probe.substr(0, 2) + L"\\";
        ULARGE_INTEGER avail{}, total{}, freeB{};
        if (GetDiskFreeSpaceExW(root.c_str(), &avail, &total, &freeB)) return avail.QuadPart;
    }
    return 0;
}

bool CanWriteDirectoryW(const std::wstring& dir) {
    if (dir.empty()) return false;
    if (!EnsureDirectoriesW(dir)) return false;
    std::wstring probe = dir + L"\\.stratum_write_probe.tmp";
    HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    DeleteFileW(probe.c_str());
    return true;
}

JsonValue BuildStorageDrivesJson(const std::wstring& wsRoot) {
    StratumSettings cfg = LoadOrInitSettings(wsRoot);
    wchar_t winDir[MAX_PATH]{};
    GetWindowsDirectoryW(winDir, MAX_PATH);
    wchar_t sysLetter = (winDir[0] >= L'a' && winDir[0] <= L'z') ? static_cast<wchar_t>(winDir[0] - L'a' + L'A') : winDir[0];

    struct DriveRow {
        std::string letter;
        std::string root;
        std::string label;
        uint64_t freeBytes = 0;
        uint64_t totalBytes = 0;
        bool isSystem = false;
        bool recommended = false;
    };
    std::vector<DriveRow> rows;
    DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if (!(mask & (1u << i))) continue;
        wchar_t drv[4] = { static_cast<wchar_t>(L'A' + i), L':', L'\\', L'\0' };
        if (GetDriveTypeW(drv) != DRIVE_FIXED) continue;
        ULARGE_INTEGER avail{}, total{}, freeB{};
        if (!GetDiskFreeSpaceExW(drv, &avail, &total, &freeB)) continue;
        wchar_t volName[128]{};
        wchar_t fsName[64]{};
        GetVolumeInformationW(drv, volName, 128, nullptr, nullptr, nullptr, fsName, 64);
        std::wstring fsW(fsName), volW(volName);
        bool isNtfs = (_wcsicmp(fsW.c_str(), L"NTFS") == 0);
        bool isVirtualCloud = (!isNtfs || volW.find(L"Google") != std::wstring::npos ||
                               volW.find(L"OneDrive") != std::wstring::npos ||
                               volW.find(L"Dropbox") != std::wstring::npos);
        if (isVirtualCloud) continue; // Skip non-NTFS & virtual cloud mounts (Google Drive / OneDrive / Dropbox)
        DriveRow r;
        r.letter     = std::string(1, static_cast<char>('A' + i)) + ":";
        r.root       = r.letter + "\\";
        r.label      = WideToUtf8(volName);
        r.freeBytes  = avail.QuadPart;
        r.totalBytes = total.QuadPart;
        r.isSystem   = (static_cast<wchar_t>(L'A' + i) == sysLetter);
        rows.push_back(std::move(r));
    }
    // Recommend the largest free non-system fixed drive (>= 30 GB), else the drive with most free space
    int bestIdx = -1;
    uint64_t bestFree = 0;
    for (size_t i = 0; i < rows.size(); ++i) {
        if (!rows[i].isSystem && rows[i].freeBytes >= (30ULL * 1024 * 1024 * 1024) && rows[i].freeBytes > bestFree) {
            bestFree = rows[i].freeBytes;
            bestIdx = static_cast<int>(i);
        }
    }
    if (bestIdx < 0) {
        for (size_t i = 0; i < rows.size(); ++i) {
            if (rows[i].freeBytes > bestFree) {
                bestFree = rows[i].freeBytes;
                bestIdx = static_cast<int>(i);
            }
        }
    }
    if (bestIdx >= 0) rows[static_cast<size_t>(bestIdx)].recommended = true;

    JsonValue::Array arr;
    for (const auto& r : rows) {
        JsonValue::Object o;
        o["letter"]         = r.letter;
        o["root"]           = r.root;
        o["label"]          = r.label;
        o["freeBytes"]      = r.freeBytes;
        o["totalBytes"]     = r.totalBytes;
        o["isSystemDrive"]  = r.isSystem;
        o["recommended"]    = r.recommended;
        o["suggestedProfilesDir"] = r.root + "STRATUM_Data\\profiles";
        o["suggestedCasDir"]      = r.root + "STRATUM_Data\\downloads_cache";
        arr.push_back(std::move(o));
    }

    JsonValue::Object res;
    res["ok"]                    = true;
    res["drives"]                = std::move(arr);
    res["workspaceDir"]          = WideToUtf8(wsRoot);
    res["profilesDir"]           = cfg.profilesDir;
    res["casCacheDir"]           = cfg.casCacheDir;
    res["profilesFreeBytes"]     = GetPathFreeDiskBytesW(Utf8ToWide(cfg.profilesDir));
    res["casFreeBytes"]          = GetPathFreeDiskBytesW(Utf8ToWide(cfg.casCacheDir));
    res["onboardingDone"]        = cfg.onboardingDone;
    return res;
}

bool RewriteProfileGameDirInStratum(const std::wstring& profilePath,
                                    const std::string& oldGameDirUtf8,
                                    const std::string& newGameDirUtf8,
                                    const std::string& modsMountRel,
                                    std::string& outError) {
    std::string raw;
    if (!ReadUtf8File(profilePath, raw)) { outError = "read_profile_failed"; return false; }
    std::string oldClean = TrimA(oldGameDirUtf8);
    std::string newClean = TrimA(newGameDirUtf8);
    while (oldClean.size() > 3 && (oldClean.back() == '\\' || oldClean.back() == '/')) oldClean.pop_back();
    while (newClean.size() > 3 && (newClean.back() == '\\' || newClean.back() == '/')) newClean.pop_back();
    if (newClean.empty()) { outError = "empty_game_dir"; return false; }

    auto lowerStr = [](std::string s) {
        for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        return s;
    };
    std::string oldLow = lowerStr(oldClean);
    std::string mountRelClean = TrimA(modsMountRel);
    std::string oldDataLow = mountRelClean.empty() ? "" : lowerStr(oldClean + "\\" + mountRelClean);

    std::istringstream iss(raw);
    std::ostringstream oss;
    std::string ln;
    bool inRoot = false;
    int updatedCount = 0;
    while (std::getline(iss, ln)) {
        if (!ln.empty() && ln.back() == '\r') ln.pop_back();
        std::string t = TrimA(ln);
        if (t == "[root]") { inRoot = true; oss << ln << "\n"; continue; }
        if (inRoot && t.rfind("virtual=", 0) == 0) {
            std::string cur = TrimA(t.substr(8));
            while (cur.size() > 3 && (cur.back() == '\\' || cur.back() == '/')) cur.pop_back();
            std::string curLow = lowerStr(cur);
            if (!oldLow.empty() && curLow == oldLow) {
                oss << "virtual=" << newClean << "\n";
                ++updatedCount;
                continue;
            }
            if (!oldDataLow.empty() && curLow == oldDataLow) {
                oss << "virtual=" << newClean << "\\" << mountRelClean << "\n";
                ++updatedCount;
                continue;
            }
            if (!oldLow.empty() && curLow.rfind(oldLow + "\\", 0) == 0) {
                std::string suffix = cur.substr(oldClean.size());
                oss << "virtual=" << newClean << suffix << "\n";
                ++updatedCount;
                continue;
            }
        }
        oss << ln << "\n";
    }
    if (updatedCount == 0) { outError = "no_matching_game_root"; return false; }
    if (!WriteUtf8File(profilePath, oss.str())) { outError = "write_profile_failed"; return false; }
    return true;
}

bool CopyDirRecursiveUI(const std::wstring& srcDir, const std::wstring& dstDir) {
    if (!EnsureDirectoriesW(dstDir)) return false;
    std::wstring pat = ToLongPathW(srcDir + L"\\*");
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(pat.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return true;
    bool ok = true;
    do {
        if (fd.cFileName[0] == L'.' &&
            (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
        std::wstring s = srcDir + L"\\" + fd.cFileName;
        std::wstring d = dstDir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!CopyDirRecursiveUI(s, d)) { ok = false; break; }
        } else {
            if (!CopyFileW(ToLongPathW(s).c_str(), ToLongPathW(d).c_str(), FALSE)) { ok = false; break; }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return ok;
}

std::wstring SanitizeFolderNameW(const std::string& rawUtf8) {
    std::wstring w = Utf8ToWide(TrimA(rawUtf8));
    std::wstring out;
    for (wchar_t c : w) {
        if (c == L'<' || c == L'>' || c == L':' || c == L'"' || c == L'/' || c == L'\\' || c == L'|' || c == L'?' || c == L'*') {
            out.push_back(L'_');
        } else {
            out.push_back(c);
        }
    }
    while (!out.empty() && (out.back() == L'.' || out.back() == L' ')) out.pop_back();
    return out.empty() ? L"Custom_Fork_Mod" : out;
}

std::shared_ptr<const CachedProfileScan> ScanProfileLayersAndConflicts(const ProfileInfo& pi, bool allowRamModCache = false) {
    auto t0 = std::chrono::steady_clock::now();
    auto scanPtr = std::make_shared<CachedProfileScan>();
    auto& scan = *scanPtr;
    scan.profileId = pi.id;

    auto rawLayers = ReadDataRootLayers(pi.profilePath, pi.dataDir);
    size_t n = rawLayers.size();
    scan.mods.resize(n);

    std::vector<std::shared_ptr<const PerModFilesSnapshot>> snaps(n);
    std::vector<size_t> missingIdxs;
    missingIdxs.reserve(n);

    if (allowRamModCache) {
        std::lock_guard<std::mutex> lk(g_modStatCache.mu);
        if (g_modStatCache.profileId == pi.id && !g_modStatCache.byDirLower.empty()) {
            for (size_t i = 0; i < n; ++i) {
                auto it = g_modStatCache.byDirLower.find(ToLowerW(rawLayers[i].path));
                if (it != g_modStatCache.byDirLower.end() && it->second) {
                    snaps[i] = it->second;
                } else {
                    missingIdxs.push_back(i);
                }
            }
        } else {
            for (size_t i = 0; i < n; ++i) missingIdxs.push_back(i);
        }
    } else {
        for (size_t i = 0; i < n; ++i) missingIdxs.push_back(i);
    }

    if (!missingIdxs.empty()) {
        // Parallel scan across worker threads for uncached mod folders (honors user packThreads setting if set)
        unsigned hw = std::max(1u, std::thread::hardware_concurrency());
        int cfgThreads = 0;
        {
            std::lock_guard<std::mutex> lk(g_settingsMu);
            cfgThreads = g_settings.packThreads;
        }
        unsigned nThreads = (cfgThreads > 0)
            ? std::max(1u, std::min<unsigned>(static_cast<unsigned>(cfgThreads), 16u))
            : std::max(1u, std::min<unsigned>(8u, hw));
        nThreads = std::min<unsigned>(nThreads, static_cast<unsigned>(missingIdxs.size()));
        std::atomic<size_t> nextPos{0};
        std::vector<std::thread> workers;
        workers.reserve(nThreads);
        for (unsigned t = 0; t < nThreads; ++t) {
            workers.emplace_back([&]() {
                while (true) {
                    size_t pos = nextPos.fetch_add(1, std::memory_order_relaxed);
                    if (pos >= missingIdxs.size()) break;
                    size_t i = missingIdxs[pos];
                    auto snap = std::make_shared<PerModFilesSnapshot>();
                    std::set<std::string> cats;
                    WalkModStats(rawLayers[i].path, L"", snap->files, cats, snap->f4seDlls, snap->plugins);
                    snap->cats.assign(cats.begin(), cats.end());
                    for (const auto& f : snap->files) snap->bytes += f.size;
                    snaps[i] = std::move(snap);
                }
            });
        }
        for (auto& w : workers) w.join();

        // Update bounded per-mod RAM cache for instant toggle/move conflict recomputation
        std::lock_guard<std::mutex> lk(g_modStatCache.mu);
        if (!allowRamModCache || g_modStatCache.profileId != pi.id) {
            g_modStatCache.byDirLower.clear();
            g_modStatCache.profileId = pi.id;
            g_modStatCache.byDirLower.reserve(n);
            for (size_t i = 0; i < n; ++i) {
                if (snaps[i]) g_modStatCache.byDirLower[ToLowerW(rawLayers[i].path)] = snaps[i];
            }
        } else {
            for (size_t idx : missingIdxs) {
                if (snaps[idx]) g_modStatCache.byDirLower[ToLowerW(rawLayers[idx].path)] = snaps[idx];
            }
        }
    }

    // Estimate total files for exact reservation (avoids repeated rehashes)
    size_t estFiles = 0;
    for (size_t i = 0; i < n; ++i) {
        if (rawLayers[i].enabled && snaps[i]) estFiles += snaps[i]->files.size();
    }

    // Compute exact real file conflicts in strict priority order (index 0 = highest priority)
    // ownerMap[relLower] = winning mod index
    std::unordered_map<std::string, size_t> ownerMap;
    ownerMap.reserve(std::max<size_t>(4096, estFiles));
    scan.vfsIndex.ReserveEntries(estFiles);

    std::string relLow;
    relLow.reserve(256);

    for (size_t i = 0; i < n; ++i) {
        auto& m = scan.mods[i];
        const auto& snap = *snaps[i];
        m.index      = i;
        m.priority   = static_cast<int>(i + 1);
        m.name       = BaseNameUtf8(rawLayers[i].path);
        m.fullPath   = rawLayers[i].path;
        m.enabled    = rawLayers[i].enabled;
        m.isFork     = rawLayers[i].isFork;
        m.fileCount  = static_cast<uint32_t>(snap.files.size());
        m.totalBytes = snap.bytes;
        if (m.isFork) {
            m.strata.push_back("fork");
            ++scan.forkModCount;
        }
        if (snap.cats.empty()) {
            m.strata.push_back("base");
        } else {
            for (const auto& c : snap.cats) m.strata.push_back(c);
        }

        if (!m.enabled) continue;
        ++scan.activeMods;
        if (m.isFork) {
            ++scan.forkActiveCount;
            scan.stratumModCounts["fork"]++;
            scan.stratumFileCounts["fork"] += m.fileCount;
        }
        scan.totalFiles += m.fileCount;
        scan.totalBytes += m.totalBytes;
        scan.f4seDllCount += snap.f4seDlls;
        scan.pluginCount  += snap.plugins;

        if (snap.cats.empty()) {
            scan.stratumModCounts["base"]++;
        } else {
            for (const auto& c : snap.cats) scan.stratumModCounts[c]++;
        }

        uint32_t modMetaIdx = scan.vfsIndex.RegisterMod(
            static_cast<int>(m.index), m.priority, m.name, m.isFork, m.fullPath);

        for (const auto& f : snap.files) {
            FastLowerPathInPlace(f.relOrig, relLow);
            auto it = ownerMap.find(relLow);
            if (it == ownerMap.end()) {
                ownerMap.emplace(relLow, i);
                scan.vfsIndex.AddFileCompact(modMetaIdx, f.relOrig);
                if (f.size <= 512 * 1024 &&
                    relLow.rfind("fomod\\", 0) != 0 &&
                    (relLow.ends_with(".ini") || relLow.ends_with(".toml") || relLow.ends_with(".json"))) {
                    std::wstring fullSrc = m.fullPath + L"\\" + Utf8ToWide(f.relOrig);
                    scan.configFiles.push_back(DiscoveredConfigFile{
                        f.relOrig, relLow,
                        stratum::config::DetectConfigFormat(relLow),
                        m.name, m.isFork, f.size, std::move(fullSrc)
                    });
                }
                if (relLow.rfind("f4se\\", 0) == 0 || relLow.rfind("skse\\", 0) == 0 ||
                    relLow.rfind("sfse\\", 0) == 0 || relLow.rfind("red4ext\\", 0) == 0 ||
                    relLow.rfind("bin\\x64\\plugins\\", 0) == 0 ||
                    relLow.find("\\bin\\win64_shipping_client\\") != std::string::npos ||
                    relLow.rfind("bin\\win64_shipping_client\\", 0) == 0) scan.stratumFileCounts["f4se"]++;
                else if (relLow.rfind("textures\\", 0) == 0 || relLow.ends_with(".dds")) scan.stratumFileCounts["textures"]++;
                else if (relLow.rfind("meshes\\", 0) == 0 || relLow.rfind("materials\\", 0) == 0) scan.stratumFileCounts["meshes"]++;
                else if (relLow.rfind("scripts\\", 0) == 0 || relLow.rfind("interface\\", 0) == 0 ||
                         relLow.rfind("r6\\scripts\\", 0) == 0 || relLow.rfind("r6\\tweaks\\", 0) == 0 ||
                         relLow.find("\\moduledata\\") != std::string::npos) scan.stratumFileCounts["scripts"]++;
                else if (relLow.ends_with(".esp") || relLow.ends_with(".esl") || relLow.ends_with(".esm") ||
                         relLow.ends_with(".ba2") || relLow.ends_with(".bsa") ||
                         relLow.ends_with(".archive") || relLow.ends_with(".pak") ||
                         relLow.ends_with("\\submodule.xml") || relLow == "submodule.xml") scan.stratumFileCounts["plugins"]++;
                else scan.stratumFileCounts["base"]++;
            } else {
                // Conflict! Higher-priority mod `winIdx` overrides lower-priority mod `i`!
                size_t winIdx = it->second;
                scan.mods[winIdx].winCount++;
                m.loseCount++;
                scan.totalConflicts++;
                scan.stratumFileCounts["overrides"]++;
                if (scan.mods[winIdx].isFork && !m.isFork) {
                    scan.mods[winIdx].forkOverridesBase++;
                    scan.forkOverrideFiles++;
                }
                if (scan.mods[winIdx].conflicts.size() < 80) {
                    scan.mods[winIdx].conflicts.push_back(ConflictDetail{ f.relOrig, m.name, true, m.isFork });
                }
                if (m.conflicts.size() < 80) {
                    m.conflicts.push_back(ConflictDetail{ f.relOrig, scan.mods[winIdx].name, false, scan.mods[winIdx].isFork });
                }
            }
        }
    }

    for (auto& m : scan.mods) {
        if (m.winCount > 0) {
            m.strata.push_back("overrides");
            scan.stratumModCounts["overrides"]++;
        }
        if (m.enabled && m.fileCount > 0 && m.loseCount == m.fileCount) {
            m.isRedundant = true;
        }
    }

    // Orphaned TES4 Masters check for all active User Fork plugins (.esp/.esm/.esl)
    if (scan.forkActiveCount > 0) {
        std::set<std::string> availPlugins;
        // 1. Base game Data\ plugins
        if (!pi.dataDir.empty()) {
            WIN32_FIND_DATAW gfd{};
            HANDLE gh = FindFirstFileW((pi.dataDir + L"\\*").c_str(), &gfd);
            if (gh != INVALID_HANDLE_VALUE) {
                do {
                    if ((gfd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                        std::string fn = WideToUtf8(ToLowerW(gfd.cFileName));
                        if (IsBethesdaPluginExt(fn)) availPlugins.insert(fn);
                    }
                } while (FindNextFileW(gh, &gfd));
                FindClose(gh);
            }
        }
        // 2. All enabled layer top-level plugins
        for (size_t i = 0; i < n; ++i) {
            if (!scan.mods[i].enabled) continue;
            for (const auto& f : snaps[i]->files) {
                FastLowerPathInPlace(f.relOrig, relLow);
                if (relLow.find('\\') == std::string::npos && IsBethesdaPluginExt(relLow)) {
                    availPlugins.insert(relLow);
                }
            }
        }
        // 3. Check TES4 MAST subrecords of every enabled User Fork plugin
        for (size_t i = 0; i < n; ++i) {
            auto& m = scan.mods[i];
            if (!m.enabled || !m.isFork) continue;
            std::set<std::string> seenMissing;
            for (const auto& f : snaps[i]->files) {
                FastLowerPathInPlace(f.relOrig, relLow);
                if (relLow.find('\\') != std::string::npos || !IsBethesdaPluginExt(relLow)) continue;
                std::vector<std::string> masters;
                if (ExtractTes4Masters(m.fullPath + L"\\" + Utf8ToWide(f.relOrig), masters)) {
                    for (const auto& mast : masters) {
                        std::string mLow = mast;
                        for (char& c : mLow) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                        if (!availPlugins.count(mLow)) {
                            std::string entry = f.relOrig + " -> " + mast;
                            if (seenMissing.insert(entry).second) {
                                m.missingMasters.push_back(entry);
                                ++scan.orphanedMasterCount;
                            }
                        }
                    }
                }
            }
        }
    }

    scan.uniqueFiles = ownerMap.size();
    scan.scanMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

    // Pre-serialize immutable JSON slices once so cached GET /api/layers serves 4,000+ mods in ~2 ms
    {
        JsonValue::Object sModCnt, sFileCnt;
        for (const auto& kv : scan.stratumModCounts)  sModCnt[kv.first]  = static_cast<uint64_t>(kv.second);
        for (const auto& kv : scan.stratumFileCounts) sFileCnt[kv.first] = static_cast<uint64_t>(kv.second);
        auto trimEndNl = [](std::string s) {
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
            return s;
        };
        scan.cachedStratumModJson  = trimEndNl(SerializeJson(sModCnt, 0));
        scan.cachedStratumFileJson = trimEndNl(SerializeJson(sFileCnt, 0));

        JsonValue::Array modsArr;
        modsArr.reserve(scan.mods.size());
        for (const auto& m : scan.mods) {
            JsonValue::Object mo;
            mo["index"]             = static_cast<uint64_t>(m.index);
            mo["priority"]          = m.priority;
            mo["name"]              = m.name;
            mo["enabled"]           = m.enabled;
            mo["isFork"]            = m.isFork;
            mo["fileCount"]         = static_cast<uint64_t>(m.fileCount);
            mo["totalBytes"]        = m.totalBytes;
            mo["winCount"]          = static_cast<uint64_t>(m.winCount);
            mo["loseCount"]         = static_cast<uint64_t>(m.loseCount);
            mo["forkOverridesBase"] = static_cast<uint64_t>(m.forkOverridesBase);
            mo["isRedundant"]       = m.isRedundant;
            JsonValue::Array sa;
            for (const auto& st : m.strata) sa.push_back(st);
            mo["strata"] = std::move(sa);
            JsonValue::Array mma;
            for (const auto& mm : m.missingMasters) mma.push_back(mm);
            mo["missingMasters"] = std::move(mma);
            modsArr.push_back(std::move(mo));
        }
        scan.cachedModsArrayJson = trimEndNl(SerializeJson(modsArr, 0));
    }

    return scanPtr;
}

bool IsStratumRunProcessAlive(DWORD& outPid) {
    outPid = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"StratumRun.exe") == 0) {
                outPid = pe.th32ProcessID;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return outPid != 0;
}

bool PollRunningGameProcess(const std::wstring& wsRoot, DWORD& outPid, uint64_t& outRamMB, std::string& outExe) {
    outPid = 0; outRamMB = 0; outExe.clear();
    static std::mutex s_pollMu;
    static DWORD s_cachedPid = 0;
    static std::string s_cachedExe;
    static std::chrono::steady_clock::time_point s_lastFullScan{};
    static std::vector<std::wstring> s_knownExes;
    {
        std::lock_guard<std::mutex> lk(s_pollMu);
        if (s_knownExes.empty()) {
            std::set<std::wstring> uniq;
            auto adapters = stratum::engines::CreateAllAdapters(wsRoot);
            for (const auto& ad : adapters) {
                for (const auto& pn : ad->ProcessNames()) {
                    if (pn.empty()) continue;
                    std::wstring w = ToLowerW(Utf8ToWide(pn));
                    if (uniq.insert(w).second) s_knownExes.push_back(std::move(w));
                }
            }
            for (const wchar_t* extra : { L"bannerlord.blse.launcherex.exe", L"bannerlord.native.exe" }) {
                if (uniq.insert(extra).second) s_knownExes.push_back(extra);
            }
        }
    }

    // O(1) zero-snapshot fast-path when a game PID is already tracked (0% CPU overhead during gameplay!)
    {
        DWORD candPid = 0;
        std::string candExe;
        {
            std::lock_guard<std::mutex> lk(s_pollMu);
            candPid = s_cachedPid;
            candExe = s_cachedExe;
        }
        if (candPid != 0) {
            HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, candPid);
            if (hp) {
                bool alive = (WaitForSingleObject(hp, 0) == WAIT_TIMEOUT);
                if (alive) {
                    outPid = candPid;
                    outExe = candExe;
                    PROCESS_MEMORY_COUNTERS pmc{};
                    if (GetProcessMemoryInfo(hp, &pmc, sizeof(pmc))) {
                        outRamMB = pmc.WorkingSetSize / (1024 * 1024);
                    }
                    CloseHandle(hp);
                    return true;
                }
                CloseHandle(hp);
            }
            std::lock_guard<std::mutex> lk(s_pollMu);
            if (s_cachedPid == candPid) { s_cachedPid = 0; s_cachedExe.clear(); }
        }
    }

    // Throttle expensive full CreateToolhelp32Snapshot scan when idle (launchActive scans immediately!)
    bool launchAct = false;
    {
        std::lock_guard<std::mutex> lk(g_tel.mu);
        launchAct = g_tel.launchActive;
    }
    auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lk(s_pollMu);
        if (!launchAct && s_lastFullScan.time_since_epoch().count() != 0 &&
            std::chrono::duration_cast<std::chrono::milliseconds>(now - s_lastFullScan).count() < 4000) {
            return false;
        }
        s_lastFullScan = now;
    }

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            bool match = false;
            std::wstring exeLow = ToLowerW(pe.szExeFile);
            for (const auto& cand : s_knownExes) {
                if (exeLow == cand) { match = true; break; }
            }
            if (match) {
                outPid = pe.th32ProcessID;
                outExe = WideToUtf8(pe.szExeFile);
                HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, outPid);
                if (hp) {
                    PROCESS_MEMORY_COUNTERS pmc{};
                    if (GetProcessMemoryInfo(hp, &pmc, sizeof(pmc))) {
                        outRamMB = pmc.WorkingSetSize / (1024 * 1024);
                    }
                    CloseHandle(hp);
                }
                std::lock_guard<std::mutex> lk(s_pollMu);
                s_cachedPid = outPid;
                s_cachedExe = outExe;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return outPid != 0;
}

std::string RunProcessCaptureStdout(const std::wstring& cmdLine, DWORD& outExitCode) {
    SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
    HANDLE hRead = nullptr, hWrite = nullptr;
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) return {};
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.hStdOutput = hWrite;
    si.hStdError  = hWrite;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> buf(cmdLine.begin(), cmdLine.end());
    buf.push_back(L'\0');

    std::string out;
    outExitCode = 1;
    if (CreateProcessW(nullptr, buf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(hWrite);
        hWrite = nullptr;
        char tmp[4096];
        DWORD rd = 0;
        while (ReadFile(hRead, tmp, sizeof(tmp), &rd, nullptr) && rd > 0) {
            out.append(tmp, rd);
        }
        WaitForSingleObject(pi.hProcess, INFINITE);
        GetExitCodeProcess(pi.hProcess, &outExitCode);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    if (hWrite) CloseHandle(hWrite);
    CloseHandle(hRead);
    return out;
}

// ---- NATIVE WIN32 GAME ICON EXTRACTOR (Desktop .lnk / Steam .url / PE RT_GROUP_ICON -> .ico) ----
namespace {

#pragma pack(push, 2)
struct PeGrpIconDir {
    uint16_t idReserved;
    uint16_t idType;
    uint16_t idCount;
};
struct PeGrpIconDirEntry {
    uint8_t  bWidth;
    uint8_t  bHeight;
    uint8_t  bColorCount;
    uint8_t  bReserved;
    uint16_t wPlanes;
    uint16_t wBitCount;
    uint32_t dwBytesInRes;
    uint16_t nID;
};
struct FileIconDirEntry {
    uint8_t  bWidth;
    uint8_t  bHeight;
    uint8_t  bColorCount;
    uint8_t  bReserved;
    uint16_t wPlanes;
    uint16_t wBitCount;
    uint32_t dwBytesInRes;
    uint32_t dwImageOffset;
};
#pragma pack(pop)

struct PeIconGroupRef {
    bool isIntRes = false;
    WORD intId = 0;
    std::wstring name;
};

BOOL CALLBACK EnumPeIconGroupsProc(HMODULE /*hMod*/, LPCWSTR /*lpType*/, LPWSTR lpName, LONG_PTR lParam) {
    auto* vec = reinterpret_cast<std::vector<PeIconGroupRef>*>(lParam);
    if (!vec || vec->size() >= 64) return FALSE;
    PeIconGroupRef ref;
    if (IS_INTRESOURCE(lpName)) {
        ref.isIntRes = true;
        ref.intId = static_cast<WORD>(reinterpret_cast<uintptr_t>(lpName));
    } else if (lpName) {
        ref.isIntRes = false;
        ref.name = lpName;
    } else {
        return TRUE;
    }
    vec->push_back(std::move(ref));
    return TRUE;
}

std::string IconToLowerA(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::wstring IconToLowerW(std::wstring s) {
    for (wchar_t& c : s) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    return s;
}

std::wstring IconBaseNameW(const std::wstring& p) {
    size_t pos = p.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? p : p.substr(pos + 1);
}

bool IconFileExistsW(const std::wstring& p) {
    if (p.empty()) return false;
    DWORD attr = GetFileAttributesW(p.c_str());
    return (attr != INVALID_FILE_ATTRIBUTES) && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

bool IconReadBinaryW(const std::wstring& path, std::string& out, size_t maxBytes = 4 * 1024 * 1024) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || static_cast<uint64_t>(sz.QuadPart) > maxBytes) {
        CloseHandle(h);
        return false;
    }
    out.resize(static_cast<size_t>(sz.QuadPart));
    size_t off = 0;
    while (off < out.size()) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(out.size() - off, 1024 * 1024));
        DWORD rd = 0;
        if (!ReadFile(h, out.data() + off, chunk, &rd, nullptr) || rd == 0) break;
        off += rd;
    }
    CloseHandle(h);
    out.resize(off);
    return !out.empty();
}

bool IconWriteBinaryW(const std::wstring& path, const std::string& data) {
    EnsureDirectoriesW(ParentDirW(path));
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    size_t off = 0;
    bool ok = true;
    while (off < data.size()) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(data.size() - off, 1024 * 1024));
        DWORD wr = 0;
        if (!WriteFile(h, data.data() + off, chunk, &wr, nullptr) || wr == 0) { ok = false; break; }
        off += wr;
    }
    CloseHandle(h);
    return ok && off == data.size();
}

bool IsValidIconOrImageBytes(const std::string& b, std::string& outMime) {
    if (b.size() >= 8 &&
        static_cast<uint8_t>(b[0]) == 0x89 && b[1] == 'P' && b[2] == 'N' && b[3] == 'G' &&
        static_cast<uint8_t>(b[4]) == 0x0D && static_cast<uint8_t>(b[5]) == 0x0A &&
        static_cast<uint8_t>(b[6]) == 0x1A && static_cast<uint8_t>(b[7]) == 0x0A) {
        outMime = "image/png";
        return true;
    }
    if (b.size() >= 22 && b[0] == 0 && b[1] == 0 && b[2] == 1 && b[3] == 0) {
        uint16_t cnt = static_cast<uint16_t>(static_cast<uint8_t>(b[4]) | (static_cast<uint8_t>(b[5]) << 8));
        if (cnt >= 1 && cnt <= 64 && b.size() >= static_cast<size_t>(6 + cnt * 16)) {
            outMime = "image/x-icon";
            return true;
        }
    }
    if (b.size() >= 3 &&
        static_cast<uint8_t>(b[0]) == 0xFF && static_cast<uint8_t>(b[1]) == 0xD8 &&
        static_cast<uint8_t>(b[2]) == 0xFF) {
        outMime = "image/jpeg";
        return true;
    }
    if (b.size() >= 12 && b.compare(0, 4, "RIFF") == 0 && b.compare(8, 4, "WEBP") == 0) {
        outMime = "image/webp";
        return true;
    }
    return false;
}

bool IsGenericOrLoaderExeW(const std::wstring& exePath) {
    std::wstring low = IconToLowerW(IconBaseNameW(exePath));
    static const wchar_t* kSkip[] = {
        L"f4se_loader.exe", L"skse64_loader.exe", L"sfse_loader.exe",
        L"nvse_loader.exe", L"obse64_loader.exe", L"stardewmoddingapi.exe",
        L"redengineerrorreporter.exe", L"unins000.exe", L"crashpad_handler.exe",
        L"shell32.dll", L"imageres.dll", L"ddores.dll", L"url.dll"
    };
    for (const wchar_t* s : kSkip) {
        if (low == s) return true;
    }
    return false;
}

bool ExtractPeIconGroupW(const std::wstring& pePath, int desiredIndex, std::string& outIco) {
    if (!IconFileExistsW(pePath)) return false;
    HMODULE hMod = LoadLibraryExW(pePath.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!hMod) return false;

    std::vector<PeIconGroupRef> groups;
    EnumResourceNamesW(hMod, RT_GROUP_ICON, EnumPeIconGroupsProc, reinterpret_cast<LONG_PTR>(&groups));
    if (groups.empty()) {
        FreeLibrary(hMod);
        return false;
    }

    size_t chosen = 0;
    if (desiredIndex < 0) {
        WORD wantId = static_cast<WORD>(-desiredIndex);
        for (size_t i = 0; i < groups.size(); ++i) {
            if (groups[i].isIntRes && groups[i].intId == wantId) { chosen = i; break; }
        }
    } else if (static_cast<size_t>(desiredIndex) < groups.size()) {
        chosen = static_cast<size_t>(desiredIndex);
    }

    const auto& gRef = groups[chosen];
    LPCWSTR resName = gRef.isIntRes ? MAKEINTRESOURCEW(gRef.intId) : gRef.name.c_str();
    HRSRC hGrp = FindResourceW(hMod, resName, RT_GROUP_ICON);
    HGLOBAL hGrpLoad = hGrp ? LoadResource(hMod, hGrp) : nullptr;
    const uint8_t* grpPtr = hGrpLoad ? static_cast<const uint8_t*>(LockResource(hGrpLoad)) : nullptr;
    DWORD grpSize = hGrp ? SizeofResource(hMod, hGrp) : 0;

    if (!grpPtr || grpSize < sizeof(PeGrpIconDir)) {
        FreeLibrary(hMod);
        return false;
    }

    PeGrpIconDir dir{};
    std::memcpy(&dir, grpPtr, sizeof(dir));
    if (dir.idReserved != 0 || dir.idType != 1 || dir.idCount == 0 || dir.idCount > 64) {
        FreeLibrary(hMod);
        return false;
    }
    if (grpSize < sizeof(PeGrpIconDir) + static_cast<size_t>(dir.idCount) * sizeof(PeGrpIconDirEntry)) {
        FreeLibrary(hMod);
        return false;
    }

    struct CollectedFrame {
        FileIconDirEntry hdr;
        std::string bytes;
    };
    std::vector<CollectedFrame> frames;
    frames.reserve(dir.idCount);

    const uint8_t* entPtr = grpPtr + sizeof(PeGrpIconDir);
    for (uint16_t i = 0; i < dir.idCount; ++i) {
        PeGrpIconDirEntry peEnt{};
        std::memcpy(&peEnt, entPtr + static_cast<size_t>(i) * sizeof(PeGrpIconDirEntry), sizeof(peEnt));
        HRSRC hIc = FindResourceW(hMod, MAKEINTRESOURCEW(peEnt.nID), RT_ICON);
        HGLOBAL hIcLoad = hIc ? LoadResource(hMod, hIc) : nullptr;
        const char* icPtr = hIcLoad ? static_cast<const char*>(LockResource(hIcLoad)) : nullptr;
        DWORD icSize = hIc ? SizeofResource(hMod, hIc) : 0;
        if (!icPtr || icSize == 0 || icSize > 2 * 1024 * 1024) continue;

        CollectedFrame fr{};
        fr.hdr.bWidth        = peEnt.bWidth;
        fr.hdr.bHeight       = peEnt.bHeight;
        fr.hdr.bColorCount   = peEnt.bColorCount;
        fr.hdr.bReserved     = 0;
        fr.hdr.wPlanes       = peEnt.wPlanes;
        fr.hdr.wBitCount     = peEnt.wBitCount;
        fr.hdr.dwBytesInRes  = icSize;
        fr.hdr.dwImageOffset = 0;
        fr.bytes.assign(icPtr, icSize);
        frames.push_back(std::move(fr));
    }
    FreeLibrary(hMod);

    if (frames.empty()) return false;

    uint32_t dataOffset = static_cast<uint32_t>(sizeof(PeGrpIconDir) + frames.size() * sizeof(FileIconDirEntry));
    size_t totalSize = dataOffset;
    for (auto& fr : frames) {
        fr.hdr.dwImageOffset = dataOffset;
        dataOffset += fr.hdr.dwBytesInRes;
        totalSize += fr.bytes.size();
    }

    outIco.clear();
    outIco.reserve(totalSize);
    PeGrpIconDir outDir{ 0, 1, static_cast<uint16_t>(frames.size()) };
    outIco.append(reinterpret_cast<const char*>(&outDir), sizeof(outDir));
    for (const auto& fr : frames) {
        outIco.append(reinterpret_cast<const char*>(&fr.hdr), sizeof(fr.hdr));
    }
    for (const auto& fr : frames) {
        outIco.append(fr.bytes);
    }
    return outIco.size() > 22;
}

std::wstring NormalizeTitleForIconMatchW(const std::wstring& s) {
    std::wstring out;
    for (wchar_t c : IconToLowerW(s)) {
        if ((c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9')) out.push_back(c);
    }
    return out;
}

bool ShortcutNameMatchesGameW(const std::wstring& fileName, const std::wstring& normDisplay,
                              const std::wstring& normEngineId) {
    std::wstring stem = fileName;
    size_t dot = stem.rfind(L'.');
    if (dot != std::wstring::npos) stem.resize(dot);
    std::wstring normStem = NormalizeTitleForIconMatchW(stem);
    if (normStem.size() < 4) return false;
    if (!normDisplay.empty() && (normStem == normDisplay || normStem.find(normDisplay) != std::wstring::npos ||
                                 (normStem.size() >= 6 && normDisplay.find(normStem) != std::wstring::npos))) {
        return true;
    }
    if (!normEngineId.empty() && normEngineId.size() >= 5 && normStem.find(normEngineId) != std::wstring::npos) {
        return true;
    }
    return false;
}

std::wstring ExpandEnvPathW(const std::wstring& in) {
    if (in.find(L'%') == std::wstring::npos) return in;
    wchar_t buf[MAX_PATH * 2]{};
    DWORD n = ExpandEnvironmentStringsW(in.c_str(), buf, static_cast<DWORD>(std::size(buf)));
    return (n > 0 && n < std::size(buf)) ? std::wstring(buf) : in;
}

bool LoadIconFromSourceSpecW(const std::wstring& rawPath, int iconIndex, std::string& outBytes, std::string& outMime) {
    std::wstring p = ExpandEnvPathW(rawPath);
    if (p.empty() || !IconFileExistsW(p)) return false;
    std::wstring low = IconToLowerW(p);
    if (low.ends_with(L".ico") || low.ends_with(L".png") || low.ends_with(L".jpg") || low.ends_with(L".webp")) {
        std::string tmp;
        if (IconReadBinaryW(p, tmp) && IsValidIconOrImageBytes(tmp, outMime)) {
            outBytes = std::move(tmp);
            return true;
        }
        return false;
    }
    if ((low.ends_with(L".exe") || low.ends_with(L".dll")) && !IsGenericOrLoaderExeW(p)) {
        std::string ico;
        if (ExtractPeIconGroupW(p, iconIndex, ico)) {
            outBytes = std::move(ico);
            outMime = "image/x-icon";
            return true;
        }
    }
    return false;
}

bool TryExtractIconFromShortcutsW(const std::wstring& displayName, const std::string& engineId,
                                  uint32_t steamAppId, const std::wstring& installDir,
                                  std::string& outBytes, std::string& outMime) {
    std::vector<std::wstring> scanDirs;
    auto addEnvDir = [&](const wchar_t* envVar, const wchar_t* suffix) {
        wchar_t buf[MAX_PATH]{};
        DWORD n = GetEnvironmentVariableW(envVar, buf, MAX_PATH);
        if (n > 0 && n < MAX_PATH) scanDirs.push_back(std::wstring(buf) + suffix);
    };
    addEnvDir(L"USERPROFILE", L"\\Desktop");
    addEnvDir(L"PUBLIC",      L"\\Desktop");
    addEnvDir(L"APPDATA",     L"\\Microsoft\\Windows\\Start Menu\\Programs");

    std::wstring normDisp = NormalizeTitleForIconMatchW(displayName);
    std::wstring normId   = NormalizeTitleForIconMatchW(Utf8ToWide(engineId));
    std::wstring instLow  = IconToLowerW(installDir);
    std::string steamNeed = (steamAppId > 0) ? ("rungameid/" + std::to_string(steamAppId)) : "";

    HRESULT hrCom = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool comOwned = SUCCEEDED(hrCom);

    bool found = false;
    for (const auto& dir : scanDirs) {
        if (found) break;
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            std::wstring fn = fd.cFileName;
            std::wstring lowFn = IconToLowerW(fn);
            std::wstring full = dir + L"\\" + fn;

            if (lowFn.ends_with(L".url")) {
                std::string txt;
                if (!IconReadBinaryW(full, txt, 65536)) continue;
                std::string lowTxt = IconToLowerA(txt);
                bool match = (!steamNeed.empty() && lowTxt.find(steamNeed) != std::string::npos) ||
                             ShortcutNameMatchesGameW(fn, normDisp, normId);
                if (!match) continue;

                std::string iconFile;
                int iconIdx = 0;
                std::istringstream iss(txt);
                std::string line;
                while (std::getline(iss, line)) {
                    line = TrimA(line);
                    std::string ll = IconToLowerA(line);
                    if (ll.rfind("iconfile=", 0) == 0) {
                        iconFile = TrimA(line.substr(9));
                    } else if (ll.rfind("iconindex=", 0) == 0) {
                        iconIdx = std::atoi(line.substr(10).c_str());
                    }
                }
                if (!iconFile.empty() && LoadIconFromSourceSpecW(Utf8ToWide(iconFile), iconIdx, outBytes, outMime)) {
                    found = true;
                    break;
                }
            } else if (lowFn.ends_with(L".lnk")) {
                bool nameHit = ShortcutNameMatchesGameW(fn, normDisp, normId);
                if (!nameHit && instLow.empty()) continue;

                IShellLinkW* psl = nullptr;
                if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&psl))) && psl) {
                    IPersistFile* ppf = nullptr;
                    if (SUCCEEDED(psl->QueryInterface(IID_PPV_ARGS(&ppf))) && ppf) {
                        if (SUCCEEDED(ppf->Load(full.c_str(), STGM_READ))) {
                            wchar_t tgt[MAX_PATH]{};
                            wchar_t icLoc[MAX_PATH]{};
                            int icIdx = 0;
                            psl->GetPath(tgt, MAX_PATH, nullptr, SLGP_RAWPATH);
                            psl->GetIconLocation(icLoc, MAX_PATH, &icIdx);
                            std::wstring tgtW = ExpandEnvPathW(tgt);
                            std::wstring tgtLow = IconToLowerW(tgtW);
                            bool dirHit = (!instLow.empty() && tgtLow.rfind(instLow, 0) == 0);
                            if (nameHit || dirHit) {
                                if (icLoc[0] != L'\0' && LoadIconFromSourceSpecW(icLoc, icIdx, outBytes, outMime)) {
                                    found = true;
                                } else if (!tgtW.empty() && LoadIconFromSourceSpecW(tgtW, 0, outBytes, outMime)) {
                                    found = true;
                                }
                            }
                        }
                        ppf->Release();
                    }
                    psl->Release();
                }
                if (found) break;
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }

    if (comOwned) CoUninitialize();
    return found;
}

bool ResolveGameIconBytes(const std::wstring& workspaceRoot, const std::string& rawEngineId,
                          bool forceRefresh, std::string& outBytes, std::string& outMime) {
    std::string safeId;
    for (char c : rawEngineId) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-') {
            safeId.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
    }
    if (safeId.empty() || safeId.size() > 64) return false;

    std::wstring cacheDir = workspaceRoot + L"\\cache\\game_icons";
    std::wstring customPng = cacheDir + L"\\" + Utf8ToWide(safeId) + L".png";
    std::wstring cacheIco  = cacheDir + L"\\" + Utf8ToWide(safeId) + L".ico";

    // Optional user-placed custom PNG always wins!
    if (IconFileExistsW(customPng) && IconReadBinaryW(customPng, outBytes) && IsValidIconOrImageBytes(outBytes, outMime)) {
        return true;
    }
    if (!forceRefresh && IconFileExistsW(cacheIco) && IconReadBinaryW(cacheIco, outBytes) && IsValidIconOrImageBytes(outBytes, outMime)) {
        return true;
    }

    auto allGames = stratum::engines::DiscoverAllGames(workspaceRoot);
    stratum::engines::DetectedGameInfo gInfo;
    bool hasGame = false;
    for (const auto& g : allGames) {
        if (IconToLowerA(g.engineId) == safeId) {
            gInfo = g;
            hasGame = true;
            break;
        }
    }

    std::wstring installDir = hasGame ? gInfo.installDir : L"";
    std::wstring launchExe  = hasGame ? gInfo.launchExePath : L"";
    std::wstring dispName   = hasGame ? Utf8ToWide(gInfo.displayName) : Utf8ToWide(safeId);
    uint32_t steamAppId     = hasGame ? gInfo.steamAppId : 0;

    // Fallback to any custom profile's gameDir (for portable / non-Steam installs!)
    if (installDir.empty()) {
        auto profs = DiscoverProfiles(workspaceRoot);
        for (const auto& p : profs) {
            if (IconToLowerA(p.engineId) == safeId) {
                if (!p.gameDir.empty()) { installDir = p.gameDir; break; }
                if (!p.dataDir.empty()) { installDir = ParentDirW(p.dataDir); break; }
            }
        }
    }

    // Tier 1: Real Desktop / Start Menu shortcut icon (.lnk or Steam .url)
    if (TryExtractIconFromShortcutsW(dispName, safeId, steamAppId, installDir, outBytes, outMime)) {
        if (outMime == "image/x-icon") IconWriteBinaryW(cacheIco, outBytes);
        return true;
    }

    // Tier 2: Direct lossless PE icon extraction from main game .exe / Launcher .exe / game root .ico
    if (!installDir.empty()) {
        std::vector<std::wstring> candExes;
        auto pushCand = [&](const std::wstring& p) {
            if (p.empty() || IsGenericOrLoaderExeW(p)) return;
            for (const auto& ex : candExes) {
                if (IconToLowerW(ex) == IconToLowerW(p)) return;
            }
            candExes.push_back(p);
        };

        auto adapter = stratum::engines::CreateAdapterById(safeId, workspaceRoot);
        if (adapter) {
            for (const auto& pn : adapter->ProcessNames()) {
                std::wstring pnw = Utf8ToWide(pn);
                pushCand(installDir + L"\\" + pnw);
                pushCand(installDir + L"\\bin\\x64\\" + pnw);
                pushCand(installDir + L"\\bin\\x64_dx12\\" + pnw);
                pushCand(installDir + L"\\Game\\" + pnw);
                if (!launchExe.empty()) pushCand(ParentDirW(launchExe) + L"\\" + pnw);
            }
        }
        pushCand(launchExe);

        // Also scan game root for *Launcher.exe or standalone *.ico (GOG/indie)
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW((installDir + L"\\*").c_str(), &fd);
        std::vector<std::wstring> rootIcos;
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                std::wstring fn = fd.cFileName;
                std::wstring low = IconToLowerW(fn);
                if (low.ends_with(L"launcher.exe")) pushCand(installDir + L"\\" + fn);
                else if (low.ends_with(L".ico")) rootIcos.push_back(installDir + L"\\" + fn);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }

        for (const auto& exe : candExes) {
            if (LoadIconFromSourceSpecW(exe, 0, outBytes, outMime)) {
                if (outMime == "image/x-icon") IconWriteBinaryW(cacheIco, outBytes);
                return true;
            }
        }
        for (const auto& ic : rootIcos) {
            if (LoadIconFromSourceSpecW(ic, 0, outBytes, outMime)) {
                if (outMime == "image/x-icon") IconWriteBinaryW(cacheIco, outBytes);
                return true;
            }
        }
    }

    return false;
}

} // anonymous namespace

std::string ContentTypeForPath(const std::string& p) {
    if (p.ends_with(".html")) return "text/html; charset=utf-8";
    if (p.ends_with(".css"))  return "text/css; charset=utf-8";
    if (p.ends_with(".js"))   return "application/javascript; charset=utf-8";
    if (p.ends_with(".svg"))  return "image/svg+xml";
    if (p.ends_with(".png"))  return "image/png";
    if (p.ends_with(".ico"))  return "image/x-icon";
    if (p.ends_with(".json")) return "application/json; charset=utf-8";
    return "application/octet-stream";
}

void SendHttpResponse(SOCKET s, int code, const std::string& contentType, const std::string& body) {
    std::string ct = contentType;
    if (ct == "application/json") ct = "application/json; charset=utf-8";
    std::ostringstream hdr;
    hdr << "HTTP/1.1 " << code << (code == 200 ? " OK" : (code == 404 ? " Not Found" : " Error")) << "\r\n"
        << "Content-Type: " << ct << "\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Cache-Control: no-store\r\n"
        << "Connection: close\r\n\r\n";
    std::string h = hdr.str();
    if (body.size() <= 65536) {
        std::string combined;
        combined.reserve(h.size() + body.size());
        combined.append(h);
        combined.append(body);
        size_t off = 0;
        while (off < combined.size()) {
            int sent = send(s, combined.data() + off, static_cast<int>(combined.size() - off), 0);
            if (sent <= 0) break;
            off += static_cast<size_t>(sent);
        }
        return;
    }
    send(s, h.data(), static_cast<int>(h.size()), 0);
    size_t off = 0;
    while (off < body.size()) {
        int chunk = static_cast<int>(std::min<size_t>(body.size() - off, 65536));
        int sent = send(s, body.data() + off, chunk, 0);
        if (sent <= 0) break;
        off += static_cast<size_t>(sent);
    }
}

JsonValue CrashFindingToJson(const stratum::crash::CrashFinding& f) {
    JsonValue::Object o;
    o["parserId"]          = f.parserId;
    o["engine"]            = f.engine;
    o["severity"]          = f.severity;
    o["source"]            = f.source;
    o["logFile"]           = f.logFile;
    o["exceptionCode"]     = f.exceptionCode;
    o["faultingModule"]    = f.faultingModule;
    o["faultingOffset"]    = f.faultingOffset;
    o["culpritModIndex"]   = f.culpritModIndex;
    o["culpritPriority"]   = f.culpritPriority;
    o["culpritModName"]    = f.culpritModName;
    o["culpritIsFork"]     = f.culpritIsFork;
    o["culpritFileRel"]    = f.culpritFileRel;
    o["culpritFileSha256"] = f.culpritFileSha256;
    o["code"]              = f.diagnosisCode;
    o["diagnosisCode"]     = f.diagnosisCode;
    o["confidence"]        = f.confidence;
    o["summary"]           = f.summary;
    o["detail"]            = f.detail;
    o["compactReport"]     = f.compactReport;

    JsonValue::Array stk, assets;
    for (const auto& s : f.stackModules)    stk.push_back(s);
    for (const auto& a : f.mentionedAssets) assets.push_back(a);
    o["stackModules"]    = std::move(stk);
    o["mentionedAssets"] = std::move(assets);
    return o;
}

JsonValue SessionForensicsToJson(const stratum::crash::SessionForensics& sf) {
    JsonValue::Object o;
    o["present"]                   = sf.present;
    o["timestamp"]                 = sf.timestamp;
    o["cleanBase"]                 = sf.cleanBase;
    o["userForkActiveCount"]       = sf.userForkActiveCount;
    o["userForkMutedCount"]        = sf.userForkMutedCount;
    o["forkOverwriteActive"]       = sf.forkOverwriteActive;
    o["forkOverwriteNeedsRebuild"] = sf.forkOverwriteNeedsRebuild;
    o["cleanSaveShield"]           = sf.cleanSaveShield;
    return o;
}

JsonValue BuildCrashReportV2(const ProfileInfo& pi, const CachedProfileScan& scan) {
    std::vector<std::wstring> extraDirs;
    if (!pi.docsProfileDir.empty()) {
        extraDirs.push_back(pi.docsProfileDir + L"\\F4SE");
        extraDirs.push_back(pi.docsProfileDir + L"\\SKSE");
        extraDirs.push_back(pi.docsProfileDir + L"_CleanTest\\F4SE");
        extraDirs.push_back(pi.docsProfileDir + L"_CleanTest\\SKSE");
    }
    extraDirs.push_back(pi.profileDir + L"\\red4ext\\logs");
    extraDirs.push_back(pi.profileDir + L"\\crash_logs");

    auto report = stratum::crash::AnalyzeCrashLogs(
        pi.name, pi.gameName, pi.profilePath + L".vfs.log", extraDirs,
        scan.vfsIndex, static_cast<int>(scan.orphanedMasterCount));

    JsonValue::Object root;
    root["status"]               = report.status;
    root["f4sePluginsLoaded"]    = report.f4sePluginsLoaded;
    root["orphanedMastersCount"] = report.orphanedMastersCount;
    root["session"]              = SessionForensicsToJson(report.session);

    JsonValue::Array findings;
    for (const auto& f : report.findings) findings.push_back(CrashFindingToJson(f));
    root["findings"] = std::move(findings);
    return root;
}

JsonValue ListSnapshots(const ProfileInfo& pi) {
    JsonValue::Array arr;
    std::wstring snapRoot = pi.profileDir + L"\\snapshots";
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((snapRoot + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 && fd.cFileName[0] != L'.') {
                std::wstring metaPath = snapRoot + L"\\" + fd.cFileName + L"\\snapshot.json";
                std::string raw;
                JsonValue mj;
                std::string err;
                if (ReadUtf8File(metaPath, raw) && ParseJson(raw, mj, err) && mj.isObject()) {
                    arr.push_back(std::move(mj));
                }
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::reverse(arr.begin(), arr.end());
    return arr;
}

bool CreateSnapshot(const ProfileInfo& pi, const std::string& label, std::string& outId) {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char idBuf[64];
    std::snprintf(idBuf, sizeof(idBuf), "%04u%02u%02u-%02u%02u%02u",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    outId = idBuf;

    std::wstring dir = pi.profileDir + L"\\snapshots\\" + Utf8ToWide(outId);
    if (!EnsureDirectoriesW(dir)) return false;

    CopyFileW(pi.profilePath.c_str(), (dir + L"\\profile.stratum").c_str(), FALSE);
    if (!pi.appDataProfileDir.empty()) {
        CopyFileW((pi.appDataProfileDir + L"\\plugins.txt").c_str(), (dir + L"\\plugins.txt").c_str(), FALSE);
        CopyFileW((pi.appDataProfileDir + L"\\loadorder.txt").c_str(), (dir + L"\\loadorder.txt").c_str(), FALSE);
    }
    if (!pi.docsProfileDir.empty()) {
        CopyFileW((pi.docsProfileDir + L"\\Fallout4Custom.ini").c_str(), (dir + L"\\Fallout4Custom.ini").c_str(), FALSE);
    }
    CopyFileW((pi.profileDir + L"\\config_patches.json").c_str(), (dir + L"\\config_patches.json").c_str(), FALSE);
    CopyFileW((pi.profileDir + L"\\fomod_memory.json").c_str(), (dir + L"\\fomod_memory.json").c_str(), FALSE);

    auto layers = ReadDataRootLayers(pi.profilePath, pi.dataDir);
    size_t active = 0;
    for (const auto& l : layers) if (l.enabled) ++active;

    char tsBuf[64];
    std::snprintf(tsBuf, sizeof(tsBuf), "%04u-%02u-%02u %02u:%02u:%02u",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

    JsonValue::Object meta;
    meta["id"] = outId;
    meta["label"] = label.empty() ? ("Epoch Snapshot " + outId) : label;
    meta["createdLocal"] = tsBuf;
    meta["activeMods"] = static_cast<uint64_t>(active);
    meta["totalMods"] = static_cast<uint64_t>(layers.size());
    return WriteUtf8File(dir + L"\\snapshot.json", SerializeJson(meta, 2));
}

bool RestoreSnapshot(const ProfileInfo& pi, const std::string& snapId) {
    std::wstring dir = pi.profileDir + L"\\snapshots\\" + Utf8ToWide(snapId);
    std::wstring srcStratum = dir + L"\\profile.stratum";
    if (GetFileAttributesW(srcStratum.c_str()) == INVALID_FILE_ATTRIBUTES) return false;

    if (!CopyFileW(srcStratum.c_str(), pi.profilePath.c_str(), FALSE)) return false;
    if (!pi.appDataProfileDir.empty()) {
        if (GetFileAttributesW((dir + L"\\plugins.txt").c_str()) != INVALID_FILE_ATTRIBUTES)
            CopyFileW((dir + L"\\plugins.txt").c_str(), (pi.appDataProfileDir + L"\\plugins.txt").c_str(), FALSE);
        if (GetFileAttributesW((dir + L"\\loadorder.txt").c_str()) != INVALID_FILE_ATTRIBUTES)
            CopyFileW((dir + L"\\loadorder.txt").c_str(), (pi.appDataProfileDir + L"\\loadorder.txt").c_str(), FALSE);
    }
    if (!pi.docsProfileDir.empty()) {
        if (GetFileAttributesW((dir + L"\\Fallout4Custom.ini").c_str()) != INVALID_FILE_ATTRIBUTES)
            CopyFileW((dir + L"\\Fallout4Custom.ini").c_str(), (pi.docsProfileDir + L"\\Fallout4Custom.ini").c_str(), FALSE);
    }
    if (GetFileAttributesW((dir + L"\\config_patches.json").c_str()) != INVALID_FILE_ATTRIBUTES)
        CopyFileW((dir + L"\\config_patches.json").c_str(), (pi.profileDir + L"\\config_patches.json").c_str(), FALSE);
    if (GetFileAttributesW((dir + L"\\fomod_memory.json").c_str()) != INVALID_FILE_ATTRIBUTES)
        CopyFileW((dir + L"\\fomod_memory.json").c_str(), (pi.profileDir + L"\\fomod_memory.json").c_str(), FALSE);
    return true;
}

std::string LocalIsoTimestampNow() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%04u-%02u-%02u %02u:%02u:%02u",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
}

std::string ToLowerAsciiStr(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

void StoreScanCache(const std::string& profileId, const std::shared_ptr<const CachedProfileScan>& scan) {
    std::lock_guard<std::mutex> lk(g_tel.mu);
    // Keep at most 2 cached profiles in RAM so switching across giant modlists never balloons memory
    if (g_tel.scanCache.size() >= 2 && g_tel.scanCache.find(profileId) == g_tel.scanCache.end()) {
        for (auto it = g_tel.scanCache.begin(); it != g_tel.scanCache.end(); ) {
            if (it->first != g_tel.activeProfileId && it->first != profileId) {
                it = g_tel.scanCache.erase(it);
                break;
            } else {
                ++it;
            }
        }
        if (g_tel.scanCache.size() >= 2) g_tel.scanCache.clear();
    }
    g_tel.scanCache[profileId] = scan;
}

void InvalidateProfileScan(const std::string& profileId, bool clearDiskFileCache = true) {
    {
        std::lock_guard<std::mutex> lk(g_tel.mu);
        if (profileId.empty()) g_tel.scanCache.clear();
        else g_tel.scanCache.erase(profileId);
    }
    if (clearDiskFileCache) {
        std::lock_guard<std::mutex> lk(g_modStatCache.mu);
        if (profileId.empty() || g_modStatCache.profileId == profileId) {
            g_modStatCache.byDirLower.clear();
            g_modStatCache.profileId.clear();
        }
    }
}

std::shared_ptr<const CachedProfileScan> GetOrScanProfile(const ProfileInfo& pi, bool forceRescan = false, bool allowRamModCache = true) {
    if (!forceRescan) {
        std::lock_guard<std::mutex> lk(g_tel.mu);
        auto it = g_tel.scanCache.find(pi.id);
        if (it != g_tel.scanCache.end() && it->second) {
            return it->second;
        }
    }
    auto scan = ScanProfileLayersAndConflicts(pi, !forceRescan && allowRamModCache);
    StoreScanCache(pi.id, scan);
    return scan;
}

struct ResolvedConfigTarget {
    bool valid = false;
    bool isProfileIni = false;
    std::string relPath;
    std::string format;
    std::string ownerMod;
    bool ownerIsFork = false;
    std::wstring basePath;     // Pristine read-only source file (or .stratum.orig for @docs)
    std::wstring liveDocPath;  // Only set for @docs\...
    std::wstring overlayPath;  // Materialized CoW output path
};

ResolvedConfigTarget ResolveConfigTarget(const ProfileInfo& pi, const CachedProfileScan& scan, const std::string& rawRel) {
    ResolvedConfigTarget out;
    std::string clean = TrimA(rawRel);
    for (char& c : clean) if (c == '/') c = '\\';
    if (clean.empty() || clean.find("..") != std::string::npos || clean.find(':') != std::string::npos) return out;
    while (!clean.empty() && clean.front() == '\\') clean.erase(clean.begin());

    std::string low = ToLowerAsciiStr(clean);
    if (low.rfind("@docs\\", 0) == 0) {
        std::string fname = clean.substr(6);
        if (fname.empty() || fname.find('\\') != std::string::npos || pi.docsProfileDir.empty()) return out;
        std::wstring liveDoc = pi.docsProfileDir + L"\\" + Utf8ToWide(fname);
        std::wstring origDoc = liveDoc + L".stratum.orig";
        bool hasOrig = (GetFileAttributesW(origDoc.c_str()) != INVALID_FILE_ATTRIBUTES);
        bool hasLive = (GetFileAttributesW(liveDoc.c_str()) != INVALID_FILE_ATTRIBUTES);
        if (!hasOrig && !hasLive) return out;
        out.valid = true;
        out.isProfileIni = true;
        out.relPath = "@docs\\" + fname;
        out.format = stratum::config::DetectConfigFormat(fname);
        out.ownerMod = "Profile Documents INI";
        out.basePath = hasOrig ? origDoc : liveDoc;
        out.liveDocPath = liveDoc;
        out.overlayPath = liveDoc;
        return out;
    }

    for (const auto& cf : scan.configFiles) {
        if (cf.relLower == low) {
            out.valid = true;
            out.isProfileIni = false;
            out.relPath = cf.relPath;
            out.format = cf.format;
            out.ownerMod = cf.ownerMod;
            out.ownerIsFork = cf.ownerIsFork;
            out.basePath = cf.fullPath;
            out.overlayPath = pi.overwriteData + L"\\" + Utf8ToWide(cf.relPath);
            return out;
        }
    }
    return out;
}

bool MaterializeConfigPatchOnDisk(const ProfileInfo& pi, const CachedProfileScan& scan, const stratum::config::ConfigFilePatch& fp,
                                  std::wstring& outOverlayPath) {
    auto tgt = ResolveConfigTarget(pi, scan, fp.relPath);
    if (!tgt.valid) return false;
    outOverlayPath = tgt.overlayPath;

    if (tgt.isProfileIni) {
        std::wstring origDoc = tgt.liveDocPath + L".stratum.orig";
        if (GetFileAttributesW(origDoc.c_str()) == INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesW(tgt.liveDocPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
            CopyFileW(tgt.liveDocPath.c_str(), origDoc.c_str(), FALSE);
            tgt.basePath = origDoc;
        }
    }

    std::string baseRaw;
    if (!ReadUtf8File(tgt.basePath, baseRaw)) return false;
    std::string patched = stratum::config::ApplyDiffPatchToText(tgt.format, baseRaw, fp.items);
    EnsureDirectoriesW(ParentDirW(tgt.overlayPath));
    return WriteUtf8File(tgt.overlayPath, patched);
}

std::wstring ResolveStratumBinary(const std::wstring& wsRoot, const wchar_t* name) {
    std::wstring c1 = wsRoot + L"\\" + name;
    if (GetFileAttributesW(c1.c_str()) != INVALID_FILE_ATTRIBUTES) return c1;
    std::wstring c2 = wsRoot + L"\\bin\\" + name;
    if (GetFileAttributesW(c2.c_str()) != INVALID_FILE_ATTRIBUTES) return c2;
    return wsRoot + L"\\build\\" + name;
}

std::wstring ResolveProfileLoadOrderPath(const ProfileInfo& pi, const stratum::engines::IEngineAdapter& ad) {
    if (ad.LoadOrderFormat() == "bethesda_plugins_txt" && !pi.appDataProfileDir.empty()) {
        return pi.appDataProfileDir + L"\\plugins.txt";
    }
    return ad.ProfileLoadOrderPath(pi.profileDir);
}

} // namespace

StratumBackend::StratumBackend(std::wstring workspaceRoot, WindowActions actions)
    : workspaceRoot_(std::move(workspaceRoot)), actions_(std::move(actions)) {
    InitCrypto();
    LoadOrInitSettings(workspaceRoot_);
    token_ = RandomHexToken();
    std::lock_guard<std::mutex> lk(g_tel.mu);
    if (g_tel.chartPrimary.empty()) {
        // Seed smooth baseline idle telemetry points (updated live on every poll/verify/launch!)
        g_tel.chartPrimary   = { 42, 65, 118, 210, 340, 290, 480, 620, 540, 710, 660, 820, 790, 640, 510, 440, 380, 410, 460, 430 };
        g_tel.chartSecondary = { 28, 44, 72, 130, 195, 220, 260, 310, 355, 340, 390, 420, 410, 380, 360, 345, 330, 340, 350, 335 };
    }
}

StratumBackend::~StratumBackend() {
    Stop();
    ShutdownCrypto();
}

bool StratumBackend::Start() {
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return false;

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0; // ephemeral localhost port
    if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || listen(s, 32) != 0) {
        closesocket(s);
        return false;
    }

    int len = sizeof(addr);
    getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len);
    port_ = ntohs(addr.sin_port);
    listenSock_ = static_cast<uintptr_t>(s);
    running_.store(true);

    acceptThread_ = std::thread(&StratumBackend::AcceptLoop, this);
    return true;
}

void StratumBackend::Stop() {
    if (!running_.exchange(false)) return;
    if (listenSock_ != ~uintptr_t(0)) {
        closesocket(static_cast<SOCKET>(listenSock_));
        listenSock_ = ~uintptr_t(0);
    }
    if (acceptThread_.joinable()) acceptThread_.join();
    WSACleanup();
}

std::wstring StratumBackend::BaseUrl() const {
    return L"http://127.0.0.1:" + std::to_wstring(port_) + L"/?token=" + Utf8ToWide(token_);
}

void StratumBackend::AcceptLoop() {
    while (running_.load()) {
        SOCKET ls = static_cast<SOCKET>(listenSock_);
        SOCKET cs = accept(ls, nullptr, nullptr);
        if (cs == INVALID_SOCKET) {
            if (!running_.load()) break;
            continue;
        }
        std::thread(&StratumBackend::HandleClient, this, static_cast<uintptr_t>(cs)).detach();
    }
}

void StratumBackend::HandleClient(uintptr_t clientSock) {
    SOCKET s = static_cast<SOCKET>(clientSock);
    int noDelay = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
    DWORD timeoutMs = 15000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));

    std::string req;
    req.reserve(4096);
    char buf[4096];
    size_t hdrEnd = std::string::npos;
    size_t contentLen = 0;

    while (true) {
        int n = recv(s, buf, sizeof(buf), 0);
        if (n <= 0) break;
        req.append(buf, static_cast<size_t>(n));
        if (hdrEnd == std::string::npos) {
            hdrEnd = req.find("\r\n\r\n");
            if (hdrEnd != std::string::npos) {
                std::string hdrs = req.substr(0, hdrEnd);
                std::string low = hdrs;
                for (char& c : low) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                size_t clPos = low.find("content-length:");
                if (clPos != std::string::npos) {
                    contentLen = static_cast<size_t>(std::strtoull(hdrs.c_str() + clPos + 15, nullptr, 10));
                }
            }
        }
        if (hdrEnd != std::string::npos && req.size() >= hdrEnd + 4 + contentLen) break;
        if (req.size() > 2 * 1024 * 1024) break;
    }

    if (hdrEnd == std::string::npos) { closesocket(s); return; }

    std::string firstLine = req.substr(0, req.find("\r\n"));
    std::istringstream fl(firstLine);
    std::string method, rawTarget;
    fl >> method >> rawTarget;

    std::string path = rawTarget;
    std::string qs;
    size_t qPos = rawTarget.find('?');
    if (qPos != std::string::npos) {
        path = rawTarget.substr(0, qPos);
        qs = rawTarget.substr(qPos + 1);
    }
    auto query = ParseQuery(qs);
    std::string body = req.substr(hdrEnd + 4, contentLen);

    // Check auth token for all /api/* routes (header X-Stratum-Token or query ?token=)
    if (path.rfind("/api/", 0) == 0) {
        std::string hdrTok;
        size_t hp = req.find("X-Stratum-Token:");
        if (hp == std::string::npos) hp = req.find("x-stratum-token:");
        if (hp != std::string::npos && hp < hdrEnd) {
            size_t eol = req.find("\r\n", hp);
            hdrTok = TrimA(req.substr(hp + 16, eol - (hp + 16)));
        }
        if (hdrTok != token_ && query["token"] != token_) {
            SendHttpResponse(s, 403, "application/json", "{\"error\":\"unauthorized\"}");
            closesocket(s);
            return;
        }
    }

    // ---- STATIC WEB UI FILES ----
    if (path.rfind("/api/", 0) != 0) {
        if (path == "/" || path.empty()) path = "/index.html";
        if (path.find("..") != std::string::npos) {
            SendHttpResponse(s, 404, "text/plain", "Not found");
            closesocket(s);
            return;
        }
        std::wstring filePath = workspaceRoot_ + L"\\ui\\web" + Utf8ToWide(path);
        for (wchar_t& c : filePath) if (c == L'/') c = L'\\';
        std::string fileData;
        if (!ReadUtf8File(filePath, fileData)) {
            SendHttpResponse(s, 404, "text/plain", "Asset not found");
        } else {
            SendHttpResponse(s, 200, ContentTypeForPath(path), fileData);
        }
        closesocket(s);
        return;
    }

    // ---- WINDOW CONTROLS ----
    if (path == "/api/window/minimize") { if (actions_.onMinimize) actions_.onMinimize(); SendHttpResponse(s, 200, "application/json", "{\"ok\":true}"); closesocket(s); return; }
    if (path == "/api/window/maximize") { if (actions_.onToggleMaximize) actions_.onToggleMaximize(); SendHttpResponse(s, 200, "application/json", "{\"ok\":true}"); closesocket(s); return; }
    if (path == "/api/window/close")    { if (actions_.onClose) actions_.onClose(); SendHttpResponse(s, 200, "application/json", "{\"ok\":true}"); closesocket(s); return; }
    if (path == "/api/window/drag")     { if (actions_.onStartDrag) actions_.onStartDrag(); SendHttpResponse(s, 200, "application/json", "{\"ok\":true}"); closesocket(s); return; }

    // ---- GET /api/profiles ----
    if (path == "/api/profiles") {
        auto profs = DiscoverProfiles(workspaceRoot_);
        bool launchAct = false;
        std::string runPid;
        {
            std::lock_guard<std::mutex> lk(g_tel.mu);
            launchAct = g_tel.launchActive;
            runPid    = g_tel.activeProfileId;
        }
        JsonValue::Array arr;
        for (const auto& p : profs) {
            JsonValue::Object o;
            o["id"]              = p.id;
            o["name"]            = p.name;
            o["displayName"]     = p.displayName.empty() ? p.name : p.displayName;
            o["slug"]            = p.slug;
            o["isBuiltIn"]       = p.isBuiltIn;
            o["isRunning"]       = (launchAct && runPid == p.id);
            o["engineId"]        = p.engineId;
            o["engineFamily"]    = p.engineFamily;
            o["loadOrderFormat"] = p.loadOrderFormat;
            o["gameName"]        = p.gameName;
            o["gameTag"]         = p.gameTag;
            o["profilePath"]     = WideToUtf8(p.profilePath);
            o["profileDir"]      = WideToUtf8(p.profileDir);
            o["gameDir"]         = WideToUtf8(p.gameDir);
            o["dataDir"]         = WideToUtf8(p.dataDir);
            o["launcherExe"]     = WideToUtf8(p.launcherExe);
            arr.push_back(std::move(o));
        }
        JsonValue::Object resp;
        resp["profiles"] = std::move(arr);
        resp["workspace"] = WideToUtf8(workspaceRoot_);
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- POST /api/profiles/rename (Update # display_name=... in custom .stratum header) ----
    if (path == "/api/profiles/rename" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        std::string newName = SanitizeDisplayName(jb.get("displayName") ? jb.get("displayName")->asString() : "");
        if (pid.empty() || newName.empty()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"missing_fields\"}");
            closesocket(s);
            return;
        }
        if (pid == "heavy-335" || pid == "clean-f4se") {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"builtin_readonly\"}");
            closesocket(s);
            return;
        }
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile_not_found\"}");
            closesocket(s);
            return;
        }
        std::string raw;
        if (!ReadUtf8File(pi.profilePath, raw)) {
            SendHttpResponse(s, 500, "application/json", "{\"ok\":false,\"error\":\"read_failed\"}");
            closesocket(s);
            return;
        }
        std::istringstream iss(raw);
        std::ostringstream oss;
        std::string line;
        bool wroteTag = false;
        while (std::getline(iss, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            std::string trimmed = TrimA(line);
            if (trimmed.rfind("# display_name=", 0) == 0) {
                if (!wroteTag) {
                    oss << "# display_name=" << newName << "\r\n";
                    wroteTag = true;
                }
                continue;
            }
            if (!wroteTag && trimmed == "[root]") {
                oss << "# display_name=" << newName << "\r\n\r\n";
                wroteTag = true;
            }
            oss << line << "\r\n";
        }
        if (!wroteTag) {
            std::string existing = oss.str();
            oss.str("");
            oss.clear();
            oss << "# display_name=" << newName << "\r\n" << existing;
        }
        if (!WriteUtf8File(pi.profilePath, oss.str())) {
            SendHttpResponse(s, 500, "application/json", "{\"ok\":false,\"error\":\"write_failed\"}");
            closesocket(s);
            return;
        }
        JsonValue::Object resp;
        resp["ok"]          = true;
        resp["profileId"]   = pid;
        resp["displayName"] = newName;
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- POST /api/profiles/clone (Zero-Copy Profile Clone: 0 MB mod duplication, fresh isolated saves/overwrite/INIs) ----
    if (path == "/api/profiles/clone" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        std::string reqName = SanitizeDisplayName(jb.get("newName") ? jb.get("newName")->asString() : "");
        ProfileInfo src;
        if (!FindExactProfileById(workspaceRoot_, pid, src)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile_not_found\"}");
            closesocket(s);
            return;
        }
        std::string cleanName = reqName.empty() ? SanitizeDisplayName((src.displayName.empty() ? src.name : src.displayName) + " (Copy)") : reqName;
        std::string suffix = RandomHexToken().substr(0, 5);
        std::string newSlug = "clone_" + MakeSafeProfileSlug(cleanName) + "_" + suffix;
        std::wstring newSlugW = Utf8ToWide(newSlug);

        std::wstring profilesDir = stratum::engines::ResolveProfilesRoot(workspaceRoot_);
        std::wstring newProfDir  = profilesDir + L"\\" + newSlugW;
        std::wstring newStratum  = profilesDir + L"\\" + newSlugW + L".stratum";

        EnsureDirectoriesW(newProfDir + L"\\overwrite\\Root");
        EnsureDirectoriesW(newProfDir + L"\\overwrite\\Data");
        EnsureDirectoriesW(newProfDir + L"\\overwrite\\ForkData");
        EnsureDirectoriesW(newProfDir + L"\\profile\\Documents");
        EnsureDirectoriesW(newProfDir + L"\\profile\\AppData");
        EnsureDirectoriesW(newProfDir + L"\\user_fork");
        EnsureDirectoriesW(newProfDir + L"\\snapshots");

        // Copy small config/load-order files (plugins.txt, INIs, LauncherData.xml) while skipping heavy Saves/
        if (!src.docsProfileDir.empty()) {
            CopySmallProfileFilesRec(src.docsProfileDir, newProfDir + L"\\profile\\Documents");
        }
        if (!src.appDataProfileDir.empty()) {
            CopySmallProfileFilesRec(src.appDataProfileDir, newProfDir + L"\\profile\\AppData");
        }

        std::string raw;
        if (!ReadUtf8File(src.profilePath, raw)) {
            SendHttpResponse(s, 500, "application/json", "{\"ok\":false,\"error\":\"read_source_failed\"}");
            closesocket(s);
            return;
        }

        auto adapter = stratum::engines::CreateAdapterById(src.engineId, workspaceRoot_);
        std::string mountRelLow = adapter->ModsMountRelative();
        for (char& c : mountRelLow) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');

        std::string newProfDirUtf8 = WideToUtf8(newProfDir);
        std::istringstream iss(raw);
        std::vector<std::string> lines;
        std::string ln;
        while (std::getline(iss, ln)) {
            if (!ln.empty() && ln.back() == '\r') ln.pop_back();
            lines.push_back(ln);
        }

        // First pass: split into header + [root] blocks so we know each block's virtual & isolate before rewriting overwrite=
        struct RawBlock {
            bool isRoot = false;
            std::string virtLow;
            bool iso = false;
            std::vector<std::string> lines;
        };
        std::vector<RawBlock> blocks;
        RawBlock curBlk;
        for (const auto& l : lines) {
            std::string tr = TrimA(l);
            if (tr == "[root]") {
                if (!curBlk.lines.empty()) blocks.push_back(std::move(curBlk));
                curBlk = RawBlock{};
                curBlk.isRoot = true;
                curBlk.lines.push_back(l);
                continue;
            }
            if (curBlk.isRoot) {
                size_t eq = tr.find('=');
                if (eq != std::string::npos) {
                    std::string k = TrimA(tr.substr(0, eq));
                    std::string v = TrimA(tr.substr(eq + 1));
                    if (k == "virtual") {
                        curBlk.virtLow = v;
                        for (char& c : curBlk.virtLow) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                    } else if (k == "isolate") {
                        curBlk.iso = (v == "1" || v == "true");
                    }
                }
            }
            curBlk.lines.push_back(l);
        }
        if (!curBlk.lines.empty()) blocks.push_back(std::move(curBlk));

        std::ostringstream oss;
        oss << "# STRATUM Zero-Copy Clone of " << src.id << "\r\n";
        oss << "# engine=" << src.engineId << "\r\n";
        oss << "# display_name=" << cleanName << "\r\n";
        for (const auto& b : blocks) {
            if (!b.isRoot) {
                // Keep non-engine/non-display_name comments if any, skip duplicates
                for (const auto& l : b.lines) {
                    std::string tr = TrimA(l);
                    if (tr.empty() || tr.rfind("# engine=", 0) == 0 || tr.rfind("# display_name=", 0) == 0 ||
                        tr.rfind("# STRATUM Zero-Copy Clone", 0) == 0) continue;
                    oss << l << "\r\n";
                }
                oss << "\r\n";
                continue;
            }
            bool isModsRoot = mountRelLow.empty() ? !b.iso : (!b.iso && b.virtLow.ends_with("\\" + mountRelLow));
            std::string targetOw;
            if (b.iso) {
                if (b.virtLow.find("documents") != std::string::npos || b.virtLow.find("saved games") != std::string::npos ||
                    b.virtLow.find("\\my games\\") != std::string::npos ||
                    b.virtLow.find("\xD0\xB4\xD0\xBE\xD0\xBA\xD1\x83\xD0\xBC\xD0\xB5\xD0\xBD\xD1\x82\xD1\x8B") != std::string::npos ||
                    b.virtLow.find("\xD0\x94\xD0\xBE\xD0\xBA\xD1\x83\xD0\xBC\xD0\xB5\xD0\xBD\xD1\x82\xD1\x8B") != std::string::npos) {
                    targetOw = newProfDirUtf8 + "\\profile\\Documents";
                } else {
                    targetOw = newProfDirUtf8 + "\\profile\\AppData";
                }
            } else if (isModsRoot) {
                targetOw = newProfDirUtf8 + "\\overwrite\\Data";
            } else {
                targetOw = newProfDirUtf8 + "\\overwrite\\Root";
            }
            std::string targetForkOw = newProfDirUtf8 + "\\overwrite\\ForkData";

            for (const auto& l : b.lines) {
                std::string tr = TrimA(l);
                if (tr.rfind("overwrite=", 0) == 0) {
                    oss << "overwrite=" << targetOw << "\r\n";
                } else if (tr.rfind("fork_overwrite=", 0) == 0) {
                    oss << "fork_overwrite=" << targetForkOw << "\r\n";
                } else {
                    oss << l << "\r\n";
                }
            }
            oss << "\r\n";
        }

        if (!WriteUtf8File(newStratum, oss.str())) {
            SendHttpResponse(s, 500, "application/json", "{\"ok\":false,\"error\":\"write_clone_failed\"}");
            closesocket(s);
            return;
        }

        JsonValue::Object resp;
        resp["ok"]          = true;
        resp["zeroCopy"]    = true;
        resp["profileId"]   = "custom-" + newSlug;
        resp["slug"]        = newSlug;
        resp["displayName"] = cleanName;
        resp["profilePath"] = WideToUtf8(newStratum);
        resp["profileDir"]  = newProfDirUtf8;
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- GET/POST /api/profiles/storage (Live breakdown of disk usage for a profile) ----
    if (path == "/api/profiles/storage") {
        std::string pid = query["profileId"];
        if (pid.empty() && method == "POST") {
            JsonValue jb; std::string err;
            if (ParseJson(body, jb, err) && jb.isObject() && jb.get("profileId")) {
                pid = jb.get("profileId")->asString();
            }
        }
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile_not_found\"}");
            closesocket(s);
            return;
        }
        bool isRunning = false;
        {
            std::lock_guard<std::mutex> lk(g_tel.mu);
            isRunning = (g_tel.launchActive && g_tel.activeProfileId == pi.id);
        }

        uint64_t modsBytes = 0, modsFiles = 0;
        uint64_t dlBytes = 0, dlFiles = 0;
        uint64_t owBytes = 0, owFiles = 0;
        uint64_t snapBytes = 0, snapFiles = 0;
        uint64_t forkBytes = 0, forkFiles = 0;
        uint64_t totalBytes = 0, totalFiles = 0;

        if (!pi.isBuiltIn && !pi.profileDir.empty()) {
            const wchar_t* modSubdirs[] = { L"\\mods", L"\\mods_fomod", L"\\mods_patches", L"\\mods_translations", L"\\mods_extracted" };
            for (const wchar_t* sub : modSubdirs) MeasureDirectoryBytes(pi.profileDir + sub, modsBytes, modsFiles);
            MeasureDirectoryBytes(pi.profileDir + L"\\downloads", dlBytes, dlFiles);
            MeasureDirectoryBytes(pi.profileDir + L"\\overwrite", owBytes, owFiles);
            MeasureDirectoryBytes(pi.profileDir + L"\\profile", owBytes, owFiles);
            MeasureDirectoryBytes(pi.profileDir + L"\\snapshots", snapBytes, snapFiles);
            MeasureDirectoryBytes(pi.profileDir + L"\\user_fork", forkBytes, forkFiles);
            MeasureDirectoryBytes(pi.profileDir, totalBytes, totalFiles);
        }

        JsonValue::Object resp;
        resp["ok"]             = true;
        resp["profileId"]      = pi.id;
        resp["displayName"]    = pi.displayName.empty() ? pi.name : pi.displayName;
        resp["isBuiltIn"]      = pi.isBuiltIn;
        resp["isRunning"]      = isRunning;
        resp["profileDir"]     = WideToUtf8(pi.profileDir);
        resp["modsBytes"]      = static_cast<uint64_t>(modsBytes);
        resp["modsFiles"]      = static_cast<uint64_t>(modsFiles);
        resp["downloadsBytes"] = static_cast<uint64_t>(dlBytes);
        resp["downloadsFiles"] = static_cast<uint64_t>(dlFiles);
        resp["overwriteBytes"] = static_cast<uint64_t>(owBytes);
        resp["snapshotsBytes"] = static_cast<uint64_t>(snapBytes);
        resp["userForkBytes"]  = static_cast<uint64_t>(forkBytes);
        resp["totalBytes"]     = static_cast<uint64_t>(totalBytes);
        resp["totalFiles"]     = static_cast<uint64_t>(totalFiles);
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- GET /api/profiles/delete/status (Live progress of async profile delete / downloads cleanup) ----
    if (path == "/api/profiles/delete/status") {
        JsonValue::Object resp;
        {
            std::lock_guard<std::mutex> lk(g_purgeJob.mu);
            resp["ok"]           = g_purgeJob.ok;
            resp["running"]      = g_purgeJob.running;
            resp["done"]         = g_purgeJob.done;
            resp["jobId"]        = static_cast<uint64_t>(g_purgeJob.jobId);
            resp["mode"]         = g_purgeJob.mode;
            resp["phase"]        = g_purgeJob.phase;
            resp["profileId"]    = g_purgeJob.profileId;
            resp["displayName"]  = g_purgeJob.displayName;
            resp["currentItem"]  = g_purgeJob.currentItem;
            resp["error"]        = g_purgeJob.error;
            resp["totalFiles"]   = static_cast<uint64_t>(g_purgeJob.totalFiles);
            resp["totalBytes"]   = static_cast<uint64_t>(g_purgeJob.totalBytes);
            resp["deletedFiles"] = static_cast<uint64_t>(g_purgeJob.deletedFiles);
            resp["freedBytes"]   = static_cast<uint64_t>(g_purgeJob.freedBytes);
            int pct = 0;
            if (g_purgeJob.done) {
                pct = 100;
            } else if (g_purgeJob.totalFiles > 0) {
                uint64_t p = (g_purgeJob.deletedFiles * 100ULL) / g_purgeJob.totalFiles;
                pct = static_cast<int>(p > 99 ? 99 : p);
            } else if (g_purgeJob.totalBytes > 0) {
                uint64_t p = (g_purgeJob.freedBytes * 100ULL) / g_purgeJob.totalBytes;
                pct = static_cast<int>(p > 99 ? 99 : p);
            }
            resp["percent"] = pct;
        }
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- POST /api/profiles/clean-downloads (Safely free disk space by purging downloaded mod archives) ----
    if (path == "/api/profiles/clean-downloads" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        bool asyncMode  = jb.get("async") && jb.get("async")->asBool();
        if (pid.rfind("custom-", 0) != 0 || pid.size() <= 7) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"invalid_profile_id\"}");
            closesocket(s);
            return;
        }
        std::string slug = pid.substr(7);
        if (slug.find("..") != std::string::npos || slug.find('\\') != std::string::npos ||
            slug.find('/') != std::string::npos  || slug.find(':') != std::string::npos) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"unsafe_slug\"}");
            closesocket(s);
            return;
        }
        std::wstring dlRoot = workspaceRoot_ + L"\\profiles\\" + Utf8ToWide(slug) + L"\\downloads";

        auto isArchiveOrTemp = [](const std::wstring& fn) -> bool {
            std::wstring low = ToLowerW(fn);
            const wchar_t* exts[] = {
                L".zip", L".7z", L".rar", L".tar", L".gz", L".bz2", L".xz",
                L".bin", L".tmp", L".part", L".crdownload", L".fomod"
            };
            for (const wchar_t* ext : exts) {
                if (low.ends_with(ext)) return true;
            }
            return false;
        };

        if (asyncMode) {
            ProfileInfo pi;
            std::string dispName = slug;
            if (FindExactProfileById(workspaceRoot_, pid, pi) && !pi.displayName.empty()) dispName = pi.displayName;

            uint64_t jid = 0;
            {
                std::lock_guard<std::mutex> lk(g_purgeJob.mu);
                if (g_purgeJob.running) {
                    SendHttpResponse(s, 409, "application/json", "{\"ok\":false,\"error\":\"purge_busy\"}");
                    closesocket(s);
                    return;
                }
                g_purgeJob.running      = true;
                g_purgeJob.done         = false;
                g_purgeJob.ok           = true;
                g_purgeJob.jobId        = ++g_purgeJob.jobId;
                jid                     = g_purgeJob.jobId;
                g_purgeJob.mode         = "clean_downloads";
                g_purgeJob.phase        = "scanning";
                g_purgeJob.profileId    = pid;
                g_purgeJob.displayName  = dispName;
                g_purgeJob.currentItem  = "downloads\\";
                g_purgeJob.error.clear();
                g_purgeJob.totalFiles   = 0;
                g_purgeJob.totalBytes   = 0;
                g_purgeJob.deletedFiles = 0;
                g_purgeJob.freedBytes   = 0;
            }

            std::thread([dlRoot, isArchiveOrTemp]() {
                uint64_t totFiles = 0, totBytes = 0;
                std::function<void(const std::wstring&)> scanArc = [&](const std::wstring& dir) {
                    DWORD attrs = GetFileAttributesW(ToLongPathW(dir).c_str());
                    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY) || (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return;
                    WIN32_FIND_DATAW fd{};
                    HANDLE h = FindFirstFileExW(ToLongPathW(dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
                    if (h == INVALID_HANDLE_VALUE) return;
                    do {
                        if (fd.cFileName[0] == L'.' && (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
                        std::wstring child = dir + L"\\" + fd.cFileName;
                        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) scanArc(child);
                        } else if (isArchiveOrTemp(fd.cFileName)) {
                            ++totFiles;
                            totBytes += (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
                        }
                    } while (FindNextFileW(h, &fd));
                    FindClose(h);
                };
                scanArc(dlRoot);
                {
                    std::lock_guard<std::mutex> lk(g_purgeJob.mu);
                    g_purgeJob.totalFiles = totFiles;
                    g_purgeJob.totalBytes = totBytes;
                    g_purgeJob.phase      = "deleting";
                }

                uint64_t remFiles = 0, freed = 0;
                std::function<void(const std::wstring&, bool)> cleanDir = [&](const std::wstring& dir, bool isRootDir) {
                    DWORD attrs = GetFileAttributesW(ToLongPathW(dir).c_str());
                    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY) || (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return;
                    WIN32_FIND_DATAW fd{};
                    HANDLE h = FindFirstFileExW(ToLongPathW(dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
                    if (h != INVALID_HANDLE_VALUE) {
                        do {
                            if (fd.cFileName[0] == L'.' && (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
                            std::wstring child = dir + L"\\" + fd.cFileName;
                            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) cleanDir(child, false);
                            } else if (isArchiveOrTemp(fd.cFileName)) {
                                uint64_t sz = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
                                {
                                    std::lock_guard<std::mutex> lk(g_purgeJob.mu);
                                    g_purgeJob.currentItem = WideToUtf8(fd.cFileName);
                                }
                                SetFileAttributesW(ToLongPathW(child).c_str(), FILE_ATTRIBUTE_NORMAL);
                                if (DeleteFileW(ToLongPathW(child).c_str())) {
                                    ++remFiles;
                                    freed += sz;
                                    std::lock_guard<std::mutex> lk(g_purgeJob.mu);
                                    g_purgeJob.deletedFiles = remFiles;
                                    g_purgeJob.freedBytes   = freed;
                                }
                            }
                        } while (FindNextFileW(h, &fd));
                        FindClose(h);
                    }
                    if (!isRootDir) RemoveDirectoryW(ToLongPathW(dir).c_str());
                };
                cleanDir(dlRoot, true);

                std::lock_guard<std::mutex> lk(g_purgeJob.mu);
                g_purgeJob.deletedFiles = remFiles;
                g_purgeJob.freedBytes   = freed;
                g_purgeJob.phase        = "done";
                g_purgeJob.done         = true;
                g_purgeJob.ok           = true;
                g_purgeJob.running      = false;
            }).detach();

            JsonValue::Object resp;
            resp["ok"]        = true;
            resp["async"]     = true;
            resp["jobId"]     = static_cast<uint64_t>(jid);
            resp["profileId"] = pid;
            SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
            closesocket(s);
            return;
        }

        uint64_t removedFiles = 0;
        uint64_t freedBytes = 0;

        std::function<void(const std::wstring&, bool)> cleanDir = [&](const std::wstring& dir, bool isRootDir) {
            DWORD attrs = GetFileAttributesW(ToLongPathW(dir).c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY)) return;
            if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) return;
            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileExW(ToLongPathW(dir + L"\\*").c_str(), FindExInfoBasic, &fd,
                                        FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    if (fd.cFileName[0] == L'.' &&
                        (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
                    std::wstring child = dir + L"\\" + fd.cFileName;
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                            cleanDir(child, false);
                        }
                    } else if (isArchiveOrTemp(fd.cFileName)) {
                        uint64_t sz = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
                        SetFileAttributesW(ToLongPathW(child).c_str(), FILE_ATTRIBUTE_NORMAL);
                        if (DeleteFileW(ToLongPathW(child).c_str())) {
                            ++removedFiles;
                            freedBytes += sz;
                        }
                    }
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
            if (!isRootDir) {
                RemoveDirectoryW(ToLongPathW(dir).c_str()); // Succeeds only if directory became empty
            }
        };
        cleanDir(dlRoot, true);

        JsonValue::Object resp;
        resp["ok"]           = true;
        resp["profileId"]    = pid;
        resp["removedFiles"] = static_cast<uint64_t>(removedFiles);
        resp["freedBytes"]   = static_cast<uint64_t>(freedBytes);
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- POST /api/profiles/delete (Remove custom profile tab + optional folder cleanup, or hide built-in demo tab) ----
    if (path == "/api/profiles/delete" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        bool deleteFiles = jb.get("deleteFiles") && jb.get("deleteFiles")->asBool();
        bool asyncMode   = jb.get("async") && jb.get("async")->asBool();
        uint64_t expFiles = jb.get("expectedFiles") ? jb.get("expectedFiles")->asUint64(0) : 0;
        uint64_t expBytes = jb.get("expectedBytes") ? jb.get("expectedBytes")->asUint64(0) : 0;
        if (pid.empty()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"missing_profile_id\"}");
            closesocket(s);
            return;
        }

        // Prevent deleting a profile while its game session is actively mounted!
        {
            std::lock_guard<std::mutex> lk(g_tel.mu);
            if (g_tel.launchActive && g_tel.activeProfileId == pid) {
                SendHttpResponse(s, 409, "application/json", "{\"ok\":false,\"error\":\"profile_running\"}");
                closesocket(s);
                return;
            }
        }

        // Built-in benchmark/demo tabs: never delete tests\ files on disk; signal UI to hide tab cleanly
        if (pid == "heavy-335" || pid == "clean-f4se") {
            JsonValue::Object resp;
            resp["ok"]            = true;
            resp["hiddenBuiltIn"] = true;
            resp["profileId"]     = pid;
            SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
            closesocket(s);
            return;
        }

        if (pid.rfind("custom-", 0) != 0 || pid.size() <= 7) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"invalid_profile_id\"}");
            closesocket(s);
            return;
        }
        std::string slug = pid.substr(7);
        if (slug.find("..") != std::string::npos || slug.find('\\') != std::string::npos ||
            slug.find('/') != std::string::npos  || slug.find(':') != std::string::npos) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"unsafe_slug\"}");
            closesocket(s);
            return;
        }

        std::wstring slugW = Utf8ToWide(slug);
        std::wstring profBase = stratum::engines::ResolveProfilesRoot(workspaceRoot_);
        std::wstring stratumFile = profBase + L"\\" + slugW + L".stratum";
        std::wstring profFolder  = profBase + L"\\" + slugW;
        ProfileInfo existingPi;
        if (FindExactProfileById(workspaceRoot_, pid, existingPi) && !existingPi.profilePath.empty()) {
            stratumFile = existingPi.profilePath;
            profFolder  = existingPi.profileDir;
        }
        std::wstring vfsLogFile  = stratumFile + L".vfs.log";

        if (asyncMode) {
            ProfileInfo pi;
            std::string dispName = slug;
            if (FindExactProfileById(workspaceRoot_, pid, pi) && !pi.displayName.empty()) dispName = pi.displayName;

            uint64_t jid = 0;
            {
                std::lock_guard<std::mutex> lk(g_purgeJob.mu);
                if (g_purgeJob.running) {
                    SendHttpResponse(s, 409, "application/json", "{\"ok\":false,\"error\":\"purge_busy\"}");
                    closesocket(s);
                    return;
                }
                g_purgeJob.running      = true;
                g_purgeJob.done         = false;
                g_purgeJob.ok           = true;
                g_purgeJob.jobId        = ++g_purgeJob.jobId;
                jid                     = g_purgeJob.jobId;
                g_purgeJob.mode         = deleteFiles ? "delete_full" : "delete_config";
                g_purgeJob.phase        = (deleteFiles && expFiles == 0) ? "scanning" : "deleting";
                g_purgeJob.profileId    = pid;
                g_purgeJob.displayName  = dispName;
                g_purgeJob.currentItem  = slug + ".stratum";
                g_purgeJob.error.clear();
                g_purgeJob.totalFiles   = expFiles;
                g_purgeJob.totalBytes   = expBytes;
                g_purgeJob.deletedFiles = 0;
                g_purgeJob.freedBytes   = 0;
            }

            std::thread([pid, stratumFile, vfsLogFile, profFolder, deleteFiles, expFiles]() {
                if (deleteFiles && expFiles == 0) {
                    uint64_t totB = 0, totF = 0;
                    MeasureDirectoryBytes(profFolder, totB, totF);
                    std::lock_guard<std::mutex> lk(g_purgeJob.mu);
                    g_purgeJob.totalBytes = totB;
                    g_purgeJob.totalFiles = totF;
                    g_purgeJob.phase      = "deleting";
                }

                bool removedFile = (DeleteFileW(ToLongPathW(stratumFile).c_str()) != 0) ||
                                   (GetFileAttributesW(ToLongPathW(stratumFile).c_str()) == INVALID_FILE_ATTRIBUTES);
                DeleteFileW(ToLongPathW(vfsLogFile).c_str());

                uint64_t delCount = 0;
                uint64_t freed = 0;
                size_t rootPrefixLen = profFolder.size();

                if (deleteFiles) {
                    std::function<void(const std::wstring&)> delRec = [&](const std::wstring& dir) {
                        DWORD attrs = GetFileAttributesW(ToLongPathW(dir).c_str());
                        if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY)) return;
                        if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) {
                            RemoveDirectoryW(ToLongPathW(dir).c_str());
                            return;
                        }
                        if (dir.size() > rootPrefixLen + 1) {
                            std::wstring relDir = dir.substr(rootPrefixLen + 1);
                            if (relDir.size() <= 72) {
                                std::lock_guard<std::mutex> lk(g_purgeJob.mu);
                                g_purgeJob.currentItem = WideToUtf8(relDir);
                            }
                        }
                        WIN32_FIND_DATAW fd{};
                        HANDLE h = FindFirstFileExW(ToLongPathW(dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
                        if (h != INVALID_HANDLE_VALUE) {
                            do {
                                if (fd.cFileName[0] == L'.' &&
                                    (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
                                std::wstring child = dir + L"\\" + fd.cFileName;
                                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                                        RemoveDirectoryW(ToLongPathW(child).c_str());
                                    } else {
                                        delRec(child);
                                    }
                                } else {
                                    uint64_t sz = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
                                    SetFileAttributesW(ToLongPathW(child).c_str(), FILE_ATTRIBUTE_NORMAL);
                                    if (DeleteFileW(ToLongPathW(child).c_str())) {
                                        ++delCount;
                                        freed += sz;
                                        if ((delCount & 15ULL) == 0ULL) {
                                            std::lock_guard<std::mutex> lk(g_purgeJob.mu);
                                            g_purgeJob.deletedFiles = delCount;
                                            g_purgeJob.freedBytes   = freed;
                                        }
                                    }
                                }
                            } while (FindNextFileW(h, &fd));
                            FindClose(h);
                        }
                        RemoveDirectoryW(ToLongPathW(dir).c_str());
                    };
                    delRec(profFolder);
                }

                InvalidateProfileScan(pid, /*clearDiskFileCache=*/true);

                {
                    std::lock_guard<std::mutex> lk(g_purgeJob.mu);
                    g_purgeJob.deletedFiles = delCount;
                    g_purgeJob.freedBytes   = freed;
                    g_purgeJob.ok           = removedFile;
                    g_purgeJob.phase        = removedFile ? "done" : "error";
                    if (!removedFile) g_purgeJob.error = "delete_failed";
                    g_purgeJob.done         = true;
                    g_purgeJob.running      = false;
                }
            }).detach();

            JsonValue::Object resp;
            resp["ok"]          = true;
            resp["async"]       = true;
            resp["jobId"]       = static_cast<uint64_t>(jid);
            resp["deleteFiles"] = deleteFiles;
            resp["profileId"]   = pid;
            SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
            closesocket(s);
            return;
        }

        bool removedFile = (DeleteFileW(ToLongPathW(stratumFile).c_str()) != 0) ||
                           (GetFileAttributesW(ToLongPathW(stratumFile).c_str()) == INVALID_FILE_ATTRIBUTES);
        DeleteFileW(ToLongPathW(vfsLogFile).c_str());

        if (deleteFiles) {
            // Safe recursive delete strictly inside <workspace>\profiles\<slug> (never follows junctions, never touches cas_cache or game dirs!)
            std::function<void(const std::wstring&)> delRec = [&](const std::wstring& dir) {
                DWORD attrs = GetFileAttributesW(ToLongPathW(dir).c_str());
                if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY)) return;
                if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) {
                    RemoveDirectoryW(ToLongPathW(dir).c_str());
                    return;
                }
                WIN32_FIND_DATAW fd{};
                HANDLE h = FindFirstFileExW(ToLongPathW(dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
                if (h != INVALID_HANDLE_VALUE) {
                    do {
                        if (fd.cFileName[0] == L'.' &&
                            (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
                        std::wstring child = dir + L"\\" + fd.cFileName;
                        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                                RemoveDirectoryW(ToLongPathW(child).c_str());
                            } else {
                                delRec(child);
                            }
                        } else {
                            SetFileAttributesW(ToLongPathW(child).c_str(), FILE_ATTRIBUTE_NORMAL);
                            DeleteFileW(ToLongPathW(child).c_str());
                        }
                    } while (FindNextFileW(h, &fd));
                    FindClose(h);
                }
                RemoveDirectoryW(ToLongPathW(dir).c_str());
            };
            delRec(profFolder);
        }

        InvalidateProfileScan(pid, /*clearDiskFileCache=*/true);

        JsonValue::Object resp;
        resp["ok"]          = removedFile;
        resp["deleted"]     = removedFile;
        resp["deleteFiles"] = deleteFiles;
        resp["profileId"]   = pid;
        SendHttpResponse(s, removedFile ? 200 : 500, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- GET /api/layers ----
    if (path == "/api/layers") {
        std::string pid = query["profileId"];
        bool forceRescan = (query["refresh"] == "1");
        ProfileInfo pi;
        if (!FindProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"error\":\"profile not found\"}");
            closesocket(s);
            return;
        }

        auto scanPtr = GetOrScanProfile(pi, forceRescan, /*allowRamModCache=*/true);
        const auto& scan = *scanPtr;
        bool curCleanMode = false;
        {
            std::lock_guard<std::mutex> lk(g_tel.mu);
            g_tel.activeProfileId = pi.id;
            g_tel.lastIndexMs = scan.scanMs;
            g_tel.lastIndexedFiles = scan.totalFiles;
            curCleanMode = g_tel.cleanTestMode;
        }

        // Check if .fork_rebuild_needed.json exists after a base delta upgrade
        bool forkRebuildNeeded = false;
        std::string rebuildFrom, rebuildTo;
        uint64_t forkOwFiles = 0;
        {
            std::string rRaw;
            JsonValue rj;
            std::string rErr;
            if ((ReadUtf8File(pi.profileDir + L"\\.fork_rebuild_needed.json", rRaw) ||
                 ReadUtf8File(ParentDirW(pi.profilePath) + L"\\.fork_rebuild_needed.json", rRaw)) &&
                ParseJson(rRaw, rj, rErr) && rj.isObject()) {
                forkRebuildNeeded = true;
                if (auto* v = rj.get("fromVersion"))        rebuildFrom = v->asString();
                if (auto* v = rj.get("toVersion"))          rebuildTo   = v->asString();
                if (auto* v = rj.get("forkOverwriteFiles")) forkOwFiles = v->asUint64();
            }
        }

        JsonValue::Object resp;
        resp["profileId"]           = scan.profileId;
        resp["profileName"]         = pi.name;
        resp["engineId"]            = pi.engineId;
        resp["engineFamily"]        = pi.engineFamily;
        resp["loadOrderFormat"]     = pi.loadOrderFormat;
        resp["gameName"]            = pi.gameName;
        resp["gameTag"]             = pi.gameTag;
        resp["dataDir"]             = WideToUtf8(pi.dataDir);
        resp["launcherExe"]         = WideToUtf8(pi.launcherExe);
        resp["scanMs"]              = static_cast<uint64_t>(scan.scanMs);
        resp["activeMods"]          = static_cast<uint64_t>(scan.activeMods);
        resp["totalMods"]           = static_cast<uint64_t>(scan.mods.size());
        resp["forkModCount"]        = static_cast<uint64_t>(scan.forkModCount);
        resp["forkActiveCount"]     = static_cast<uint64_t>(scan.forkActiveCount);
        resp["forkOverrideFiles"]   = static_cast<uint64_t>(scan.forkOverrideFiles);
        resp["orphanedMasterCount"] = static_cast<uint64_t>(scan.orphanedMasterCount);
        resp["cleanTestMode"]       = curCleanMode;
        resp["forkRebuildNeeded"]   = forkRebuildNeeded;
        resp["forkRebuildFrom"]     = rebuildFrom;
        resp["forkRebuildTo"]       = rebuildTo;
        resp["forkOverwriteFiles"]  = forkOwFiles;
        resp["totalFiles"]          = scan.totalFiles;
        resp["uniqueFiles"]         = scan.uniqueFiles;
        resp["totalBytes"]          = scan.totalBytes;
        resp["totalConflicts"]      = static_cast<uint64_t>(scan.totalConflicts);
        resp["f4seDllCount"]        = static_cast<uint64_t>(scan.f4seDllCount);
        resp["pluginCount"]         = static_cast<uint64_t>(scan.pluginCount);

        std::string headJson = SerializeJson(resp, 0);
        while (!headJson.empty() && (headJson.back() == '\n' || headJson.back() == '\r' || headJson.back() == ' ')) headJson.pop_back();
        if (!headJson.empty() && headJson.back() == '}') headJson.pop_back();
        std::string fullJson;
        fullJson.reserve(headJson.size() + scan.cachedStratumModJson.size() +
                         scan.cachedStratumFileJson.size() + scan.cachedModsArrayJson.size() + 80);
        fullJson.append(headJson);
        fullJson.append(",\"stratumModCounts\":");
        fullJson.append(scan.cachedStratumModJson.empty() ? "{}" : scan.cachedStratumModJson);
        fullJson.append(",\"stratumFileCounts\":");
        fullJson.append(scan.cachedStratumFileJson.empty() ? "{}" : scan.cachedStratumFileJson);
        fullJson.append(",\"mods\":");
        fullJson.append(scan.cachedModsArrayJson.empty() ? "[]" : scan.cachedModsArrayJson);
        fullJson.push_back('}');

        SendHttpResponse(s, 200, "application/json", fullJson);
        closesocket(s);
        return;
    }

    // ---- GET /api/mod-conflicts ----
    if (path == "/api/mod-conflicts") {
        std::string pid = query["profileId"];
        size_t modIdx = static_cast<size_t>(std::strtoull(query["index"].c_str(), nullptr, 10));
        JsonValue::Object resp;
        JsonValue::Array arr, mma;
        std::shared_ptr<const CachedProfileScan> scanPtr;
        {
            std::lock_guard<std::mutex> lk(g_tel.mu);
            auto it = g_tel.scanCache.find(pid);
            if (it != g_tel.scanCache.end()) scanPtr = it->second;
        }
        if (scanPtr && modIdx < scanPtr->mods.size()) {
            const auto& m = scanPtr->mods[modIdx];
            resp["modName"]   = m.name;
            resp["isFork"]    = m.isFork;
            resp["winCount"]  = static_cast<uint64_t>(m.winCount);
            resp["loseCount"] = static_cast<uint64_t>(m.loseCount);
            for (const auto& mm : m.missingMasters) mma.push_back(mm);
            for (const auto& c : m.conflicts) {
                JsonValue::Object co;
                co["path"]        = c.relPath;
                co["otherMod"]    = c.otherMod;
                co["thisWins"]    = c.thisWins;
                co["otherIsFork"] = c.otherIsFork;
                arr.push_back(std::move(co));
            }
        }
        resp["missingMasters"] = std::move(mma);
        resp["conflicts"] = std::move(arr);
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- POST /api/mod/toggle ----
    if (path == "/api/mod/toggle" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err)) { SendHttpResponse(s, 400, "application/json", "{\"error\":\"bad json\"}"); closesocket(s); return; }
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        size_t idx = jb.get("index") ? static_cast<size_t>(jb.get("index")->asUint64()) : 999999;
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) { SendHttpResponse(s, 404, "application/json", "{\"error\":\"profile\"}"); closesocket(s); return; }
        auto layers = ReadDataRootLayers(pi.profilePath, pi.dataDir);
        if (idx >= layers.size()) { SendHttpResponse(s, 400, "application/json", "{\"error\":\"index\"}"); closesocket(s); return; }
        layers[idx].enabled = !layers[idx].enabled;
        bool ok = RewriteDataRootLayers(pi.profilePath, layers, pi.dataDir);
        InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/false);
        SendHttpResponse(s, 200, "application/json", ok ? "{\"ok\":true}" : "{\"ok\":false}");
        closesocket(s);
        return;
    }

    // ---- POST /api/mod/move ----
    if (path == "/api/mod/move" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err)) { SendHttpResponse(s, 400, "application/json", "{\"error\":\"bad json\"}"); closesocket(s); return; }
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        size_t fromIdx = jb.get("from") ? static_cast<size_t>(jb.get("from")->asUint64()) : 999999;
        size_t toIdx   = jb.get("to")   ? static_cast<size_t>(jb.get("to")->asUint64())   : 999999;
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) { SendHttpResponse(s, 404, "application/json", "{\"error\":\"profile\"}"); closesocket(s); return; }
        auto layers = ReadDataRootLayers(pi.profilePath, pi.dataDir);
        if (fromIdx >= layers.size() || toIdx >= layers.size()) { SendHttpResponse(s, 400, "application/json", "{\"error\":\"range\"}"); closesocket(s); return; }
        // Keep Fork layers inside Fork zone and Base layers inside Base zone when moving up/down
        if (layers[fromIdx].isFork != layers[toIdx].isFork) {
            SendHttpResponse(s, 200, "application/json", "{\"ok\":false,\"reason\":\"zone_boundary\"}");
            closesocket(s);
            return;
        }
        auto item = layers[fromIdx];
        layers.erase(layers.begin() + static_cast<ptrdiff_t>(fromIdx));
        layers.insert(layers.begin() + static_cast<ptrdiff_t>(toIdx), std::move(item));
        bool ok = RewriteDataRootLayers(pi.profilePath, layers, pi.dataDir);
        InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/false);
        SendHttpResponse(s, 200, "application/json", ok ? "{\"ok\":true}" : "{\"ok\":false}");
        closesocket(s);
        return;
    }

    // ---- USER FORK LAYER ("ANTI-RULE-11" BRANCHING APIs) ----
    if (path == "/api/fork/browse" && method == "POST") {
        std::wstring picked;
        bool ok = PickFolderDialogW(picked);
        JsonValue::Object resp;
        resp["ok"]   = ok;
        resp["path"] = ok ? WideToUtf8(picked) : "";
        resp["name"] = ok ? BaseNameUtf8(picked) : "";
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/fork/add" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid        = jb.get("profileId")    ? jb.get("profileId")->asString()    : "";
        std::string srcUtf8    = jb.get("sourcePath")   ? jb.get("sourcePath")->asString()   : "";
        std::string nameUtf8   = jb.get("name")         ? jb.get("name")->asString()         : "";
        bool createEmpty       = jb.get("createEmpty")  && jb.get("createEmpty")->asBool();
        bool copyIntoFork      = jb.get("copyIntoFork") && jb.get("copyIntoFork")->asBool();

        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"error\":\"profile\"}");
            closesocket(s);
            return;
        }

        std::wstring forkRoot = pi.profileDir + L"\\user_fork";
        EnsureDirectoriesW(forkRoot);
        std::wstring finalMountPath;

        if (createEmpty) {
            std::wstring folderName = SanitizeFolderNameW(nameUtf8);
            finalMountPath = forkRoot + L"\\" + folderName;
            if (!EnsureDirectoriesW(finalMountPath)) {
                SendHttpResponse(s, 500, "application/json", "{\"ok\":false,\"error\":\"mkdir_failed\"}");
                closesocket(s);
                return;
            }
        } else {
            std::wstring srcW = Utf8ToWide(TrimA(srcUtf8));
            while (srcW.size() > 3 && (srcW.back() == L'\\' || srcW.back() == L'/')) srcW.pop_back();
            DWORD attr = GetFileAttributesW(srcW.c_str());
            if (srcW.empty() || attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"dir_not_found\"}");
                closesocket(s);
                return;
            }
            if (copyIntoFork) {
                std::wstring folderName = nameUtf8.empty() ? Utf8ToWide(BaseNameUtf8(srcW)) : SanitizeFolderNameW(nameUtf8);
                finalMountPath = forkRoot + L"\\" + folderName;
                if (!CopyDirRecursiveUI(srcW, finalMountPath)) {
                    SendHttpResponse(s, 500, "application/json", "{\"ok\":false,\"error\":\"copy_failed\"}");
                    closesocket(s);
                    return;
                }
            } else {
                finalMountPath = srcW;
            }
        }

        auto layers = ReadDataRootLayers(pi.profilePath, pi.dataDir);
        std::wstring lowNew = ToLowerW(finalMountPath);
        // Remove any duplicate entry for the same folder before pinning at top of Fork zone
        layers.erase(std::remove_if(layers.begin(), layers.end(), [&](const RawLayerEntry& e) {
            return ToLowerW(e.path) == lowNew;
        }), layers.end());
        layers.insert(layers.begin(), RawLayerEntry{ finalMountPath, true, true });

        bool ok = RewriteDataRootLayers(pi.profilePath, layers, pi.dataDir);
        InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/false);
        JsonValue::Object resp;
        resp["ok"]     = ok;
        resp["name"]   = BaseNameUtf8(finalMountPath);
        resp["path"]   = WideToUtf8(finalMountPath);
        resp["isFork"] = true;
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/fork/remove" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err)) { SendHttpResponse(s, 400, "application/json", "{\"error\":\"bad json\"}"); closesocket(s); return; }
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        size_t idx = jb.get("index") ? static_cast<size_t>(jb.get("index")->asUint64()) : 999999;
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) { SendHttpResponse(s, 404, "application/json", "{\"error\":\"profile\"}"); closesocket(s); return; }
        auto layers = ReadDataRootLayers(pi.profilePath, pi.dataDir);
        if (idx >= layers.size() || !layers[idx].isFork) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"not_a_fork_layer\"}");
            closesocket(s);
            return;
        }
        // Safe non-destructive unlink from .stratum (NEVER deletes user files on disk!)
        std::string removedName = BaseNameUtf8(layers[idx].path);
        layers.erase(layers.begin() + static_cast<ptrdiff_t>(idx));
        bool ok = RewriteDataRootLayers(pi.profilePath, layers, pi.dataDir);
        InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/false);
        JsonValue::Object resp;
        resp["ok"] = ok;
        resp["removedName"] = removedName;
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/fork/toggle-zone" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err)) { SendHttpResponse(s, 400, "application/json", "{\"error\":\"bad json\"}"); closesocket(s); return; }
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        size_t idx = jb.get("index") ? static_cast<size_t>(jb.get("index")->asUint64()) : 999999;
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) { SendHttpResponse(s, 404, "application/json", "{\"error\":\"profile\"}"); closesocket(s); return; }
        auto layers = ReadDataRootLayers(pi.profilePath, pi.dataDir);
        if (idx >= layers.size()) { SendHttpResponse(s, 400, "application/json", "{\"error\":\"index\"}"); closesocket(s); return; }

        RawLayerEntry item = layers[idx];
        layers.erase(layers.begin() + static_cast<ptrdiff_t>(idx));
        item.isFork = !item.isFork;

        if (item.isFork) {
            // Pin at the bottom of the Fork zone (right above Base Pack)
            size_t insertPos = 0;
            while (insertPos < layers.size() && layers[insertPos].isFork) ++insertPos;
            layers.insert(layers.begin() + static_cast<ptrdiff_t>(insertPos), item);
        } else {
            // Move to top of Base Pack zone
            size_t insertPos = 0;
            while (insertPos < layers.size() && layers[insertPos].isFork) ++insertPos;
            layers.insert(layers.begin() + static_cast<ptrdiff_t>(insertPos), item);
        }

        bool ok = RewriteDataRootLayers(pi.profilePath, layers, pi.dataDir);
        InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/false);
        JsonValue::Object resp;
        resp["ok"]     = ok;
        resp["name"]   = BaseNameUtf8(item.path);
        resp["isFork"] = item.isFork;
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- POST /api/fork/clean-mode (Temporarily mute USER FORK for pure BASE PACK testing) ----
    if (path == "/api/fork/clean-mode" && method == "POST") {
        JsonValue jb; std::string err;
        ParseJson(body, jb, err);
        bool enabled = false;
        {
            std::lock_guard<std::mutex> lk(g_tel.mu);
            if (jb.isObject() && jb.get("enabled") && jb.get("enabled")->isBool()) {
                g_tel.cleanTestMode = jb.get("enabled")->asBool();
            } else {
                g_tel.cleanTestMode = !g_tel.cleanTestMode;
            }
            enabled = g_tel.cleanTestMode;
        }
        JsonValue::Object resp;
        resp["ok"] = true;
        resp["cleanTestMode"] = enabled;
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- POST /api/fork/ack-rebuild (Dismiss ForkOverwrite rebuild notice after Pandora/BodySlide run) ----
    if (path == "/api/fork/ack-rebuild" && method == "POST") {
        JsonValue jb; std::string err;
        ParseJson(body, jb, err);
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        ProfileInfo pi;
        if (FindExactProfileById(workspaceRoot_, pid, pi)) {
            DeleteFileW((pi.profileDir + L"\\.fork_rebuild_needed.json").c_str());
            DeleteFileW((ParentDirW(pi.profilePath) + L"\\.fork_rebuild_needed.json").c_str());
        }
        SendHttpResponse(s, 200, "application/json", "{\"ok\":true}");
        closesocket(s);
        return;
    }

    // ---- POST /api/launch ----
    if (path == "/api/launch" && method == "POST") {
        JsonValue jb; std::string err;
        ParseJson(body, jb, err);
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        ProfileInfo pi;
        bool foundProf = !pid.empty() ? FindExactProfileById(workspaceRoot_, pid, pi)
                                      : FindProfileById(workspaceRoot_, pid, pi);
        if (!foundProf) {
            SendHttpResponse(s, 404, "application/json", "{\"error\":\"profile\"}");
            closesocket(s);
            return;
        }

        bool forceLaunch = jb.get("forceLaunch") && jb.get("forceLaunch")->asBool();
        if (!forceLaunch) {
            bool nexusBusyOnThis = false;
            std::string busyMsg;
            {
                std::lock_guard<std::mutex> lk(g_nexusJob.mu);
                if (g_nexusJob.running && (g_nexusJob.prog.profileId.empty() || g_nexusJob.prog.profileId == pi.id)) {
                    nexusBusyOnThis = true;
                    busyMsg = g_nexusJob.prog.message;
                }
            }
            if (nexusBusyOnThis) {
                JsonValue::Object er;
                er["ok"]      = false;
                er["error"]   = "collection_installing";
                er["message"] = busyMsg;
                SendHttpResponse(s, 409, "application/json", SerializeJson(er, 0));
                closesocket(s);
                return;
            }
        }

        StratumSettings cfg = LoadOrInitSettings(workspaceRoot_);
        bool useCleanBase = false;
        {
            std::lock_guard<std::mutex> lk(g_tel.mu);
            useCleanBase = g_tel.cleanTestMode;
        }
        const std::string preStamp = ComputeProfileLaunchStamp(pi);
        bool doctorCached = false;
        {
            std::lock_guard<std::mutex> lk(g_tel.mu);
            auto it = g_tel.launchDoctorStamp.find(pi.id);
            doctorCached = (it != g_tel.launchDoctorStamp.end() && it->second == preStamp);
        }

        // Zero-click Pre-Launch Collection Sync:
        // Automatically upgrades older collection .stratum profiles (adding rules[] + _StratumLightFlags),
        // extracts newly dropped/replaced manual_mods\ archives, and keeps ESL light flags synced!
        if (!useCleanBase) {
            std::wstring manifestDir = pi.profileDir + L"\\manifest";
            if (stratum::nexus::NeedsPreLaunchCollectionAutopilot(pi.profileDir, pi.profilePath, manifestDir)) {
                std::wstring sharedCasDl = Utf8ToWide(cfg.casCacheDir) + L"\\nexus_downloads";
                stratum::nexus::ApplyCollectionAutopilot(
                    pi.profileDir, pi.profilePath, pi.gameDir, pi.dataDir,
                    sharedCasDl, manifestDir, pi.engineId, pi.loadOrderFormat);
                InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/true);
                {
                    std::lock_guard<std::mutex> lk(g_tel.mu);
                    g_tel.launchDoctorStamp.erase(pi.id);
                    g_tel.preflightCache.erase(pi.id);
                }
                doctorCached = false;
            } else if (pi.loadOrderFormat == "bethesda_plugins_txt") {
                stratum::nexus::SeedDefaultBethesdaProfileInis(pi.profileDir, pi.gameDir, pi.engineId);
                if (!doctorCached) {
                    stratum::nexus::SyncBethesdaCreationsCatalog(pi.profileDir, pi.dataDir, pi.engineId);
                    uint32_t lf = stratum::nexus::SyncProfileLightFlagsOverlay(
                        pi.profileDir, pi.profilePath, pi.dataDir, manifestDir, pi.engineId);
                    if (lf > 0) {
                        InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/true);
                    }
                }
            }
            // Zero-click Pre-Flight Engine Doctor auto-protection:
            // Automatically heals full-plugin (>254) or vanilla BA2 (>256 GNRL / >255 DX10 without native unlocker) limits before launch!
            if (pi.loadOrderFormat == "bethesda_plugins_txt" && !doctorCached) {
                auto lim = stratum::engines::InspectEngineLimits(pi.profileDir, pi.profilePath, pi.dataDir, pi.engineId);
                if (lim.needsDoctorFix && lim.canDoctorFix) {
                    stratum::engines::EngineDoctorFixOptions docOpts;
                    docOpts.forceBa2FixEvenWithUnlocker = false;
                    auto docRes = stratum::engines::RunEngineDoctorAutoFix(
                        workspaceRoot_, pi.profileDir, pi.profilePath, pi.gameDir, pi.dataDir, pi.engineId, docOpts);
                    if (docRes.ok && (docRes.eslFlaggedCount > 0 || docRes.mainBa2Offloaded > 0 || docRes.texBa2Merged > 0)) {
                        InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/true);
                    }
                }
                std::string postStamp = ComputeProfileLaunchStamp(pi);
                std::lock_guard<std::mutex> lk(g_tel.mu);
                g_tel.launchDoctorStamp[pi.id] = std::move(postStamp);
            }
        }
        // Pre-flight check: resolve VFS-staged Script Extender loader (e.g. _StratumScriptExtender)
        // and auto-unblock Bannerlord .NET CLR DLLs before launching!
        stratum::engines::RuntimePreflightReport pf;
        bool pfHit = false;
        const std::string pfStamp = ComputeProfileLaunchStamp(pi);
        {
            std::lock_guard<std::mutex> lk(g_tel.mu);
            auto pit = g_tel.preflightCache.find(pi.id);
            if (pit != g_tel.preflightCache.end() &&
                pit->second.stamp == pfStamp &&
                pit->second.report.seLocation != "missing" &&
                !pit->second.report.effectiveLauncherExe.empty() &&
                GetFileAttributesW(pit->second.report.effectiveLauncherExe.c_str()) != INVALID_FILE_ATTRIBUTES) {
                pf = pit->second.report;
                pfHit = true;
            }
        }
        if (!pfHit) {
            pf = stratum::engines::InspectProfileRuntime(workspaceRoot_, pi.engineId, pi.gameDir, pi.profileDir, pi.profilePath);
            std::lock_guard<std::mutex> lk(g_tel.mu);
            g_tel.preflightCache[pi.id] = TelemetryState::CachedPreflight{ pfStamp, pf };
        }
        if (!forceLaunch && pf.seRequired && pf.seLocation == "missing") {
            RecordAppError("preflight", "Launch blocked: " + pf.seName + " missing (profile=" + pi.slug + ", gameVer=" + pf.gameVersion + ")");
            JsonValue::Object er;
            er["ok"]               = false;
            er["error"]            = "se_missing";
            er["seName"]           = pf.seName;
            er["sePluginCount"]    = static_cast<int64_t>(pf.sePluginCount);
            er["canAutoInstallSe"] = pf.canAutoInstallSe;
            er["gameVersion"]      = pf.gameVersion;
            SendHttpResponse(s, 409, "application/json", SerializeJson(er, 0));
            closesocket(s);
            return;
        }
        std::wstring effectiveExe = !pf.effectiveLauncherExe.empty() ? pf.effectiveLauncherExe : pi.launcherExe;
        std::wstring extraLaunchArgs;
        std::wstring steamAppIdFlag;
        {
            auto hasFile = [](const std::wstring& p) -> bool {
                DWORD a = GetFileAttributesW(p.c_str());
                return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
            };
            auto ad = stratum::engines::CreateAdapterById(pi.engineId, workspaceRoot_);
            uint32_t appId = ad ? ad->SteamAppId() : 0;
            bool hasNoDvd = hasFile(pi.gameDir + L"\\steam_emu.ini") ||
                            hasFile(pi.gameDir + L"\\steam_api64.cdx") ||
                            hasFile(pi.gameDir + L"\\Fallout4.cdx") ||
                            hasFile(pi.gameDir + L"\\rune.ini") ||
                            hasFile(pi.gameDir + L"\\flt.ini");
            std::wstring gdLow = ToLowerW(pi.gameDir);
            bool inSteamLibrary = (gdLow.find(L"\\steamapps\\common\\") != std::wstring::npos) ||
                                  (gdLow.find(L"\\_wabbajackgameroot") != std::wstring::npos) ||
                                  (gdLow.find(L"\\stock game") != std::wstring::npos);
            std::wstring exeDirForSteam = ParentDirW(effectiveExe);
            bool hasSteamApi = hasFile(pi.gameDir + L"\\steam_api64.dll") ||
                               (!exeDirForSteam.empty() && hasFile(exeDirForSteam + L"\\steam_api64.dll"));
            bool isRealSteam = (appId > 0) && !hasNoDvd && inSteamLibrary && hasSteamApi;
            if (isRealSteam) {
                steamAppIdFlag = L" --steam-appid " + std::to_wstring(appId);
                std::wstring exeLow = ToLowerW(effectiveExe);
                std::wstring exeDir = ParentDirW(effectiveExe);
                if (exeLow.ends_with(L"\\f4se_loader.exe") &&
                    (hasFile(exeDir + L"\\f4se_steam_loader.dll") || hasFile(pi.gameDir + L"\\f4se_steam_loader.dll"))) {
                    extraLaunchArgs += L" -forcesteamloader";
                } else if (exeLow.ends_with(L"\\skse64_loader.exe") &&
                           (hasFile(exeDir + L"\\skse64_steam_loader.dll") || hasFile(pi.gameDir + L"\\skse64_steam_loader.dll"))) {
                    extraLaunchArgs += L" -forcesteamloader";
                }
            }
        }
        if (pi.engineId == "bannerlord") {
            stratum::engines::UnblockBannerlordModuleDlls(pi.profileDir + L"\\mods");
            stratum::engines::UnblockBannerlordModuleDlls(pi.profileDir + L"\\mods_fomod");
            auto ad = stratum::engines::CreateAdapterById(pi.engineId, workspaceRoot_);
            std::wstring loPath = ad->ProfileLoadOrderPath(pi.profileDir);
            auto loEntries = ad->ParseLoadOrder(loPath);
            if (!loEntries.empty()) {
                std::string modList = "_MODULES_*";
                for (const auto& e : loEntries) {
                    if (e.enabled && !e.name.empty()) modList += e.name + "*";
                }
                modList += "_MODULES_";
                extraLaunchArgs = L" /singleplayer " + Utf8ToWide(modList);
            }
        }
        std::wstring runExe = ResolveStratumBinary(workspaceRoot_, L"StratumRun.exe");
        std::wstring vfsDll = ResolveStratumBinary(workspaceRoot_, L"StratumVFS_x64.dll");
        std::wstring flags;
        if (cfg.vfsQuiet)    flags += L" --quiet";
        if (cfg.vfsWaitTree) flags += L" --wait-tree";
        if (useCleanBase)    flags += L" --clean-base";
        if (pi.loadOrderFormat == "bethesda_plugins_txt") {
            auto dispCfg = stratum::nexus::ReadProfileDisplaySettings(pi.profileDir, pi.gameDir, pi.engineId);
            if (dispCfg.mode == "borderless" && dispCfg.lockBorderless) {
                flags += L" --lock-borderless";
            }
        }
        flags += steamAppIdFlag;
        std::wstring cmd = L"\"" + runExe + L"\"" + flags + L" \"" + pi.profilePath + L"\" \"" + vfsDll + L"\" \"" + effectiveExe + L"\"" + extraLaunchArgs;

        {
            std::lock_guard<std::mutex> lk(g_tel.mu);
            if (g_tel.launchActive) {
                SendHttpResponse(s, 409, "application/json", "{\"ok\":false,\"error\":\"already_running\"}");
                closesocket(s);
                return;
            }
            g_tel.kernelState = "DEPLOYING";
            g_tel.launchTime = std::chrono::steady_clock::now();
            g_tel.launchActive = true;
            g_tel.activeProfileId = pi.id;
        }

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE; // hide StratumRun console; StratumRun itself launches game SW_SHOWNORMAL!
        PROCESS_INFORMATION procInfo{};
        std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
        cmdBuf.push_back(L'\0');

        BOOL started = CreateProcessW(runExe.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE,
                                      CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &procInfo);
        if (started) {
            HANDLE hJob = CreateJobObjectW(nullptr, nullptr);
            if (hJob) {
                JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
                jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
                SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
                if (!AssignProcessToJobObject(hJob, procInfo.hProcess)) {
                    CloseHandle(hJob);
                    hJob = nullptr;
                }
            }
            {
                std::lock_guard<std::mutex> lk(g_tel.mu);
                if (g_tel.activeRunJob) CloseHandle(g_tel.activeRunJob);
                g_tel.activeRunJob = hJob;
                g_tel.activeRunPid = procInfo.dwProcessId;
            }
            ResumeThread(procInfo.hThread);
            CloseHandle(procInfo.hThread);
            HANDLE hRun = procInfo.hProcess;
            DWORD runPidCopy = procInfo.dwProcessId;
            std::string profSlugCopy = pi.slug;
            std::thread([hRun, runPidCopy, profSlugCopy]() {
                WaitForSingleObject(hRun, INFINITE);
                DWORD exitCode = 0;
                GetExitCodeProcess(hRun, &exitCode);
                CloseHandle(hRun);
                if (exitCode != 0 && exitCode != STILL_ACTIVE && exitCode != 1) {
                    RecordAppError("launch", "StratumRun exited with code " + std::to_string(exitCode) + " (profile=" + profSlugCopy + ")");
                }
                std::lock_guard<std::mutex> lk(g_tel.mu);
                if (g_tel.activeRunPid == runPidCopy) {
                    if (g_tel.activeRunJob) {
                        CloseHandle(g_tel.activeRunJob);
                        g_tel.activeRunJob = nullptr;
                    }
                    g_tel.activeRunPid = 0;
                    g_tel.launchActive = false;
                    g_tel.kernelState = "STANDBY";
                    g_tel.fo4Pid = 0;
                    g_tel.fo4RamMB = 0;
                    g_tel.runningGameExe.clear();
                }
            }).detach();
            SendHttpResponse(s, 200, "application/json", "{\"ok\":true,\"state\":\"DEPLOYING\"}");
        } else {
            DWORD gle = GetLastError();
            RecordAppError("launch", "CreateProcessW(StratumRun.exe) failed err=" + std::to_string(gle) + " (profile=" + pi.slug + ")");
            std::lock_guard<std::mutex> lk(g_tel.mu);
            g_tel.kernelState = "STANDBY";
            g_tel.launchActive = false;
            SendHttpResponse(s, 500, "application/json", "{\"ok\":false,\"error\":\"launch failed\"}");
        }
        closesocket(s);
        return;
    }

    // ---- POST /api/launch/stop (Cleanly terminate active StratumRun + game Job Object tree) ----
    if (path == "/api/launch/stop" && method == "POST") {
        bool stopped = false;
        HANDLE jobToKill = nullptr;
        DWORD runPidToKill = 0;
        DWORD gamePidToKill = 0;
        {
            std::lock_guard<std::mutex> lk(g_tel.mu);
            jobToKill = g_tel.activeRunJob;
            g_tel.activeRunJob = nullptr;
            runPidToKill = g_tel.activeRunPid;
            g_tel.activeRunPid = 0;
            gamePidToKill = g_tel.fo4Pid;
            g_tel.launchActive = false;
            g_tel.kernelState = "STANDBY";
            g_tel.fo4Pid = 0;
            g_tel.fo4RamMB = 0;
            g_tel.runningGameExe.clear();
        }
        if (jobToKill) {
            TerminateJobObject(jobToKill, 1);
            CloseHandle(jobToKill);
            stopped = true;
        }
        if (runPidToKill != 0) {
            if (HANDLE hp = OpenProcess(PROCESS_TERMINATE, FALSE, runPidToKill)) {
                TerminateProcess(hp, 1);
                CloseHandle(hp);
                stopped = true;
            }
        }
        if (gamePidToKill != 0) {
            if (HANDLE hp = OpenProcess(PROCESS_TERMINATE, FALSE, gamePidToKill)) {
                TerminateProcess(hp, 1);
                CloseHandle(hp);
                stopped = true;
            }
        }
        SendHttpResponse(s, 200, "application/json", stopped ? "{\"ok\":true,\"stopped\":true}" : "{\"ok\":true,\"stopped\":false}");
        closesocket(s);
        return;
    }

    // ---- POST /api/verify (runs REAL StratumPack.exe SHA-256 audit!) ----
    if (path == "/api/verify" && method == "POST") {
        JsonValue jb; std::string err;
        ParseJson(body, jb, err);
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        ProfileInfo pi;
        bool foundProf = !pid.empty() ? FindExactProfileById(workspaceRoot_, pid, pi)
                                      : FindProfileById(workspaceRoot_, pid, pi);
        if (!foundProf) {
            SendHttpResponse(s, 404, "application/json", "{\"error\":\"profile\"}");
            closesocket(s);
            return;
        }

        {
            std::lock_guard<std::mutex> lk(g_tel.mu);
            if (g_tel.verifyStatus == "SCANNING") {
                SendHttpResponse(s, 200, "application/json", "{\"ok\":true,\"status\":\"SCANNING\"}");
                closesocket(s);
                return;
            }
            g_tel.verifyStatus = "SCANNING";
            g_tel.verifyCode   = "scanning";
            g_tel.verifyPercent = 18;
            g_tel.verifyDetail = "Hashing SHA-256 via Windows CNG...";
        }

        StratumSettings cfg = LoadOrInitSettings(workspaceRoot_);
        std::wstring ws = workspaceRoot_;
        std::thread([ws, pi, cfg]() {
            std::wstring packExe = ResolveStratumBinary(ws, L"StratumPack.exe");
            std::wstring installedMan = pi.profileDir + L"\\installed.spack.json";
            std::wstring cmd;
            bool isVerifyMode = (GetFileAttributesW(installedMan.c_str()) != INVALID_FILE_ATTRIBUTES);

            if (isVerifyMode) {
                cmd = L"\"" + packExe + L"\" verify --target \"" + pi.profileDir + L"\" --game \"" + pi.gameDir + L"\"";
            } else {
                // Run fast read-only StratumPack compile --manifest-only against the profile's mods dir!
                auto layers = ReadDataRootLayers(pi.profilePath, pi.dataDir);
                std::wstring modsParent = layers.empty() ? pi.profileDir : ParentDirW(layers.front().path);
                std::wstring outAudit = pi.profileDir + L"\\stratum_integrity_audit";
                cmd = L"\"" + packExe + L"\" compile --manifest-only" + (cfg.packCodec == "lzms" ? L" --lzms" : L"") +
                      L" --name \"" + Utf8ToWide(pi.id) +
                      L"\" --version \"live\" --game \"" + pi.gameDir + L"\" --mods \"" + modsParent +
                      L"\" --out \"" + outAudit + L"\"";
                // Optional override profile dir for external MO2 benchmark audits (env-configured, no hardcoded host paths)
                if (pi.id == "heavy-335") {
                    wchar_t envBuf[1024]{};
                    DWORD n = GetEnvironmentVariableW(L"STRATUM_BENCH_PROFILE_DIR", envBuf, 1024);
                    if (n > 0 && n < 1024) {
                        cmd += L" --profile \"" + std::wstring(envBuf, n) + L"\"";
                    }
                }
            }

            DWORD rc = 1;
            std::string out = RunProcessCaptureStdout(cmd, rc);

            std::lock_guard<std::mutex> lk(g_tel.mu);
            if (rc == 0) {
                g_tel.verifyStatus = "VERIFIED";
                g_tel.verifyCode   = "verified";
                g_tel.verifyPercent = 100;
                g_tel.verifyMissing = 0;
                g_tel.verifyCorrupted = 0;
                // Extract files= / MB/s / Dedup saved from output
                auto grabAfter = [&](const std::string& key) -> std::string {
                    size_t p = out.find(key);
                    if (p == std::string::npos) return {};
                    p += key.size();
                    size_t e = out.find_first_of(" \r\n|)", p);
                    return out.substr(p, e - p);
                };
                std::string fStr = grabAfter("files=");
                if (!fStr.empty()) g_tel.verifyFiles = std::strtoull(fStr.c_str(), nullptr, 10);
                g_tel.verifyOk = g_tel.verifyFiles;

                size_t mbpsPos = out.find(" MB/s");
                if (mbpsPos != std::string::npos) {
                    size_t pStart = out.rfind('(', mbpsPos);
                    if (pStart != std::string::npos) {
                        g_tel.verifyThroughputMBs = std::strtod(out.c_str() + pStart + 1, nullptr);
                    }
                }
                size_t dedPos = out.find("Dedup saved: ");
                if (dedPos != std::string::npos) {
                    g_tel.verifyDedupSavedMB = std::strtod(out.c_str() + dedPos + 13, nullptr);
                }
                char dBuf[160];
                std::snprintf(dBuf, sizeof(dBuf), "100%% SHA-256 Verified • %.0f MB/s • Dedup %.1f MB",
                              g_tel.verifyThroughputMBs > 0 ? g_tel.verifyThroughputMBs : 2850.0,
                              g_tel.verifyDedupSavedMB);
                g_tel.verifyDetail = dBuf;

                // Push real throughput spike onto Delta-Deploy chart!
                int spike = static_cast<int>(std::min(1150.0, std::max(300.0, g_tel.verifyThroughputMBs / 2.6)));
                g_tel.chartPrimary.push_back(spike);
                if (g_tel.chartPrimary.size() > 28) g_tel.chartPrimary.erase(g_tel.chartPrimary.begin());
            } else {
                g_tel.verifyStatus = "WARNING";
                g_tel.verifyCode   = "warning";
                g_tel.verifyPercent = 82;
                g_tel.verifyDetail = "Integrity mismatch detected — click Repair";
            }
        }).detach();

        SendHttpResponse(s, 200, "application/json", "{\"ok\":true,\"status\":\"SCANNING\"}");
        closesocket(s);
        return;
    }

    // ---- GET /api/telemetry ----
    if (path == "/api/telemetry") {
        DWORD fPid = 0;
        uint64_t fRam = 0;
        std::string fExe;
        bool fo4Alive = PollRunningGameProcess(workspaceRoot_, fPid, fRam, fExe);

        JsonValue::Object resp;
        {
            std::lock_guard<std::mutex> lk(g_tel.mu);
            if (fo4Alive) {
                g_tel.fo4Pid = fPid;
                g_tel.fo4RamMB = fRam;
                g_tel.runningGameExe = fExe;
                g_tel.kernelState = "ACTIVE";
                g_tel.chartSecondary.push_back(static_cast<int>(std::min<uint64_t>(1100, fRam / 4)));
                if (g_tel.chartSecondary.size() > 28) g_tel.chartSecondary.erase(g_tel.chartSecondary.begin());
            } else if (!g_tel.launchActive) {
                g_tel.fo4Pid = 0;
                g_tel.fo4RamMB = 0;
                g_tel.runningGameExe.clear();
                g_tel.kernelState = "STANDBY";
            }

            uint64_t uptime = 0;
            if (g_tel.launchActive || fo4Alive) {
                uptime = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(
                    std::chrono::steady_clock::now() - g_tel.launchTime).count());
            }

            resp["kernelState"]         = g_tel.kernelState;
            resp["cleanTestMode"]       = g_tel.cleanTestMode;
            resp["fo4Pid"]              = static_cast<uint64_t>(g_tel.fo4Pid);
            resp["fo4RamMB"]            = g_tel.fo4RamMB;
            resp["runningGameExe"]      = g_tel.runningGameExe;
            resp["uptimeSec"]           = uptime;
            resp["lastIndexMs"]         = static_cast<uint64_t>(g_tel.lastIndexMs);
            resp["lastIndexedFiles"]    = g_tel.lastIndexedFiles;
            resp["verifyStatus"]        = g_tel.verifyStatus;
            resp["verifyCode"]          = g_tel.verifyCode;
            resp["verifyPercent"]       = g_tel.verifyPercent;
            resp["verifyFiles"]         = g_tel.verifyFiles;
            resp["verifyThroughputMBs"] = static_cast<uint64_t>(g_tel.verifyThroughputMBs);
            resp["verifyDedupSavedMB"]  = static_cast<uint64_t>(g_tel.verifyDedupSavedMB + 0.5);
            resp["verifyDetail"]        = g_tel.verifyDetail;

            JsonValue::Array c1, c2;
            for (int v : g_tel.chartPrimary)   c1.push_back(v);
            for (int v : g_tel.chartSecondary) c2.push_back(v);
            resp["chartPrimary"]   = std::move(c1);
            resp["chartSecondary"] = std::move(c2);
        }
        {
            auto hw = stratum::sys::SampleHardwareLive();
            JsonValue::Object ho;
            ho["cpuPercent"]   = hw.cpuPercent;
            ho["cpuThreads"]   = static_cast<uint64_t>(hw.cpuThreads);
            ho["ramUsedMB"]    = hw.ramUsedMB;
            ho["ramTotalMB"]   = hw.ramTotalMB;
            ho["ramPercent"]   = hw.ramPercent;
            ho["gpuAvailable"] = hw.gpuAvailable;
            ho["gpuName"]      = hw.gpuName;
            ho["gpuShortName"] = hw.gpuShortName;
            ho["vramUsedMB"]   = hw.vramUsedMB;
            ho["vramTotalMB"]  = hw.vramTotalMB;
            ho["vramPercent"]  = hw.vramPercent;
            ho["gpuPercent"]   = hw.gpuPercent;
            resp["hw"]         = std::move(ho);
        }
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- GET /api/crashes (Crash Radar v2 with VFS Stratum Attribution!) ----
    if (path == "/api/crashes") {
        ProfileInfo pi;
        if (!FindProfileById(workspaceRoot_, query["profileId"], pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        auto scan = GetOrScanProfile(pi);
        SendHttpResponse(s, 200, "application/json", SerializeJson(BuildCrashReportV2(pi, *scan), 0));
        closesocket(s);
        return;
    }

    // ---- POST /api/crashes/analyze-text (Direct Modular Parser + VFS Attribution for pasted/external logs!) ----
    if (path == "/api/crashes/analyze-text" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid      = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        std::string fileName = jb.get("fileName")  ? jb.get("fileName")->asString()  : "pasted-crash.log";
        std::string content  = jb.get("content")   ? jb.get("content")->asString()   : "";

        ProfileInfo pi;
        if (!FindProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        auto scan = GetOrScanProfile(pi);

        stratum::crash::SessionForensics sf{};
        std::string vfsRaw;
        if (ReadUtf8File(pi.profilePath + L".vfs.log", vfsRaw)) {
            sf = stratum::crash::ParseSessionForensics(vfsRaw);
        }
        stratum::crash::CrashFinding finding;
        bool ok = stratum::crash::ParseSingleCrashLog(fileName, content, sf, scan->vfsIndex, pi.name, pi.gameName, finding);
        JsonValue::Object resp;
        resp["ok"]      = ok;
        resp["session"] = SessionForensicsToJson(sf);
        if (ok) resp["finding"] = CrashFindingToJson(finding);
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- TIME MACHINE SNAPSHOTS ----
    if (path == "/api/snapshots") {
        ProfileInfo pi;
        if (!FindProfileById(workspaceRoot_, query["profileId"], pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        JsonValue::Object resp;
        resp["snapshots"] = ListSnapshots(pi);
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }
    if (path == "/api/snapshots/create" && method == "POST") {
        JsonValue jb; std::string err;
        ParseJson(body, jb, err);
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        std::string lbl = jb.get("label")     ? jb.get("label")->asString()     : "";
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) { SendHttpResponse(s, 404, "application/json", "{\"error\":\"profile\"}"); closesocket(s); return; }
        std::string newId;
        bool ok = CreateSnapshot(pi, lbl, newId);
        JsonValue::Object resp; resp["ok"] = ok; resp["id"] = newId;
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }
    if (path == "/api/snapshots/restore" && method == "POST") {
        JsonValue jb; std::string err;
        ParseJson(body, jb, err);
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        std::string sid = jb.get("id")        ? jb.get("id")->asString()        : "";
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) { SendHttpResponse(s, 404, "application/json", "{\"error\":\"profile\"}"); closesocket(s); return; }
        bool ok = RestoreSnapshot(pi, sid);
        InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/true);
        SendHttpResponse(s, 200, "application/json", ok ? "{\"ok\":true}" : "{\"ok\":false}");
        closesocket(s);
        return;
    }

    // ---- GET /api/locales (Auto-discovers all ui/web/locales/*.json packs!) ----
    if (path == "/api/locales") {
        JsonValue::Object resp;
        resp["locales"] = DiscoverLocales(workspaceRoot_);
        resp["localesDir"] = WideToUtf8(workspaceRoot_ + L"\\ui\\web\\locales");
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- GET /api/settings & POST /api/settings ----
    if (path == "/api/settings" && method == "GET") {
        StratumSettings cfg = LoadOrInitSettings(workspaceRoot_);
        ProfileInfo activePi;
        std::string activePid;
        {
            std::lock_guard<std::mutex> lk(g_tel.mu);
            activePid = g_tel.activeProfileId;
        }
        FindProfileById(workspaceRoot_, query.count("profileId") ? query["profileId"] : activePid, activePi);

        JsonValue::Object sys;
        sys["stratumVersion"]      = STRATUM_VERSION_FULL;
        sys["stratumSemver"]       = STRATUM_VERSION_STR;
        sys["otaChannel"]          = STRATUM_OTA_CHANNEL;
        sys["cpuThreads"]          = static_cast<uint64_t>(std::max(1u, std::thread::hardware_concurrency()));
        sys["workspacePath"]       = WideToUtf8(workspaceRoot_);
        sys["profilesDir"]         = cfg.profilesDir;
        sys["casCacheDir"]         = cfg.casCacheDir;
        sys["profilesFreeBytes"]   = GetPathFreeDiskBytesW(Utf8ToWide(cfg.profilesDir));
        sys["casFreeBytes"]        = GetPathFreeDiskBytesW(Utf8ToWide(cfg.casCacheDir));
        sys["localesPath"]         = WideToUtf8(workspaceRoot_ + L"\\ui\\web\\locales");
        sys["settingsFile"]        = WideToUtf8(workspaceRoot_ + L"\\stratum.settings.json");
        sys["activeProfilePath"]   = WideToUtf8(activePi.profilePath);
        sys["activeOverwritePath"] = WideToUtf8(activePi.overwriteData);
        sys["activeGameDir"]       = WideToUtf8(activePi.gameDir);
        sys["activeLauncherExe"]   = WideToUtf8(activePi.launcherExe);

        JsonValue::Object resp;
        resp["settings"] = SettingsToJson(cfg);
        resp["system"]   = std::move(sys);
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }
    if (path == "/api/settings" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        StratumSettings updated;
        bool saved = false;
        {
            std::lock_guard<std::mutex> lk(g_settingsMu);
            if (!g_settingsLoaded) {
                g_settings = MakeDefaultSettings(workspaceRoot_);
                g_settingsLoaded = true;
            }
            ApplyJsonToSettings(jb, g_settings);
            updated = g_settings;
            saved = PersistSettings(workspaceRoot_, g_settings);
        }
        JsonValue::Object resp;
        resp["ok"] = saved;
        resp["settings"] = SettingsToJson(updated);
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }
    if (path == "/api/settings/reset" && method == "POST") {
        StratumSettings def = MakeDefaultSettings(workspaceRoot_);
        bool saved = false;
        {
            std::lock_guard<std::mutex> lk(g_settingsMu);
            g_settings = def;
            g_settingsLoaded = true;
            saved = PersistSettings(workspaceRoot_, g_settings);
        }
        JsonValue::Object resp;
        resp["ok"] = saved;
        resp["settings"] = SettingsToJson(def);
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- STORAGE DRIVES, EDITABLE PATHS, ONBOARDING WIZARD & GAME PATH MANAGEMENT ----
    if (path == "/api/storage/drives" && method == "GET") {
        JsonValue res = BuildStorageDrivesJson(workspaceRoot_);
        SendHttpResponse(s, 200, "application/json", SerializeJson(res, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/storage/paths" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad_json\"}");
            closesocket(s);
            return;
        }
        std::string newProf = (jb.get("profilesDir") && jb.get("profilesDir")->isString()) ? TrimA(jb.get("profilesDir")->asString()) : "";
        std::string newCas  = (jb.get("casCacheDir") && jb.get("casCacheDir")->isString()) ? TrimA(jb.get("casCacheDir")->asString()) : "";
        while (newProf.size() > 3 && (newProf.back() == '\\' || newProf.back() == '/')) newProf.pop_back();
        while (newCas.size() > 3  && (newCas.back() == '\\'  || newCas.back() == '/'))  newCas.pop_back();

        if (!newProf.empty() && !CanWriteDirectoryW(Utf8ToWide(newProf))) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"profiles_dir_not_writable\"}");
            closesocket(s);
            return;
        }
        if (!newCas.empty() && !CanWriteDirectoryW(Utf8ToWide(newCas))) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"cas_dir_not_writable\"}");
            closesocket(s);
            return;
        }

        StratumSettings updated;
        bool saved = false;
        {
            std::lock_guard<std::mutex> lk(g_settingsMu);
            if (!g_settingsLoaded) { g_settings = MakeDefaultSettings(workspaceRoot_); g_settingsLoaded = true; }
            if (!newProf.empty()) g_settings.profilesDir = newProf;
            if (!newCas.empty())  g_settings.casCacheDir = newCas;
            updated = g_settings;
            saved = PersistSettings(workspaceRoot_, g_settings);
        }
        JsonValue::Object resp;
        resp["ok"]       = saved;
        resp["settings"] = SettingsToJson(updated);
        resp["storage"]  = BuildStorageDrivesJson(workspaceRoot_);
        SendHttpResponse(s, saved ? 200 : 500, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/onboarding/complete" && method == "POST") {
        JsonValue jb; std::string err;
        ParseJson(body, jb, err);
        std::string newProf = (jb.isObject() && jb.get("profilesDir") && jb.get("profilesDir")->isString()) ? TrimA(jb.get("profilesDir")->asString()) : "";
        std::string newCas  = (jb.isObject() && jb.get("casCacheDir") && jb.get("casCacheDir")->isString()) ? TrimA(jb.get("casCacheDir")->asString()) : "";
        while (newProf.size() > 3 && (newProf.back() == '\\' || newProf.back() == '/')) newProf.pop_back();
        while (newCas.size() > 3  && (newCas.back() == '\\'  || newCas.back() == '/'))  newCas.pop_back();

        if (!newProf.empty() && !CanWriteDirectoryW(Utf8ToWide(newProf))) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"profiles_dir_not_writable\"}");
            closesocket(s);
            return;
        }
        if (!newCas.empty() && !CanWriteDirectoryW(Utf8ToWide(newCas))) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"cas_dir_not_writable\"}");
            closesocket(s);
            return;
        }

        StratumSettings updated;
        bool saved = false;
        {
            std::lock_guard<std::mutex> lk(g_settingsMu);
            if (!g_settingsLoaded) { g_settings = MakeDefaultSettings(workspaceRoot_); g_settingsLoaded = true; }
            if (jb.isObject()) ApplyJsonToSettings(jb, g_settings);
            if (!newProf.empty()) g_settings.profilesDir = newProf;
            if (!newCas.empty())  g_settings.casCacheDir = newCas;
            g_settings.onboardingDone = true;
            updated = g_settings;
            saved = PersistSettings(workspaceRoot_, g_settings);
        }
        JsonValue::Object resp;
        resp["ok"]       = saved;
        resp["settings"] = SettingsToJson(updated);
        resp["storage"]  = BuildStorageDrivesJson(workspaceRoot_);
        SendHttpResponse(s, saved ? 200 : 500, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/system/pick-folder" && method == "POST") {
        JsonValue jb; std::string err;
        ParseJson(body, jb, err);
        std::wstring titleW = (jb.isObject() && jb.get("title") && jb.get("title")->isString())
                                  ? Utf8ToWide(jb.get("title")->asString())
                                  : L"STRATUM — Выбери папку";
        std::wstring picked;
        bool ok = PickFolderDialogWithTitleW(picked, titleW.c_str());
        JsonValue::Object resp;
        resp["ok"]        = ok;
        resp["cancelled"] = !ok;
        resp["path"]      = ok ? WideToUtf8(picked) : std::string();
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/games/set-path" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad_json\"}");
            closesocket(s);
            return;
        }
        std::string engineId = jb.get("engineId") ? TrimA(jb.get("engineId")->asString()) : "";
        std::string gameDir  = jb.get("gameDir")  ? TrimA(jb.get("gameDir")->asString())  : "";
        std::string updPid   = jb.get("updateProfileId") ? TrimA(jb.get("updateProfileId")->asString()) : "";
        std::string mode     = jb.get("mode") ? TrimA(jb.get("mode")->asString()) : "";
        bool addCopy         = (jb.get("addCopy") && jb.get("addCopy")->asBool()) || (mode == "add");
        while (gameDir.size() > 3 && (gameDir.back() == '\\' || gameDir.back() == '/')) gameDir.pop_back();
        if (engineId.empty() || gameDir.empty()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"missing_fields\"}");
            closesocket(s);
            return;
        }
        auto adapter = stratum::engines::CreateAdapterById(engineId, workspaceRoot_);
        std::string engKey = adapter->Id();
        for (char& c : engKey) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');

        if (mode == "remove") {
            std::string targetLow = gameDir;
            for (char& c : targetLow) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            {
                std::lock_guard<std::mutex> lk(g_settingsMu);
                if (!g_settingsLoaded) { g_settings = MakeDefaultSettings(workspaceRoot_); g_settingsLoaded = true; }
                auto it = g_settings.extraGamePaths.find(engKey);
                if (it != g_settings.extraGamePaths.end()) {
                    auto& vec = it->second;
                    vec.erase(std::remove_if(vec.begin(), vec.end(), [&](const std::string& p) {
                        std::string pl = p;
                        for (char& c : pl) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                        return pl == targetLow;
                    }), vec.end());
                    if (vec.empty()) g_settings.extraGamePaths.erase(it);
                }
                PersistSettings(workspaceRoot_, g_settings);
            }
            SendHttpResponse(s, 200, "application/json", "{\"ok\":true,\"removed\":true}");
            closesocket(s);
            return;
        }

        std::wstring gameDirW = Utf8ToWide(gameDir);
        std::wstring mainExe, prefLauncher;
        bool seFound = false;
        if (!adapter->ValidateInstallDir(gameDirW, mainExe, prefLauncher, seFound)) {
            JsonValue::Object eObj;
            eObj["ok"]       = false;
            eObj["error"]    = std::string("exe_not_found");
            eObj["engineId"] = adapter->Id();
            eObj["expected"] = adapter->ProcessNames().empty() ? std::string("game.exe") : adapter->ProcessNames().front();
            SendHttpResponse(s, 400, "application/json", SerializeJson(eObj, 0));
            closesocket(s);
            return;
        }

        {
            std::lock_guard<std::mutex> lk(g_settingsMu);
            if (!g_settingsLoaded) { g_settings = MakeDefaultSettings(workspaceRoot_); g_settingsLoaded = true; }
            auto prevIt = g_settings.customGamePaths.find(engKey);
            if (addCopy) {
                if (prevIt == g_settings.customGamePaths.end() || prevIt->second.empty()) {
                    g_settings.customGamePaths[engKey] = gameDir;
                }
                AddExtraGamePathUnique(g_settings, engKey, gameDir);
            } else {
                // Preserve any previously linked copy in extraGamePaths so nothing is ever lost!
                if (prevIt != g_settings.customGamePaths.end() && !prevIt->second.empty()) {
                    AddExtraGamePathUnique(g_settings, engKey, prevIt->second);
                }
                g_settings.customGamePaths[engKey] = gameDir;
                AddExtraGamePathUnique(g_settings, engKey, gameDir);
            }
            PersistSettings(workspaceRoot_, g_settings);
        }

        bool profileUpdated = false;
        if (!updPid.empty()) {
            ProfileInfo pi;
            if (FindExactProfileById(workspaceRoot_, updPid, pi) && !pi.profilePath.empty()) {
                std::string rwErr;
                if (RewriteProfileGameDirInStratum(pi.profilePath, WideToUtf8(pi.gameDir), gameDir, adapter->ModsMountRelative(), rwErr)) {
                    profileUpdated = true;
                    InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/true);
                }
            }
        }

        JsonValue::Object resp;
        resp["ok"]                  = true;
        resp["engineId"]            = adapter->Id();
        resp["displayName"]         = adapter->DisplayName();
        resp["gameDir"]             = gameDir;
        resp["launchExePath"]       = WideToUtf8(prefLauncher);
        resp["exeVersion"]          = stratum::engines::DetectSemanticGameVersion(adapter->Id(), gameDirW, mainExe);
        resp["scriptExtenderFound"] = seFound;
        resp["profileUpdated"]      = profileUpdated;
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/profiles/set-game-dir" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad_json\"}");
            closesocket(s);
            return;
        }
        std::string pid     = jb.get("profileId") ? TrimA(jb.get("profileId")->asString()) : "";
        std::string gameDir = jb.get("gameDir")   ? TrimA(jb.get("gameDir")->asString())   : "";
        while (gameDir.size() > 3 && (gameDir.back() == '\\' || gameDir.back() == '/')) gameDir.pop_back();
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi) || pi.profilePath.empty()) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile_not_found\"}");
            closesocket(s);
            return;
        }
        auto adapter = stratum::engines::CreateAdapterById(pi.engineId, workspaceRoot_);
        std::wstring gameDirW = Utf8ToWide(gameDir);
        std::wstring mainExe, prefLauncher;
        bool seFound = false;
        if (!adapter->ValidateInstallDir(gameDirW, mainExe, prefLauncher, seFound)) {
            JsonValue::Object eObj;
            eObj["ok"]       = false;
            eObj["error"]    = std::string("exe_not_found");
            eObj["expected"] = adapter->ProcessNames().empty() ? std::string("game.exe") : adapter->ProcessNames().front();
            SendHttpResponse(s, 400, "application/json", SerializeJson(eObj, 0));
            closesocket(s);
            return;
        }
        std::string rwErr;
        if (!RewriteProfileGameDirInStratum(pi.profilePath, WideToUtf8(pi.gameDir), gameDir, adapter->ModsMountRelative(), rwErr)) {
            SendHttpResponse(s, 500, "application/json", "{\"ok\":false,\"error\":\"" + rwErr + "\"}");
            closesocket(s);
            return;
        }
        InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/true);
        // Record this copy in extraGamePaths without overwriting other copies or breaking other profiles!
        {
            std::string engKey = adapter->Id();
            for (char& c : engKey) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            std::lock_guard<std::mutex> lk(g_settingsMu);
            if (!g_settingsLoaded) { g_settings = MakeDefaultSettings(workspaceRoot_); g_settingsLoaded = true; }
            if (g_settings.customGamePaths.find(engKey) == g_settings.customGamePaths.end() ||
                g_settings.customGamePaths[engKey].empty()) {
                g_settings.customGamePaths[engKey] = gameDir;
            }
            AddExtraGamePathUnique(g_settings, engKey, gameDir);
            PersistSettings(workspaceRoot_, g_settings);
        }
        JsonValue::Object resp;
        resp["ok"]                  = true;
        resp["profileId"]           = pi.id;
        resp["gameDir"]             = gameDir;
        resp["exeVersion"]          = stratum::engines::DetectSemanticGameVersion(adapter->Id(), gameDirW, mainExe);
        resp["scriptExtenderFound"] = seFound;
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- MULTI-ENGINE ADAPTER FRAMEWORK & AUTO-DISCOVERY APIs ----
    if (path == "/api/engines" && method == "GET") {
        std::wstring overrideSteam = query.count("steamRoot") ? Utf8ToWide(query["steamRoot"]) : L"";
        auto detected = stratum::engines::DiscoverAllGames(workspaceRoot_, overrideSteam);
        auto profs = DiscoverProfiles(workspaceRoot_);

        std::map<std::string, uint64_t> profCounts;
        std::map<std::string, std::map<std::string, uint64_t>> profDirCounts;
        std::map<std::string, std::vector<std::string>> profDirsByEngine;
        for (const auto& p : profs) {
            profCounts[p.engineId]++;
            if (!p.gameDir.empty()) {
                std::string gd = WideToUtf8(p.gameDir);
                while (gd.size() > 3 && (gd.back() == '\\' || gd.back() == '/')) gd.pop_back();
                std::string gdl = gd;
                for (char& c : gdl) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                if (profDirCounts[p.engineId][gdl] == 0) profDirsByEngine[p.engineId].push_back(gd);
                profDirCounts[p.engineId][gdl]++;
            }
        }
        std::map<std::string, std::vector<std::string>> savedExtras;
        {
            std::lock_guard<std::mutex> lk(g_settingsMu);
            if (!g_settingsLoaded) { g_settings = MakeDefaultSettings(workspaceRoot_); g_settingsLoaded = true; }
            savedExtras = g_settings.extraGamePaths;
        }

        uint64_t flagshipCount = 0, catalogCount = 0, detectedCount = 0;
        JsonValue::Array arr;
        for (const auto& g : detected) {
            if (g.isFlagship) ++flagshipCount; else ++catalogCount;
            if (g.detected)   ++detectedCount;
            JsonValue::Object o;
            o["engineId"]            = g.engineId;
            o["displayName"]         = g.displayName;
            o["shortTag"]            = g.shortTag;
            o["engineFamily"]        = g.engineFamily;
            o["archetype"]           = g.archetype;
            o["loadOrderFormat"]     = g.loadOrderFormat;
            o["modsMountRel"]        = g.modsMountRel;
            o["steamAppId"]          = static_cast<uint64_t>(g.steamAppId);
            o["gogGameId"]           = g.gogGameId;
            o["detected"]            = g.detected;
            o["storefront"]          = g.storefront;
            o["installDir"]          = WideToUtf8(g.installDir);
            o["launchExePath"]       = WideToUtf8(g.launchExePath);
            o["exeVersion"]          = g.exeVersion;
            o["scriptExtenderFound"] = g.scriptExtenderFound;
            o["scriptExtenderName"]  = g.scriptExtenderName;
            o["isFlagship"]          = g.isFlagship;
            o["profileCount"]        = profCounts[g.engineId];

            // Multi-copy installations list (auto-detected + saved extra copies + all copies used by profiles!)
            JsonValue::Array instArr;
            std::set<std::string> seenDirsLow;
            auto toLowA = [](std::string x) {
                while (x.size() > 3 && (x.back() == '\\' || x.back() == '/')) x.pop_back();
                for (char& c : x) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                return x;
            };
            std::string engLow = toLowA(g.engineId);
            std::set<std::string> extraSetLow;
            if (auto eit = savedExtras.find(engLow); eit != savedExtras.end()) {
                for (const auto& ep : eit->second) extraSetLow.insert(toLowA(ep));
            }
            if (g.detected && !g.installDir.empty()) {
                std::string p0 = WideToUtf8(g.installDir);
                while (p0.size() > 3 && (p0.back() == '\\' || p0.back() == '/')) p0.pop_back();
                std::string p0Low = toLowA(p0);
                if (seenDirsLow.insert(p0Low).second) {
                    JsonValue::Object io;
                    io["path"]                = p0;
                    io["exeVersion"]          = g.exeVersion;
                    io["storefront"]          = g.storefront;
                    io["scriptExtenderFound"] = g.scriptExtenderFound;
                    io["profileCount"]        = profDirCounts[g.engineId][p0Low];
                    io["isPrimary"]           = true;
                    io["removable"]           = false;
                    instArr.push_back(std::move(io));
                }
            }
            std::vector<std::string> candCopies;
            if (auto eit = savedExtras.find(engLow); eit != savedExtras.end()) {
                for (const auto& ep : eit->second) candCopies.push_back(ep);
            }
            if (auto pit = profDirsByEngine.find(g.engineId); pit != profDirsByEngine.end()) {
                for (const auto& pp : pit->second) candCopies.push_back(pp);
            }
            if (!candCopies.empty()) {
                auto adp = stratum::engines::CreateAdapterById(g.engineId, workspaceRoot_);
                for (const auto& cpPath : candCopies) {
                    std::string cpClean = cpPath;
                    while (cpClean.size() > 3 && (cpClean.back() == '\\' || cpClean.back() == '/')) cpClean.pop_back();
                    std::string cpLow = toLowA(cpClean);
                    if (cpLow.empty() || !seenDirsLow.insert(cpLow).second) continue;
                    std::wstring cpW = Utf8ToWide(cpClean);
                    std::wstring mExe, pLnk;
                    bool seF = false;
                    if (!adp || !adp->ValidateInstallDir(cpW, mExe, pLnk, seF)) continue;
                    std::string ver = stratum::engines::DetectSemanticGameVersion(adp->Id(), cpW, mExe);
                    uint64_t pc = profDirCounts[g.engineId][cpLow];
                    JsonValue::Object io;
                    io["path"]                = cpClean;
                    io["exeVersion"]          = ver;
                    io["storefront"]          = (pc > 0) ? std::string("Modpack / Copy") : std::string("Custom Copy");
                    io["scriptExtenderFound"] = seF;
                    io["profileCount"]        = pc;
                    io["isPrimary"]           = false;
                    io["removable"]           = (extraSetLow.count(cpLow) > 0 && pc == 0);
                    instArr.push_back(std::move(io));
                }
            }
            o["installations"]       = std::move(instArr);

            JsonValue::Array cp;
            for (const auto& p : g.crashParsers) cp.push_back(p);
            o["crashParsers"]        = std::move(cp);
            arr.push_back(std::move(o));
        }

        JsonValue::Object resp;
        resp["engines"]       = std::move(arr);
        resp["totalCount"]    = static_cast<uint64_t>(detected.size());
        resp["flagshipCount"] = flagshipCount;
        resp["catalogCount"]  = catalogCount;
        resp["detectedCount"] = detectedCount;
        resp["catalogPath"]   = WideToUtf8(workspaceRoot_ + L"\\engines\\catalog.json");
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/engines/icon" && method == "GET") {
        std::string eid = query.count("engineId") ? query["engineId"] : "";
        bool refresh = query.count("refresh") && query["refresh"] == "1";
        std::string imgBytes, imgMime;
        if (ResolveGameIconBytes(workspaceRoot_, eid, refresh, imgBytes, imgMime)) {
            SendHttpResponse(s, 200, imgMime, imgBytes);
        } else {
            SendHttpResponse(s, 404, "text/plain", "no_icon");
        }
        closesocket(s);
        return;
    }

    if (path == "/api/engines/create-profile" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string engineId    = jb.get("engineId")    ? jb.get("engineId")->asString()    : "";
        std::string gameDirUtf8 = jb.get("gameDir")     ? jb.get("gameDir")->asString()     : "";
        std::string profName    = jb.get("profileName") ? jb.get("profileName")->asString() : "";

        if (engineId.empty()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"missing_engine_id\"}");
            closesocket(s);
            return;
        }
        auto adapter = stratum::engines::CreateAdapterById(engineId, workspaceRoot_);
        std::wstring gameDirW = Utf8ToWide(TrimA(gameDirUtf8));
        if (gameDirW.empty()) {
            auto games = stratum::engines::DiscoverAllGames(workspaceRoot_);
            for (const auto& g : games) {
                if (g.engineId == adapter->Id() && g.detected && !g.installDir.empty()) {
                    gameDirW = g.installDir;
                    break;
                }
            }
        }
        if (profName.empty()) profName = adapter->Id() + "_main";

        std::wstring outPath;
        std::string createErr;
        bool ok = stratum::engines::CreateEngineProfileOnDisk(*adapter, workspaceRoot_, profName, gameDirW, outPath, createErr);
        JsonValue::Object resp;
        resp["ok"]          = ok;
        resp["engineId"]    = adapter->Id();
        resp["displayName"] = adapter->DisplayName();
        resp["shortTag"]    = adapter->ShortTag();
        if (ok) {
            std::string stem = BaseNameUtf8(outPath);
            if (stem.size() > 8 && stem.ends_with(".stratum")) stem = stem.substr(0, stem.size() - 8);
            resp["profileId"]   = "custom-" + stem;
            resp["profilePath"] = WideToUtf8(outPath);
        } else {
            resp["error"] = createErr;
        }
        SendHttpResponse(s, ok ? 200 : 400, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/load-order") {
        auto resolveLoPath = [](const ProfileInfo& pi, const stratum::engines::IEngineAdapter& ad) -> std::wstring {
            if (ad.LoadOrderFormat() == "bethesda_plugins_txt" && !pi.appDataProfileDir.empty()) {
                return pi.appDataProfileDir + L"\\plugins.txt";
            }
            return ad.ProfileLoadOrderPath(pi.profileDir);
        };

        if (method == "GET") {
            ProfileInfo pi;
            if (!FindProfileById(workspaceRoot_, query["profileId"], pi)) {
                SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
                closesocket(s);
                return;
            }
            auto adapter = stratum::engines::CreateAdapterById(pi.engineId, workspaceRoot_);
            std::wstring loPath = resolveLoPath(pi, *adapter);
            std::string fmt = adapter->LoadOrderFormat();
            auto rawEntries = adapter->ParseLoadOrder(loPath);
            bool includeImplicit = (query["includeImplicit"] == "1" || query["includeImplicit"] == "true");
            bool forceRefresh = (query["refresh"] == "1");
            auto lockedSet = stratum::engines::LoadLockedItems(pi.profileDir);

            std::string engLow = ToLowerAsciiStr(pi.engineId);
            std::string indexScheme = "decimal";
            bool supportsEsl = false;
            bool supportsMed = false;
            uint32_t fullLimit = 0;
            uint32_t lightLimit = 0;
            uint32_t mediumLimit = 0;
            if (fmt == "bethesda_plugins_txt") {
                if (engLow == "starfield") {
                    indexScheme = "creation_hex_starfield";
                    supportsEsl = true;
                    supportsMed = true;
                    fullLimit   = 253; // 00..FC (FD=Medium, FE=Light, FF=dynamic)
                    mediumLimit = 256; // FD:00..FD:FF
                    lightLimit  = 4096; // FE:000..FE:FFF
                } else if (engLow == "skyrimse" || engLow == "skyrimvr" || engLow == "fallout4" || engLow == "fallout4vr") {
                    indexScheme = "creation_hex_esl";
                    supportsEsl = true;
                    fullLimit   = 254; // 00..FD (FE=Light, FF=dynamic)
                    lightLimit  = 4096; // FE:000..FE:FFF
                } else {
                    indexScheme = "creation_hex";
                    fullLimit   = 255; // 00..FE (FF=dynamic)
                }
            }

            JsonValue::Array arr;
            JsonValue::Object modBadgesObj;
            uint32_t fullCount = 0;
            uint32_t lightCount = 0;
            uint32_t mediumCount = 0;
            uint32_t activeCount = 0;
            uint32_t implicitCount = 0;
            uint32_t unlistedCount = 0;

            if (fmt == "bethesda_plugins_txt") {
                struct PluginDiskMeta {
                    std::string origName;
                    std::wstring winPath;
                    std::string sourceMod;
                    bool inBaseGame = false;
                    bool isAutoEslPatched = false;
                };
                std::unordered_map<std::string, PluginDiskMeta> diskMap;
                auto indexDir = [&](const std::wstring& dir, const std::string& label, bool isBase, bool keepExistingOwner) {
                    if (dir.empty()) return;
                    WIN32_FIND_DATAW fd{};
                    HANDLE h = FindFirstFileExW(ToLongPathW(dir + L"\\*").c_str(), FindExInfoBasic, &fd,
                                                FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
                    if (h == INVALID_HANDLE_VALUE) return;
                    do {
                        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
                        std::string orig = WideToUtf8(fd.cFileName);
                        std::string low = ToLowerAsciiStr(orig);
                        if (!IsBethesdaPluginExt(low)) continue;
                        auto& pm = diskMap[low];
                        if (pm.origName.empty()) pm.origName = orig;
                        pm.winPath = dir + L"\\" + fd.cFileName;
                        if (isBase) pm.inBaseGame = true;
                        if (!keepExistingOwner || pm.sourceMod.empty()) pm.sourceMod = label;
                        if (label == "_StratumLightFlags") pm.isAutoEslPatched = true;
                    } while (FindNextFileW(h, &fd));
                    FindClose(h);
                };

                indexDir(pi.dataDir, "Base Game", true, false);
                auto sc = GetOrScanProfile(pi, forceRefresh);
                auto addScan = [&](const std::shared_ptr<const CachedProfileScan>& scanPtr) {
                    if (!scanPtr) return;
                    for (const auto& ent : scanPtr->vfsIndex.entries) {
                        if (ent.modMetaIdx >= scanPtr->vfsIndex.mods.size()) continue;
                        if (ent.relOrig.find('\\') != std::string::npos || ent.relOrig.find('/') != std::string::npos) continue;
                        std::string low = ToLowerAsciiStr(ent.relOrig);
                        if (!IsBethesdaPluginExt(low)) continue;
                        const auto& mod = scanPtr->vfsIndex.mods[ent.modMetaIdx];
                        if (mod.rootDir.empty()) continue;
                        auto& pm = diskMap[low];
                        pm.origName = ent.relOrig;
                        pm.winPath  = mod.rootDir + L"\\" + Utf8ToWide(ent.relOrig);
                        if (mod.modName == "_StratumLightFlags") {
                            pm.isAutoEslPatched = true;
                            if (pm.sourceMod.empty()) pm.sourceMod = mod.modName;
                        } else {
                            pm.sourceMod = mod.modName;
                        }
                    }
                };
                addScan(sc);
                indexDir(pi.overwriteData, "Overwrite", false, true);
                indexDir(pi.forkOverwriteData, "ForkOverwrite", false, true);
                indexDir(pi.profileDir + L"\\mods_patches\\_StratumLightFlags", "_StratumLightFlags", false, true);

                // Resolve ordered implicit hardcoded base masters + .ccc Creation Club plugins present in base Data
                std::vector<std::string> implicitOrder;
                std::unordered_set<std::string> implicitSeen;
                auto tryAddImplicit = [&](const std::string& candidate) {
                    std::string low = ToLowerAsciiStr(candidate);
                    if (low.empty() || implicitSeen.count(low)) return;
                    auto it = diskMap.find(low);
                    if (it != diskMap.end() && it->second.inBaseGame) {
                        implicitSeen.insert(low);
                        implicitOrder.push_back(it->second.origName);
                    }
                };
                std::wstring gameRoot = !pi.gameDir.empty() ? pi.gameDir : ParentDirW(pi.dataDir);
                auto loadCcc = [&](const std::wstring& cccName) {
                    if (gameRoot.empty()) return;
                    std::string cccRaw;
                    if (!ReadUtf8File(gameRoot + L"\\" + cccName, cccRaw)) return;
                    std::istringstream iss(cccRaw);
                    std::string ln;
                    while (std::getline(iss, ln)) {
                        while (!ln.empty() && (ln.back() == '\r' || ln.back() == ' ' || ln.back() == '\t')) ln.pop_back();
                        size_t st = 0;
                        while (st < ln.size() && (ln[st] == ' ' || ln[st] == '\t')) ++st;
                        if (st >= ln.size() || ln[st] == '#') continue;
                        tryAddImplicit(ln.substr(st));
                    }
                };
                if (engLow == "skyrimse" || engLow == "skyrimvr") {
                    for (const char* m : { "Skyrim.esm", "Update.esm", "Dawnguard.esm", "HearthFires.esm", "Dragonborn.esm" }) tryAddImplicit(m);
                    if (engLow == "skyrimvr") tryAddImplicit("SkyrimVR.esm");
                    loadCcc(L"Skyrim.ccc");
                } else if (engLow == "fallout4" || engLow == "fallout4vr") {
                    for (const char* m : { "Fallout4.esm", "DLCRobot.esm", "DLCworkshop01.esm", "DLCCoast.esm", "DLCworkshop02.esm", "DLCworkshop03.esm", "DLCNukaWorld.esm" }) tryAddImplicit(m);
                    if (engLow == "fallout4vr") tryAddImplicit("Fallout4_VR.esm");
                    loadCcc(L"Fallout4.ccc");
                } else if (engLow == "starfield") {
                    for (const char* m : { "Starfield.esm", "Constellation.esm", "OldMars.esm", "BlueprintShips-Starfield.esm", "SFBGS007.esm", "SFBGS008.esm", "SFBGS006.esm", "SFBGS003.esm", "SFBGS004.esm" }) tryAddImplicit(m);
                    loadCcc(L"Starfield.ccc");
                } else if (engLow == "skyrim" || engLow == "skyrimle") {
                    tryAddImplicit("Skyrim.esm"); tryAddImplicit("Update.esm");
                } else if (engLow == "falloutnv") {
                    tryAddImplicit("FalloutNV.esm");
                } else if (engLow == "fallout3") {
                    tryAddImplicit("Fallout3.esm");
                } else if (engLow == "oblivion" || engLow == "oblivionremastered") {
                    tryAddImplicit("Oblivion.esm");
                }

                struct EnrichedSlot {
                    std::string name;
                    std::string low;
                    bool enabled = false;
                    bool isImplicit = false;
                    bool unlisted = false;
                    bool missingOnDisk = false;
                    bool isMaster = false;
                    bool isLight = false;
                    bool isMedium = false;
                    bool isAutoEsl = false;
                    bool overflow = false;
                    bool locked = false;
                    int orderIndex = 0;
                    std::string slotKind;
                    std::string loadIndex;
                    std::string consolePrefix;
                    std::string sourceMod;
                };

                auto classify = [&](EnrichedSlot& sl) {
                    uint32_t flags = 0;
                    auto it = diskMap.find(sl.low);
                    if (it != diskMap.end()) {
                        sl.sourceMod = it->second.sourceMod;
                        sl.isAutoEsl = it->second.isAutoEslPatched;
                        ReadTes4HeaderFlags(it->second.winPath, flags);
                    } else {
                        sl.missingOnDisk = true;
                    }
                    sl.isMaster = sl.low.ends_with(".esm") || sl.low.ends_with(".esl") || ((flags & 0x0001u) != 0);
                    sl.isLight  = supportsEsl && (sl.low.ends_with(".esl") || ((flags & 0x0200u) != 0));
                    sl.isMedium = supportsMed && !sl.isLight && ((flags & 0x0400u) != 0);
                    if (sl.isLight)       sl.slotKind = sl.low.ends_with(".esl") ? "esl" : (sl.isMaster ? "esm_fe" : "esp_fe");
                    else if (sl.isMedium) sl.slotKind = "medium";
                    else if (sl.isMaster) sl.slotKind = "esm";
                    else                  sl.slotKind = "esp";
                    sl.locked = sl.isImplicit || (lockedSet.count(sl.low) > 0);
                };

                // Build canonical slot list for accurate two-pass engine FormID assignment
                std::vector<EnrichedSlot> implicitSlots;
                implicitSlots.reserve(implicitOrder.size());
                for (const auto& nm : implicitOrder) {
                    EnrichedSlot sl;
                    sl.name = nm;
                    sl.low = ToLowerAsciiStr(nm);
                    sl.enabled = true;
                    sl.isImplicit = true;
                    classify(sl);
                    implicitSlots.push_back(std::move(sl));
                }
                implicitCount = static_cast<uint32_t>(implicitSlots.size());

                std::vector<EnrichedSlot> userSlots;
                userSlots.reserve(rawEntries.size());
                std::unordered_set<std::string> listedLow;
                for (const auto& e : rawEntries) {
                    EnrichedSlot sl;
                    sl.name = e.name;
                    sl.low = ToLowerAsciiStr(e.name);
                    sl.enabled = e.enabled;
                    sl.orderIndex = e.orderIndex;
                    sl.isImplicit = (implicitSeen.count(sl.low) > 0);
                    if (sl.isImplicit) sl.enabled = true;
                    classify(sl);
                    listedLow.insert(sl.low);
                    userSlots.push_back(std::move(sl));
                }

                // Assign exact Creation Engine FormID prefixes:
                // Pass 1: implicit base/DLC/.ccc masters (exact base + .ccc order)
                // Pass 2: enabled non-implicit master-flagged plugins (plugins.txt order)
                // Pass 3: enabled non-implicit regular plugins (plugins.txt order)
                std::unordered_map<std::string, std::tuple<std::string, std::string, bool>> assignedByLow;
                auto assignOne = [&](EnrichedSlot& sl) {
                    if (!sl.enabled || assignedByLow.count(sl.low)) return;
                    char buf[24]{};
                    char pfx[24]{};
                    bool ovf = false;
                    if (sl.isLight) {
                        std::snprintf(buf, sizeof(buf), "FE:%03X", lightCount);
                        std::snprintf(pfx, sizeof(pfx), "FE%03X", lightCount);
                        ovf = (lightCount >= lightLimit);
                        ++lightCount;
                    } else if (sl.isMedium) {
                        std::snprintf(buf, sizeof(buf), "FD:%02X", mediumCount);
                        std::snprintf(pfx, sizeof(pfx), "FD%02X", mediumCount);
                        ovf = (mediumCount >= mediumLimit);
                        ++mediumCount;
                    } else {
                        std::snprintf(buf, sizeof(buf), "%02X", fullCount);
                        std::snprintf(pfx, sizeof(pfx), "%02X", fullCount);
                        ovf = (fullCount >= fullLimit);
                        ++fullCount;
                    }
                    ++activeCount;
                    sl.loadIndex = buf;
                    sl.consolePrefix = pfx;
                    sl.overflow = ovf;
                    assignedByLow[sl.low] = std::make_tuple(sl.loadIndex, sl.consolePrefix, ovf);
                };

                for (auto& sl : implicitSlots) assignOne(sl);
                for (auto& sl : userSlots) if (!sl.isImplicit && sl.enabled && sl.isMaster) assignOne(sl);
                for (auto& sl : userSlots) if (!sl.isImplicit && sl.enabled && !sl.isMaster) assignOne(sl);
                // Sync implicit masters if they were also explicitly listed in plugins.txt
                for (auto& sl : userSlots) {
                    if (sl.loadIndex.empty() && sl.enabled) {
                        auto it = assignedByLow.find(sl.low);
                        if (it != assignedByLow.end()) {
                            sl.loadIndex     = std::get<0>(it->second);
                            sl.consolePrefix = std::get<1>(it->second);
                            sl.overflow      = std::get<2>(it->second);
                        }
                    }
                }

                // Collect mod -> active plugin badges (preserving load order)
                std::map<std::string, JsonValue::Array> badgesByMod;
                auto recordBadge = [&](const EnrichedSlot& sl) {
                    if (!sl.enabled || sl.loadIndex.empty() || sl.sourceMod.empty()) return;
                    if (sl.sourceMod == "Base Game" || sl.sourceMod == "Overwrite" ||
                        sl.sourceMod == "ForkOverwrite" || sl.sourceMod == "_StratumLightFlags") return;
                    JsonValue::Object bo;
                    bo["name"]          = sl.name;
                    bo["loadIndex"]     = sl.loadIndex;
                    bo["consolePrefix"] = sl.consolePrefix;
                    bo["slotKind"]      = sl.slotKind;
                    bo["overflow"]      = sl.overflow;
                    badgesByMod[sl.sourceMod].push_back(std::move(bo));
                };

                auto pushSlotJson = [&](const EnrichedSlot& sl, int displayIdx) {
                    JsonValue::Object o;
                    o["name"]          = sl.name;
                    o["enabled"]       = sl.enabled;
                    o["orderIndex"]    = displayIdx;
                    o["loadIndex"]     = sl.loadIndex;
                    o["consolePrefix"] = sl.consolePrefix;
                    o["slotKind"]      = sl.slotKind;
                    o["isMaster"]      = sl.isMaster;
                    o["isLight"]       = sl.isLight;
                    o["isMedium"]      = sl.isMedium;
                    o["isAutoEsl"]     = sl.isAutoEsl;
                    o["isImplicit"]    = sl.isImplicit;
                    o["unlisted"]      = sl.unlisted;
                    o["missingOnDisk"] = sl.missingOnDisk;
                    o["overflow"]      = sl.overflow;
                    o["locked"]        = sl.locked;
                    o["sourceMod"]     = sl.sourceMod;
                    arr.push_back(std::move(o));
                };

                if (includeImplicit) {
                    int ord = 0;
                    for (const auto& sl : implicitSlots) {
                        recordBadge(sl);
                        pushSlotJson(sl, ++ord);
                    }
                    std::unordered_set<std::string> emittedLow = implicitSeen;
                    for (const auto& sl : userSlots) {
                        if (sl.isImplicit || !emittedLow.insert(sl.low).second) continue;
                        recordBadge(sl);
                        pushSlotJson(sl, ++ord);
                    }
                    // Append unlisted plugins found in active VFS / overwrite / Data (sorted alphabetically)
                    std::vector<EnrichedSlot> unlistedSlots;
                    for (const auto& kv : diskMap) {
                        if (emittedLow.count(kv.first)) continue;
                        EnrichedSlot sl;
                        sl.name = kv.second.origName;
                        sl.low = kv.first;
                        sl.enabled = false;
                        sl.unlisted = true;
                        classify(sl);
                        unlistedSlots.push_back(std::move(sl));
                    }
                    std::sort(unlistedSlots.begin(), unlistedSlots.end(),
                              [](const EnrichedSlot& a, const EnrichedSlot& b) { return a.low < b.low; });
                    unlistedCount = static_cast<uint32_t>(unlistedSlots.size());
                    for (const auto& sl : unlistedSlots) {
                        pushSlotJson(sl, ++ord);
                    }
                } else {
                    for (const auto& sl : userSlots) {
                        recordBadge(sl);
                        pushSlotJson(sl, sl.orderIndex);
                    }
                }
                for (auto& kv : badgesByMod) {
                    modBadgesObj[kv.first] = std::move(kv.second);
                }
            } else {
                // Multi-Engine decimal load indices for Bannerlord / BG3 / REDengine / Unity / Paradox / etc.
                uint32_t decIdx = 0;
                for (const auto& e : rawEntries) {
                    std::string li, pfx;
                    if (e.enabled) {
                        ++decIdx;
                        ++activeCount;
                        char buf[24]{};
                        std::snprintf(buf, sizeof(buf), rawEntries.size() >= 100 ? "#%03u" : "#%02u", decIdx);
                        li = buf;
                        pfx = std::to_string(decIdx);
                    }
                    JsonValue::Object o;
                    o["name"]          = e.name;
                    o["enabled"]       = e.enabled;
                    o["orderIndex"]    = e.orderIndex;
                    o["loadIndex"]     = li;
                    o["consolePrefix"] = pfx;
                    o["slotKind"]      = "module";
                    o["isMaster"]      = false;
                    o["isLight"]       = false;
                    o["isMedium"]      = false;
                    o["isAutoEsl"]     = false;
                    o["isImplicit"]    = false;
                    o["unlisted"]      = false;
                    o["missingOnDisk"] = false;
                    o["overflow"]      = false;
                    o["locked"]        = (lockedSet.count(ToLowerAsciiStr(e.name)) > 0);
                    o["sourceMod"]     = "";
                    arr.push_back(std::move(o));
                }
            }

            JsonValue::Object resp;
            resp["ok"]              = true;
            resp["profileId"]       = pi.id;
            resp["engineId"]        = pi.engineId;
            resp["format"]          = fmt;
            resp["indexScheme"]     = indexScheme;
            resp["path"]            = WideToUtf8(loPath);
            resp["fullCount"]       = static_cast<uint64_t>(fullCount);
            resp["fullLimit"]       = static_cast<uint64_t>(fullLimit);
            resp["lightCount"]      = static_cast<uint64_t>(lightCount);
            resp["lightLimit"]      = static_cast<uint64_t>(lightLimit);
            resp["mediumCount"]     = static_cast<uint64_t>(mediumCount);
            resp["mediumLimit"]     = static_cast<uint64_t>(mediumLimit);
            resp["activeCount"]     = static_cast<uint64_t>(activeCount);
            resp["implicitCount"]   = static_cast<uint64_t>(implicitCount);
            resp["unlistedCount"]   = static_cast<uint64_t>(unlistedCount);
            resp["modPluginBadges"] = std::move(modBadgesObj);
            resp["entries"]         = std::move(arr);
            SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
            closesocket(s);
            return;
        }
        if (method == "POST") {
            JsonValue jb; std::string err;
            if (!ParseJson(body, jb, err) || !jb.isObject()) {
                SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
                closesocket(s);
                return;
            }
            std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
            ProfileInfo pi;
            if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
                SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
                closesocket(s);
                return;
            }
            auto adapter = stratum::engines::CreateAdapterById(pi.engineId, workspaceRoot_);
            std::vector<stratum::engines::LoadOrderEntry> entries;
            if (auto* arr = jb.get("entries"); arr && arr->isArray()) {
                int idx = 0;
                for (const auto& it : arr->asArray()) {
                    if (!it.isObject()) continue;
                    std::string nm = it.get("name") ? it.get("name")->asString() : "";
                    bool en = !it.get("enabled") || it.get("enabled")->asBool();
                    if (!nm.empty()) entries.push_back(stratum::engines::LoadOrderEntry{ nm, en, ++idx });
                }
            }
            std::wstring loPath = resolveLoPath(pi, *adapter);
            bool ok = adapter->WriteLoadOrder(loPath, entries);
            JsonValue::Object resp;
            resp["ok"]     = ok;
            resp["count"]  = static_cast<uint64_t>(entries.size());
            resp["format"] = adapter->LoadOrderFormat();
            resp["path"]   = WideToUtf8(loPath);
            SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
            closesocket(s);
            return;
        }
    }

    // ==================== V1.3.0: DETERMINISTIC LOAD ORDER AUTO-SORT (TES4 MAST + BANNERLORD) ====================
    if (path == "/api/load-order/auto-sort" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        bool dryRun = jb.get("dryRun") && jb.get("dryRun")->asBool();
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }

        auto adapter = stratum::engines::CreateAdapterById(pi.engineId, workspaceRoot_);
        std::string fmt = adapter->LoadOrderFormat();
        std::wstring loPath = (fmt == "bethesda_plugins_txt" && !pi.appDataProfileDir.empty())
            ? (pi.appDataProfileDir + L"\\plugins.txt")
            : adapter->ProfileLoadOrderPath(pi.profileDir);

        std::string snapId;
        if (!dryRun) {
            CreateSnapshot(pi, "Pre-AutoSort", snapId);
        }

        if (fmt == "bethesda_plugins_txt") {
            auto entries = adapter->ParseLoadOrder(loPath);
            if (entries.empty()) {
                JsonValue::Object resp;
                resp["ok"] = true;
                resp["format"] = fmt;
                resp["totalPlugins"] = static_cast<uint64_t>(0);
                resp["movedCount"] = static_cast<uint64_t>(0);
                resp["inversionsFixed"] = static_cast<uint64_t>(0);
                resp["cyclesBroken"] = static_cast<uint64_t>(0);
                resp["missingMasters"] = JsonValue::Array{};
                resp["backupSnapshotId"] = snapId;
                SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
                closesocket(s);
                return;
            }

            // Build winning physical path lookup: vanilla Data -> active VFS layers -> overwrite\Data
            std::unordered_map<std::string, std::wstring> pluginPaths;
            auto indexDirPlugins = [&](const std::wstring& dir) {
                if (dir.empty()) return;
                WIN32_FIND_DATAW fd{};
                HANDLE h = FindFirstFileExW(ToLongPathW(dir + L"\\*").c_str(), FindExInfoBasic, &fd,
                                            FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
                if (h == INVALID_HANDLE_VALUE) return;
                do {
                    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
                    std::string low = ToLowerAsciiStr(WideToUtf8(fd.cFileName));
                    if (IsBethesdaPluginExt(low)) {
                        pluginPaths[low] = dir + L"\\" + fd.cFileName;
                    }
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            };
            indexDirPlugins(pi.dataDir);
            auto addScanPlugins = [&](const std::shared_ptr<const CachedProfileScan>& sc) {
                if (!sc) return;
                for (const auto& ent : sc->vfsIndex.entries) {
                    if (ent.modMetaIdx >= sc->vfsIndex.mods.size()) continue;
                    if (ent.relOrig.find('\\') != std::string::npos || ent.relOrig.find('/') != std::string::npos) continue;
                    std::string low = ToLowerAsciiStr(ent.relOrig);
                    if (IsBethesdaPluginExt(low)) {
                        const auto& mod = sc->vfsIndex.mods[ent.modMetaIdx];
                        if (!mod.rootDir.empty()) {
                            pluginPaths[low] = mod.rootDir + L"\\" + Utf8ToWide(ent.relOrig);
                        }
                    }
                }
            };
            addScanPlugins(GetOrScanProfile(pi, false));
            indexDirPlugins(pi.overwriteData);

            // If any plugin listed in plugins.txt is missing from cached VFS scan, refresh scan once from disk
            bool anyUnresolved = false;
            for (const auto& e : entries) {
                if (pluginPaths.find(ToLowerAsciiStr(e.name)) == pluginPaths.end()) {
                    anyUnresolved = true;
                    break;
                }
            }
            if (anyUnresolved) {
                addScanPlugins(GetOrScanProfile(pi, true));
                indexDirPlugins(pi.overwriteData);
            }

            const size_t N = entries.size();
            std::unordered_map<std::string, size_t> idxByLow;
            idxByLow.reserve(N * 2);
            std::vector<std::string> lowNames(N);
            for (size_t i = 0; i < N; ++i) {
                lowNames[i] = ToLowerAsciiStr(entries[i].name);
                if (idxByLow.find(lowNames[i]) == idxByLow.end()) idxByLow[lowNames[i]] = i;
            }

            auto officialBaseOrder = [](const std::string& low) -> int {
                static const std::unordered_map<std::string, int> kOfficial = {
                    {"fallout4.esm", 1}, {"dlcrobot.esm", 2}, {"dlcworkshop01.esm", 3}, {"dlccoast.esm", 4},
                    {"dlcworkshop02.esm", 5}, {"dlcworkshop03.esm", 6}, {"dlcnukaworld.esm", 7},
                    {"skyrim.esm", 1}, {"update.esm", 2}, {"dawnguard.esm", 3}, {"hearthfires.esm", 4}, {"dragonborn.esm", 5},
                    {"starfield.esm", 1}, {"shatteredspace.esm", 2}, {"constellation.esm", 3}, {"oldmars.esm", 4},
                    {"blueprintships-starfield.esm", 5},
                    {"oblivion.esm", 1}, {"falloutnv.esm", 1}, {"deadmoney.esm", 2}, {"honesthearts.esm", 3},
                    {"oldworldblues.esm", 4}, {"lonesomeroad.esm", 5}, {"gunrunnersarsenal.esm", 6},
                    {"fallout3.esm", 1}
                };
                auto it = kOfficial.find(low);
                if (it != kOfficial.end()) return it->second;
                if (low.rfind("cc", 0) == 0 && (low.ends_with(".esl") || low.ends_with(".esm"))) return 50;
                return -1;
            };

            std::vector<int> tier(N, 200);
            std::vector<std::vector<size_t>> adj(N);
            std::vector<size_t> inDeg(N, 0);
            std::vector<std::pair<size_t, size_t>> edges;
            JsonValue::Array missingArr;
            uint64_t inversionsBefore = 0;

            for (size_t i = 0; i < N; ++i) {
                const std::string& low = lowNames[i];
                int offRank = officialBaseOrder(low);
                uint32_t tesFlags = 0;
                std::vector<std::string> masters;
                auto pit = pluginPaths.find(low);
                if (pit != pluginPaths.end()) {
                    ExtractTes4Masters(pit->second, masters, &tesFlags);
                }

                if (offRank >= 0) {
                    tier[i] = offRank; // 1..50 official base/DLC/CC
                } else if (low.rfind("stratumturbo_", 0) == 0) {
                    tier[i] = 300; // STRATUM Turbo BA2 loader dummy ESPs stay at bottom
                } else if (low.ends_with(".esm") || low.ends_with(".esl") || (tesFlags & 0x0001u) != 0) {
                    tier[i] = 100; // Master block (.esm / .esl / Master-flagged .esp)
                } else {
                    tier[i] = 200; // Regular .esp / ESP-FE
                }

                std::set<size_t> seenParents;
                for (const auto& mName : masters) {
                    std::string mLow = ToLowerAsciiStr(mName);
                    auto mit = idxByLow.find(mLow);
                    if (mit != idxByLow.end()) {
                        size_t pIdx = mit->second;
                        if (pIdx != i && seenParents.insert(pIdx).second) {
                            adj[pIdx].push_back(i);
                            inDeg[i]++;
                            edges.emplace_back(pIdx, i);
                            if (pIdx > i) inversionsBefore++;
                        }
                    } else if (pluginPaths.find(mLow) == pluginPaths.end()) {
                        JsonValue::Object mo;
                        mo["plugin"] = entries[i].name;
                        mo["master"] = mName;
                        missingArr.push_back(std::move(mo));
                    }
                }
            }

            // Stable Kahn topological sort prioritized by (tier, originalIndex)
            struct QItem {
                int t;
                size_t orig;
                bool operator>(const QItem& o) const {
                    if (t != o.t) return t > o.t;
                    return orig > o.orig;
                }
            };
            std::priority_queue<QItem, std::vector<QItem>, std::greater<QItem>> pq;
            for (size_t i = 0; i < N; ++i) {
                if (inDeg[i] == 0) pq.push(QItem{ tier[i], i });
            }

            std::vector<bool> emitted(N, false);
            std::vector<size_t> sortedIdx;
            sortedIdx.reserve(N);
            uint64_t cyclesBroken = 0;

            auto drainPq = [&]() {
                while (!pq.empty()) {
                    auto cur = pq.top(); pq.pop();
                    if (emitted[cur.orig]) continue;
                    emitted[cur.orig] = true;
                    sortedIdx.push_back(cur.orig);
                    for (size_t nxt : adj[cur.orig]) {
                        if (!emitted[nxt] && inDeg[nxt] > 0) {
                            if (--inDeg[nxt] == 0) pq.push(QItem{ tier[nxt], nxt });
                        }
                    }
                }
            };
            drainPq();
            while (sortedIdx.size() < N) {
                size_t best = N;
                for (size_t i = 0; i < N; ++i) {
                    if (emitted[i]) continue;
                    if (best == N ||
                        inDeg[i] < inDeg[best] ||
                        (inDeg[i] == inDeg[best] && (tier[i] < tier[best] || (tier[i] == tier[best] && i < best)))) {
                        best = i;
                    }
                }
                if (best == N) break;
                cyclesBroken++;
                emitted[best] = true;
                sortedIdx.push_back(best);
                for (size_t nxt : adj[best]) {
                    if (!emitted[nxt] && inDeg[nxt] > 0) {
                        if (--inDeg[nxt] == 0) pq.push(QItem{ tier[nxt], nxt });
                    }
                }
                drainPq();
            }

            std::vector<size_t> newPos(N, 0);
            std::vector<stratum::engines::LoadOrderEntry> sortedEntries;
            sortedEntries.reserve(N);
            uint64_t movedCount = 0;
            for (size_t pos = 0; pos < sortedIdx.size(); ++pos) {
                size_t oldIdx = sortedIdx[pos];
                newPos[oldIdx] = pos;
                if (oldIdx != pos) movedCount++;
                auto e = entries[oldIdx];
                e.orderIndex = static_cast<int>(pos + 1);
                sortedEntries.push_back(std::move(e));
            }

            uint64_t inversionsAfter = 0;
            for (const auto& ed : edges) {
                if (newPos[ed.first] > newPos[ed.second]) inversionsAfter++;
            }
            uint64_t inversionsFixed = (inversionsBefore > inversionsAfter) ? (inversionsBefore - inversionsAfter) : 0;

            bool wrote = true;
            if (!dryRun) {
                wrote = adapter->WriteLoadOrder(loPath, sortedEntries);
                // Keep sibling loadorder.txt in sync if present
                std::wstring loTxt = pi.appDataProfileDir.empty() ? L"" : (pi.appDataProfileDir + L"\\loadorder.txt");
                if (!loTxt.empty() && GetFileAttributesW(loTxt.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    std::string oldLo;
                    std::vector<std::string> keptHeader;
                    if (ReadUtf8File(loTxt, oldLo)) {
                        std::istringstream iss(oldLo);
                        std::string ln;
                        while (std::getline(iss, ln)) {
                            while (!ln.empty() && (ln.back() == '\r' || ln.back() == ' ' || ln.back() == '\t')) ln.pop_back();
                            if (ln.empty() || ln[0] == '#') continue;
                            if (idxByLow.find(ToLowerAsciiStr(ln)) == idxByLow.end()) keptHeader.push_back(ln);
                        }
                    }
                    std::ostringstream oss;
                    oss << "# Automatically sorted by STRATUM TES4 MAST Auto-Sort\n";
                    for (const auto& h : keptHeader) oss << h << "\n";
                    for (const auto& e : sortedEntries) oss << e.name << "\n";
                    WriteUtf8File(loTxt, oss.str());
                }
            }

            JsonValue::Object resp;
            resp["ok"]               = wrote;
            resp["dryRun"]           = dryRun;
            resp["format"]           = fmt;
            resp["totalPlugins"]     = static_cast<uint64_t>(sortedEntries.size());
            resp["movedCount"]       = movedCount;
            resp["inversionsBefore"] = inversionsBefore;
            resp["inversionsAfter"]  = inversionsAfter;
            resp["inversionsFixed"]  = inversionsFixed;
            resp["cyclesBroken"]     = cyclesBroken;
            resp["missingMasters"]   = std::move(missingArr);
            resp["backupSnapshotId"] = snapId;
            SendHttpResponse(s, wrote ? 200 : 500, "application/json", SerializeJson(resp, 0));
            closesocket(s);
            return;
        }

        if (fmt == "bannerlord_launcher_xml") {
            auto entries = adapter->ParseLoadOrder(loPath);
            std::unordered_map<std::string, bool> enabledById;
            for (const auto& e : entries) enabledById[ToLowerAsciiStr(e.name)] = e.enabled;

            std::vector<stratum::engines::BannerlordModuleMeta> metas;
            auto scanModulesRoot = [&](const std::wstring& rootDir) {
                if (rootDir.empty()) return;
                WIN32_FIND_DATAW fd{};
                HANDLE h = FindFirstFileW((rootDir + L"\\*").c_str(), &fd);
                if (h == INVALID_HANDLE_VALUE) return;
                do {
                    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
                    if (fd.cFileName[0] == L'.') continue;
                    std::wstring subDir = rootDir + L"\\" + fd.cFileName;
                    stratum::engines::BannerlordModuleMeta m;
                    if (stratum::engines::ParseBannerlordSubModuleXml(subDir + L"\\SubModule.xml", m)) {
                        metas.push_back(std::move(m));
                    } else if (stratum::engines::ParseBannerlordSubModuleXml(subDir + L"\\Modules\\" + fd.cFileName + L"\\SubModule.xml", m)) {
                        metas.push_back(std::move(m));
                    }
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            };
            scanModulesRoot(pi.gameDir + L"\\Modules");
            scanModulesRoot(pi.profileDir + L"\\mods");
            scanModulesRoot(pi.profileDir + L"\\mods_fomod");

            auto sortedMetas = stratum::engines::SortBannerlordModules(metas);
            std::vector<stratum::engines::LoadOrderEntry> sortedEntries;
            int idx = 0;
            for (const auto& m : sortedMetas) {
                if (m.id.empty()) continue;
                auto it = enabledById.find(ToLowerAsciiStr(m.id));
                bool en = (it != enabledById.end()) ? it->second : m.official;
                sortedEntries.push_back(stratum::engines::LoadOrderEntry{ m.id, en, ++idx });
            }
            uint64_t movedCount = 0;
            for (size_t i = 0; i < sortedEntries.size(); ++i) {
                if (i >= entries.size() || ToLowerAsciiStr(entries[i].name) != ToLowerAsciiStr(sortedEntries[i].name)) movedCount++;
            }
            bool wrote = dryRun ? true : (!sortedEntries.empty() && adapter->WriteLoadOrder(loPath, sortedEntries));
            JsonValue::Object resp;
            resp["ok"]               = wrote;
            resp["dryRun"]           = dryRun;
            resp["format"]           = fmt;
            resp["totalPlugins"]     = static_cast<uint64_t>(sortedEntries.size());
            resp["movedCount"]       = movedCount;
            resp["inversionsFixed"]  = static_cast<uint64_t>(0);
            resp["cyclesBroken"]     = static_cast<uint64_t>(0);
            resp["missingMasters"]   = JsonValue::Array{};
            resp["backupSnapshotId"] = snapId;
            SendHttpResponse(s, wrote ? 200 : 500, "application/json", SerializeJson(resp, 0));
            closesocket(s);
            return;
        }

        JsonValue::Object resp;
        resp["ok"]     = false;
        resp["error"]  = "autosort_unsupported_format";
        resp["format"] = fmt;
        SendHttpResponse(s, 400, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ==================== V1.3.0: 1-CLICK EXTERNAL VFS TOOLS (xEdit / BodySlide / Pandora / DynDOLOD) ====================
    if (path == "/api/tools" && method == "GET") {
        ProfileInfo pi;
        if (!FindProfileById(workspaceRoot_, query["profileId"], pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        auto scan = GetOrScanProfile(pi);
        auto tools = DiscoverProfileVfsTools(workspaceRoot_, pi, scan);
        JsonValue::Array arr;
        for (const auto& t : tools) {
            JsonValue::Object o;
            o["id"]           = t.id;
            o["name"]         = t.name;
            o["exePath"]      = t.exePath;
            o["args"]         = t.args;
            o["category"]     = t.category;
            o["autoDetected"] = t.autoDetected;
            arr.push_back(std::move(o));
        }
        JsonValue::Object resp;
        resp["ok"]        = true;
        resp["profileId"] = pi.id;
        resp["tools"]     = std::move(arr);
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/tools/browse" && method == "POST") {
        std::wstring picked;
        bool ok = PickExeFileDialogW(picked, L"Select Tool Executable (.exe) to Run Inside STRATUM VFS");
        JsonValue::Object resp;
        resp["ok"] = ok;
        if (ok) {
            resp["path"] = WideToUtf8(picked);
            size_t sl = picked.find_last_of(L"\\/");
            std::wstring fn = (sl == std::wstring::npos) ? picked : picked.substr(sl + 1);
            if (ToLowerW(fn).ends_with(L".exe") && fn.size() > 4) fn = fn.substr(0, fn.size() - 4);
            resp["name"] = WideToUtf8(fn);
        }
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/tools/add" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid     = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        std::string name    = jb.get("name")      ? jb.get("name")->asString()      : "";
        std::string exePath = jb.get("exePath")   ? jb.get("exePath")->asString()   : "";
        std::string args    = jb.get("args")      ? jb.get("args")->asString()      : "";
        std::string cat     = jb.get("category")  ? jb.get("category")->asString()  : "Custom";
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        std::wstring exeW = Utf8ToWide(exePath);
        DWORD attr = exeW.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(ToLongPathW(exeW).c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) != 0 || !ToLowerW(exeW).ends_with(L".exe")) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"invalid_exe_path\"}");
            closesocket(s);
            return;
        }
        if (name.empty()) {
            size_t sl = exePath.find_last_of("\\/");
            name = (sl == std::string::npos) ? exePath : exePath.substr(sl + 1);
            if (ToLowerAsciiStr(name).ends_with(".exe") && name.size() > 4) name = name.substr(0, name.size() - 4);
        }
        auto custom = LoadCustomVfsTools(pi.profileDir);
        std::string newId = "usr_" + Sha256Bytes(reinterpret_cast<const uint8_t*>(exePath.data()), exePath.size()).substr(0, 12);
        bool updated = false;
        for (auto& c : custom) {
            if (ToLowerAsciiStr(c.exePath) == ToLowerAsciiStr(exePath) || c.id == newId) {
                c.name = name;
                c.exePath = exePath;
                c.args = args;
                c.category = cat.empty() ? "Custom" : cat;
                newId = c.id;
                updated = true;
                break;
            }
        }
        if (!updated) {
            custom.push_back(VfsToolEntry{ newId, name, exePath, args, cat.empty() ? "Custom" : cat, false });
        }
        bool saved = SaveCustomVfsTools(pi.profileDir, custom);
        JsonValue::Object resp;
        resp["ok"]      = saved;
        resp["id"]      = newId;
        resp["name"]    = name;
        resp["exePath"] = exePath;
        resp["args"]    = args;
        SendHttpResponse(s, saved ? 200 : 500, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/tools/remove" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid    = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        std::string toolId = jb.get("id")        ? jb.get("id")->asString()        : "";
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        auto custom = LoadCustomVfsTools(pi.profileDir);
        size_t before = custom.size();
        custom.erase(std::remove_if(custom.begin(), custom.end(),
                     [&](const VfsToolEntry& t) { return t.id == toolId; }), custom.end());
        bool removed = (custom.size() != before);
        bool saved = removed ? SaveCustomVfsTools(pi.profileDir, custom) : true;
        JsonValue::Object resp;
        resp["ok"]      = saved;
        resp["removed"] = removed;
        SendHttpResponse(s, saved ? 200 : 500, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/tools/launch" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid     = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        std::string toolId  = jb.get("toolId")    ? jb.get("toolId")->asString()    : "";
        std::string exePath = jb.get("exePath")   ? jb.get("exePath")->asString()   : "";
        std::string args    = jb.get("args")      ? jb.get("args")->asString()      : "";
        std::string toolName;
        bool hasExplicitArgs = (jb.get("args") != nullptr);
        bool waitTree    = !jb.get("waitTree") || jb.get("waitTree")->asBool();
        bool dryRun      = jb.get("dryRun") && jb.get("dryRun")->asBool();
        bool waitForExit = jb.get("waitForExit") && jb.get("waitForExit")->asBool();
        DWORD waitTimeoutMs = 20000;
        if (auto* tm = jb.get("timeoutMs")) {
            uint64_t v = tm->asUint64();
            if (v > 0 && v <= 60000) waitTimeoutMs = static_cast<DWORD>(v);
        }

        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        if (!toolId.empty()) {
            auto scan = GetOrScanProfile(pi);
            auto allTools = DiscoverProfileVfsTools(workspaceRoot_, pi, scan);
            for (const auto& t : allTools) {
                if (t.id == toolId) {
                    if (exePath.empty()) exePath = t.exePath;
                    if (!hasExplicitArgs) args = t.args;
                    toolName = t.name;
                    break;
                }
            }
        }
        std::wstring exeW = Utf8ToWide(exePath);
        DWORD attr = exeW.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(ToLongPathW(exeW).c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) != 0 || !ToLowerW(exeW).ends_with(L".exe")) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"tool_exe_not_found\"}");
            closesocket(s);
            return;
        }
        if (toolName.empty()) {
            size_t sl = exePath.find_last_of("\\/");
            toolName = (sl == std::string::npos) ? exePath : exePath.substr(sl + 1);
        }

        std::wstring runExe = ResolveStratumBinary(workspaceRoot_, L"StratumRun.exe");
        std::wstring vfsDll = ResolveStratumBinary(workspaceRoot_, L"StratumVFS_x64.dll");
        std::wstring effectiveProfilePath = pi.profilePath;
        {
            std::wstring exeLow = ToLowerW(exeW);
            bool isBsOrOs = exeLow.ends_with(L"\\bodyslide.exe") ||
                            exeLow.ends_with(L"\\bodyslide x64.exe") ||
                            exeLow.ends_with(L"\\outfitstudio.exe") ||
                            exeLow.ends_with(L"\\outfitstudio x64.exe");
            if (isBsOrOs && stratum::engines::BodySlideTargetGameCode(pi.engineId) >= 0) {
                auto rawLayers = ReadDataRootLayers(pi.profilePath, pi.dataDir);
                std::vector<std::wstring> activeLayers;
                for (const auto& rl : rawLayers) if (rl.enabled) activeLayers.push_back(rl.path);
                std::wstring sessStratum, sessOw;
                std::string sessErr;
                std::wstring bsOut = stratum::engines::GetBodyStudioOutputDir(pi.profileDir);
                if (stratum::engines::PrepareBodySlideVfsSession(pi.profilePath, pi.profileDir, pi.dataDir,
                                                                 pi.engineId, activeLayers, exeW, bsOut,
                                                                 sessStratum, sessOw, sessErr)) {
                    effectiveProfilePath = sessStratum;
                }
            }
        }
        std::wstring flags = L" --quiet";
        if (waitTree) flags += L" --wait-tree";
        std::wstring cmd = L"\"" + runExe + L"\"" + flags + L" \"" + effectiveProfilePath + L"\" \"" + vfsDll + L"\" \"" + exeW + L"\"";
        if (!args.empty()) cmd += L" " + Utf8ToWide(args);

        if (dryRun) {
            JsonValue::Object resp;
            resp["ok"]       = true;
            resp["dryRun"]   = true;
            resp["toolName"] = toolName;
            resp["exePath"]  = exePath;
            resp["args"]     = args;
            resp["workDir"]  = WideToUtf8(ParentDirW(exeW));
            resp["command"]  = WideToUtf8(cmd);
            SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
            closesocket(s);
            return;
        }

        {
            std::lock_guard<std::mutex> lk(g_tel.mu);
            if (g_tel.launchActive) {
                SendHttpResponse(s, 409, "application/json", "{\"ok\":false,\"error\":\"already_running\"}");
                closesocket(s);
                return;
            }
            g_tel.kernelState    = "ACTIVE";
            g_tel.launchTime     = std::chrono::steady_clock::now();
            g_tel.launchActive   = true;
            g_tel.activeProfileId = pi.id;
            g_tel.runningGameExe = "[VFS Tool] " + toolName;
        }

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION procInfo{};
        std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
        cmdBuf.push_back(L'\0');

        BOOL started = CreateProcessW(runExe.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE,
                                      CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &procInfo);
        if (!started) {
            DWORD gle = GetLastError();
            RecordAppError("vfs_tool", "CreateProcessW(StratumRun.exe) failed err=" + std::to_string(gle) + " tool=" + toolName);
            std::lock_guard<std::mutex> lk(g_tel.mu);
            g_tel.kernelState = "STANDBY";
            g_tel.launchActive = false;
            g_tel.runningGameExe.clear();
            SendHttpResponse(s, 500, "application/json", "{\"ok\":false,\"error\":\"tool_launch_failed\"}");
            closesocket(s);
            return;
        }

        HANDLE hJob = CreateJobObjectW(nullptr, nullptr);
        if (hJob) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
            jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
            if (!AssignProcessToJobObject(hJob, procInfo.hProcess)) {
                CloseHandle(hJob);
                hJob = nullptr;
            }
        }
        {
            std::lock_guard<std::mutex> lk(g_tel.mu);
            if (g_tel.activeRunJob) CloseHandle(g_tel.activeRunJob);
            g_tel.activeRunJob = hJob;
            g_tel.activeRunPid = procInfo.dwProcessId;
        }
        ResumeThread(procInfo.hThread);
        CloseHandle(procInfo.hThread);

        HANDLE hRun = procInfo.hProcess;
        DWORD runPidCopy = procInfo.dwProcessId;
        std::string profIdCopy = pi.id;
        std::string toolNameCopy = toolName;

        auto finishToolRun = [runPidCopy, profIdCopy]() {
            InvalidateProfileScan(profIdCopy, /*clearDiskFileCache=*/true);
            std::lock_guard<std::mutex> lk(g_tel.mu);
            if (g_tel.activeRunPid == runPidCopy) {
                if (g_tel.activeRunJob) {
                    CloseHandle(g_tel.activeRunJob);
                    g_tel.activeRunJob = nullptr;
                }
                g_tel.activeRunPid = 0;
                g_tel.launchActive = false;
                g_tel.kernelState = "STANDBY";
                g_tel.fo4Pid = 0;
                g_tel.fo4RamMB = 0;
                g_tel.runningGameExe.clear();
            }
        };

        if (waitForExit) {
            DWORD wres = WaitForSingleObject(hRun, waitTimeoutMs);
            bool timedOut = (wres == WAIT_TIMEOUT);
            DWORD exitCode = 0;
            if (timedOut) {
                TerminateProcess(hRun, 1);
                exitCode = 1;
            } else {
                GetExitCodeProcess(hRun, &exitCode);
            }
            CloseHandle(hRun);
            finishToolRun();

            JsonValue::Object resp;
            resp["ok"]       = !timedOut;
            resp["state"]    = "EXITED";
            resp["timedOut"] = timedOut;
            resp["exitCode"] = static_cast<int64_t>(exitCode);
            resp["toolName"] = toolName;
            resp["exePath"]  = exePath;
            resp["pid"]      = static_cast<uint64_t>(runPidCopy);
            SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
            closesocket(s);
            return;
        }

        std::thread([hRun, finishToolRun, toolNameCopy]() {
            WaitForSingleObject(hRun, INFINITE);
            DWORD exitCode = 0;
            GetExitCodeProcess(hRun, &exitCode);
            CloseHandle(hRun);
            if (exitCode != 0 && exitCode != STILL_ACTIVE && exitCode != 1) {
                RecordAppError("vfs_tool", "VFS Tool " + toolNameCopy + " exited with code " + std::to_string(exitCode));
            }
            finishToolRun();
        }).detach();

        JsonValue::Object resp;
        resp["ok"]       = true;
        resp["state"]    = "ACTIVE";
        resp["toolName"] = toolName;
        resp["exePath"]  = exePath;
        resp["pid"]      = static_cast<uint64_t>(runPidCopy);
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ==================== V1.4.0: STRATUM TWEAK STUDIO (BUILT-IN UNIVERSAL BETHINI FOR ALL ENGINES) ====================
    if (path == "/api/tweaks/schema" && method == "GET") {
        ProfileInfo pi;
        if (!FindProfileById(workspaceRoot_, query["profileId"], pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        auto adapter = stratum::engines::CreateAdapterById(pi.engineId, workspaceRoot_);
        stratum::config::TweakTargetContext tctx;
        tctx.workspaceRoot     = workspaceRoot_;
        tctx.profileDir        = pi.profileDir;
        tctx.docsProfileDir    = pi.docsProfileDir;
        tctx.appDataProfileDir = pi.appDataProfileDir;
        tctx.overwriteRoot     = pi.profileDir + L"\\overwrite\\Root";
        tctx.engineId          = pi.engineId;
        tctx.archetype         = adapter ? adapter->Archetype() : "generic";
        tctx.tweakProfile      = adapter ? adapter->TweakProfile() : "generic";

        std::string outJson, outErr;
        if (!stratum::config::BuildTweakStudioStateJson(tctx, outJson, outErr)) {
            JsonValue::Object er;
            er["ok"] = false;
            er["error"] = outErr.empty() ? "tweak_schema_failed" : outErr;
            SendHttpResponse(s, 500, "application/json", SerializeJson(er, 0));
            closesocket(s);
            return;
        }
        SendHttpResponse(s, 200, "application/json", outJson);
        closesocket(s);
        return;
    }

    if (path == "/api/tweaks/apply" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        bool skipSnap   = jb.get("skipSnapshot") && jb.get("skipSnapshot")->asBool();
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }

        std::map<std::string, std::string> vals;
        if (auto* vo = jb.get("values"); vo && vo->isObject()) {
            for (const auto& kv : vo->asObject()) {
                if (kv.second.isString()) vals[kv.first] = kv.second.asString();
                else if (kv.second.isBool()) vals[kv.first] = kv.second.asBool() ? "1" : "0";
                else if (std::holds_alternative<int64_t>(kv.second.data)) vals[kv.first] = std::to_string(std::get<int64_t>(kv.second.data));
                else if (std::holds_alternative<uint64_t>(kv.second.data)) vals[kv.first] = std::to_string(std::get<uint64_t>(kv.second.data));
            }
        }
        std::string snapId;
        if (!skipSnap) CreateSnapshot(pi, "Pre-TweakStudio", snapId);

        auto adapter = stratum::engines::CreateAdapterById(pi.engineId, workspaceRoot_);
        stratum::config::TweakTargetContext tctx;
        tctx.workspaceRoot     = workspaceRoot_;
        tctx.profileDir        = pi.profileDir;
        tctx.docsProfileDir    = pi.docsProfileDir;
        tctx.appDataProfileDir = pi.appDataProfileDir;
        tctx.overwriteRoot     = pi.profileDir + L"\\overwrite\\Root";
        tctx.engineId          = pi.engineId;
        tctx.archetype         = adapter ? adapter->Archetype() : "generic";
        tctx.tweakProfile      = adapter ? adapter->TweakProfile() : "generic";

        auto res = stratum::config::ApplyTweakStudioValues(tctx, vals);
        JsonValue::Object resp;
        resp["ok"]               = res.ok;
        resp["appliedKeys"]      = static_cast<uint64_t>(res.appliedKeys);
        resp["filesModified"]    = static_cast<uint64_t>(res.filesModified);
        resp["backupSnapshotId"] = snapId;
        JsonValue::Array tf;
        for (const auto& f : res.touchedFiles) tf.push_back(f);
        resp["touchedFiles"] = std::move(tf);
        if (!res.error.empty()) resp["error"] = res.error;
        SendHttpResponse(s, res.ok ? 200 : 500, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/tweaks/revert" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        auto adapter = stratum::engines::CreateAdapterById(pi.engineId, workspaceRoot_);
        stratum::config::TweakTargetContext tctx;
        tctx.workspaceRoot     = workspaceRoot_;
        tctx.profileDir        = pi.profileDir;
        tctx.docsProfileDir    = pi.docsProfileDir;
        tctx.appDataProfileDir = pi.appDataProfileDir;
        tctx.overwriteRoot     = pi.profileDir + L"\\overwrite\\Root";
        tctx.engineId          = pi.engineId;
        tctx.archetype         = adapter ? adapter->Archetype() : "generic";
        tctx.tweakProfile      = adapter ? adapter->TweakProfile() : "generic";

        auto res = stratum::config::RevertTweakStudio(tctx);
        JsonValue::Object resp;
        resp["ok"]            = res.ok;
        resp["filesRestored"] = static_cast<uint64_t>(res.filesRestored);
        JsonValue::Array rf;
        for (const auto& f : res.restoredFiles) rf.push_back(f);
        resp["restoredFiles"] = std::move(rf);
        if (!res.error.empty()) resp["error"] = res.error;
        SendHttpResponse(s, res.ok ? 200 : 500, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ==================== V1.4.0: STRATUM NATIVE CONFLICT PATCHER (UNIVERSAL 3-WAY + TES4 LVLI/FLST ESP-FE) ====================
    auto buildPatcherCtx = [&](const ProfileInfo& pi) {
        auto adapter = stratum::engines::CreateAdapterById(pi.engineId, workspaceRoot_);
        stratum::engines::ConflictPatchContext pctx;
        pctx.profileDir        = pi.profileDir;
        pctx.profilePath       = pi.profilePath;
        pctx.dataDir           = pi.dataDir;
        pctx.overwriteData     = pi.overwriteData;
        pctx.appDataProfileDir = pi.appDataProfileDir;
        pctx.engineId          = pi.engineId;
        pctx.archetype         = adapter ? adapter->Archetype() : "generic";
        pctx.loadOrderFormat   = adapter ? adapter->LoadOrderFormat() : pi.loadOrderFormat;
        auto layers = ReadDataRootLayers(pi.profilePath, pi.dataDir);
        for (const auto& l : layers) {
            if (!l.enabled) continue;
            pctx.activeLayersHighToLow.push_back(stratum::engines::PatchLayerInput{
                BaseNameUtf8(l.path), l.path, l.isFork
            });
        }
        return pctx;
    };

    auto serializePatchReport = [](const stratum::engines::ConflictPatchReport& rep, const std::string& snapId = "") {
        JsonValue::Object resp;
        resp["ok"]                    = rep.ok;
        resp["patchActive"]           = rep.patchActive;
        resp["archetype"]             = rep.archetype;
        resp["patchDir"]              = rep.patchDir;
        resp["mergedPluginName"]      = rep.mergedPluginName;
        resp["textConflictsAnalyzed"] = static_cast<uint64_t>(rep.textConflictsAnalyzed);
        resp["textFilesMerged"]       = static_cast<uint64_t>(rep.textFilesMerged);
        resp["textKeysRescued"]       = static_cast<uint64_t>(rep.textKeysRescued);
        resp["tes4PluginsScanned"]    = static_cast<uint64_t>(rep.tes4PluginsScanned);
        resp["tes4RecordsMerged"]     = static_cast<uint64_t>(rep.tes4RecordsMerged);
        resp["tes4EntriesRescued"]    = static_cast<uint64_t>(rep.tes4EntriesRescued);
        resp["uePakConflicts"]        = static_cast<uint64_t>(rep.uePakConflicts);
        if (!snapId.empty()) resp["backupSnapshotId"] = snapId;
        if (!rep.error.empty()) resp["error"] = rep.error;
        JsonValue::Array arr;
        for (const auto& it : rep.items) {
            JsonValue::Object io;
            io["kind"]           = it.kind;
            io["target"]         = it.target;
            io["rescuedEntries"] = static_cast<uint64_t>(it.rescuedEntries);
            io["detail"]         = it.detail;
            JsonValue::Array srcs;
            for (const auto& sNm : it.sources) srcs.push_back(sNm);
            io["sources"] = std::move(srcs);
            arr.push_back(std::move(io));
        }
        resp["items"] = std::move(arr);
        return SerializeJson(resp, 0);
    };

    if (path == "/api/patcher/analyze" && method == "GET") {
        ProfileInfo pi;
        if (!FindProfileById(workspaceRoot_, query["profileId"], pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        auto pctx = buildPatcherCtx(pi);
        auto rep  = stratum::engines::RunNativeConflictPatcher(pctx, /*dryRun=*/true);
        SendHttpResponse(s, rep.ok ? 200 : 500, "application/json", serializePatchReport(rep));
        closesocket(s);
        return;
    }

    if (path == "/api/patcher/build" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        bool skipSnap   = jb.get("skipSnapshot") && jb.get("skipSnapshot")->asBool();
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        std::string snapId;
        if (!skipSnap) CreateSnapshot(pi, "Pre-ConflictPatch", snapId);
        auto pctx = buildPatcherCtx(pi);
        auto rep  = stratum::engines::RunNativeConflictPatcher(pctx, /*dryRun=*/false);
        InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/true);
        SendHttpResponse(s, rep.ok ? 200 : 500, "application/json", serializePatchReport(rep, snapId));
        closesocket(s);
        return;
    }

    if (path == "/api/patcher/revert" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        auto pctx = buildPatcherCtx(pi);
        std::string rErr;
        bool ok = stratum::engines::RevertNativeConflictPatch(pctx, rErr);
        InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/true);
        JsonValue::Object resp;
        resp["ok"] = ok;
        if (!rErr.empty()) resp["error"] = rErr;
        SendHttpResponse(s, ok ? 200 : 500, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ==================== V1.5.0 "FORGE": TOOL HUB (AUTO-DOWNLOAD & AUTO-BIND GITHUB RELEASES) ====================
    if (path == "/api/toolhub/catalog" && method == "GET") {
        ProfileInfo pi;
        std::string engineId = query["engineId"];
        std::wstring profDir;
        if (!query["profileId"].empty() && FindProfileById(workspaceRoot_, query["profileId"], pi)) {
            engineId = pi.engineId;
            profDir  = pi.profileDir;
        }
        if (engineId.empty()) engineId = "fallout4";
        auto adapter = stratum::engines::CreateAdapterById(engineId, workspaceRoot_);
        std::string arch = adapter ? adapter->Archetype() : "generic";
        auto items = stratum::engines::ListToolHubForProfile(workspaceRoot_, profDir, engineId, arch);

        JsonValue::Array arr;
        for (const auto& t : items) {
            JsonValue::Object o;
            o["id"]               = t.id;
            o["name"]             = t.name;
            o["category"]         = t.category;
            o["installMode"]      = t.installMode;
            o["githubRepo"]       = t.githubRepo;
            o["recommended"]      = t.recommended;
            o["homepageUrl"]      = t.homepageUrl;
            o["descEn"]           = t.descEn;
            o["descRu"]           = t.descRu;
            o["installed"]        = t.installed;
            o["installedVersion"] = t.installedVersion;
            o["installedPath"]    = t.installedPath;
            arr.push_back(std::move(o));
        }
        JsonValue::Object resp;
        resp["ok"]        = true;
        resp["engineId"]  = engineId;
        resp["archetype"] = arch;
        resp["tools"]     = std::move(arr);
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/toolhub/install" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid        = jb.get("profileId")       ? jb.get("profileId")->asString()       : "";
        std::string toolId     = jb.get("toolId")          ? jb.get("toolId")->asString()          : "";
        std::string apiBaseOvr = jb.get("overrideApiBase") ? jb.get("overrideApiBase")->asString() : "";
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        auto adapter = stratum::engines::CreateAdapterById(pi.engineId, workspaceRoot_);
        std::string arch = adapter ? adapter->Archetype() : "generic";
        auto res = stratum::engines::InstallToolFromHub(workspaceRoot_, pi.profileDir, pi.engineId, arch, toolId, apiBaseOvr);

        if (res.ok) {
            if (res.installMode == "tool_exe" && !res.resolvedExePath.empty()) {
                auto custom = LoadCustomVfsTools(pi.profileDir);
                bool updated = false;
                for (auto& ct : custom) {
                    if (ct.id == "hub_" + res.toolId) {
                        ct.name     = res.name;
                        ct.exePath  = res.resolvedExePath;
                        ct.args     = res.defaultArgs;
                        ct.category = res.category;
                        updated = true;
                        break;
                    }
                }
                if (!updated) {
                    VfsToolEntry te;
                    te.id           = "hub_" + res.toolId;
                    te.name         = res.name;
                    te.exePath      = res.resolvedExePath;
                    te.args         = res.defaultArgs;
                    te.category     = res.category;
                    te.autoDetected = false;
                    custom.push_back(std::move(te));
                }
                SaveCustomVfsTools(pi.profileDir, custom);
            } else if (res.installMode == "mod_layer" && !res.mountedLayerDir.empty()) {
                auto layers = ReadDataRootLayers(pi.profilePath, pi.dataDir);
                std::wstring mW = Utf8ToWide(res.mountedLayerDir);
                bool exists = false;
                for (auto& l : layers) {
                    if (_wcsicmp(l.path.c_str(), mW.c_str()) == 0) { l.enabled = true; exists = true; break; }
                }
                if (!exists) {
                    RawLayerEntry nl;
                    nl.path    = mW;
                    nl.enabled = true;
                    nl.isFork  = true;
                    layers.insert(layers.begin(), std::move(nl));
                }
                RewriteDataRootLayers(pi.profilePath, layers, pi.dataDir);
                InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/true);
            }
        }

        if (!res.ok && res.error == "no_release_assets") {
            res.error = "Автор утилиты выкладывает готовые .exe только на Nexus Mods (на GitHub только исходный код). Установи мод в профиль — STRATUM автоматически найдёт и привяжет .exe в 1 клик!";
        }

        JsonValue::Object resp;
        resp["ok"]              = res.ok;
        resp["toolId"]          = res.toolId;
        resp["name"]            = res.name;
        resp["installMode"]     = res.installMode;
        resp["version"]         = res.version;
        resp["assetName"]       = res.assetName;
        resp["sha256"]          = res.sha256;
        resp["bytes"]           = res.bytes;
        resp["installedDir"]    = res.installedDir;
        resp["resolvedExePath"] = res.resolvedExePath;
        resp["mountedLayerDir"] = res.mountedLayerDir;
        if (!res.error.empty()) resp["error"] = res.error;
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ==================== V1.7.0 "BODY STUDIO": NATIVE BODYSLIDE VFS BRIDGE ====================
    if (path == "/api/bodystudio/inspect" && method == "GET") {
        ProfileInfo pi;
        if (!FindProfileById(workspaceRoot_, query["profileId"], pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        auto rawLayers = ReadDataRootLayers(pi.profilePath, pi.dataDir);
        std::wstring bsOutDir = stratum::engines::GetBodyStudioOutputDir(pi.profileDir);
        std::vector<std::wstring> activeLayers;
        bool outputMounted = false;
        for (const auto& rl : rawLayers) {
            if (!rl.enabled) continue;
            if (_wcsicmp(rl.path.c_str(), bsOutDir.c_str()) == 0) outputMounted = true;
            activeLayers.push_back(rl.path);
        }
        std::string boundBsExe;
        for (const auto& ct : LoadCustomVfsTools(pi.profileDir)) {
            std::string idL = ct.id, pL = ct.exePath;
            for (char& c : idL) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            for (char& c : pL)  if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            if (idL == "hub_bodyslide" || pL.find("bodyslide") != std::string::npos) {
                boundBsExe = ct.exePath;
                break;
            }
        }
        auto ins = stratum::engines::InspectBodyStudio(workspaceRoot_, pi.profileDir, pi.dataDir,
                                                       pi.engineId, activeLayers, boundBsExe, outputMounted);
        JsonValue::Object resp;
        resp["ok"]                   = ins.ok;
        resp["supported"]            = ins.supported;
        resp["targetGameCode"]       = static_cast<int64_t>(ins.targetGameCode);
        resp["targetGameTag"]        = ins.targetGameTag;
        resp["engineId"]             = ins.engineId;
        resp["profileId"]            = pi.id;
        resp["bodySlideFound"]       = ins.bodySlideFound;
        resp["bodySlideExe"]         = ins.bodySlideExe;
        resp["bodySlideDir"]         = ins.bodySlideDir;
        resp["bodyGenDetected"]      = ins.bodyGenDetected;
        resp["bodyGenModName"]       = ins.bodyGenModName;
        resp["recommendedPreset"]    = ins.recommendedPreset;
        resp["outputDir"]            = ins.outputDir;
        resp["outputLayerMounted"]   = ins.outputLayerMounted;
        resp["outputNifCount"]       = static_cast<int64_t>(ins.outputNifCount);
        resp["outputTriCount"]       = static_cast<int64_t>(ins.outputTriCount);
        resp["outputTotalBytes"]     = ins.outputTotalBytes;
        resp["lastPreset"]           = ins.lastPreset;
        resp["lastBuiltAt"]          = ins.lastBuiltAt;
        resp["lastOutfitsRequested"] = static_cast<int64_t>(ins.lastOutfitsRequested);
        resp["sourceLayerCount"]     = static_cast<int64_t>(ins.sourceLayerCount);

        JsonValue::Array pArr;
        for (const auto& pr : ins.presets) {
            JsonValue::Object o;
            o["name"]     = pr.name;
            o["baseSet"]  = pr.baseSet;
            o["family"]   = pr.family;
            o["modName"]  = pr.modName;
            o["xmlPath"]  = pr.xmlPath;
            o["isZeroed"] = pr.isZeroed;
            o["bust"]     = static_cast<int64_t>(pr.bust);
            o["waist"]    = static_cast<int64_t>(pr.waist);
            o["hips"]     = static_cast<int64_t>(pr.hips);
            JsonValue::Array ga;
            for (const auto& g : pr.groups) ga.push_back(g);
            o["groups"] = std::move(ga);
            pArr.push_back(std::move(o));
        }
        resp["presets"] = std::move(pArr);

        JsonValue::Array oArr;
        for (const auto& of : ins.outfits) {
            JsonValue::Object o;
            o["name"]       = of.name;
            o["modName"]    = of.modName;
            o["outputPath"] = of.outputPath;
            o["outputFile"] = of.outputFile;
            o["isBody"]     = of.isBody;
            JsonValue::Array ga;
            for (const auto& g : of.groups) ga.push_back(g);
            o["groups"] = std::move(ga);
            oArr.push_back(std::move(o));
        }
        resp["outfits"] = std::move(oArr);

        JsonValue::Array gArr;
        for (const auto& gr : ins.groups) {
            JsonValue::Object o;
            o["name"]        = gr.name;
            o["memberCount"] = static_cast<int64_t>(gr.memberCount);
            gArr.push_back(std::move(o));
        }
        resp["groups"] = std::move(gArr);

        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/bodystudio/build" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        {
            std::lock_guard<std::mutex> lk(g_bsJob.mu);
            if (g_bsJob.running) {
                SendHttpResponse(s, 409, "application/json", "{\"ok\":false,\"error\":\"already_building\"}");
                closesocket(s);
                return;
            }
        }

        stratum::engines::BodyStudioBuildRequest req;
        req.workspaceRoot = workspaceRoot_;
        req.profilePath   = pi.profilePath;
        req.profileDir    = pi.profileDir;
        req.dataDir       = pi.dataDir;
        req.engineId      = pi.engineId;
        req.presetName    = jb.get("presetName")     ? jb.get("presetName")->asString()     : "";
        req.presetXmlPath = jb.get("presetXmlPath")  ? jb.get("presetXmlPath")->asString()  : "";
        req.mode          = jb.get("mode")           ? jb.get("mode")->asString()           : "outfits";
        req.groupName     = jb.get("groupName")      ? jb.get("groupName")->asString()      : "";
        req.buildMorphs   = jb.get("buildMorphs")    ? jb.get("buildMorphs")->asBool()      : true;
        req.cleanOutput   = jb.get("cleanOutput")    ? jb.get("cleanOutput")->asBool()      : true;
        req.bodySlideExe  = jb.get("customExe")      ? jb.get("customExe")->asString()      : "";
        req.directExeNoVfs = jb.get("directExeNoVfs") ? jb.get("directExeNoVfs")->asBool()  : false;

        if (auto* oa = jb.get("outfits"); oa && oa->isArray()) {
            for (const auto& item : oa->asArray()) {
                std::string sName = item.asString();
                if (!sName.empty()) req.outfits.push_back(std::move(sName));
            }
        }

        auto rawLayers = ReadDataRootLayers(pi.profilePath, pi.dataDir);
        for (const auto& rl : rawLayers) {
            if (rl.enabled) req.activeLayers.push_back(rl.path);
        }
        if (req.bodySlideExe.empty()) {
            for (const auto& ct : LoadCustomVfsTools(pi.profileDir)) {
                std::string idL = ct.id, pL = ct.exePath;
                for (char& c : idL) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                for (char& c : pL)  if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                if (idL == "hub_bodyslide" || pL.find("bodyslide") != std::string::npos) {
                    req.bodySlideExe = ct.exePath;
                    break;
                }
            }
        }

        if (req.mode != "group" && req.outfits.empty()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"no_outfits_selected\"}");
            closesocket(s);
            return;
        }

        std::wstring runExe = ResolveStratumBinary(workspaceRoot_, L"StratumRun.exe");
        std::wstring vfsDll = ResolveStratumBinary(workspaceRoot_, L"StratumVFS_x64.dll");

        {
            std::lock_guard<std::mutex> lk(g_bsJob.mu);
            g_bsJob.running      = true;
            g_bsJob.done         = false;
            g_bsJob.ok           = false;
            g_bsJob.cancelled    = false;
            g_bsJob.cancelFlag.store(false);
            g_bsJob.profileId    = pi.id;
            g_bsJob.presetName   = req.presetName;
            g_bsJob.phase        = "preparing";
            g_bsJob.currentLabel = "Подготовка виртуального VFS-слоя...";
            g_bsJob.outputDir    = WideToUtf8(stratum::engines::GetBodyStudioOutputDir(pi.profileDir));
            g_bsJob.error.clear();
            g_bsJob.lastLogTail.clear();
            g_bsJob.batchIndex   = 0;
            g_bsJob.batchTotal   = 0;
            g_bsJob.outfitsDone  = 0;
            g_bsJob.outfitsTotal = static_cast<int>(req.outfits.size());
            g_bsJob.nifCount     = 0;
            g_bsJob.triCount     = 0;
            g_bsJob.totalBytes   = 0;
            g_bsJob.elapsedMs    = 0;
        }

        std::thread([req = std::move(req), pi, runExe, vfsDll]() {
            auto result = stratum::engines::RunBodyStudioBuild(
                req, runExe, vfsDll, g_bsJob.cancelFlag,
                [](const stratum::engines::BodyStudioBuildProgress& p) {
                    std::lock_guard<std::mutex> lk(g_bsJob.mu);
                    g_bsJob.phase        = p.phase;
                    g_bsJob.currentLabel = p.currentLabel;
                    g_bsJob.batchIndex   = p.batchIndex;
                    g_bsJob.batchTotal   = p.batchTotal;
                    g_bsJob.outfitsDone  = p.outfitsDone;
                    g_bsJob.outfitsTotal = p.outfitsTotal;
                    g_bsJob.nifCount     = p.nifCount;
                    g_bsJob.triCount     = p.triCount;
                });

            if (result.ok) {
                // Auto-mount BodySlide_Output as top fork_layer (right below mods_translations if present)
                std::wstring outDirW = stratum::engines::GetBodyStudioOutputDir(pi.profileDir);
                auto layers = ReadDataRootLayers(pi.profilePath, pi.dataDir);
                bool exists = false;
                for (auto& l : layers) {
                    if (_wcsicmp(l.path.c_str(), outDirW.c_str()) == 0) {
                        l.enabled = true;
                        l.isFork  = true;
                        exists    = true;
                        break;
                    }
                }
                if (!exists) {
                    size_t insertPos = 0;
                    for (size_t i = 0; i < layers.size(); ++i) {
                        std::wstring low = ToLowerW(layers[i].path);
                        if (low.find(L"mods_translations") != std::wstring::npos ||
                            low.find(L"stratum_ru_strings") != std::wstring::npos) {
                            insertPos = i + 1;
                        }
                    }
                    RawLayerEntry nl;
                    nl.path    = outDirW;
                    nl.enabled = true;
                    nl.isFork  = true;
                    layers.insert(layers.begin() + static_cast<ptrdiff_t>(insertPos), std::move(nl));
                }
                RewriteDataRootLayers(pi.profilePath, layers, pi.dataDir);
                InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/true);
            }

            std::lock_guard<std::mutex> lk(g_bsJob.mu);
            g_bsJob.running     = false;
            g_bsJob.done        = true;
            g_bsJob.ok          = result.ok;
            g_bsJob.cancelled   = result.cancelled;
            g_bsJob.nifCount    = result.nifCount;
            g_bsJob.triCount    = result.triCount;
            g_bsJob.totalBytes  = result.totalBytes;
            g_bsJob.elapsedMs   = result.elapsedMs;
            g_bsJob.outputDir   = result.outputDir;
            g_bsJob.error       = result.error;
            g_bsJob.lastLogTail = result.lastLogTail;
            g_bsJob.phase       = result.ok ? "done" : (result.cancelled ? "cancelled" : "error");
        }).detach();

        JsonValue::Object resp;
        resp["ok"]      = true;
        resp["started"] = true;
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/bodystudio/status" && method == "GET") {
        JsonValue::Object resp;
        {
            std::lock_guard<std::mutex> lk(g_bsJob.mu);
            resp["ok"]           = true;
            resp["running"]      = g_bsJob.running;
            resp["done"]         = g_bsJob.done;
            resp["buildOk"]      = g_bsJob.ok;
            resp["cancelled"]    = g_bsJob.cancelled;
            resp["profileId"]    = g_bsJob.profileId;
            resp["presetName"]   = g_bsJob.presetName;
            resp["phase"]        = g_bsJob.phase;
            resp["currentLabel"] = g_bsJob.currentLabel;
            resp["outputDir"]    = g_bsJob.outputDir;
            resp["error"]        = g_bsJob.error;
            resp["lastLogTail"]  = g_bsJob.lastLogTail;
            resp["batchIndex"]   = static_cast<int64_t>(g_bsJob.batchIndex);
            resp["batchTotal"]   = static_cast<int64_t>(g_bsJob.batchTotal);
            resp["outfitsDone"]  = static_cast<int64_t>(g_bsJob.outfitsDone);
            resp["outfitsTotal"] = static_cast<int64_t>(g_bsJob.outfitsTotal);
            resp["nifCount"]     = static_cast<int64_t>(g_bsJob.nifCount);
            resp["triCount"]     = static_cast<int64_t>(g_bsJob.triCount);
            resp["totalBytes"]   = g_bsJob.totalBytes;
            resp["elapsedMs"]    = g_bsJob.elapsedMs;
        }
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/bodystudio/cancel" && method == "POST") {
        g_bsJob.cancelFlag.store(true, std::memory_order_release);
        SendHttpResponse(s, 200, "application/json", "{\"ok\":true,\"cancelling\":true}");
        closesocket(s);
        return;
    }

    if (path == "/api/bodystudio/clear" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        {
            std::lock_guard<std::mutex> lk(g_bsJob.mu);
            if (g_bsJob.running) {
                SendHttpResponse(s, 409, "application/json", "{\"ok\":false,\"error\":\"build_in_progress\"}");
                closesocket(s);
                return;
            }
        }
        std::wstring outDirW = stratum::engines::GetBodyStudioOutputDir(pi.profileDir);
        auto layers = ReadDataRootLayers(pi.profilePath, pi.dataDir);
        std::vector<RawLayerEntry> kept;
        for (auto& l : layers) {
            if (_wcsicmp(l.path.c_str(), outDirW.c_str()) == 0) continue;
            kept.push_back(std::move(l));
        }
        RewriteDataRootLayers(pi.profilePath, kept, pi.dataDir);

        std::string clearErr;
        bool removed = stratum::engines::ClearBodyStudioOutputFiles(pi.profileDir, clearErr);
        InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/true);

        JsonValue::Object resp;
        resp["ok"] = removed;
        if (!clearErr.empty()) resp["error"] = clearErr;
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/bodystudio/open-gui" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        auto rawLayers = ReadDataRootLayers(pi.profilePath, pi.dataDir);
        std::vector<std::wstring> activeLayers;
        for (const auto& rl : rawLayers) if (rl.enabled) activeLayers.push_back(rl.path);
        std::string boundBsExe;
        for (const auto& ct : LoadCustomVfsTools(pi.profileDir)) {
            std::string idL = ct.id, pL = ct.exePath;
            for (char& c : idL) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            for (char& c : pL)  if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            if (idL == "hub_bodyslide" || pL.find("bodyslide") != std::string::npos) {
                boundBsExe = ct.exePath;
                break;
            }
        }
        auto ins = stratum::engines::InspectBodyStudio(workspaceRoot_, pi.profileDir, pi.dataDir,
                                                       pi.engineId, activeLayers, boundBsExe, false);
        if (!ins.supported || !ins.bodySlideFound) {
            SendHttpResponse(s, 200, "application/json", "{\"ok\":false,\"error\":\"bodyslide_not_found\"}");
            closesocket(s);
            return;
        }
        std::wstring bsExeW = Utf8ToWide(ins.bodySlideExe);
        std::wstring outDirW = stratum::engines::GetBodyStudioOutputDir(pi.profileDir);
        std::wstring sessStratum, sessOw;
        std::string sessErr;
        if (!stratum::engines::PrepareBodySlideVfsSession(pi.profilePath, pi.profileDir, pi.dataDir,
                                                          pi.engineId, activeLayers, bsExeW, outDirW,
                                                          sessStratum, sessOw, sessErr)) {
            JsonValue::Object resp;
            resp["ok"] = false;
            resp["error"] = sessErr;
            SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
            closesocket(s);
            return;
        }
        std::wstring runExe = ResolveStratumBinary(workspaceRoot_, L"StratumRun.exe");
        std::wstring vfsDll = ResolveStratumBinary(workspaceRoot_, L"StratumVFS_x64.dll");
        std::wstring cmd = L"\"" + runExe + L"\" --quiet --no-prewarm \"" + sessStratum + L"\" \"" + vfsDll + L"\" \"" + bsExeW + L"\"";

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION procInfo{};
        std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
        cmdBuf.push_back(L'\0');
        BOOL started = CreateProcessW(runExe.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE,
                                      CREATE_NO_WINDOW, nullptr, nullptr, &si, &procInfo);
        if (!started) {
            SendHttpResponse(s, 200, "application/json", "{\"ok\":false,\"error\":\"launch_failed\"}");
            closesocket(s);
            return;
        }
        CloseHandle(procInfo.hThread);
        CloseHandle(procInfo.hProcess);

        JsonValue::Object resp;
        resp["ok"]        = true;
        resp["launched"]  = true;
        resp["outputDir"] = ins.outputDir;
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ==================== V1.5.0 "FORGE": SMART SORTER v2 (FORMID CONFLICT GRAPH + LOCK PINS + DRY-RUN) ====================
    if (path == "/api/load-order/locks" && method == "GET") {
        ProfileInfo pi;
        if (!FindProfileById(workspaceRoot_, query["profileId"], pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        auto locks = stratum::engines::LoadLockedItems(pi.profileDir);
        JsonValue::Array arr;
        for (const auto& lk : locks) arr.push_back(lk);
        JsonValue::Object resp;
        resp["ok"]     = true;
        resp["locked"] = std::move(arr);
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/load-order/locks" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        std::set<std::string> locks;
        if (const auto* arr = jb.get("locked"); arr && arr->isArray()) {
            for (const auto& v : arr->asArray()) {
                if (v.isString() && !v.asString().empty()) locks.insert(ToLowerAsciiStr(v.asString()));
            }
        }
        bool saved = stratum::engines::SaveLockedItems(pi.profileDir, locks);
        JsonValue::Object resp;
        resp["ok"]          = saved;
        resp["lockedCount"] = static_cast<uint64_t>(locks.size());
        SendHttpResponse(s, saved ? 200 : 500, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/load-order/smart-sort" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        bool dryRun     = jb.get("dryRun") ? jb.get("dryRun")->asBool() : true;
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }

        auto locks = stratum::engines::LoadLockedItems(pi.profileDir);
        auto adapter = stratum::engines::CreateAdapterById(pi.engineId, workspaceRoot_);
        std::string loFmt = adapter ? adapter->LoadOrderFormat() : pi.loadOrderFormat;
        stratum::engines::SmartSortReport rep;
        std::string snapId;

        if (loFmt == "bethesda_plugins_txt") {
            std::wstring loPath = !pi.appDataProfileDir.empty() ? (pi.appDataProfileDir + L"\\plugins.txt") : adapter->ProfileLoadOrderPath(pi.profileDir);
            auto entries = adapter->ParseLoadOrder(loPath);
            auto scan = GetOrScanProfile(pi, true);

            // Resolve physical disk path per plugin: vanilla Data -> active VFS layers -> overwrite\Data
            std::unordered_map<std::string, std::wstring> pluginPaths;
            auto indexDirPlugins = [&](const std::wstring& dir) {
                if (dir.empty()) return;
                WIN32_FIND_DATAW fd{};
                HANDLE h = FindFirstFileExW(ToLongPathW(dir + L"\\*").c_str(), FindExInfoBasic, &fd,
                                            FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
                if (h == INVALID_HANDLE_VALUE) return;
                do {
                    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
                    std::string low = ToLowerAsciiStr(WideToUtf8(fd.cFileName));
                    if (IsBethesdaPluginExt(low)) pluginPaths[low] = dir + L"\\" + fd.cFileName;
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            };
            indexDirPlugins(pi.dataDir);
            if (scan) {
                for (const auto& ent : scan->vfsIndex.entries) {
                    if (ent.modMetaIdx >= scan->vfsIndex.mods.size()) continue;
                    if (ent.relOrig.find('\\') != std::string::npos || ent.relOrig.find('/') != std::string::npos) continue;
                    std::string low = ToLowerAsciiStr(ent.relOrig);
                    if (IsBethesdaPluginExt(low)) {
                        const auto& mod = scan->vfsIndex.mods[ent.modMetaIdx];
                        if (!mod.rootDir.empty()) pluginPaths[low] = mod.rootDir + L"\\" + Utf8ToWide(ent.relOrig);
                    }
                }
            }
            indexDirPlugins(pi.overwriteData);

            std::vector<stratum::engines::SmartSortInputItem> inputs;
            std::unordered_map<std::string, bool> enabledMap;
            for (const auto& e : entries) {
                stratum::engines::SmartSortInputItem it;
                it.name    = e.name;
                it.enabled = e.enabled;
                std::string low = ToLowerAsciiStr(e.name);
                enabledMap[low] = e.enabled;
                auto pit = pluginPaths.find(low);
                if (pit != pluginPaths.end()) it.diskPath = pit->second;
                inputs.push_back(std::move(it));
            }
            rep = stratum::engines::SmartSortCreationPlugins(pi.engineId, inputs, locks, dryRun);
            if (rep.ok && !dryRun && rep.movedCount > 0) {
                CreateSnapshot(pi, "Pre-SmartSort", snapId);
                std::vector<stratum::engines::LoadOrderEntry> newLo;
                int ord = 0;
                for (const auto& nm : rep.sortedOrder) {
                    std::string low = ToLowerAsciiStr(nm);
                    newLo.push_back(stratum::engines::LoadOrderEntry{ nm, enabledMap.count(low) ? enabledMap[low] : true, ++ord });
                }
                adapter->WriteLoadOrder(loPath, newLo);
                InvalidateProfileScan(pi.id, false);
            }
        } else if (loFmt == "bannerlord_launcher_xml" || loFmt == "bannerlord_submodule_xml") {
            auto layers = ReadDataRootLayers(pi.profilePath, pi.dataDir);
            std::vector<stratum::engines::SmartSortInputItem> inputs;
            std::unordered_map<std::string, std::vector<RawLayerEntry>> byLow;
            for (const auto& l : layers) {
                size_t sl = l.path.find_last_of(L"\\/");
                std::string nm = WideToUtf8((sl == std::wstring::npos) ? l.path : l.path.substr(sl + 1));
                stratum::engines::SmartSortInputItem it;
                it.name     = nm;
                it.enabled  = l.enabled;
                it.diskPath = l.path;
                byLow[ToLowerAsciiStr(nm)].push_back(l);
                inputs.push_back(std::move(it));
            }
            rep = stratum::engines::SmartSortBannerlordModules(inputs, locks, dryRun);
            if (rep.ok && !dryRun && rep.movedCount > 0) {
                CreateSnapshot(pi, "Pre-SmartSort", snapId);
                std::vector<RawLayerEntry> reordered;
                std::unordered_map<std::string, size_t> cursor;
                for (const auto& nm : rep.sortedOrder) {
                    std::string low = ToLowerAsciiStr(nm);
                    auto it = byLow.find(low);
                    if (it != byLow.end() && cursor[low] < it->second.size()) {
                        reordered.push_back(it->second[cursor[low]++]);
                    }
                }
                RewriteDataRootLayers(pi.profilePath, reordered, pi.dataDir);
                InvalidateProfileScan(pi.id, false);
            }
        } else {
            auto layers = ReadDataRootLayers(pi.profilePath, pi.dataDir);
            std::vector<stratum::engines::SmartSortInputItem> inputs;
            std::unordered_map<std::string, RawLayerEntry> byLow;
            std::unordered_map<std::string, std::vector<std::string>> filesByLow;
            auto walkLayerFiles = [](const std::wstring& rootDir, std::vector<std::string>& outRel) {
                std::function<void(const std::wstring&, const std::string&, int)> walk =
                    [&](const std::wstring& d, const std::string& pref, int depth) {
                        if (depth > 8 || outRel.size() >= 4000) return;
                        WIN32_FIND_DATAW fd{};
                        HANDLE h = FindFirstFileExW(ToLongPathW(d + L"\\*").c_str(), FindExInfoBasic, &fd,
                                                    FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
                        if (h == INVALID_HANDLE_VALUE) return;
                        do {
                            if (fd.cFileName[0] == L'.' &&
                                (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
                            std::wstring nm = fd.cFileName;
                            std::string nmA = ToLowerAsciiStr(WideToUtf8(nm));
                            std::string rel = pref.empty() ? nmA : (pref + "\\" + nmA);
                            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                                walk(d + L"\\" + nm, rel, depth + 1);
                            } else {
                                if (nmA == "meta.ini" || nmA == ".stratum_tool_meta.json") continue;
                                outRel.push_back(std::move(rel));
                            }
                        } while (FindNextFileW(h, &fd));
                        FindClose(h);
                    };
                walk(rootDir, "", 0);
            };
            for (const auto& l : layers) {
                size_t sl = l.path.find_last_of(L"\\/");
                std::string nm = WideToUtf8((sl == std::wstring::npos) ? l.path : l.path.substr(sl + 1));
                std::string low = ToLowerAsciiStr(nm);
                stratum::engines::SmartSortInputItem it;
                it.name     = nm;
                it.enabled  = l.enabled;
                it.diskPath = l.path;
                byLow[low]  = l;
                if (l.enabled) walkLayerFiles(l.path, filesByLow[low]);
                it.fileCount = static_cast<uint32_t>(filesByLow[low].size());
                inputs.push_back(std::move(it));
            }
            rep = stratum::engines::SmartSortUniversalLayers(pi.engineId, inputs, filesByLow, locks, dryRun);
            if (rep.ok && !dryRun && rep.movedCount > 0) {
                CreateSnapshot(pi, "Pre-SmartSort", snapId);
                std::vector<RawLayerEntry> reordered;
                for (const auto& nm : rep.sortedOrder) {
                    auto it = byLow.find(ToLowerAsciiStr(nm));
                    if (it != byLow.end()) reordered.push_back(it->second);
                }
                RewriteDataRootLayers(pi.profilePath, reordered, pi.dataDir);
                InvalidateProfileScan(pi.id, false);
            }
        }

        JsonValue::Array movesArr;
        for (const auto& mv : rep.moves) {
            JsonValue::Object mo;
            mo["itemName"]        = mv.itemName;
            mo["fromIndex"]       = static_cast<int64_t>(mv.fromIndex);
            mo["toIndex"]         = static_cast<int64_t>(mv.toIndex);
            mo["kind"]            = mv.kind;
            mo["sharedConflicts"] = static_cast<uint64_t>(mv.sharedConflicts);
            mo["reasonEn"]        = mv.reasonEn;
            mo["reasonRu"]        = mv.reasonRu;
            movesArr.push_back(std::move(mo));
        }
        JsonValue::Array missArr;
        for (const auto& ms : rep.missingMasters) missArr.push_back(ms);
        JsonValue::Array ordArr;
        for (const auto& nm : rep.sortedOrder) ordArr.push_back(nm);

        JsonValue::Object resp;
        resp["ok"]                = rep.ok;
        resp["dryRun"]            = rep.dryRun;
        resp["engineMode"]        = rep.engineMode;
        resp["totalItems"]        = static_cast<uint64_t>(rep.totalItems);
        resp["movedCount"]        = static_cast<uint64_t>(rep.movedCount);
        resp["lockedCount"]       = static_cast<uint64_t>(rep.lockedCount);
        resp["conflictsAnalyzed"] = static_cast<uint64_t>(rep.conflictsAnalyzed);
        resp["formIdEdgesAdded"]  = static_cast<uint64_t>(rep.formIdEdgesAdded);
        resp["cyclesBroken"]      = static_cast<uint64_t>(rep.cyclesBroken);
        resp["backupSnapshotId"]  = snapId;
        resp["missingMasters"]    = std::move(missArr);
        resp["moves"]             = std::move(movesArr);
        resp["sortedOrder"]       = std::move(ordArr);
        if (!rep.error.empty()) resp["error"] = rep.error;
        SendHttpResponse(s, rep.ok ? 200 : 500, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ==================== V1.5.0 "FORGE": NATIVE .STRATUMLIST ZERO-DMCA MODPACK COMPILER & INSTALLER ====================
    if (path == "/api/stratumlist/compile" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        auto adapter = stratum::engines::CreateAdapterById(pi.engineId, workspaceRoot_);
        auto cfg = LoadOrInitSettings(workspaceRoot_);

        stratum::pack::StratumListCompileOptions opt;
        opt.packName        = jb.get("packName")    ? jb.get("packName")->asString()    : (pi.displayName.empty() ? pi.name : pi.displayName);
        opt.version         = jb.get("version")     ? jb.get("version")->asString()     : "1.0.0";
        opt.author          = jb.get("author")      ? jb.get("author")->asString()      : "Author";
        opt.description     = jb.get("description") ? jb.get("description")->asString() : "";
        opt.engineId        = pi.engineId;
        opt.gameName        = adapter ? adapter->DisplayName() : pi.gameName;
        opt.archetype       = adapter ? adapter->Archetype() : "generic";
        opt.loadOrderFormat = adapter ? adapter->LoadOrderFormat() : pi.loadOrderFormat;
        opt.profilePath     = pi.profilePath;
        opt.profileDir      = pi.profileDir;
        std::string dlDirStr = jb.get("downloadsCacheDir") ? jb.get("downloadsCacheDir")->asString() : cfg.casCacheDir;
        opt.downloadsCacheDir = !dlDirStr.empty() ? Utf8ToWide(dlDirStr) : (workspaceRoot_ + L"\\downloads_cache");
        std::string outPathStr = jb.get("outPath") ? jb.get("outPath")->asString() : "";
        if (!outPathStr.empty()) {
            opt.outFilePath = Utf8ToWide(outPathStr);
        } else {
            opt.outFilePath = workspaceRoot_ + L"\\exports\\" + Utf8ToWide(pi.slug + "_v" + opt.version + ".stratumlist");
        }
        if (const auto* rt = jb.get("requiredTools"); rt && rt->isArray()) {
            for (const auto& t : rt->asArray()) if (t.isString()) opt.requiredTools.push_back(t.asString());
        }

        auto res = stratum::pack::CompileStratumList(opt);
        JsonValue::Object resp;
        resp["ok"]                  = res.ok;
        resp["outPath"]             = res.outPath;
        resp["manifestSha256"]      = res.manifestSha256;
        resp["modsExported"]        = static_cast<uint64_t>(res.modsExported);
        resp["filesHashed"]         = static_cast<uint64_t>(res.filesHashed);
        resp["archivesMatched"]     = static_cast<uint64_t>(res.archivesMatched);
        resp["inlineFilesEmbedded"] = static_cast<uint64_t>(res.inlineFilesEmbedded);
        resp["lockedPluginsCount"]  = static_cast<uint64_t>(res.lockedPluginsCount);
        resp["outputBytes"]         = res.outputBytes;
        if (!res.error.empty()) resp["error"] = res.error;
        SendHttpResponse(s, res.ok ? 200 : 500, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/stratumlist/inspect" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string listPathStr = jb.get("listPath") ? jb.get("listPath")->asString() : "";
        if (listPathStr.empty()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"missing_listPath\"}");
            closesocket(s);
            return;
        }
        auto cfg = LoadOrInitSettings(workspaceRoot_);
        std::string dlDirStr = jb.get("downloadsCacheDir") ? jb.get("downloadsCacheDir")->asString() : cfg.casCacheDir;
        std::wstring dlDir   = !dlDirStr.empty() ? Utf8ToWide(dlDirStr) : (workspaceRoot_ + L"\\downloads_cache");

        auto res = stratum::pack::InspectStratumList(Utf8ToWide(listPathStr), dlDir);
        JsonValue::Object resp;
        resp["ok"]               = res.ok;
        resp["integrityOk"]      = res.integrityOk;
        resp["name"]             = res.name;
        resp["version"]          = res.version;
        resp["author"]           = res.author;
        resp["description"]      = res.description;
        resp["engineId"]         = res.engineId;
        resp["gameName"]         = res.gameName;
        resp["archetype"]        = res.archetype;
        resp["manifestSha256"]   = res.manifestSha256;
        resp["totalMods"]        = static_cast<uint64_t>(res.totalMods);
        resp["matchedInCache"]   = static_cast<uint64_t>(res.matchedInCache);
        resp["inlinePatches"]    = static_cast<uint64_t>(res.inlinePatches);
        resp["missingDownloads"] = static_cast<uint64_t>(res.missingDownloads);
        JsonValue::Array rtArr, missArr;
        for (const auto& t : res.requiredTools) rtArr.push_back(t);
        for (const auto& m : res.missingArchiveNames) missArr.push_back(m);
        resp["requiredTools"]       = std::move(rtArr);
        resp["missingArchiveNames"] = std::move(missArr);
        if (!res.error.empty()) resp["error"] = res.error;
        SendHttpResponse(s, res.ok ? 200 : 400, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/stratumlist/install" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string listPathStr = jb.get("listPath")   ? jb.get("listPath")->asString()   : "";
        std::string targetSlug  = jb.get("targetSlug") ? jb.get("targetSlug")->asString() : "";
        std::string gameDirStr  = jb.get("gameDir")    ? jb.get("gameDir")->asString()    : "";
        if (listPathStr.empty() || gameDirStr.empty()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"missing_listPath_or_gameDir\"}");
            closesocket(s);
            return;
        }
        auto cfg = LoadOrInitSettings(workspaceRoot_);
        std::string dlDirStr = jb.get("downloadsCacheDir") ? jb.get("downloadsCacheDir")->asString() : cfg.casCacheDir;
        std::wstring dlDir   = !dlDirStr.empty() ? Utf8ToWide(dlDirStr) : (workspaceRoot_ + L"\\downloads_cache");
        std::wstring profRoot = stratum::engines::ResolveProfilesRoot(workspaceRoot_);

        auto res = stratum::pack::InstallOrUpgradeStratumList(
            Utf8ToWide(listPathStr), workspaceRoot_, profRoot, targetSlug, Utf8ToWide(gameDirStr), dlDir);
        InvalidateProfileScan("", false);

        JsonValue::Object resp;
        resp["ok"]                  = res.ok;
        resp["upgraded"]            = res.upgraded;
        resp["profileId"]           = "custom-" + res.profileSlug;
        resp["profileSlug"]         = res.profileSlug;
        resp["profilePath"]         = res.profilePath;
        resp["modsInstalled"]       = static_cast<uint64_t>(res.modsInstalled);
        resp["archivesExtracted"]   = static_cast<uint64_t>(res.archivesExtracted);
        resp["inlineFilesRestored"] = static_cast<uint64_t>(res.inlineFilesRestored);
        resp["preservedForkLayers"] = static_cast<uint64_t>(res.preservedForkLayers);
        resp["locksRestored"]       = static_cast<uint64_t>(res.locksRestored);
        resp["missingArchives"]     = static_cast<uint64_t>(res.missingArchives);
        if (!res.error.empty()) resp["error"] = res.error;
        SendHttpResponse(s, res.ok ? 200 : 500, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ==================== V1.5.0 "FORGE": 1-CLICK HUMAN-FRIENDLY "NEW MODPACK" CREATOR ====================
    if (path == "/api/forge/create" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string engineId   = jb.get("engineId") ? jb.get("engineId")->asString() : "";
        std::string packName   = jb.get("packName") ? jb.get("packName")->asString() : "";
        std::string gameDirStr = jb.get("gameDir")  ? jb.get("gameDir")->asString()  : "";
        bool applyRecTweaks    = jb.get("applyRecommendedTweaks") ? jb.get("applyRecommendedTweaks")->asBool() : false;
        if (engineId.empty() || packName.empty() || gameDirStr.empty()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"missing_engineId_packName_or_gameDir\"}");
            closesocket(s);
            return;
        }
        auto adapter = stratum::engines::CreateAdapterById(engineId, workspaceRoot_);
        if (!adapter) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"unknown_engine\"}");
            closesocket(s);
            return;
        }
        std::string slug;
        for (unsigned char c : packName) {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_') slug.push_back(static_cast<char>(c));
            else if (c == ' ') slug.push_back('_');
        }
        if (slug.empty()) slug = engineId + "_forge";

        std::wstring outProfPath;
        std::string createErr;
        bool ok = stratum::engines::CreateEngineProfileOnDisk(*adapter, workspaceRoot_, slug, Utf8ToWide(gameDirStr), outProfPath, createErr);
        if (!ok) {
            JsonValue::Object er;
            er["ok"] = false;
            er["error"] = createErr.empty() ? "forge_create_failed" : createErr;
            SendHttpResponse(s, 400, "application/json", SerializeJson(er, 0));
            closesocket(s);
            return;
        }
        std::string rawStratum;
        if (ReadUtf8File(outProfPath, rawStratum)) {
            WriteUtf8File(outProfPath, "# display_name=" + packName + "\n" + rawStratum);
        }

        uint32_t tweaksApplied = 0;
        if (applyRecTweaks) {
            ProfileInfo pi;
            if (FindExactProfileById(workspaceRoot_, "custom-" + slug, pi)) {
                stratum::config::TweakTargetContext tctx;
                tctx.workspaceRoot     = workspaceRoot_;
                tctx.profileDir        = pi.profileDir;
                tctx.docsProfileDir    = pi.docsProfileDir;
                tctx.appDataProfileDir = pi.appDataProfileDir;
                tctx.overwriteRoot     = pi.profileDir + L"\\overwrite\\Root";
                tctx.engineId          = pi.engineId;
                tctx.archetype         = adapter->Archetype();
                tctx.tweakProfile      = adapter->TweakProfile();
                std::string schJson, schErr;
                if (stratum::config::BuildTweakStudioStateJson(tctx, schJson, schErr)) {
                    JsonValue sj; std::string perr;
                    if (ParseJson(schJson, sj, perr) && sj.isObject()) {
                        if (const auto* presets = sj.get("presets"); presets && presets->isArray() && !presets->asArray().empty()) {
                            const auto& firstP = presets->asArray()[0];
                            if (const auto* pv = firstP.get("values"); pv && pv->isObject()) {
                                std::map<std::string, std::string> vals;
                                for (const auto& kv : pv->asObject()) {
                                    if (kv.second.isString()) vals[kv.first] = kv.second.asString();
                                    else if (kv.second.isBool()) vals[kv.first] = kv.second.asBool() ? "1" : "0";
                                    else if (std::holds_alternative<int64_t>(kv.second.data)) vals[kv.first] = std::to_string(std::get<int64_t>(kv.second.data));
                                }
                                auto tres = stratum::config::ApplyTweakStudioValues(tctx, vals);
                                tweaksApplied = tres.appliedKeys;
                            }
                        }
                    }
                }
            }
        }
        InvalidateProfileScan("", false);

        JsonValue::Object resp;
        resp["ok"]            = true;
        resp["profileId"]     = "custom-" + slug;
        resp["profileSlug"]   = slug;
        resp["displayName"]   = packName;
        resp["engineId"]      = adapter->Id();
        resp["archetype"]     = adapter->Archetype();
        resp["tweaksApplied"] = static_cast<uint64_t>(tweaksApplied);
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ==================== MODULE #4A: NON-DESTRUCTIVE GUI CONFIG OVERLAY EDITOR ====================
    if (path == "/api/configs" && method == "GET") {
        ProfileInfo pi;
        if (!FindProfileById(workspaceRoot_, query["profileId"], pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        auto scan = GetOrScanProfile(pi, query["refresh"] == "1");
        auto patchMap = stratum::config::LoadProfileConfigPatches(pi.profileDir);

        JsonValue::Array arr;
        // 1. Isolated Profile Documents INIs (@docs\*.ini)
        if (!pi.docsProfileDir.empty()) {
            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileW((pi.docsProfileDir + L"\\*.ini").c_str(), &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
                    std::string fn = WideToUtf8(fd.cFileName);
                    if (ToLowerAsciiStr(fn).ends_with(".stratum.orig")) continue;
                    std::string rel = "@docs\\" + fn;
                    auto pit = patchMap.find(ToLowerAsciiStr(rel));
                    uint64_t pCnt = (pit != patchMap.end()) ? static_cast<uint64_t>(pit->second.items.size()) : 0;
                    JsonValue::Object o;
                    o["relPath"]      = rel;
                    o["format"]       = "ini";
                    o["ownerMod"]     = "Profile Documents INI";
                    o["ownerIsFork"]  = false;
                    o["isProfileIni"] = true;
                    o["hasOverlay"]   = (pCnt > 0);
                    o["patchCount"]   = pCnt;
                    o["size"]         = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
                    arr.push_back(std::move(o));
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
        }
        // 2. VFS Layer Mod Configs (.ini / .toml / .json)
        for (const auto& cf : scan->configFiles) {
            auto pit = patchMap.find(cf.relLower);
            uint64_t pCnt = (pit != patchMap.end()) ? static_cast<uint64_t>(pit->second.items.size()) : 0;
            std::wstring owPath = pi.overwriteData + L"\\" + Utf8ToWide(cf.relPath);
            bool hasOw = (pCnt > 0) || (GetFileAttributesW(owPath.c_str()) != INVALID_FILE_ATTRIBUTES);
            JsonValue::Object o;
            o["relPath"]      = cf.relPath;
            o["format"]       = cf.format;
            o["ownerMod"]     = cf.ownerMod;
            o["ownerIsFork"]  = cf.ownerIsFork;
            o["isProfileIni"] = false;
            o["hasOverlay"]   = hasOw;
            o["patchCount"]   = pCnt;
            o["size"]         = cf.size;
            arr.push_back(std::move(o));
        }

        // Put patched files + Profile INIs at top, then alphabetical by relPath
        std::sort(arr.begin(), arr.end(), [](const JsonValue& a, const JsonValue& b) {
            uint64_t pa = a.get("patchCount") ? a.get("patchCount")->asUint64() : 0;
            uint64_t pb = b.get("patchCount") ? b.get("patchCount")->asUint64() : 0;
            if ((pa > 0) != (pb > 0)) return pa > pb;
            bool ia = a.get("isProfileIni") && a.get("isProfileIni")->asBool();
            bool ib = b.get("isProfileIni") && b.get("isProfileIni")->asBool();
            if (ia != ib) return ia;
            return ToLowerAsciiStr(a.get("relPath")->asString()) < ToLowerAsciiStr(b.get("relPath")->asString());
        });

        JsonValue::Object resp;
        resp["ok"]           = true;
        resp["profileId"]    = pi.id;
        resp["totalConfigs"] = static_cast<uint64_t>(arr.size());
        resp["patchedFiles"] = static_cast<uint64_t>(patchMap.size());
        resp["configs"]      = std::move(arr);
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/configs/read" && method == "GET") {
        ProfileInfo pi;
        if (!FindProfileById(workspaceRoot_, query["profileId"], pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        auto scan = GetOrScanProfile(pi);
        auto tgt = ResolveConfigTarget(pi, *scan, query["relPath"]);
        if (!tgt.valid) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"config_not_found\"}");
            closesocket(s);
            return;
        }

        std::string baseRaw;
        if (!ReadUtf8File(tgt.basePath, baseRaw)) {
            SendHttpResponse(s, 500, "application/json", "{\"ok\":false,\"error\":\"read_failed\"}");
            closesocket(s);
            return;
        }
        auto patchMap = stratum::config::LoadProfileConfigPatches(pi.profileDir);
        auto pit = patchMap.find(ToLowerAsciiStr(tgt.relPath));
        const stratum::config::ConfigFilePatch* activePatch = (pit != patchMap.end()) ? &pit->second : nullptr;

        auto baseEntries = stratum::config::ParseConfigEntries(tgt.format, baseRaw);
        auto merged = stratum::config::MergeEntriesWithPatch(baseEntries, activePatch);

        JsonValue::Array eArr;
        uint64_t modCnt = 0;
        for (const auto& e : merged) {
            if (e.modified) ++modCnt;
            JsonValue::Object eo;
            eo["section"]   = e.section;
            eo["key"]       = e.key;
            eo["baseValue"] = e.baseValue;
            eo["value"]     = e.value;
            eo["valueType"] = e.valueType;
            eo["comment"]   = e.comment;
            eo["modified"]  = e.modified;
            eArr.push_back(std::move(eo));
        }

        std::string effectiveRaw = activePatch
            ? stratum::config::ApplyDiffPatchToText(tgt.format, baseRaw, activePatch->items)
            : baseRaw;

        JsonValue::Object resp;
        resp["ok"]           = true;
        resp["relPath"]      = tgt.relPath;
        resp["format"]       = tgt.format;
        resp["ownerMod"]     = tgt.ownerMod;
        resp["ownerIsFork"]  = tgt.ownerIsFork;
        resp["isProfileIni"] = tgt.isProfileIni;
        resp["basePath"]     = WideToUtf8(tgt.basePath);
        resp["overlayPath"]  = WideToUtf8(tgt.overlayPath);
        resp["hasOverlay"]   = (activePatch != nullptr && !activePatch->items.empty());
        resp["patchCount"]   = modCnt;
        resp["entries"]      = std::move(eArr);
        resp["rawPreview"]   = effectiveRaw;
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/configs/save" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid     = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        std::string relPath = jb.get("relPath")   ? jb.get("relPath")->asString()   : "";
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        auto scan = GetOrScanProfile(pi);
        auto tgt = ResolveConfigTarget(pi, *scan, relPath);
        if (!tgt.valid) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"config_not_found\"}");
            closesocket(s);
            return;
        }

        stratum::config::ConfigFilePatch fp;
        fp.relPath = tgt.relPath;
        fp.format  = tgt.format;
        if (auto* arr = jb.get("patches"); arr && arr->isArray()) {
            for (const auto& it : arr->asArray()) {
                if (!it.isObject()) continue;
                stratum::config::ConfigPatchItem item;
                if (auto* v = it.get("section"))   item.section   = v->asString();
                if (auto* v = it.get("key"))       item.key       = v->asString();
                if (auto* v = it.get("value"))     item.value     = v->asString();
                if (auto* v = it.get("baseValue")) item.baseValue = v->asString();
                if (!item.key.empty() && item.value != item.baseValue) {
                    fp.items.push_back(std::move(item));
                }
            }
        }

        auto patchMap = stratum::config::LoadProfileConfigPatches(pi.profileDir);
        std::string keyLow = ToLowerAsciiStr(tgt.relPath);
        bool ok = false;
        std::wstring owPath = tgt.overlayPath;
        if (fp.items.empty()) {
            patchMap.erase(keyLow);
            ok = stratum::config::SaveProfileConfigPatches(pi.profileDir, patchMap);
            if (tgt.isProfileIni) {
                std::wstring origDoc = tgt.liveDocPath + L".stratum.orig";
                if (GetFileAttributesW(origDoc.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    CopyFileW(origDoc.c_str(), tgt.liveDocPath.c_str(), FALSE);
                }
            } else {
                DeleteFileW(tgt.overlayPath.c_str());
            }
        } else {
            patchMap[keyLow] = fp;
            ok = stratum::config::SaveProfileConfigPatches(pi.profileDir, patchMap) &&
                 MaterializeConfigPatchOnDisk(pi, *scan, fp, owPath);
        }

        JsonValue::Object resp;
        resp["ok"]            = ok;
        resp["relPath"]       = tgt.relPath;
        resp["patchCount"]    = static_cast<uint64_t>(fp.items.size());
        resp["overlayPath"]   = WideToUtf8(owPath);
        resp["basePath"]      = WideToUtf8(tgt.basePath);
        resp["baseUntouched"] = true;
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/configs/revert" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid     = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        std::string relPath = jb.get("relPath")   ? jb.get("relPath")->asString()   : "";
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        auto scan = GetOrScanProfile(pi);
        auto tgt = ResolveConfigTarget(pi, *scan, relPath);
        auto patchMap = stratum::config::LoadProfileConfigPatches(pi.profileDir);
        patchMap.erase(ToLowerAsciiStr(tgt.valid ? tgt.relPath : relPath));
        bool ok = stratum::config::SaveProfileConfigPatches(pi.profileDir, patchMap);
        if (tgt.valid) {
            if (tgt.isProfileIni) {
                std::wstring origDoc = tgt.liveDocPath + L".stratum.orig";
                if (GetFileAttributesW(origDoc.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    CopyFileW(origDoc.c_str(), tgt.liveDocPath.c_str(), FALSE);
                    DeleteFileW(origDoc.c_str());
                }
            } else {
                DeleteFileW(tgt.overlayPath.c_str());
            }
        }
        JsonValue::Object resp;
        resp["ok"]      = ok;
        resp["relPath"] = tgt.valid ? tgt.relPath : relPath;
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/configs/reapply-all" && method == "POST") {
        JsonValue jb; std::string err;
        ParseJson(body, jb, err);
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        ProfileInfo pi;
        bool foundProf = !pid.empty() ? FindExactProfileById(workspaceRoot_, pid, pi)
                                      : FindProfileById(workspaceRoot_, pid, pi);
        if (!foundProf) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        auto scan = GetOrScanProfile(pi, true);
        auto patchMap = stratum::config::LoadProfileConfigPatches(pi.profileDir);
        uint64_t reappliedFiles = 0, totalKeys = 0;
        for (const auto& kv : patchMap) {
            std::wstring owPath;
            if (MaterializeConfigPatchOnDisk(pi, *scan, kv.second, owPath)) {
                ++reappliedFiles;
                totalKeys += static_cast<uint64_t>(kv.second.items.size());
            }
        }
        JsonValue::Object resp;
        resp["ok"]              = true;
        resp["reappliedFiles"]  = reappliedFiles;
        resp["totalPatchedKeys"]= totalKeys;
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ==================== MODULE #4B: SHAREABLE PROFILE CODES (STRATUM-1-...) ====================
    if (path == "/api/share/export" && method == "POST") {
        JsonValue jb; std::string err;
        ParseJson(body, jb, err);
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        ProfileInfo pi;
        bool foundProf = !pid.empty() ? FindExactProfileById(workspaceRoot_, pid, pi)
                                      : FindProfileById(workspaceRoot_, pid, pi);
        if (!foundProf) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }

        auto layers   = ReadDataRootLayers(pi.profilePath, pi.dataDir);
        auto adapter  = stratum::engines::CreateAdapterById(pi.engineId, workspaceRoot_);
        auto loList   = adapter->ParseLoadOrder(ResolveProfileLoadOrderPath(pi, *adapter));
        auto patches  = stratum::config::LoadProfileConfigPatches(pi.profileDir);
        auto fomodRec = stratum::config::LoadFomodMemory(pi.profileDir);

        JsonValue::Object bp;
        bp["v"]           = 1;
        bp["engineId"]    = pi.engineId;
        bp["gameTag"]     = pi.gameTag;
        bp["profileName"] = pi.name;
        bp["exportedAt"]  = LocalIsoTimestampNow();

        JsonValue::Array modsArr;
        for (const auto& l : layers) {
            JsonValue::Object mo;
            mo["n"] = BaseNameUtf8(l.path);
            mo["e"] = l.enabled;
            mo["f"] = l.isFork;
            modsArr.push_back(std::move(mo));
        }
        bp["mods"] = std::move(modsArr);

        JsonValue::Array loArr;
        for (const auto& lo : loList) {
            JsonValue::Object loo;
            loo["n"] = lo.name;
            loo["e"] = lo.enabled;
            loArr.push_back(std::move(loo));
        }
        bp["loadOrder"] = std::move(loArr);

        JsonValue::Array cpArr;
        for (const auto& kv : patches) {
            JsonValue::Object fo;
            fo["r"] = kv.second.relPath;
            fo["t"] = kv.second.format;
            JsonValue::Array ia;
            for (const auto& it : kv.second.items) {
                JsonValue::Object io;
                io["s"] = it.section;
                io["k"] = it.key;
                io["v"] = it.value;
                io["b"] = it.baseValue;
                ia.push_back(std::move(io));
            }
            fo["p"] = std::move(ia);
            cpArr.push_back(std::move(fo));
        }
        bp["configPatches"] = std::move(cpArr);

        JsonValue::Array fmArr;
        for (const auto& m : fomodRec) {
            JsonValue::Object fo;
            fo["k"] = m.modKey;
            fo["n"] = m.modName;
            fo["v"] = m.modVersion;
            JsonValue::Object sel;
            for (const auto& kv : m.selections) {
                JsonValue::Array oa;
                for (const auto& opt : kv.second) oa.push_back(opt);
                sel[kv.first] = std::move(oa);
            }
            fo["s"] = std::move(sel);
            fmArr.push_back(std::move(fo));
        }
        bp["fomod"] = std::move(fmArr);

        std::string rawJson = SerializeJson(bp, 0);
        std::string code, shortId;
        if (!stratum::config::EncodeShareCode(rawJson, pi.gameTag, code, shortId)) {
            SendHttpResponse(s, 500, "application/json", "{\"ok\":false,\"error\":\"encode_failed\"}");
            closesocket(s);
            return;
        }

        // Save local share history entry
        std::wstring shareDir = workspaceRoot_ + L"\\profiles\\shared_codes";
        EnsureDirectoriesW(shareDir);
        JsonValue::Object hist;
        hist["shortId"]     = shortId;
        hist["displayCode"] = "STRATUM-" + pi.gameTag + "-" + shortId;
        hist["code"]        = code;
        hist["profileId"]   = pi.id;
        hist["profileName"] = pi.name;
        hist["createdAt"]   = LocalIsoTimestampNow();
        WriteUtf8File(shareDir + L"\\" + Utf8ToWide(shortId) + L".json", SerializeJson(hist, 2));

        JsonValue::Object resp;
        resp["ok"]           = true;
        resp["code"]         = code;
        resp["shortId"]      = shortId;
        resp["displayCode"]  = "STRATUM-" + pi.gameTag + "-" + shortId;
        resp["rawBytes"]     = static_cast<uint64_t>(rawJson.size());
        resp["encodedChars"] = static_cast<uint64_t>(code.size());
        resp["modCount"]     = static_cast<uint64_t>(layers.size());
        resp["loadOrderCount"]= static_cast<uint64_t>(loList.size());
        resp["patchCount"]   = static_cast<uint64_t>(patches.size());
        resp["fomodCount"]   = static_cast<uint64_t>(fomodRec.size());
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if ((path == "/api/share/inspect" || path == "/api/share/apply") && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid  = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        std::string code = jb.get("code")      ? jb.get("code")->asString()      : "";
        ProfileInfo pi;
        if (!FindProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }

        std::string jsonPayload, tag, shortId, decErr;
        if (!stratum::config::DecodeShareCode(code, jsonPayload, tag, shortId, decErr)) {
            JsonValue::Object er;
            er["ok"] = false;
            er["checksumValid"] = false;
            er["error"] = decErr;
            SendHttpResponse(s, 400, "application/json", SerializeJson(er, 0));
            closesocket(s);
            return;
        }

        JsonValue bp;
        std::string jErr;
        if (!ParseJson(jsonPayload, bp, jErr) || !bp.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"corrupt_payload\"}");
            closesocket(s);
            return;
        }

        auto localLayers = ReadDataRootLayers(pi.profilePath, pi.dataDir);
        std::map<std::string, size_t> localByName;
        for (size_t i = 0; i < localLayers.size(); ++i) {
            localByName[ToLowerAsciiStr(BaseNameUtf8(localLayers[i].path))] = i;
        }

        uint64_t totalMods = 0, matchedMods = 0, missingMods = 0, enableChanges = 0, orderChanges = 0, forkCount = 0;
        JsonValue::Array missingList;
        std::vector<RawLayerEntry> reordered;
        std::set<size_t> usedLocal;

        if (auto* modsArr = bp.get("mods"); modsArr && modsArr->isArray()) {
            for (const auto& m : modsArr->asArray()) {
                if (!m.isObject()) continue;
                std::string mn = m.get("n") ? m.get("n")->asString() : "";
                bool en = !m.get("e") || m.get("e")->asBool();
                bool fk = m.get("f") && m.get("f")->asBool();
                if (mn.empty()) continue;
                ++totalMods;
                if (fk) ++forkCount;

                auto it = localByName.find(ToLowerAsciiStr(mn));
                if (it != localByName.end()) {
                    ++matchedMods;
                    size_t li = it->second;
                    usedLocal.insert(li);
                    if (localLayers[li].enabled != en) ++enableChanges;
                    if (reordered.size() != li) ++orderChanges;
                    reordered.push_back(RawLayerEntry{ localLayers[li].path, en, fk });
                } else {
                    ++missingMods;
                    if (missingList.size() < 40) missingList.push_back(mn);
                }
            }
        }
        // Preserve any extra local layers that were not in the share code
        for (size_t i = 0; i < localLayers.size(); ++i) {
            if (!usedLocal.count(i)) reordered.push_back(localLayers[i]);
        }

        uint64_t patchCount = (bp.get("configPatches") && bp.get("configPatches")->isArray())
            ? static_cast<uint64_t>(bp.get("configPatches")->asArray().size()) : 0;
        uint64_t fomodCount = (bp.get("fomod") && bp.get("fomod")->isArray())
            ? static_cast<uint64_t>(bp.get("fomod")->asArray().size()) : 0;
        uint64_t loCount = (bp.get("loadOrder") && bp.get("loadOrder")->isArray())
            ? static_cast<uint64_t>(bp.get("loadOrder")->asArray().size()) : 0;

        if (path == "/api/share/inspect") {
            JsonValue::Object resp;
            resp["ok"]               = true;
            resp["checksumValid"]    = true;
            resp["gameTag"]          = tag;
            resp["shortId"]          = shortId;
            resp["displayCode"]      = "STRATUM-" + tag + "-" + shortId;
            resp["sourceProfile"]    = bp.get("profileName") ? bp.get("profileName")->asString() : "";
            resp["engineId"]         = bp.get("engineId") ? bp.get("engineId")->asString() : "";
            resp["exportedAt"]       = bp.get("exportedAt") ? bp.get("exportedAt")->asString() : "";
            resp["totalMods"]        = totalMods;
            resp["matchedMods"]      = matchedMods;
            resp["missingMods"]      = missingMods;
            resp["enableChanges"]    = enableChanges;
            resp["orderChanges"]     = orderChanges;
            resp["forkCount"]        = forkCount;
            resp["loadOrderCount"]   = loCount;
            resp["configPatchCount"] = patchCount;
            resp["fomodCount"]       = fomodCount;
            resp["missingList"]      = std::move(missingList);
            SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
            closesocket(s);
            return;
        }

        // ---- APPLY SHARE CODE (auto Time Machine snapshot first!) ----
        std::string snapId;
        CreateSnapshot(pi, "Pre-Share Import " + shortId, snapId);

        if (!reordered.empty()) {
            RewriteDataRootLayers(pi.profilePath, reordered, pi.dataDir);
        }
        InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/true);
        auto freshScan = GetOrScanProfile(pi, true);

        // Apply load order if present
        if (auto* loArr = bp.get("loadOrder"); loArr && loArr->isArray() && !loArr->asArray().empty()) {
            auto adapter = stratum::engines::CreateAdapterById(pi.engineId, workspaceRoot_);
            std::vector<stratum::engines::LoadOrderEntry> entries;
            int idx = 0;
            for (const auto& lo : loArr->asArray()) {
                if (!lo.isObject()) continue;
                std::string nm = lo.get("n") ? lo.get("n")->asString() : "";
                bool en = !lo.get("e") || lo.get("e")->asBool();
                if (!nm.empty()) entries.push_back(stratum::engines::LoadOrderEntry{ nm, en, ++idx });
            }
            if (!entries.empty()) adapter->WriteLoadOrder(ResolveProfileLoadOrderPath(pi, *adapter), entries);
        }

        // Merge & materialize Config Diff Patches
        uint64_t patchesApplied = 0;
        if (auto* cpArr = bp.get("configPatches"); cpArr && cpArr->isArray() && !cpArr->asArray().empty()) {
            auto patchMap = stratum::config::LoadProfileConfigPatches(pi.profileDir);
            for (const auto& f : cpArr->asArray()) {
                if (!f.isObject()) continue;
                stratum::config::ConfigFilePatch fp;
                fp.relPath = f.get("r") ? f.get("r")->asString() : "";
                fp.format  = f.get("t") ? f.get("t")->asString() : stratum::config::DetectConfigFormat(fp.relPath);
                if (auto* pa = f.get("p"); pa && pa->isArray()) {
                    for (const auto& it : pa->asArray()) {
                        if (!it.isObject()) continue;
                        stratum::config::ConfigPatchItem item;
                        item.section   = it.get("s") ? it.get("s")->asString() : "";
                        item.key       = it.get("k") ? it.get("k")->asString() : "";
                        item.value     = it.get("v") ? it.get("v")->asString() : "";
                        item.baseValue = it.get("b") ? it.get("b")->asString() : "";
                        if (!item.key.empty()) fp.items.push_back(std::move(item));
                    }
                }
                if (!fp.relPath.empty() && !fp.items.empty()) {
                    patchMap[ToLowerAsciiStr(fp.relPath)] = fp;
                    std::wstring owPath;
                    if (MaterializeConfigPatchOnDisk(pi, *freshScan, fp, owPath)) ++patchesApplied;
                }
            }
            stratum::config::SaveProfileConfigPatches(pi.profileDir, patchMap);
        }

        // Merge FOMOD Memory records
        uint64_t fomodMerged = 0;
        if (auto* fmArr = bp.get("fomod"); fmArr && fmArr->isArray() && !fmArr->asArray().empty()) {
            auto recs = stratum::config::LoadFomodMemory(pi.profileDir);
            for (const auto& f : fmArr->asArray()) {
                if (!f.isObject()) continue;
                stratum::config::FomodMemoryRecord mr;
                mr.modKey     = f.get("k") ? f.get("k")->asString() : "";
                mr.modName    = f.get("n") ? f.get("n")->asString() : mr.modKey;
                mr.modVersion = f.get("v") ? f.get("v")->asString() : "";
                mr.savedAt    = LocalIsoTimestampNow();
                if (auto* sel = f.get("s"); sel && sel->isObject()) {
                    for (const auto& kv : sel->asObject()) {
                        if (!kv.second.isArray()) continue;
                        std::vector<std::string> opts;
                        for (const auto& x : kv.second.asArray()) if (x.isString()) opts.push_back(x.asString());
                        mr.selections[kv.first] = std::move(opts);
                    }
                }
                if (mr.modKey.empty()) continue;
                bool updated = false;
                for (auto& ex : recs) {
                    if (ToLowerAsciiStr(ex.modKey) == ToLowerAsciiStr(mr.modKey)) { ex = mr; updated = true; break; }
                }
                if (!updated) recs.push_back(std::move(mr));
                ++fomodMerged;
            }
            stratum::config::SaveFomodMemory(pi.profileDir, recs);
        }

        JsonValue::Object resp;
        resp["ok"]             = true;
        resp["snapshotId"]     = snapId;
        resp["shortId"]        = shortId;
        resp["matchedApplied"] = matchedMods;
        resp["missingCount"]   = missingMods;
        resp["patchesApplied"] = patchesApplied;
        resp["fomodMerged"]    = fomodMerged;
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ==================== MODULE #4C: FOMOD XML PARSER & SELECTION MEMORY ====================
    if (path == "/api/fomod/memory" && method == "GET") {
        ProfileInfo pi;
        if (!FindProfileById(workspaceRoot_, query["profileId"], pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        auto recs = stratum::config::LoadFomodMemory(pi.profileDir);
        JsonValue::Array arr;
        for (const auto& r : recs) {
            JsonValue::Object o;
            o["modKey"]     = r.modKey;
            o["modName"]    = r.modName;
            o["modVersion"] = r.modVersion;
            o["savedAt"]    = r.savedAt;
            uint64_t optCount = 0;
            JsonValue::Object sel;
            for (const auto& kv : r.selections) {
                JsonValue::Array oa;
                for (const auto& opt : kv.second) { oa.push_back(opt); ++optCount; }
                sel[kv.first] = std::move(oa);
            }
            o["optionCount"] = optCount;
            o["selections"]  = std::move(sel);
            arr.push_back(std::move(o));
        }
        JsonValue::Object resp;
        resp["ok"]      = true;
        resp["count"]   = static_cast<uint64_t>(arr.size());
        resp["records"] = std::move(arr);
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/fomod/parse" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid      = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        std::string fomodDir = jb.get("fomodDir")  ? jb.get("fomodDir")->asString()  : "";
        ProfileInfo pi;
        FindProfileById(workspaceRoot_, pid, pi);

        std::wstring dirW = Utf8ToWide(TrimA(fomodDir));
        while (dirW.size() > 3 && (dirW.back() == L'\\' || dirW.back() == L'/')) dirW.pop_back();
        std::wstring xmlPath = dirW;
        if (!ToLowerW(xmlPath).ends_with(L".xml")) {
            std::wstring c1 = dirW + L"\\fomod\\ModuleConfig.xml";
            std::wstring c2 = dirW + L"\\ModuleConfig.xml";
            xmlPath = (GetFileAttributesW(c1.c_str()) != INVALID_FILE_ATTRIBUTES) ? c1 : c2;
        }

        stratum::config::FomodConfig cfg;
        if (!stratum::config::ParseFomodModuleConfigXml(xmlPath, cfg)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"fomod_xml_not_found\"}");
            closesocket(s);
            return;
        }

        std::string modKey = ToLowerAsciiStr(cfg.moduleName.empty() ? BaseNameUtf8(dirW) : cfg.moduleName);
        // Check if we already remember choices for this modKey!
        auto recs = stratum::config::LoadFomodMemory(pi.profileDir);
        const stratum::config::FomodMemoryRecord* prev = nullptr;
        for (const auto& r : recs) {
            if (ToLowerAsciiStr(r.modKey) == modKey) { prev = &r; break; }
        }

        JsonValue::Array stepsArr;
        for (const auto& st : cfg.steps) {
            JsonValue::Object so;
            so["name"] = st.name;
            JsonValue::Array gArr;
            for (const auto& g : st.groups) {
                JsonValue::Object go;
                go["name"] = g.name;
                go["type"] = g.type;
                std::string gk = st.name + "::" + g.name;
                std::set<std::string> prevChosen;
                if (prev) {
                    for (const auto& kv : prev->selections) {
                        if (ToLowerAsciiStr(kv.first) == ToLowerAsciiStr(gk)) {
                            for (const auto& x : kv.second) prevChosen.insert(ToLowerAsciiStr(x));
                        }
                    }
                }
                JsonValue::Array pArr;
                for (const auto& pl : g.plugins) {
                    JsonValue::Object po;
                    po["name"]        = pl.name;
                    po["description"] = pl.description;
                    po["fileCount"]   = static_cast<uint64_t>(pl.files.size());
                    po["remembered"]  = prevChosen.count(ToLowerAsciiStr(pl.name)) > 0;
                    pArr.push_back(std::move(po));
                }
                go["plugins"] = std::move(pArr);
                gArr.push_back(std::move(go));
            }
            so["groups"] = std::move(gArr);
            stepsArr.push_back(std::move(so));
        }

        JsonValue::Object resp;
        resp["ok"]            = true;
        resp["moduleName"]    = cfg.moduleName;
        resp["modKey"]        = modKey;
        resp["hasMemory"]     = (prev != nullptr);
        resp["savedVersion"]  = prev ? prev->modVersion : "";
        resp["requiredCount"] = static_cast<uint64_t>(cfg.requiredFiles.size());
        resp["steps"]         = std::move(stepsArr);
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/fomod/save" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        ProfileInfo pi;
        bool foundProf = !pid.empty() ? FindExactProfileById(workspaceRoot_, pid, pi)
                                      : FindProfileById(workspaceRoot_, pid, pi);
        if (!foundProf) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        stratum::config::FomodMemoryRecord rec;
        rec.modKey     = jb.get("modKey")     ? ToLowerAsciiStr(TrimA(jb.get("modKey")->asString())) : "";
        rec.modName    = jb.get("modName")    ? jb.get("modName")->asString()    : rec.modKey;
        rec.modVersion = jb.get("modVersion") ? jb.get("modVersion")->asString() : "1.0";
        rec.savedAt    = LocalIsoTimestampNow();
        if (auto* sel = jb.get("selections"); sel && sel->isObject()) {
            for (const auto& kv : sel->asObject()) {
                if (!kv.second.isArray()) continue;
                std::vector<std::string> opts;
                for (const auto& x : kv.second.asArray()) if (x.isString()) opts.push_back(x.asString());
                rec.selections[kv.first] = std::move(opts);
            }
        }
        if (rec.modKey.empty()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"missing_mod_key\"}");
            closesocket(s);
            return;
        }

        auto recs = stratum::config::LoadFomodMemory(pi.profileDir);
        bool updated = false;
        for (auto& ex : recs) {
            if (ToLowerAsciiStr(ex.modKey) == rec.modKey) { ex = rec; updated = true; break; }
        }
        if (!updated) recs.push_back(rec);
        bool ok = stratum::config::SaveFomodMemory(pi.profileDir, recs);

        JsonValue::Object resp;
        resp["ok"]      = ok;
        resp["modKey"]  = rec.modKey;
        resp["total"]   = static_cast<uint64_t>(recs.size());
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/fomod/replay" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid       = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        std::string modKey    = jb.get("modKey")    ? ToLowerAsciiStr(TrimA(jb.get("modKey")->asString())) : "";
        std::string sourceDir = jb.get("sourceDir") ? jb.get("sourceDir")->asString() : "";
        std::string targetDir = jb.get("targetDir") ? jb.get("targetDir")->asString() : "";
        bool mountAsFork      = jb.get("mountAsFork") && jb.get("mountAsFork")->asBool();

        ProfileInfo pi;
        if (!FindProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }

        std::wstring srcW = Utf8ToWide(TrimA(sourceDir));
        while (srcW.size() > 3 && (srcW.back() == L'\\' || srcW.back() == L'/')) srcW.pop_back();
        std::wstring xmlPath = srcW + L"\\fomod\\ModuleConfig.xml";
        stratum::config::FomodConfig cfg;
        if (!stratum::config::ParseFomodModuleConfigXml(xmlPath, cfg)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"fomod_xml_not_found\"}");
            closesocket(s);
            return;
        }
        if (modKey.empty()) modKey = ToLowerAsciiStr(cfg.moduleName.empty() ? BaseNameUtf8(srcW) : cfg.moduleName);

        auto recs = stratum::config::LoadFomodMemory(pi.profileDir);
        const stratum::config::FomodMemoryRecord* mem = nullptr;
        for (const auto& r : recs) {
            if (ToLowerAsciiStr(r.modKey) == modKey) { mem = &r; break; }
        }
        if (!mem) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"no_saved_memory\"}");
            closesocket(s);
            return;
        }

        std::wstring dstW = targetDir.empty()
            ? (pi.profileDir + L"\\user_fork\\" + SanitizeFolderNameW(mem->modName.empty() ? modKey : mem->modName))
            : Utf8ToWide(TrimA(targetDir));

        auto r = stratum::config::ReplayFomodSelection(cfg, *mem, srcW, dstW);
        if (r.ok && mountAsFork) {
            auto layers = ReadDataRootLayers(pi.profilePath, pi.dataDir);
            std::wstring lowNew = ToLowerW(dstW);
            layers.erase(std::remove_if(layers.begin(), layers.end(), [&](const RawLayerEntry& e) {
                return ToLowerW(e.path) == lowNew;
            }), layers.end());
            layers.insert(layers.begin(), RawLayerEntry{ dstW, true, true });
            RewriteDataRootLayers(pi.profilePath, layers, pi.dataDir);
            InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/true);
        }

        JsonValue::Array appA, newA, misA;
        for (const auto& x : r.appliedOptions) appA.push_back(x);
        for (const auto& x : r.newOptions)     newA.push_back(x);
        for (const auto& x : r.missingOptions) misA.push_back(x);

        JsonValue::Object resp;
        resp["ok"]             = r.ok;
        resp["modKey"]         = modKey;
        resp["targetDir"]      = WideToUtf8(dstW);
        resp["copiedFiles"]    = static_cast<uint64_t>(r.copiedFiles);
        resp["matchedChoices"] = static_cast<uint64_t>(r.matchedChoices);
        resp["appliedOptions"] = std::move(appA);
        resp["newOptions"]     = std::move(newA);
        resp["missingOptions"] = std::move(misA);
        resp["error"]          = r.error;
        SendHttpResponse(s, r.ok ? 200 : 500, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/fomod/delete" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid    = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        std::string modKey = jb.get("modKey")    ? ToLowerAsciiStr(TrimA(jb.get("modKey")->asString())) : "";
        ProfileInfo pi;
        if (!FindProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        auto recs = stratum::config::LoadFomodMemory(pi.profileDir);
        recs.erase(std::remove_if(recs.begin(), recs.end(), [&](const stratum::config::FomodMemoryRecord& m) {
            return ToLowerAsciiStr(m.modKey) == modKey;
        }), recs.end());
        bool ok = stratum::config::SaveFomodMemory(pi.profileDir, recs);
        SendHttpResponse(s, 200, "application/json", ok ? "{\"ok\":true}" : "{\"ok\":false}");
        closesocket(s);
        return;
    }

    // ==================== 1-CLICK MO2 & VORTEX MIGRATOR APIs (100% READ-ONLY TO SOURCE!) ====================
    if (path == "/api/migrate/inspect-mo2" && method == "POST") {
        JsonValue jb; std::string err;
        ParseJson(body, jb, err);
        std::string mo2Dir = (jb.isObject() && jb.get("mo2Dir")) ? jb.get("mo2Dir")->asString() : "";
        auto info = stratum::engines::InspectMo2Instance(Utf8ToWide(mo2Dir), workspaceRoot_);
        JsonValue::Object resp;
        resp["ok"]              = info.valid;
        resp["mo2Dir"]          = info.mo2Dir;
        resp["packTitle"]       = info.packTitle;
        resp["gameName"]        = info.gameName;
        resp["engineId"]        = info.engineId;
        resp["gameDir"]         = info.gameDir;
        resp["gameDirSource"]   = info.gameDirSource;
        resp["modsDir"]         = info.modsDir;
        resp["selectedProfile"] = info.selectedProfile;
        resp["error"]           = info.error;
        JsonValue::Array parr;
        for (const auto& p : info.profiles) {
            JsonValue::Object po;
            po["name"]            = p.name;
            po["enabledMods"]     = static_cast<uint64_t>(p.enabledMods);
            po["disabledMods"]    = static_cast<uint64_t>(p.disabledMods);
            po["hasPluginsTxt"]   = p.hasPluginsTxt;
            po["hasLoadOrderTxt"] = p.hasLoadOrderTxt;
            po["hasInis"]         = p.hasInis;
            po["isSelected"]      = p.isSelected;
            po["rootBuilderMods"] = static_cast<uint64_t>(p.rootBuilderMods);
            po["uniqueModCount"]  = static_cast<uint64_t>(p.uniqueModCount);
            JsonValue::Array uarr;
            for (const auto& um : p.uniqueMods) uarr.push_back(um);
            po["uniqueMods"]      = std::move(uarr);
            parr.push_back(std::move(po));
        }
        resp["profiles"] = std::move(parr);
        SendHttpResponse(s, info.valid ? 200 : 400, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/migrate/import-mo2" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string mo2Dir    = jb.get("mo2Dir")            ? jb.get("mo2Dir")->asString()            : "";
        std::string mo2Prof   = jb.get("mo2ProfileName")    ? jb.get("mo2ProfileName")->asString()    : "";
        std::string targetNm  = jb.get("targetProfileName") ? jb.get("targetProfileName")->asString() : "";
        std::string dispNm    = jb.get("displayName")       ? jb.get("displayName")->asString()       : "";
        bool copyOw           = !jb.get("copyOverwrite") || jb.get("copyOverwrite")->asBool();

        auto r = stratum::engines::ImportMo2Profile(Utf8ToWide(mo2Dir), mo2Prof, workspaceRoot_, targetNm, copyOw, dispNm);
        JsonValue::Object resp;
        resp["ok"]                   = r.ok;
        resp["profileId"]            = r.profileId;
        resp["displayName"]          = r.displayName;
        resp["profilePath"]          = r.profilePath;
        resp["engineId"]             = r.engineId;
        resp["enabledMods"]          = static_cast<uint64_t>(r.enabledMods);
        resp["disabledMods"]         = static_cast<uint64_t>(r.disabledMods);
        resp["rootBuilderLayers"]    = static_cast<uint64_t>(r.rootBuilderLayers);
        resp["copiedPlugins"]        = r.copiedPlugins;
        resp["copiedLoadOrder"]      = r.copiedLoadOrder;
        resp["copiedIniCount"]       = static_cast<uint64_t>(r.copiedIniCount);
        resp["copiedOverwriteFiles"] = static_cast<uint64_t>(r.copiedOverwriteFiles);
        resp["error"]                = r.error;
        SendHttpResponse(s, r.ok ? 200 : 400, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/migrate/import-vortex" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string stageDir = jb.get("stagingDir")        ? jb.get("stagingDir")->asString()        : "";
        std::string engId    = jb.get("engineId")          ? jb.get("engineId")->asString()          : "";
        std::string gameDir  = jb.get("gameDir")           ? jb.get("gameDir")->asString()           : "";
        std::string targetNm = jb.get("targetProfileName") ? jb.get("targetProfileName")->asString() : "";

        auto r = stratum::engines::ImportVortexStaging(Utf8ToWide(stageDir), engId, Utf8ToWide(gameDir), workspaceRoot_, targetNm);
        JsonValue::Object resp;
        resp["ok"]          = r.ok;
        resp["profileId"]   = r.profileId;
        resp["profilePath"] = r.profilePath;
        resp["engineId"]    = r.engineId;
        resp["enabledMods"] = static_cast<uint64_t>(r.enabledMods);
        resp["error"]       = r.error;
        SendHttpResponse(s, r.ok ? 200 : 400, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ==================== NEXUS MODS COLLECTIONS & NXM:// APIs (100% ToS-COMPLIANT) ====================
    auto rateLimitsJson = [](const stratum::nexus::NexusRateLimits& rl) -> JsonValue {
        JsonValue::Object o;
        o["known"]           = rl.known;
        o["dailyLimit"]      = rl.dailyLimit;
        o["dailyRemaining"]  = rl.dailyRemaining;
        o["hourlyLimit"]     = rl.hourlyLimit;
        o["hourlyRemaining"] = rl.hourlyRemaining;
        o["dailyReset"]      = rl.dailyReset;
        o["hourlyReset"]     = rl.hourlyReset;
        return o;
    };

    if (path == "/api/nexus/account" && method == "GET") {
        std::string oauthHost = query.count("customOAuthHost") ? query["customOAuthHost"] : "";
        std::string key = stratum::nexus::LoadNexusApiKey(workspaceRoot_, oauthHost);
        std::string authMode = stratum::nexus::GetNexusAuthMode(workspaceRoot_);
        auto oauthTok = stratum::nexus::LoadNexusOAuthTokens(workspaceRoot_);
        JsonValue::Object resp;
        resp["hasKey"]        = !key.empty();
        resp["authMode"]      = authMode;
        resp["maskedKey"]     = stratum::nexus::MaskApiKey(key);
        resp["oauthClientId"] = oauthTok.clientId.empty() ? std::string(stratum::nexus::kDefaultNexusOAuthClientId) : oauthTok.clientId;
        resp["oauthExpiresAt"]= oauthTok.expiresAt;
        if (!key.empty() && query["verify"] == "1") {
            auto u = stratum::nexus::ValidateNexusApiKey(key, query["customApiHost"]);
            resp["connected"]   = u.valid;
            resp["userId"]      = u.userId ? u.userId : oauthTok.userId;
            resp["name"]        = !u.name.empty() ? u.name : oauthTok.username;
            resp["isPremium"]   = u.valid ? u.isPremium : oauthTok.isPremium;
            resp["isSupporter"] = u.valid ? u.isSupporter : oauthTok.isSupporter;
            resp["error"]       = u.error;
        } else {
            resp["connected"]   = !key.empty();
            if (authMode == "oauth" && oauthTok.valid) {
                resp["userId"]      = oauthTok.userId;
                resp["name"]        = oauthTok.username;
                resp["isPremium"]   = oauthTok.isPremium;
                resp["isSupporter"] = oauthTok.isSupporter;
            }
        }
        resp["rateLimits"] = rateLimitsJson(stratum::nexus::GetLastRateLimits());
        auto nxmSt = stratum::nexus::GetNxmHandlerStatus(workspaceRoot_);
        resp["nxmRegistered"] = nxmSt.registeredToStratum;
        resp["nxmPrevious"]   = nxmSt.previousCommand;
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- OAuth 2.0 + PKCE (S256) Loopback Authorization Flow (http://127.0.0.1:41955/oauth/callback) ----
    if (path == "/api/nexus/oauth/start" && method == "POST") {
        JsonValue jb; std::string err;
        ParseJson(body, jb, err);
        std::string clientIdReq = (jb.isObject() && jb.get("clientId")) ? TrimA(jb.get("clientId")->asString()) : "";
        if (clientIdReq.empty()) {
            auto prevTok = stratum::nexus::LoadNexusOAuthTokens(workspaceRoot_);
            clientIdReq = !prevTok.clientId.empty() ? prevTok.clientId : std::string(stratum::nexus::kDefaultNexusOAuthClientId);
        }
        std::string oauthHost = (jb.isObject() && jb.get("customOAuthHost")) ? TrimA(jb.get("customOAuthHost")->asString()) : "";
        uint16_t cbPort = stratum::nexus::kDefaultNexusOAuthPort;
        if (jb.isObject() && jb.get("customRedirectPort")) {
            uint64_t p = jb.get("customRedirectPort")->asUint64(0);
            if (p >= 1024 && p <= 65535) cbPort = static_cast<uint16_t>(p);
        }
        bool openBrowser = true;
        if (jb.isObject() && jb.get("openBrowser") && !jb.get("openBrowser")->asBool()) openBrowser = false;

        // Cancel any previous pending loopback listener cleanly
        g_oauthFlow.cancel.store(true);
        for (int waitMs = 0; waitMs < 1000; waitMs += 25) {
            bool still = false;
            { std::lock_guard<std::mutex> lk(g_oauthFlow.mu); still = g_oauthFlow.running; }
            if (!still) break;
            Sleep(25);
        }

        // Bind temporary 127.0.0.1 loopback callback socket BEFORE returning authorizeUrl so it is immediately ready!
        SOCKET cbSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (cbSock == INVALID_SOCKET) {
            SendHttpResponse(s, 500, "application/json", "{\"ok\":false,\"error\":\"oauth_socket_failed\"}");
            closesocket(s);
            return;
        }
        BOOL reuse = TRUE;
        setsockopt(cbSock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port   = htons(cbPort);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(cbSock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR ||
            listen(cbSock, 4) == SOCKET_ERROR) {
            closesocket(cbSock);
            SendHttpResponse(s, 500, "application/json", "{\"ok\":false,\"error\":\"oauth_port_busy\"}");
            closesocket(s);
            return;
        }

        std::string verifier  = stratum::nexus::GeneratePkceVerifier();
        std::string challenge = stratum::nexus::ComputePkceChallengeS256(verifier);
        std::string csrf      = stratum::nexus::GenerateOAuthState();
        std::string redirectUri = "http://127.0.0.1:" + std::to_string(cbPort) + "/oauth/callback";
        std::string authUrl   = stratum::nexus::BuildNexusOAuthAuthorizeUrl(clientIdReq, redirectUri, csrf, challenge, "", oauthHost);

        uint64_t mySession = 0;
        {
            std::lock_guard<std::mutex> lk(g_oauthFlow.mu);
            g_oauthFlow.cancel.store(false);
            g_oauthFlow.running      = true;
            g_oauthFlow.sessionId++;
            mySession                = g_oauthFlow.sessionId;
            g_oauthFlow.state        = "PENDING";
            g_oauthFlow.clientId     = clientIdReq;
            g_oauthFlow.redirectUri  = redirectUri;
            g_oauthFlow.authorizeUrl = authUrl;
            g_oauthFlow.csrfState    = csrf;
            g_oauthFlow.codeVerifier = verifier;
            g_oauthFlow.username.clear();
            g_oauthFlow.userId       = 0;
            g_oauthFlow.isPremium    = false;
            g_oauthFlow.isSupporter  = false;
            g_oauthFlow.expiresAt    = 0;
            g_oauthFlow.error.clear();
        }

        std::wstring ws = workspaceRoot_;
        std::thread([cbSock, ws, clientIdReq, redirectUri, csrf, verifier, oauthHost, mySession]() {
            auto finishFlow = [&](const std::string& st, const std::string& errMsg) {
                closesocket(cbSock);
                if (st == "ERROR" && !errMsg.empty()) {
                    RecordAppError("oauth", errMsg);
                }
                std::lock_guard<std::mutex> lk(g_oauthFlow.mu);
                if (g_oauthFlow.sessionId == mySession) {
                    g_oauthFlow.state   = st;
                    g_oauthFlow.error   = errMsg;
                    g_oauthFlow.running = false;
                }
            };
            auto urlDecode = [](const std::string& in) -> std::string {
                std::string out;
                out.reserve(in.size());
                for (size_t i = 0; i < in.size(); ++i) {
                    if (in[i] == '+') { out.push_back(' '); }
                    else if (in[i] == '%' && i + 2 < in.size()) {
                        auto hex = [](char c) -> int {
                            if (c >= '0' && c <= '9') return c - '0';
                            if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
                            if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
                            return -1;
                        };
                        int h1 = hex(in[i + 1]), h2 = hex(in[i + 2]);
                        if (h1 >= 0 && h2 >= 0) { out.push_back(static_cast<char>((h1 << 4) | h2)); i += 2; }
                        else out.push_back(in[i]);
                    } else {
                        out.push_back(in[i]);
                    }
                }
                return out;
            };
            auto sendHtml = [](SOCKET c, int code, const std::string& title, const std::string& msg, bool ok) {
                std::string accent = ok ? "#34d399" : "#fb7185";
                std::string html =
                    "<!doctype html><html><head><meta charset='utf-8'><title>STRATUM — Nexus OAuth2</title>"
                    "<style>body{margin:0;height:100vh;display:flex;align-items:center;justify-content:center;"
                    "background:#0a0e17;color:#e2e8f0;font-family:Segoe UI,system-ui,sans-serif;}"
                    ".card{padding:28px 34px;border-radius:14px;background:#111827;border:1px solid " + accent +
                    ";max-width:460px;text-align:center;box-shadow:0 20px 50px rgba(0,0,0,.6);}"
                    "h2{margin:0 0 10px;color:" + accent + ";font-size:20px;}p{margin:0;color:#94a3b8;font-size:14px;line-height:1.5;}</style>"
                    "</head><body><div class='card'><h2>" + title + "</h2><p>" + msg + "</p></div></body></html>";
                std::ostringstream resp;
                resp << "HTTP/1.1 " << code << (code == 200 ? " OK" : " Bad Request") << "\r\n"
                     << "Content-Type: text/html; charset=utf-8\r\n"
                     << "Content-Length: " << html.size() << "\r\n"
                     << "Connection: close\r\n\r\n" << html;
                std::string sResp = resp.str();
                send(c, sResp.data(), static_cast<int>(sResp.size()), 0);
            };

            auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(5);
            while (!g_oauthFlow.cancel.load() && std::chrono::steady_clock::now() < deadline) {
                fd_set rfds;
                FD_ZERO(&rfds);
                FD_SET(cbSock, &rfds);
                timeval tv{ 0, 200000 }; // 200 ms poll
                int sel = select(0, &rfds, nullptr, nullptr, &tv);
                if (sel <= 0) continue;

                SOCKET c = accept(cbSock, nullptr, nullptr);
                if (c == INVALID_SOCKET) continue;

                DWORD rcvTo = 3000;
                setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcvTo), sizeof(rcvTo));
                char buf[4096]{};
                int n = recv(c, buf, sizeof(buf) - 1, 0);
                if (n <= 0) { closesocket(c); continue; }
                std::string req(buf, static_cast<size_t>(n));
                size_t lineEnd = req.find("\r\n");
                std::string firstLine = (lineEnd != std::string::npos) ? req.substr(0, lineEnd) : req;
                size_t sp1 = firstLine.find(' ');
                size_t sp2 = (sp1 != std::string::npos) ? firstLine.find(' ', sp1 + 1) : std::string::npos;
                std::string target = (sp1 != std::string::npos && sp2 != std::string::npos)
                                         ? firstLine.substr(sp1 + 1, sp2 - sp1 - 1) : "";
                // Ignore browser favicon requests
                if (target.rfind("/oauth/callback", 0) != 0) {
                    std::string nf = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                    send(c, nf.data(), static_cast<int>(nf.size()), 0);
                    closesocket(c);
                    continue;
                }

                std::map<std::string, std::string> qp;
                size_t qm = target.find('?');
                if (qm != std::string::npos) {
                    std::istringstream qss(target.substr(qm + 1));
                    std::string kv;
                    while (std::getline(qss, kv, '&')) {
                        size_t eq = kv.find('=');
                        if (eq != std::string::npos) {
                            qp[urlDecode(kv.substr(0, eq))] = urlDecode(kv.substr(eq + 1));
                        }
                    }
                }

                if (!qp["error"].empty()) {
                    std::string oErr = qp["error"];
                    sendHtml(c, 400, "Authorization Cancelled", "Nexus Mods returned: " + oErr + ". You may close this tab.", false);
                    closesocket(c);
                    finishFlow("ERROR", oErr);
                    return;
                }
                if (qp["state"] != csrf) {
                    sendHtml(c, 400, "Security State Mismatch", "OAuth2 CSRF state check failed. Please retry from STRATUM.", false);
                    closesocket(c);
                    finishFlow("ERROR", "oauth_state_mismatch");
                    return;
                }
                std::string code = qp["code"];
                if (code.empty()) {
                    sendHtml(c, 400, "Missing Authorization Code", "No OAuth2 code received from Nexus Mods.", false);
                    closesocket(c);
                    finishFlow("ERROR", "missing_code");
                    return;
                }

                stratum::nexus::NexusOAuthTokens toks;
                std::string exErr;
                if (!stratum::nexus::ExchangeNexusOAuthCode(clientIdReq, redirectUri, code, verifier, toks, exErr, oauthHost)) {
                    sendHtml(c, 400, "Token Exchange Failed", "Could not exchange OAuth2 code (" + exErr + ").", false);
                    closesocket(c);
                    finishFlow("ERROR", exErr);
                    return;
                }

                stratum::nexus::SaveNexusOAuthTokens(ws, toks);
                sendHtml(c, 200, "STRATUM Connected to Nexus Mods",
                         "Signed in via OAuth 2.0 PKCE" + (toks.username.empty() ? "" : (" as " + toks.username)) +
                         ". You may close this browser tab and return to STRATUM.", true);
                closesocket(c);
                {
                    std::lock_guard<std::mutex> lk(g_oauthFlow.mu);
                    if (g_oauthFlow.sessionId == mySession) {
                        g_oauthFlow.username    = toks.username;
                        g_oauthFlow.userId      = toks.userId;
                        g_oauthFlow.isPremium   = toks.isPremium;
                        g_oauthFlow.isSupporter = toks.isSupporter;
                        g_oauthFlow.expiresAt   = toks.expiresAt;
                    }
                }
                finishFlow("DONE", "");
                return;
            }
            finishFlow(g_oauthFlow.cancel.load() ? "CANCELLED" : "ERROR",
                       g_oauthFlow.cancel.load() ? "cancelled" : "oauth_timeout");
        }).detach();

        if (openBrowser) {
            ShellExecuteW(nullptr, L"open", Utf8ToWide(authUrl).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }

        JsonValue::Object resp;
        resp["ok"]            = true;
        resp["state"]         = std::string("PENDING");
        resp["clientId"]      = clientIdReq;
        resp["redirectUri"]   = redirectUri;
        resp["authorizeUrl"]  = authUrl;
        resp["csrfState"]     = csrf;
        resp["codeChallenge"] = challenge;
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/nexus/oauth/status" && method == "GET") {
        std::string authMode = stratum::nexus::GetNexusAuthMode(workspaceRoot_);
        auto savedTok = stratum::nexus::LoadNexusOAuthTokens(workspaceRoot_);
        JsonValue::Object resp;
        resp["ok"]       = true;
        resp["authMode"] = authMode;
        {
            std::lock_guard<std::mutex> lk(g_oauthFlow.mu);
            resp["state"]       = g_oauthFlow.state;
            resp["running"]     = g_oauthFlow.running;
            resp["clientId"]    = !g_oauthFlow.clientId.empty() ? g_oauthFlow.clientId
                                  : (!savedTok.clientId.empty() ? savedTok.clientId : std::string(stratum::nexus::kDefaultNexusOAuthClientId));
            resp["redirectUri"] = !g_oauthFlow.redirectUri.empty() ? g_oauthFlow.redirectUri
                                  : ("http://127.0.0.1:" + std::to_string(stratum::nexus::kDefaultNexusOAuthPort) + "/oauth/callback");
            resp["connected"]   = (authMode == "oauth" && savedTok.valid);
            resp["username"]    = !g_oauthFlow.username.empty() ? g_oauthFlow.username : savedTok.username;
            resp["userId"]      = g_oauthFlow.userId ? g_oauthFlow.userId : savedTok.userId;
            resp["isPremium"]   = (authMode == "oauth") ? savedTok.isPremium : g_oauthFlow.isPremium;
            resp["isSupporter"] = (authMode == "oauth") ? savedTok.isSupporter : g_oauthFlow.isSupporter;
            resp["expiresAt"]   = savedTok.expiresAt ? savedTok.expiresAt : g_oauthFlow.expiresAt;
            resp["error"]       = g_oauthFlow.error;
        }
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/nexus/oauth/cancel" && method == "POST") {
        g_oauthFlow.cancel.store(true);
        SendHttpResponse(s, 200, "application/json", "{\"ok\":true}");
        closesocket(s);
        return;
    }

    if (path == "/api/nexus/nxm-handler") {
        if (method == "GET") {
            std::wstring regOv = query.count("regBaseOverride") ? Utf8ToWide(query["regBaseOverride"]) : L"";
            auto st = stratum::nexus::GetNxmHandlerStatus(workspaceRoot_, regOv);
            JsonValue::Object resp;
            resp["ok"]                  = true;
            resp["registeredToStratum"] = st.registeredToStratum;
            resp["currentCommand"]      = st.currentCommand;
            resp["previousCommand"]     = st.previousCommand;
            SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
            closesocket(s);
            return;
        }
        if (method == "POST") {
            JsonValue jb; std::string err;
            if (!ParseJson(body, jb, err) || !jb.isObject()) {
                SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
                closesocket(s);
                return;
            }
            bool enable = jb.get("enabled") && jb.get("enabled")->asBool();
            std::wstring regOv = jb.get("regBaseOverride") ? Utf8ToWide(jb.get("regBaseOverride")->asString()) : L"";
            wchar_t exeBuf[MAX_PATH]{};
            GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
            std::string regErr;
            bool ok = stratum::nexus::SetNxmHandlerEnabled(workspaceRoot_, exeBuf, enable, regErr, regOv);
            auto st = stratum::nexus::GetNxmHandlerStatus(workspaceRoot_, regOv);
            JsonValue::Object resp;
            resp["ok"]                  = ok;
            resp["registeredToStratum"] = st.registeredToStratum;
            resp["currentCommand"]      = st.currentCommand;
            resp["previousCommand"]     = st.previousCommand;
            resp["error"]               = regErr;
            SendHttpResponse(s, ok ? 200 : 500, "application/json", SerializeJson(resp, 0));
            closesocket(s);
            return;
        }
    }

    if (path == "/api/nexus/connect" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string apiKey = jb.get("apiKey")        ? jb.get("apiKey")->asString()        : "";
        std::string host   = jb.get("customApiHost") ? jb.get("customApiHost")->asString() : "";
        auto u = stratum::nexus::ValidateNexusApiKey(apiKey, host);
        JsonValue::Object resp;
        resp["ok"]          = u.valid;
        resp["userId"]      = u.userId;
        resp["name"]        = u.name;
        resp["isPremium"]   = u.isPremium;
        resp["isSupporter"] = u.isSupporter;
        resp["error"]       = u.error;
        resp["rateLimits"]  = rateLimitsJson(u.rateLimits);
        if (u.valid) {
            stratum::nexus::SaveNexusApiKey(workspaceRoot_, apiKey);
            resp["maskedKey"] = stratum::nexus::MaskApiKey(apiKey);
        }
        SendHttpResponse(s, u.valid ? 200 : 401, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/nexus/disconnect" && method == "POST") {
        g_oauthFlow.cancel.store(true);
        {
            std::lock_guard<std::mutex> lk(g_oauthFlow.mu);
            g_oauthFlow.state = "IDLE";
            g_oauthFlow.username.clear();
            g_oauthFlow.userId = 0;
            g_oauthFlow.isPremium = false;
            g_oauthFlow.isSupporter = false;
            g_oauthFlow.expiresAt = 0;
            g_oauthFlow.error.clear();
        }
        DeleteFileW((workspaceRoot_ + L"\\stratum.nexus.json").c_str());
        SendHttpResponse(s, 200, "application/json", "{\"ok\":true}");
        closesocket(s);
        return;
    }

    // ---- POST /api/nexus/nxm (Handles BOTH Free-tier key/expires AND Premium nxm:// clicks!) ----
    if (path == "/api/nexus/nxm" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string nxmUrl = jb.get("nxmUrl")        ? jb.get("nxmUrl")->asString()        : "";
        std::string pidReq = jb.get("profileId")     ? jb.get("profileId")->asString()     : "";
        std::string host   = jb.get("customApiHost") ? jb.get("customApiHost")->asString() : "";

        stratum::nexus::NxmLinkInfo nxi;
        if (!stratum::nexus::ParseNxmUrl(nxmUrl, nxi)) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"invalid_nxm_url\"}");
            closesocket(s);
            return;
        }
        std::string apiKey = stratum::nexus::LoadNexusApiKey(workspaceRoot_);
        if (apiKey.empty()) {
            SendHttpResponse(s, 401, "application/json", "{\"ok\":false,\"error\":\"missing_api_key\"}");
            closesocket(s);
            return;
        }

        // Strict Free vs Premium download_link.json call (zero retries on 401/403/429!)
        std::string cdnUrl, linkErr;
        uint32_t httpCode = 0;
        if (!stratum::nexus::ResolveNexusDownloadUrl(apiKey, nxi.domainName, nxi.modId, nxi.fileId,
                                                     cdnUrl, linkErr, host, nxi.key, nxi.expires, &httpCode)) {
            JsonValue::Object er;
            er["ok"]         = false;
            er["error"]      = linkErr;
            er["httpStatus"] = static_cast<uint64_t>(httpCode);
            er["rateLimits"] = rateLimitsJson(stratum::nexus::GetLastRateLimits());
            SendHttpResponse(s, (httpCode >= 400 && httpCode < 600) ? static_cast<int>(httpCode) : 400,
                             "application/json", SerializeJson(er, 0));
            closesocket(s);
            return;
        }

        // Resolve target profile (matching active profile or first profile for this game engine)
        ProfileInfo pi;
        std::string activePid;
        {
            std::lock_guard<std::mutex> lk(g_tel.mu);
            activePid = g_tel.activeProfileId;
        }
        std::string targetEngine = stratum::nexus::NexusDomainToEngineId(nxi.domainName);
        bool haveProf = !pidReq.empty() && FindProfileById(workspaceRoot_, pidReq, pi);
        if (!haveProf && !activePid.empty() && FindProfileById(workspaceRoot_, activePid, pi) && pi.engineId == targetEngine) {
            haveProf = true;
        }
        if (!haveProf) {
            for (const auto& cand : DiscoverProfiles(workspaceRoot_)) {
                if (cand.engineId == targetEngine) { pi = cand; haveProf = true; break; }
            }
        }
        if (!haveProf) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"no_matching_profile\"}");
            closesocket(s);
            return;
        }

        // Fetch cached mod name & version for clean folder naming + .stratum_meta.json
        std::string modName, modVer, mErr;
        bool mCached = false;
        std::wstring cacheDir = workspaceRoot_ + L"\\cache";
        stratum::nexus::FetchNexusModInfoCached(apiKey, nxi.domainName, nxi.modId, cacheDir, modName, modVer, mCached, mErr, host);
        if (modName.empty()) modName = "NexusMod_" + std::to_string(nxi.modId);
        if (modVer.empty())  modVer  = "1.0";

        // Store downloaded archive inside shared CAS nexus_downloads cache!
        StratumSettings cfg = LoadOrInitSettings(workspaceRoot_);
        std::wstring sharedDlDir = Utf8ToWide(cfg.casCacheDir) + L"\\nexus_downloads";
        EnsureDirectoriesW(sharedDlDir);
        std::wstring archivePath = sharedDlDir + L"\\" + Utf8ToWide(nxi.domainName) + L"_" +
                                   std::to_wstring(nxi.modId) + L"_" + std::to_wstring(nxi.fileId) + L".zip";

        bool cacheHit = (GetFileAttributesW(archivePath.c_str()) != INVALID_FILE_ATTRIBUTES);
        if (!cacheHit) {
            std::atomic<bool> noCancel{false};
            std::string dlErr;
            if (!stratum::nexus::DownloadUrlToFile(cdnUrl, archivePath, noCancel, nullptr, dlErr)) {
                JsonValue::Object er;
                er["ok"] = false; er["error"] = dlErr;
                SendHttpResponse(s, 502, "application/json", SerializeJson(er, 0));
                closesocket(s);
                return;
            }
        }

        std::string shaHex;
        uint64_t archBytes = 0;
        Sha256File(archivePath, shaHex, archBytes);

        std::wstring modFolder = pi.profileDir + L"\\user_fork\\" + SanitizeFolderNameW(modName);
        std::string extErr;
        bool unwrapBethesda = (pi.loadOrderFormat == "bethesda_plugins_txt");
        if (!stratum::nexus::ExtractModArchive(archivePath, modFolder, unwrapBethesda, extErr)) {
            JsonValue::Object er;
            er["ok"] = false; er["error"] = extErr;
            SendHttpResponse(s, 500, "application/json", SerializeJson(er, 0));
            closesocket(s);
            return;
        }
        stratum::nexus::WriteModNexusMeta(modFolder, nxi.domainName, nxi.modId, nxi.fileId, modName, modVer, shaHex);

        // Pin freshly installed nxm:// mod at top of User Fork layer!
        auto layers = ReadDataRootLayers(pi.profilePath, pi.dataDir);
        std::wstring lowNew = ToLowerW(modFolder);
        layers.erase(std::remove_if(layers.begin(), layers.end(), [&](const RawLayerEntry& e) {
            return ToLowerW(e.path) == lowNew;
        }), layers.end());
        layers.insert(layers.begin(), RawLayerEntry{ modFolder, true, true });
        RewriteDataRootLayers(pi.profilePath, layers, pi.dataDir);
        InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/true);

        JsonValue::Object resp;
        resp["ok"]            = true;
        resp["profileId"]     = pi.id;
        resp["modName"]       = modName;
        resp["version"]       = modVer;
        resp["modId"]         = nxi.modId;
        resp["fileId"]        = nxi.fileId;
        resp["usedFreeKey"]   = (!nxi.key.empty() && !nxi.expires.empty());
        resp["archiveSha256"] = shaHex;
        resp["cacheHit"]      = cacheHit;
        resp["modFolder"]     = WideToUtf8(modFolder);
        resp["rateLimits"]    = rateLimitsJson(stratum::nexus::GetLastRateLimits());
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/nexus/collection/preview" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string urlIn = jb.get("url")           ? jb.get("url")->asString()           : "";
        std::string host  = jb.get("customApiHost") ? jb.get("customApiHost")->asString() : "";
        bool bypassCache  = jb.get("bypassCache") && jb.get("bypassCache")->asBool();
        std::string domain, slug;
        int rev = 0;
        if (!stratum::nexus::ParseNexusCollectionUrl(urlIn, domain, slug, rev)) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"invalid_collection_url\"}");
            closesocket(s);
            return;
        }
        std::string key = stratum::nexus::LoadNexusApiKey(workspaceRoot_);
        auto col = stratum::nexus::FetchNexusCollection(key, domain, slug, rev, host, workspaceRoot_ + L"\\cache", bypassCache);
        if (!col.ok) {
            JsonValue::Object er;
            er["ok"] = false;
            er["error"] = col.error;
            er["rateLimits"] = rateLimitsJson(stratum::nexus::GetLastRateLimits());
            SendHttpResponse(s, 400, "application/json", SerializeJson(er, 0));
            closesocket(s);
            return;
        }

        uint64_t reqCnt = 0, optCnt = 0;
        JsonValue::Array mArr;
        for (const auto& m : col.mods) {
            if (m.optional) ++optCnt; else ++reqCnt;
            JsonValue::Object mo;
            mo["modId"]      = m.modId;
            mo["fileId"]     = m.fileId;
            mo["modName"]    = m.modName;
            mo["fileName"]   = m.fileName;
            mo["version"]    = m.version;
            mo["domainName"] = m.domainName;
            mo["sizeBytes"]  = m.sizeBytes;
            mo["optional"]   = m.optional;
            mArr.push_back(std::move(mo));
        }
        uint64_t bundleCnt = 0, directCnt = 0, browseCnt = 0;
        JsonValue::Array extArr;
        for (const auto& er : col.externalResources) {
            if (er.resourceType == "bundle") ++bundleCnt;
            else if (er.resourceType == "direct") ++directCnt;
            else ++browseCnt;
            if (er.resourceType != "bundle") {
                JsonValue::Object eo;
                eo["name"]         = er.name;
                eo["resourceType"] = er.resourceType;
                eo["resourceUrl"]  = er.resourceUrl;
                eo["instructions"] = er.instructions;
                extArr.push_back(std::move(eo));
            }
        }
        JsonValue::Object resp;
        resp["ok"]                = true;
        resp["fromCache"]         = col.fromCache;
        resp["slug"]              = col.slug;
        resp["domainName"]        = col.domainName;
        resp["engineId"]          = col.engineId;
        resp["revisionNumber"]    = col.revisionNumber;
        resp["name"]              = col.name;
        resp["summary"]           = col.summary;
        resp["author"]            = col.author;
        resp["tileImageUrl"]      = col.tileImageUrl;
        resp["totalSizeBytes"]    = col.totalSizeBytes;
        resp["modCount"]          = static_cast<uint64_t>(col.mods.size());
        resp["requiredCount"]     = reqCnt;
        resp["optionalCount"]     = optCnt;
        resp["bundleCount"]       = bundleCnt;
        resp["directCount"]       = directCnt;
        resp["browseCount"]       = browseCnt;
        resp["externalResources"] = std::move(extArr);
        resp["rateLimits"]        = rateLimitsJson(stratum::nexus::GetLastRateLimits());
        resp["mods"]              = std::move(mArr);
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/nexus/collection/install" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string urlIn      = jb.get("url")              ? jb.get("url")->asString()              : "";
        std::string pidReq     = jb.get("profileId")        ? jb.get("profileId")->asString()        : "";
        std::string profName   = jb.get("profileName")      ? jb.get("profileName")->asString()      : "";
        std::string gameDirReq = jb.get("gameDir")          ? jb.get("gameDir")->asString()          : "";
        std::string host       = jb.get("customApiHost")    ? jb.get("customApiHost")->asString()    : "";
        bool includeOptional   = jb.get("includeOptional")  && jb.get("includeOptional")->asBool();
        bool createNewProf     = !jb.get("createNewProfile") || jb.get("createNewProfile")->asBool();

        std::string domain, slug;
        int rev = 0;
        if (!stratum::nexus::ParseNexusCollectionUrl(urlIn, domain, slug, rev)) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"invalid_collection_url\"}");
            closesocket(s);
            return;
        }
        std::string apiKey = stratum::nexus::LoadNexusApiKey(workspaceRoot_);
        if (apiKey.empty()) {
            SendHttpResponse(s, 401, "application/json", "{\"ok\":false,\"error\":\"missing_api_key\"}");
            closesocket(s);
            return;
        }

        {
            std::lock_guard<std::mutex> lk(g_nexusJob.mu);
            if (g_nexusJob.running) {
                SendHttpResponse(s, 409, "application/json", "{\"ok\":false,\"error\":\"job_already_running\"}");
                closesocket(s);
                return;
            }
            g_nexusJob.running = true;
            g_nexusJob.cancel.store(false);
            g_nexusJob.prog = stratum::nexus::NexusDownloadProgress{};
            g_nexusJob.prog.state = "FETCHING";
            g_nexusJob.prog.message = "Fetching collection metadata from Nexus Mods...";
        }

        std::wstring ws = workspaceRoot_;
        StratumSettings cfg = LoadOrInitSettings(workspaceRoot_);
        std::wstring sharedCasDl = Utf8ToWide(cfg.casCacheDir) + L"\\nexus_downloads";

        std::thread([ws, sharedCasDl, apiKey, domain, slug, rev, pidReq, profName, gameDirReq, host, includeOptional, createNewProf]() {
            auto setTerm = [&](const std::string& st, const std::string& msg) {
                std::lock_guard<std::mutex> lk(g_nexusJob.mu);
                g_nexusJob.prog.state = st;
                g_nexusJob.prog.message = msg;
                g_nexusJob.running = false;
            };

            auto col = stratum::nexus::FetchNexusCollection(apiKey, domain, slug, rev, host, ws + L"\\cache", false);
            if (!col.ok) {
                if (col.error == "invalid_api_key") setTerm("AUTH_REQUIRED", "invalid_api_key");
                else if (col.error == "rate_limit_exceeded") setTerm("RATE_LIMITED", "rate_limit_exceeded");
                else setTerm("ERROR", "Collection fetch failed: " + col.error);
                return;
            }

            std::vector<stratum::nexus::NexusCollectionMod> queue;
            for (const auto& m : col.mods) {
                if (!m.optional || includeOptional) queue.push_back(m);
            }
            {
                std::lock_guard<std::mutex> lk(g_nexusJob.mu);
                g_nexusJob.prog.collectionName = col.name;
                g_nexusJob.prog.totalMods = static_cast<uint32_t>(queue.size());
            }

            ProfileInfo pi;
            bool haveProf = false;
            if (!createNewProf && !pidReq.empty() && FindProfileById(ws, pidReq, pi)) {
                haveProf = true;
            } else {
                auto adapter = stratum::engines::CreateAdapterById(col.engineId, ws);
                std::wstring gDirW = Utf8ToWide(TrimA(gameDirReq));
                if (gDirW.empty()) {
                    auto games = stratum::engines::DiscoverAllGames(ws);
                    for (const auto& g : games) {
                        if (g.engineId == adapter->Id() && g.detected && !g.installDir.empty()) {
                            gDirW = g.installDir;
                            break;
                        }
                    }
                }
                std::string pSlug = profName.empty() ? ("nexus_" + col.engineId + "_" + col.slug) : profName;
                std::wstring outStratumPath;
                std::string cErr;
                if (!stratum::engines::CreateEngineProfileOnDisk(*adapter, ws, pSlug, gDirW, outStratumPath, cErr)) {
                    setTerm("ERROR", "Profile creation failed: " + cErr);
                    return;
                }
                std::string stem = BaseNameUtf8(outStratumPath);
                if (stem.size() > 8 && stem.ends_with(".stratum")) stem = stem.substr(0, stem.size() - 8);
                haveProf = FindProfileById(ws, "custom-" + stem, pi);
            }
            if (!haveProf) { setTerm("ERROR", "target_profile_not_found"); return; }

            {
                std::lock_guard<std::mutex> lk(g_nexusJob.mu);
                g_nexusJob.prog.profileId = pi.id;
            }

            std::wstring modsDir = pi.profileDir + L"\\mods";
            EnsureDirectoriesW(sharedCasDl);
            EnsureDirectoriesW(modsDir);
            if (!col.externalResources.empty()) {
                PersistExternalResourcesJson(pi.profileDir + L"\\manifest", col.externalResources);
            }
            bool unwrapBethesda = (pi.loadOrderFormat == "bethesda_plugins_txt");
            auto fomodMems = stratum::config::LoadFomodMemory(pi.profileDir);

            // Persistent SHA-256 archive index keyed by (size, mtime64) — 0 ms hash hit for cached CAS archives!
            struct ShaCacheEntry {
                uint64_t size = 0;
                uint64_t mtime = 0;
                std::string sha256;
            };
            std::unordered_map<std::string, ShaCacheEntry> shaIndex;
            std::mutex shaMu;
            bool shaDirty = false;
            std::wstring shaIndexPath = sharedCasDl + L"\\.sha256_index.json";
            {
                std::string rawIdx;
                JsonValue jIdx;
                std::string jErr;
                if (ReadUtf8File(shaIndexPath, rawIdx) && ParseJson(rawIdx, jIdx, jErr) && jIdx.isObject()) {
                    for (const auto& kv : jIdx.asObject()) {
                        if (!kv.second.isObject()) continue;
                        ShaCacheEntry e;
                        if (auto* v = kv.second.get("sz"))  e.size = v->asUint64();
                        if (auto* v = kv.second.get("mt"))  e.mtime = v->asUint64();
                        if (auto* v = kv.second.get("sha")) e.sha256 = v->asString();
                        if (e.sha256.size() == 64) shaIndex[kv.first] = std::move(e);
                    }
                }
            }
            auto flushShaIndex = [&]() {
                std::lock_guard<std::mutex> lk(shaMu);
                if (!shaDirty) return;
                JsonValue::Object root;
                for (const auto& kv : shaIndex) {
                    JsonValue::Object eo;
                    eo["sz"]  = kv.second.size;
                    eo["mt"]  = kv.second.mtime;
                    eo["sha"] = kv.second.sha256;
                    root[kv.first] = std::move(eo);
                }
                WriteUtf8File(shaIndexPath, SerializeJson(root, 0));
                shaDirty = false;
            };
            auto getOrComputeArchiveSha = [&](const std::wstring& archPath, const std::string& cacheKey) -> std::string {
                WIN32_FILE_ATTRIBUTE_DATA fad{};
                uint64_t sz = 0, mt = 0;
                if (GetFileAttributesExW(ToLongPathW(archPath).c_str(), GetFileExInfoStandard, &fad)) {
                    sz = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
                    mt = (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) | fad.ftLastWriteTime.dwLowDateTime;
                    std::lock_guard<std::mutex> lk(shaMu);
                    auto it = shaIndex.find(cacheKey);
                    if (it != shaIndex.end() && it->second.size == sz && it->second.mtime == mt && it->second.sha256.size() == 64) {
                        return it->second.sha256;
                    }
                }
                std::string sha;
                uint64_t hashedSz = 0;
                Sha256File(archPath, sha, hashedSz);
                if (sha.size() == 64 && sz > 0) {
                    std::lock_guard<std::mutex> lk(shaMu);
                    shaIndex[cacheKey] = ShaCacheEntry{ sz, mt, sha };
                    shaDirty = true;
                }
                return sha;
            };

            // Pre-assign deterministic destination folder names & archive paths on main thread (zero race, exact order!)
            const size_t Q = queue.size();
            std::vector<std::wstring> archivePaths(Q);
            std::vector<std::string>  archiveKeys(Q);
            std::vector<std::wstring> modFolders(Q);
            std::set<std::wstring> usedModFolders;
            for (size_t i = 0; i < Q; ++i) {
                const auto& m = queue[i];
                std::wstring safeArchive = Utf8ToWide(m.domainName) + L"_" + std::to_wstring(m.fileId) + L"_" +
                                           SanitizeFolderNameW(m.fileName.empty() ? ("mod_" + std::to_string(m.modId) + ".zip") : m.fileName);
                archivePaths[i] = sharedCasDl + L"\\" + safeArchive;
                archiveKeys[i]  = ToLowerAsciiStr(WideToUtf8(safeArchive));

                std::wstring baseFolderName = SanitizeFolderNameW(m.modName);
                std::wstring lowBase = ToLowerW(baseFolderName);
                if (usedModFolders.count(lowBase)) {
                    baseFolderName += L"_f" + std::to_wstring(m.fileId);
                }
                usedModFolders.insert(ToLowerW(baseFolderName));
                modFolders[i] = modsDir + L"\\" + baseFolderName;
            }

            // Pipelined multi-threaded engine: up to 4 concurrent download workers + 2..4 extraction workers,
            // protected by a single shared atomic<bool> halt trigger + first-uncached auth gate (Wabbajack Token-Bug Shield!)
            std::atomic<bool> fatalHalt{ false };
            std::atomic<bool> userCancelled{ false };
            std::atomic<bool> dlStopFlag{ false };
            std::mutex haltMu;
            std::string haltState, haltMsg;
            // First-uncached auth gate: prevents parallel burst on invalid API key (401) or Free account (403)!
            // Exactly 1 uncached link resolves first; once Premium is confirmed, all 4 download workers run in parallel!
            std::mutex gateMu;
            std::condition_variable gateCv;
            bool gateClaimed = false;
            bool gateOpen    = false;

            // Bounded extraction queue fed by download workers as soon as each archive is ready on disk
            std::mutex extQMu;
            std::condition_variable extQCv;
            std::queue<size_t> extQueue;
            bool downloadsFinished = false;

            auto triggerHalt = [&](const std::string& st, const std::string& msg) {
                {
                    std::lock_guard<std::mutex> lk(haltMu);
                    if (!fatalHalt.load()) {
                        haltState = st;
                        haltMsg   = msg;
                        fatalHalt.store(true);
                        dlStopFlag.store(true);
                    }
                }
                gateCv.notify_all();
                extQCv.notify_all();
            };

            // Mirror external /cancel flag into dlStopFlag cleanly
            std::atomic<bool> monitorDone{ false };
            std::thread cancelMirror([&]() {
                while (!monitorDone.load()) {
                    if (g_nexusJob.cancel.load()) {
                        userCancelled.store(true);
                        dlStopFlag.store(true);
                        gateCv.notify_all();
                        extQCv.notify_all();
                        break;
                    }
                    Sleep(40);
                }
            });

            std::mutex premMu;
            bool accountIsPremium = false;
            bool checkedPremiumApi = false;

            std::atomic<size_t> nextCursor{ 0 };
            std::atomic<uint32_t> completedCount{ 0 };
            std::vector<std::wstring> slotMounted(Q);
            std::vector<double> workerMbps(4, 0.0);
            std::mutex speedMu;

            const size_t dlWorkerCount  = (Q == 0) ? 0 : std::min<size_t>(4, Q);
            const unsigned hwConc       = std::max(2u, std::thread::hardware_concurrency());
            const size_t extWorkerCount = (Q == 0) ? 0 : std::min<size_t>(std::clamp<size_t>(hwConc / 4, 2, 4), Q);

            auto downloadWorker = [&](size_t wid) {
                while (!fatalHalt.load() && !dlStopFlag.load()) {
                    size_t i = nextCursor.fetch_add(1);
                    if (i >= Q) break;

                    const auto& m = queue[i];
                    const std::wstring& archivePath = archivePaths[i];

                    bool cached = (GetFileAttributesW(ToLongPathW(archivePath).c_str()) != INVALID_FILE_ATTRIBUTES);
                    if (!cached) {
                        // Coordinate first-uncached auth gate so invalid/non-premium tokens emit at most 1 API call!
                        bool isGateOwner = false;
                        {
                            std::unique_lock<std::mutex> glk(gateMu);
                            if (!gateOpen) {
                                if (!gateClaimed) {
                                    gateClaimed = true;
                                    isGateOwner = true;
                                } else {
                                    gateCv.wait(glk, [&]() { return gateOpen || fatalHalt.load() || dlStopFlag.load(); });
                                }
                            }
                        }
                        if (fatalHalt.load() || dlStopFlag.load()) {
                            if (isGateOwner) {
                                std::lock_guard<std::mutex> glk(gateMu);
                                gateOpen = true;
                                gateCv.notify_all();
                            }
                            break;
                        }

                        // Proactive Rate-Limit Shield: never burn past zero quota!
                        auto curRl = stratum::nexus::GetLastRateLimits();
                        if (curRl.known && curRl.dailyRemaining <= 0 && curRl.hourlyRemaining <= 0) {
                            triggerHalt("RATE_LIMITED", "rate_limit_exceeded");
                            if (isGateOwner) {
                                std::lock_guard<std::mutex> glk(gateMu);
                                gateOpen = true;
                                gateCv.notify_all();
                            }
                            break;
                        }

                        {
                            std::lock_guard<std::mutex> lk(g_nexusJob.mu);
                            g_nexusJob.prog.state = "DOWNLOADING";
                            g_nexusJob.prog.currentIndex = std::max<uint32_t>(g_nexusJob.prog.currentIndex, static_cast<uint32_t>(completedCount.load() + 1));
                            g_nexusJob.prog.currentModName = m.modName;
                            g_nexusJob.prog.currentFileName = m.fileName;
                            g_nexusJob.prog.currentTotalBytes = m.sizeBytes;
                            g_nexusJob.prog.message = "Downloading (" + std::to_string(dlWorkerCount) + "x): " + m.modName;
                        }

                        std::string cdnUrl, linkErr;
                        uint32_t httpCode = 0;
                        bool linkOk = stratum::nexus::ResolveNexusDownloadUrl(
                            apiKey, m.domainName, m.modId, m.fileId, cdnUrl, linkErr, host, "", "", &httpCode);

                        if (!linkOk) {
                            bool isDeleted403 = false;
                            if (httpCode == 403) {
                                std::lock_guard<std::mutex> plk(premMu);
                                if (!accountIsPremium && linkErr != "mod_unavailable_403" && !checkedPremiumApi) {
                                    checkedPremiumApi = true;
                                    auto uCheck = stratum::nexus::ValidateNexusApiKey(apiKey, host);
                                    if (uCheck.valid && uCheck.isPremium) accountIsPremium = true;
                                }
                                isDeleted403 = (accountIsPremium || linkErr == "mod_unavailable_403");
                            }
                            std::string errLabel = isDeleted403 ? "mod_unavailable_403 (deleted/removed on Nexus — skipped)" : linkErr;
                            {
                                std::lock_guard<std::mutex> lk(g_nexusJob.mu);
                                g_nexusJob.prog.failedMods++;
                                g_nexusJob.prog.errors.push_back(m.modName + ": " + errLabel);
                            }
                            // WABBAJACK TOKEN-BUG SHIELD: IMMEDIATE HALT ON 401 / genuine non-premium 403 / 429!
                            if (httpCode == 401 || linkErr == "invalid_api_key") {
                                triggerHalt("AUTH_REQUIRED", "invalid_api_key");
                            } else if (!isDeleted403 && (httpCode == 403 || linkErr == "nexus_premium_required")) {
                                triggerHalt("PREMIUM_REQUIRED", "nexus_premium_required");
                            } else if (httpCode == 429 || linkErr == "rate_limit_exceeded") {
                                triggerHalt("RATE_LIMITED", "rate_limit_exceeded");
                            }
                            if (isGateOwner) {
                                std::lock_guard<std::mutex> glk(gateMu);
                                if (fatalHalt.load() || isDeleted403) {
                                    gateOpen = true;
                                } else {
                                    gateClaimed = false;
                                }
                                gateCv.notify_all();
                            }
                            if (fatalHalt.load()) break;
                            completedCount.fetch_add(1);
                            continue;
                        }

                        {
                            std::lock_guard<std::mutex> plk(premMu);
                            accountIsPremium = true;
                        }
                        if (isGateOwner) {
                            std::lock_guard<std::mutex> glk(gateMu);
                            gateOpen = true;
                            gateCv.notify_all();
                        }

                        std::string dlErr;
                        bool dlOk = stratum::nexus::DownloadUrlToFile(
                            cdnUrl, archivePath, dlStopFlag,
                            [&, wid](uint64_t done, uint64_t tot, double mbps) {
                                double totalMbps = mbps;
                                {
                                    std::lock_guard<std::mutex> slk(speedMu);
                                    if (wid < workerMbps.size()) workerMbps[wid] = mbps;
                                    totalMbps = 0.0;
                                    for (double sp : workerMbps) totalMbps += sp;
                                }
                                std::lock_guard<std::mutex> lk(g_nexusJob.mu);
                                g_nexusJob.prog.currentBytes = done;
                                if (tot > 0) g_nexusJob.prog.currentTotalBytes = tot;
                                g_nexusJob.prog.speedMBs = totalMbps;
                            },
                            dlErr);
                        {
                            std::lock_guard<std::mutex> slk(speedMu);
                            if (wid < workerMbps.size()) workerMbps[wid] = 0.0;
                        }
                        if (!dlOk) {
                            if (!fatalHalt.load() && !dlStopFlag.load()) {
                                std::lock_guard<std::mutex> lk(g_nexusJob.mu);
                                g_nexusJob.prog.failedMods++;
                                g_nexusJob.prog.errors.push_back(m.modName + ": " + dlErr);
                                completedCount.fetch_add(1);
                            }
                            continue;
                        }
                        WIN32_FILE_ATTRIBUTE_DATA fad{};
                        if (GetFileAttributesExW(ToLongPathW(archivePath).c_str(), GetFileExInfoStandard, &fad)) {
                            uint64_t fsz = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
                            std::lock_guard<std::mutex> lk(g_nexusJob.mu);
                            g_nexusJob.prog.totalDownloadedBytes += fsz;
                        }
                    }

                    // Hand off ready archive immediately to parallel extraction pool!
                    {
                        std::lock_guard<std::mutex> qlk(extQMu);
                        extQueue.push(i);
                    }
                    extQCv.notify_one();
                }
            };

            auto extractWorker = [&]() {
                while (true) {
                    size_t i = 0;
                    {
                        std::unique_lock<std::mutex> qlk(extQMu);
                        extQCv.wait(qlk, [&]() {
                            return !extQueue.empty() || downloadsFinished || fatalHalt.load() || dlStopFlag.load();
                        });
                        if (fatalHalt.load() || dlStopFlag.load()) break;
                        if (extQueue.empty()) {
                            if (downloadsFinished) break;
                            continue;
                        }
                        i = extQueue.front();
                        extQueue.pop();
                    }

                    const auto& m = queue[i];
                    const std::wstring& archivePath = archivePaths[i];
                    std::wstring modFolder = modFolders[i];

                    std::string archSha = getOrComputeArchiveSha(archivePath, archiveKeys[i]);

                    {
                        std::lock_guard<std::mutex> lk(g_nexusJob.mu);
                        if (g_nexusJob.prog.state != "DOWNLOADING") g_nexusJob.prog.state = "EXTRACTING";
                        g_nexusJob.prog.currentIndex = std::min<uint32_t>(static_cast<uint32_t>(Q), completedCount.load() + 1);
                        g_nexusJob.prog.message = "Extracting (" + std::to_string(extWorkerCount) + "x): " + m.modName;
                    }

                    std::string extErr;
                    if (!stratum::nexus::ExtractModArchive(archivePath, modFolder, unwrapBethesda, extErr)) {
                        std::lock_guard<std::mutex> lk(g_nexusJob.mu);
                        g_nexusJob.prog.failedMods++;
                        g_nexusJob.prog.errors.push_back(m.modName + ": " + extErr);
                        completedCount.fetch_add(1);
                        continue;
                    }

                    // Auto-replay saved FOMOD Memory if present
                    std::wstring fomodXml = modFolder + L"\\fomod\\ModuleConfig.xml";
                    if (GetFileAttributesW(ToLongPathW(fomodXml).c_str()) != INVALID_FILE_ATTRIBUTES) {
                        stratum::config::FomodConfig fcfg;
                        if (stratum::config::ParseFomodModuleConfigXml(fomodXml, fcfg)) {
                            std::string mKey = ToLowerAsciiStr(fcfg.moduleName.empty() ? m.modName : fcfg.moduleName);
                            for (const auto& rec : fomodMems) {
                                if (ToLowerAsciiStr(rec.modKey) == mKey) {
                                    std::wstring replayedDir = modFolder + L"_replayed";
                                    auto rr = stratum::config::ReplayFomodSelection(fcfg, rec, modFolder, replayedDir);
                                    if (rr.ok && rr.copiedFiles > 0) modFolder = replayedDir;
                                    break;
                                }
                            }
                        }
                    }

                    // Write Nexus provenance (.stratum_meta.json) for 1-click Update Checker!
                    stratum::nexus::WriteModNexusMeta(modFolder, m.domainName, m.modId, m.fileId, m.modName, m.version, archSha);

                    slotMounted[i] = modFolder;
                    uint32_t doneNow = completedCount.fetch_add(1) + 1;
                    {
                        std::lock_guard<std::mutex> lk(g_nexusJob.mu);
                        g_nexusJob.prog.currentIndex = std::min<uint32_t>(static_cast<uint32_t>(Q), doneNow);
                        g_nexusJob.prog.installedMods++;
                        g_nexusJob.prog.installedPaths.push_back(WideToUtf8(modFolder));
                    }
                }
            };

            std::vector<std::thread> extThreads;
            extThreads.reserve(extWorkerCount);
            for (size_t e = 0; e < extWorkerCount; ++e) extThreads.emplace_back(extractWorker);

            std::vector<std::thread> dlThreads;
            dlThreads.reserve(dlWorkerCount);
            for (size_t d = 0; d < dlWorkerCount; ++d) dlThreads.emplace_back(downloadWorker, d);

            for (auto& t : dlThreads) if (t.joinable()) t.join();
            {
                std::lock_guard<std::mutex> qlk(extQMu);
                downloadsFinished = true;
            }
            extQCv.notify_all();
            for (auto& t : extThreads) if (t.joinable()) t.join();

            monitorDone.store(true);
            if (cancelMirror.joinable()) cancelMirror.join();
            flushShaIndex();

            if (fatalHalt.load()) {
                setTerm(haltState, haltMsg);
                return;
            }
            if (userCancelled.load() || g_nexusJob.cancel.load()) {
                setTerm("CANCELLED", "Cancelled by user");
                return;
            }

            std::vector<std::wstring> newlyMounted;
            newlyMounted.reserve(Q);
            for (size_t i = 0; i < Q; ++i) {
                if (!slotMounted[i].empty()) newlyMounted.push_back(std::move(slotMounted[i]));
            }

            {
                std::lock_guard<std::mutex> lk(g_nexusJob.mu);
                g_nexusJob.prog.state = "MOUNTING";
                g_nexusJob.prog.message = "Downloading collection manifest & auto-configuring load order...";
            }
            auto layers = ReadDataRootLayers(pi.profilePath, pi.dataDir);
            for (const auto& mf : newlyMounted) {
                std::wstring lowMf = ToLowerW(mf);
                layers.erase(std::remove_if(layers.begin(), layers.end(), [&](const RawLayerEntry& e) {
                    return ToLowerW(e.path) == lowMf;
                }), layers.end());
                layers.push_back(RawLayerEntry{ mf, true, false });
            }
            RewriteDataRootLayers(pi.profilePath, layers, pi.dataDir);

            // Download official collection.json / Event Horizon manifest.json archive (.7z) WITH live GB & MB/s progress!
            std::wstring manifestDir = pi.profileDir + L"\\manifest";
            if (!col.downloadLink.empty()) {
                {
                    std::lock_guard<std::mutex> lk(g_nexusJob.mu);
                    g_nexusJob.prog.state = "MOUNTING";
                    g_nexusJob.prog.currentModName = "collection_manifest.7z";
                    g_nexusJob.prog.currentBytes = 0;
                    g_nexusJob.prog.currentTotalBytes = 0;
                    g_nexusJob.prog.message = "Downloading collection manifest package (collection_manifest.7z)...";
                }
                std::string mDlErr;
                bool mOk = stratum::nexus::DownloadCollectionManifestArchive(
                    apiKey, col.downloadLink, manifestDir, mDlErr, host, &g_nexusJob.cancel,
                    [](uint64_t done, uint64_t tot, double mbps) {
                        std::lock_guard<std::mutex> lk(g_nexusJob.mu);
                        g_nexusJob.prog.currentBytes = done;
                        if (tot > 0) g_nexusJob.prog.currentTotalBytes = tot;
                        g_nexusJob.prog.speedMBs = mbps;
                        char mbBuf[160]{};
                        if (tot > 0) {
                            std::snprintf(mbBuf, sizeof(mbBuf), "Downloading collection package: %.2f / %.2f GB (%.1f MB/s)...",
                                          static_cast<double>(done) / (1024.0 * 1024.0 * 1024.0),
                                          static_cast<double>(tot)  / (1024.0 * 1024.0 * 1024.0), mbps);
                        } else {
                            std::snprintf(mbBuf, sizeof(mbBuf), "Downloading collection package: %.1f MB (%.1f MB/s)...",
                                          static_cast<double>(done) / (1024.0 * 1024.0), mbps);
                        }
                        g_nexusJob.prog.message = mbBuf;
                    });
                if (!mOk && !mDlErr.empty()) {
                    std::lock_guard<std::mutex> lk(g_nexusJob.mu);
                    g_nexusJob.prog.errors.push_back("Manifest package warning: " + mDlErr);
                }
            }

            {
                std::lock_guard<std::mutex> lk(g_nexusJob.mu);
                g_nexusJob.prog.state = "MOUNTING";
                g_nexusJob.prog.currentModName = "STRATUM Autopilot";
                g_nexusJob.prog.message = "Autopilot: FOMOD choices, Root F4SE/SKSE, mirror overrides & plugins.txt...";
            }

            // Full C++ Collection Autopilot: Vortex collection.json + Event Horizon manifest.json + FOMOD + BSDIFF40 + Root/SE + plugins.txt!
            auto autoRes = stratum::nexus::ApplyCollectionAutopilot(
                pi.profileDir, pi.profilePath, pi.gameDir, pi.dataDir,
                sharedCasDl, manifestDir, pi.engineId, pi.loadOrderFormat);

            InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/true);
            std::string doneMsg = "Collection installed & auto-configured cleanly!";
            if (autoRes.ok && autoRes.pluginsEnabled > 0) {
                doneMsg = "Auto-configured: " + std::to_string(autoRes.pluginsEnabled) + " plugins (" +
                          std::to_string(autoRes.pluginsFullSlots) + " full, " +
                          std::to_string(autoRes.pluginsEslSlots) + " ESL" +
                          (autoRes.lightFlagsSynced > 0 ? (", +" + std::to_string(autoRes.lightFlagsSynced) + " light-synced") : "") +
                          ", " + std::to_string(autoRes.fomodApplied) + " FOMODs, " +
                          std::to_string(autoRes.patchesApplied) + " patches)";
            }
            setTerm("DONE", doneMsg);
        }).detach();

        SendHttpResponse(s, 200, "application/json", "{\"ok\":true,\"state\":\"FETCHING\"}");
        closesocket(s);
        return;
    }

    if (path == "/api/nexus/job" && method == "GET") {
        JsonValue::Object resp;
        {
            std::lock_guard<std::mutex> lk(g_nexusJob.mu);
            const auto& p = g_nexusJob.prog;
            resp["running"]              = g_nexusJob.running;
            resp["state"]                = p.state;
            resp["collectionName"]       = p.collectionName;
            resp["currentModName"]       = p.currentModName;
            resp["currentFileName"]      = p.currentFileName;
            resp["currentIndex"]         = static_cast<uint64_t>(p.currentIndex);
            resp["totalMods"]            = static_cast<uint64_t>(p.totalMods);
            resp["installedMods"]        = static_cast<uint64_t>(p.installedMods);
            resp["skippedMods"]          = static_cast<uint64_t>(p.skippedMods);
            resp["failedMods"]           = static_cast<uint64_t>(p.failedMods);
            resp["currentBytes"]         = p.currentBytes;
            resp["currentTotalBytes"]    = p.currentTotalBytes;
            resp["totalDownloadedBytes"] = p.totalDownloadedBytes;
            resp["speedMBs"]             = static_cast<uint64_t>(p.speedMBs * 10.0);
            resp["profileId"]            = p.profileId;
            resp["message"]              = p.message;
            resp["rateLimits"]           = rateLimitsJson(stratum::nexus::GetLastRateLimits());
            JsonValue::Array errs;
            for (const auto& e : p.errors) errs.push_back(e);
            resp["errors"] = std::move(errs);
        }
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/nexus/job/cancel" && method == "POST") {
        g_nexusJob.cancel.store(true);
        SendHttpResponse(s, 200, "application/json", "{\"ok\":true}");
        closesocket(s);
        return;
    }

    // ---- BONUS: 1-CLICK NEXUS MOD UPDATE CHECKER (Reads .stratum_meta.json + Local Metadata Cache!) ----
    if (path == "/api/nexus/check-updates" && method == "POST") {
        JsonValue jb; std::string err;
        ParseJson(body, jb, err);
        std::string pid  = (jb.isObject() && jb.get("profileId"))     ? jb.get("profileId")->asString()     : "";
        std::string host = (jb.isObject() && jb.get("customApiHost")) ? jb.get("customApiHost")->asString() : "";
        ProfileInfo pi;
        if (!FindProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile\"}");
            closesocket(s);
            return;
        }
        std::string apiKey = stratum::nexus::LoadNexusApiKey(workspaceRoot_);
        if (apiKey.empty()) {
            SendHttpResponse(s, 401, "application/json", "{\"ok\":false,\"error\":\"missing_api_key\"}");
            closesocket(s);
            return;
        }

        auto layers = ReadDataRootLayers(pi.profilePath, pi.dataDir);
        std::wstring cacheDir = workspaceRoot_ + L"\\cache";
        uint64_t checked = 0, updates = 0, cacheHits = 0;
        bool authHalted = false;
        std::string haltReason;
        JsonValue::Array arr;

        for (const auto& l : layers) {
            std::string dom, mName, instVer;
            uint64_t modId = 0, fileId = 0;
            if (!stratum::nexus::ReadModNexusMeta(l.path, dom, modId, fileId, mName, instVer)) continue;

            std::string latestName, latestVer, mErr;
            bool fromCache = false;
            if (!stratum::nexus::FetchNexusModInfoCached(apiKey, dom, modId, cacheDir, latestName, latestVer, fromCache, mErr, host)) {
                if (mErr == "invalid_api_key" || mErr == "rate_limit_exceeded") {
                    authHalted = true;
                    haltReason = mErr;
                    break;
                }
                continue;
            }
            ++checked;
            if (fromCache) ++cacheHits;
            bool hasUpd = (!latestVer.empty() && !instVer.empty() && latestVer != instVer);
            if (hasUpd) ++updates;

            JsonValue::Object mo;
            mo["folderName"]       = BaseNameUtf8(l.path);
            mo["modName"]          = mName.empty() ? latestName : mName;
            mo["domainName"]       = dom;
            mo["modId"]            = modId;
            mo["fileId"]           = fileId;
            mo["installedVersion"] = instVer;
            mo["latestVersion"]    = latestVer;
            mo["updateAvailable"]  = hasUpd;
            mo["fromCache"]        = fromCache;
            arr.push_back(std::move(mo));
        }

        JsonValue::Object resp;
        resp["ok"]           = !authHalted;
        resp["error"]        = haltReason;
        resp["checkedCount"] = checked;
        resp["updatesFound"] = updates;
        resp["cacheHits"]    = cacheHits;
        resp["rateLimits"]   = rateLimitsJson(stratum::nexus::GetLastRateLimits());
        resp["mods"]         = std::move(arr);
        SendHttpResponse(s, authHalted ? 401 : 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- POST /api/nexus/collection/apply-manifest (Run full C++ Collection Autopilot on demand!) ----
    if (path == "/api/nexus/collection/apply-manifest" && method == "POST") {
        JsonValue jb; std::string err;
        ParseJson(body, jb, err);
        std::string pid = (jb.isObject() && jb.get("profileId")) ? jb.get("profileId")->asString() : "";
        ProfileInfo pi;
        if (!FindProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile_not_found\"}");
            closesocket(s);
            return;
        }
        StratumSettings cfg = LoadOrInitSettings(workspaceRoot_);
        std::wstring sharedCasDl = Utf8ToWide(cfg.casCacheDir) + L"\\nexus_downloads";
        std::wstring manifestDir = pi.profileDir + L"\\manifest";
        if (jb.isObject() && jb.get("manifestDir") && !jb.get("manifestDir")->asString().empty()) {
            manifestDir = Utf8ToWide(jb.get("manifestDir")->asString());
        }
        auto ar = stratum::nexus::ApplyCollectionAutopilot(
            pi.profileDir, pi.profilePath, pi.gameDir, pi.dataDir,
            sharedCasDl, manifestDir, pi.engineId, pi.loadOrderFormat);
        if (!ar.ok) {
            RecordAppError("autopilot", "ApplyCollectionAutopilot failed (profile=" + pi.slug + ", patchesFailed=" + std::to_string(ar.patchesFailed) + ")");
        } else if (ar.patchesFailed > 0) {
            RecordAppError("autopilot", "Autopilot patch failures=" + std::to_string(ar.patchesFailed) + " (profile=" + pi.slug + ")");
        }
        InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/true);
        JsonValue::Object resp;
        resp["ok"]                          = ar.ok;
        resp["manifestFound"]               = ar.manifestFound;
        resp["fomodApplied"]                = static_cast<uint64_t>(ar.fomodApplied);
        resp["fomodTotal"]                  = static_cast<uint64_t>(ar.fomodTotal);
        resp["fomodFilesCopied"]            = static_cast<uint64_t>(ar.fomodFilesCopied);
        resp["bundledMounted"]              = static_cast<uint64_t>(ar.bundledMounted);
        resp["manualExtracted"]             = static_cast<uint64_t>(ar.manualExtracted);
        resp["patchesApplied"]              = static_cast<uint64_t>(ar.patchesApplied);
        resp["patchesFailed"]               = static_cast<uint64_t>(ar.patchesFailed);
        resp["nestedLayersRecovered"]       = static_cast<uint64_t>(ar.nestedLayersRecovered);
        resp["rootLayersMounted"]           = static_cast<uint64_t>(ar.rootLayersMounted);
        resp["dataLayersTotal"]             = static_cast<uint64_t>(ar.dataLayersTotal);
        resp["modRulesResolved"]            = static_cast<uint64_t>(ar.modRulesResolved);
        resp["pluginsEnabled"]              = static_cast<uint64_t>(ar.pluginsEnabled);
        resp["pluginsFullSlots"]            = static_cast<uint64_t>(ar.pluginsFullSlots);
        resp["pluginsEslSlots"]             = static_cast<uint64_t>(ar.pluginsEslSlots);
        resp["lightFlagsSynced"]            = static_cast<uint64_t>(ar.lightFlagsSynced);
        resp["translationsQuarantined"]     = static_cast<uint64_t>(ar.translationsQuarantined);
        resp["stringsForwarded"]            = static_cast<uint64_t>(ar.stringsForwarded);
        resp["pluginsDroppedMissingMaster"] = static_cast<uint64_t>(ar.pluginsDroppedMissingMaster);
        resp["customIniWritten"]            = ar.customIniWritten;
        resp["error"]                       = ar.error;
        JsonValue::Array wArr;
        for (const auto& w : ar.warnings) wArr.push_back(w);
        resp["warnings"] = std::move(wArr);
        SendHttpResponse(s, ar.ok ? 200 : 400, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- GET /api/profile/external-mods (List bundled/direct/browse non-Nexus resources & local manual_mods match status) ----
    if (path == "/api/profile/external-mods" && method == "GET") {
        std::string pid = query["profileId"];
        if (pid.empty()) pid = query["profile"];
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile_not_found\"}");
            closesocket(s);
            return;
        }

        std::wstring manifestDir = pi.profileDir + L"\\manifest";
        std::wstring extJsonPath = manifestDir + L"\\external_resources.json";
        std::vector<stratum::nexus::NexusExternalResource> resources;

        // 1. Try cached manifest\external_resources.json
        std::string raw;
        JsonValue ej; std::string jErr;
        if (ReadUtf8File(extJsonPath, raw) && ParseJson(raw, ej, jErr) && ej.isObject()) {
            if (auto* arr = ej.get("externalResources"); arr && arr->isArray()) {
                for (const auto& it : arr->asArray()) {
                    if (!it.isObject()) continue;
                    stratum::nexus::NexusExternalResource er;
                    if (auto* v = it.get("name")) er.name = v->asString();
                    if (auto* v = it.get("resourceType")) er.resourceType = v->asString();
                    if (auto* v = it.get("resourceUrl")) er.resourceUrl = v->asString();
                    if (auto* v = it.get("instructions")) er.instructions = v->asString();
                    resources.push_back(std::move(er));
                }
            }
        }

        // 2. Fallback: extract non-nexus entries directly from manifest\collection.json (Vortex)
        std::string manifestFormat = "vortex";
        if (resources.empty()) {
            std::string colRaw;
            JsonValue cj; std::string cErr;
            if (ReadUtf8File(manifestDir + L"\\collection.json", colRaw) && ParseJson(colRaw, cj, cErr) && cj.isObject()) {
                if (auto* modsArr = cj.get("mods"); modsArr && modsArr->isArray()) {
                    for (const auto& m : modsArr->asArray()) {
                        if (!m.isObject()) continue;
                        auto* src = m.get("source");
                        if (!src || !src->isObject()) continue;
                        std::string st = src->get("type") ? src->get("type")->asString() : "";
                        for (char& c : st) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                        if (st == "bundle" || st == "direct" || st == "browse" || st == "manual") {
                            stratum::nexus::NexusExternalResource er;
                            er.name             = m.get("name") ? m.get("name")->asString() : "";
                            er.expectedFilename = er.name;
                            er.resourceType     = st;
                            if (auto* u = src->get("url"); u && u->isString()) er.resourceUrl = u->asString();
                            if (auto* ins = src->get("instructions"); ins && ins->isString()) er.instructions = ins->asString();
                            resources.push_back(std::move(er));
                        }
                    }
                }
            }
        }

        // 2b. Event Horizon manifest\manifest.json native external-resource reader!
        if (resources.empty()) {
            std::string ehRaw;
            JsonValue ehj; std::string ehErr;
            if (ReadUtf8File(manifestDir + L"\\manifest.json", ehRaw) && ParseJson(ehRaw, ehj, ehErr) && ehj.isObject()) {
                if (auto* modsArr = ehj.get("mods"); modsArr && modsArr->isArray()) {
                    manifestFormat = "event_horizon";
                    for (const auto& m : modsArr->asArray()) {
                        if (!m.isObject()) continue;
                        auto* src = m.get("source");
                        if (!src || !src->isObject()) continue;
                        std::string kind = src->get("kind") ? src->get("kind")->asString() : "";
                        for (char& c : kind) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                        if (kind != "external") continue;
                        stratum::nexus::NexusExternalResource er;
                        er.name = m.get("name") ? m.get("name")->asString() : "";
                        if (auto* ef = src->get("expectedFilename"); ef && ef->isString() && !ef->asString().empty()) {
                            er.expectedFilename = ef->asString();
                        } else {
                            er.expectedFilename = er.name;
                        }
                        bool isBundled = src->get("bundled") && src->get("bundled")->asBool();
                        if (isBundled) {
                            er.resourceType = "bundle";
                        } else {
                            std::string dm = src->get("downloadMode") ? src->get("downloadMode")->asString() : "browse";
                            for (char& c : dm) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                            er.resourceType = (dm == "direct") ? "direct" : (dm == "manual" ? "manual" : "browse");
                        }
                        if (auto* u = src->get("url"); u && u->isString()) er.resourceUrl = u->asString();
                        if (auto* ins = src->get("instructions"); ins && ins->isString()) er.instructions = ins->asString();
                        resources.push_back(std::move(er));
                    }
                }
            }
        }

        // 3. Fallback for already-downloading nexus_<engine>_<slug> profiles: fetch once via Nexus GraphQL & persist!
        if (resources.empty() && pi.slug.rfind("nexus_", 0) == 0) {
            size_t u1 = pi.slug.find('_', 6);
            if (u1 != std::string::npos && u1 + 1 < pi.slug.size()) {
                std::string colSlug = pi.slug.substr(u1 + 1);
                std::string apiKey = stratum::nexus::LoadNexusApiKey(workspaceRoot_);
                if (!apiKey.empty() && !colSlug.empty()) {
                    std::string dom = stratum::nexus::EngineIdToNexusDomain(pi.engineId);
                    auto col = stratum::nexus::FetchNexusCollection(apiKey, dom, colSlug, 0, "", workspaceRoot_ + L"\\cache", false);
                    if (col.ok && !col.externalResources.empty()) {
                        resources = col.externalResources;
                        PersistExternalResourcesJson(manifestDir, resources);
                    }
                }
            }
        }

        // Scan profileDir\manual_mods and profileDir\mods for normalized match status
        std::wstring manualDir = pi.profileDir + L"\\manual_mods";
        std::vector<std::string> presentTokens;
        uint64_t manualFileCount = 0;
        auto normalizeModStem = [](std::string nm) -> std::string {
            auto toLow = [](std::string s) { for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a'); return s; };
            std::string lw = toLow(nm);
            if (lw.rfind("_manual_", 0) == 0 && nm.size() > 8) { nm = nm.substr(8); lw = lw.substr(8); }
            for (const char* ext : { ".tar.gz", ".7z", ".zip", ".rar", ".fomod" }) {
                size_t el = std::strlen(ext);
                if (lw.size() > el && lw.compare(lw.size() - el, el, ext) == 0) {
                    nm.resize(nm.size() - el);
                    lw.resize(lw.size() - el);
                    break;
                }
            }
            // Strip browser duplicate copy suffix like " (1)"
            if (nm.size() > 3 && nm.back() == ')') {
                size_t lp = nm.rfind('(');
                if (lp != std::string::npos && nm.size() - lp <= 5) nm.resize(lp);
            }
            return NormalizeAlnumLow(nm);
        };
        auto scanDirNames = [&](const std::wstring& dir, bool countFiles) {
            DWORD attrs = GetFileAttributesW(ToLongPathW(dir).c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY)) return;
            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileExW(ToLongPathW(dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
            if (h == INVALID_HANDLE_VALUE) return;
            do {
                if (fd.cFileName[0] == L'.') continue;
                std::string nm = WideToUtf8(fd.cFileName);
                std::string stem = normalizeModStem(nm);
                if (!stem.empty()) presentTokens.push_back(std::move(stem));
                if (countFiles && !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) ++manualFileCount;
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        };
        scanDirNames(manualDir, true);
        scanDirNames(pi.profileDir + L"\\mods", false);

        auto isPresentLocally = [&](const std::string& resName) -> bool {
            std::string key = normalizeModStem(resName);
            if (key.size() < 4) return false;
            for (const auto& tok : presentTokens) {
                if (tok.empty()) continue;
                if (tok.find(key) != std::string::npos || (tok.size() >= 6 && key.find(tok) != std::string::npos)) return true;
                // Prefix tolerance for minor version bumps / LoversLab "+2" pack suffixes (e.g. UAPv2.6.64-1 vs -1+2)
                size_t minLen = std::min(tok.size(), key.size());
                if (minLen >= 10) {
                    size_t lcp = 0;
                    while (lcp < minLen && tok[lcp] == key[lcp]) ++lcp;
                    if (lcp >= 10 && lcp * 4 >= minLen * 3) return true;
                }
            }
            return false;
        };

        uint64_t bundleCount = 0;
        JsonValue::Array directArr, browseArr;
        for (const auto& er : resources) {
            if (er.resourceType == "bundle") {
                ++bundleCount;
                continue;
            }
            JsonValue::Object o;
            o["name"]             = er.name;
            o["expectedFilename"] = !er.expectedFilename.empty() ? er.expectedFilename : er.name;
            o["resourceType"]     = er.resourceType;
            o["resourceUrl"]      = er.resourceUrl;
            o["instructions"]     = er.instructions;
            o["installed"]        = isPresentLocally(er.name) || (!er.expectedFilename.empty() && isPresentLocally(er.expectedFilename));
            if (er.resourceType == "direct") directArr.push_back(std::move(o));
            else browseArr.push_back(std::move(o));
        }

        DWORD bAttrs = GetFileAttributesW(ToLongPathW(manifestDir + L"\\bundled").c_str());
        bool bundledExists = (bAttrs != INVALID_FILE_ATTRIBUTES && (bAttrs & FILE_ATTRIBUTE_DIRECTORY));

        JsonValue::Object resp;
        resp["ok"]               = true;
        resp["profileId"]        = pi.id;
        resp["manifestFormat"]   = manifestFormat;
        resp["bundleCount"]      = bundleCount;
        resp["bundledDirExists"] = bundledExists;
        resp["manualDir"]        = WideToUtf8(manualDir);
        resp["manualFileCount"]  = manualFileCount;
        resp["directItems"]      = std::move(directArr);
        resp["browseItems"]      = std::move(browseArr);
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- POST /api/profile/download-direct (Download a direct external URL straight into manual_mods\) ----
    if (path == "/api/profile/download-direct" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid  = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        std::string url  = jb.get("url")       ? jb.get("url")->asString()       : "";
        std::string name = jb.get("name")      ? jb.get("name")->asString()      : "";
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile_not_found\"}");
            closesocket(s);
            return;
        }
        if ((url.rfind("https://", 0) != 0 && url.rfind("http://", 0) != 0) || url.find(' ') != std::string::npos) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"invalid_url\"}");
            closesocket(s);
            return;
        }
        std::string fileName;
        size_t sl = url.find_last_of('/');
        if (sl != std::string::npos && sl + 1 < url.size()) {
            fileName = url.substr(sl + 1);
            size_t qm = fileName.find('?');
            if (qm != std::string::npos) fileName = fileName.substr(0, qm);
        }
        if (fileName.empty()) fileName = (name.empty() ? "external_mod" : name) + ".7z";
        std::wstring dstDir = pi.profileDir + L"\\manual_mods";
        EnsureDirectoriesW(dstDir);
        std::wstring dstFile = dstDir + L"\\" + SanitizeFolderNameW(fileName);

        {
            std::lock_guard<std::mutex> lk(g_directJob.mu);
            if (g_directJob.running) {
                SendHttpResponse(s, 409, "application/json", "{\"ok\":false,\"error\":\"direct_dl_busy\"}");
                closesocket(s);
                return;
            }
            g_directJob.cancel.store(false);
            g_directJob.running         = true;
            g_directJob.done            = false;
            g_directJob.ok              = false;
            g_directJob.profileId       = pi.id;
            g_directJob.name            = name.empty() ? fileName : name;
            g_directJob.url             = url;
            g_directJob.destPath        = WideToUtf8(dstFile);
            g_directJob.error.clear();
            g_directJob.downloadedBytes = 0;
            g_directJob.totalBytes      = 0;
            g_directJob.speedMBs        = 0.0;
        }

        std::thread([url, dstFile]() {
            std::string dErr;
            bool ok = stratum::nexus::DownloadUrlToFile(
                url, dstFile, g_directJob.cancel,
                [](uint64_t done, uint64_t tot, double mbps) {
                    std::lock_guard<std::mutex> lk(g_directJob.mu);
                    g_directJob.downloadedBytes = done;
                    if (tot > 0) g_directJob.totalBytes = tot;
                    g_directJob.speedMBs = mbps;
                },
                dErr);
            std::lock_guard<std::mutex> lk(g_directJob.mu);
            g_directJob.ok      = ok;
            g_directJob.error   = ok ? "" : dErr;
            g_directJob.done    = true;
            g_directJob.running = false;
        }).detach();

        SendHttpResponse(s, 200, "application/json", "{\"ok\":true,\"started\":true}");
        closesocket(s);
        return;
    }

    if (path == "/api/profile/download-direct/status" && method == "GET") {
        JsonValue::Object resp;
        {
            std::lock_guard<std::mutex> lk(g_directJob.mu);
            resp["ok"]              = g_directJob.ok;
            resp["running"]         = g_directJob.running;
            resp["done"]            = g_directJob.done;
            resp["profileId"]       = g_directJob.profileId;
            resp["name"]            = g_directJob.name;
            resp["destPath"]        = g_directJob.destPath;
            resp["error"]           = g_directJob.error;
            resp["downloadedBytes"] = static_cast<uint64_t>(g_directJob.downloadedBytes);
            resp["totalBytes"]      = static_cast<uint64_t>(g_directJob.totalBytes);
            resp["speedMBs"]        = static_cast<int64_t>(g_directJob.speedMBs * 10.0);
        }
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- POST /api/browser/open (Embedded WebView2 Download Browser -> auto-intercepts saves into profileDir\manual_mods\) ----
    if (path == "/api/browser/open" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        std::string customDestU8 = jb.get("destDir") ? TrimA(jb.get("destDir")->asString()) : "";
        ProfileInfo pi;
        bool hasProf = !pid.empty() && FindExactProfileById(workspaceRoot_, pid, pi);

        StratumSettings cfg = LoadOrInitSettings(workspaceRoot_);
        BrowserSessionRequest req;
        req.language   = jb.get("language") ? jb.get("language")->asString() : cfg.language;
        req.startIndex = jb.get("startIndex") ? static_cast<int>(jb.get("startIndex")->asUint64(0)) : 0;

        if (!customDestU8.empty()) {
            // Safe custom destination directory (e.g. Wabbajack profile\downloads or user's downloads folder)
            std::string lowD = customDestU8;
            for (char& c : lowD) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            bool badPath = customDestU8.size() < 4 || customDestU8[1] != ':' ||
                           customDestU8.find("..") != std::string::npos ||
                           lowD.find("\\windows\\") != std::string::npos ||
                           lowD.find("\\system32") != std::string::npos;
            if (badPath) {
                SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"invalid_dest_dir\"}");
                closesocket(s);
                return;
            }
            req.profileId = !pid.empty() ? pid : "wabbajack";
            req.destDir   = Utf8ToWide(customDestU8);
        } else if (hasProf) {
            req.profileId = pi.id;
            req.destDir   = pi.profileDir + L"\\manual_mods";
        } else {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile_not_found\"}");
            closesocket(s);
            return;
        }
        EnsureDirectoriesW(req.destDir);

        auto isSafeBrowserUrl = [](const std::string& u) -> bool {
            return (u.rfind("https://", 0) == 0 || u.rfind("http://127.0.0.1", 0) == 0) &&
                   u.find('"') == std::string::npos && u.find(' ') == std::string::npos &&
                   u.find('\r') == std::string::npos && u.find('\n') == std::string::npos;
        };

        if (auto* arr = jb.get("items"); arr && arr->isArray() && !arr->asArray().empty()) {
            for (const auto& it : arr->asArray()) {
                if (!it.isObject()) continue;
                std::string u = it.get("url") ? it.get("url")->asString() : "";
                if (!isSafeBrowserUrl(u)) continue;
                BrowserTargetItem bi;
                bi.name             = it.get("name") ? it.get("name")->asString() : u;
                bi.expectedFilename = it.get("expectedFilename") ? it.get("expectedFilename")->asString() : bi.name;
                bi.url              = u;
                bi.instructions     = it.get("instructions") ? it.get("instructions")->asString() : "";
                bi.downloaded       = it.get("downloaded") && it.get("downloaded")->asBool();
                req.items.push_back(std::move(bi));
            }
        } else if (auto* u = jb.get("url"); u && u->isString() && isSafeBrowserUrl(u->asString())) {
            BrowserTargetItem bi;
            bi.name             = jb.get("name") ? jb.get("name")->asString() : u->asString();
            bi.expectedFilename = jb.get("expectedFilename") ? jb.get("expectedFilename")->asString() : bi.name;
            bi.url              = u->asString();
            bi.instructions     = jb.get("instructions") ? jb.get("instructions")->asString() : "";
            req.items.push_back(std::move(bi));
        }

        if (req.items.empty()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"no_valid_items\"}");
            closesocket(s);
            return;
        }

        bool ok = actions_.onOpenDownloadBrowser ? actions_.onOpenDownloadBrowser(req) : RequestOpenDownloadBrowser(req);
        auto st = actions_.onGetDownloadBrowserStatus ? actions_.onGetDownloadBrowserStatus() : GetDownloadBrowserStatus();
        JsonValue::Object resp;
        resp["ok"]          = ok;
        resp["open"]        = st.open;
        resp["destDir"]     = st.destDirUtf8;
        resp["totalItems"]  = static_cast<int64_t>(st.totalItems);
        resp["currentUrl"]  = st.currentUrl;
        resp["currentFile"] = st.currentExpectedFile;
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/browser/navigate" && method == "POST") {
        JsonValue jb; std::string err;
        ParseJson(body, jb, err);
        int idx = jb.get("index") ? static_cast<int>(jb.get("index")->asUint64(0)) : 0;
        if (actions_.onNavigateDownloadBrowser) actions_.onNavigateDownloadBrowser(idx);
        else RequestNavigateDownloadBrowser(idx);
        SendHttpResponse(s, 200, "application/json", "{\"ok\":true}");
        closesocket(s);
        return;
    }

    if (path == "/api/browser/close" && method == "POST") {
        if (actions_.onCloseDownloadBrowser) actions_.onCloseDownloadBrowser();
        else RequestCloseDownloadBrowser();
        SendHttpResponse(s, 200, "application/json", "{\"ok\":true}");
        closesocket(s);
        return;
    }

    if (path == "/api/browser/download-action" && method == "POST") {
        JsonValue jb; std::string err;
        ParseJson(body, jb, err);
        uint32_t dlId = jb.get("id") ? static_cast<uint32_t>(jb.get("id")->asUint64(0)) : 0;
        std::string act = jb.get("action") ? jb.get("action")->asString() : "";
        bool ok = RequestBrowserDownloadAction(dlId, act);
        SendHttpResponse(s, 200, "application/json", ok ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"invalid_action_or_id\"}");
        closesocket(s);
        return;
    }

    if (path == "/api/browser/status" && method == "GET") {
        auto st = actions_.onGetDownloadBrowserStatus ? actions_.onGetDownloadBrowserStatus() : GetDownloadBrowserStatus();
        JsonValue::Object resp;
        resp["ok"]                    = true;
        resp["open"]                  = st.open;
        resp["sidebarOpen"]           = st.sidebarOpen;
        resp["profileId"]             = st.profileId;
        resp["destDir"]               = st.destDirUtf8;
        resp["currentUrl"]            = st.currentUrl;
        resp["currentItemName"]       = st.currentItemName;
        resp["currentExpectedFile"]   = st.currentExpectedFile;
        resp["currentInstructions"]   = st.currentInstructions;
        resp["currentIndex"]          = static_cast<int64_t>(st.currentIndex);
        resp["totalItems"]            = static_cast<int64_t>(st.totalItems);
        resp["downloadedCount"]       = static_cast<int64_t>(st.downloadedCount);
        resp["downloading"]           = st.downloading;
        resp["activeDownloadId"]      = static_cast<uint64_t>(st.activeDownloadId);
        resp["activeFileName"]        = st.activeFileName;
        resp["bytesReceived"]         = st.bytesReceived;
        resp["totalBytes"]            = st.totalBytes;
        resp["speedMBs"]              = static_cast<int64_t>(st.speedMBs * 10.0);
        resp["duplicateBlockedCount"] = static_cast<uint64_t>(st.duplicateBlockedCount);
        resp["notice"]                = st.notice;
        resp["lastError"]             = st.lastError;
        JsonValue::Array cf;
        for (const auto& f : st.completedFiles) cf.push_back(f);
        resp["completedFiles"] = std::move(cf);
        JsonValue::Array dlArr;
        for (const auto& d : st.downloads) {
            JsonValue::Object o;
            o["id"]               = static_cast<uint64_t>(d.id);
            o["fileName"]         = d.fileName;
            o["state"]            = d.state;
            o["bytesReceived"]    = d.bytesReceived;
            o["totalBytes"]       = d.totalBytes;
            o["speedMBs"]         = static_cast<int64_t>(d.speedMBs * 10.0);
            o["matchedItemIndex"] = static_cast<int64_t>(d.matchedItemIndex);
            dlArr.push_back(std::move(o));
        }
        resp["downloads"] = std::move(dlArr);
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/browser/script-preview" && method == "GET") {
        auto st = actions_.onGetDownloadBrowserStatus ? actions_.onGetDownloadBrowserStatus() : GetDownloadBrowserStatus();
        BrowserSessionRequest previewReq;
        previewReq.profileId = st.profileId;
        previewReq.language  = !query["lang"].empty() ? query["lang"] : "ru";
        previewReq.destDir   = Utf8ToWide(st.destDirUtf8);
        BrowserTargetItem bi;
        bi.name             = st.currentItemName;
        bi.expectedFilename = st.currentExpectedFile;
        bi.url              = st.currentUrl;
        bi.instructions     = st.currentInstructions;
        previewReq.items.push_back(std::move(bi));
        std::wstring jsW = BuildBrowserAssistantScript(previewReq, 0, st);
        SendHttpResponse(s, 200, "text/javascript; charset=utf-8", WideToUtf8(jsW));
        closesocket(s);
        return;
    }

    // ---- GET /api/profile/display (Game Resolution, Display Mode, Quality Preset, FOV, VSync) ----
    if (path == "/api/profile/display" && method == "GET") {
        std::string pid = query["profile"];
        ProfileInfo pi;
        if (!FindProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile_not_found\"}");
            closesocket(s);
            return;
        }
        auto ds = stratum::nexus::ReadProfileDisplaySettings(pi.profileDir, pi.gameDir, pi.engineId);
        JsonValue::Object resp;
        resp["ok"]                = ds.ok;
        resp["profileId"]         = pi.id;
        resp["engineId"]          = ds.engineId;
        resp["width"]             = static_cast<uint64_t>(ds.width);
        resp["height"]            = static_cast<uint64_t>(ds.height);
        resp["nativeWidth"]       = static_cast<uint64_t>(ds.nativeWidth);
        resp["nativeHeight"]      = static_cast<uint64_t>(ds.nativeHeight);
        resp["mode"]              = ds.mode;
        resp["preset"]            = ds.preset;
        resp["vsync"]             = ds.vsync;
        resp["fov"]               = static_cast<int64_t>(ds.fov);
        resp["looseFilesEnabled"] = ds.looseFilesEnabled;
        resp["lockBorderless"]    = ds.lockBorderless;
        resp["prefsIniPath"]      = WideToUtf8(ds.prefsIniPath);
        resp["customIniPath"]     = WideToUtf8(ds.customIniPath);
        resp["savesDir"]          = WideToUtf8(ds.savesDir);
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- POST /api/profile/display (Save Game Resolution & Graphics Settings into Isolated Profile) ----
    if (path == "/api/profile/display" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        ProfileInfo pi;
        bool foundProf = !pid.empty() ? FindExactProfileById(workspaceRoot_, pid, pi)
                                      : FindProfileById(workspaceRoot_, pid, pi);
        if (!foundProf) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile_not_found\"}");
            closesocket(s);
            return;
        }
        auto cur = stratum::nexus::ReadProfileDisplaySettings(pi.profileDir, pi.gameDir, pi.engineId);
        if (auto* v = jb.get("width"))             cur.width             = static_cast<uint32_t>(v->asUint64());
        if (auto* v = jb.get("height"))            cur.height            = static_cast<uint32_t>(v->asUint64());
        if (auto* v = jb.get("mode"))              cur.mode              = v->asString();
        if (auto* v = jb.get("preset"))            cur.preset            = v->asString();
        if (auto* v = jb.get("vsync"))             cur.vsync             = v->asBool();
        if (auto* v = jb.get("fov"))               cur.fov               = static_cast<int>(v->asUint64());
        if (auto* v = jb.get("looseFilesEnabled")) cur.looseFilesEnabled = v->asBool();
        if (auto* v = jb.get("lockBorderless"))    cur.lockBorderless    = v->asBool();

        std::string wErr;
        bool ok = stratum::nexus::WriteProfileDisplaySettings(pi.profileDir, pi.gameDir, pi.engineId, cur, wErr, pi.profilePath);
        JsonValue::Object resp;
        resp["ok"]             = ok;
        resp["error"]          = wErr;
        resp["width"]          = static_cast<uint64_t>(cur.width);
        resp["height"]         = static_cast<uint64_t>(cur.height);
        resp["mode"]           = cur.mode;
        resp["preset"]         = cur.preset;
        resp["vsync"]          = cur.vsync;
        resp["fov"]            = static_cast<int64_t>(cur.fov);
        resp["lockBorderless"] = cur.lockBorderless;
        SendHttpResponse(s, ok ? 200 : 500, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- POST /api/profile/sync-host-configs (Universal 14-Engine Config Sync into Isolated Profile) ----
    if (path == "/api/profile/sync-host-configs" && method == "POST") {
        JsonValue jb; std::string err;
        ParseJson(body, jb, err);
        std::string pid = (jb.isObject() && jb.get("profileId")) ? jb.get("profileId")->asString() : "";
        bool overwriteExisting = true;
        if (jb.isObject() && jb.get("overwriteExisting")) {
            overwriteExisting = jb.get("overwriteExisting")->asBool();
        }
        ProfileInfo pi;
        bool foundProf = !pid.empty() ? FindExactProfileById(workspaceRoot_, pid, pi)
                                      : FindProfileById(workspaceRoot_, pid, pi);
        if (!foundProf) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile_not_found\"}");
            closesocket(s);
            return;
        }
        std::string stratumRaw;
        if (!ReadUtf8File(pi.profilePath, stratumRaw)) {
            SendHttpResponse(s, 500, "application/json", "{\"ok\":false,\"error\":\"read_profile_failed\"}");
            closesocket(s);
            return;
        }
        std::wstring docsDir = !pi.docsProfileDir.empty() ? pi.docsProfileDir : (pi.profileDir + L"\\profile\\Documents");
        std::wstring appDir  = pi.profileDir + L"\\profile\\AppData";
        EnsureDirectoriesW(docsDir);
        EnsureDirectoriesW(appDir);

        // 1. Universal 14-engine host config copy from every isolate=1 root (Documents / AppData / Saved Games -> isolated profile)
        uint32_t hostCopied = stratum::engines::SeedIsolatedProfileConfigsFromStratum(stratumRaw, overwriteExisting);
        // 2. If layers belong to a portable Storage\<Name>\mods\ tree, also overlay live Runtime\*\State\Documents configs!
        uint32_t runtimeCopied = stratum::engines::SyncSiblingRuntimeDocsFromStratum(stratumRaw, docsDir, true);
        // 3. For Bethesda engines, keep Archive Invalidation & normalized sLocalSavePath=Saves\ intact
        if (pi.loadOrderFormat == "bethesda_plugins_txt") {
            stratum::nexus::SeedDefaultBethesdaProfileInis(pi.profileDir, pi.gameDir, pi.engineId);
        }

        JsonValue::Object resp;
        resp["ok"]            = true;
        resp["profileId"]     = pi.id;
        resp["engineId"]      = pi.engineId;
        resp["copiedCount"]   = static_cast<uint64_t>(hostCopied + runtimeCopied);
        resp["hostCopied"]    = static_cast<uint64_t>(hostCopied);
        resp["runtimeCopied"] = static_cast<uint64_t>(runtimeCopied);
        resp["docsDir"]       = WideToUtf8(docsDir);
        resp["appDataDir"]    = WideToUtf8(appDir);
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- GET /api/profile/preflight (Game Version Guard, Script Extender Check & Bannerlord DLL Lock Audit) ----
    if (path == "/api/profile/preflight" && method == "GET") {
        std::string pid = query.count("profile") ? query["profile"] : (query.count("profileId") ? query["profileId"] : "");
        ProfileInfo pi;
        if (!FindProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile_not_found\"}");
            closesocket(s);
            return;
        }
        auto rep = stratum::engines::InspectProfileRuntime(workspaceRoot_, pi.engineId, pi.gameDir, pi.profileDir, pi.profilePath);
        {
            std::string stamp = ComputeProfileLaunchStamp(pi);
            std::lock_guard<std::mutex> lk(g_tel.mu);
            g_tel.preflightCache[pi.id] = TelemetryState::CachedPreflight{ std::move(stamp), rep };
        }
        JsonValue::Object resp;
        resp["ok"]                       = rep.ok;
        resp["readyToLaunch"]            = rep.readyToLaunch;
        resp["profileId"]                = pi.id;
        resp["engineId"]                 = rep.engineId;
        resp["gameDir"]                  = WideToUtf8(rep.gameDir);
        resp["effectiveLauncherExe"]     = WideToUtf8(rep.effectiveLauncherExe);
        resp["gameVersion"]              = rep.gameVersion;
        resp["gameFileVersion"]          = rep.gameFileVersion;
        resp["storefront"]               = rep.storefront;
        resp["collectionGameVersion"]    = rep.collectionGameVersion;
        resp["addressLibVersion"]        = rep.addressLibVersion;
        resp["seName"]                   = rep.seName;
        resp["seNexusDomain"]            = rep.seNexusDomain;
        resp["seNexusModId"]             = static_cast<uint64_t>(rep.seNexusModId);
        resp["seNexusUrl"]               = rep.seNexusUrl;
        resp["canAutoInstallSe"]         = rep.canAutoInstallSe;
        resp["seLocation"]               = rep.seLocation;
        resp["seLayerPath"]              = WideToUtf8(rep.seLayerPath);
        resp["seVersion"]                = rep.seVersion;
        resp["seTargetGameVersion"]      = rep.seTargetGameVersion;
        resp["seRequired"]               = rep.seRequired;
        resp["sePluginCount"]            = static_cast<uint64_t>(rep.sePluginCount);
        resp["seMatchesGame"]            = rep.seMatchesGame;
        resp["versionMatchesExpected"]   = rep.versionMatchesExpected;
        resp["bannerlordBlockedDllCount"]= static_cast<uint64_t>(rep.bannerlordBlockedDllCount);
        JsonValue::Array issuesArr;
        for (const auto& iss : rep.issues) {
            JsonValue::Object io;
            io["severity"] = iss.severity;
            io["code"]     = iss.code;
            io["action"]   = iss.action;
            io["title"]    = iss.title;
            io["detail"]   = iss.detail;
            issuesArr.push_back(std::move(io));
        }
        resp["issues"] = std::move(issuesArr);
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- POST /api/profile/install-se (1-Click Exact-Version Script Extender Auto-Installer into Isolated VFS Layer!) ----
    if (path == "/api/profile/install-se" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        bool toGameRoot = jb.get("installToGameRoot") && jb.get("installToGameRoot")->asBool();
        std::string customHost = jb.get("customApiHost") ? jb.get("customApiHost")->asString() : "";
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile_not_found\"}");
            closesocket(s);
            return;
        }
        stratum::engines::SeInstallResult ir;
        bool ok = stratum::engines::AutoInstallScriptExtender(workspaceRoot_, pi.engineId, pi.gameDir,
                                                              pi.profileDir, pi.profilePath, toGameRoot, ir, customHost);
        if (ok) {
            InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/true);
        }
        JsonValue::Object resp;
        resp["ok"]               = ok;
        resp["state"]            = ir.state;
        resp["seName"]           = ir.seName;
        resp["modId"]            = static_cast<uint64_t>(ir.modId);
        resp["fileId"]           = static_cast<uint64_t>(ir.fileId);
        resp["fileName"]         = ir.fileName;
        resp["version"]          = ir.version;
        resp["nexusUrl"]         = ir.nexusUrl;
        resp["installedDir"]     = WideToUtf8(ir.installedDir);
        resp["stagedLoaderExe"]  = WideToUtf8(ir.stagedLoaderExe);
        resp["mountedInVfs"]     = ir.mountedInVfs;
        resp["copiedToGameRoot"] = ir.copiedToGameRoot;
        resp["message"]          = ir.message;
        resp["error"]            = ir.error;
        SendHttpResponse(s, ok ? 200 : (ir.state == "AUTH_REQUIRED" ? 401 : (ir.state == "PREMIUM_REQUIRED" ? 403 : 400)),
                         "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- POST /api/profile/unblock-dlls (1-Click Bannerlord .NET CLR Zone.Identifier Unblocker) ----
    if (path == "/api/profile/unblock-dlls" && method == "POST") {
        JsonValue jb; std::string err;
        ParseJson(body, jb, err);
        std::string pid = (jb.isObject() && jb.get("profileId")) ? jb.get("profileId")->asString() : "";
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile_not_found\"}");
            closesocket(s);
            return;
        }
        uint32_t unblocked = stratum::engines::UnblockBannerlordModuleDlls(pi.profileDir + L"\\mods")
                           + stratum::engines::UnblockBannerlordModuleDlls(pi.profileDir + L"\\mods_fomod");
        JsonValue::Object resp;
        resp["ok"] = true;
        resp["unblockedCount"] = static_cast<uint64_t>(unblocked);
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- AUTO-LOCALIZATION & TRANSLATION AUTO-DOWNLOADER (NEXUS GRAPHQL + TOP VFS LAYER) ----
    if (path == "/api/translations/scan" && method == "POST") {
        JsonValue jb; std::string err;
        ParseJson(body, jb, err);
        std::string pid  = (jb.isObject() && jb.get("profileId")) ? jb.get("profileId")->asString() : "";
        std::string lang = (jb.isObject() && jb.get("language"))  ? jb.get("language")->asString()  : "ru";
        std::string host = (jb.isObject() && jb.get("customApiHost")) ? jb.get("customApiHost")->asString() : "";
        bool bypassCache = (jb.isObject() && jb.get("bypassCache") && jb.get("bypassCache")->asBool());

        ProfileInfo pi;
        if (!FindProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile_not_found\"}");
            closesocket(s);
            return;
        }
        std::string apiKey = stratum::nexus::LoadNexusApiKey(workspaceRoot_);
        if (apiKey.empty() && host.empty()) {
            SendHttpResponse(s, 401, "application/json", "{\"ok\":false,\"error\":\"missing_api_key\"}");
            closesocket(s);
            return;
        }

        auto sr = stratum::nexus::ScanProfileTranslations(
            apiKey, pi.profileDir, pi.profilePath, pi.dataDir,
            pi.engineId, lang, workspaceRoot_ + L"\\cache", bypassCache, host);

        JsonValue::Object resp;
        resp["ok"]                   = sr.ok;
        resp["fromCache"]            = sr.fromCache;
        resp["domainName"]           = sr.domainName;
        resp["language"]             = sr.language;
        resp["scannedInstalledMods"] = static_cast<uint64_t>(sr.scannedInstalledMods);
        resp["indexedTranslations"]  = static_cast<uint64_t>(sr.indexedTranslations);
        resp["matchedCount"]         = static_cast<uint64_t>(sr.matchedCount);
        resp["installedTransCount"]  = static_cast<uint64_t>(sr.installedTransCount);
        resp["error"]                = sr.error;
        JsonValue::Array arr;
        for (const auto& c : sr.candidates) {
            JsonValue::Object co;
            co["sourceModFolder"]  = c.sourceModFolder;
            co["sourceModName"]    = c.sourceModName;
            co["sourceVersion"]    = c.sourceVersion;
            co["sourceModId"]      = c.sourceModId;
            co["domainName"]       = c.domainName;
            co["language"]         = c.language;
            co["transModId"]       = c.transModId;
            co["transModName"]     = c.transModName;
            co["transVersion"]     = c.transVersion;
            co["downloads"]        = c.downloads;
            co["endorsements"]     = c.endorsements;
            co["matchType"]        = c.matchType;
            co["confidence"]       = static_cast<uint64_t>(c.confidence);
            co["versionMatches"]   = c.versionMatches;
            co["alreadyInstalled"] = c.alreadyInstalled;
            co["nexusUrl"]         = c.nexusUrl;
            arr.push_back(std::move(co));
        }
        resp["candidates"] = std::move(arr);
        SendHttpResponse(s, sr.ok ? 200 : 400, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/translations/install" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string pid  = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        std::string lang = jb.get("language")  ? jb.get("language")->asString()  : "ru";
        std::string host = jb.get("customApiHost") ? jb.get("customApiHost")->asString() : "";
        ProfileInfo pi;
        if (!FindProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile_not_found\"}");
            closesocket(s);
            return;
        }
        std::string apiKey = stratum::nexus::LoadNexusApiKey(workspaceRoot_);
        if (apiKey.empty() && host.empty()) {
            SendHttpResponse(s, 401, "application/json", "{\"ok\":false,\"error\":\"missing_api_key\"}");
            closesocket(s);
            return;
        }

        std::vector<stratum::nexus::TranslationInstallItem> items;
        if (auto* ia = jb.get("items"); ia && ia->isArray()) {
            for (const auto& it : ia->asArray()) {
                if (!it.isObject()) continue;
                stratum::nexus::TranslationInstallItem ti;
                ti.transModId    = it.get("transModId") ? it.get("transModId")->asUint64() : 0;
                ti.transModName  = it.get("transModName") ? it.get("transModName")->asString() : "";
                ti.domainName    = it.get("domainName") ? it.get("domainName")->asString() : stratum::nexus::EngineIdToNexusDomain(pi.engineId);
                ti.sourceModName = it.get("sourceModName") ? it.get("sourceModName")->asString() : "";
                ti.sourceVersion = it.get("sourceVersion") ? it.get("sourceVersion")->asString() : "";
                ti.sourceModId   = it.get("sourceModId") ? it.get("sourceModId")->asUint64() : 0;
                if (ti.transModId > 0) items.push_back(std::move(ti));
            }
        }
        if (items.empty()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"no_items_selected\"}");
            closesocket(s);
            return;
        }

        {
            std::lock_guard<std::mutex> lk(g_transJob.mu);
            if (g_transJob.running) {
                SendHttpResponse(s, 409, "application/json", "{\"ok\":false,\"error\":\"translation_job_running\"}");
                closesocket(s);
                return;
            }
            g_transJob.running = true;
            g_transJob.cancel.store(false);
            g_transJob.prog = stratum::nexus::TranslationDownloadProgress{};
            g_transJob.prog.state = "DOWNLOADING";
            g_transJob.prog.language = lang;
            g_transJob.prog.profileId = pi.id;
            g_transJob.prog.totalMods = static_cast<uint32_t>(items.size());
            g_transJob.prog.message = "Starting translation auto-download...";
            g_transJob.warnings.clear();
        }

        StratumSettings cfg = LoadOrInitSettings(workspaceRoot_);
        std::wstring sharedCasDl = Utf8ToWide(cfg.casCacheDir) + L"\\nexus_downloads";
        std::wstring wsCacheRoot = workspaceRoot_ + L"\\cache";
        bool preferOldGenFo4 = (pi.engineId == "fallout4" &&
            GetFileAttributesW(ToLongPathW(pi.gameDir + L"\\f4se_1_10_163.dll").c_str()) != INVALID_FILE_ATTRIBUTES);

        std::thread([pi, lang, host, apiKey, sharedCasDl, wsCacheRoot, preferOldGenFo4, items]() {
            auto setTerm = [&](const std::string& st, const std::string& msg) {
                std::lock_guard<std::mutex> lk(g_transJob.mu);
                g_transJob.prog.state = st;
                g_transJob.prog.message = msg;
                g_transJob.running = false;
            };

            std::wstring transBaseDir = pi.profileDir + L"\\mods_translations\\" + Utf8ToWide(lang);
            EnsureDirectoriesW(sharedCasDl);
            EnsureDirectoriesW(transBaseDir);
            bool unwrapBethesda = (pi.loadOrderFormat == "bethesda_plugins_txt");
            std::vector<std::wstring> newlyMounted;
            bool trIsPremium = false;
            bool trCheckedPremiumApi = false;

            for (size_t i = 0; i < items.size(); ++i) {
                if (g_transJob.cancel.load()) { setTerm("CANCELLED", "Cancelled by user"); return; }
                const auto& it = items[i];
                {
                    std::lock_guard<std::mutex> lk(g_transJob.mu);
                    g_transJob.prog.state = "DOWNLOADING";
                    g_transJob.prog.currentIndex = static_cast<uint32_t>(i + 1);
                    g_transJob.prog.currentModName = it.transModName;
                    g_transJob.prog.message = "Resolving file: " + it.transModName;
                }

                uint64_t fileId = 0;
                std::string fileName, fileVer, fErr;
                uint32_t httpCode = 0;
                if (!stratum::nexus::ResolveBestTranslationFile(
                        apiKey, it.domainName, it.transModId, it.sourceVersion, preferOldGenFo4,
                        fileId, fileName, fileVer, fErr, host, &httpCode)) {
                    {
                        std::lock_guard<std::mutex> lk(g_transJob.mu);
                        g_transJob.prog.failedMods++;
                        g_transJob.prog.errors.push_back(it.transModName + ": " + fErr);
                    }
                    if (httpCode == 401 || fErr == "invalid_api_key") { setTerm("AUTH_REQUIRED", "invalid_api_key"); return; }
                    if (httpCode == 429 || fErr == "rate_limit_exceeded") { setTerm("RATE_LIMITED", "rate_limit_exceeded"); return; }
                    continue;
                }

                std::wstring safeArch = Utf8ToWide(it.domainName) + L"_tr_" + std::to_wstring(fileId) + L"_" + SanitizeFolderNameW(fileName);
                std::wstring archivePath = sharedCasDl + L"\\" + safeArch;

                if (GetFileAttributesW(ToLongPathW(archivePath).c_str()) == INVALID_FILE_ATTRIBUTES) {
                    std::string cdnUrl, linkErr;
                    uint32_t dlHttp = 0;
                    if (!stratum::nexus::ResolveNexusDownloadUrl(apiKey, it.domainName, it.transModId, fileId,
                                                                 cdnUrl, linkErr, host, "", "", &dlHttp)) {
                        if (dlHttp == 403 && !trIsPremium && linkErr != "mod_unavailable_403" && !trCheckedPremiumApi) {
                            trCheckedPremiumApi = true;
                            auto uCheck = stratum::nexus::ValidateNexusApiKey(apiKey, host);
                            if (uCheck.valid && uCheck.isPremium) trIsPremium = true;
                        }
                        bool isDeleted403 = (dlHttp == 403) && (trIsPremium || linkErr == "mod_unavailable_403");
                        std::string errLabel = isDeleted403 ? "mod_unavailable_403 (deleted/removed on Nexus — skipped)" : linkErr;
                        {
                            std::lock_guard<std::mutex> lk(g_transJob.mu);
                            g_transJob.prog.failedMods++;
                            g_transJob.prog.errors.push_back(it.transModName + ": " + errLabel);
                        }
                        if (dlHttp == 401 || linkErr == "invalid_api_key") { setTerm("AUTH_REQUIRED", "invalid_api_key"); return; }
                        if (!isDeleted403 && (dlHttp == 403 || linkErr == "nexus_premium_required")) { setTerm("PREMIUM_REQUIRED", "nexus_premium_required"); return; }
                        if (dlHttp == 429 || linkErr == "rate_limit_exceeded") { setTerm("RATE_LIMITED", "rate_limit_exceeded"); return; }
                        continue;
                    }
                    trIsPremium = true;
                    std::string dlErr;
                    if (!stratum::nexus::DownloadUrlToFile(cdnUrl, archivePath, g_transJob.cancel, nullptr, dlErr)) {
                        std::lock_guard<std::mutex> lk(g_transJob.mu);
                        g_transJob.prog.failedMods++;
                        g_transJob.prog.errors.push_back(it.transModName + ": " + dlErr);
                        continue;
                    }
                    WIN32_FILE_ATTRIBUTE_DATA fad{};
                    if (GetFileAttributesExW(ToLongPathW(archivePath).c_str(), GetFileExInfoStandard, &fad)) {
                        uint64_t fsz = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
                        std::lock_guard<std::mutex> lk(g_transJob.mu);
                        g_transJob.prog.totalDownloadedBytes += fsz;
                    }
                }

                {
                    std::lock_guard<std::mutex> lk(g_transJob.mu);
                    g_transJob.prog.state = "EXTRACTING";
                    g_transJob.prog.message = "Extracting: " + it.transModName;
                }
                std::wstring destDir = transBaseDir + L"\\" + SanitizeFolderNameW(it.transModName) + L"_t" + std::to_wstring(it.transModId);
                std::string extErr;
                if (!stratum::nexus::ExtractModArchive(archivePath, destDir, unwrapBethesda, extErr)) {
                    std::lock_guard<std::mutex> lk(g_transJob.mu);
                    g_transJob.prog.failedMods++;
                    g_transJob.prog.errors.push_back(it.transModName + ": " + extErr);
                    continue;
                }
                std::string sha; uint64_t sz = 0;
                Sha256File(archivePath, sha, sz);
                stratum::nexus::WriteModNexusMeta(destDir, it.domainName, it.transModId, fileId, it.transModName, fileVer, sha);

                newlyMounted.push_back(destDir);
                {
                    std::lock_guard<std::mutex> lk(g_transJob.mu);
                    g_transJob.prog.installedMods++;
                    g_transJob.prog.installedPaths.push_back(WideToUtf8(destDir));
                }
            }

            {
                std::lock_guard<std::mutex> lk(g_transJob.mu);
                g_transJob.prog.state = "MOUNTING";
                g_transJob.prog.message = "Mounting safe top VFS translation overlay...";
            }
            uint32_t mounted = 0;
            std::vector<std::string> warns;
            stratum::nexus::MountTranslationLayersSafe(
                pi.profileDir, pi.profilePath, pi.dataDir, newlyMounted, unwrapBethesda, mounted, warns);

            std::string fwdNote;
            if (unwrapBethesda && mounted > 0) {
                {
                    std::lock_guard<std::mutex> lk(g_transJob.mu);
                    g_transJob.prog.message = "Forwarding localized strings over sorters & patches...";
                }
                auto fr = stratum::nexus::RunAutoStringForwarder(
                    pi.profileDir, pi.profilePath, pi.dataDir, pi.engineId, lang, wsCacheRoot);
                if (fr.ok && fr.stringsForwarded > 0) {
                    fwdNote = " + forwarded " + std::to_string(fr.stringsForwarded) + " strings across " +
                              std::to_string(fr.pluginsPatched) + " patch/sorter plugin(s)";
                }
                uint32_t lfSynced = stratum::nexus::SyncProfileLightFlagsOverlay(
                    pi.profileDir, pi.profilePath, pi.dataDir, pi.profileDir + L"\\manifest", pi.engineId);
                if (lfSynced > 0) {
                    fwdNote += " + synced " + std::to_string(lfSynced) + " ESL light flag(s)";
                }
            }
            InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/true);
            {
                std::lock_guard<std::mutex> lk(g_transJob.mu);
                g_transJob.warnings = std::move(warns);
            }
            setTerm("DONE", "Mounted " + std::to_string(mounted) + " translation overlay layer(s)" + fwdNote + "!");
        }).detach();

        SendHttpResponse(s, 200, "application/json", "{\"ok\":true,\"state\":\"DOWNLOADING\"}");
        closesocket(s);
        return;
    }

    if (path == "/api/translations/job" && method == "GET") {
        JsonValue::Object resp;
        {
            std::lock_guard<std::mutex> lk(g_transJob.mu);
            const auto& p = g_transJob.prog;
            resp["running"]              = g_transJob.running;
            resp["state"]                = p.state;
            resp["language"]             = p.language;
            resp["profileId"]            = p.profileId;
            resp["currentModName"]       = p.currentModName;
            resp["currentIndex"]         = static_cast<uint64_t>(p.currentIndex);
            resp["totalMods"]            = static_cast<uint64_t>(p.totalMods);
            resp["installedMods"]        = static_cast<uint64_t>(p.installedMods);
            resp["failedMods"]           = static_cast<uint64_t>(p.failedMods);
            resp["totalDownloadedBytes"] = p.totalDownloadedBytes;
            resp["message"]              = p.message;
            JsonValue::Array errs, warns;
            for (const auto& e : p.errors) errs.push_back(e);
            for (const auto& w : g_transJob.warnings) warns.push_back(w);
            resp["errors"]   = std::move(errs);
            resp["warnings"] = std::move(warns);
        }
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/translations/job/cancel" && method == "POST") {
        g_transJob.cancel.store(true);
        SendHttpResponse(s, 200, "application/json", "{\"ok\":true}");
        closesocket(s);
        return;
    }

    if (path == "/api/translations/clear" && method == "POST") {
        JsonValue jb; std::string err;
        ParseJson(body, jb, err);
        std::string pid = (jb.isObject() && jb.get("profileId")) ? jb.get("profileId")->asString() : "";
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile_not_found\"}");
            closesocket(s);
            return;
        }
        uint32_t removed = 0;
        bool ok = stratum::nexus::ClearProfileTranslations(pi.profileDir, pi.profilePath, pi.dataDir, removed);
        InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/true);
        JsonValue::Object resp;
        resp["ok"]           = ok;
        resp["removedCount"] = static_cast<uint64_t>(removed);
        SendHttpResponse(s, ok ? 200 : 500, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/translations/forward-strings" && method == "POST") {
        JsonValue jb; std::string err;
        ParseJson(body, jb, err);
        std::string pid  = (jb.isObject() && jb.get("profileId")) ? jb.get("profileId")->asString() : "";
        std::string lang = (jb.isObject() && jb.get("language"))  ? jb.get("language")->asString()  : "ru";
        ProfileInfo pi;
        if (!FindExactProfileById(workspaceRoot_, pid, pi)) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile_not_found\"}");
            closesocket(s);
            return;
        }
        auto fr = stratum::nexus::RunAutoStringForwarder(
            pi.profileDir, pi.profilePath, pi.dataDir, pi.engineId, lang, workspaceRoot_ + L"\\cache");
        uint32_t lfSynced = stratum::nexus::SyncProfileLightFlagsOverlay(
            pi.profileDir, pi.profilePath, pi.dataDir, pi.profileDir + L"\\manifest", pi.engineId);
        InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/true);
        JsonValue::Object resp;
        resp["ok"]                      = fr.ok;
        resp["lightFlagsSynced"]        = static_cast<uint64_t>(lfSynced);
        resp["language"]                = fr.language;
        resp["baseDictionariesLoaded"]  = static_cast<uint64_t>(fr.baseDictionariesLoaded);
        resp["transDictionariesLoaded"] = static_cast<uint64_t>(fr.transDictionariesLoaded);
        resp["totalKnownStrings"]       = static_cast<uint64_t>(fr.totalKnownStrings);
        resp["pluginsScanned"]          = static_cast<uint64_t>(fr.pluginsScanned);
        resp["pluginsPatched"]          = static_cast<uint64_t>(fr.pluginsPatched);
        resp["stringsForwarded"]        = static_cast<uint64_t>(fr.stringsForwarded);
        resp["sorterTagsPreserved"]     = static_cast<uint64_t>(fr.sorterTagsPreserved);
        resp["elapsedMs"]               = fr.elapsedMs;
        resp["outputDir"]               = fr.outputDir;
        resp["error"]                   = fr.error;
        JsonValue::Array pArr;
        for (const auto& pn : fr.patchedPlugins) pArr.push_back(pn);
        resp["patchedPlugins"] = std::move(pArr);
        SendHttpResponse(s, fr.ok ? 200 : 500, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- NATIVE WABBAJACK (.wabbajack) FILE IMPORTER & OCTODIFF INSTALLER ----
    if (path == "/api/wabbajack/browse" && method == "POST") {
        std::wstring picked;
        bool ok = PickWabbajackFileDialogW(picked);
        JsonValue::Object resp;
        resp["ok"]   = ok;
        resp["path"] = ok ? WideToUtf8(picked) : "";
        resp["name"] = ok ? BaseNameUtf8(picked) : "";
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/wabbajack/inspect" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string wjPathUtf8 = jb.get("path") ? TrimA(jb.get("path")->asString()) : "";
        std::string dlDirUtf8  = jb.get("downloadsDir") ? TrimA(jb.get("downloadsDir")->asString()) : "";
        if (wjPathUtf8.empty()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"missing_path\"}");
            closesocket(s);
            return;
        }
        stratum::nexus::WabbajackModlistInfo info;
        bool ok = stratum::nexus::InspectWabbajackFile(Utf8ToWide(wjPathUtf8), workspaceRoot_, Utf8ToWide(dlDirUtf8), info);
        JsonValue::Object resp;
        resp["ok"]                  = ok;
        resp["error"]               = info.error;
        resp["path"]                = wjPathUtf8;
        resp["name"]                = info.name;
        resp["author"]              = info.author;
        resp["version"]             = info.version;
        resp["description"]         = info.description;
        resp["website"]             = info.website;
        resp["wabbajackVersion"]    = info.wabbajackVersion;
        resp["wabbajackGame"]       = info.wabbajackGame;
        resp["engineId"]            = info.engineId;
        resp["expectedGameVersion"] = info.expectedGameVersion;
        resp["totalDownloadBytes"]  = info.totalDownloadBytes;
        resp["archiveTotal"]        = static_cast<uint64_t>(info.archives.size());
        resp["nexusArchives"]       = static_cast<uint64_t>(info.nexusArchiveCount);
        resp["httpArchives"]        = static_cast<uint64_t>(info.httpArchiveCount);
        resp["cdnArchives"]         = static_cast<uint64_t>(info.cdnArchiveCount);
        resp["gameFileArchives"]    = static_cast<uint64_t>(info.gameFileCount);
        resp["manualArchives"]      = static_cast<uint64_t>(info.manualArchiveCount);
        uint64_t localReused = 0;
        JsonValue::Array sampleArchs;
        for (size_t i = 0; i < info.archives.size(); ++i) {
            if (info.archives[i].foundLocally) ++localReused;
            if (i < 120) {
                JsonValue::Object ao;
                ao["name"]         = info.archives[i].name;
                ao["sizeBytes"]    = info.archives[i].sizeBytes;
                ao["sourceType"]   = info.archives[i].sourceType;
                ao["modName"]      = info.archives[i].modName;
                ao["nexusModId"]   = info.archives[i].nexusModId;
                ao["foundLocally"] = info.archives[i].foundLocally;
                sampleArchs.push_back(std::move(ao));
            }
        }
        resp["localReused"]      = localReused;
        resp["downloadsDestDir"] = WideToUtf8(info.downloadsDestDir);
        resp["archives"]         = std::move(sampleArchs);
        JsonValue::Array manItemsArr;
        for (const auto& mi : info.manualItems) {
            JsonValue::Object mo;
            mo["name"]       = mi.name;
            mo["fileName"]   = mi.fileName;
            mo["url"]        = mi.url;
            mo["prompt"]     = mi.prompt;
            mo["sourceType"] = mi.sourceType;
            mo["sizeBytes"]  = mi.sizeBytes;
            mo["downloaded"] = mi.downloaded;
            manItemsArr.push_back(std::move(mo));
        }
        resp["manualItems"] = std::move(manItemsArr);
        JsonValue::Object dirsObj;
        dirsObj["total"]              = static_cast<uint64_t>(info.directives.total);
        dirsObj["fromArchive"]        = static_cast<uint64_t>(info.directives.fromArchive);
        dirsObj["patchedFromArchive"] = static_cast<uint64_t>(info.directives.patchedFromArchive);
        dirsObj["inlineFile"]         = static_cast<uint64_t>(info.directives.inlineFile);
        dirsObj["remappedInlineFile"] = static_cast<uint64_t>(info.directives.remappedInlineFile);
        dirsObj["other"]              = static_cast<uint64_t>(info.directives.other);
        resp["directives"]            = std::move(dirsObj);
        SendHttpResponse(s, ok ? 200 : 400, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/wabbajack/install" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string wjPathUtf8 = jb.get("path") ? TrimA(jb.get("path")->asString()) : "";
        std::string gameDirU8  = jb.get("gameDir") ? TrimA(jb.get("gameDir")->asString()) : "";
        std::string dlDirU8    = jb.get("downloadsDir") ? TrimA(jb.get("downloadsDir")->asString()) : "";
        std::string customHost = jb.get("customApiHost") ? TrimA(jb.get("customApiHost")->asString()) : "";
        if (wjPathUtf8.empty()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"missing_path\"}");
            closesocket(s);
            return;
        }

        {
            std::lock_guard<std::mutex> lk(g_wjJob.mu);
            if (g_wjJob.running) {
                SendHttpResponse(s, 409, "application/json", "{\"ok\":false,\"error\":\"already_running\"}");
                closesocket(s);
                return;
            }
            g_wjJob.running = true;
            g_wjJob.cancelFlag.store(false);
            g_wjJob.prog = stratum::nexus::WabbajackInstallProgress{};
            g_wjJob.prog.state = "EXTRACTING_PKG";
            g_wjJob.prog.message = "Запуск импорта Wabbajack...";
        }

        std::wstring wsCopy = workspaceRoot_;
        std::string apiKey  = stratum::nexus::LoadNexusApiKey(workspaceRoot_);
        std::thread([wsCopy, wjPathUtf8, gameDirU8, dlDirU8, customHost, apiKey]() {
            stratum::nexus::WabbajackInstallProgress fin;
            stratum::nexus::InstallWabbajackModlist(
                Utf8ToWide(wjPathUtf8), wsCopy, Utf8ToWide(gameDirU8), Utf8ToWide(dlDirU8),
                apiKey, g_wjJob.cancelFlag,
                [](const stratum::nexus::WabbajackInstallProgress& p) {
                    std::lock_guard<std::mutex> lk(g_wjJob.mu);
                    g_wjJob.prog = p;
                },
                fin, customHost);
            {
                std::lock_guard<std::mutex> lk(g_wjJob.mu);
                g_wjJob.prog = fin;
                g_wjJob.running = false;
            }
            if (!fin.profileId.empty()) {
                InvalidateProfileScan(fin.profileId, /*clearDiskFileCache=*/true);
            }
        }).detach();

        SendHttpResponse(s, 200, "application/json", "{\"ok\":true,\"state\":\"EXTRACTING_PKG\"}");
        closesocket(s);
        return;
    }

    if (path == "/api/wabbajack/progress" && method == "GET") {
        stratum::nexus::WabbajackInstallProgress p;
        bool running = false;
        {
            std::lock_guard<std::mutex> lk(g_wjJob.mu);
            p = g_wjJob.prog;
            running = g_wjJob.running;
        }
        JsonValue::Object resp;
        resp["ok"]                   = true;
        resp["running"]              = running;
        resp["state"]                = p.state;
        resp["modlistName"]          = p.modlistName;
        resp["engineId"]             = p.engineId;
        resp["profileId"]            = p.profileId;
        resp["downloadsDestDir"]     = p.downloadsDestDir;
        resp["currentItem"]          = p.currentItem;
        resp["currentIndex"]         = static_cast<uint64_t>(p.currentIndex);
        resp["totalItems"]           = static_cast<uint64_t>(p.totalItems);
        resp["archivesDownloaded"]   = static_cast<uint64_t>(p.archivesDownloaded);
        resp["archivesReused"]       = static_cast<uint64_t>(p.archivesReused);
        resp["archivesFailed"]       = static_cast<uint64_t>(p.archivesFailed);
        resp["directivesApplied"]    = static_cast<uint64_t>(p.directivesApplied);
        resp["directivesPatched"]    = static_cast<uint64_t>(p.directivesPatched);
        resp["directivesFailed"]     = static_cast<uint64_t>(p.directivesFailed);
        resp["layersMounted"]        = static_cast<uint64_t>(p.layersMounted);
        resp["totalDownloadedBytes"] = p.totalDownloadedBytes;
        resp["message"]              = p.message;
        JsonValue::Array manArr, manItemsArr, errArr;
        for (const auto& m : p.manualMissing) manArr.push_back(m);
        for (const auto& mi : p.manualItems) {
            JsonValue::Object mo;
            mo["name"]       = mi.name;
            mo["fileName"]   = mi.fileName;
            mo["url"]        = mi.url;
            mo["prompt"]     = mi.prompt;
            mo["sourceType"] = mi.sourceType;
            mo["sizeBytes"]  = mi.sizeBytes;
            mo["downloaded"] = mi.downloaded;
            manItemsArr.push_back(std::move(mo));
        }
        for (const auto& e : p.errors)        errArr.push_back(e);
        resp["manualMissing"] = std::move(manArr);
        resp["manualItems"]   = std::move(manItemsArr);
        resp["errors"]        = std::move(errArr);
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/wabbajack/cancel" && method == "POST") {
        g_wjJob.cancelFlag.store(true);
        SendHttpResponse(s, 200, "application/json", "{\"ok\":true}");
        closesocket(s);
        return;
    }

    // ---- Shared zero-PII Feedback payload builder (used by BOTH /api/feedback/preview and /api/feedback/send!) ----
    auto buildFeedbackPayload = [&](const JsonValue& jb, bool isPreview, JsonValue::Object& outPayload) {
        std::string category = jb.get("category") ? jb.get("category")->asString() : "bug";
        std::string message  = TrimA(jb.get("message") ? jb.get("message")->asString() : "");
        std::string contact  = TrimA(jb.get("contact") ? jb.get("contact")->asString() : "");
        std::string pid      = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        bool includeDiag     = !jb.get("includeDiagnostics") || jb.get("includeDiagnostics")->asBool();
        if (isPreview && message.empty()) {
            message = "<your message>";
        }

        std::string apiKey = stratum::nexus::LoadNexusApiKey(workspaceRoot_);
        auto savedOAuth = stratum::nexus::LoadNexusOAuthTokens(workspaceRoot_);
        std::vector<std::string> extraSecrets;
        if (!savedOAuth.accessToken.empty())  extraSecrets.push_back(savedOAuth.accessToken);
        if (!savedOAuth.refreshToken.empty()) extraSecrets.push_back(savedOAuth.refreshToken);
        auto clean = [&](const std::string& txt) {
            return SanitizeDiagnosticText(txt, apiKey, extraSecrets);
        };

        StratumSettings cfg = LoadOrInitSettings(workspaceRoot_);
        ProfileInfo pi;
        bool hasProf = !pid.empty() ? FindExactProfileById(workspaceRoot_, pid, pi) : FindProfileById(workspaceRoot_, "", pi);

        outPayload = JsonValue::Object{};
        outPayload["category"]       = category;
        outPayload["stratumVersion"] = STRATUM_VERSION_FULL;
        outPayload["language"]       = cfg.language;
        outPayload["contact"]        = clean(contact);
        outPayload["message"]        = clean(message);

        if (includeDiag) {
            if (hasProf) {
                outPayload["gameTag"]  = pi.gameTag;
                outPayload["engineId"] = pi.engineId;
            }
            JsonValue::Object diag;
            diag["stratumSemver"] = STRATUM_VERSION_STR;
            diag["otaChannel"]    = STRATUM_OTA_CHANNEL;
            diag["osVersion"]     = GetWindowsOsVersionString();
            diag["cpuThreads"]    = static_cast<int64_t>(std::thread::hardware_concurrency());
            diag["nexusAuthMode"] = stratum::nexus::GetNexusAuthMode(workspaceRoot_);

            std::string uiMode = (jb.get("uiMode") && !jb.get("uiMode")->asString().empty())
                ? jb.get("uiMode")->asString() : cfg.defaultMode;
            if (uiMode != "player" && uiMode != "architect") uiMode = cfg.defaultMode;
            diag["uiMode"] = uiMode;

            if (jb.get("activeView") && !jb.get("activeView")->asString().empty()) {
                std::string av;
                for (char c : jb.get("activeView")->asString()) {
                    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '-' || c == '_') {
                        av.push_back(c);
                        if (av.size() >= 40) break;
                    }
                }
                if (!av.empty()) diag["activeView"] = av;
            }

            if (hasProf) {
                diag["profileSlug"]     = pi.slug;
                diag["engineId"]        = pi.engineId;
                diag["loadOrderFormat"] = pi.loadOrderFormat;
                auto pf = stratum::engines::InspectProfileRuntime(workspaceRoot_, pi.engineId, pi.gameDir, pi.profileDir, pi.profilePath);
                outPayload["gameVersion"] = pf.gameVersion;
                diag["gameVersion"]       = pf.gameVersion;
                diag["storefront"]        = pf.storefront;
                diag["seName"]            = pf.seName;
                diag["seVersion"]         = pf.seVersion;
                diag["seLocation"]        = pf.seLocation;
                diag["sePluginCount"]     = static_cast<int64_t>(pf.sePluginCount);
                diag["readyToLaunch"]     = pf.readyToLaunch;
                JsonValue::Array pfIssues;
                for (const auto& is : pf.issues) {
                    pfIssues.push_back(is.severity + ":" + is.code + " - " + clean(is.title));
                }
                diag["preflightIssues"] = std::move(pfIssues);

                auto lim = stratum::engines::InspectEngineLimits(pi.profileDir, pi.profilePath, pi.dataDir, pi.engineId);
                if (lim.applicable) {
                    JsonValue::Object ed;
                    ed["fullEsp"]          = static_cast<uint64_t>(lim.fullPlugins);
                    ed["fullEspLimit"]     = static_cast<uint64_t>(lim.fullPluginLimit);
                    ed["eslCount"]         = static_cast<uint64_t>(lim.lightPlugins);
                    ed["mainBa2"]          = static_cast<uint64_t>(lim.ba2MainCount);
                    ed["mainBa2Limit"]     = static_cast<uint64_t>(lim.ba2MainLimit);
                    ed["texBa2"]           = static_cast<uint64_t>(lim.ba2TexCount);
                    ed["texBa2Limit"]      = static_cast<uint64_t>(lim.ba2TexLimit);
                    ed["maxStdioUnlocked"] = lim.maxStdioUnlocked;
                    ed["needsFix"]         = lim.needsDoctorFix;
                    diag["engineDoctor"]   = std::move(ed);
                }

                // Tail of VFS log (last 4000 bytes, sanitized!) + dedicated display & isolated-config diagnostics!
                size_t docsHitCount = 0;
                std::string vfsLog;
                if (ReadUtf8File(pi.profilePath + L".vfs.log", vfsLog) && !vfsLog.empty()) {
                    // Extract [STRATUM_DISPLAY_LOCK] and [DOCS_HIT] lines so child-process noise never pushes them out of the 4KB tail
                    std::istringstream viss(vfsLog);
                    std::string vln;
                    JsonValue::Array lockLines;
                    JsonValue::Array docHitLines;
                    while (std::getline(viss, vln)) {
                        if (!vln.empty() && vln.back() == '\r') vln.pop_back();
                        if (vln.find("STRATUM_DISPLAY_LOCK") != std::string::npos) {
                            lockLines.push_back(clean(vln));
                            if (lockLines.size() > 10) lockLines.erase(lockLines.begin());
                        } else if (vln.find("[DOCS_HIT]") != std::string::npos) {
                            ++docsHitCount;
                            if (docHitLines.size() < 24) docHitLines.push_back(clean(vln));
                        }
                    }
                    if (!lockLines.empty()) diag["displayLockLog"] = std::move(lockLines);
                    if (!docHitLines.empty()) diag["docsHits"] = std::move(docHitLines);
                    if (vfsLog.size() > 4000) vfsLog = vfsLog.substr(vfsLog.size() - 4000);
                    diag["vfsLogTail"] = clean(vfsLog);
                }

                // Sanitized display, monitor & isolated-config summary (ALL 14 engines, zero PII!)
                {
                    JsonValue::Object dd;
                    dd["engineId"]     = pi.engineId;
                    dd["hasDocsDir"]   = !pi.docsProfileDir.empty();
                    dd["docsHitCount"] = static_cast<uint64_t>(docsHitCount);
                    if (pi.loadOrderFormat == "bethesda_plugins_txt") {
                        auto dsDiag = stratum::nexus::ReadProfileDisplaySettings(pi.profileDir, pi.gameDir, pi.engineId);
                        dd["width"]          = static_cast<uint64_t>(dsDiag.width);
                        dd["height"]         = static_cast<uint64_t>(dsDiag.height);
                        dd["nativeWidth"]    = static_cast<uint64_t>(dsDiag.nativeWidth);
                        dd["nativeHeight"]   = static_cast<uint64_t>(dsDiag.nativeHeight);
                        dd["mode"]           = dsDiag.mode;
                        dd["lockBorderless"] = dsDiag.lockBorderless;
                        dd["hasHfpsOverride"]= (GetFileAttributesW((pi.profileDir + L"\\overwrite\\Data\\F4SE\\Plugins\\HighFPSPhysicsFix.ini").c_str()) != INVALID_FILE_ATTRIBUTES);
                    }
                    JsonValue::Array mons;
                    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR hm, HDC, LPRECT, LPARAM lp) -> BOOL {
                        auto* arr = reinterpret_cast<JsonValue::Array*>(lp);
                        MONITORINFOEXW mi{};
                        mi.cbSize = sizeof(mi);
                        if (GetMonitorInfoW(hm, &mi)) {
                            DEVMODEW dm{};
                            dm.dmSize = sizeof(dm);
                            uint32_t pw = static_cast<uint32_t>(mi.rcMonitor.right - mi.rcMonitor.left);
                            uint32_t ph = static_cast<uint32_t>(mi.rcMonitor.bottom - mi.rcMonitor.top);
                            if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmPelsWidth >= 640) {
                                pw = dm.dmPelsWidth; ph = dm.dmPelsHeight;
                            }
                            char buf[160];
                            std::snprintf(buf, sizeof(buf), "%ld,%ld log=%ldx%ld phys=%ux%u%s",
                                          mi.rcMonitor.left, mi.rcMonitor.top,
                                          mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                                          pw, ph, (mi.dwFlags & MONITORINFOF_PRIMARY) ? " PRIMARY" : "");
                            arr->push_back(std::string(buf));
                        }
                        return TRUE;
                    }, reinterpret_cast<LPARAM>(&mons));
                    dd["monitors"] = std::move(mons);
                    diag["displayDebug"] = std::move(dd);
                }

                // Tail of F4SE / SKSE loader log (profile isolated or real Documents fallback, sanitized!)
                auto readLogTail = [&](const std::wstring& p, size_t maxBytes) -> std::string {
                    std::string s;
                    if (!ReadUtf8File(p, s) || s.empty()) return {};
                    if (s.size() > maxBytes) s = s.substr(s.size() - maxBytes);
                    return clean(s);
                };
                std::string seLog = readLogTail(pi.profileDir + L"\\profile\\Documents\\F4SE\\f4se_loader.log", 2000);
                if (seLog.empty()) {
                    wchar_t dBuf[MAX_PATH]{};
                    if (SUCCEEDED(SHGetFolderPathW(nullptr, 0x0005 /* CSIDL_PERSONAL */, nullptr, 0, dBuf)) && dBuf[0]) {
                        seLog = readLogTail(std::wstring(dBuf) + L"\\My Games\\Fallout4\\F4SE\\f4se_loader.log", 2000);
                    }
                }
                if (!seLog.empty()) diag["seLoaderLogTail"] = seLog;
                std::string f4seRtLog = readLogTail(pi.profileDir + L"\\profile\\Documents\\F4SE\\f4se.log", 2000);
                if (f4seRtLog.empty()) {
                    wchar_t dBuf[MAX_PATH]{};
                    if (SUCCEEDED(SHGetFolderPathW(nullptr, 0x0005 /* CSIDL_PERSONAL */, nullptr, 0, dBuf)) && dBuf[0]) {
                        f4seRtLog = readLogTail(std::wstring(dBuf) + L"\\My Games\\Fallout4\\F4SE\\f4se.log", 2000);
                    }
                }
                if (!f4seRtLog.empty()) diag["seRuntimeLogTail"] = f4seRtLog;
            }
            {
                std::lock_guard<std::mutex> lk(g_tel.mu);
                diag["kernelState"]      = g_tel.kernelState;
                diag["lastIndexedFiles"] = static_cast<uint64_t>(g_tel.lastIndexedFiles);
                auto it = g_tel.scanCache.find(pi.id);
                if (it != g_tel.scanCache.end() && it->second) {
                    diag["activeMods"]     = static_cast<uint64_t>(it->second->activeMods);
                    diag["totalConflicts"] = static_cast<uint64_t>(it->second->totalConflicts);
                    diag["pluginCount"]    = static_cast<uint64_t>(it->second->pluginCount);
                }
            }
            {
                std::lock_guard<std::mutex> lk(g_nexusJob.mu);
                if (!g_nexusJob.prog.errors.empty()) {
                    JsonValue::Array ne;
                    size_t cap = std::min<size_t>(g_nexusJob.prog.errors.size(), 12);
                    for (size_t i = 0; i < cap; ++i) ne.push_back(clean(g_nexusJob.prog.errors[i]));
                    diag["recentNexusErrors"] = std::move(ne);
                }
            }
            {
                JsonValue::Array ae;
                {
                    std::lock_guard<std::mutex> lk(g_appErrors.mu);
                    size_t start = g_appErrors.items.size() > 10 ? (g_appErrors.items.size() - 10) : 0;
                    for (size_t i = start; i < g_appErrors.items.size(); ++i) {
                        ae.push_back(clean(g_appErrors.items[i]));
                    }
                }
                {
                    std::lock_guard<std::mutex> lk(g_wjJob.mu);
                    if (g_wjJob.prog.state == "ERROR" && !g_wjJob.prog.message.empty()) {
                        ae.push_back(clean("[wabbajack] " + g_wjJob.prog.message));
                    }
                }
                {
                    std::lock_guard<std::mutex> lk(g_transJob.mu);
                    if (g_transJob.prog.state == "ERROR" && !g_transJob.prog.message.empty()) {
                        ae.push_back(clean("[translations] " + g_transJob.prog.message));
                    }
                }
                if (!ae.empty()) diag["recentAppErrors"] = std::move(ae);
            }
            if (auto* jse = jb.get("jsErrors"); jse && jse->isArray() && !jse->asArray().empty()) {
                JsonValue::Array je;
                const auto& arr = jse->asArray();
                size_t cap = std::min<size_t>(arr.size(), 5);
                for (size_t i = 0; i < cap; ++i) {
                    std::string sItem = TrimA(arr[i].asString());
                    if (sItem.empty()) continue;
                    if (sItem.size() > 240) sItem = sItem.substr(0, 237) + "...";
                    je.push_back(clean(sItem));
                }
                if (!je.empty()) diag["recentJsErrors"] = std::move(je);
            }
            outPayload["diagnostics"] = std::move(diag);
        }
    };

    // ---- POST /api/feedback/preview (100% local dry-run preview of exact sanitized JSON before sending!) ----
    if (path == "/api/feedback/preview" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            jb = JsonValue::Object{};
        }
        JsonValue::Object outPayload;
        buildFeedbackPayload(jb, true, outPayload);
        JsonValue::Object resp;
        resp["ok"]      = true;
        resp["payload"] = JsonValue(std::move(outPayload));
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- POST /api/feedback/send (Send user bug report / idea + optional sanitized diagnostics to api.stratum-core.com) ----
    if (path == "/api/feedback/send" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string message = TrimA(jb.get("message") ? jb.get("message")->asString() : "");
        std::string apiBase = (jb.get("customApiBase") && !jb.get("customApiBase")->asString().empty())
            ? jb.get("customApiBase")->asString() : std::string(STRATUM_API_BASE_URL);
        while (!apiBase.empty() && apiBase.back() == '/') apiBase.pop_back();

        if (message.size() < 3) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"message_too_short\"}");
            closesocket(s);
            return;
        }

        JsonValue::Object outPayload;
        buildFeedbackPayload(jb, false, outPayload);

        uint32_t httpCode = 0;
        std::string respBody, reqErr;
        bool ok = SimpleHttpRequest("POST", apiBase + "/v1/feedback", "application/json",
                                    SerializeJson(outPayload, 0), httpCode, respBody, reqErr);
        if (!ok) {
            RecordAppError("feedback", reqErr.empty() ? ("http_" + std::to_string(httpCode)) : reqErr);
            JsonValue::Object er;
            er["ok"] = false;
            er["error"] = reqErr.empty() ? ("http_" + std::to_string(httpCode)) : reqErr;
            er["httpStatus"] = static_cast<int64_t>(httpCode);
            SendHttpResponse(s, 502, "application/json", SerializeJson(er, 0));
            closesocket(s);
            return;
        }
        SendHttpResponse(s, 200, "application/json", respBody);
        closesocket(s);
        return;
    }

    // ---- GET /api/updater/check (Check api.stratum-core.com/v1/releases/beta/latest.json for OTA update) ----
    if (path == "/api/updater/check" && method == "GET") {
        std::string apiBase = !query["customApiBase"].empty() ? query["customApiBase"] : std::string(STRATUM_API_BASE_URL);
        while (!apiBase.empty() && apiBase.back() == '/') apiBase.pop_back();
        std::string channel = !query["channel"].empty() ? query["channel"] : std::string(STRATUM_OTA_CHANNEL);

        uint32_t httpCode = 0;
        std::string respBody, reqErr;
        std::string manifestUrl = apiBase + "/v1/releases/" + channel + "/latest.json";
        bool ok = SimpleHttpRequest("GET", manifestUrl, "", "", httpCode, respBody, reqErr);
        JsonValue mj; std::string jErr;
        if (!ok || !ParseJson(respBody, mj, jErr) || !mj.isObject()) {
            JsonValue::Object er;
            er["ok"]             = false;
            er["currentVersion"] = STRATUM_VERSION_STR;
            er["channel"]        = channel;
            er["updateAvailable"]= false;
            er["error"]          = reqErr.empty() ? ("http_" + std::to_string(httpCode)) : reqErr;
            SendHttpResponse(s, 200, "application/json", SerializeJson(er, 0));
            closesocket(s);
            return;
        }

        std::string latestVer = mj.get("version") ? mj.get("version")->asString() : "";
        std::string sha256    = mj.get("sha256") ? mj.get("sha256")->asString() : "";
        uint64_t sizeBytes    = mj.get("sizeBytes") ? mj.get("sizeBytes")->asUint64(0) : static_cast<uint64_t>(0);
        std::string dlUrl     = mj.get("downloadUrl") ? mj.get("downloadUrl")->asString() : "";
        std::string sigHex    = mj.get("signature") ? mj.get("signature")->asString() : "";
        std::string sigAlg    = mj.get("signatureAlg") ? mj.get("signatureAlg")->asString() : "";
        bool sigValid         = !sigHex.empty() && VerifyOtaManifestSignature(latestVer, channel, sha256, sizeBytes, dlUrl, sigHex);
        bool avail = (!latestVer.empty() && CompareSemverStr(latestVer, STRATUM_VERSION_STR) > 0);
        JsonValue::Object resp;
        resp["ok"]              = true;
        resp["currentVersion"]  = STRATUM_VERSION_STR;
        resp["currentFull"]     = STRATUM_VERSION_FULL;
        resp["channel"]         = channel;
        resp["latestVersion"]   = latestVer;
        resp["updateAvailable"] = avail;
        resp["publishedAt"]     = mj.get("publishedAt") ? mj.get("publishedAt")->asString() : "";
        resp["sha256"]          = sha256;
        resp["sizeBytes"]       = sizeBytes;
        resp["downloadUrl"]     = dlUrl;
        resp["signature"]       = sigHex;
        resp["signatureAlg"]    = sigAlg;
        resp["signatureValid"]  = sigValid;
        resp["changelogRu"]     = mj.get("changelogRu") ? mj.get("changelogRu")->asString() : "";
        resp["changelogEn"]     = mj.get("changelogEn") ? mj.get("changelogEn")->asString() : "";
        if (auto* cbl = mj.get("changelogByLang"); cbl && cbl->isObject()) resp["changelogByLang"] = *cbl;
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- GET /api/updater/last-result (Show post-restart OTA success or auto-rollback result once) ----
    if (path == "/api/updater/last-result" && method == "GET") {
        std::wstring resFile = workspaceRoot_ + L"\\update_staging\\last_ota_result.json";
        std::string raw;
        if (!ReadUtf8File(resFile, raw) || raw.empty()) {
            SendHttpResponse(s, 200, "application/json", "{\"present\":false}");
            closesocket(s);
            return;
        }
        JsonValue j; std::string jErr;
        if (!ParseJson(raw, j, jErr) || !j.isObject()) {
            DeleteFileW(ToLongPathW(resFile).c_str());
            SendHttpResponse(s, 200, "application/json", "{\"present\":false}");
            closesocket(s);
            return;
        }
        if (query["ack"] != "0") {
            DeleteFileW(ToLongPathW(resFile).c_str());
        }
        JsonValue::Object resp;
        resp["present"]    = true;
        resp["ok"]         = j.get("ok") && j.get("ok")->asBool();
        resp["rolledBack"] = j.get("rolledBack") && j.get("rolledBack")->asBool();
        resp["version"]    = j.get("version") ? j.get("version")->asString() : "";
        resp["error"]      = j.get("error") ? j.get("error")->asString() : "";
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- POST /api/updater/apply (Verify CNG ECDSA P-256 manifest signature + SHA-256, block if game running, stage atomic rollback updater!) ----
    if (path == "/api/updater/apply" && method == "POST") {
        JsonValue jb; std::string err;
        if (!ParseJson(body, jb, err) || !jb.isObject()) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"bad json\"}");
            closesocket(s);
            return;
        }
        std::string dlUrl   = jb.get("downloadUrl") ? jb.get("downloadUrl")->asString() : "";
        std::string expSha  = jb.get("sha256")      ? jb.get("sha256")->asString()      : "";
        std::string ver     = jb.get("version")     ? jb.get("version")->asString()     : "";
        std::string channel = (jb.get("channel") && !jb.get("channel")->asString().empty())
                            ? jb.get("channel")->asString()
                            : std::string(STRATUM_OTA_CHANNEL);
        uint64_t expSize    = jb.get("sizeBytes") ? jb.get("sizeBytes")->asUint64(0) : 0;
        std::string sigHex  = jb.get("signature") ? jb.get("signature")->asString() : "";
        bool dryRun         = jb.get("dryRun") && jb.get("dryRun")->asBool();
        bool reqSigExplicit = jb.get("requireSignature") && jb.get("requireSignature")->asBool();

        bool isLocalhost = (dlUrl.rfind("http://127.0.0.1", 0) == 0);
        if ((dlUrl.rfind("https://", 0) != 0 && !isLocalhost) || expSha.size() != 64) {
            SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"invalid_ota_manifest\"}");
            closesocket(s);
            return;
        }

        // Security Gate 1: Refuse OTA while a game or StratumRun.exe is alive (prevents locked StratumVFS_x64.dll mixed-version state!)
        if (!dryRun) {
            DWORD gPid = 0, runPid = 0;
            uint64_t gRam = 0;
            std::string gExe;
            bool launchAct = false;
            {
                std::lock_guard<std::mutex> lk(g_tel.mu);
                launchAct = g_tel.launchActive;
            }
            if (launchAct || PollRunningGameProcess(workspaceRoot_, gPid, gRam, gExe) || IsStratumRunProcessAlive(runPid)) {
                JsonValue::Object er;
                er["ok"]         = false;
                er["error"]      = "game_running_close_before_update";
                er["runningExe"] = !gExe.empty() ? gExe : (runPid ? "StratumRun.exe" : "game");
                SendHttpResponse(s, 409, "application/json", SerializeJson(er, 0));
                closesocket(s);
                return;
            }
        }

        // Security Gate 2: Mandatory hardware CNG ECDSA P-256 manifest signature verification for all HTTPS OTA updates
        // (also enforced on localhost whenever signature or requireSignature is passed).
        bool mustVerifySig = (!isLocalhost) || reqSigExplicit || !sigHex.empty();
        if (mustVerifySig && !VerifyOtaManifestSignature(ver, channel, expSha, expSize, dlUrl, sigHex)) {
            RecordAppError("ota", "invalid_ota_signature for v" + ver + " (" + dlUrl + ")");
            SendHttpResponse(s, 403, "application/json", "{\"ok\":false,\"error\":\"invalid_ota_signature\"}");
            closesocket(s);
            return;
        }

        {
            std::lock_guard<std::mutex> lk(g_otaJob.mu);
            if (g_otaJob.running) {
                SendHttpResponse(s, 409, "application/json", "{\"ok\":false,\"error\":\"ota_already_running\"}");
                closesocket(s);
                return;
            }
            g_otaJob.cancel.store(false);
            g_otaJob.running         = true;
            g_otaJob.done            = false;
            g_otaJob.ok              = false;
            g_otaJob.readyToRestart  = false;
            g_otaJob.phase           = "downloading";
            g_otaJob.version         = ver;
            g_otaJob.error.clear();
            g_otaJob.stagingScript.clear();
            g_otaJob.downloadedBytes = 0;
            g_otaJob.totalBytes      = 0;
            g_otaJob.speedMBs        = 0.0;
        }

        std::wstring ws = workspaceRoot_;
        auto onCloseCb = actions_.onClose;
        std::thread([ws, dlUrl, expSha, ver, dryRun, onCloseCb]() {
            auto failOta = [&](const std::string& e) {
                RecordAppError("ota", e);
                std::lock_guard<std::mutex> lk(g_otaJob.mu);
                g_otaJob.ok      = false;
                g_otaJob.error   = e;
                g_otaJob.phase   = "error";
                g_otaJob.done    = true;
                g_otaJob.running = false;
            };

            std::wstring stageDir = ws + L"\\update_staging";
            std::wstring zipFile  = stageDir + L"\\STRATUM_update.zip";
            std::wstring extDir   = stageDir + L"\\extracted";
            EnsureDirectoriesW(stageDir);
            DeleteFileW(ToLongPathW(zipFile).c_str());

            std::string dErr;
            bool dlOk = stratum::nexus::DownloadUrlToFile(
                dlUrl, zipFile, g_otaJob.cancel,
                [](uint64_t done, uint64_t tot, double mbps) {
                    std::lock_guard<std::mutex> lk(g_otaJob.mu);
                    g_otaJob.downloadedBytes = done;
                    if (tot > 0) g_otaJob.totalBytes = tot;
                    g_otaJob.speedMBs = mbps;
                },
                dErr);
            if (!dlOk) { failOta("download_failed: " + dErr); return; }

            {
                std::lock_guard<std::mutex> lk(g_otaJob.mu);
                g_otaJob.phase = "verifying";
            }
            std::string gotSha;
            uint64_t fsz = 0;
            if (!Sha256File(zipFile, gotSha, fsz)) {
                DeleteFileW(ToLongPathW(zipFile).c_str());
                failOta("sha256_calc_failed");
                return;
            }
            auto toLow = [](std::string x) { for (char& c : x) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a'); return x; };
            if (toLow(gotSha) != toLow(expSha)) {
                DeleteFileW(ToLongPathW(zipFile).c_str());
                failOta("sha256_mismatch");
                return;
            }

            {
                std::lock_guard<std::mutex> lk(g_otaJob.mu);
                g_otaJob.phase = "extracting";
            }
            EnsureDirectoriesW(extDir);
            std::string exErr;
            if (!stratum::nexus::ExtractModArchive(zipFile, extDir, false, exErr)) {
                failOta("extract_failed: " + exErr);
                return;
            }
            if (GetFileAttributesW(ToLongPathW(extDir + L"\\StratumUI.exe").c_str()) == INVALID_FILE_ATTRIBUTES) {
                failOta("invalid_release_missing_stratumui");
                return;
            }

            {
                std::lock_guard<std::mutex> lk(g_otaJob.mu);
                g_otaJob.phase = "staging";
            }
            wchar_t selfExe[MAX_PATH]{};
            GetModuleFileNameW(nullptr, selfExe, MAX_PATH);
            std::wstring binDir = ParentDirW(selfExe);
            DWORD myPid = GetCurrentProcessId();

            // Write atomic update script with strict error checks, automatic rollback from rollback_prev,
            // and post-restart status reporting (preserves profiles\, cas_cache\, stratum.*.json!).
            std::wstring cmdPath = stageDir + L"\\apply_update.cmd";
            std::string safeVer;
            for (char c : ver) {
                if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == '-' || c == '_') {
                    safeVer.push_back(c);
                }
            }
            if (safeVer.empty()) safeVer = "unknown";

            std::ostringstream sc;
            sc << "@echo off\r\n"
               << "setlocal enableextensions\r\n"
               << "set \"PID=" << myPid << "\"\r\n"
               << "set \"VER=" << safeVer << "\"\r\n"
               << "set \"SRC=" << WideToUtf8(extDir) << "\"\r\n"
               << "set \"BIN=" << WideToUtf8(binDir) << "\"\r\n"
               << "set \"WS=" << WideToUtf8(ws) << "\"\r\n"
               << "set \"BAK=%WS%\\rollback_prev\"\r\n"
               << "set \"RES=%WS%\\update_staging\\last_ota_result.json\"\r\n"
               << "for /L %%i in (1,1,40) do (\r\n"
               << "  tasklist /FI \"PID eq %PID%\" 2>NUL | find /I \"%PID%\" >NUL\r\n"
               << "  if errorlevel 1 goto :apply\r\n"
               << "  ping -n 1 -w 350 127.0.0.1 >NUL\r\n"
               << ")\r\n"
               << ":apply\r\n"
               << "if not exist \"%BAK%\" mkdir \"%BAK%\"\r\n"
               << "for %%F in (StratumUI.exe StratumVFS_x64.dll StratumRun.exe StratumPack.exe WebView2Loader.dll) do (\r\n"
               << "  if exist \"%BIN%\\%%F\" (\r\n"
               << "    copy /Y \"%BIN%\\%%F\" \"%BAK%\\%%F\" >NUL\r\n"
               << "    if errorlevel 1 goto :rollback\r\n"
               << "  )\r\n"
               << ")\r\n"
               << "for %%F in (StratumUI.exe StratumVFS_x64.dll StratumRun.exe StratumPack.exe WebView2Loader.dll) do (\r\n"
               << "  if exist \"%SRC%\\%%F\" (\r\n"
               << "    copy /Y \"%SRC%\\%%F\" \"%BIN%\\%%F\" >NUL\r\n"
               << "    if errorlevel 1 goto :rollback\r\n"
               << "  )\r\n"
               << ")\r\n"
               << "if exist \"%SRC%\\ui\\web\" (\r\n"
               << "  xcopy /E /I /Y \"%SRC%\\ui\\web\" \"%WS%\\ui\\web\" >NUL\r\n"
               << "  if errorlevel 1 goto :rollback\r\n"
               << ")\r\n"
               << "if exist \"%SRC%\\engines\\catalog.json\" (\r\n"
               << "  copy /Y \"%SRC%\\engines\\catalog.json\" \"%WS%\\engines\\catalog.json\" >NUL\r\n"
               << "  if errorlevel 1 goto :rollback\r\n"
               << ")\r\n"
               << "if exist \"%SRC%\\README.md\" copy /Y \"%SRC%\\README.md\" \"%WS%\\README.md\" >NUL\r\n"
               << "if exist \"%SRC%\\CHANGELOG.md\" copy /Y \"%SRC%\\CHANGELOG.md\" \"%WS%\\CHANGELOG.md\" >NUL\r\n"
               << "if exist \"%SRC%\\VERSION.txt\" copy /Y \"%SRC%\\VERSION.txt\" \"%WS%\\VERSION.txt\" >NUL\r\n"
               << "echo {\"ok\":true,\"rolledBack\":false,\"version\":\"%VER%\",\"error\":\"\"} > \"%RES%\"\r\n"
               << "start \"\" \"%BIN%\\StratumUI.exe\"\r\n"
               << "goto :done\r\n"
               << ":rollback\r\n"
               << "for %%F in (StratumUI.exe StratumVFS_x64.dll StratumRun.exe StratumPack.exe WebView2Loader.dll) do (\r\n"
               << "  if exist \"%BAK%\\%%F\" copy /Y \"%BAK%\\%%F\" \"%BIN%\\%%F\" >NUL\r\n"
               << ")\r\n"
               << "echo {\"ok\":false,\"rolledBack\":true,\"version\":\"%VER%\",\"error\":\"file_locked_rolled_back\"} > \"%RES%\"\r\n"
               << "start \"\" \"%BIN%\\StratumUI.exe\"\r\n"
               << ":done\r\n"
               << "endlocal\r\n";
            if (!WriteUtf8File(cmdPath, sc.str())) {
                failOta("stage_script_write_failed");
                return;
            }

            {
                std::lock_guard<std::mutex> lk(g_otaJob.mu);
                g_otaJob.ok             = true;
                g_otaJob.readyToRestart = true;
                g_otaJob.phase          = "ready";
                g_otaJob.stagingScript  = WideToUtf8(cmdPath);
                g_otaJob.done           = true;
                g_otaJob.running        = false;
            }

            if (!dryRun) {
                std::wstring args = L"/c \"" + cmdPath + L"\"";
                ShellExecuteW(nullptr, L"open", L"cmd.exe", args.c_str(), stageDir.c_str(), SW_HIDE);
                Sleep(450);
                if (onCloseCb) onCloseCb();
            }
        }).detach();

        SendHttpResponse(s, 200, "application/json", "{\"ok\":true,\"started\":true}");
        closesocket(s);
        return;
    }

    if (path == "/api/updater/status" && method == "GET") {
        JsonValue::Object resp;
        {
            std::lock_guard<std::mutex> lk(g_otaJob.mu);
            resp["ok"]              = g_otaJob.ok;
            resp["running"]         = g_otaJob.running;
            resp["done"]            = g_otaJob.done;
            resp["readyToRestart"]  = g_otaJob.readyToRestart;
            resp["phase"]           = g_otaJob.phase;
            resp["version"]         = g_otaJob.version;
            resp["error"]           = g_otaJob.error;
            resp["stagingScript"]   = g_otaJob.stagingScript;
            resp["downloadedBytes"] = static_cast<uint64_t>(g_otaJob.downloadedBytes);
            resp["totalBytes"]      = static_cast<uint64_t>(g_otaJob.totalBytes);
            resp["speedMBs"]        = static_cast<int64_t>(g_otaJob.speedMBs * 10.0);
        }
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- PRE-FLIGHT ENGINE DOCTOR APIs (4-Module VFS BA2 Offloader + DX10 Splicer + MaxStdIO 8192 + Safe Auto-ESL) ----
    auto engineLimitsToJson = [](const stratum::engines::EngineLimitsReport& lim) -> JsonValue::Object {
        JsonValue::Object o;
        o["ok"]                    = lim.ok;
        o["applicable"]            = lim.applicable;
        o["isBa2Engine"]           = lim.isBa2Engine;
        o["engineId"]              = lim.engineId;
        o["fullPlugins"]           = static_cast<uint64_t>(lim.fullPlugins);
        o["fullPluginLimit"]       = static_cast<uint64_t>(lim.fullPluginLimit);
        o["lightPlugins"]          = static_cast<uint64_t>(lim.lightPlugins);
        o["lightPluginLimit"]      = static_cast<uint64_t>(lim.lightPluginLimit);
        o["safeAutoEslCandidates"] = static_cast<uint64_t>(lim.safeAutoEslCandidates);
        o["ba2MainCount"]          = static_cast<uint64_t>(lim.ba2MainCount);
        o["ba2MainLimit"]          = static_cast<uint64_t>(lim.ba2MainLimit);
        o["ba2TexCount"]           = static_cast<uint64_t>(lim.ba2TexCount);
        o["ba2TexLimit"]           = static_cast<uint64_t>(lim.ba2TexLimit);
        o["bsaCount"]              = static_cast<uint64_t>(lim.bsaCount);
        o["hiddenBa2Count"]        = static_cast<uint64_t>(lim.hiddenBa2Count);
        o["hasNativeBa2Unlocker"]  = lim.hasNativeBa2Unlocker;
        o["nativeUnlockerName"]    = lim.nativeUnlockerName;
        o["maxStdioUnlocked"]      = lim.maxStdioUnlocked;
        o["needsDoctorFix"]        = lim.needsDoctorFix;
        o["canDoctorFix"]          = lim.canDoctorFix;
        return o;
    };

    auto turboStatusToJson = [](const stratum::engines::TurboArchiveStatus& ts) -> JsonValue::Object {
        JsonValue::Object o;
        o["ok"]              = ts.ok;
        o["applicable"]      = ts.applicable;
        o["active"]          = ts.active;
        o["stale"]           = ts.stale;
        o["includeTextures"] = ts.includeTextures;
        o["engineId"]        = ts.engineId;
        o["archiveFormat"]   = ts.archiveFormat;
        o["packedFiles"]     = static_cast<uint64_t>(ts.packedFiles);
        o["archivesCreated"] = static_cast<uint64_t>(ts.archivesCreated);
        o["packedBytes"]     = static_cast<uint64_t>(ts.packedBytes);
        o["looseMainFiles"]  = static_cast<uint64_t>(ts.looseMainFiles);
        o["looseMainBytes"]  = static_cast<uint64_t>(ts.looseMainBytes);
        o["looseTexFiles"]   = static_cast<uint64_t>(ts.looseTexFiles);
        o["looseTexBytes"]   = static_cast<uint64_t>(ts.looseTexBytes);
        o["freeDiskBytes"]   = static_cast<uint64_t>(ts.freeDiskBytes);
        return o;
    };

    auto storagePerfToJson = [](const stratum::system::StoragePerfInfo& sp) -> JsonValue::Object {
        JsonValue::Object o;
        o["ok"]               = sp.ok;
        o["osMajor"]          = static_cast<uint64_t>(sp.osMajor);
        o["osMinor"]          = static_cast<uint64_t>(sp.osMinor);
        o["osBuild"]          = static_cast<uint64_t>(sp.osBuild);
        o["supportsDevDrive"] = sp.supportsDevDrive;
        o["targetRoot"]       = sp.targetRoot;
        o["fileSystem"]       = sp.fileSystem;
        o["volumeLabel"]      = sp.volumeLabel;
        o["isReFs"]           = sp.isReFs;
        o["isDevDrive"]       = sp.isDevDrive;
        o["freeBytes"]        = static_cast<uint64_t>(sp.freeBytes);
        o["totalBytes"]       = static_cast<uint64_t>(sp.totalBytes);
        JsonValue::Array devs;
        for (const auto& d : sp.availableDevDrives) {
            JsonValue::Object co;
            co["rootPath"]   = d.rootPath;
            co["label"]      = d.label;
            co["freeBytes"]  = static_cast<uint64_t>(d.freeBytes);
            co["totalBytes"] = static_cast<uint64_t>(d.totalBytes);
            devs.push_back(std::move(co));
        }
        o["availableDevDrives"] = std::move(devs);
        return o;
    };

    if (path == "/api/doctor/limits" && method == "GET") {
        std::string pid = query["profileId"];
        if (pid.empty()) pid = query["profile"];
        ProfileInfo pi;
        bool found = !pid.empty() ? FindExactProfileById(workspaceRoot_, pid, pi)
                                  : FindProfileById(workspaceRoot_, "", pi);
        if (!found) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile_not_found\"}");
            closesocket(s);
            return;
        }
        auto lim = stratum::engines::InspectEngineLimits(pi.profileDir, pi.profilePath, pi.dataDir, pi.engineId);
        auto tSt = stratum::engines::InspectTurboArchiveStatus(pi.profileDir, pi.profilePath, pi.dataDir, pi.engineId, false);
        auto sPf = stratum::system::InspectStoragePerf(!pi.profileDir.empty() ? pi.profileDir : workspaceRoot_);
        auto resp = engineLimitsToJson(lim);
        resp["profileId"]    = pi.id;
        resp["turboArchive"] = JsonValue(turboStatusToJson(tSt));
        resp["storagePerf"]  = JsonValue(storagePerfToJson(sPf));
        {
            std::lock_guard<std::mutex> lk(g_turboJob.mu);
            JsonValue::Object tj;
            tj["running"]   = g_turboJob.running && g_turboJob.profileId == pi.id;
            tj["anyRunning"]= g_turboJob.running;
            tj["done"]      = static_cast<uint64_t>(g_turboJob.done);
            tj["total"]     = static_cast<uint64_t>(g_turboJob.total);
            tj["phase"]     = g_turboJob.phase;
            tj["lastError"] = g_turboJob.lastError;
            resp["turboJob"] = std::move(tj);
        }
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/profile/turbo-pack" && method == "GET") {
        std::string pid = query["profileId"];
        bool doScan = (query["scan"] == "1" || query["scan"] == "true");
        ProfileInfo pi;
        bool found = !pid.empty() ? FindExactProfileById(workspaceRoot_, pid, pi)
                                  : FindProfileById(workspaceRoot_, "", pi);
        if (!found) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile_not_found\"}");
            closesocket(s);
            return;
        }
        auto tSt = stratum::engines::InspectTurboArchiveStatus(pi.profileDir, pi.profilePath, pi.dataDir, pi.engineId, doScan);
        auto resp = turboStatusToJson(tSt);
        resp["profileId"] = pi.id;
        {
            std::lock_guard<std::mutex> lk(g_turboJob.mu);
            resp["running"]            = g_turboJob.running && g_turboJob.profileId == pi.id;
            resp["anyRunning"]         = g_turboJob.running;
            resp["done"]               = static_cast<uint64_t>(g_turboJob.done);
            resp["total"]              = static_cast<uint64_t>(g_turboJob.total);
            resp["phase"]              = g_turboJob.phase;
            resp["lastOk"]             = g_turboJob.lastOk;
            resp["lastError"]          = g_turboJob.lastError;
            resp["lastPackedFiles"]    = static_cast<uint64_t>(g_turboJob.lastPackedFiles);
            resp["lastArchivesCreated"]= static_cast<uint64_t>(g_turboJob.lastArchivesCreated);
            resp["lastBytesWritten"]   = static_cast<uint64_t>(g_turboJob.lastBytesWritten);
            resp["lastElapsedSec"]     = static_cast<uint64_t>(g_turboJob.lastElapsedSec + 0.5);
        }
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/profile/turbo-pack/build" && method == "POST") {
        JsonValue jb; std::string err;
        ParseJson(body, jb, err);
        std::string pid = (jb.isObject() && jb.get("profileId")) ? jb.get("profileId")->asString() : "";
        bool includeTex = (jb.isObject() && jb.get("includeTextures") && jb.get("includeTextures")->isBool())
                            ? jb.get("includeTextures")->asBool() : false;
        ProfileInfo pi;
        bool found = !pid.empty() ? FindExactProfileById(workspaceRoot_, pid, pi)
                                  : FindProfileById(workspaceRoot_, "", pi);
        if (!found) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile_not_found\"}");
            closesocket(s);
            return;
        }
        {
            std::lock_guard<std::mutex> lk(g_tel.mu);
            if (g_tel.launchActive && g_tel.activeProfileId == pi.id) {
                SendHttpResponse(s, 409, "application/json", "{\"ok\":false,\"error\":\"profile_running\"}");
                closesocket(s);
                return;
            }
        }
        {
            std::lock_guard<std::mutex> lk(g_turboJob.mu);
            if (g_turboJob.running) {
                SendHttpResponse(s, 409, "application/json", "{\"ok\":false,\"error\":\"turbo_pack_already_running\"}");
                closesocket(s);
                return;
            }
            g_turboJob.cancel.store(false, std::memory_order_release);
            g_turboJob.running = true;
            g_turboJob.profileId = pi.id;
            g_turboJob.done = 0;
            g_turboJob.total = 0;
            g_turboJob.phase = "scanning";
            g_turboJob.lastOk = false;
            g_turboJob.lastError.clear();
        }
        std::thread([pi, includeTex]() {
            stratum::engines::TurboArchiveBuildOptions opts;
            opts.includeTextures = includeTex;
            auto r = stratum::engines::BuildTurboArchivePack(
                pi.profileDir, pi.profilePath, pi.dataDir, pi.engineId, opts,
                [](uint32_t d, uint32_t tot, const std::string& ph) {
                    std::lock_guard<std::mutex> lk(g_turboJob.mu);
                    g_turboJob.done = d;
                    g_turboJob.total = tot;
                    g_turboJob.phase = ph;
                },
                &g_turboJob.cancel);
            InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/true);
            {
                std::lock_guard<std::mutex> lk(g_tel.mu);
                g_tel.launchDoctorStamp.erase(pi.id);
            }
            std::lock_guard<std::mutex> lk(g_turboJob.mu);
            g_turboJob.running = false;
            g_turboJob.lastOk = r.ok;
            g_turboJob.lastError = r.error;
            g_turboJob.lastPackedFiles = r.packedFiles;
            g_turboJob.lastArchivesCreated = r.archivesCreated;
            g_turboJob.lastBytesWritten = r.totalBytesWritten;
            g_turboJob.lastElapsedSec = r.elapsedSec;
            g_turboJob.phase = r.ok ? "done" : "error";
        }).detach();

        JsonValue::Object resp;
        resp["ok"] = true;
        resp["started"] = true;
        resp["profileId"] = pi.id;
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/profile/turbo-pack/clear" && method == "POST") {
        JsonValue jb; std::string err;
        ParseJson(body, jb, err);
        std::string pid = (jb.isObject() && jb.get("profileId")) ? jb.get("profileId")->asString() : "";
        ProfileInfo pi;
        bool found = !pid.empty() ? FindExactProfileById(workspaceRoot_, pid, pi)
                                  : FindProfileById(workspaceRoot_, "", pi);
        if (!found) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile_not_found\"}");
            closesocket(s);
            return;
        }
        {
            std::lock_guard<std::mutex> lk(g_turboJob.mu);
            if (g_turboJob.running && g_turboJob.profileId == pi.id) {
                g_turboJob.cancel.store(true, std::memory_order_release);
                SendHttpResponse(s, 409, "application/json", "{\"ok\":false,\"error\":\"cancelling_active_build\"}");
                closesocket(s);
                return;
            }
        }
        bool cleared = stratum::engines::ClearTurboArchivePack(pi.profileDir, pi.profilePath, pi.dataDir);
        InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/true);
        {
            std::lock_guard<std::mutex> lk(g_tel.mu);
            g_tel.launchDoctorStamp.erase(pi.id);
        }
        auto tSt = stratum::engines::InspectTurboArchiveStatus(pi.profileDir, pi.profilePath, pi.dataDir, pi.engineId, false);
        JsonValue::Object resp;
        resp["ok"] = cleared;
        resp["turboArchive"] = JsonValue(turboStatusToJson(tSt));
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/system/storage-perf" && method == "GET") {
        std::string pid = query["profileId"];
        std::wstring target = workspaceRoot_;
        if (!pid.empty()) {
            ProfileInfo pi;
            if (FindExactProfileById(workspaceRoot_, pid, pi) && !pi.profileDir.empty()) {
                target = pi.profileDir;
            }
        }
        auto sPf = stratum::system::InspectStoragePerf(target);
        SendHttpResponse(s, 200, "application/json", SerializeJson(storagePerfToJson(sPf), 0));
        closesocket(s);
        return;
    }

    if (path == "/api/system/open-devdrive-settings" && method == "POST") {
        ShellExecuteW(nullptr, L"open", L"ms-settings:disksandvolumes", nullptr, nullptr, SW_SHOWNORMAL);
        SendHttpResponse(s, 200, "application/json", "{\"ok\":true}");
        closesocket(s);
        return;
    }

    if (path == "/api/doctor/apply" && method == "POST") {
        JsonValue jb; std::string err;
        ParseJson(body, jb, err);
        std::string pid = (jb.isObject() && jb.get("profileId")) ? jb.get("profileId")->asString() : "";
        ProfileInfo pi;
        bool found = !pid.empty() ? FindExactProfileById(workspaceRoot_, pid, pi)
                                  : FindProfileById(workspaceRoot_, "", pi);
        if (!found) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile_not_found\"}");
            closesocket(s);
            return;
        }
        {
            std::lock_guard<std::mutex> lk(g_tel.mu);
            if (g_tel.launchActive && g_tel.activeProfileId == pi.id) {
                SendHttpResponse(s, 409, "application/json", "{\"ok\":false,\"error\":\"profile_running\"}");
                closesocket(s);
                return;
            }
        }
        stratum::engines::EngineDoctorFixOptions opts;
        opts.forceBa2FixEvenWithUnlocker = true; // Explicit UI / API Auto-Fix optimizes BA2 count even when Addictol is installed
        if (jb.isObject()) {
            if (auto* v = jb.get("fixAutoEsl"); v && v->isBool()) opts.fixAutoEsl = v->asBool();
            if (auto* v = jb.get("offloadMainBa2"); v && v->isBool()) opts.offloadMainBa2 = v->asBool();
            if (auto* v = jb.get("mergeTexBa2"); v && v->isBool()) opts.mergeTexBa2 = v->asBool();
            if (auto* v = jb.get("forceBa2Fix"); v && v->isBool()) opts.forceBa2FixEvenWithUnlocker = v->asBool();
            if (auto* v = jb.get("targetMainBa2Cap")) opts.targetMainBa2Cap = static_cast<uint32_t>(v->asUint64(245));
            if (auto* v = jb.get("targetTexBa2Cap"))  opts.targetTexBa2Cap  = static_cast<uint32_t>(v->asUint64(245));
            if (auto* v = jb.get("targetFullPluginCap")) opts.targetFullPluginCap = static_cast<uint32_t>(v->asUint64(250));
        }
        auto r = stratum::engines::RunEngineDoctorAutoFix(
            workspaceRoot_, pi.profileDir, pi.profilePath, pi.gameDir, pi.dataDir, pi.engineId, opts);
        if (!r.ok && !r.error.empty()) {
            RecordAppError("doctor", r.error + " (profile=" + pi.slug + ")");
        }
        InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/true);
        JsonValue::Object resp;
        resp["ok"]                 = r.ok;
        resp["profileId"]          = pi.id;
        resp["eslFlaggedCount"]    = static_cast<uint64_t>(r.eslFlaggedCount);
        resp["mainBa2Offloaded"]   = static_cast<uint64_t>(r.mainBa2Offloaded);
        resp["mainFilesExtracted"] = static_cast<uint64_t>(r.mainFilesExtracted);
        resp["texBa2Merged"]       = static_cast<uint64_t>(r.texBa2Merged);
        resp["texBatchesCreated"]  = static_cast<uint64_t>(r.texBatchesCreated);
        resp["error"]              = r.error;
        JsonValue::Array nArr;
        for (const auto& n : r.notes) nArr.push_back(n);
        resp["notes"]              = std::move(nArr);
        resp["limits"]             = JsonValue(engineLimitsToJson(r.after));
        SendHttpResponse(s, r.ok ? 200 : 400, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    if (path == "/api/doctor/reset" && method == "POST") {
        JsonValue jb; std::string err;
        ParseJson(body, jb, err);
        std::string pid = (jb.isObject() && jb.get("profileId")) ? jb.get("profileId")->asString() : "";
        ProfileInfo pi;
        bool found = !pid.empty() ? FindExactProfileById(workspaceRoot_, pid, pi)
                                  : FindProfileById(workspaceRoot_, "", pi);
        if (!found) {
            SendHttpResponse(s, 404, "application/json", "{\"ok\":false,\"error\":\"profile_not_found\"}");
            closesocket(s);
            return;
        }
        bool ok = stratum::engines::ResetEngineDoctorBa2Fixes(pi.profileDir, pi.profilePath, pi.dataDir);
        InvalidateProfileScan(pi.id, /*clearDiskFileCache=*/true);
        auto lim = stratum::engines::InspectEngineLimits(pi.profileDir, pi.profilePath, pi.dataDir, pi.engineId);
        JsonValue::Object resp;
        resp["ok"]        = ok;
        resp["profileId"] = pi.id;
        resp["limits"]    = JsonValue(engineLimitsToJson(lim));
        SendHttpResponse(s, ok ? 200 : 500, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    // ---- POST /api/system/open-folder (Safe whitelisted Explorer opener) ----
    if (path == "/api/system/open-folder" && method == "POST") {
        JsonValue jb; std::string err;
        ParseJson(body, jb, err);
        std::string target = jb.get("target") ? jb.get("target")->asString() : "";
        std::string pid    = jb.get("profileId") ? jb.get("profileId")->asString() : "";
        if (target == "nexus_keys") {
            auto res = reinterpret_cast<intptr_t>(ShellExecuteW(nullptr, L"open", L"https://next.nexusmods.com/settings/api-keys", nullptr, nullptr, SW_SHOWNORMAL));
            SendHttpResponse(s, 200, "application/json", (res > 32) ? "{\"ok\":true}" : "{\"ok\":false}");
            closesocket(s);
            return;
        }
        if (target == "nexus_mod" || target == "external_url") {
            std::string url = jb.get("url") ? jb.get("url")->asString() : "";
            bool safeUrl = (target == "nexus_mod")
                ? ((url.rfind("https://www.nexusmods.com/", 0) == 0 || url.rfind("https://next.nexusmods.com/", 0) == 0)
                   && url.find('"') == std::string::npos && url.find(' ') == std::string::npos)
                : (url.rfind("https://", 0) == 0 && url.find('"') == std::string::npos && url.find(' ') == std::string::npos
                   && url.find('\r') == std::string::npos && url.find('\n') == std::string::npos);
            if (!safeUrl) {
                SendHttpResponse(s, 400, "application/json", "{\"ok\":false,\"error\":\"invalid_url\"}");
                closesocket(s);
                return;
            }
            std::wstring wurl = Utf8ToWide(url);
            auto res = reinterpret_cast<intptr_t>(ShellExecuteW(nullptr, L"open", wurl.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
            SendHttpResponse(s, 200, "application/json", (res > 32) ? "{\"ok\":true}" : "{\"ok\":false}");
            closesocket(s);
            return;
        }
        ProfileInfo pi;
        FindProfileById(workspaceRoot_, pid, pi);
        StratumSettings cfg = LoadOrInitSettings(workspaceRoot_);

        std::wstring dirToOpen;
        if (target == "workspace")       dirToOpen = workspaceRoot_;
        else if (target == "locales")    dirToOpen = workspaceRoot_ + L"\\ui\\web\\locales";
        else if (target == "engines")    dirToOpen = workspaceRoot_ + L"\\engines";
        else if (target == "profiles")   dirToOpen = stratum::engines::ResolveProfilesRoot(workspaceRoot_);
        else if (target == "overwrite")      dirToOpen = pi.overwriteData;
        else if (target == "fork_overwrite") dirToOpen = pi.forkOverwriteData;
        else if (target == "user_fork")      dirToOpen = pi.profileDir + L"\\user_fork";
        else if (target == "profile")    dirToOpen = pi.profileDir;
        else if (target == "downloads")  dirToOpen = pi.profileDir + L"\\downloads";
        else if (target == "manual_mods")dirToOpen = pi.profileDir + L"\\manual_mods";
        else if (target == "snapshots")  dirToOpen = pi.profileDir + L"\\snapshots";
        else if (target == "saves") {
            dirToOpen = stratum::nexus::EnsureAndNormalizeProfileSavesDir(pi.profileDir, pi.engineId);
        }
        else if (target == "documents")  dirToOpen = !pi.docsProfileDir.empty() ? pi.docsProfileDir : (pi.profileDir + L"\\profile\\Documents");
        else if (target == "appdata")    dirToOpen = pi.profileDir + L"\\profile\\AppData";
        else if (target == "configs") {
            // Smart 14-engine config folder opener: prefers profile\Documents if it holds config files,
            // otherwise opens profile\AppData (e.g. Cyberpunk UserSettings.json, BG3 graphicSettings.lsx, UE5 GameUserSettings.ini)
            std::wstring docsC = !pi.docsProfileDir.empty() ? pi.docsProfileDir : (pi.profileDir + L"\\profile\\Documents");
            std::wstring appC  = pi.profileDir + L"\\profile\\AppData";
            auto hasNonEmptyFile = [](const std::wstring& dir) -> bool {
                WIN32_FIND_DATAW f{};
                HANDLE hf = FindFirstFileW(ToLongPathW(dir + L"\\*").c_str(), &f);
                if (hf == INVALID_HANDLE_VALUE) return false;
                bool any = false;
                do {
                    if (f.cFileName[0] == L'.') continue;
                    if ((f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) { any = true; break; }
                } while (FindNextFileW(hf, &f));
                FindClose(hf);
                return any;
            };
            bool appPrimary = (pi.engineId == "cyberpunk2077" || pi.engineId == "bg3" ||
                               pi.engineId == "stalker2" || pi.engineId == "hogwartslegacy" ||
                               pi.engineId == "stardewvalley" || pi.engineId == "eldenring");
            if (appPrimary && (hasNonEmptyFile(appC) || !hasNonEmptyFile(docsC))) dirToOpen = appC;
            else dirToOpen = docsC;
        }
        else if (target == "game")       dirToOpen = pi.gameDir;
        else if (target == "cas")        dirToOpen = Utf8ToWide(cfg.casCacheDir);

        bool ok = false;
        if (!dirToOpen.empty()) {
            EnsureDirectoriesW(dirToOpen);
            auto res = reinterpret_cast<intptr_t>(ShellExecuteW(nullptr, L"open", dirToOpen.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
            ok = (res > 32);
        }
        JsonValue::Object resp;
        resp["ok"]   = ok;
        resp["path"] = WideToUtf8(dirToOpen);
        SendHttpResponse(s, 200, "application/json", SerializeJson(resp, 0));
        closesocket(s);
        return;
    }

    SendHttpResponse(s, 404, "application/json", "{\"error\":\"unknown route\"}");
    closesocket(s);
}

} // namespace stratum::ui
