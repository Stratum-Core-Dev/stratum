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

// Locked helper: match a filename to an item index in g_req.items
int MatchItemIndexLocked(const std::string& fileName) {
    std::string fnKey = NormAlnumLow(fileName);
    if (fnKey.size() < 3) return -1;
    for (size_t i = 0; i < g_req.items.size(); ++i) {
        const auto& it = g_req.items[i];
        std::string k1 = NormAlnumLow(!it.expectedFilename.empty() ? it.expectedFilename : it.name);
        std::string k2 = NormAlnumLow(it.name);
        if ((!k1.empty() && (fnKey.find(k1) != std::string::npos || (fnKey.size() >= 6 && k1.find(fnKey) != std::string::npos))) ||
            (!k2.empty() && (fnKey.find(k2) != std::string::npos || (fnKey.size() >= 6 && k2.find(fnKey) != std::string::npos)))) {
            return static_cast<int>(i);
        }
    }
    return -1;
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
                    g_req.items[static_cast<size_t>(g_status.currentIndex)].downloaded = true;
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

// ---- Keep target="_blank" download links trapped inside our interceptor window ----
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
            sender->Navigate(uri);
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
                        std::string curUrl = g_req.items[static_cast<size_t>(std::clamp(g_status.currentIndex, 0, n - 1))].url;
                        nextIdx = (g_status.currentIndex + 1) % n;
                        for (int step = 1; step <= n; ++step) {
                            int cand = (g_status.currentIndex + step) % n;
                            if (!g_req.items[static_cast<size_t>(cand)].downloaded && g_req.items[static_cast<size_t>(cand)].url != curUrl) {
                                nextIdx = cand;
                                break;
                            }
                        }
                    }
                }
                NavigateToIndexOnUiThread(nextIdx);
            } else if (cmd == L"stratum:prev") {
                int prevIdx = 0;
                {
                    std::lock_guard<std::mutex> lk(g_mu);
                    int n = static_cast<int>(g_req.items.size());
                    prevIdx = (n > 0) ? ((g_status.currentIndex - 1 + n) % n) : 0;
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
       << "const cur = (CFG.items && CFG.items[CFG.currentIndex]) || { name: '', expectedFilename: '', url: '', instructions: '', downloaded: false };\n"
       << "const norm = s => String(s || '').toLowerCase().replace(/[^a-z0-9]/g, '');\n"
       << "const esc = s => String(s || '').replace(/[&<>\"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','\"':'&quot;',\"'\":'&#39;'}[c]));\n"
       << "const fmtSize = b => (b >= 1073741824 ? (b/1073741824).toFixed(2)+' GB' : (b >= 1048576 ? (b/1048576).toFixed(1)+' MB' : Math.round(b/1024)+' KB'));\n"
       << "const fmtSpd = s10 => (Number(s10 || 0) / 10).toFixed(1) + ' MB/s';\n"
       << "const post = m => { try { window.chrome && window.chrome.webview && window.chrome.webview.postMessage(m); } catch(e){} };\n"
       << "\n"
       << "// 1. Inject styles once\n"
       << "if (!document.getElementById('__stratum_hl_css')) {\n"
       << "  const st = document.createElement('style');\n"
       << "  st.id = '__stratum_hl_css';\n"
       << "  st.textContent = `\n"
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
       << "    #__stratum_dl_hud {\n"
       << "      position: fixed; top: 0; left: 0; right: 0; height: 56px; z-index: 2147483647;\n"
       << "      background: rgba(9,13,21,0.97); backdrop-filter: blur(12px);\n"
       << "      border-bottom: 1.5px solid rgba(246,196,83,0.58);\n"
       << "      color: #edf1f8; font: 500 12.5px/1.3 'Segoe UI',system-ui,sans-serif;\n"
       << "      padding: 0 12px; display: flex; align-items: center; gap: 9px;\n"
       << "      box-shadow: 0 6px 24px rgba(0,0,0,0.68); box-sizing: border-box;\n"
       << "    }\n"
       << "    #__stratum_dl_hud * { box-sizing: border-box; }\n"
       << "    #__stratum_dl_hud .sh-badge {\n"
       << "      padding: 3px 8px; border-radius: 6px; font-weight: 800; font-size: 11px; letter-spacing: .06em;\n"
       << "      background: linear-gradient(135deg,#f6c453,#c9942c); color: #10141e; white-space: nowrap;\n"
       << "    }\n"
       << "    #__stratum_dl_hud .sh-file {\n"
       << "      font-family: Consolas,monospace; font-weight: 700; color: #ffd97d;\n"
       << "      background: rgba(246,196,83,0.14); border: 1px solid rgba(246,196,83,0.35);\n"
       << "      padding: 3px 8px; border-radius: 6px; max-width: 260px; overflow: hidden; text-overflow: ellipsis; white-space: nowrap;\n"
       << "    }\n"
       << "    #__stratum_dl_hud .sh-live {\n"
       << "      flex: 1 1 200px; display: flex; align-items: center; gap: 8px; min-width: 0;\n"
       << "    }\n"
       << "    #__stratum_dl_hud .sh-pill {\n"
       << "      font-size: 11.5px; font-weight: 700; padding: 4px 10px; border-radius: 999px; white-space: nowrap;\n"
       << "      background: rgba(56,189,248,0.16); border: 1px solid rgba(56,189,248,0.45); color: #7dd3fc;\n"
       << "      overflow: hidden; text-overflow: ellipsis;\n"
       << "    }\n"
       << "    #__stratum_dl_hud .sh-pill.ok { background: rgba(34,197,94,0.18); border-color: rgba(34,197,94,0.55); color: #86efac; }\n"
       << "    #__stratum_dl_hud .sh-pill.warn { background: rgba(245,158,11,0.22); border-color: rgba(245,158,11,0.65); color: #fde68a; }\n"
       << "    #__stratum_dl_hud .sh-bar { width: 110px; height: 7px; border-radius: 99px; background: rgba(255,255,255,0.12); overflow: hidden; flex-shrink: 0; }\n"
       << "    #__stratum_dl_hud .sh-bar-fill { height: 100%; background: linear-gradient(90deg,#38bdf8,#f6c453); transition: width .2s; }\n"
       << "    #__stratum_dl_hud .sh-btns { display: flex; gap: 5px; margin-left: auto; align-items: center; flex-shrink: 0; }\n"
       << "    #__stratum_dl_hud button, #__stratum_dl_sidebar button {\n"
       << "      background: #1b2436; color: #eef3fb; border: 1px solid rgba(255,255,255,0.18);\n"
       << "      border-radius: 7px; padding: 5px 9px; font: 600 11.5px 'Segoe UI',sans-serif; cursor: pointer;\n"
       << "    }\n"
       << "    #__stratum_dl_hud button:hover, #__stratum_dl_sidebar button:hover { background: #29354d; border-color: #f6c453; }\n"
       << "    #__stratum_dl_hud button.primary { background: linear-gradient(135deg,#f6c453,#d99a26); color: #10141e; border-color: #ffe38f; font-weight: 800; }\n"
       << "    #__stratum_dl_hud button.danger, #__stratum_dl_sidebar button.danger { background: rgba(239,68,68,0.2); border-color: rgba(248,113,113,0.55); color: #fecaca; }\n"
       << "    #__stratum_dl_hud button.danger:hover, #__stratum_dl_sidebar button.danger:hover { background: rgba(239,68,68,0.42); }\n"
       << "\n"
       << "    /* Left Clickable Mod Queue + Live Download Manager Sidebar */\n"
       << "    #__stratum_dl_sidebar {\n"
       << "      position: fixed; top: 56px; left: 0; bottom: 0; width: 304px; z-index: 2147483646;\n"
       << "      background: rgba(10,14,22,0.97); backdrop-filter: blur(14px);\n"
       << "      border-right: 1.5px solid rgba(246,196,83,0.34);\n"
       << "      color: #e6eef8; font: 500 12px/1.35 'Segoe UI',system-ui,sans-serif;\n"
       << "      display: flex; flex-direction: column; box-shadow: 6px 0 28px rgba(0,0,0,0.62);\n"
       << "      box-sizing: border-box;\n"
       << "    }\n"
       << "    #__stratum_dl_sidebar.collapsed { display: none !important; }\n"
       << "    #__stratum_dl_sidebar * { box-sizing: border-box; }\n"
       << "    .ssb-sec-head {\n"
       << "      padding: 9px 12px; font-size: 11px; font-weight: 800; letter-spacing: .07em; text-transform: uppercase;\n"
       << "      color: #f6c453; background: rgba(255,255,255,0.03); border-bottom: 1px solid rgba(255,255,255,0.08);\n"
       << "      display: flex; justify-content: space-between; align-items: center;\n"
       << "    }\n"
       << "    .ssb-list { flex: 1 1 55%; overflow-y: auto; padding: 6px; display: flex; flex-direction: column; gap: 5px; }\n"
       << "    .ssb-item {\n"
       << "      text-align: left; width: 100%; padding: 7px 9px !important; border-radius: 8px !important;\n"
       << "      background: rgba(20,28,43,0.78) !important; border: 1px solid rgba(148,163,184,0.18) !important;\n"
       << "      display: flex; flex-direction: column; gap: 3px; transition: all .15s;\n"
       << "    }\n"
       << "    .ssb-item.active { border-color: #f6c453 !important; background: rgba(246,196,83,0.14) !important; }\n"
       << "    .ssb-item.done { border-color: rgba(52,211,153,0.45) !important; background: rgba(16,44,34,0.55) !important; }\n"
       << "    .ssb-item.dl { border-color: rgba(56,189,248,0.55) !important; background: rgba(14,38,58,0.72) !important; }\n"
       << "    .ssb-item-top { display: flex; align-items: center; gap: 6px; font-weight: 700; color: #f1f5f9; }\n"
       << "    .ssb-item-name { flex: 1; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; font-family: Consolas,monospace; font-size: 11.5px; }\n"
       << "    .ssb-item-sub { font-size: 10.5px; color: #94a3b8; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }\n"
       << "    .ssb-dls { flex: 0 1 42%; max-height: 270px; overflow-y: auto; padding: 6px; border-top: 1.5px solid rgba(56,189,248,0.28); display: flex; flex-direction: column; gap: 6px; }\n"
       << "    .ssb-dl-card {\n"
       << "      padding: 7px 9px; border-radius: 8px; background: rgba(16,24,38,0.92);\n"
       << "      border: 1px solid rgba(56,189,248,0.30); display: flex; flex-direction: column; gap: 5px;\n"
       << "    }\n"
       << "    .ssb-dl-card.completed { border-color: rgba(52,211,153,0.45); }\n"
       << "    .ssb-dl-card.cancelled, .ssb-dl-card.interrupted { border-color: rgba(248,113,113,0.35); opacity: 0.72; }\n"
       << "    .ssb-dl-row { display: flex; align-items: center; justify-content: space-between; gap: 6px; }\n"
       << "    .ssb-dl-fn { font-family: Consolas,monospace; font-size: 11px; font-weight: 700; color: #e2e8f0; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; flex: 1; }\n"
       << "    .ssb-dl-meta { font-size: 10.5px; color: #7dd3fc; font-family: Consolas,monospace; }\n"
       << "    .ssb-dl-bar { width: 100%; height: 6px; border-radius: 99px; background: rgba(255,255,255,0.10); overflow: hidden; }\n"
       << "    .ssb-dl-bar-fill { height: 100%; background: linear-gradient(90deg,#38bdf8,#34d399); transition: width .2s; }\n"
       << "    .ssb-dl-acts { display: flex; gap: 5px; }\n"
       << "    .ssb-dl-acts button { padding: 3px 7px !important; font-size: 10.5px !important; }\n"
       << "  `;\n"
       << "  (document.head || document.documentElement).appendChild(st);\n"
       << "}\n"
       << "\n"
       << "// 2. Ensure top HUD & left Sidebar containers exist\n"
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
       << "  document.body.style.paddingLeft = CFG.sidebarOpen ? '308px' : '0px';\n"
       << "}\n"
       << "\n"
       << "// 3. Render Top HUD (with live active progress, speed MB/s, quick Pause/Cancel, anti-duplicate notice)\n"
       << "const sameUrlMissing = (CFG.items || []).filter(x => x.url === cur.url && !x.downloaded);\n"
       << "const wantNames = sameUrlMissing.length > 0 ? sameUrlMissing.map(x => x.expectedFilename || x.name) : [cur.expectedFilename || cur.name];\n"
       << "const activeDl = (CFG.downloads || []).slice().reverse().find(d => d.state === 'active' || d.state === 'paused');\n"
       << "let liveHtml = '';\n"
       << "if (CFG.notice && CFG.notice.startsWith('duplicate:')) {\n"
       << "  const dupFn = CFG.notice.slice(10);\n"
       << "  liveHtml = `<span class=\"sh-pill warn\">⚠ ${isRu ? 'Дубликат отменён (уже качается)' : 'Duplicate blocked'}: ${esc(dupFn)}</span>`;\n"
       << "} else if (activeDl) {\n"
       << "  const pct = activeDl.totalBytes > 0 ? Math.min(100, Math.round(activeDl.bytesReceived * 100 / activeDl.totalBytes)) : 0;\n"
       << "  const szTxt = activeDl.totalBytes > 0 ? (fmtSize(activeDl.bytesReceived) + ' / ' + fmtSize(activeDl.totalBytes) + ' (' + pct + '%)') : fmtSize(activeDl.bytesReceived);\n"
       << "  const spTxt = activeDl.state === 'paused' ? (isRu ? 'ПАУЗА' : 'PAUSED') : fmtSpd(activeDl.speedMBs10);\n"
       << "  liveHtml = `\n"
       << "    <span class=\"sh-pill\">⬇ ${esc(activeDl.fileName)} • ${szTxt} • ${spTxt}</span>\n"
       << "    <div class=\"sh-bar\"><div class=\"sh-bar-fill\" style=\"width:${Math.max(pct, 4)}%\"></div></div>\n"
       << "    <button id=\"__sh_hud_pr\" title=\"Pause/Resume\">${activeDl.state === 'paused' ? '▶' : '⏸'}</button>\n"
       << "    <button id=\"__sh_hud_can\" class=\"danger\" title=\"${isRu ? 'Отменить загрузку' : 'Cancel download'}\">✕</button>\n"
       << "  `;\n"
       << "} else if (CFG.notice && CFG.notice.startsWith('completed:')) {\n"
       << "  liveHtml = `<span class=\"sh-pill ok\">✅ ${isRu ? 'Сохранено в manual_mods' : 'Saved to manual_mods'}: ${esc(CFG.notice.slice(10))}</span>`;\n"
       << "} else if (CFG.notice && CFG.notice.startsWith('cancelled:')) {\n"
       << "  liveHtml = `<span class=\"sh-pill warn\">✕ ${isRu ? 'Загрузка отменена' : 'Cancelled'}: ${esc(CFG.notice.slice(10))}</span>`;\n"
       << "} else {\n"
       << "  const tip = cur.instructions ? cur.instructions : (isRu ? 'Сохраняется авто в manual_mods\\\\ • Выберите мод слева или жмите «Следующий ▶»' : 'Auto-saves to manual_mods\\\\ • Click any mod on the left or Next ▶');\n"
       << "  liveHtml = `<span class=\"sh-pill\" title=\"${esc(tip)}\">🎯 ${esc(tip)}</span>`;\n"
       << "}\n"
       << "hud.innerHTML = `\n"
       << "  <button id=\"__sh_sb\" title=\"${isRu ? 'Список модов и загрузки' : 'Mod queue & downloads'}\">📋 ${CFG.downloadedCount}/${Math.max(1, CFG.totalItems)}</button>\n"
       << "  <span class=\"sh-badge\">STRATUM</span>\n"
       << "  <span class=\"sh-file\" title=\"${esc(wantNames.join(' • '))}\">${esc(wantNames.slice(0,2).join(' • '))}${wantNames.length > 2 ? ' +' + (wantNames.length - 2) : ''}</span>\n"
       << "  <div class=\"sh-live\">${liveHtml}</div>\n"
       << "  <div class=\"sh-btns\">\n"
       << "    <button id=\"__sh_back\" title=\"Back\">←</button>\n"
       << "    <button id=\"__sh_prev\">◀</button>\n"
       << "    <button id=\"__sh_next\" class=\"primary\">${isRu ? 'Следующий ▶' : 'Next ▶'}</button>\n"
       << "    <button id=\"__sh_dir\" title=\"manual_mods\">📂</button>\n"
       << "    <button id=\"__sh_close\" title=\"Close\">✕</button>\n"
       << "  </div>`;\n"
       << "hud.querySelector('#__sh_sb').onclick    = () => post('stratum:togglesidebar');\n"
       << "hud.querySelector('#__sh_back').onclick  = () => post('stratum:back');\n"
       << "hud.querySelector('#__sh_prev').onclick  = () => post('stratum:prev');\n"
       << "hud.querySelector('#__sh_next').onclick  = () => post('stratum:next');\n"
       << "hud.querySelector('#__sh_dir').onclick   = () => post('stratum:openfolder');\n"
       << "hud.querySelector('#__sh_close').onclick = () => post('stratum:close');\n"
       << "if (activeDl) {\n"
       << "  const bPr = hud.querySelector('#__sh_hud_pr');\n"
       << "  if (bPr) bPr.onclick = () => post((activeDl.state === 'paused' ? 'stratum:dlresume:' : 'stratum:dlpause:') + activeDl.id);\n"
       << "  const bCn = hud.querySelector('#__sh_hud_can');\n"
       << "  if (bCn) bCn.onclick = () => post('stratum:dlcancel:' + activeDl.id);\n"
       << "}\n"
       << "\n"
       << "// 4. Render Left Sidebar (preserving scroll position during live speed ticks!)\n"
       << "const prevListScroll = (sb.querySelector('.ssb-list') || {}).scrollTop || 0;\n"
       << "const prevDlScroll   = (sb.querySelector('.ssb-dls') || {}).scrollTop || 0;\n"
       << "const activeByIdx = {};\n"
       << "(CFG.downloads || []).forEach(d => { if ((d.state === 'active' || d.state === 'paused') && d.matchedItemIndex >= 0) activeByIdx[d.matchedItemIndex] = d; });\n"
       << "let itemsHtml = '';\n"
       << "(CFG.items || []).forEach((it, idx) => {\n"
       << "  const dl = activeByIdx[idx];\n"
       << "  const cls = 'ssb-item' + (idx === CFG.currentIndex ? ' active' : '') + (it.downloaded ? ' done' : (dl ? ' dl' : ''));\n"
       << "  const ic = it.downloaded ? '✅' : (dl ? '⬇' : (idx === CFG.currentIndex ? '🎯' : '○'));\n"
       << "  let sub = it.instructions || it.url.replace(/^https?:\\/\\/(www\\.)?/, '').slice(0, 44);\n"
       << "  if (dl) {\n"
       << "    const p = dl.totalBytes > 0 ? Math.min(100, Math.round(dl.bytesReceived * 100 / dl.totalBytes)) : 0;\n"
       << "    sub = `${fmtSize(dl.bytesReceived)}${dl.totalBytes > 0 ? ' / ' + fmtSize(dl.totalBytes) + ' (' + p + '%)' : ''} • ${dl.state === 'paused' ? (isRu ? 'ПАУЗА' : 'PAUSED') : fmtSpd(dl.speedMBs10)}`;\n"
       << "  }\n"
       << "  itemsHtml += `<button class=\"${cls}\" data-goto=\"${idx}\"><div class=\"ssb-item-top\"><span>${ic}</span><span class=\"ssb-item-name\" title=\"${esc(it.expectedFilename || it.name)}\">${esc(it.expectedFilename || it.name)}</span></div><div class=\"ssb-item-sub\">${esc(sub)}</div></button>`;\n"
       << "});\n"
       << "const dlsRev = (CFG.downloads || []).slice().reverse();\n"
       << "let dlsHtml = '';\n"
       << "if (!dlsRev.length) {\n"
       << "  dlsHtml = `<div style=\"padding:10px;color:#64748b;font-size:11px;text-align:center\">${isRu ? 'Нажмите на подсвеченную кнопку скачивания — прогресс и скорость появятся здесь.' : 'Click a highlighted download button — progress & speed will appear here.'}</div>`;\n"
       << "} else {\n"
       << "  dlsRev.slice(0, 12).forEach(d => {\n"
       << "    const pct = d.state === 'completed' ? 100 : (d.totalBytes > 0 ? Math.min(100, Math.round(d.bytesReceived * 100 / d.totalBytes)) : 0);\n"
       << "    const stTxt = d.state === 'completed' ? (isRu ? '✅ Готово' : '✅ Done')\n"
       << "      : (d.state === 'cancelled' ? (isRu ? '✕ Отменено' : '✕ Cancelled')\n"
       << "      : (d.state === 'paused' ? (isRu ? '⏸ Пауза' : '⏸ Paused')\n"
       << "      : (d.state === 'interrupted' ? (isRu ? '⚠ Прервано' : '⚠ Interrupted')\n"
       << "      : `${fmtSpd(d.speedMBs10)} • ${pct}%`)));\n"
       << "    const acts = (d.state === 'active' || d.state === 'paused')\n"
       << "      ? `<div class=\"ssb-dl-acts\"><button data-dl-pr=\"${d.id}\" data-dl-st=\"${d.state}\">${d.state === 'paused' ? (isRu ? '▶ Продолжить' : '▶ Resume') : (isRu ? '⏸ Пауза' : '⏸ Pause')}</button><button class=\"danger\" data-dl-can=\"${d.id}\">${isRu ? '✕ Отменить' : '✕ Cancel'}</button></div>`\n"
       << "      : '';\n"
       << "    dlsHtml += `<div class=\"ssb-dl-card ${d.state}\"><div class=\"ssb-dl-row\"><span class=\"ssb-dl-fn\" title=\"${esc(d.fileName)}\">${esc(d.fileName)}</span><span class=\"ssb-dl-meta\">${stTxt}</span></div><div class=\"ssb-dl-bar\"><div class=\"ssb-dl-bar-fill\" style=\"width:${pct}%\"></div></div><div class=\"ssb-dl-row\"><span class=\"ssb-dl-meta\" style=\"color:#94a3b8\">${fmtSize(d.bytesReceived)}${d.totalBytes > 0 ? ' / ' + fmtSize(d.totalBytes) : ''}</span>${acts}</div></div>`;\n"
       << "  });\n"
       << "}\n"
       << "sb.innerHTML = `\n"
       << "  <div class=\"ssb-sec-head\"><span>${isRu ? '📋 Нужные файлы' : '📋 Required Mods'}</span><span>${CFG.downloadedCount} / ${CFG.totalItems}</span></div>\n"
       << "  <div class=\"ssb-list\">${itemsHtml}</div>\n"
       << "  <div class=\"ssb-sec-head\"><span>${isRu ? '⬇ Загрузки' : '⬇ Downloads'}</span><span>${dlsRev.filter(d => d.state === 'active').length} ${isRu ? 'акт.' : 'active'}</span></div>\n"
       << "  <div class=\"ssb-dls\">${dlsHtml}</div>`;\n"
       << "const listEl = sb.querySelector('.ssb-list'); if (listEl) listEl.scrollTop = prevListScroll;\n"
       << "const dlsEl  = sb.querySelector('.ssb-dls');  if (dlsEl)  dlsEl.scrollTop  = prevDlScroll;\n"
       << "sb.querySelectorAll('[data-goto]').forEach(b => { b.onclick = () => post('stratum:goto:' + b.dataset.goto); });\n"
       << "sb.querySelectorAll('[data-dl-can]').forEach(b => { b.onclick = () => post('stratum:dlcancel:' + b.dataset.dlCan); });\n"
       << "sb.querySelectorAll('[data-dl-pr]').forEach(b => { b.onclick = () => post((b.dataset.dlSt === 'paused' ? 'stratum:dlresume:' : 'stratum:dlpause:') + b.dataset.dlPr); });\n"
       << "\n"
       << "// 5. Smart Visual Click-Target Highlighter (only re-runs when URL or target keys change, or DOM mutates)\n"
       << "function runHighlight() {\n"
       << "  document.querySelectorAll('[data-stratum-hl]').forEach(el => el.removeAttribute('data-stratum-hl'));\n"
       << "  document.querySelectorAll('.__stratum_tag').forEach(el => el.remove());\n"
       << "  const keys = wantNames.map(n => norm(n.replace(/\\.(7z|zip|rar)$/i, ''))).filter(k => k.length >= 3);\n"
       << "  const markEl = (el, label) => {\n"
       << "    if (!el || el.closest('#__stratum_dl_hud') || el.closest('#__stratum_dl_sidebar')) return false;\n"
       << "    el.setAttribute('data-stratum-hl', '1');\n"
       << "    if (!el.querySelector('.__stratum_tag')) {\n"
       << "      const tag = document.createElement('span');\n"
       << "      tag.className = '__stratum_tag';\n"
       << "      tag.textContent = label;\n"
       << "      el.appendChild(tag);\n"
       << "    }\n"
       << "    return true;\n"
       << "  };\n"
       << "  let firstMatch = null;\n"
       << "  const clickLabel = isRu ? '👇 ТЫКНИ СЮДА (STRATUM)' : '👇 CLICK HERE (STRATUM)';\n"
       << "  const rows = document.querySelectorAll('li.ipsDataItem, .ipsDialog tr, .ipsDataList li, [class*=\"attachment\"], [class*=\"file\"]');\n"
       << "  rows.forEach(row => {\n"
       << "    if (row.closest('#__stratum_dl_hud') || row.closest('#__stratum_dl_sidebar')) return;\n"
       << "    const rowNorm = norm(row.textContent);\n"
       << "    if (!rowNorm) return;\n"
       << "    if (keys.some(k => rowNorm.includes(k))) {\n"
       << "      const btn = row.querySelector('a[href*=\"confirm\"], a[href*=\"download\"], a.ipsButton, button');\n"
       << "      const target = btn || row;\n"
       << "      if (markEl(target, clickLabel) && !firstMatch) firstMatch = target;\n"
       << "    }\n"
       << "  });\n"
       << "  if (!firstMatch) {\n"
       << "    document.querySelectorAll('a[href], button').forEach(el => {\n"
       << "      if (el.closest('#__stratum_dl_hud') || el.closest('#__stratum_dl_sidebar')) return;\n"
       << "      const txtNorm = norm((el.textContent || '') + ' ' + (el.getAttribute('href') || '') + ' ' + (el.getAttribute('title') || ''));\n"
       << "      if (keys.some(k => txtNorm.includes(k))) {\n"
       << "        if (markEl(el, clickLabel) && !firstMatch) firstMatch = el;\n"
       << "      }\n"
       << "    });\n"
       << "  }\n"
       << "  if (!firstMatch) {\n"
       << "    document.querySelectorAll('#downloadButton, a[href*=\"do=download\"], a[data-action=\"download\"], .ipsButton_primary[href*=\"download\"]').forEach(el => {\n"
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
                    if ((!k1.empty() && (p.find(k1) != std::string::npos || (p.size() >= 6 && k1.find(p) != std::string::npos))) ||
                        (!k2.empty() && (p.find(k2) != std::string::npos || (p.size() >= 6 && k2.find(p) != std::string::npos)))) {
                        it.downloaded = true;
                        break;
                    }
                }
            }
        }
        int idx = std::clamp(req.startIndex, 0, static_cast<int>(g_req.items.size()) - 1);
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
