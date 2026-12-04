#pragma once
#include <cstdint>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace stratum::engines {

struct SmartSortMove {
    std::string itemName;
    int fromIndex = 0;
    int toIndex = 0;
    std::string kind; // "master", "formid_conflict", "tier", "submodule_dep", "file_conflict"
    uint32_t sharedConflicts = 0;
    std::string reasonEn;
    std::string reasonRu;
};

struct SmartSortInputItem {
    std::string name;        // plugin filename (e.g. "MyPatch.esp") or module ID / layer name
    bool enabled = true;
    std::wstring diskPath;   // full path to .esp/.esm/.esl or mod folder
    uint32_t fileCount = 0;  // optional for universal layer sorting
};

struct SmartSortReport {
    bool ok = false;
    bool dryRun = true;
    std::string engineMode; // "creation_formid", "bannerlord_submodule", "universal_conflict"
    uint32_t totalItems = 0;
    uint32_t movedCount = 0;
    uint32_t lockedCount = 0;
    uint32_t conflictsAnalyzed = 0;
    uint32_t formIdEdgesAdded = 0;
    uint32_t cyclesBroken = 0;
    std::vector<std::string> missingMasters;
    std::vector<std::string> sortedOrder;
    std::vector<SmartSortMove> moves;
    std::string error;
};

// Persistent per-profile locked plugins/modules (profileDir\loadorder_locks.json)
std::set<std::string> LoadLockedItems(const std::wstring& profileDir);
bool SaveLockedItems(const std::wstring& profileDir, const std::set<std::string>& lockedLower);

// Creation Engine Smart Sorter: binary TES4 MAST + streaming canonical FormID conflict graph (Broad -> Narrow)
// + semantic buckets + Lock Pins + Minimal-Move topological sort (never scrambles unrelated plugins like LOOT!)
SmartSortReport SmartSortCreationPlugins(const std::string& engineId,
                                         const std::vector<SmartSortInputItem>& items,
                                         const std::set<std::string>& lockedLower,
                                         bool dryRun);

// Bannerlord SubModule.xml Smart Sorter with Lock Pins & Minimal-Move
SmartSortReport SmartSortBannerlordModules(const std::vector<SmartSortInputItem>& items,
                                           const std::set<std::string>& lockedLower,
                                           bool dryRun);

// Universal Multi-Engine Conflict Sorter (Cyberpunk / Unreal / Unity / Witcher 3 / BG3 / RimWorld):
// inspects overlapping relative paths across layers and ensures narrow patches override broader base mods
// while preserving locked layers and minimizing moves!
SmartSortReport SmartSortUniversalLayers(const std::string& engineId,
                                         const std::vector<SmartSortInputItem>& layersTopFirst,
                                         const std::unordered_map<std::string, std::vector<std::string>>& layerFilesRelLow,
                                         const std::set<std::string>& lockedLower,
                                         bool dryRun);

} // namespace stratum::engines
