#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace stratum::config {

struct TweakTargetContext {
    std::wstring workspaceRoot;
    std::wstring profileDir;
    std::wstring docsProfileDir;
    std::wstring appDataProfileDir;
    std::wstring overwriteRoot;
    std::string  engineId;
    std::string  archetype;
    std::string  tweakProfile;
};

struct TweakApplyResult {
    bool ok = false;
    uint32_t appliedKeys = 0;
    uint32_t filesModified = 0;
    std::vector<std::string> touchedFiles;
    std::string error;
};

struct TweakRevertResult {
    bool ok = false;
    uint32_t filesRestored = 0;
    std::vector<std::string> restoredFiles;
    std::string error;
};

// Resolve logical slot ("@prefs", "@custom", "@main", "@engine", "@gameuser", "@usersettings", "@bepinex", "@profile_cfg")
// to the exact isolated file path inside the user's profile (never touches host Documents or base game directory!).
std::wstring ResolveTweakSlotPath(const TweakTargetContext& ctx, const std::string& slot, bool& outIsCp77Json);

// Load full Tweak Studio schema + live effective values + modified flags as JSON string ready for /api/tweaks/schema.
bool BuildTweakStudioStateJson(const TweakTargetContext& ctx, std::string& outJson, std::string& outError);

// Apply a map of { controlId -> stringValue } non-destructively (creates .stratum.orig / .stratum.created rollback markers).
TweakApplyResult ApplyTweakStudioValues(const TweakTargetContext& ctx,
                                        const std::map<std::string, std::string>& controlValues);

// 1-click lossless revert of all Tweak Studio edits for this profile's archetype slots.
TweakRevertResult RevertTweakStudio(const TweakTargetContext& ctx);

} // namespace stratum::config
