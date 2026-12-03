#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace stratum::nexus {

struct TranslationCandidate {
    // Installed source mod in current profile
    std::string sourceModFolder;
    std::string sourceModName;
    std::string sourceVersion;
    uint64_t sourceModId = 0;

    // Discovered translation mod on Nexus Mods
    std::string domainName;
    std::string language;          // "ru" | "de" | "pl" | "fr" | "es" | "zh-CN" | "ja"
    uint64_t transModId = 0;
    std::string transModName;
    std::string transVersion;
    uint64_t downloads = 0;
    uint64_t endorsements = 0;
    std::string matchType;         // "mod_id" (exact Nexus requirement) | "title_match"
    int confidence = 0;            // 0..100
    bool versionMatches = false;
    bool alreadyInstalled = false;
    std::string nexusUrl;
};

struct TranslationScanResult {
    bool ok = false;
    bool fromCache = false;
    std::string domainName;
    std::string language;
    uint32_t scannedInstalledMods = 0;
    uint32_t indexedTranslations = 0;
    uint32_t matchedCount = 0;
    uint32_t installedTransCount = 0;
    std::vector<TranslationCandidate> candidates;
    std::string error;
};

struct TranslationInstallItem {
    uint64_t transModId = 0;
    std::string transModName;
    std::string domainName;
    std::string sourceModName;
    std::string sourceVersion;
    uint64_t sourceModId = 0;
};

struct TranslationDownloadProgress {
    // IDLE | SCANNING | DOWNLOADING | EXTRACTING | MOUNTING | DONE | AUTH_REQUIRED | PREMIUM_REQUIRED | RATE_LIMITED | ERROR | CANCELLED
    std::string state = "IDLE";
    std::string language;
    std::string profileId;
    std::string currentModName;
    uint32_t currentIndex = 0;
    uint32_t totalMods = 0;
    uint32_t installedMods = 0;
    uint32_t skippedMods = 0;
    uint32_t failedMods = 0;
    uint64_t totalDownloadedBytes = 0;
    std::string message;
    std::vector<std::string> errors;
    std::vector<std::string> installedPaths;
};

// Map STRATUM language code ("ru", "de", "pl", "fr", "es", "zh-CN", "ja") -> Nexus GraphQL languageName
std::string LangCodeToNexusLanguage(const std::string& langCode);

// Scan installed mods in profile (reading .stratum_meta.json + folder names) against official Nexus v2 GraphQL
// translation index (cached locally in cache\nexus_trans_<domain>_<lang>.json for 24h to protect API quota!)
TranslationScanResult ScanProfileTranslations(const std::string& apiKey,
                                              const std::wstring& profileDir,
                                              const std::wstring& profilePath,
                                              const std::wstring& gameDataDir,
                                              const std::string& engineId,
                                              const std::string& langCode,
                                              const std::wstring& cacheRoot,
                                              bool bypassCache = false,
                                              const std::string& customApiHost = "");

// Pick the best matching fileId for a translation mod via Nexus v1 /files.json (prefers Old-Gen/version match, else Primary MAIN, else newest MAIN)
bool ResolveBestTranslationFile(const std::string& apiKey,
                                const std::string& domainName,
                                uint64_t transModId,
                                const std::string& preferredSourceVersion,
                                bool preferOldGenFo4,
                                uint64_t& outFileId,
                                std::string& outFileName,
                                std::string& outVersion,
                                std::string& outError,
                                const std::string& customApiHost = "",
                                uint32_t* outHttpStatus = nullptr);

// Safe VFS mount of downloaded translation layers (places translations ABOVE base mods in .stratum without modifying originals,
// validates TES4 MAST headers if translation ships an .esp/.esm/.esl so missing masters never crash the game!)
bool MountTranslationLayersSafe(const std::wstring& profileDir,
                                const std::wstring& profilePath,
                                const std::wstring& gameDataDir,
                                const std::vector<std::wstring>& newTransDirs,
                                bool isBethesda,
                                uint32_t& outMountedCount,
                                std::vector<std::string>& outWarnings);

// 1-click rollback: unmount & remove all translation layers for this profile (base collection stays 100% untouched!)
bool ClearProfileTranslations(const std::wstring& profileDir,
                              const std::wstring& profilePath,
                              const std::wstring& gameDataDir,
                              uint32_t& outRemovedCount);

} // namespace stratum::nexus
