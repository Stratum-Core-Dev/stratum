#pragma once
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace stratum::ui {

struct BrowserTargetItem {
    std::string name;
    std::string expectedFilename;
    std::string url;
    std::string instructions;
    bool downloaded = false;
};

struct BrowserDownloadEntry {
    uint32_t id = 0;
    std::string fileName;
    std::string url;
    std::string state; // "active" | "paused" | "completed" | "cancelled" | "interrupted"
    uint64_t bytesReceived = 0;
    uint64_t totalBytes = 0;
    double speedMBs = 0.0;
    int matchedItemIndex = -1;
};

struct BrowserSessionRequest {
    std::string profileId;
    std::string language = "ru";
    std::wstring destDir;
    std::vector<BrowserTargetItem> items;
    int startIndex = 0;
};

struct BrowserLiveStatus {
    bool open = false;
    bool sidebarOpen = true;
    std::string profileId;
    std::string destDirUtf8;
    std::string currentUrl;
    std::string currentItemName;
    std::string currentExpectedFile;
    std::string currentInstructions;
    int currentIndex = 0;
    int totalItems = 0;
    int downloadedCount = 0;
    bool downloading = false;
    std::string activeFileName;
    uint64_t bytesReceived = 0;
    uint64_t totalBytes = 0;
    double speedMBs = 0.0;
    uint32_t activeDownloadId = 0;
    uint32_t duplicateBlockedCount = 0;
    std::string notice;
    std::vector<std::string> completedFiles;
    std::vector<BrowserDownloadEntry> downloads;
    std::string lastError;
};

// Build the injected HUD + Left Queue Sidebar + Download Manager + Click-Target Highlighter script
std::wstring BuildBrowserAssistantScript(const BrowserSessionRequest& req,
                                         int activeIndex,
                                         const BrowserLiveStatus& live);

// Initialize browser module with Win32 host handles & WebView2Loader module (call on UI thread)
void InitDownloadBrowserHost(HINSTANCE hInst, HWND mainHwnd, const std::wstring& workspaceRoot, HMODULE hWebViewLoader);

// Thread-safe requests callable from StratumBackend HTTP worker threads
bool RequestOpenDownloadBrowser(const BrowserSessionRequest& req);
void RequestNavigateDownloadBrowser(int index);
void RequestCloseDownloadBrowser();
bool RequestBrowserDownloadAction(uint32_t downloadId, const std::string& action); // "cancel" | "pause" | "resume"
BrowserLiveStatus GetDownloadBrowserStatus();

// Dispatch helpers invoked on main Win32 UI thread from WM_APP_BROWSER_* messages
void HandleBrowserOpenOnUiThread();
void HandleBrowserNavOnUiThread(int index);
void HandleBrowserCloseOnUiThread();
void HandleBrowserHudUpdateOnUiThread();
void HandleBrowserDlActionOnUiThread(uint32_t downloadId, int actionCode);
void ShutdownDownloadBrowserOnUiThread();

} // namespace stratum::ui
