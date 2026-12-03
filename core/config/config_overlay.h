#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace stratum::config {

// ==================== 1. NON-DESTRUCTIVE CONFIG OVERLAY DIFF-PATCH ENGINE ====================
struct ConfigEntry {
    std::string section;
    std::string key;
    std::string baseValue;
    std::string value;
    std::string valueType; // "bool" | "number" | "string"
    std::string comment;
    bool modified = false;
};

struct ConfigPatchItem {
    std::string section;
    std::string key;
    std::string value;
    std::string baseValue;
};

struct ConfigFilePatch {
    std::string relPath; // e.g. "F4SE\\Plugins\\Buffout4.toml" or "@docs\\Fallout4Custom.ini"
    std::string format;  // "ini" | "toml" | "json"
    std::vector<ConfigPatchItem> items;
};

std::string DetectConfigFormat(const std::string& relPath);

// Parse raw .ini / .toml / .json text into structured typed key/value entries
std::vector<ConfigEntry> ParseConfigEntries(const std::string& format, const std::string& rawText);

// Merge structured diff patches on top of upstream base entries (for GUI display)
std::vector<ConfigEntry> MergeEntriesWithPatch(const std::vector<ConfigEntry>& baseEntries,
                                               const ConfigFilePatch* patch);

// Surgically apply ONLY diff keys onto raw upstream text (preserves comments, formatting & new upstream keys!)
std::string ApplyDiffPatchToText(const std::string& format,
                                 const std::string& baseRawText,
                                 const std::vector<ConfigPatchItem>& patches);

// Load / Save profile's semantic diff patches (<profileDir>\config_patches.json)
std::map<std::string, ConfigFilePatch> LoadProfileConfigPatches(const std::wstring& profileDir);
bool SaveProfileConfigPatches(const std::wstring& profileDir,
                              const std::map<std::string, ConfigFilePatch>& patches);

// ==================== 2. SHAREABLE PROFILE CODES (STRATUM-1-<TAG>-<SHORT>-<B64>) ====================
bool EncodeShareCode(const std::string& jsonPayload,
                     const std::string& gameTag,
                     std::string& outCode,
                     std::string& outShortId);

bool DecodeShareCode(const std::string& code,
                     std::string& outJsonPayload,
                     std::string& outTag,
                     std::string& outShortId,
                     std::string& outError);

// ==================== 3. FOMOD XML PARSER & SELECTION MEMORY ====================
struct FomodFileCopy {
    std::string source;
    std::string destination;
    bool isFolder = false;
};

struct FomodPluginOption {
    std::string name;
    std::string description;
    std::vector<FomodFileCopy> files;
    std::map<std::string, std::string> conditionFlags;
};

struct FomodGroup {
    std::string name;
    std::string type; // SelectExactlyOne | SelectAny | SelectAtMostOne | SelectAll
    std::vector<FomodPluginOption> plugins;
};

struct FomodStep {
    std::string name;
    std::vector<FomodGroup> groups;
};

struct FomodFlagDep {
    std::string flag;
    std::string value;
};

struct FomodConditionalPattern {
    std::string op = "And"; // "And" | "Or"
    std::vector<FomodFlagDep> flagDeps;
    std::vector<FomodFileCopy> files;
};

struct FomodConfig {
    std::string moduleName;
    std::vector<FomodFileCopy> requiredFiles;
    std::vector<FomodStep> steps;
    std::vector<FomodConditionalPattern> conditionalPatterns;
};

struct FomodCollectionChoice {
    std::string name;
    int idx = -1;
};

struct FomodCollectionGroupChoice {
    std::string name;
    std::vector<FomodCollectionChoice> choices;
};

struct FomodCollectionStepChoice {
    std::string name;
    std::vector<FomodCollectionGroupChoice> groups;
};

struct FomodMemoryRecord {
    std::string modKey;
    std::string modName;
    std::string modVersion;
    std::string savedAt;
    // Key: "StepName::GroupName" -> list of selected plugin names
    std::map<std::string, std::vector<std::string>> selections;
};

struct FomodReplayResult {
    bool ok = false;
    uint32_t copiedFiles = 0;
    uint32_t matchedChoices = 0;
    std::vector<std::string> appliedOptions;
    std::vector<std::string> newOptions;     // Present in new FOMOD XML, unseen in memory
    std::vector<std::string> missingOptions; // Remembered in memory, removed in new FOMOD XML
    std::string error;
};

// Parse fomod\ModuleConfig.xml (supports UTF-8 & UTF-16 LE BOM cleanly!)
bool ParseFomodModuleConfigXml(const std::wstring& xmlPath, FomodConfig& outCfg);

// Load / Save remembered FOMOD selections (<profileDir>\fomod_memory.json)
std::vector<FomodMemoryRecord> LoadFomodMemory(const std::wstring& profileDir);
bool SaveFomodMemory(const std::wstring& profileDir, const std::vector<FomodMemoryRecord>& records);

// Replay saved FOMOD recipe onto a new mod archive folder into targetDir!
FomodReplayResult ReplayFomodSelection(const FomodConfig& cfg,
                                       const FomodMemoryRecord& mem,
                                       const std::wstring& sourceRoot,
                                       const std::wstring& targetDir);

// Replay official Nexus collection.json choices (with name + idx fallback + conditionalFileInstalls!)
FomodReplayResult ReplayFomodCollectionChoices(const FomodConfig& cfg,
                                               const std::vector<FomodCollectionStepChoice>& stepChoices,
                                               const std::wstring& sourceRoot,
                                               const std::wstring& targetDir);

} // namespace stratum::config
