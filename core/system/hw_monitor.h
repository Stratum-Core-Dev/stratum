#pragma once
#include <cstdint>
#include <string>

namespace stratum::sys {

struct HardwareSnapshot {
    int cpuPercent = 0;
    uint32_t cpuThreads = 0;

    uint64_t ramUsedMB = 0;
    uint64_t ramTotalMB = 0;
    int ramPercent = 0;

    bool gpuAvailable = false;
    std::string gpuName;      // Full DXGI adapter name (e.g. "NVIDIA GeForce RTX 4070")
    std::string gpuShortName; // Compact UI label (e.g. "RTX 4070")
    uint64_t vramUsedMB = 0;  // System-wide dedicated VRAM used (MB)
    uint64_t vramTotalMB = 0; // Total dedicated VRAM (MB)
    int vramPercent = 0;      // 0..100
    int gpuPercent = 0;       // 0..100 (3D engine utilization)
};

// Thread-safe, throttled (~800ms cache) native Win32/DXGI/PDH hardware sampler.
// Zero external DLLs — uses standard Windows kernel32, dxgi.dll, and pdh.dll.
HardwareSnapshot SampleHardwareLive();

} // namespace stratum::sys
