#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace stratum::nexus {

struct StringForwardResult {
    bool ok = false;
    std::string language;
    uint32_t baseDictionariesLoaded = 0;   // Base game ESMs + DLCs (Fallout4.esm, DLCRobot.esm, Skyrim.esm, etc.)
    uint32_t transDictionariesLoaded = 0;  // Active + quarantined translation ESP/ESM/ESL files read as string sources
    uint32_t totalKnownStrings = 0;        // Total canonical (Master, LocalFormID, SubSig, OccIdx) -> UTF-8 localized strings
    uint32_t pluginsScanned = 0;           // Active base/patch/sorter plugins inspected
    uint32_t pluginsPatched = 0;           // Plugins that received forwarded localized strings into _StratumStringForwarder
    uint32_t stringsForwarded = 0;         // Total individual FULL/DESC/NNAM/NAM1/ITXT/RNAM/SHRT strings localized
    uint32_t sorterTagsPreserved = 0;      // Item names where [Tag] / {Tag} / |Tag| FallUI/Complex Sorter prefixes were preserved
    uint64_t elapsedMs = 0;
    std::string outputDir;                 // <profileDir>\mods_translations\<lang>\_StratumStringForwarder
    std::vector<std::string> patchedPlugins;
    std::string error;
};

// Clean-room C++20 TES4 Auto String-Forwarder for Fallout 4 & Skyrim SE (all 7 non-English languages):
// 1. Reads native game localized strings from Fallout4/Skyrim ESM + DLCs (.ba2 / .bsa / loose Strings\)
//    (cached per game+lang in cache\stratum_base_strings_<engine>_<lang>.bin for instant re-runs).
// 2. Reads localized strings from ALL downloaded translation ESP/ESM/ESL files in mods_translations\<lang>\
//    — including safely extracting ONLY strings from quarantined *.stratum_disabled outdated/un-ESLified translations!
// 3. Scans all winning active plugins in plugins.txt (Complex Item Sorter ESPs, StoryWealth-*-eXoPatch.esp,
//    CollectionPatches BSDIFF40 ESPs, un-ESLified base mods, etc.) and forwards localized strings into clean
//    non-destructive copies in <profileDir>\mods_translations\<lang>\_StratumStringForwarder\, preserving
//    100% of [Tag] FallUI icon prefixes, gameplay records, BSDIFF40 fixes, and ESL/ESM flags!
// 4. Mounts _StratumStringForwarder cleanly at index #0 of [root] Data (removable via 1-click ClearProfileTranslations).
StringForwardResult RunAutoStringForwarder(const std::wstring& profileDir,
                                           const std::wstring& profilePath,
                                           const std::wstring& gameDataDir,
                                           const std::string& engineId,
                                           const std::string& langCode,
                                           const std::wstring& cacheRoot);

} // namespace stratum::nexus
