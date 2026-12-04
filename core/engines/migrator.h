#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace stratum::engines {

struct Mo2ProfileSummary {
    std::string name;
    uint32_t enabledMods = 0;
    uint32_t disabledMods = 0;
    bool hasPluginsTxt = false;
    bool hasLoadOrderTxt = false;
    bool hasInis = false;
    bool isSelected = false;
    uint32_t rootBuilderMods = 0;
    uint32_t uniqueModCount = 0;
    std::vector<std::string> uniqueMods; // Top notable enabled mods that differ from other profiles
};

struct Mo2InstanceInfo {
    bool valid = false;
    std::string mo2Dir;
    std::string packTitle;
    std::string gameName;
    std::string engineId;
    std::string gameDir;
    std::string gameDirSource; // "local_bundle", "mo2_ini", "global_install"
    std::string modsDir;
    std::string profilesDir;
    std::string overwriteDir;
    std::string selectedProfile;
    std::vector<Mo2ProfileSummary> profiles;
    std::string error;
};

struct MigrationResult {
    bool ok = false;
    std::string profileId;
    std::string displayName;
    std::string profilePath;
    std::string engineId;
    uint32_t enabledMods = 0;
    uint32_t disabledMods = 0;
    uint32_t rootBuilderLayers = 0;
    bool copiedPlugins = false;
    bool copiedLoadOrder = false;
    uint32_t copiedIniCount = 0;
    uint32_t copiedOverwriteFiles = 0;
    std::string error;
};

// Inspect a Mod Organizer 2 instance directory (strictly read-only!)
Mo2InstanceInfo InspectMo2Instance(const std::wstring& mo2Dir, const std::wstring& workspaceRoot);

// Auto-discover any Global MO2 instances under %LOCALAPPDATA%\ModOrganizer\*
std::vector<Mo2InstanceInfo> DiscoverGlobalMo2Instances(const std::wstring& workspaceRoot);

// Import a specific MO2 profile into an isolated STRATUM profile (zero-copy layer mounting, reverses modlist.txt priority cleanly!)
MigrationResult ImportMo2Profile(const std::wstring& mo2Dir,
                                 const std::string& mo2ProfileName,
                                 const std::wstring& workspaceRoot,
                                 const std::string& targetSlug,
                                 bool copyOverwrite = true,
                                 const std::string& displayNameOverride = "");

// Import a Vortex staging folder into an isolated STRATUM profile (zero-copy read-only layer mounting!)
MigrationResult ImportVortexStaging(const std::wstring& stagingDir,
                                    const std::string& engineId,
                                    const std::wstring& gameDirOverride,
                                    const std::wstring& workspaceRoot,
                                    const std::string& targetSlug);

// Copy live runtime config files from sibling Runtime\*\State\Documents (portable USVFS layouts) into dstDocs (read-only on source).
uint32_t SyncRuntimeStateDocsConfigs(const std::wstring& mo2BaseDir,
                                     const std::wstring& dstDocs,
                                     bool overwriteExisting = true);

// Inspect a .stratum profile's layer= paths and, if they reside under a portable Storage\<Name>\mods\ tree,
// sync any sibling Runtime\*\State\Documents live configs into dstDocs.
uint32_t SyncSiblingRuntimeDocsFromStratum(const std::string& stratumContent,
                                           const std::wstring& dstDocs,
                                           bool overwriteExisting = true);

} // namespace stratum::engines
