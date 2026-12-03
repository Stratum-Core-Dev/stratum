#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace stratum::system {

struct DevDriveCandidate {
    std::string rootPath;       // e.g. "E:\\"
    std::string label;
    uint64_t freeBytes = 0;
    uint64_t totalBytes = 0;
};

struct StoragePerfInfo {
    bool ok = false;
    uint32_t osMajor = 0;
    uint32_t osMinor = 0;
    uint32_t osBuild = 0;
    bool supportsDevDrive = false;     // true on Windows 11 22H2+ (build >= 22621)

    std::string targetRoot;            // e.g. "D:\\"
    std::string fileSystem;            // e.g. "NTFS", "ReFS"
    std::string volumeLabel;
    bool isReFs = false;
    bool isDevDrive = false;           // true when PERSISTENT_VOLUME_STATE_DEV_VOLUME is set on ReFS
    uint64_t freeBytes = 0;
    uint64_t totalBytes = 0;

    std::vector<DevDriveCandidate> availableDevDrives;
};

// Zero-privilege, 100% Microsoft-documented Windows 11 Dev Drive (ReFS Asynchronous Performance Mode) detector.
// Does NOT modify antivirus settings or recommend exclusions.
StoragePerfInfo InspectStoragePerf(const std::wstring& targetPath);

} // namespace stratum::system
