#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace stratum::nexus {

struct NexusRateLimits {
    bool known = false;
    int dailyLimit = 0;
    int dailyRemaining = 0;
    int hourlyLimit = 0;
    int hourlyRemaining = 0;
    std::string dailyReset;
    std::string hourlyReset;
};

struct NexusUserInfo {
    bool valid = false;
    uint64_t userId = 0;
    std::string name;
    bool isPremium = false;
    bool isSupporter = false;
    std::string profileUrl;
    std::string error;
    NexusRateLimits rateLimits;
};

struct NxmLinkInfo {
    bool valid = false;
    std::string domainName;
    uint64_t modId = 0;
    uint64_t fileId = 0;
    std::string key;        // Free-user temporary key from manual browser click
    std::string expires;    // Free-user expiry epoch from nxm://
    uint64_t userId = 0;
};

struct NxmHandlerStatus {
    bool registeredToStratum = false;
    std::string currentCommand;
    std::string previousCommand;
};

struct NexusCollectionMod {
    uint64_t modId = 0;
    uint64_t fileId = 0;
    std::string modName;
    std::string fileName;
    std::string version;
    std::string domainName;
    uint64_t sizeBytes = 0;
    bool optional = false;
};

struct NexusExternalResource {
    std::string name;
    std::string resourceType; // "bundle" | "direct" | "browse" | "manual"
    std::string resourceUrl;
    std::string instructions;
    std::string expectedFilename;
};

struct NexusCollectionInfo {
    bool ok = false;
    bool fromCache = false;
    std::string slug;
    std::string domainName;
    std::string engineId;
    int revisionNumber = 0;
    std::string name;
    std::string summary;
    std::string author;
    std::string tileImageUrl;
    std::string downloadLink;
    uint64_t totalSizeBytes = 0;
    std::vector<NexusCollectionMod> mods;
    std::vector<NexusExternalResource> externalResources;
    std::string error;
};

struct NexusModUpdateResult {
    std::string modFolderName;
    std::string domainName;
    uint64_t modId = 0;
    uint64_t fileId = 0;
    std::string installedVersion;
    std::string latestVersion;
    bool updateAvailable = false;
    bool fromCache = false;
};

struct NexusDownloadProgress {
    // IDLE | FETCHING | DOWNLOADING | EXTRACTING | MOUNTING | DONE | AUTH_REQUIRED | PREMIUM_REQUIRED | RATE_LIMITED | ERROR | CANCELLED
    std::string state = "IDLE";
    std::string collectionName;
    std::string currentModName;
    std::string currentFileName;
    uint32_t currentIndex = 0;
    uint32_t totalMods = 0;
    uint32_t installedMods = 0;
    uint32_t skippedMods = 0;
    uint32_t failedMods = 0;
    uint64_t currentBytes = 0;
    uint64_t currentTotalBytes = 0;
    uint64_t totalDownloadedBytes = 0;
    double speedMBs = 0.0;
    std::string profileId;
    std::string message;
    std::vector<std::string> errors;
    std::vector<std::string> installedPaths;
};

// URL parsers
bool ParseNexusCollectionUrl(const std::string& input,
                             std::string& outDomain,
                             std::string& outSlug,
                             int& outRevision);

bool ParseNxmUrl(const std::string& nxmUrl, NxmLinkInfo& outInfo);

// Safe HKCU\Software\Classes\nxm registration with automatic previous-handler backup & restore (zero war with MO2/Vortex!)
NxmHandlerStatus GetNxmHandlerStatus(const std::wstring& workspaceRoot,
                                     const std::wstring& regBaseOverride = L"");
bool SetNxmHandlerEnabled(const std::wstring& workspaceRoot,
                          const std::wstring& stratumUiExePath,
                          bool enable,
                          std::string& outError,
                          const std::wstring& regBaseOverride = L"");

// Game domain mapping
std::string NexusDomainToEngineId(const std::string& domainName);
std::string EngineIdToNexusDomain(const std::string& engineId);

// Local API key, OAuth2 PKCE (RFC 7636) tokens & rate-limit state
struct NexusOAuthTokens {
    bool valid = false;
    std::string clientId;
    std::string accessToken;
    std::string refreshToken;
    uint64_t expiresAt = 0; // Unix epoch seconds
    uint64_t userId = 0;
    std::string username;
    bool isPremium = false;
    bool isSupporter = false;
    std::string error;
};

static constexpr const char* kDefaultNexusOAuthClientId = "stratum";
static constexpr uint16_t    kDefaultNexusOAuthPort     = 41955;

bool SaveNexusApiKey(const std::wstring& workspaceRoot, const std::string& apiKey);
// Returns "Bearer <jwt>" when OAuth2 is active (auto-refreshing near expiry!), or legacy personal API key.
std::string LoadNexusApiKey(const std::wstring& workspaceRoot, const std::string& customOAuthHost = "");
std::string GetNexusAuthMode(const std::wstring& workspaceRoot); // "oauth", "apikey", or "none"
std::string MaskApiKey(const std::string& apiKey);
NexusRateLimits GetLastRateLimits();

// Clean-room OAuth 2.0 + PKCE (S256 via Windows CNG bcrypt.dll)
std::string GeneratePkceVerifier();
std::string ComputePkceChallengeS256(const std::string& codeVerifier);
std::string GenerateOAuthState();
bool DecodeNexusJwtUserClaims(const std::string& jwt,
                              uint64_t& outUserId,
                              std::string& outUsername,
                              bool& outIsPremium,
                              bool& outIsSupporter);
std::string BuildNexusOAuthAuthorizeUrl(const std::string& clientId,
                                        const std::string& redirectUri,
                                        const std::string& state,
                                        const std::string& codeChallenge,
                                        const std::string& scope = "",
                                        const std::string& customOAuthHost = "");
bool ExchangeNexusOAuthCode(const std::string& clientId,
                            const std::string& redirectUri,
                            const std::string& code,
                            const std::string& codeVerifier,
                            NexusOAuthTokens& outTokens,
                            std::string& outError,
                            const std::string& customOAuthHost = "");
bool RefreshNexusOAuthToken(const std::string& clientId,
                            const std::string& refreshToken,
                            NexusOAuthTokens& outTokens,
                            std::string& outError,
                            const std::string& customOAuthHost = "");
bool SaveNexusOAuthTokens(const std::wstring& workspaceRoot, const NexusOAuthTokens& tokens);
NexusOAuthTokens LoadNexusOAuthTokens(const std::wstring& workspaceRoot);
bool ClearNexusOAuthTokens(const std::wstring& workspaceRoot);

// Official Nexus Mods v1 REST + v2 GraphQL (all pass Application-Name/Version & capture X-RL-* headers!)
NexusUserInfo ValidateNexusApiKey(const std::string& apiKey, const std::string& customApiHost = "");

NexusCollectionInfo FetchNexusCollection(const std::string& apiKey,
                                         const std::string& domainName,
                                         const std::string& slug,
                                         int revision = 0,
                                         const std::string& customApiHost = "",
                                         const std::wstring& cacheRoot = L"",
                                         bool bypassCache = false);

// Strict Free vs Premium download link resolution:
// - Premium: nxmKey/nxmExpires empty -> GET .../download_link.json
// - Free:    nxmKey & nxmExpires from manual nxm:// click -> GET .../download_link.json?key=...&expires=...
bool ResolveNexusDownloadUrl(const std::string& apiKey,
                             const std::string& domainName,
                             uint64_t modId,
                             uint64_t fileId,
                             std::string& outDownloadUrl,
                             std::string& outError,
                             const std::string& customApiHost = "",
                             const std::string& nxmKey = "",
                             const std::string& nxmExpires = "",
                             uint32_t* outHttpStatus = nullptr);

// Fetch latest mod version for 1-click Update Checker (uses local JSON metadata cache to protect rate limit!)
bool FetchNexusModInfoCached(const std::string& apiKey,
                             const std::string& domainName,
                             uint64_t modId,
                             const std::wstring& cacheRoot,
                             std::string& outModName,
                             std::string& outLatestVersion,
                             bool& outFromCache,
                             std::string& outError,
                             const std::string& customApiHost = "");

// Write per-mod provenance (.stratum_meta.json) inside extracted mod folder for 1-click update tracking
bool WriteModNexusMeta(const std::wstring& modDir,
                       const std::string& domainName,
                       uint64_t modId,
                       uint64_t fileId,
                       const std::string& modName,
                       const std::string& version,
                       const std::string& archiveSha256);

bool ReadModNexusMeta(const std::wstring& modDir,
                      std::string& outDomainName,
                      uint64_t& outModId,
                      uint64_t& outFileId,
                      std::string& outModName,
                      std::string& outVersion);

// Stream-download HTTP/HTTPS file via WinHTTP
bool DownloadUrlToFile(const std::string& url,
                       const std::wstring& destPath,
                       const std::atomic<bool>& cancelFlag,
                       std::function<void(uint64_t downloaded, uint64_t total, double speedMBs)> onProgress,
                       std::string& outError);

// Extract .zip / .7z / .rar cleanly via 7-Zip or Windows built-in tar.exe (libarchive)
bool ExtractModArchive(const std::wstring& archivePath,
                       const std::wstring& destModDir,
                       bool unwrapBethesdaDataDir,
                       std::string& outError);

// Download & extract the official collection.json / Event Horizon manifest.json archive (.7z) via Nexus downloadLink
bool DownloadCollectionManifestArchive(const std::string& apiKey,
                                       const std::string& downloadLink,
                                       const std::wstring& outManifestDir,
                                       std::string& outError,
                                       const std::string& customApiHost = "",
                                       const std::atomic<bool>* cancelFlag = nullptr,
                                       std::function<void(uint64_t downloaded, uint64_t total, double speedMBs)> onProgress = nullptr);

// Forward a single nxm:// URL to an already-running local StratumUI instance
bool ForwardNxmToRunningInstance(const std::wstring& workspaceRoot, const std::string& nxmUrl);

} // namespace stratum::nexus
