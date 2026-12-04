#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace stratum::engines {

struct PatchLayerInput {
    std::string  name;
    std::wstring rootDir;
    bool         isFork = false;
};

struct ConflictPatchItem {
    std::string kind;          // "json" | "ini" | "yaml_script" | "tes4_lvli" | "tes4_lvln" | "tes4_lvsp" | "tes4_flst" | "ue_pak"
    std::string target;        // relative file path or canonical FormID (e.g. "Fallout4.esm:0x0001A2B3")
    std::vector<std::string> sources; // contributing mod or plugin names
    uint32_t rescuedEntries = 0;      // keys / lines / LVLO / LNAM entries saved from silent overwrite
    std::string detail;
};

struct ConflictPatchReport {
    bool ok = false;
    bool patchActive = false;
    std::string archetype;
    std::string patchDir;
    std::string mergedPluginName; // "StratumMergedPatch.esp" when generated
    uint32_t textConflictsAnalyzed = 0;
    uint32_t textFilesMerged = 0;
    uint32_t textKeysRescued = 0;
    uint32_t tes4PluginsScanned = 0;
    uint32_t tes4RecordsMerged = 0;
    uint32_t tes4EntriesRescued = 0;
    uint32_t uePakConflicts = 0;
    std::vector<ConflictPatchItem> items;
    std::string error;
};

struct ConflictPatchContext {
    std::wstring profileDir;
    std::wstring profilePath;
    std::wstring dataDir;
    std::wstring overwriteData;
    std::wstring appDataProfileDir;
    std::string  engineId;
    std::string  archetype;
    std::string  loadOrderFormat;
    // Active layers ordered HIGHEST-priority first (matching .stratum order!)
    std::vector<PatchLayerInput> activeLayersHighToLow;
};

// Analyze (dryRun=true) or build & materialize (dryRun=false) non-destructive _StratumConflictPatch layer!
// Never modifies any source mod folder.
ConflictPatchReport RunNativeConflictPatcher(const ConflictPatchContext& ctx, bool dryRun);

// 1-click lossless revert: removes _StratumConflictPatch folder, unmounts from .stratum, removes StratumMergedPatch.esp from plugins.txt.
bool RevertNativeConflictPatch(const ConflictPatchContext& ctx, std::string& outError);

} // namespace stratum::engines
