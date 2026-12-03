#pragma once
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>
#include "download_browser.h"

namespace stratum::ui {

struct WindowActions {
    std::function<void()> onMinimize;
    std::function<void()> onToggleMaximize;
    std::function<void()> onClose;
    std::function<void()> onStartDrag;
    std::function<bool(const BrowserSessionRequest&)> onOpenDownloadBrowser;
    std::function<void(int)> onNavigateDownloadBrowser;
    std::function<void()> onCloseDownloadBrowser;
    std::function<BrowserLiveStatus()> onGetDownloadBrowserStatus;
};

class StratumBackend {
public:
    StratumBackend(std::wstring workspaceRoot, WindowActions actions);
    ~StratumBackend();

    bool Start();
    void Stop();

    uint16_t Port() const { return port_; }
    const std::string& AuthToken() const { return token_; }
    std::wstring BaseUrl() const;

private:
    void AcceptLoop();
    void HandleClient(uintptr_t clientSock);

    std::wstring workspaceRoot_;
    WindowActions actions_;
    uint16_t port_ = 0;
    std::string token_;
    uintptr_t listenSock_ = ~uintptr_t(0);
    std::atomic<bool> running_{false};
    std::thread acceptThread_;
};

} // namespace stratum::ui
