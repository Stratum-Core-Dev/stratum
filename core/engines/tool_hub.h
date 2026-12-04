#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace stratum::engines {

struct ToolHubItem {
    std::string id;
    std::string name;
    std::string category;
    std::vector<std::string> archetypes;
    std::vector<std::string> engines;
    std::string installMode; // "tool_exe" or "mod_layer"
    std::string githubRepo;
    std::string assetMatch;
    std::vector<std::string> exeCandidates;
    std::string defaultArgs;
    bool recommended = false;
    std::string homepageUrl;
    std::string descEn;
    std::string descRu;

    // Runtime status for active profile
    bool installed = false;
    std::string installedVersion;
    std::string installedPath; // resolved exe path or mounted layer dir
};

struct ToolHubInstallResult {
    bool ok = false;
    std::string error;
    std::string toolId;
    std::string name;
    std::string category;
    std::string installMode;
    std::string version;
    std::string assetName;
    std::string sha256;
    uint64_t bytes = 0;
    std::string installedDir;
    std::string resolvedExePath; // non-empty for tool_exe (auto-bound to VFS!)
    std::string mountedLayerDir; // non-empty for mod_layer (auto-mounted in .stratum!)
    std::string defaultArgs;
};

// Loads all declarative tools from engines/tools_catalog.json
std::vector<ToolHubItem> LoadToolHubCatalog(const std::wstring& workspaceRoot);

// Lists only tools matching (engineId, archetype) with live installed status
std::vector<ToolHubItem> ListToolHubForProfile(const std::wstring& workspaceRoot,
                                               const std::wstring& profileDir,
                                               const std::string& engineId,
                                               const std::string& archetype);

// Downloads latest release directly from official GitHub Releases API (or overrideApiBase for offline tests),
// verifies SHA-256, extracts cleanly, and prepares either an auto-bound VFS executable or a mounted user_fork layer!
ToolHubInstallResult InstallToolFromHub(const std::wstring& workspaceRoot,
                                        const std::wstring& profileDir,
                                        const std::string& engineId,
                                        const std::string& archetype,
                                        const std::string& toolId,
                                        const std::string& overrideApiBase = "");

} // namespace stratum::engines
