#pragma once
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace stratum::crash {

struct VfsFileOwner {
    int modIndex = -1;
    int priority = 0;
    std::string modName;
    bool isFork = false;
    std::string relPath;
    std::wstring fullPath;
};

struct VfsAttributionIndex {
    // Lowercase relative path -> winning owner (highest VFS priority)
    std::unordered_map<std::string, VfsFileOwner> byRelPath;
    // Lowercase basename (e.g. "randommainmenu.dll", "armor.dds", "my.esp") -> winning owner
    std::unordered_map<std::string, VfsFileOwner> byBaseName;

    void AddFile(int modIndex, int priority, const std::string& modName, bool isFork,
                 const std::string& relOrig, const std::wstring& fullPath);

    const VfsFileOwner* ResolveModuleOrAsset(const std::string& nameOrRel) const;
};

struct SessionForensics {
    bool present = false;
    std::string timestamp;
    bool cleanBase = false;
    int userForkActiveCount = 0;
    int userForkMutedCount = 0;
    bool forkOverwriteActive = false;
    bool forkOverwriteNeedsRebuild = false;
    bool cleanSaveShield = false;
};

struct CrashFinding {
    std::string parserId;       // stratum_abort | buffout4 | crash_logger_sse | red4ext | faster_startup
    std::string engine;         // CreationEngine_FO4 | CreationEngine_SSE | REDengine_CP2077 | StratumVFS
    std::string severity;       // critical | warning | ok
    std::string source;         // Human-readable parser name
    std::string logFile;        // Basename of parsed log
    std::string timestamp;
    std::string exceptionCode;
    std::string faultingModule;
    std::string faultingOffset;
    std::vector<std::string> stackModules;
    std::vector<std::string> mentionedAssets;

    // VFS Stratum Attribution
    int culpritModIndex = -1;
    int culpritPriority = 0;
    std::string culpritModName;
    bool culpritIsFork = false;
    std::string culpritFileRel;
    std::string culpritFileSha256;

    // Rule-based diagnosis
    std::string diagnosisCode;  // language-neutral code for 8-locale UI
    std::string confidence;     // high | medium | low
    std::string summary;
    std::string detail;         // excerpt of raw log
    std::string compactReport;  // 1-click copyable "[STRATUM VFS CRASH DIAGNOSIS]" block
};

struct CrashAnalysisReport {
    std::string status = "CLEAN"; // CLEAN | ANALYZED | CRITICAL
    int f4sePluginsLoaded = 0;
    int orphanedMastersCount = 0;
    SessionForensics session;
    std::vector<CrashFinding> findings;
};

// Pluggable parser interface (zero hardcoding to any single game or crash logger)
class ICrashLogParser {
public:
    virtual ~ICrashLogParser() = default;
    virtual std::string Id() const = 0;
    virtual bool CanParse(const std::string& fileNameLower, const std::string& content) const = 0;
    virtual bool Parse(const std::string& fileName, const std::string& content, CrashFinding& out) const = 0;
};

// Parse latest [STRATUM_SESSION] header from .vfs.log
SessionForensics ParseSessionForensics(const std::string& vfsLogContent);

// Run modular Crash Radar v2 across any list of candidate logs + VFS attribution index
CrashAnalysisReport AnalyzeCrashLogs(
    const std::string& profileName,
    const std::string& gameName,
    const std::wstring& vfsLogPath,
    const std::vector<std::wstring>& extraLogDirs,
    const VfsAttributionIndex& vfsIndex,
    int orphanedMastersCount = 0);

// Direct single-log entry point (also handy for unit/E2E testing of any engine parser)
bool ParseSingleCrashLog(
    const std::string& fileName,
    const std::string& content,
    const SessionForensics& session,
    const VfsAttributionIndex& vfsIndex,
    const std::string& profileName,
    const std::string& gameName,
    CrashFinding& out);

} // namespace stratum::crash
