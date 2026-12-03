#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace stratum::nexus {

struct WabbajackArchiveInfo {
    std::string hashBase64;   // Base64-encoded xxHash64 (primary key for ArchiveHashPath[0])
    std::string name;         // Archive filename on disk
    uint64_t sizeBytes = 0;
    std::string sourceType;   // "nexus" | "http" | "wabbajack_cdn" | "game_file" | "manual"
    // Nexus fields
    std::string nexusDomain;
    uint64_t nexusModId = 0;
    uint64_t nexusFileId = 0;
    std::string modName;
    std::string version;
    // HTTP / CDN / Manual fields
    std::string url;
    std::string prompt;
    // GameFileSource fields
    std::string gameFileRel;
    std::string gameVersion;
    // Local cache resolution
    bool foundLocally = false;
    std::wstring localPath;
};

struct WabbajackDirectiveSummary {
    uint32_t total = 0;
    uint32_t fromArchive = 0;
    uint32_t patchedFromArchive = 0;
    uint32_t inlineFile = 0;
    uint32_t remappedInlineFile = 0;
    uint32_t other = 0;
};

struct WabbajackManualItem {
    std::string name;         // Display name (prompt or modName or fileName)
    std::string fileName;     // Expected archive filename on disk
    std::string url;          // Browser URL (LoversLab, Google Drive, Mega, MediaFire, Wabbajack CDN, etc.)
    std::string prompt;       // Author prompt / download instructions
    std::string sourceType;   // "manual" | "wabbajack_cdn"
    uint64_t sizeBytes = 0;
    bool downloaded = false;
};

struct WabbajackModlistInfo {
    bool ok = false;
    std::wstring filePath;
    std::wstring downloadsDestDir;    // Effective local folder where manual/Nexus archives are saved & reused
    std::string name;
    std::string author;
    std::string version;
    std::string description;
    std::string website;
    std::string readme;
    std::string wabbajackVersion;
    std::string wabbajackGame;        // Raw GameType string, e.g. "SkyrimSpecialEdition"
    std::string engineId;             // STRATUM engineId, e.g. "skyrimse", "fallout4", "cyberpunk2077", "bannerlord"
    std::string expectedGameVersion;  // Extracted from GameFileSource archives!
    uint64_t totalDownloadBytes = 0;
    uint32_t nexusArchiveCount = 0;
    uint32_t httpArchiveCount = 0;
    uint32_t cdnArchiveCount = 0;
    uint32_t gameFileCount = 0;
    uint32_t manualArchiveCount = 0;
    WabbajackDirectiveSummary directives;
    std::vector<WabbajackArchiveInfo> archives;
    std::vector<WabbajackManualItem> manualItems;
    std::string error;
};

struct WabbajackInstallProgress {
    // IDLE | EXTRACTING_PKG | DOWNLOADING | MATERIALIZING | MOUNTING | DONE | AUTH_REQUIRED | PREMIUM_REQUIRED | RATE_LIMITED | MANUAL_REQUIRED | ERROR | CANCELLED
    std::string state = "IDLE";
    std::string modlistName;
    std::string engineId;
    std::string profileId;
    std::string downloadsDestDir;     // UTF-8 path for embedded DownloadBrowser interception!
    std::string currentItem;
    uint32_t currentIndex = 0;
    uint32_t totalItems = 0;
    uint32_t archivesDownloaded = 0;
    uint32_t archivesReused = 0;
    uint32_t archivesFailed = 0;
    uint32_t directivesApplied = 0;
    uint32_t directivesPatched = 0;
    uint32_t directivesFailed = 0;
    uint32_t layersMounted = 0;
    uint64_t totalDownloadedBytes = 0;
    std::string message;
    std::vector<std::string> manualMissing;
    std::vector<WabbajackManualItem> manualItems;
    std::vector<std::string> errors;
};

// Map Wabbajack GameType string (e.g. "SkyrimSpecialEdition", "MountAndBlade2Bannerlord") -> STRATUM engineId
std::string WabbajackGameToEngineId(const std::string& wjGame);

// Pure C++20 Clean-Room Octodiff ("OCTODELTA" v1) binary patch applier (streams multi-GB files cleanly!)
bool ApplyOctodiffPatchFile(const std::wstring& basisFilePath,
                            const std::wstring& deltaFilePath,
                            const std::wstring& outputFilePath,
                            std::string& outError);

// Fast inspection of any .wabbajack archive (extracts only `modlist` JSON, parses all Archives + Directives summary!)
bool InspectWabbajackFile(const std::wstring& wabbajackPath,
                          const std::wstring& workspaceRoot,
                          const std::wstring& optionalDownloadsDir,
                          WabbajackModlistInfo& outInfo);

// Full native .wabbajack installer: downloads archives (Nexus/HTTP/WabbajackCDN/GameFile), executes
// FromArchive + PatchedFromArchive (Octodiff) + InlineFile + RemappedInlineFile directly into isolated STRATUM VFS layers!
bool InstallWabbajackModlist(const std::wstring& wabbajackPath,
                             const std::wstring& workspaceRoot,
                             const std::wstring& gameDirOverride,
                             const std::wstring& optionalDownloadsDir,
                             const std::string& apiKey,
                             const std::atomic<bool>& cancelFlag,
                             std::function<void(const WabbajackInstallProgress&)> onProgress,
                             WabbajackInstallProgress& outFinal,
                             const std::string& customApiHost = "");

} // namespace stratum::nexus
