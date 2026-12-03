#include "hw_monitor.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dxgi1_4.h>
#include <pdh.h>
#include <pdhmsg.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace stratum::sys {
namespace {

std::string WideToUtf8Local(const wchar_t* w) {
    if (!w || !*w) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), len - 1, nullptr, nullptr);
    return out;
}

std::string ShortenGpuName(std::string s) {
    auto stripPrefix = [&](const char* pref) {
        size_t plen = std::strlen(pref);
        if (s.size() > plen && _strnicmp(s.c_str(), pref, plen) == 0) {
            s = s.substr(plen);
        }
    };
    stripPrefix("NVIDIA GeForce ");
    stripPrefix("NVIDIA ");
    stripPrefix("AMD Radeon(TM) ");
    stripPrefix("AMD Radeon ");
    stripPrefix("Intel(R) ");
    stripPrefix("Intel ");
    // Strip trailing " Laptop GPU" or excess whitespace if long
    while (!s.empty() && s.back() == ' ') s.pop_back();
    if (s.size() > 22) s = s.substr(0, 21) + "…";
    return s;
}

uint64_t FileTimeToU64(const FILETIME& ft) {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | static_cast<uint64_t>(ft.dwLowDateTime);
}

bool ContainsAsciiICase(const std::wstring& hay, const std::wstring& needle) {
    if (needle.empty() || hay.size() < needle.size()) return false;
    auto low = [](wchar_t c) -> wchar_t {
        return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c - L'A' + L'a') : c;
    };
    for (size_t i = 0; i + needle.size() <= hay.size(); ++i) {
        bool ok = true;
        for (size_t j = 0; j < needle.size(); ++j) {
            if (low(hay[i + j]) != low(needle[j])) { ok = false; break; }
        }
        if (ok) return true;
    }
    return false;
}

struct HwSamplerState {
    std::mutex mu;
    bool initialized = false;
    std::chrono::steady_clock::time_point lastSample{};
    HardwareSnapshot cached{};

    // CPU delta state
    uint64_t prevIdle = 0;
    uint64_t prevKernel = 0;
    uint64_t prevUser = 0;
    bool hasCpuPrev = false;

    // DXGI primary GPU info
    bool hasGpu = false;
    std::string gpuName;
    std::string gpuShort;
    uint64_t vramTotalMB = 0;
    std::wstring luidTag; // e.g. "luid_0x00000000_0x00012abc"
    IDXGIAdapter3* adapter3 = nullptr;

    // PDH live counters (locale-independent via PdhAddEnglishCounterW)
    PDH_HQUERY pdhQuery = nullptr;
    PDH_HCOUNTER hVramDedicated = nullptr;
    PDH_HCOUNTER hGpu3dUtil = nullptr;
    bool pdhPrimed = false;

    void InitOnce() {
        if (initialized) return;
        initialized = true;

        cached.cpuThreads = std::thread::hardware_concurrency();

        // Prime CPU baseline
        FILETIME fi{}, fk{}, fu{};
        if (GetSystemTimes(&fi, &fk, &fu)) {
            prevIdle   = FileTimeToU64(fi);
            prevKernel = FileTimeToU64(fk);
            prevUser   = FileTimeToU64(fu);
            hasCpuPrev = true;
        }

        // 1. Discover primary discrete GPU via DXGI (true 64-bit DedicatedVideoMemory!)
        IDXGIFactory1* factory = nullptr;
        if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))) && factory) {
            IDXGIAdapter1* bestAdapter = nullptr;
            DXGI_ADAPTER_DESC1 bestDesc{};
            uint64_t bestVram = 0;

            for (UINT i = 0;; ++i) {
                IDXGIAdapter1* ad = nullptr;
                if (factory->EnumAdapters1(i, &ad) == DXGI_ERROR_NOT_FOUND) break;
                if (!ad) break;
                DXGI_ADAPTER_DESC1 desc{};
                if (SUCCEEDED(ad->GetDesc1(&desc))) {
                    bool isSw = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
                    uint64_t vram = static_cast<uint64_t>(desc.DedicatedVideoMemory);
                    if (!isSw && (bestAdapter == nullptr || vram > bestVram)) {
                        if (bestAdapter) bestAdapter->Release();
                        bestAdapter = ad;
                        bestDesc = desc;
                        bestVram = vram;
                        ad = nullptr;
                    }
                }
                if (ad) ad->Release();
            }

            if (bestAdapter) {
                hasGpu      = true;
                gpuName     = WideToUtf8Local(bestDesc.Description);
                gpuShort    = ShortenGpuName(gpuName);
                vramTotalMB = bestVram / (1024ULL * 1024ULL);
                wchar_t lb[64]{};
                std::swprintf(lb, 64, L"luid_0x%08X_0x%08X",
                              static_cast<unsigned>(bestDesc.AdapterLuid.HighPart),
                              static_cast<unsigned>(bestDesc.AdapterLuid.LowPart));
                luidTag = lb;

                bestAdapter->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void**>(&adapter3));
                bestAdapter->Release();
            }
            factory->Release();
        }

        // 2. Open English PDH query for system-wide GPU Dedicated VRAM & 3D Engine %
        if (PdhOpenQueryW(nullptr, 0, &pdhQuery) == ERROR_SUCCESS && pdhQuery) {
            PdhAddEnglishCounterW(pdhQuery, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &hVramDedicated);
            PdhAddEnglishCounterW(pdhQuery, L"\\GPU Engine(*engtype_3D)\\Utilization Percentage", 0, &hGpu3dUtil);
            if (PdhCollectQueryData(pdhQuery) == ERROR_SUCCESS) {
                pdhPrimed = true;
            }
        }
    }

    void RefreshNow() {
        InitOnce();

        HardwareSnapshot snap;
        snap.cpuThreads = cached.cpuThreads;
        snap.cpuPercent = cached.cpuPercent;

        // ---- CPU Utilization ----
        FILETIME fi{}, fk{}, fu{};
        if (GetSystemTimes(&fi, &fk, &fu)) {
            uint64_t idle   = FileTimeToU64(fi);
            uint64_t kernel = FileTimeToU64(fk);
            uint64_t user   = FileTimeToU64(fu);
            if (hasCpuPrev) {
                uint64_t dIdle   = idle   >= prevIdle   ? (idle   - prevIdle)   : 0;
                uint64_t dKernel = kernel >= prevKernel ? (kernel - prevKernel) : 0;
                uint64_t dUser   = user   >= prevUser   ? (user   - prevUser)   : 0;
                uint64_t dTotal  = dKernel + dUser;
                if (dTotal > 0) {
                    uint64_t dBusy = dTotal > dIdle ? (dTotal - dIdle) : 0;
                    int pct = static_cast<int>((dBusy * 100ULL + dTotal / 2) / dTotal);
                    snap.cpuPercent = std::clamp(pct, 0, 100);
                }
            }
            prevIdle   = idle;
            prevKernel = kernel;
            prevUser   = user;
            hasCpuPrev = true;
        }

        // ---- System RAM ----
        MEMORYSTATUSEX ms{};
        ms.dwLength = sizeof(ms);
        if (GlobalMemoryStatusEx(&ms)) {
            snap.ramTotalMB = ms.ullTotalPhys / (1024ULL * 1024ULL);
            uint64_t availMB = ms.ullAvailPhys / (1024ULL * 1024ULL);
            snap.ramUsedMB  = snap.ramTotalMB > availMB ? (snap.ramTotalMB - availMB) : 0;
            if (snap.ramTotalMB > 0) {
                snap.ramPercent = std::clamp(static_cast<int>((snap.ramUsedMB * 100ULL + snap.ramTotalMB / 2) / snap.ramTotalMB), 0, 100);
            } else {
                snap.ramPercent = static_cast<int>(ms.dwMemoryLoad);
            }
        }

        // ---- GPU Name, Total VRAM, System-Wide Used VRAM & 3D Load ----
        snap.gpuAvailable = hasGpu;
        snap.gpuName      = gpuName;
        snap.gpuShortName = gpuShort;
        snap.vramTotalMB  = vramTotalMB;
        snap.vramUsedMB   = cached.vramUsedMB;
        snap.gpuPercent   = cached.gpuPercent;

        if (pdhQuery && PdhCollectQueryData(pdhQuery) == ERROR_SUCCESS) {
            // Dedicated VRAM Usage across entire Windows system (matches Task Manager!)
            if (hVramDedicated) {
                DWORD bufSz = 0, itemCnt = 0;
                PDH_STATUS st = PdhGetFormattedCounterArrayW(hVramDedicated, PDH_FMT_LARGE, &bufSz, &itemCnt, nullptr);
                if (st == static_cast<PDH_STATUS>(PDH_MORE_DATA) && bufSz > 0 && itemCnt > 0) {
                    std::vector<uint8_t> buf(bufSz);
                    auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data());
                    if (PdhGetFormattedCounterArrayW(hVramDedicated, PDH_FMT_LARGE, &bufSz, &itemCnt, items) == ERROR_SUCCESS) {
                        uint64_t luidBytes = 0;
                        uint64_t maxBytes  = 0;
                        bool matchedLuid   = false;
                        for (DWORD i = 0; i < itemCnt; ++i) {
                            if (items[i].FmtValue.CStatus != ERROR_SUCCESS &&
                                items[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA) continue;
                            int64_t val = items[i].FmtValue.largeValue;
                            if (val < 0) continue;
                            uint64_t uval = static_cast<uint64_t>(val);
                            if (uval > maxBytes) maxBytes = uval;
                            if (!luidTag.empty() && items[i].szName &&
                                ContainsAsciiICase(items[i].szName, luidTag)) {
                                if (uval > luidBytes) luidBytes = uval;
                                matchedLuid = true;
                            }
                        }
                        uint64_t chosen = matchedLuid ? luidBytes : maxBytes;
                        if (chosen > 0) {
                            snap.vramUsedMB = chosen / (1024ULL * 1024ULL);
                        }
                    }
                }
            }

            // 3D GPU Engine Utilization (%)
            if (hGpu3dUtil && pdhPrimed) {
                DWORD bufSz = 0, itemCnt = 0;
                PDH_STATUS st = PdhGetFormattedCounterArrayW(hGpu3dUtil, PDH_FMT_DOUBLE, &bufSz, &itemCnt, nullptr);
                if (st == static_cast<PDH_STATUS>(PDH_MORE_DATA) && bufSz > 0 && itemCnt > 0) {
                    std::vector<uint8_t> buf(bufSz);
                    auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data());
                    if (PdhGetFormattedCounterArrayW(hGpu3dUtil, PDH_FMT_DOUBLE, &bufSz, &itemCnt, items) == ERROR_SUCCESS) {
                        double luidSum = 0.0;
                        double allSum  = 0.0;
                        bool matchedLuid = false;
                        for (DWORD i = 0; i < itemCnt; ++i) {
                            if (items[i].FmtValue.CStatus != ERROR_SUCCESS &&
                                items[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA) continue;
                            double v = items[i].FmtValue.doubleValue;
                            if (v <= 0.0 || v > 100.0) continue;
                            allSum += v;
                            if (!luidTag.empty() && items[i].szName &&
                                ContainsAsciiICase(items[i].szName, luidTag)) {
                                luidSum += v;
                                matchedLuid = true;
                            }
                        }
                        double chosen = matchedLuid ? luidSum : allSum;
                        snap.gpuPercent = std::clamp(static_cast<int>(chosen + 0.5), 0, 100);
                    }
                }
            }
            pdhPrimed = true;
        }

        // Fallback to DXGI QueryVideoMemoryInfo if PDH returned 0
        if (snap.vramUsedMB == 0 && adapter3) {
            DXGI_QUERY_VIDEO_MEMORY_INFO vmi{};
            if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &vmi))) {
                snap.vramUsedMB = static_cast<uint64_t>(vmi.CurrentUsage) / (1024ULL * 1024ULL);
                if (snap.vramTotalMB == 0 && vmi.Budget > 0) {
                    snap.vramTotalMB = static_cast<uint64_t>(vmi.Budget) / (1024ULL * 1024ULL);
                }
            }
        }

        if (snap.vramTotalMB > 0) {
            snap.vramPercent = std::clamp(
                static_cast<int>((snap.vramUsedMB * 100ULL + snap.vramTotalMB / 2) / snap.vramTotalMB),
                0, 100);
        }

        cached = snap;
        lastSample = std::chrono::steady_clock::now();
    }
};

HwSamplerState& GetState() {
    static HwSamplerState s;
    return s;
}

} // namespace

HardwareSnapshot SampleHardwareLive() {
    auto& st = GetState();
    std::lock_guard<std::mutex> lk(st.mu);
    auto now = std::chrono::steady_clock::now();
    if (!st.initialized ||
        std::chrono::duration_cast<std::chrono::milliseconds>(now - st.lastSample).count() >= 800) {
        st.RefreshNow();
    }
    return st.cached;
}

} // namespace stratum::sys
