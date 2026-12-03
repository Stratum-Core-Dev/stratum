#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "storage_perf.h"
#include "../pack/pack_crypto.h"

#include <windows.h>
#include <winioctl.h>

#include <cstring>
#include <cwctype>

using namespace stratum::pack;

namespace stratum::system {

namespace {

#ifndef FSCTL_QUERY_PERSISTENT_VOLUME_STATE
#define FSCTL_QUERY_PERSISTENT_VOLUME_STATE CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 142, METHOD_BUFFERED, FILE_ANY_ACCESS)
#endif

#ifndef PERSISTENT_VOLUME_STATE_DEV_VOLUME
#define PERSISTENT_VOLUME_STATE_DEV_VOLUME 0x00002000u
#endif

struct StratumPersistentVolInfo {
    ULONG VolumeFlags;
    ULONG FlagMask;
    ULONG Version;
    ULONG Reserved;
};

struct StratumRtlOsVer {
    ULONG dwOSVersionInfoSize;
    ULONG dwMajorVersion;
    ULONG dwMinorVersion;
    ULONG dwBuildNumber;
    ULONG dwPlatformId;
    WCHAR szCSDVersion[128];
};

using FnRtlGetVersion = LONG (WINAPI*)(StratumRtlOsVer*);

void QueryExactOsVersion(uint32_t& maj, uint32_t& min, uint32_t& bld) {
    maj = 10; min = 0; bld = 0;
    HMODULE hNt = GetModuleHandleW(L"ntdll.dll");
    if (!hNt) return;
    auto fn = reinterpret_cast<FnRtlGetVersion>(GetProcAddress(hNt, "RtlGetVersion"));
    if (!fn) return;
    StratumRtlOsVer vi{};
    vi.dwOSVersionInfoSize = sizeof(vi);
    if (fn(&vi) == 0) {
        maj = vi.dwMajorVersion;
        min = vi.dwMinorVersion;
        bld = vi.dwBuildNumber;
    }
}

bool IsEqualIgnoreCaseW(const std::wstring& a, const std::wstring& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::towlower(a[i]) != std::towlower(b[i])) return false;
    }
    return true;
}

bool CheckVolumeIsDevDriveW(const std::wstring& volRoot, std::string& outFs, std::string& outLabel, bool& outIsReFs) {
    outFs.clear();
    outLabel.clear();
    outIsReFs = false;

    wchar_t fsBuf[64]{};
    wchar_t lblBuf[128]{};
    DWORD serial = 0, maxComp = 0, fsFlags = 0;
    if (!GetVolumeInformationW(volRoot.c_str(), lblBuf, 128, &serial, &maxComp, &fsFlags, fsBuf, 64)) {
        return false;
    }
    outFs    = WideToUtf8(fsBuf);
    outLabel = WideToUtf8(lblBuf);
    outIsReFs = IsEqualIgnoreCaseW(fsBuf, L"ReFS");
    if (!outIsReFs) return false;

    // Query official Windows 11 PERSISTENT_VOLUME_STATE_DEV_VOLUME via volume root handle (works without Admin!)
    HANDLE hVol = CreateFileW(volRoot.c_str(), FILE_READ_ATTRIBUTES,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (hVol == INVALID_HANDLE_VALUE) {
        return false;
    }
    StratumPersistentVolInfo inReq{};
    inReq.Version = 1;
    StratumPersistentVolInfo outResp{};
    DWORD retBytes = 0;
    bool isDev = false;
    if (DeviceIoControl(hVol, FSCTL_QUERY_PERSISTENT_VOLUME_STATE,
                        &inReq, sizeof(inReq),
                        &outResp, sizeof(outResp),
                        &retBytes, nullptr) && retBytes >= sizeof(StratumPersistentVolInfo)) {
        isDev = (outResp.VolumeFlags & PERSISTENT_VOLUME_STATE_DEV_VOLUME) != 0;
    }
    CloseHandle(hVol);
    return isDev;
}

} // namespace

StoragePerfInfo InspectStoragePerf(const std::wstring& targetPath) {
    StoragePerfInfo info;
    QueryExactOsVersion(info.osMajor, info.osMinor, info.osBuild);
    info.supportsDevDrive = (info.osMajor > 10) || (info.osMajor == 10 && info.osBuild >= 22621);

    // Resolve volume root for targetPath
    wchar_t volRootBuf[MAX_PATH]{};
    std::wstring probe = targetPath;
    if (probe.size() >= 2 && probe[1] == L':') {
        if (!GetVolumePathNameW(probe.c_str(), volRootBuf, MAX_PATH)) {
            volRootBuf[0] = probe[0];
            volRootBuf[1] = L':';
            volRootBuf[2] = L'\\';
            volRootBuf[3] = L'\0';
        }
    }
    std::wstring volRoot = volRootBuf;
    if (!volRoot.empty()) {
        info.targetRoot = WideToUtf8(volRoot);
        info.isDevDrive = CheckVolumeIsDevDriveW(volRoot, info.fileSystem, info.volumeLabel, info.isReFs);
        ULARGE_INTEGER avail{}, tot{}, freeB{};
        if (GetDiskFreeSpaceExW(volRoot.c_str(), &avail, &tot, &freeB)) {
            info.freeBytes  = avail.QuadPart;
            info.totalBytes = tot.QuadPart;
        }
    }

    // Scan all local fixed volumes to discover any existing Windows 11 Dev Drives
    if (info.supportsDevDrive) {
        DWORD mask = GetLogicalDrives();
        for (int i = 0; i < 26; ++i) {
            if ((mask & (1u << i)) == 0) continue;
            wchar_t root[4] = { static_cast<wchar_t>(L'A' + i), L':', L'\\', L'\0' };
            if (GetDriveTypeW(root) != DRIVE_FIXED) continue;
            std::string fs, lbl;
            bool isRefs = false;
            if (CheckVolumeIsDevDriveW(root, fs, lbl, isRefs)) {
                DevDriveCandidate cand;
                cand.rootPath = WideToUtf8(root);
                cand.label    = lbl;
                ULARGE_INTEGER avail{}, tot{}, freeB{};
                if (GetDiskFreeSpaceExW(root, &avail, &tot, &freeB)) {
                    cand.freeBytes  = avail.QuadPart;
                    cand.totalBytes = tot.QuadPart;
                }
                info.availableDevDrives.push_back(std::move(cand));
            }
        }
    }

    info.ok = true;
    return info;
}

} // namespace stratum::system
