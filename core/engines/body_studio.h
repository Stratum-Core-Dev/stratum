#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace stratum::engines {

struct BodySlidePreset {
    std::string name;
    std::string baseSet;
    std::string family;     // "CBBE", "3BA / 3BBB", "BHUNP / UNP", "BodyTalk", "Fusion Girl", "Other"
    std::string modName;
    std::string xmlPath;
    std::vector<std::string> groups;
    bool isZeroed = false;
    int bust = 50;          // 0..100 human visual indicator
    int waist = 50;         // 0..100 human visual indicator
    int hips = 50;          // 0..100 human visual indicator
};

struct BodySlideOutfit {
    std::string name;
    std::string modName;
    std::string outputPath;
    std::string outputFile;
    std::vector<std::string> groups;
    bool isBody = false;
};

struct BodySlideGroup {
    std::string name;
    int memberCount = 0;
};

struct BodyStudioInspectResult {
    bool ok = false;
    bool supported = false;
    int targetGameCode = -1;
    std::string targetGameTag;
    std::string engineId;
    std::string error;

    bool bodySlideFound = false;
    std::string bodySlideExe;
    std::string bodySlideDir;

    bool bodyGenDetected = false;
    std::string bodyGenModName;
    std::string recommendedPreset;

    std::string outputDir;
    bool outputLayerMounted = false;
    int outputNifCount = 0;
    int outputTriCount = 0;
    uint64_t outputTotalBytes = 0;
    std::string lastPreset;
    std::string lastBuiltAt;
    int lastOutfitsRequested = 0;

    int sourceLayerCount = 0;
    std::vector<BodySlidePreset> presets;
    std::vector<BodySlideOutfit> outfits;
    std::vector<BodySlideGroup> groups;
};

struct BodyStudioBuildRequest {
    std::wstring workspaceRoot;
    std::wstring profilePath;
    std::wstring profileDir;
    std::wstring dataDir;
    std::string engineId;
    std::vector<std::wstring> activeLayers; // highest priority first

    std::string bodySlideExe;     // optional override; auto-resolved if empty
    std::string presetName;
    std::string presetXmlPath;    // optional; used for exact "<xml>?<preset>" when available
    std::string mode;             // "outfits" (default) or "group"
    std::vector<std::string> outfits;
    std::string groupName;
    bool buildMorphs = true;
    bool cleanOutput = true;
    bool directExeNoVfs = false;  // for lightweight E2E mock testing without launching VFS injection
};

struct BodyStudioBuildProgress {
    int batchIndex = 0;
    int batchTotal = 0;
    int outfitsDone = 0;
    int outfitsTotal = 0;
    int nifCount = 0;
    int triCount = 0;
    std::string phase;
    std::string currentLabel;
};

struct BodyStudioBuildResult {
    bool ok = false;
    bool cancelled = false;
    std::string error;
    std::string outputDir;
    int batchesRun = 0;
    int batchesFailed = 0;
    int nifCount = 0;
    int triCount = 0;
    uint64_t totalBytes = 0;
    uint64_t elapsedMs = 0;
    std::string lastLogTail;
};

// Maps STRATUM engineId to BodySlide <TargetGame> integer (-1 if unsupported) and XML tag name.
int BodySlideTargetGameCode(const std::string& engineId, std::string* outGameTag = nullptr);

// Canonical isolated output layer path: <profileDir>\mods_generated\BodySlide_Output
std::wstring GetBodyStudioOutputDir(const std::wstring& profileDir);

// Inspects active VFS layers for BodySlide.exe, SliderPresets, SliderGroups, SliderSets, BodyGen, and existing output.
BodyStudioInspectResult InspectBodyStudio(const std::wstring& workspaceRoot,
                                          const std::wstring& profileDir,
                                          const std::wstring& dataDir,
                                          const std::string& engineId,
                                          const std::vector<std::wstring>& activeLayers,
                                          const std::string& boundBodySlideExe = "",
                                          bool outputLayerMounted = false);

// Prepares virtualized Config.xml overlay + temporary .stratum session file that merges all active layers' Tools\BodySlide
// onto the BodySlide executable directory without touching any original mod or game files.
bool PrepareBodySlideVfsSession(const std::wstring& profilePath,
                                const std::wstring& profileDir,
                                const std::wstring& dataDir,
                                const std::string& engineId,
                                const std::vector<std::wstring>& activeLayers,
                                const std::wstring& bodySlideExePath,
                                const std::wstring& outputDir,
                                std::wstring& outSessionStratumPath,
                                std::wstring& outSessionOwDir,
                                std::string& outError);

// Executes headless BodySlide batch build inside StratumVFS (with cancellation and live progress callbacks).
BodyStudioBuildResult RunBodyStudioBuild(const BodyStudioBuildRequest& req,
                                         const std::wstring& runnerExePath,
                                         const std::wstring& vfsDllPath,
                                         std::atomic<bool>& cancelFlag,
                                         std::function<void(const BodyStudioBuildProgress&)> onProgress);

// Deletes mods_generated\BodySlide_Output and session scratch files cleanly.
bool ClearBodyStudioOutputFiles(const std::wstring& profileDir, std::string& outError);

} // namespace stratum::engines
