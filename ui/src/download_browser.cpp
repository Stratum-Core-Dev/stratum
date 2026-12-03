#include "download_browser.h"

#include <dwmapi.h>
#include <objbase.h>
#include <shellapi.h>

#include "WebView2.h"
#include "../../core/pack/pack_crypto.h"
#include "../../core/pack/pack_json.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <sstream>
#include <unordered_map>

namespace stratum::ui {
namespace {

using FnCreateWebView2Env = HRESULT(STDAPICALLTYPE*)(
    PCWSTR browserExecutableFolder,
    PCWSTR userDataFolder,
    ICoreWebView2EnvironmentOptions* environmentOptions,
    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler* environmentCreatedHandler);

constexpr UINT WM_APP_BROWSER_OPEN   = WM_APP + 20;
constexpr UINT WM_APP_BROWSER_NAV    = WM_APP + 21;
constexpr UINT WM_APP_BROWSER_CLOSE  = WM_APP + 22;
constexpr UINT WM_APP_BROWSER_HUD    = WM_APP + 23;
constexpr UINT WM_APP_BROWSER_DL_CMD = WM_APP + 24; // wParam=downloadId, lParam: 1=cancel, 2=pause, 3=resume

struct ActiveDlRuntime {
    ICoreWebView2DownloadOperation* op = nullptr;
    uint64_t lastSampleTick = 0;
    uint64_t lastSampleBytes = 0;
    std::wstring targetPath;
};

std::mutex g_mu;
BrowserSessionRequest g_req;
BrowserLiveStatus g_status;
uint32_t g_nextDownloadId = 1;
std::unordered_map<uint32_t, ActiveDlRuntime> g_activeOps; // UI-thread owned COM pointers!

HINSTANCE g_hInst = nullptr;
HWND g_mainHwnd = nullptr;
std::wstring g_wsRoot;
HMODULE g_hWvLoader = nullptr;

HWND g_browserHwnd = nullptr;
ICoreWebView2Environment* g_browserEnv = nullptr;
ICoreWebView2Controller* g_browserCtrl = nullptr;
ICoreWebView2* g_browserWv = nullptr;
bool g_envCreating = false;
bool g_ctrlCreating = false;
std::wstring g_pendingNavUrl;

std::string NormAlnumLow(const std::string& s) {
    std::string nm = s;
    std::string lw = nm;
    for (char& c : lw) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    if (lw.rfind("_manual_", 0) == 0 && nm.size() > 8) { nm = nm.substr(8); lw = lw.substr(8); }
    for (const char* ext : { ".tar.gz", ".7z", ".zip", ".rar", ".fomod" }) {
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

std::string ToLowerAscii(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

// Normalize URL for multi-file grouping (lowercase scheme+host, preserve case-sensitive query/path e.g. Google Drive IDs, strip #fragment & trailing /)
std::string NormalizeGroupUrlA(const std::string& rawUrl) {
    std::string s = rawUrl;
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) s.erase(s.begin());
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.pop_back();
    size_t hashPos = s.find('#');
    if (hashPos != std::string::npos) s.resize(hashPos);
    while (s.size() > 8 && s.back() == '/') s.pop_back();
    size_t schemePos = s.find("://");
    if (schemePos != std::string::npos) {
        size_t hostStart = schemePos + 3;
        size_t hostEnd = s.find_first_of("/?#", hostStart);
        if (hostEnd == std::string::npos) hostEnd = s.size();
        for (size_t i = 0; i < hostEnd; ++i) {
            if (s[i] >= 'A' && s[i] <= 'Z') s[i] = static_cast<char>(s[i] - 'A' + 'a');
        }
    }
    return s;
}

std::string ExtractHostLowerA(const std::string& url) {
    size_t pos = url.find("://");
    if (pos == std::string::npos) return {};
    size_t start = pos + 3;
    size_t end = url.find_first_of("/?#:@", start);
    if (end == std::string::npos) end = url.size();
    return ToLowerAscii(url.substr(start, end - start));
}

// Pure third-party ad/popunder/tracker host blocker (NEVER blocks mod hosts, Google Drive, Mega, GitHub, or Cloudflare challenges)
bool IsBlockedAdHostA(const std::string& url) {
    std::string host = ExtractHostLowerA(url);
    if (host.empty()) return false;
    static constexpr const char* kBlockedDomains[] = {
        "doubleclick.net", "googlesyndication.com", "googleadservices.com", "adservice.google.com",
        "adnxs.com", "adsrvr.org", "criteo.com", "criteo.net", "pubmatic.com", "rubiconproject.com",
        "openx.net", "casalemedia.com", "amazon-adsystem.com", "taboola.com", "outbrain.com",
        "mgid.com", "revcontent.com", "a-ads.com", "coinzilla.com",
        "exoclick.com", "exosrv.com", "realsrv.com", "tsyndicate.com", "juicyads.com",
        "trafficjunky.net", "trafficjunky.com", "trafficfactory.biz", "ero-advertising.com",
        "plugrush.com", "popads.net", "popcash.net", "propellerads.com", "adsterra.com",
        "highperformanceformat.com", "topcreativeformat.com", "clickadu.com", "hilltopads.net",
        "ourdream.ai", "chaturbate.com", "stripchat.com", "bongacams.com", "livejasmin.com",
        "nutaku.net", "nutaku.com", "candy.ai", "kupid.ai", "crushon.ai", "spicychat.ai",
        "dreamgf.ai", "cam4.com", "camsoda.com", "myfreecams.com"
    };
    for (const char* dom : kBlockedDomains) {
        size_t dl = std::strlen(dom);
        if (host.size() == dl && host == dom) return true;
        if (host.size() > dl && host[host.size() - dl - 1] == '.' &&
            host.compare(host.size() - dl, dl, dom) == 0) {
            return true;
        }
    }
    return false;
}

std::wstring SanitizeDownloadFileNameW(const std::wstring& rawName) {
    size_t sl = rawName.find_last_of(L"\\/");
    std::wstring base = (sl != std::wstring::npos) ? rawName.substr(sl + 1) : rawName;
    std::wstring out;
    out.reserve(base.size());
    for (wchar_t c : base) {
        if (c < 32 || c == L'<' || c == L'>' || c == L':' || c == L'"' ||
            c == L'/' || c == L'\\' || c == L'|' || c == L'?' || c == L'*') {
            out.push_back(L'_');
        } else {
            out.push_back(c);
        }
    }
    while (!out.empty() && (out.back() == L' ' || out.back() == L'.')) out.pop_back();
    if (out.empty()) out = L"stratum_mod_download.7z";
    return out;
}

// Locked helper: ranked match of a downloaded filename to an item index in g_req.items
// Prioritizes undownloaded items on the current URL group and exact matches before loose substrings.
int MatchItemIndexLocked(const std::string& fileName) {
    std::string fnKey = NormAlnumLow(fileName);
    if (fnKey.size() < 3) return -1;

    std::string curNormUrl;
    if (g_status.currentIndex >= 0 && g_status.currentIndex < static_cast<int>(g_req.items.size())) {
        curNormUrl = NormalizeGroupUrlA(g_req.items[static_cast<size_t>(g_status.currentIndex)].url);
    }

    int bestIdx = -1;
    int bestScore = 0;
    for (size_t i = 0; i < g_req.items.size(); ++i) {
        const auto& it = g_req.items[i];
        std::string k1 = NormAlnumLow(!it.expectedFilename.empty() ? it.expectedFilename : it.name);
        std::string k2 = NormAlnumLow(it.name);

        int base = 0;
        if (!k1.empty() && fnKey == k1) {
            base = 1000;
        } else if (!k2.empty() && fnKey == k2) {
            base = 900;
        } else if (k1.size() >= 5 && fnKey.find(k1) != std::string::npos) {
            base = 500 + static_cast<int>(std::min<size_t>(k1.size(), 120));
        } else if (fnKey.size() >= 6 && !k1.empty() && k1.find(fnKey) != std::string::npos) {
            base = 400 + static_cast<int>(std::min<size_t>(fnKey.size(), 120));
        } else if (k2.size() >= 6 && fnKey.find(k2) != std::string::npos) {
            base = 300 + static_cast<int>(std::min<size_t>(k2.size(), 120));
        } else if (fnKey.size() >= 6 && !k2.empty() && k2.find(fnKey) != std::string::npos) {
            base = 200 + static_cast<int>(std::min<size_t>(fnKey.size(), 120));
        }
        if (base == 0) continue;

        int total = base;
        if (!it.downloaded) total += 2000;
        if (!curNormUrl.empty() && NormalizeGroupUrlA(it.url) == curNormUrl) total += 1000;
        if (total > bestScore) {
            bestScore = total;
            bestIdx = static_cast<int>(i);
        }
    }
    return bestIdx;
}

// Locked helper: recompute summary fields on g_status from g_status.downloads & g_req.items
void RecomputeSummaryLocked() {
    int doneCnt = 0;
    for (const auto& it : g_req.items) if (it.downloaded) ++doneCnt;
    g_status.downloadedCount = doneCnt;

    bool anyActive = false;
    double totalSpeed = 0.0;
    const BrowserDownloadEntry* primary = nullptr;
    for (auto it = g_status.downloads.rbegin(); it != g_status.downloads.rend(); ++it) {
        if (it->state == "active" || it->state == "paused") {
            anyActive = true;
            if (it->state == "active") totalSpeed += it->speedMBs;
            if (!primary) primary = &(*it);
        }
    }
    g_status.downloading = anyActive;
    if (primary) {
        g_status.activeDownloadId = primary->id;
        g_status.activeFileName   = primary->fileName;
        g_status.bytesReceived    = primary->bytesReceived;
        g_status.totalBytes       = primary->totalBytes;
        g_status.speedMBs         = totalSpeed;
    } else {
        g_status.activeDownloadId = 0;
        g_status.speedMBs         = 0.0;
    }
}

void UpdateWindowTitleOnUiThread() {
    if (!g_browserHwnd) return;
    std::wstring title = L"STRATUM — Встроенный загрузчик модов";
    {
        std::lock_guard<std::mutex> lk(g_mu);
        bool en = (g_req.language != "ru");
        std::ostringstream oss;
        if (en) oss << "STRATUM — Mod Download Manager";
        else    oss << "STRATUM — Встроенный загрузчик модов";
        if (g_status.totalItems > 0) {
            oss << "  [" << g_status.downloadedCount << "/" << g_status.totalItems << "]  "
                << g_status.currentItemName;
        }
        if (g_status.downloading && !g_status.activeFileName.empty()) {
            char spBuf[64]{};
            std::snprintf(spBuf, sizeof(spBuf), "  |  ⬇ %s (%.1f MB/s)", g_status.activeFileName.c_str(), g_status.speedMBs);
            oss << spBuf;
        }
        title = stratum::pack::Utf8ToWide(oss.str());
    }
    SetWindowTextW(g_browserHwnd, title.c_str());
}

void InjectHudScriptOnUiThread() {
    if (!g_browserWv) return;
    BrowserSessionRequest reqCopy;
    BrowserLiveStatus stCopy;
    int idx = 0;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        reqCopy = g_req;
        stCopy  = g_status;
        idx     = g_status.currentIndex;
    }
    std::wstring script = BuildBrowserAssistantScript(reqCopy, idx, stCopy);
    g_browserWv->ExecuteScript(script.c_str(), nullptr);
    UpdateWindowTitleOnUiThread();
}

void NavigateToIndexOnUiThread(int index) {
    std::wstring urlW;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (g_req.items.empty()) return;
        int n = static_cast<int>(g_req.items.size());
        if (index < 0) index = 0;
        if (index >= n) index = n - 1;
        g_status.currentIndex        = index;
        const auto& it               = g_req.items[static_cast<size_t>(index)];
        g_status.currentItemName     = it.name;
        g_status.currentExpectedFile = !it.expectedFilename.empty() ? it.expectedFilename : it.name;
        g_status.currentInstructions = it.instructions;
        g_status.currentUrl          = it.url;
        g_status.notice.clear();
        urlW = stratum::pack::Utf8ToWide(it.url);
    }
    if (urlW.empty()) return;
    if (g_browserWv) {
        g_browserWv->Navigate(urlW.c_str());
        UpdateWindowTitleOnUiThread();
    } else {
        g_pendingNavUrl = urlW;
    }
}

void ResizeBrowserWebView() {
    if (!g_browserCtrl || !g_browserHwnd) return;
    RECT rc{};
    GetClientRect(g_browserHwnd, &rc);
    g_browserCtrl->put_Bounds(rc);
}

void ReleaseAllActiveOpsOnUiThread() {
    for (auto& kv : g_activeOps) {
        if (kv.second.op) {
            kv.second.op->Cancel();
            kv.second.op->Release();
            kv.second.op = nullptr;
        }
    }
    g_activeOps.clear();
}

// ---- Download Operation Progress & Speed Handler ----
class DownloadBytesHandler final : public ICoreWebView2BytesReceivedChangedEventHandler {
public:
    explicit DownloadBytesHandler(uint32_t dlId) : dlId_(dlId) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2BytesReceivedChangedEventHandler) {
            *ppv = static_cast<ICoreWebView2BytesReceivedChangedEventHandler*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2DownloadOperation* sender, IUnknown*) override {
        if (!sender) return S_OK;
        INT64 rec = 0, tot = 0;
        sender->get_BytesReceived(&rec);
        sender->get_TotalBytesToReceive(&tot);
        uint64_t recU = rec > 0 ? static_cast<uint64_t>(rec) : 0;
        uint64_t totU = tot > 0 ? static_cast<uint64_t>(tot) : 0;

        uint64_t nowTick = GetTickCount64();
        double calcSpeed = -1.0;
        auto itRt = g_activeOps.find(dlId_);
        if (itRt != g_activeOps.end()) {
            uint64_t dt = nowTick - itRt->second.lastSampleTick;
            if (dt >= 250) {
                uint64_t dBytes = (recU >= itRt->second.lastSampleBytes) ? (recU - itRt->second.lastSampleBytes) : 0;
                calcSpeed = (static_cast<double>(dBytes) / (1024.0 * 1024.0)) / (static_cast<double>(dt) / 1000.0);
                itRt->second.lastSampleTick  = nowTick;
                itRt->second.lastSampleBytes = recU;
            }
        }

        bool shouldPushHud = false;
        {
            std::lock_guard<std::mutex> lk(g_mu);
            for (auto& d : g_status.downloads) {
                if (d.id == dlId_) {
                    d.bytesReceived = recU;
                    if (totU > 0) d.totalBytes = totU;
                    if (calcSpeed >= 0.0) {
                        d.speedMBs = (d.speedMBs > 0.01) ? (d.speedMBs * 0.45 + calcSpeed * 0.55) : calcSpeed;
                    }
                    break;
                }
            }
            RecomputeSummaryLocked();
            if (nowTick - lastHudTick_ >= 260) {
                lastHudTick_ = nowTick;
                shouldPushHud = true;
            }
        }
        if (shouldPushHud && g_mainHwnd) {
            PostMessageW(g_mainHwnd, WM_APP_BROWSER_HUD, 0, 0);
        }
        return S_OK;
    }
private:
    uint32_t dlId_ = 0;
    uint64_t lastHudTick_ = 0;
    std::atomic<ULONG> ref_{1};
};

// ---- Download State Handler (Completed / Interrupted / Cancelled) ----
class DownloadStateHandler final : public ICoreWebView2StateChangedEventHandler {
public:
    explicit DownloadStateHandler(uint32_t dlId) : dlId_(dlId) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2StateChangedEventHandler) {
            *ppv = static_cast<ICoreWebView2StateChangedEventHandler*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2DownloadOperation* sender, IUnknown*) override {
        if (!sender) return S_OK;
        COREWEBVIEW2_DOWNLOAD_STATE st = COREWEBVIEW2_DOWNLOAD_STATE_IN_PROGRESS;
        sender->get_State(&st);
        if (st == COREWEBVIEW2_DOWNLOAD_STATE_COMPLETED) {
            INT64 rec = 0;
            sender->get_BytesReceived(&rec);
            uint64_t recU = rec > 0 ? static_cast<uint64_t>(rec) : 0;

            auto itRt = g_activeOps.find(dlId_);
            if (itRt != g_activeOps.end()) {
                if (itRt->second.op) itRt->second.op->Release();
                g_activeOps.erase(itRt);
            }

            {
                std::lock_guard<std::mutex> lk(g_mu);
                std::string fn;
                int matchedIdx = -1;
                for (auto& d : g_status.downloads) {
                    if (d.id == dlId_) {
                        d.state         = "completed";
                        d.bytesReceived = recU > 0 ? recU : d.bytesReceived;
                        d.totalBytes    = d.bytesReceived;
                        d.speedMBs      = 0.0;
                        fn              = d.fileName;
                        matchedIdx      = d.matchedItemIndex;
                        break;
                    }
                }
                if (!fn.empty()) {
                    if (std::find(g_status.completedFiles.begin(), g_status.completedFiles.end(), fn) == g_status.completedFiles.end()) {
                        g_status.completedFiles.push_back(fn);
                    }
                    g_status.notice = "completed:" + fn;
                }
                if (matchedIdx >= 0 && matchedIdx < static_cast<int>(g_req.items.size())) {
                    g_req.items[static_cast<size_t>(matchedIdx)].downloaded = true;
                } else if (g_status.currentIndex >= 0 && g_status.currentIndex < static_cast<int>(g_req.items.size())) {
                    // For multi-file pages, mark the first still-undownloaded sibling on the current URL group
                    std::string curNorm = NormalizeGroupUrlA(g_req.items[static_cast<size_t>(g_status.currentIndex)].url);
                    int fallbackIdx = -1;
                    for (size_t k = 0; k < g_req.items.size(); ++k) {
                        if (!g_req.items[k].downloaded && NormalizeGroupUrlA(g_req.items[k].url) == curNorm) {
                            fallbackIdx = static_cast<int>(k);
                            break;
                        }
                    }
                    if (fallbackIdx >= 0) {
                        g_req.items[static_cast<size_t>(fallbackIdx)].downloaded = true;
                    } else {
                        g_req.items[static_cast<size_t>(g_status.currentIndex)].downloaded = true;
                    }
                }
                RecomputeSummaryLocked();
            }
            if (g_mainHwnd) PostMessageW(g_mainHwnd, WM_APP_BROWSER_HUD, 0, 0);
        } else if (st == COREWEBVIEW2_DOWNLOAD_STATE_INTERRUPTED) {
            COREWEBVIEW2_DOWNLOAD_INTERRUPT_REASON ir = COREWEBVIEW2_DOWNLOAD_INTERRUPT_REASON_NONE;
            sender->get_InterruptReason(&ir);
            bool isPaused = (ir == COREWEBVIEW2_DOWNLOAD_INTERRUPT_REASON_USER_PAUSED);
            bool isCancelled = (ir == COREWEBVIEW2_DOWNLOAD_INTERRUPT_REASON_USER_CANCELED);
            std::wstring cleanTarget;
            if (!isPaused) {
                auto itRt = g_activeOps.find(dlId_);
                if (itRt != g_activeOps.end()) {
                    cleanTarget = itRt->second.targetPath;
                    if (itRt->second.op) itRt->second.op->Release();
                    g_activeOps.erase(itRt);
                }
                if (isCancelled && !cleanTarget.empty()) {
                    DeleteFileW(cleanTarget.c_str());
                }
            }
            {
                std::lock_guard<std::mutex> lk(g_mu);
                for (auto& d : g_status.downloads) {
                    if (d.id == dlId_) {
                        if (isPaused)         d.state = "paused";
                        else if (isCancelled) d.state = "cancelled";
                        else                  d.state = "interrupted";
                        d.speedMBs = 0.0;
                        if (isCancelled) g_status.notice = "cancelled:" + d.fileName;
                        break;
                    }
                }
                if (!isPaused && !isCancelled) {
                    g_status.lastError = "download_interrupted_" + std::to_string(static_cast<int>(ir));
                }
                RecomputeSummaryLocked();
            }
            if (g_mainHwnd) PostMessageW(g_mainHwnd, WM_APP_BROWSER_HUD, 0, 0);
        } else if (st == COREWEBVIEW2_DOWNLOAD_STATE_IN_PROGRESS) {
            {
                std::lock_guard<std::mutex> lk(g_mu);
                for (auto& d : g_status.downloads) {
                    if (d.id == dlId_ && d.state == "paused") {
                        d.state = "active";
                        break;
                    }
                }
                RecomputeSummaryLocked();
            }
            if (g_mainHwnd) PostMessageW(g_mainHwnd, WM_APP_BROWSER_HUD, 0, 0);
        }
        return S_OK;
    }
private:
    uint32_t dlId_ = 0;
    std::atomic<ULONG> ref_{1};
};

// ---- ICoreWebView2_4 DownloadStarting Interceptor (DEDUP + AUTO-ROUTE TO manual_mods\) ----
class DownloadStartingHandler final : public ICoreWebView2DownloadStartingEventHandler {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2DownloadStartingEventHandler) {
            *ppv = static_cast<ICoreWebView2DownloadStartingEventHandler*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2DownloadStartingEventArgs* args) override {
        if (!args) return S_OK;
        LPWSTR origPath = nullptr;
        args->get_ResultFilePath(&origPath);
        std::wstring cleanFile = SanitizeDownloadFileNameW(origPath ? origPath : L"mod_archive.7z");
        if (origPath) CoTaskMemFree(origPath);

        std::string fnUtf8 = stratum::pack::WideToUtf8(cleanFile);
        std::string fnLow  = ToLowerAscii(fnUtf8);

        ICoreWebView2DownloadOperation* op = nullptr;
        std::string dlUriUtf8;
        INT64 tot = 0;
        if (SUCCEEDED(args->get_DownloadOperation(&op)) && op) {
            LPWSTR uriW = nullptr;
            if (SUCCEEDED(op->get_Uri(&uriW)) && uriW) {
                dlUriUtf8 = stratum::pack::WideToUtf8(uriW);
                CoTaskMemFree(uriW);
            }
            op->get_TotalBytesToReceive(&tot);
        }

        // 1. ANTI-DUPLICATE GUARD: if this file/URL is ALREADY actively downloading or paused, cancel the accidental duplicate click!
        bool isDuplicate = false;
        std::wstring destDir;
        uint32_t newId = 0;
        {
            std::lock_guard<std::mutex> lk(g_mu);
            for (const auto& existing : g_status.downloads) {
                if (existing.state == "active" || existing.state == "paused") {
                    if (ToLowerAscii(existing.fileName) == fnLow || (!dlUriUtf8.empty() && existing.url == dlUriUtf8)) {
                        isDuplicate = true;
                        break;
                    }
                }
            }
            if (isDuplicate) {
                g_status.duplicateBlockedCount++;
                g_status.notice = "duplicate:" + fnUtf8;
            } else {
                destDir = g_req.destDir;
                newId = g_nextDownloadId++;
                BrowserDownloadEntry entry;
                entry.id               = newId;
                entry.fileName         = fnUtf8;
                entry.url              = dlUriUtf8;
                entry.state            = "active";
                entry.bytesReceived    = 0;
                entry.totalBytes       = tot > 0 ? static_cast<uint64_t>(tot) : 0;
                entry.speedMBs         = 0.0;
                entry.matchedItemIndex = MatchItemIndexLocked(fnUtf8);
                g_status.downloads.push_back(std::move(entry));
                if (g_status.downloads.size() > 60) {
                    g_status.downloads.erase(g_status.downloads.begin());
                }
                g_status.lastError.clear();
                g_status.notice.clear();
                RecomputeSummaryLocked();
            }
        }

        if (isDuplicate) {
            args->put_Cancel(TRUE);
            args->put_Handled(TRUE);
            if (op) op->Release();
            if (g_mainHwnd) PostMessageW(g_mainHwnd, WM_APP_BROWSER_HUD, 0, 0);
            return S_OK;
        }

        std::wstring finalPath;
        if (!destDir.empty()) {
            stratum::pack::EnsureDirectoriesW(destDir);
            finalPath = destDir + L"\\" + cleanFile;
            args->put_ResultFilePath(finalPath.c_str());
            args->put_Handled(TRUE); // Suppress Edge default Save-As & download flyout!
        }

        if (op) {
            ActiveDlRuntime rt;
            rt.op              = op;
            rt.op->AddRef(); // Held in g_activeOps until completed/cancelled!
            rt.lastSampleTick  = GetTickCount64();
            rt.lastSampleBytes = 0;
            rt.targetPath      = finalPath;
            g_activeOps[newId] = rt;

            EventRegistrationToken t1{}, t2{};
            auto* bh = new DownloadBytesHandler(newId);
            op->add_BytesReceivedChanged(bh, &t1);
            bh->Release();
            auto* sh = new DownloadStateHandler(newId);
            op->add_StateChanged(sh, &t2);
            sh->Release();
            op->Release();
        }

        if (g_mainHwnd) PostMessageW(g_mainHwnd, WM_APP_BROWSER_HUD, 0, 0);
        return S_OK;
    }
private:
    std::atomic<ULONG> ref_{1};
};

// ---- Built-in WebView2 Ad & Popunder Network Blocker ----
class AdBlockResourceHandler final : public ICoreWebView2WebResourceRequestedEventHandler {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2WebResourceRequestedEventHandler) {
            *ppv = static_cast<ICoreWebView2WebResourceRequestedEventHandler*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) override {
        if (!args || !g_browserEnv) return S_OK;
        ICoreWebView2WebResourceRequest* req = nullptr;
        if (SUCCEEDED(args->get_Request(&req)) && req) {
            LPWSTR uriW = nullptr;
            if (SUCCEEDED(req->get_Uri(&uriW)) && uriW) {
                if (IsBlockedAdHostA(stratum::pack::WideToUtf8(uriW))) {
                    ICoreWebView2WebResourceResponse* resp = nullptr;
                    if (SUCCEEDED(g_browserEnv->CreateWebResourceResponse(nullptr, 403, L"Blocked", L"Content-Type: text/plain\r\n", &resp)) && resp) {
                        args->put_Response(resp);
                        resp->Release();
                    }
                }
                CoTaskMemFree(uriW);
            }
            req->Release();
        }
        return S_OK;
    }
private:
    std::atomic<ULONG> ref_{1};
};

// ---- Keep target="_blank" download links trapped inside our interceptor window (and kill ad popunders!) ----
class NewWindowHandler final : public ICoreWebView2NewWindowRequestedEventHandler {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2NewWindowRequestedEventHandler) {
            *ppv = static_cast<ICoreWebView2NewWindowRequestedEventHandler*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2* sender, ICoreWebView2NewWindowRequestedEventArgs* args) override {
        if (!sender || !args) return S_OK;
        LPWSTR uri = nullptr;
        if (SUCCEEDED(args->get_Uri(&uri)) && uri && uri[0]) {
            args->put_Handled(TRUE);
            if (!IsBlockedAdHostA(stratum::pack::WideToUtf8(uri))) {
                sender->Navigate(uri);
            }
        }
        if (uri) CoTaskMemFree(uri);
        return S_OK;
    }
private:
    std::atomic<ULONG> ref_{1};
};

// ---- Inject STRATUM HUD + Sidebar Download Manager + Highlighter after every navigation ----
class NavCompletedHandler final : public ICoreWebView2NavigationCompletedEventHandler {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2NavigationCompletedEventHandler) {
            *ppv = static_cast<ICoreWebView2NavigationCompletedEventHandler*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2* sender, ICoreWebView2NavigationCompletedEventArgs*) override {
        if (sender) {
            LPWSTR curUri = nullptr;
            if (SUCCEEDED(sender->get_Source(&curUri)) && curUri) {
                std::lock_guard<std::mutex> lk(g_mu);
                g_status.currentUrl = stratum::pack::WideToUtf8(curUri);
                CoTaskMemFree(curUri);
            }
        }
        InjectHudScriptOnUiThread();
        return S_OK;
    }
private:
    std::atomic<ULONG> ref_{1};
};

// ---- Handle HUD & Sidebar Commands (Prev / Next / Goto / Cancel / Pause / Resume / Sidebar Toggle) ----
class WebMsgHandler final : public ICoreWebView2WebMessageReceivedEventHandler {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2WebMessageReceivedEventHandler) {
            *ppv = static_cast<ICoreWebView2WebMessageReceivedEventHandler*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2* sender, ICoreWebView2WebMessageReceivedEventArgs* args) override {
        if (!args) return S_OK;
        LPWSTR msgW = nullptr;
        if (SUCCEEDED(args->TryGetWebMessageAsString(&msgW)) && msgW) {
            std::wstring cmd(msgW);
            CoTaskMemFree(msgW);
            if (cmd == L"stratum:next") {
                int nextIdx = 0;
                {
                    std::lock_guard<std::mutex> lk(g_mu);
                    int n = static_cast<int>(g_req.items.size());
                    if (n > 0) {
                        int cur = std::clamp(g_status.currentIndex, 0, n - 1);
                        std::string curNorm = NormalizeGroupUrlA(g_req.items[static_cast<size_t>(cur)].url);
                        int fallbackOtherUrl = (cur + 1) % n;
                        bool foundOther = false;
                        nextIdx = fallbackOtherUrl;
                        for (int step = 1; step <= n; ++step) {
                            int cand = (cur + step) % n;
                            std::string candNorm = NormalizeGroupUrlA(g_req.items[static_cast<size_t>(cand)].url);
                            if (candNorm == curNorm) continue;
                            if (!foundOther) {
                                fallbackOtherUrl = cand;
                                foundOther = true;
                            }
                            if (!g_req.items[static_cast<size_t>(cand)].downloaded) {
                                nextIdx = cand;
                                break;
                            }
                            nextIdx = fallbackOtherUrl;
                        }
                    }
                }
                NavigateToIndexOnUiThread(nextIdx);
            } else if (cmd == L"stratum:prev") {
                int prevIdx = 0;
                {
                    std::lock_guard<std::mutex> lk(g_mu);
                    int n = static_cast<int>(g_req.items.size());
                    if (n > 0) {
                        int cur = std::clamp(g_status.currentIndex, 0, n - 1);
                        std::string curNorm = NormalizeGroupUrlA(g_req.items[static_cast<size_t>(cur)].url);
                        prevIdx = (cur - 1 + n) % n;
                        for (int step = 1; step <= n; ++step) {
                            int cand = (cur - step + n) % n;
                            if (NormalizeGroupUrlA(g_req.items[static_cast<size_t>(cand)].url) != curNorm) {
                                // Jump to first item of that previous URL group
                                std::string prevNorm = NormalizeGroupUrlA(g_req.items[static_cast<size_t>(cand)].url);
                                while (cand > 0 && NormalizeGroupUrlA(g_req.items[static_cast<size_t>(cand - 1)].url) == prevNorm) {
                                    --cand;
                                }
                                prevIdx = cand;
                                break;
                            }
                        }
                    }
                }
                NavigateToIndexOnUiThread(prevIdx);
            } else if (cmd.rfind(L"stratum:goto:", 0) == 0) {
                int idx = _wtoi(cmd.c_str() + 13);
                NavigateToIndexOnUiThread(idx);
            } else if (cmd.rfind(L"stratum:dlcancel:", 0) == 0) {
                uint32_t id = static_cast<uint32_t>(_wtoi(cmd.c_str() + 17));
                HandleBrowserDlActionOnUiThread(id, 1);
            } else if (cmd.rfind(L"stratum:dlpause:", 0) == 0) {
                uint32_t id = static_cast<uint32_t>(_wtoi(cmd.c_str() + 16));
                HandleBrowserDlActionOnUiThread(id, 2);
            } else if (cmd.rfind(L"stratum:dlresume:", 0) == 0) {
                uint32_t id = static_cast<uint32_t>(_wtoi(cmd.c_str() + 17));
                HandleBrowserDlActionOnUiThread(id, 3);
            } else if (cmd == L"stratum:togglesidebar") {
                {
                    std::lock_guard<std::mutex> lk(g_mu);
                    g_status.sidebarOpen = !g_status.sidebarOpen;
                }
                InjectHudScriptOnUiThread();
            } else if (cmd == L"stratum:back" && sender) {
                sender->GoBack();
            } else if (cmd == L"stratum:reload" && sender) {
                sender->Reload();
            } else if (cmd == L"stratum:openfolder") {
                std::wstring dir;
                { std::lock_guard<std::mutex> lk(g_mu); dir = g_req.destDir; }
                if (!dir.empty()) {
                    stratum::pack::EnsureDirectoriesW(dir);
                    ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                }
            } else if (cmd == L"stratum:close") {
                HandleBrowserCloseOnUiThread();
            }
        }
        return S_OK;
    }
private:
    std::atomic<ULONG> ref_{1};
};

class BrowserCtrlCompletedHandler final : public ICoreWebView2CreateCoreWebView2ControllerCompletedHandler {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler) {
            *ppv = static_cast<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT result, ICoreWebView2Controller* controller) override {
        g_ctrlCreating = false;
        if (FAILED(result) || !controller || !g_browserHwnd) return S_OK;

        g_browserCtrl = controller;
        g_browserCtrl->AddRef();

        ICoreWebView2Controller2* ctrl2 = nullptr;
        if (SUCCEEDED(g_browserCtrl->QueryInterface(IID_ICoreWebView2Controller2, reinterpret_cast<void**>(&ctrl2))) && ctrl2) {
            COREWEBVIEW2_COLOR bg{ 255, 11, 14, 20 };
            ctrl2->put_DefaultBackgroundColor(bg);
            ctrl2->Release();
        }

        if (SUCCEEDED(g_browserCtrl->get_CoreWebView2(&g_browserWv)) && g_browserWv) {
            ICoreWebView2Settings* settings = nullptr;
            if (SUCCEEDED(g_browserWv->get_Settings(&settings)) && settings) {
                settings->put_AreDefaultContextMenusEnabled(TRUE);
                settings->put_IsStatusBarEnabled(TRUE);
                settings->put_IsZoomControlEnabled(TRUE);
                settings->put_IsWebMessageEnabled(TRUE);
                settings->Release();
            }

            ICoreWebView2_4* wv4 = nullptr;
            if (SUCCEEDED(g_browserWv->QueryInterface(IID_ICoreWebView2_4, reinterpret_cast<void**>(&wv4))) && wv4) {
                EventRegistrationToken dlTok{};
                auto* dlH = new DownloadStartingHandler();
                wv4->add_DownloadStarting(dlH, &dlTok);
                dlH->Release();
                wv4->Release();
            }

            g_browserWv->AddWebResourceRequestedFilter(L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
            EventRegistrationToken adTok{};
            auto* adH = new AdBlockResourceHandler();
            g_browserWv->add_WebResourceRequested(adH, &adTok);
            adH->Release();

            EventRegistrationToken nwTok{};
            auto* nwH = new NewWindowHandler();
            g_browserWv->add_NewWindowRequested(nwH, &nwTok);
            nwH->Release();

            EventRegistrationToken navTok{};
            auto* navH = new NavCompletedHandler();
            g_browserWv->add_NavigationCompleted(navH, &navTok);
            navH->Release();

            EventRegistrationToken msgTok{};
            auto* msgH = new WebMsgHandler();
            g_browserWv->add_WebMessageReceived(msgH, &msgTok);
            msgH->Release();

            ResizeBrowserWebView();
            g_browserCtrl->put_IsVisible(TRUE);

            if (!g_pendingNavUrl.empty()) {
                std::wstring u = g_pendingNavUrl;
                g_pendingNavUrl.clear();
                g_browserWv->Navigate(u.c_str());
            } else {
                int idx = 0;
                { std::lock_guard<std::mutex> lk(g_mu); idx = g_status.currentIndex; }
                NavigateToIndexOnUiThread(idx);
            }
        }
        return S_OK;
    }
private:
    std::atomic<ULONG> ref_{1};
};

class BrowserEnvCompletedHandler final : public ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler) {
            *ppv = static_cast<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT result, ICoreWebView2Environment* env) override {
        g_envCreating = false;
        if (FAILED(result) || !env || !g_browserHwnd) return S_OK;
        g_browserEnv = env;
        g_browserEnv->AddRef();
        g_ctrlCreating = true;
        auto* ch = new BrowserCtrlCompletedHandler();
        g_browserEnv->CreateCoreWebView2Controller(g_browserHwnd, ch);
        ch->Release();
        return S_OK;
    }
private:
    std::atomic<ULONG> ref_{1};
};

LRESULT CALLBACK BrowserWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_SIZE:
            ResizeBrowserWebView();
            return 0;
        case WM_CLOSE:
            ShowWindow(hwnd, SW_HIDE);
            {
                std::lock_guard<std::mutex> lk(g_mu);
                g_status.open = false;
            }
            return 0;
        case WM_DESTROY:
            ReleaseAllActiveOpsOnUiThread();
            if (g_browserWv)   { g_browserWv->Release(); g_browserWv = nullptr; }
            if (g_browserCtrl) { g_browserCtrl->Close(); g_browserCtrl->Release(); g_browserCtrl = nullptr; }
            if (g_browserEnv)  { g_browserEnv->Release(); g_browserEnv = nullptr; }
            g_browserHwnd = nullptr;
            {
                std::lock_guard<std::mutex> lk(g_mu);
                g_status.open = false;
            }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void EnsureBrowserWindowCreatedOnUiThread() {
    if (!g_browserHwnd) {
        static bool regDone = false;
        if (!regDone) {
            constexpr WORD kAppIconId = 101;
            HICON hBig = static_cast<HICON>(LoadImageW(g_hInst, MAKEINTRESOURCEW(kAppIconId), IMAGE_ICON,
                                                       GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
            HICON hSm  = static_cast<HICON>(LoadImageW(g_hInst, MAKEINTRESOURCEW(kAppIconId), IMAGE_ICON,
                                                       GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
            WNDCLASSEXW wc{};
            wc.cbSize        = sizeof(wc);
            wc.lpfnWndProc   = BrowserWndProc;
            wc.hInstance     = g_hInst;
            wc.hIcon         = hBig;
            wc.hIconSm       = hSm;
            wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
            wc.hbrBackground = CreateSolidBrush(RGB(11, 14, 20));
            wc.lpszClassName = L"StratumDownloadBrowserWindow";
            RegisterClassExW(&wc);
            regDone = true;
        }

        int sw = GetSystemMetrics(SM_CXSCREEN);
        int sh = GetSystemMetrics(SM_CYSCREEN);
        int w  = std::min(1420, sw - 70);
        int h  = std::min(880, sh - 80);
        int x  = (sw - w) / 2;
        int y  = (sh - h) / 2;

        g_browserHwnd = CreateWindowExW(
            WS_EX_APPWINDOW,
            L"StratumDownloadBrowserWindow",
            L"STRATUM — Встроенный загрузчик модов",
            WS_OVERLAPPEDWINDOW,
            x, y, w, h,
            nullptr, nullptr, g_hInst, nullptr);

        if (g_browserHwnd) {
            DWORD dark = 1;
            DwmSetWindowAttribute(g_browserHwnd, 20, &dark, sizeof(dark));
            DWORD corner = 2;
            DwmSetWindowAttribute(g_browserHwnd, 33, &corner, sizeof(corner));
        }
    }

    if (!g_browserHwnd) return;

    ShowWindow(g_browserHwnd, SW_SHOW);
    SetForegroundWindow(g_browserHwnd);
    UpdateWindowTitleOnUiThread();

    if (!g_browserWv && !g_envCreating && !g_ctrlCreating && g_hWvLoader) {
        if (g_browserEnv) {
            g_ctrlCreating = true;
            auto* ch = new BrowserCtrlCompletedHandler();
            g_browserEnv->CreateCoreWebView2Controller(g_browserHwnd, ch);
            ch->Release();
        } else {
            auto fnCreate = reinterpret_cast<FnCreateWebView2Env>(
                GetProcAddress(g_hWvLoader, "CreateCoreWebView2EnvironmentWithOptions"));
            if (fnCreate) {
                // Local-only persistent cookie profile (NEVER bundled into releases!)
                std::wstring browserCacheDir = g_wsRoot + L"\\ui\\webview_browser_cache";
                stratum::pack::EnsureDirectoriesW(browserCacheDir);
                g_envCreating = true;
                auto* eh = new BrowserEnvCompletedHandler();
                if (FAILED(fnCreate(nullptr, browserCacheDir.c_str(), nullptr, eh))) {
                    g_envCreating = false;
                }
                eh->Release();
            }
        }
    }
}

} // namespace

// ---- Build In-Page Top HUD + Left Clickable Queue & Download Manager Sidebar + Target Highlighter ----
std::wstring BuildBrowserAssistantScript(const BrowserSessionRequest& req,
                                         int activeIndex,
                                         const BrowserLiveStatus& live) {
    using stratum::pack::JsonValue;
    using stratum::pack::SerializeJson;

    int n = static_cast<int>(req.items.size());
    int idx = (n > 0) ? std::clamp(activeIndex, 0, n - 1) : 0;

    JsonValue::Object cfg;
    cfg["lang"]             = req.language;
    cfg["sidebarOpen"]      = live.sidebarOpen;
    cfg["destDir"]          = stratum::pack::WideToUtf8(req.destDir);
    cfg["currentIndex"]     = static_cast<int64_t>(idx);
    cfg["totalItems"]       = static_cast<int64_t>(n);
    cfg["downloadedCount"]  = static_cast<int64_t>(live.downloadedCount);
    cfg["downloading"]      = live.downloading;
    cfg["activeDownloadId"] = static_cast<uint64_t>(live.activeDownloadId);
    cfg["activeFileName"]   = live.activeFileName;
    cfg["bytesReceived"]    = live.bytesReceived;
    cfg["totalBytes"]       = live.totalBytes;
    cfg["speedMBs10"]       = static_cast<int64_t>(live.speedMBs * 10.0);
    cfg["notice"]           = live.notice;
    cfg["lastError"]        = live.lastError;

    JsonValue::Array completedArr;
    for (const auto& f : live.completedFiles) completedArr.push_back(f);
    cfg["completedFiles"] = std::move(completedArr);

    JsonValue::Array dlArr;
    for (const auto& d : live.downloads) {
        JsonValue::Object o;
        o["id"]               = static_cast<uint64_t>(d.id);
        o["fileName"]         = d.fileName;
        o["state"]            = d.state;
        o["bytesReceived"]    = d.bytesReceived;
        o["totalBytes"]       = d.totalBytes;
        o["speedMBs10"]       = static_cast<int64_t>(d.speedMBs * 10.0);
        o["matchedItemIndex"] = static_cast<int64_t>(d.matchedItemIndex);
        dlArr.push_back(std::move(o));
    }
    cfg["downloads"] = std::move(dlArr);

    JsonValue::Array itemsArr;
    for (const auto& it : req.items) {
        JsonValue::Object o;
        o["name"]             = it.name;
        o["expectedFilename"] = !it.expectedFilename.empty() ? it.expectedFilename : it.name;
        o["url"]              = it.url;
        o["instructions"]     = it.instructions;
        o["downloaded"]       = it.downloaded;
        itemsArr.push_back(std::move(o));
    }
    cfg["items"] = std::move(itemsArr);

    std::string cfgJson = SerializeJson(cfg, 0);

    std::ostringstream js;
    js << "(function(){\n"
       << "const CFG = " << cfgJson << ";\n"
       << "window.__STRATUM_DL_CFG = CFG;\n"
       << "const isRu = (CFG.lang === 'ru');\n"
       << "const items = Array.isArray(CFG.items) ? CFG.items : [];\n"
       << "const cur = items[CFG.currentIndex] || { name: '', expectedFilename: '', url: '', instructions: '', downloaded: false };\n"
       << "const norm = s => String(s || '').toLowerCase().replace(/[^a-z0-9]/g, '');\n"
       << "const normUrl = u => {\n"
       << "  const s = String(u || '').trim().replace(/#.*$/, '').replace(/\\/+$/, '');\n"
       << "  const m = s.match(/^(https?:\\/\\/[^/?#]+)(.*)$/i);\n"
       << "  return m ? (m[1].toLowerCase() + m[2]) : s.toLowerCase();\n"
       << "};\n"
       << "const fmtSize = b => (b >= 1073741824 ? (b/1073741824).toFixed(2)+' GB' : (b >= 1048576 ? (b/1048576).toFixed(1)+' MB' : Math.round(b/1024)+' KB'));\n"
       << "const fmtSpd = s10 => (Number(s10 || 0) / 10).toFixed(1) + ' MB/s';\n"
       << "const post = m => { try { window.chrome && window.chrome.webview && window.chrome.webview.postMessage(m); } catch(e){} };\n"
       << "const destLeaf = String(CFG.destDir || 'manual_mods').split(/[\\\\/]/).filter(Boolean).pop() || 'manual_mods';\n"
       << "const mk = (tag, cls, txt) => {\n"
       << "  const el = document.createElement(tag);\n"
       << "  if (cls) el.className = cls;\n"
       << "  if (txt !== undefined && txt !== null) el.textContent = String(txt);\n"
       << "  return el;\n"
       << "};\n"
       << "\n"
       << "// Mark Google Drive usercontent virus-scan page for dark-theme contrast fix\n"
       << "const isGdUserContent = /(^|\\.)drive\\.usercontent\\.google\\.com$/i.test(location.hostname);\n"
       << "if (isGdUserContent) document.documentElement.setAttribute('data-stratum-gdrive', '1');\n"
       << "\n"
       << "// 1. Inject styles once (TrustedTypes-safe, includes LoversLab ad-hiding & Google Drive contrast)\n"
       << "if (!document.getElementById('__stratum_hl_css')) {\n"
       << "  const st = document.createElement('style');\n"
       << "  st.id = '__stratum_hl_css';\n"
       << "  const cssTxt = `\n"
       << "    @keyframes __stratumPulse {\n"
       << "      0%,100% { box-shadow: 0 0 0 3px #f6c453, 0 0 22px rgba(246,196,83,0.95); }\n"
       << "      50%     { box-shadow: 0 0 0 6px #ffe38f, 0 0 34px rgba(255,227,143,1); }\n"
       << "    }\n"
       << "    [data-stratum-hl='1'] {\n"
       << "      outline: 3px solid #f6c453 !important; outline-offset: 2px !important;\n"
       << "      animation: __stratumPulse 1.35s ease-in-out infinite !important;\n"
       << "      border-radius: 6px !important; position: relative !important;\n"
       << "    }\n"
       << "    .__stratum_tag {\n"
       << "      display: inline-block; margin-left: 8px; padding: 3px 9px; border-radius: 999px;\n"
       << "      background: linear-gradient(135deg,#f6c453,#e89b2d); color: #11151e;\n"
       << "      font: 800 11px/1.2 'Segoe UI',sans-serif; letter-spacing: .04em;\n"
       << "      box-shadow: 0 4px 14px rgba(0,0,0,.55); vertical-align: middle; pointer-events: none;\n"
       << "    }\n"
       << "    /* Hide ad slots & sticky overlays on external mod hosts */\n"
       << "    .ipsAdvertisement, [data-role='advertisement'], .ipsAd, ins.adsbygoogle, .adsbygoogle,\n"
       << "    [id^='google_ads_'], iframe[src*='exoclick'], iframe[src*='juicyads'], iframe[src*='trafficjunky'],\n"
       << "    iframe[src*='tsyndicate'], iframe[src*='realsrv'], iframe[src*='doubleclick'], iframe[src*='googlesyndication'],\n"
       << "    a[href*='ourdream.ai'], a[href*='nutaku.'], a[href*='candy.ai'], a[href*='exoclick'], a[href*='juicyads'] {\n"
       << "      display: none !important; visibility: hidden !important; pointer-events: none !important;\n"
       << "    }\n"
       << "    /* Readable dark styling for Google Drive virus-scan confirmation page */\n"
       << "    html[data-stratum-gdrive='1'], html[data-stratum-gdrive='1'] body {\n"
       << "      background: #0f172a !important; color: #f1f5f9 !important; font-family: 'Segoe UI', system-ui, sans-serif !important;\n"
       << "    }\n"
       << "    html[data-stratum-gdrive='1'] a { color: #7dd3fc !important; }\n"
       << "    html[data-stratum-gdrive='1'] p, html[data-stratum-gdrive='1'] div, html[data-stratum-gdrive='1'] span {\n"
       << "      color: #e2e8f0 !important;\n"
       << "    }\n"
       << "    html[data-stratum-gdrive='1'] #uc-download-link,\n"
       << "    html[data-stratum-gdrive='1'] input[type='submit'],\n"
       << "    html[data-stratum-gdrive='1'] button[type='submit'] {\n"
       << "      background: linear-gradient(135deg,#f6c453,#d99a26) !important; color: #10141e !important;\n"
       << "      border: 1px solid #ffe38f !important; border-radius: 8px !important; padding: 10px 20px !important;\n"
       << "      font: 800 14px/1.2 'Segoe UI',sans-serif !important; cursor: pointer !important;\n"
       << "    }\n"
       << "    #__stratum_dl_hud {\n"
       << "      position: fixed; top: 0; left: 0; right: 0; height: 56px; z-index: 2147483647;\n"
       << "      background: rgba(9,13,21,0.97); backdrop-filter: blur(12px);\n"
       << "      border-bottom: 1.5px solid rgba(246,196,83,0.58);\n"
       << "      color: #edf1f8 !important; font: 500 12.5px/1.3 'Segoe UI',system-ui,sans-serif;\n"
       << "      padding: 0 12px; display: flex; align-items: center; gap: 9px;\n"
       << "      box-shadow: 0 6px 24px rgba(0,0,0,0.68); box-sizing: border-box;\n"
       << "    }\n"
       << "    #__stratum_dl_hud * { box-sizing: border-box; }\n"
       << "    #__stratum_dl_hud .sh-badge {\n"
       << "      padding: 3px 8px; border-radius: 6px; font-weight: 800; font-size: 11px; letter-spacing: .06em;\n"
       << "      background: linear-gradient(135deg,#f6c453,#c9942c); color: #10141e !important; white-space: nowrap;\n"
       << "    }\n"
       << "    #__stratum_dl_hud .sh-file {\n"
       << "      font-family: Consolas,monospace; font-weight: 700; color: #ffd97d !important;\n"
       << "      background: rgba(246,196,83,0.14); border: 1px solid rgba(246,196,83,0.35);\n"
       << "      padding: 3px 8px; border-radius: 6px; max-width: 240px; overflow: hidden; text-overflow: ellipsis; white-space: nowrap;\n"
       << "    }\n"
       << "    #__stratum_dl_hud .sh-grp {\n"
       << "      padding: 3px 8px; border-radius: 999px; font-weight: 800; font-size: 11px; white-space: nowrap;\n"
       << "      background: rgba(56,189,248,0.16); border: 1px solid rgba(56,189,248,0.45); color: #7dd3fc !important;\n"
       << "    }\n"
       << "    #__stratum_dl_hud .sh-grp.partial { background: rgba(245,158,11,0.22); border-color: rgba(245,158,11,0.75); color: #fcd34d !important; }\n"
       << "    #__stratum_dl_hud .sh-grp.done { background: rgba(34,197,94,0.20); border-color: rgba(34,197,94,0.65); color: #86efac !important; }\n"
       << "    #__stratum_dl_hud .sh-live {\n"
       << "      flex: 1 1 180px; display: flex; align-items: center; gap: 8px; min-width: 0;\n"
       << "    }\n"
       << "    #__stratum_dl_hud .sh-pill {\n"
       << "      font-size: 11.5px; font-weight: 700; padding: 4px 10px; border-radius: 999px; white-space: nowrap;\n"
       << "      background: rgba(56,189,248,0.16); border: 1px solid rgba(56,189,248,0.45); color: #7dd3fc !important;\n"
       << "      overflow: hidden; text-overflow: ellipsis;\n"
       << "    }\n"
       << "    #__stratum_dl_hud .sh-pill.ok { background: rgba(34,197,94,0.18); border-color: rgba(34,197,94,0.55); color: #86efac !important; }\n"
       << "    #__stratum_dl_hud .sh-pill.warn { background: rgba(245,158,11,0.22); border-color: rgba(245,158,11,0.65); color: #fde68a !important; }\n"
       << "    #__stratum_dl_hud .sh-bar { width: 110px; height: 7px; border-radius: 99px; background: rgba(255,255,255,0.12); overflow: hidden; flex-shrink: 0; }\n"
       << "    #__stratum_dl_hud .sh-bar-fill { height: 100%; background: linear-gradient(90deg,#38bdf8,#f6c453); transition: width .2s; }\n"
       << "    #__stratum_dl_hud .sh-btns { display: flex; gap: 5px; margin-left: auto; align-items: center; flex-shrink: 0; }\n"
       << "    #__stratum_dl_hud button, #__stratum_dl_sidebar button {\n"
       << "      background: #1b2436; color: #eef3fb !important; border: 1px solid rgba(255,255,255,0.18);\n"
       << "      border-radius: 7px; padding: 5px 9px; font: 600 11.5px 'Segoe UI',sans-serif; cursor: pointer;\n"
       << "    }\n"
       << "    #__stratum_dl_hud button:hover, #__stratum_dl_sidebar button:hover { background: #29354d; border-color: #f6c453; }\n"
       << "    #__stratum_dl_hud button.primary { background: linear-gradient(135deg,#f6c453,#d99a26); color: #10141e !important; border-color: #ffe38f; font-weight: 800; }\n"
       << "    #__stratum_dl_hud button.danger, #__stratum_dl_sidebar button.danger { background: rgba(239,68,68,0.2); border-color: rgba(248,113,113,0.55); color: #fecaca !important; }\n"
       << "    #__stratum_dl_hud button.danger:hover, #__stratum_dl_sidebar button.danger:hover { background: rgba(239,68,68,0.42); }\n"
       << "\n"
       << "    /* Left Clickable Mod Queue + Live Download Manager Sidebar */\n"
       << "    #__stratum_dl_sidebar {\n"
       << "      position: fixed; top: 56px; left: 0; bottom: 0; width: 312px; z-index: 2147483646;\n"
       << "      background: rgba(10,14,22,0.97); backdrop-filter: blur(14px);\n"
       << "      border-right: 1.5px solid rgba(246,196,83,0.34);\n"
       << "      color: #e6eef8 !important; font: 500 12px/1.35 'Segoe UI',system-ui,sans-serif;\n"
       << "      display: flex; flex-direction: column; box-shadow: 6px 0 28px rgba(0,0,0,0.62);\n"
       << "      box-sizing: border-box;\n"
       << "    }\n"
       << "    #__stratum_dl_sidebar.collapsed { display: none !important; }\n"
       << "    #__stratum_dl_sidebar * { box-sizing: border-box; }\n"
       << "    .ssb-sec-head {\n"
       << "      padding: 9px 12px; font-size: 11px; font-weight: 800; letter-spacing: .07em; text-transform: uppercase;\n"
       << "      color: #f6c453 !important; background: rgba(255,255,255,0.03); border-bottom: 1px solid rgba(255,255,255,0.08);\n"
       << "      display: flex; justify-content: space-between; align-items: center;\n"
       << "    }\n"
       << "    .ssb-list { flex: 1 1 55%; overflow-y: auto; padding: 6px; display: flex; flex-direction: column; gap: 5px; }\n"
       << "    .ssb-item {\n"
       << "      text-align: left; width: 100%; padding: 7px 9px !important; border-radius: 8px !important;\n"
       << "      background: rgba(20,28,43,0.78) !important; border: 1px solid rgba(148,163,184,0.18) !important;\n"
       << "      display: flex; flex-direction: column; gap: 3px; transition: all .15s;\n"
       << "    }\n"
       << "    .ssb-item.active { border-color: #f6c453 !important; background: rgba(246,196,83,0.14) !important; }\n"
       << "    .ssb-item.partial { border-color: #f59e0b !important; background: rgba(245,158,11,0.18) !important; }\n"
       << "    .ssb-item.done { border-color: rgba(52,211,153,0.48) !important; background: rgba(16,44,34,0.58) !important; }\n"
       << "    .ssb-item.dl { border-color: rgba(56,189,248,0.62) !important; background: rgba(14,38,58,0.74) !important; }\n"
       << "    .ssb-item-top { display: flex; align-items: center; gap: 6px; font-weight: 700; color: #f1f5f9 !important; width: 100%; }\n"
       << "    .ssb-item-name { flex: 1; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; font-family: Consolas,monospace; font-size: 11.5px; color: #f1f5f9 !important; }\n"
       << "    .ssb-cnt {\n"
       << "      padding: 1px 6px; border-radius: 999px; font-size: 10px; font-weight: 800; flex-shrink: 0;\n"
       << "      background: rgba(148,163,184,0.20); color: #cbd5e1 !important;\n"
       << "    }\n"
       << "    .ssb-cnt.partial { background: rgba(245,158,11,0.34); color: #fde68a !important; }\n"
       << "    .ssb-cnt.done { background: rgba(34,197,94,0.28); color: #86efac !important; }\n"
       << "    .ssb-item-sub { font-size: 10.5px; color: #94a3b8 !important; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; width: 100%; }\n"
       << "    .ssb-subfiles { display: flex; flex-direction: column; gap: 2px; margin-top: 2px; padding-left: 16px; width: 100%; }\n"
       << "    .ssb-sf { font-family: Consolas,monospace; font-size: 10.5px; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; color: #e2e8f0 !important; }\n"
       << "    .ssb-sf.ok { color: #86efac !important; opacity: 0.88; }\n"
       << "    .ssb-sf.dl { color: #7dd3fc !important; font-weight: 700; }\n"
       << "    .ssb-dls { flex: 0 1 42%; max-height: 270px; overflow-y: auto; padding: 6px; border-top: 1.5px solid rgba(56,189,248,0.28); display: flex; flex-direction: column; gap: 6px; }\n"
       << "    .ssb-dl-card {\n"
       << "      padding: 7px 9px; border-radius: 8px; background: rgba(16,24,38,0.92);\n"
       << "      border: 1px solid rgba(56,189,248,0.30); display: flex; flex-direction: column; gap: 5px;\n"
       << "    }\n"
       << "    .ssb-dl-card.completed { border-color: rgba(52,211,153,0.45); }\n"
       << "    .ssb-dl-card.cancelled, .ssb-dl-card.interrupted { border-color: rgba(248,113,113,0.35); opacity: 0.72; }\n"
       << "    .ssb-dl-row { display: flex; align-items: center; justify-content: space-between; gap: 6px; }\n"
       << "    .ssb-dl-fn { font-family: Consolas,monospace; font-size: 11px; font-weight: 700; color: #e2e8f0 !important; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; flex: 1; }\n"
       << "    .ssb-dl-meta { font-size: 10.5px; color: #7dd3fc !important; font-family: Consolas,monospace; }\n"
       << "    .ssb-dl-meta.muted { color: #94a3b8 !important; }\n"
       << "    .ssb-dl-bar { width: 100%; height: 6px; border-radius: 99px; background: rgba(255,255,255,0.10); overflow: hidden; }\n"
       << "    .ssb-dl-bar-fill { height: 100%; background: linear-gradient(90deg,#38bdf8,#34d399); transition: width .2s; }\n"
       << "    .ssb-dl-acts { display: flex; gap: 5px; }\n"
       << "    .ssb-dl-acts button { padding: 3px 7px !important; font-size: 10.5px !important; }\n"
       << "  `;\n"
       << "  try { st.textContent = cssTxt; } catch(_) { st.appendChild(document.createTextNode(cssTxt)); }\n"
       << "  (document.head || document.documentElement).appendChild(st);\n"
       << "}\n"
       << "\n"
       << "// 2. Build URL groups (so pages with 2+ files show one grouped card with Orange partial -> Green done traffic light!)\n"
       << "const groups = [];\n"
       << "const groupByKey = new Map();\n"
       << "items.forEach((it, idx) => {\n"
       << "  const k = normUrl(it.url) || ('__idx_' + idx);\n"
       << "  let g = groupByKey.get(k);\n"
       << "  if (!g) {\n"
       << "    g = { key: k, firstIdx: idx, entries: [], doneCount: 0, isActive: false };\n"
       << "    groupByKey.set(k, g);\n"
       << "    groups.push(g);\n"
       << "  }\n"
       << "  g.entries.push({ it, idx });\n"
       << "  if (it.downloaded) g.doneCount++;\n"
       << "  if (idx === CFG.currentIndex) g.isActive = true;\n"
       << "});\n"
       << "const curKey = normUrl(cur.url);\n"
       << "const curGroup = groupByKey.get(curKey) || { key: curKey, entries: [{ it: cur, idx: CFG.currentIndex }], doneCount: cur.downloaded ? 1 : 0, isActive: true };\n"
       << "const sameUrlMissing = curGroup.entries.filter(e => !e.it.downloaded).map(e => e.it);\n"
       << "const wantNames = sameUrlMissing.length > 0\n"
       << "  ? sameUrlMissing.map(x => x.expectedFilename || x.name)\n"
       << "  : curGroup.entries.map(e => e.it.expectedFilename || e.it.name);\n"
       << "\n"
       << "// 3. Ensure top HUD & left Sidebar containers exist\n"
       << "let hud = document.getElementById('__stratum_dl_hud');\n"
       << "if (!hud) {\n"
       << "  hud = document.createElement('div');\n"
       << "  hud.id = '__stratum_dl_hud';\n"
       << "  document.documentElement.appendChild(hud);\n"
       << "}\n"
       << "let sb = document.getElementById('__stratum_dl_sidebar');\n"
       << "if (!sb) {\n"
       << "  sb = document.createElement('aside');\n"
       << "  sb.id = '__stratum_dl_sidebar';\n"
       << "  document.documentElement.appendChild(sb);\n"
       << "}\n"
       << "sb.classList.toggle('collapsed', !CFG.sidebarOpen);\n"
       << "if (document.body) {\n"
       << "  document.body.style.paddingTop = '60px';\n"
       << "  document.body.style.paddingLeft = CFG.sidebarOpen ? '316px' : '0px';\n"
       << "}\n"
       << "\n"
       << "// 4. Render Top HUD using 100% pure DOM APIs (ZERO innerHTML — TrustedTypes-safe on Google Drive!)\n"
       << "const activeDl = (CFG.downloads || []).slice().reverse().find(d => d.state === 'active' || d.state === 'paused');\n"
       << "const hudFrag = document.createDocumentFragment();\n"
       << "const bSb = mk('button', '', '📋 ' + CFG.downloadedCount + '/' + Math.max(1, CFG.totalItems));\n"
       << "bSb.title = isRu ? 'Список модов и загрузки' : 'Mod queue & downloads';\n"
       << "bSb.onclick = () => post('stratum:togglesidebar');\n"
       << "hudFrag.appendChild(bSb);\n"
       << "hudFrag.appendChild(mk('span', 'sh-badge', 'STRATUM'));\n"
       << "if (curGroup.entries.length > 1) {\n"
       << "  const gDone = curGroup.doneCount, gTot = curGroup.entries.length;\n"
       << "  const gCls = 'sh-grp' + (gDone === gTot ? ' done' : (gDone > 0 ? ' partial' : ''));\n"
       << "  const gIc = gDone === gTot ? '✅' : (gDone > 0 ? '🟠' : '📦');\n"
       << "  const gEl = mk('span', gCls, gIc + ' ' + gDone + '/' + gTot + (isRu ? ' на стр.' : ' on page'));\n"
       << "  gEl.title = curGroup.entries.map(e => (e.it.downloaded ? '✅ ' : '○ ') + (e.it.expectedFilename || e.it.name)).join('\\n');\n"
       << "  hudFrag.appendChild(gEl);\n"
       << "}\n"
       << "const fileTxt = wantNames.slice(0, 2).join(' • ') + (wantNames.length > 2 ? (' +' + (wantNames.length - 2)) : '');\n"
       << "const fileEl = mk('span', 'sh-file', fileTxt);\n"
       << "fileEl.title = wantNames.join(' • ');\n"
       << "hudFrag.appendChild(fileEl);\n"
       << "const liveDiv = mk('div', 'sh-live');\n"
       << "if (CFG.notice && CFG.notice.startsWith('duplicate:')) {\n"
       << "  const dupFn = CFG.notice.slice(10);\n"
       << "  liveDiv.appendChild(mk('span', 'sh-pill warn', '⚠ ' + (isRu ? 'Дубликат отменён (уже качается): ' : 'Duplicate blocked: ') + dupFn));\n"
       << "} else if (activeDl) {\n"
       << "  const pct = activeDl.totalBytes > 0 ? Math.min(100, Math.round(activeDl.bytesReceived * 100 / activeDl.totalBytes)) : 0;\n"
       << "  const szTxt = activeDl.totalBytes > 0 ? (fmtSize(activeDl.bytesReceived) + ' / ' + fmtSize(activeDl.totalBytes) + ' (' + pct + '%)') : fmtSize(activeDl.bytesReceived);\n"
       << "  const spTxt = activeDl.state === 'paused' ? (isRu ? 'ПАУЗА' : 'PAUSED') : fmtSpd(activeDl.speedMBs10);\n"
       << "  liveDiv.appendChild(mk('span', 'sh-pill', '⬇ ' + activeDl.fileName + ' • ' + szTxt + ' • ' + spTxt));\n"
       << "  const bar = mk('div', 'sh-bar');\n"
       << "  const fill = mk('div', 'sh-bar-fill');\n"
       << "  fill.style.width = Math.max(pct, 4) + '%';\n"
       << "  bar.appendChild(fill);\n"
       << "  liveDiv.appendChild(bar);\n"
       << "  const bPr = mk('button', '', activeDl.state === 'paused' ? '▶' : '⏸');\n"
       << "  bPr.title = 'Pause/Resume';\n"
       << "  bPr.onclick = () => post((activeDl.state === 'paused' ? 'stratum:dlresume:' : 'stratum:dlpause:') + activeDl.id);\n"
       << "  liveDiv.appendChild(bPr);\n"
       << "  const bCn = mk('button', 'danger', '✕');\n"
       << "  bCn.title = isRu ? 'Отменить загрузку' : 'Cancel download';\n"
       << "  bCn.onclick = () => post('stratum:dlcancel:' + activeDl.id);\n"
       << "  liveDiv.appendChild(bCn);\n"
       << "} else if (CFG.notice && CFG.notice.startsWith('completed:')) {\n"
       << "  const doneFn = CFG.notice.slice(10);\n"
       << "  const remTxt = (curGroup.entries.length > 1 && sameUrlMissing.length > 0)\n"
       << "    ? (isRu ? (' • Осталось ещё ' + sameUrlMissing.length + ' на этой стр.!') : (' • ' + sameUrlMissing.length + ' more on this page!'))\n"
       << "    : '';\n"
       << "  liveDiv.appendChild(mk('span', remTxt ? 'sh-pill warn' : 'sh-pill ok', (remTxt ? '🟠 ' : '✅ ') + (isRu ? 'Сохранено в ' : 'Saved to ') + destLeaf + ': ' + doneFn + remTxt));\n"
       << "} else if (CFG.notice && CFG.notice.startsWith('cancelled:')) {\n"
       << "  liveDiv.appendChild(mk('span', 'sh-pill warn', '✕ ' + (isRu ? 'Загрузка отменена: ' : 'Cancelled: ') + CFG.notice.slice(10)));\n"
       << "} else {\n"
       << "  const tip = cur.instructions ? cur.instructions : (isRu ? ('Сохраняется авто в ' + destLeaf + '\\\\ • Выберите мод слева или жмите «Следующий ▶»') : ('Auto-saves to ' + destLeaf + '\\\\ • Click any mod on the left or Next ▶'));\n"
       << "  const pEl = mk('span', 'sh-pill', '🎯 ' + tip);\n"
       << "  pEl.title = tip;\n"
       << "  liveDiv.appendChild(pEl);\n"
       << "}\n"
       << "hudFrag.appendChild(liveDiv);\n"
       << "const btns = mk('div', 'sh-btns');\n"
       << "const bBack = mk('button', '', '←'); bBack.title = 'Back'; bBack.onclick = () => post('stratum:back'); btns.appendChild(bBack);\n"
       << "const bPrev = mk('button', '', '◀'); bPrev.title = isRu ? 'Предыдущая страница' : 'Previous page'; bPrev.onclick = () => post('stratum:prev'); btns.appendChild(bPrev);\n"
       << "const bNext = mk('button', 'primary', isRu ? 'Следующий ▶' : 'Next ▶'); bNext.onclick = () => post('stratum:next'); btns.appendChild(bNext);\n"
       << "const bDir  = mk('button', '', '📂'); bDir.title = CFG.destDir || destLeaf; bDir.onclick = () => post('stratum:openfolder'); btns.appendChild(bDir);\n"
       << "const bCls  = mk('button', '', '✕'); bCls.title = 'Close'; bCls.onclick = () => post('stratum:close'); btns.appendChild(bCls);\n"
       << "hudFrag.appendChild(btns);\n"
       << "hud.replaceChildren(hudFrag);\n"
       << "\n"
       << "// 5. Render Left Sidebar (100% pure DOM + Multi-File Orange/Green Traffic Light + Scroll Lock & Auto-Center)\n"
       << "const prevListEl = sb.querySelector('.ssb-list');\n"
       << "const prevDlEl   = sb.querySelector('.ssb-dls');\n"
       << "const prevListScroll = prevListEl ? prevListEl.scrollTop : 0;\n"
       << "const prevDlScroll   = prevDlEl ? prevDlEl.scrollTop : 0;\n"
       << "const activeByIdx = {};\n"
       << "(CFG.downloads || []).forEach(d => { if ((d.state === 'active' || d.state === 'paused') && d.matchedItemIndex >= 0) activeByIdx[d.matchedItemIndex] = d; });\n"
       << "const sbFrag = document.createDocumentFragment();\n"
       << "const hMods = mk('div', 'ssb-sec-head');\n"
       << "hMods.appendChild(mk('span', '', isRu ? '📋 Нужные файлы' : '📋 Required Mods'));\n"
       << "hMods.appendChild(mk('span', '', CFG.downloadedCount + ' / ' + CFG.totalItems));\n"
       << "sbFrag.appendChild(hMods);\n"
       << "const listDiv = mk('div', 'ssb-list');\n"
       << "let activeCardEl = null;\n"
       << "groups.forEach(g => {\n"
       << "  const tot = g.entries.length;\n"
       << "  const done = g.doneCount;\n"
       << "  const allDone = (done === tot);\n"
       << "  const partial = (done > 0 && done < tot);\n"
       << "  const grpDlEntry = g.entries.find(e => !!activeByIdx[e.idx]);\n"
       << "  const grpDl = grpDlEntry ? activeByIdx[grpDlEntry.idx] : null;\n"
       << "  let cls = 'ssb-item';\n"
       << "  if (g.isActive) cls += ' active';\n"
       << "  if (allDone) cls += ' done';\n"
       << "  else if (partial) cls += ' partial';\n"
       << "  else if (grpDl) cls += ' dl';\n"
       << "  const ic = allDone ? '✅' : (partial ? '🟠' : (grpDl ? '⬇' : (g.isActive ? '🎯' : '○')));\n"
       << "  const firstPending = g.entries.find(e => !e.it.downloaded) || g.entries[0];\n"
       << "  const card = mk('button', cls);\n"
       << "  card.onclick = () => post('stratum:goto:' + firstPending.idx);\n"
       << "  if (g.isActive) activeCardEl = card;\n"
       << "  const topRow = mk('div', 'ssb-item-top');\n"
       << "  topRow.appendChild(mk('span', '', ic));\n"
       << "  const titleTxt = firstPending.it.expectedFilename || firstPending.it.name;\n"
       << "  const nmEl = mk('span', 'ssb-item-name', titleTxt);\n"
       << "  nmEl.title = g.entries.map(e => e.it.expectedFilename || e.it.name).join(' • ');\n"
       << "  topRow.appendChild(nmEl);\n"
       << "  if (tot > 1) {\n"
       << "    const cntCls = 'ssb-cnt' + (allDone ? ' done' : (partial ? ' partial' : ''));\n"
       << "    topRow.appendChild(mk('span', cntCls, done + '/' + tot));\n"
       << "  }\n"
       << "  card.appendChild(topRow);\n"
       << "  if (tot === 1) {\n"
       << "    const e0 = g.entries[0];\n"
       << "    let sub = e0.it.instructions || String(e0.it.url || '').replace(/^https?:\\/\\/(www\\.)?/, '').slice(0, 44);\n"
       << "    if (grpDl) {\n"
       << "      const p = grpDl.totalBytes > 0 ? Math.min(100, Math.round(grpDl.bytesReceived * 100 / grpDl.totalBytes)) : 0;\n"
       << "      sub = fmtSize(grpDl.bytesReceived) + (grpDl.totalBytes > 0 ? (' / ' + fmtSize(grpDl.totalBytes) + ' (' + p + '%)') : '') + ' • ' + (grpDl.state === 'paused' ? (isRu ? 'ПАУЗА' : 'PAUSED') : fmtSpd(grpDl.speedMBs10));\n"
       << "    }\n"
       << "    card.appendChild(mk('div', 'ssb-item-sub', sub));\n"
       << "  } else {\n"
       << "    const sfWrap = mk('div', 'ssb-subfiles');\n"
       << "    g.entries.forEach(e => {\n"
       << "      const d = activeByIdx[e.idx];\n"
       << "      const fn = e.it.expectedFilename || e.it.name;\n"
       << "      let line = (e.it.downloaded ? '✅ ' : (d ? '⬇ ' : '○ ')) + fn;\n"
       << "      if (d) {\n"
       << "        const p = d.totalBytes > 0 ? Math.min(100, Math.round(d.bytesReceived * 100 / d.totalBytes)) : 0;\n"
       << "        line += ' (' + p + '% • ' + fmtSpd(d.speedMBs10) + ')';\n"
       << "      }\n"
       << "      const sfEl = mk('div', 'ssb-sf' + (e.it.downloaded ? ' ok' : (d ? ' dl' : '')), line);\n"
       << "      sfEl.title = fn;\n"
       << "      sfWrap.appendChild(sfEl);\n"
       << "    });\n"
       << "    card.appendChild(sfWrap);\n"
       << "  }\n"
       << "  listDiv.appendChild(card);\n"
       << "});\n"
       << "sbFrag.appendChild(listDiv);\n"
       << "\n"
       << "const dlsRev = (CFG.downloads || []).slice().reverse();\n"
       << "const hDls = mk('div', 'ssb-sec-head');\n"
       << "hDls.appendChild(mk('span', '', isRu ? '⬇ Загрузки' : '⬇ Downloads'));\n"
       << "hDls.appendChild(mk('span', '', dlsRev.filter(d => d.state === 'active').length + ' ' + (isRu ? 'акт.' : 'active')));\n"
       << "sbFrag.appendChild(hDls);\n"
       << "const dlsDiv = mk('div', 'ssb-dls');\n"
       << "if (!dlsRev.length) {\n"
       << "  const empty = mk('div', '', isRu ? 'Нажмите на подсвеченную кнопку скачивания — прогресс и скорость появятся здесь.' : 'Click a highlighted download button — progress & speed will appear here.');\n"
       << "  empty.style.cssText = 'padding:10px;color:#64748b;font-size:11px;text-align:center;';\n"
       << "  dlsDiv.appendChild(empty);\n"
       << "} else {\n"
       << "  dlsRev.slice(0, 12).forEach(d => {\n"
       << "    const pct = d.state === 'completed' ? 100 : (d.totalBytes > 0 ? Math.min(100, Math.round(d.bytesReceived * 100 / d.totalBytes)) : 0);\n"
       << "    const stTxt = d.state === 'completed' ? (isRu ? '✅ Готово' : '✅ Done')\n"
       << "      : (d.state === 'cancelled' ? (isRu ? '✕ Отменено' : '✕ Cancelled')\n"
       << "      : (d.state === 'paused' ? (isRu ? '⏸ Пауза' : '⏸ Paused')\n"
       << "      : (d.state === 'interrupted' ? (isRu ? '⚠ Прервано' : '⚠ Interrupted')\n"
       << "      : (fmtSpd(d.speedMBs10) + ' • ' + pct + '%'))));\n"
       << "    const dc = mk('div', 'ssb-dl-card ' + d.state);\n"
       << "    const r1 = mk('div', 'ssb-dl-row');\n"
       << "    const fnEl = mk('span', 'ssb-dl-fn', d.fileName); fnEl.title = d.fileName;\n"
       << "    r1.appendChild(fnEl);\n"
       << "    r1.appendChild(mk('span', 'ssb-dl-meta', stTxt));\n"
       << "    dc.appendChild(r1);\n"
       << "    const bar = mk('div', 'ssb-dl-bar');\n"
       << "    const fill = mk('div', 'ssb-dl-bar-fill'); fill.style.width = pct + '%';\n"
       << "    bar.appendChild(fill); dc.appendChild(bar);\n"
       << "    const r2 = mk('div', 'ssb-dl-row');\n"
       << "    r2.appendChild(mk('span', 'ssb-dl-meta muted', fmtSize(d.bytesReceived) + (d.totalBytes > 0 ? (' / ' + fmtSize(d.totalBytes)) : '')));\n"
       << "    if (d.state === 'active' || d.state === 'paused') {\n"
       << "      const acts = mk('div', 'ssb-dl-acts');\n"
       << "      const bP = mk('button', '', d.state === 'paused' ? (isRu ? '▶ Продолжить' : '▶ Resume') : (isRu ? '⏸ Пауза' : '⏸ Pause'));\n"
       << "      bP.onclick = () => post((d.state === 'paused' ? 'stratum:dlresume:' : 'stratum:dlpause:') + d.id);\n"
       << "      const bC = mk('button', 'danger', isRu ? '✕ Отменить' : '✕ Cancel');\n"
       << "      bC.onclick = () => post('stratum:dlcancel:' + d.id);\n"
       << "      acts.appendChild(bP); acts.appendChild(bC); r2.appendChild(acts);\n"
       << "    }\n"
       << "    dc.appendChild(r2);\n"
       << "    dlsDiv.appendChild(dc);\n"
       << "  });\n"
       << "}\n"
       << "sbFrag.appendChild(dlsDiv);\n"
       << "sb.replaceChildren(sbFrag);\n"
       << "\n"
       << "// Auto-center active card on page load / group change; preserve scroll position on live MB/s updates!\n"
       << "if (window.__STRATUM_LAST_CENTERED_GRP !== curGroup.key) {\n"
       << "  window.__STRATUM_LAST_CENTERED_GRP = curGroup.key;\n"
       << "  if (activeCardEl) {\n"
       << "    try { activeCardEl.scrollIntoView({ block: 'center', behavior: 'instant' }); } catch(_) { activeCardEl.scrollIntoView({ block: 'center' }); }\n"
       << "  }\n"
       << "} else {\n"
       << "  listDiv.scrollTop = prevListScroll;\n"
       << "}\n"
       << "dlsDiv.scrollTop = prevDlScroll;\n"
       << "\n"
       << "// 6. Smart Ranked Click-Target Highlighter (ignores Get Support & foreign translations unless explicitly requested!)\n"
       << "function runHighlight() {\n"
       << "  document.querySelectorAll('[data-stratum-hl]').forEach(el => el.removeAttribute('data-stratum-hl'));\n"
       << "  document.querySelectorAll('.__stratum_tag').forEach(el => el.remove());\n"
       << "  const IGNORE_RE = /\\b(get\\s+support|support\\s+topic|report(\\s+file)?|comment|review|follow|sign\\s*in|log\\s*in|register|changelog|share|quote|reply|cancel|close)\\b/i;\n"
       << "  const PENALTY_WORDS = ['spanish','espanol','french','francais','german','deutsch','russian','chinese','japanese','korean','polish','italian','portuguese','brazilian','turkish','czech','translation','traduccion','traduction','ubersetzung','traduzione','patch','hotfix','addon','optional','lite','lowres','1k','2k','4k'];\n"
       << "  const isVisible = el => {\n"
       << "    if (!el || el.closest('#__stratum_dl_hud') || el.closest('#__stratum_dl_sidebar')) return false;\n"
       << "    const st = window.getComputedStyle(el);\n"
       << "    if (!st || st.display === 'none' || st.visibility === 'hidden' || st.opacity === '0') return false;\n"
       << "    const r = el.getBoundingClientRect();\n"
       << "    return r.width > 4 && r.height > 4;\n"
       << "  };\n"
       << "  const markEl = (el, label) => {\n"
       << "    if (!isVisible(el)) return false;\n"
       << "    el.setAttribute('data-stratum-hl', '1');\n"
       << "    const tag = mk('span', '__stratum_tag', label);\n"
       << "    if (el.tagName === 'INPUT') {\n"
       << "      if (el.parentElement) el.parentElement.insertBefore(tag, el.nextSibling);\n"
       << "    } else if (!el.querySelector('.__stratum_tag')) {\n"
       << "      el.appendChild(tag);\n"
       << "    }\n"
       << "    return true;\n"
       << "  };\n"
       << "  const scoreCandidate = (candText, candHref, wantRaw) => {\n"
       << "    const fullNorm = norm(wantRaw);\n"
       << "    const stemRaw  = String(wantRaw || '').replace(/\\.(7z|zip|rar|fomod|tar\\.gz)$/i, '');\n"
       << "    const stemNorm = norm(stemRaw);\n"
       << "    if (stemNorm.length < 3) return -9999;\n"
       << "    const lowText  = String(candText || '').toLowerCase();\n"
       << "    const lowHref  = String(candHref || '').toLowerCase();\n"
       << "    const txtNorm  = norm(candText + ' ' + candHref);\n"
       << "    if (!txtNorm) return -9999;\n"
       << "    let score = 0;\n"
       << "    if (fullNorm.length >= 4 && txtNorm.includes(fullNorm)) score += 130;\n"
       << "    else if (txtNorm.includes(stemNorm)) score += 90 + Math.min(30, stemNorm.length);\n"
       << "    else {\n"
       << "      const toks = stemRaw.toLowerCase().split(/[^a-z0-9]+/).filter(t => t.length >= 2);\n"
       << "      if (!toks.length) return -9999;\n"
       << "      let hit = 0;\n"
       << "      toks.forEach(t => { if (lowText.includes(t) || lowHref.includes(t)) hit++; });\n"
       << "      const ratio = hit / toks.length;\n"
       << "      if (ratio < 0.65) return -9999;\n"
       << "      score += Math.round(ratio * 75);\n"
       << "    }\n"
       << "    const wantLow = String(wantRaw || '').toLowerCase();\n"
       << "    PENALTY_WORDS.forEach(pw => {\n"
       << "      const re = new RegExp('(^|[^a-z0-9])' + pw + '([^a-z0-9]|$)', 'i');\n"
       << "      if (re.test(lowText) && !re.test(wantLow)) score -= 65;\n"
       << "    });\n"
       << "    return score;\n"
       << "  };\n"
       << "  let firstMatch = null;\n"
       << "  const clickLabel = isRu ? '👇 ТЫКНИ СЮДА (STRATUM)' : '👇 CLICK HERE (STRATUM)';\n"
       << "  const rows = Array.from(document.querySelectorAll('li.ipsDataItem, .ipsDialog tr, .ipsDataList li, [class*=\"attachment\"], [class*=\"file\"]'));\n"
       << "  const links = Array.from(document.querySelectorAll('a[href], button, input[type=\"submit\"]'));\n"
       << "  wantNames.forEach(w => {\n"
       << "    let bestEl = null, bestSc = 44;\n"
       << "    rows.forEach(row => {\n"
       << "      if (!isVisible(row)) return;\n"
       << "      const btn = row.querySelector('a[href*=\"confirm\"], a[href*=\"download\"], a.ipsButton, button');\n"
       << "      const target = btn || row;\n"
       << "      if (btn && IGNORE_RE.test(btn.textContent || '')) return;\n"
       << "      const sc = scoreCandidate(row.textContent || '', btn ? (btn.getAttribute('href') || '') : '', w);\n"
       << "      if (sc > bestSc) { bestSc = sc; bestEl = target; }\n"
       << "    });\n"
       << "    if (!bestEl) {\n"
       << "      links.forEach(el => {\n"
       << "        if (!isVisible(el)) return;\n"
       << "        const t = (el.textContent || '') + ' ' + (el.value || '') + ' ' + (el.getAttribute('title') || '');\n"
       << "        if (IGNORE_RE.test(t)) return;\n"
       << "        const sc = scoreCandidate(t, el.getAttribute('href') || '', w);\n"
       << "        if (sc > bestSc) { bestSc = sc; bestEl = el; }\n"
       << "      });\n"
       << "    }\n"
       << "    if (bestEl && markEl(bestEl, clickLabel) && !firstMatch) firstMatch = bestEl;\n"
       << "  });\n"
       << "  if (!firstMatch) {\n"
       << "    const ctaSel = '#downloadButton, #uc-download-link, form#download-form input[type=\"submit\"], form#download-form button, input[type=\"submit\"][id*=\"download\"], a[href*=\"do=download\"], a[href*=\"confirm=\"], a[data-action=\"download\"], .ipsButton_primary[href*=\"download\"]';\n"
       << "    document.querySelectorAll(ctaSel).forEach(el => {\n"
       << "      const t = (el.textContent || '') + ' ' + (el.value || '');\n"
       << "      if (IGNORE_RE.test(t)) return;\n"
       << "      if (markEl(el, clickLabel) && !firstMatch) firstMatch = el;\n"
       << "    });\n"
       << "  }\n"
       << "  if (firstMatch && !window.__STRATUM_SCROLLED_URL_MAP?.[location.href]) {\n"
       << "    window.__STRATUM_SCROLLED_URL_MAP = window.__STRATUM_SCROLLED_URL_MAP || {};\n"
       << "    window.__STRATUM_SCROLLED_URL_MAP[location.href] = true;\n"
       << "    try { firstMatch.scrollIntoView({ behavior: 'smooth', block: 'center' }); } catch(e){}\n"
       << "  }\n"
       << "}\n"
       << "const hlKey = location.href + '|' + wantNames.join(',');\n"
       << "if (window.__STRATUM_LAST_HL_KEY !== hlKey) {\n"
       << "  window.__STRATUM_LAST_HL_KEY = hlKey;\n"
       << "  runHighlight();\n"
       << "}\n"
       << "if (!window.__STRATUM_DL_OBS) {\n"
       << "  let tm = null;\n"
       << "  window.__STRATUM_DL_OBS = new MutationObserver((muts) => {\n"
       << "    const externalMut = muts.some(m => !(m.target && m.target.closest && (m.target.closest('#__stratum_dl_hud') || m.target.closest('#__stratum_dl_sidebar'))));\n"
       << "    if (!externalMut) return;\n"
       << "    if (tm) clearTimeout(tm);\n"
       << "    tm = setTimeout(runHighlight, 280);\n"
       << "  });\n"
       << "  window.__STRATUM_DL_OBS.observe(document.documentElement, { childList: true, subtree: true });\n"
       << "}\n"
       << "})();";

    return stratum::pack::Utf8ToWide(js.str());
}

void InitDownloadBrowserHost(HINSTANCE hInst, HWND mainHwnd, const std::wstring& workspaceRoot, HMODULE hWebViewLoader) {
    g_hInst     = hInst;
    g_mainHwnd  = mainHwnd;
    g_wsRoot    = workspaceRoot;
    g_hWvLoader = hWebViewLoader;
}

bool RequestOpenDownloadBrowser(const BrowserSessionRequest& req) {
    if (req.items.empty()) return false;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_req = req;
        // Scan existing files in destDir so already-downloaded items show ✅ immediately!
        if (!req.destDir.empty()) {
            std::vector<std::string> present;
            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileW((req.destDir + L"\\*").c_str(), &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    if (fd.cFileName[0] == L'.' || (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                    present.push_back(NormAlnumLow(stratum::pack::WideToUtf8(fd.cFileName)));
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
            for (auto& it : g_req.items) {
                if (it.downloaded) continue;
                std::string k1 = NormAlnumLow(!it.expectedFilename.empty() ? it.expectedFilename : it.name);
                std::string k2 = NormAlnumLow(it.name);
                for (const auto& p : present) {
                    if ((!k1.empty() && (p == k1 || (k1.size() >= 6 && p.find(k1) != std::string::npos) || (p.size() >= 6 && k1.find(p) != std::string::npos))) ||
                        (!k2.empty() && (p == k2 || (k2.size() >= 6 && p.find(k2) != std::string::npos) || (p.size() >= 6 && k2.find(p) != std::string::npos)))) {
                        it.downloaded = true;
                        break;
                    }
                }
            }
        }

        // Group items contiguously by normalized URL so multi-file pages stay together (pending groups first)
        int reqStart = std::clamp(req.startIndex, 0, static_cast<int>(g_req.items.size()) - 1);
        std::string targetStartUrl = NormalizeGroupUrlA(g_req.items[static_cast<size_t>(reqStart)].url);
        std::string targetStartFn  = g_req.items[static_cast<size_t>(reqStart)].expectedFilename;
        bool explicitStart = (req.startIndex > 0);

        struct UrlGrp {
            std::string key;
            std::vector<BrowserTargetItem> items;
            bool hasPending = false;
        };
        std::vector<UrlGrp> groups;
        std::unordered_map<std::string, size_t> grpMap;
        for (const auto& it : g_req.items) {
            std::string k = NormalizeGroupUrlA(it.url);
            auto found = grpMap.find(k);
            if (found == grpMap.end()) {
                grpMap[k] = groups.size();
                UrlGrp ug;
                ug.key = k;
                ug.hasPending = !it.downloaded;
                ug.items.push_back(it);
                groups.push_back(std::move(ug));
            } else {
                auto& ug = groups[found->second];
                if (!it.downloaded) ug.hasPending = true;
                ug.items.push_back(it);
            }
        }
        std::stable_sort(groups.begin(), groups.end(), [](const UrlGrp& a, const UrlGrp& b) {
            return a.hasPending && !b.hasPending;
        });
        g_req.items.clear();
        for (auto& ug : groups) {
            std::stable_sort(ug.items.begin(), ug.items.end(), [](const BrowserTargetItem& a, const BrowserTargetItem& b) {
                return !a.downloaded && b.downloaded;
            });
            for (auto& it : ug.items) g_req.items.push_back(std::move(it));
        }

        int idx = 0;
        if (explicitStart) {
            for (size_t i = 0; i < g_req.items.size(); ++i) {
                if (NormalizeGroupUrlA(g_req.items[i].url) == targetStartUrl && g_req.items[i].expectedFilename == targetStartFn) {
                    idx = static_cast<int>(i);
                    break;
                }
            }
        }
        g_status.open                = true;
        g_status.sidebarOpen         = true;
        g_status.profileId           = req.profileId;
        g_status.destDirUtf8         = stratum::pack::WideToUtf8(req.destDir);
        g_status.currentIndex        = idx;
        g_status.totalItems          = static_cast<int>(g_req.items.size());
        g_status.currentItemName     = g_req.items[static_cast<size_t>(idx)].name;
        g_status.currentExpectedFile = !g_req.items[static_cast<size_t>(idx)].expectedFilename.empty()
                                           ? g_req.items[static_cast<size_t>(idx)].expectedFilename
                                           : g_req.items[static_cast<size_t>(idx)].name;
        g_status.currentInstructions = g_req.items[static_cast<size_t>(idx)].instructions;
        g_status.currentUrl          = g_req.items[static_cast<size_t>(idx)].url;
        g_status.lastError.clear();
        g_status.notice.clear();
        RecomputeSummaryLocked();
    }
    if (g_mainHwnd) {
        PostMessageW(g_mainHwnd, WM_APP_BROWSER_OPEN, 0, 0);
        return true;
    }
    return true;
}

void RequestNavigateDownloadBrowser(int index) {
    if (g_mainHwnd) {
        PostMessageW(g_mainHwnd, WM_APP_BROWSER_NAV, static_cast<WPARAM>(index), 0);
    } else {
        std::lock_guard<std::mutex> lk(g_mu);
        if (!g_req.items.empty()) {
            int idx = std::clamp(index, 0, static_cast<int>(g_req.items.size()) - 1);
            g_status.currentIndex        = idx;
            g_status.currentItemName     = g_req.items[static_cast<size_t>(idx)].name;
            g_status.currentExpectedFile = !g_req.items[static_cast<size_t>(idx)].expectedFilename.empty()
                                               ? g_req.items[static_cast<size_t>(idx)].expectedFilename
                                               : g_req.items[static_cast<size_t>(idx)].name;
            g_status.currentInstructions = g_req.items[static_cast<size_t>(idx)].instructions;
            g_status.currentUrl          = g_req.items[static_cast<size_t>(idx)].url;
        }
    }
}

void RequestCloseDownloadBrowser() {
    if (g_mainHwnd) {
        PostMessageW(g_mainHwnd, WM_APP_BROWSER_CLOSE, 0, 0);
    } else {
        std::lock_guard<std::mutex> lk(g_mu);
        g_status.open = false;
    }
}

bool RequestBrowserDownloadAction(uint32_t downloadId, const std::string& action) {
    int code = 0;
    if (action == "cancel") code = 1;
    else if (action == "pause") code = 2;
    else if (action == "resume") code = 3;
    else return false;

    if (g_mainHwnd) {
        PostMessageW(g_mainHwnd, WM_APP_BROWSER_DL_CMD, static_cast<WPARAM>(downloadId), static_cast<LPARAM>(code));
        return true;
    }
    // Headless --server-only fallback
    std::lock_guard<std::mutex> lk(g_mu);
    for (auto& d : g_status.downloads) {
        if (d.id == downloadId) {
            if (code == 1)      { d.state = "cancelled"; d.speedMBs = 0.0; }
            else if (code == 2) { d.state = "paused";    d.speedMBs = 0.0; }
            else if (code == 3) { d.state = "active"; }
            RecomputeSummaryLocked();
            return true;
        }
    }
    return false;
}

BrowserLiveStatus GetDownloadBrowserStatus() {
    std::lock_guard<std::mutex> lk(g_mu);
    return g_status;
}

void HandleBrowserOpenOnUiThread() {
    EnsureBrowserWindowCreatedOnUiThread();
    int idx = 0;
    { std::lock_guard<std::mutex> lk(g_mu); idx = g_status.currentIndex; }
    NavigateToIndexOnUiThread(idx);
}

void HandleBrowserNavOnUiThread(int index) {
    if (!g_browserHwnd) EnsureBrowserWindowCreatedOnUiThread();
    NavigateToIndexOnUiThread(index);
}

void HandleBrowserCloseOnUiThread() {
    if (g_browserHwnd) ShowWindow(g_browserHwnd, SW_HIDE);
    std::lock_guard<std::mutex> lk(g_mu);
    g_status.open = false;
}

void HandleBrowserHudUpdateOnUiThread() {
    InjectHudScriptOnUiThread();
}

void HandleBrowserDlActionOnUiThread(uint32_t downloadId, int actionCode) {
    auto it = g_activeOps.find(downloadId);
    if (it != g_activeOps.end() && it->second.op) {
        if (actionCode == 1) {
            it->second.op->Cancel();
        } else if (actionCode == 2) {
            it->second.op->Pause();
        } else if (actionCode == 3) {
            it->second.op->Resume();
        }
    }
    InjectHudScriptOnUiThread();
}

void ShutdownDownloadBrowserOnUiThread() {
    ReleaseAllActiveOpsOnUiThread();
    if (g_browserHwnd) {
        DestroyWindow(g_browserHwnd);
        g_browserHwnd = nullptr;
    }
}

} // namespace stratum::ui
