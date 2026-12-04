#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace stratum::pack {

struct StratumListCompileOptions {
    std::string packName;
    std::string version = "1.0.0";
    std::string author  = "Community";
    std::string description;
    std::string engineId;
    std::string gameName;
    std::string archetype;
    std::string loadOrderFormat;
    std::wstring profilePath;      // .stratum file
    std::wstring profileDir;       // profile folder (profile\Documents, AppData, mods_patches, loadorder_locks.json)
    std::wstring downloadsCacheDir;
    std::wstring outFilePath;      // target *.stratumlist path
    std::vector<std::string> requiredTools;
    bool includeInlinePatches = true;
};

struct StratumListCompileResult {
    bool ok = false;
    std::string error;
    std::string outPath;
    std::string manifestSha256;
    uint32_t modsExported = 0;
    uint32_t filesHashed = 0;
    uint32_t archivesMatched = 0;
    uint32_t inlineFilesEmbedded = 0;
    uint32_t lockedPluginsCount = 0;
    uint64_t outputBytes = 0;
};

struct StratumListInspectResult {
    bool ok = false;
    std::string error;
    bool integrityOk = false;
    std::string name;
    std::string version;
    std::string author;
    std::string description;
    std::string engineId;
    std::string gameName;
    std::string archetype;
    std::string manifestSha256;
    uint32_t totalMods = 0;
    uint32_t matchedInCache = 0;
    uint32_t inlinePatches = 0;
    uint32_t missingDownloads = 0;
    std::vector<std::string> requiredTools;
    std::vector<std::string> missingArchiveNames;
};

struct StratumListInstallResult {
    bool ok = false;
    bool upgraded = false;
    std::string error;
    std::string profileSlug;
    std::string profilePath;
    uint32_t modsInstalled = 0;
    uint32_t archivesExtracted = 0;
    uint32_t inlineFilesRestored = 0;
    uint32_t preservedForkLayers = 0;
    uint32_t locksRestored = 0;
    uint32_t missingArchives = 0;
};

StratumListCompileResult CompileStratumList(const StratumListCompileOptions& opt);

StratumListInspectResult InspectStratumList(const std::wstring& listPath,
                                            const std::wstring& downloadsCacheDir);

StratumListInstallResult InstallOrUpgradeStratumList(const std::wstring& listPath,
                                                     const std::wstring& workspaceRoot,
                                                     const std::wstring& profilesRoot,
                                                     const std::string& targetSlug,
                                                     const std::wstring& gameDir,
                                                     const std::wstring& downloadsCacheDir);

} // namespace stratum::pack
