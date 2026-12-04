#include "crash_radar.h"
#include "../pack/pack_crypto.h"
#include "../pack/pack_json.h"

#include <algorithm>
#include <cctype>
#include <memory>
#include <set>
#include <sstream>

using namespace stratum::pack;

namespace stratum::crash {

namespace {

std::string ToLowerA(const std::string& s) {
    std::string o = s;
    for (char& c : o) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return o;
}

std::string TrimA(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

std::string BaseNameA(const std::string& p) {
    size_t pos = p.find_last_of("\\/");
    return (pos == std::string::npos) ? p : p.substr(pos + 1);
}

bool IsSystemOrCoreModule(const std::string& modLower) {
    static const std::set<std::string> kSys = {
        "ntdll.dll", "kernel32.dll", "kernelbase.dll", "ucrtbase.dll",
        "vcruntime140.dll", "vcruntime140_1.dll", "msvcp140.dll", "msvcrt.dll",
        "user32.dll", "gdi32.dll", "win32u.dll", "advapi32.dll", "ole32.dll",
        "combase.dll", "rpcrt4.dll", "sechost.dll", "shell32.dll", "shlwapi.dll",
        "ws2_32.dll", "bcrypt.dll", "crypt32.dll", "dbghelp.dll", "dbgcore.dll",
        "stratumvfs_x64.dll", "fallout4.exe", "skyrimse.exe", "skyrimvr.exe",
        "cyberpunk2077.exe", "starfield.exe", "bg3.exe", "bg3_dx11.exe",
        "f4se_1_10_163.dll", "skse64_1_6_1170.dll", "buffout4.dll", "crashlogger.dll",
        "crashloggersse.dll", "tbbmalloc.dll"
    };
    return kSys.count(modLower) > 0;
}

bool IsGpuModule(const std::string& modLower) {
    return modLower == "d3d11.dll" || modLower == "d3d12.dll" || modLower == "dxgi.dll" ||
           modLower == "nvwgf2umx.dll" || modLower == "nvd3dumx.dll" || modLower == "nvldumdx.dll" ||
           modLower == "aticfx64.dll" || modLower == "atidxx64.dll" || modLower == "amdxc64.dll" ||
           modLower.find("enb") != std::string::npos || modLower.find("reshade") != std::string::npos ||
           modLower.find("dxvk") != std::string::npos;
}

void AddUnique(std::vector<std::string>& vec, const std::string& val, size_t maxItems = 12) {
    if (val.empty() || vec.size() >= maxItems) return;
    std::string low = ToLowerA(val);
    for (const auto& x : vec) if (ToLowerA(x) == low) return;
    vec.push_back(val);
}

// Extract tokens like Foo.dll+0x1234 or Foo.dll+1234 from a line
bool ExtractModuleAndOffset(const std::string& line, std::string& outMod, std::string& outOff) {
    size_t plus = line.find('+');
    while (plus != std::string::npos) {
        size_t endMod = plus;
        size_t startMod = endMod;
        while (startMod > 0) {
            char c = line[startMod - 1];
            if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '.' || c == '\\' || c == '/') {
                --startMod;
            } else break;
        }
        std::string cand = line.substr(startMod, endMod - startMod);
        std::string low = ToLowerA(cand);
        if (low.ends_with(".dll") || low.ends_with(".exe") || low.ends_with(".asi")) {
            size_t offEnd = plus + 1;
            while (offEnd < line.size() && (std::isxdigit(static_cast<unsigned char>(line[offEnd])) || line[offEnd] == 'x' || line[offEnd] == 'X')) {
                ++offEnd;
            }
            outMod = BaseNameA(cand);
            outOff = (offEnd > plus + 1) ? ("+" + line.substr(plus + 1, offEnd - (plus + 1))) : "";
            return true;
        }
        plus = line.find('+', plus + 1);
    }
    return false;
}

// Scan text lines for referenced game assets (.esp, .esm, .esl, .nif, .dds, .hkx, .pex, .ba2, .archive)
void ExtractAssetMentions(const std::string& content, std::vector<std::string>& outAssets) {
    static const std::vector<std::string> kExts = {
        ".nif", ".dds", ".hkx", ".pex", ".ba2", ".archive", ".esp", ".esm", ".esl"
    };
    std::istringstream iss(content);
    std::string line;
    size_t linesChecked = 0;
    while (std::getline(iss, line) && linesChecked < 500 && outAssets.size() < 12) {
        ++linesChecked;
        std::string low = ToLowerA(line);
        for (const auto& ext : kExts) {
            size_t p = low.find(ext);
            while (p != std::string::npos && outAssets.size() < 12) {
                size_t end = p + ext.size();
                if (end < low.size() && std::isalnum(static_cast<unsigned char>(low[end]))) {
                    p = low.find(ext, end);
                    continue;
                }
                size_t st = p;
                while (st > 0) {
                    char c = line[st - 1];
                    if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '.' || c == '\\' || c == '/' || c == ' ') {
                        if (c == ' ' && st >= 2 && (line[st - 2] == ':' || line[st - 2] == '"' || line[st - 2] == '[')) break;
                        --st;
                    } else break;
                }
                std::string token = TrimA(line.substr(st, end - st));
                // Strip leading "File: " or "Name: " prefixes if captured
                size_t colon = token.rfind(':');
                if (colon != std::string::npos && colon > 1) token = TrimA(token.substr(colon + 1));
                std::string baseLow = ToLowerA(BaseNameA(token));
                if (token.size() > ext.size() &&
                    baseLow != "fallout4.esm" && baseLow != "skyrim.esm" &&
                    baseLow != "update.esm" && baseLow != "dawnguard.esm" &&
                    baseLow != "hearthfires.esm" && baseLow != "dragonborn.esm") {
                    AddUnique(outAssets, token, 12);
                }
                p = low.find(ext, end);
            }
        }
    }
}

// ==================== PARSER 1: STRATUM VFS 24-FRAME ABORT INTERCEPTOR ====================
class StratumAbortParser final : public ICrashLogParser {
public:
    std::string Id() const override { return "stratum_abort"; }
    bool CanParse(const std::string& fileNameLower, const std::string& content) const override {
        return fileNameLower.ends_with(".vfs.log") && content.find("STRATUM ABORT INTERCEPT") != std::string::npos;
    }
    bool Parse(const std::string& fileName, const std::string& content, CrashFinding& out) const override {
        size_t pos = content.rfind("STRATUM ABORT INTERCEPT");
        if (pos == std::string::npos) return false;
        std::string chunk = content.substr(pos, std::min<size_t>(2400, content.size() - pos));

        out.parserId      = Id();
        out.engine        = "StratumVFS";
        out.severity      = "critical";
        out.source        = "StratumVFS 24-Frame Abort Tracer";
        out.logFile       = fileName;
        out.exceptionCode = "0xC0000409 (ucrtbase!abort FAST_FAIL)";
        out.detail        = chunk;

        std::istringstream iss(chunk);
        std::string line;
        while (std::getline(iss, line)) {
            std::string mod, off;
            if (ExtractModuleAndOffset(line, mod, off)) {
                AddUnique(out.stackModules, mod + off, 12);
                if (out.faultingModule.empty() && !IsSystemOrCoreModule(ToLowerA(mod))) {
                    out.faultingModule = mod;
                    out.faultingOffset = off;
                }
            }
        }
        if (out.faultingModule.empty() && !out.stackModules.empty()) {
            size_t pl = out.stackModules.front().find('+');
            out.faultingModule = (pl == std::string::npos) ? out.stackModules.front() : out.stackModules.front().substr(0, pl);
            out.faultingOffset = (pl == std::string::npos) ? "" : out.stackModules.front().substr(pl);
        }
        out.summary = "ucrtbase!abort fast-fail intercepted" + (out.faultingModule.empty() ? "" : (" in " + out.faultingModule + out.faultingOffset));
        return true;
    }
};

// ==================== PARSER 2: BUFFOUT 4 (FALLOUT 4) ====================
class Buffout4Parser final : public ICrashLogParser {
public:
    std::string Id() const override { return "buffout4"; }
    bool CanParse(const std::string& fileNameLower, const std::string& content) const override {
        (void)fileNameLower;
        return content.find("Fallout 4 v") != std::string::npos || content.find("Buffout 4") != std::string::npos;
    }
    bool Parse(const std::string& fileName, const std::string& content, CrashFinding& out) const override {
        out.parserId = Id();
        out.engine   = "CreationEngine_FO4";
        out.severity = "critical";
        out.source   = "Buffout 4 Crash Logger";
        out.logFile  = fileName;
        out.detail   = content.substr(0, std::min<size_t>(2200, content.size()));

        std::istringstream iss(content);
        std::string line;
        bool inStack = false;
        while (std::getline(iss, line)) {
            std::string t = TrimA(line);
            if (t.find("Unhandled exception") != std::string::npos) {
                size_t q1 = t.find('"');
                size_t q2 = (q1 != std::string::npos) ? t.find('"', q1 + 1) : std::string::npos;
                if (q1 != std::string::npos && q2 != std::string::npos) {
                    out.exceptionCode = t.substr(q1 + 1, q2 - q1 - 1);
                } else {
                    out.exceptionCode = t;
                }
                std::string m, o;
                if (ExtractModuleAndOffset(t, m, o)) {
                    out.faultingModule = m;
                    out.faultingOffset = o;
                    AddUnique(out.stackModules, m + o, 12);
                }
            }
            if (t.find("PROBABLE CALL STACK:") != std::string::npos) { inStack = true; continue; }
            if (inStack) {
                if (t.empty() || t.find("REGISTERS:") != std::string::npos || t.find("STACK:") != std::string::npos) {
                    inStack = false;
                    continue;
                }
                std::string m, o;
                if (ExtractModuleAndOffset(t, m, o)) {
                    AddUnique(out.stackModules, m + o, 12);
                    if ((out.faultingModule.empty() || IsSystemOrCoreModule(ToLowerA(out.faultingModule))) &&
                        !IsSystemOrCoreModule(ToLowerA(m))) {
                        out.faultingModule = m;
                        out.faultingOffset = o;
                    }
                }
            }
        }
        ExtractAssetMentions(content, out.mentionedAssets);
        if (out.exceptionCode.empty()) out.exceptionCode = "Unhandled Exception";
        out.summary = out.exceptionCode + (out.faultingModule.empty() ? "" : (" @ " + out.faultingModule + out.faultingOffset));
        return true;
    }
};

// ==================== PARSER 3: CRASH LOGGER SSE (SKYRIM SE / AE) ====================
class CrashLoggerSSEParser final : public ICrashLogParser {
public:
    std::string Id() const override { return "crash_logger_sse"; }
    bool CanParse(const std::string& fileNameLower, const std::string& content) const override {
        (void)fileNameLower;
        return content.find("Skyrim SSE v") != std::string::npos ||
               content.find("Crash Logger v") != std::string::npos ||
               content.find("SkyrimSE.exe") != std::string::npos;
    }
    bool Parse(const std::string& fileName, const std::string& content, CrashFinding& out) const override {
        out.parserId = Id();
        out.engine   = "CreationEngine_SSE";
        out.severity = "critical";
        out.source   = "Crash Logger SSE";
        out.logFile  = fileName;
        out.detail   = content.substr(0, std::min<size_t>(2200, content.size()));

        std::istringstream iss(content);
        std::string line;
        bool inStack = false;
        while (std::getline(iss, line)) {
            std::string t = TrimA(line);
            if (t.find("Unhandled native exception") != std::string::npos || t.find("Unhandled exception") != std::string::npos) {
                out.exceptionCode = t.substr(0, std::min<size_t>(110, t.size()));
                std::string m, o;
                if (ExtractModuleAndOffset(t, m, o)) {
                    out.faultingModule = m;
                    out.faultingOffset = o;
                    AddUnique(out.stackModules, m + o, 12);
                }
            }
            if (t.find("PROBABLE CALL STACK:") != std::string::npos) { inStack = true; continue; }
            if (inStack) {
                if (t.empty() || t.find("REGISTERS:") != std::string::npos || t.find("STACK:") != std::string::npos) {
                    inStack = false;
                    continue;
                }
                std::string m, o;
                if (ExtractModuleAndOffset(t, m, o)) {
                    AddUnique(out.stackModules, m + o, 12);
                    if ((out.faultingModule.empty() || IsSystemOrCoreModule(ToLowerA(out.faultingModule))) &&
                        !IsSystemOrCoreModule(ToLowerA(m))) {
                        out.faultingModule = m;
                        out.faultingOffset = o;
                    }
                }
            }
        }
        ExtractAssetMentions(content, out.mentionedAssets);
        if (out.exceptionCode.empty()) out.exceptionCode = "Unhandled Native Exception";
        out.summary = out.exceptionCode + (out.faultingModule.empty() ? "" : (" @ " + out.faultingModule + out.faultingOffset));
        return true;
    }
};

// ==================== PARSER 4: RED4EXT / CYBERPUNK 2077 ====================
class Red4ExtParser final : public ICrashLogParser {
public:
    std::string Id() const override { return "red4ext"; }
    bool CanParse(const std::string& fileNameLower, const std::string& content) const override {
        return fileNameLower.find("red4ext") != std::string::npos ||
               content.find("Cyberpunk2077.exe") != std::string::npos ||
               content.find("RED4ext") != std::string::npos;
    }
    bool Parse(const std::string& fileName, const std::string& content, CrashFinding& out) const override {
        // Only emit critical crash if actual error/exception present
        std::string low = ToLowerA(content);
        if (low.find("exception") == std::string::npos &&
            low.find("crash") == std::string::npos &&
            low.find("error reason") == std::string::npos &&
            low.find("failed to load") == std::string::npos) {
            return false;
        }
        out.parserId = Id();
        out.engine   = "REDengine_CP2077";
        out.severity = "critical";
        out.source   = "RED4ext / Cyberpunk 2077 Crash Analyzer";
        out.logFile  = fileName;
        out.detail   = content.substr(0, std::min<size_t>(2200, content.size()));

        std::istringstream iss(content);
        std::string line;
        while (std::getline(iss, line)) {
            std::string t = TrimA(line);
            std::string tl = ToLowerA(t);
            if (tl.find("error reason:") != std::string::npos || tl.find("expression:") != std::string::npos || tl.find("unhandled exception") != std::string::npos) {
                if (out.exceptionCode.empty()) out.exceptionCode = t.substr(0, std::min<size_t>(110, t.size()));
            }
            std::string m, o;
            if (ExtractModuleAndOffset(t, m, o)) {
                AddUnique(out.stackModules, m + o, 12);
                if ((out.faultingModule.empty() || IsSystemOrCoreModule(ToLowerA(out.faultingModule))) &&
                    !IsSystemOrCoreModule(ToLowerA(m))) {
                    out.faultingModule = m;
                    out.faultingOffset = o;
                }
            } else if (tl.find(".dll") != std::string::npos && tl.find("failed") != std::string::npos) {
                size_t p = tl.find(".dll");
                size_t st = p;
                while (st > 0 && (std::isalnum(static_cast<unsigned char>(t[st - 1])) || t[st - 1] == '_' || t[st - 1] == '-' || t[st - 1] == '.')) --st;
                std::string m2 = t.substr(st, (p + 4) - st);
                if (!m2.empty() && !IsSystemOrCoreModule(ToLowerA(m2))) {
                    AddUnique(out.stackModules, m2, 12);
                    if (out.faultingModule.empty()) out.faultingModule = m2;
                }
            }
        }
        ExtractAssetMentions(content, out.mentionedAssets);
        if (out.exceptionCode.empty()) out.exceptionCode = "REDengine Unhandled Exception";
        out.summary = out.exceptionCode + (out.faultingModule.empty() ? "" : (" @ " + out.faultingModule + out.faultingOffset));
        return true;
    }
};

std::vector<std::unique_ptr<ICrashLogParser>> CreateRegisteredParsers() {
    std::vector<std::unique_ptr<ICrashLogParser>> v;
    v.push_back(std::make_unique<StratumAbortParser>());
    v.push_back(std::make_unique<Buffout4Parser>());
    v.push_back(std::make_unique<CrashLoggerSSEParser>());
    v.push_back(std::make_unique<Red4ExtParser>());
    return v;
}

void AttributeAndDiagnose(CrashFinding& f,
                          const SessionForensics& session,
                          const VfsAttributionIndex& vfsIndex,
                          const std::string& profileName,
                          const std::string& gameName,
                          int orphanedMastersCount) {
    // 1. Resolve owning VFS stratum (try faulting module -> stack modules -> mentioned assets!)
    VfsFileOwner ownerVal;
    bool hasOwner = false;
    if (!f.faultingModule.empty() && !IsSystemOrCoreModule(ToLowerA(f.faultingModule))) {
        hasOwner = vfsIndex.ResolveModuleOrAsset(f.faultingModule, ownerVal);
    }
    if (!hasOwner) {
        for (const auto& sm : f.stackModules) {
            size_t pl = sm.find('+');
            std::string mod = (pl == std::string::npos) ? sm : sm.substr(0, pl);
            if (IsSystemOrCoreModule(ToLowerA(mod))) continue;
            hasOwner = vfsIndex.ResolveModuleOrAsset(mod, ownerVal);
            if (hasOwner) {
                if (f.faultingModule.empty() || IsSystemOrCoreModule(ToLowerA(f.faultingModule))) {
                    f.faultingModule = mod;
                    f.faultingOffset = (pl == std::string::npos) ? "" : sm.substr(pl);
                }
                break;
            }
        }
    }
    if (!hasOwner) {
        for (const auto& asset : f.mentionedAssets) {
            hasOwner = vfsIndex.ResolveModuleOrAsset(asset, ownerVal);
            if (hasOwner) break;
        }
    }

    if (hasOwner) {
        f.culpritModIndex = ownerVal.modIndex;
        f.culpritPriority = ownerVal.priority;
        f.culpritModName  = ownerVal.modName;
        f.culpritIsFork   = ownerVal.isFork;
        f.culpritFileRel  = ownerVal.relPath;
        std::string sha;
        uint64_t sz = 0;
        if (Sha256File(ownerVal.fullPath, sha, sz)) {
            f.culpritFileSha256 = sha;
        }
    }

    // 2. Phostwood-style rule-based root-cause classification
    std::string fmLow = ToLowerA(f.faultingModule);
    std::string detLow = ToLowerA(f.detail);
    std::string relLow = ToLowerA(f.culpritFileRel);

    if (orphanedMastersCount > 0 && f.severity == "critical" && f.culpritModIndex < 0) {
        f.diagnosisCode = "missing_master_ctd";
        f.confidence    = "high";
    } else if (f.parserId == "stratum_abort" && (detLow.find("directory_iterator") != std::string::npos || fmLow.find("randommainmenu") != std::string::npos)) {
        f.diagnosisCode = "boost_fs_abort";
        f.confidence    = "high";
    } else if (IsGpuModule(fmLow)) {
        f.diagnosisCode = "gpu_driver_or_enb";
        f.confidence    = "high";
    } else if (detLow.find("0xc0000017") != std::string::npos || detLow.find("bad_alloc") != std::string::npos || detLow.find("out of memory") != std::string::npos) {
        f.diagnosisCode = "memory_oom";
        f.confidence    = "high";
    } else if (relLow.ends_with(".nif") || relLow.ends_with(".hkx") || detLow.find("bsfadenode") != std::string::npos || detLow.find("bskininstance") != std::string::npos) {
        f.diagnosisCode = "mesh_or_skeleton_crash";
        f.confidence    = hasOwner ? "high" : "medium";
    } else if (relLow.ends_with(".dds") || detLow.find("directxtex") != std::string::npos || detLow.find("bsresource::loosedds") != std::string::npos) {
        f.diagnosisCode = "texture_dds_crash";
        f.confidence    = hasOwner ? "high" : "medium";
    } else if (relLow.ends_with(".ba2") || detLow.find("ba2") != std::string::npos) {
        f.diagnosisCode = "ba2_limit_or_corrupt";
        f.confidence    = "medium";
    } else if (relLow.ends_with(".pex") || detLow.find("papyrus") != std::string::npos) {
        f.diagnosisCode = "script_papyrus_crash";
        f.confidence    = "medium";
    } else if (f.parserId == "red4ext") {
        f.diagnosisCode = "red4ext_plugin_crash";
        f.confidence    = hasOwner ? "high" : "medium";
    } else if (hasOwner && fmLow.ends_with(".dll")) {
        f.diagnosisCode = "plugin_dll_crash";
        f.confidence    = "high";
    } else if (f.parserId == "stratum_abort") {
        f.diagnosisCode = "abort_trace";
        f.confidence    = hasOwner ? "high" : "medium";
    } else {
        f.diagnosisCode = "generic_engine_ctd";
        f.confidence    = "low";
    }

    // 3. Build crisp 1-click Copyable Compact VFS Diagnosis Block for Discord / GitHub bug reports!
    std::ostringstream rep;
    rep << "[STRATUM VFS CRASH DIAGNOSIS]\n";
    rep << "Profile: " << profileName << " (" << gameName << ")\n";
    rep << "Engine: " << f.engine << " | Parser: " << f.parserId << " | Log: " << f.logFile << "\n";
    rep << "Exception: " << f.exceptionCode << "\n";
    rep << "Session: CLEAN_BASE=" << (session.cleanBase ? "ON (VERIFIED PURE BASE)" : "OFF")
        << " | USER_FORK=" << session.userForkActiveCount << " active"
        << " | FORK_REBUILD_NEEDED=" << (session.forkOverwriteNeedsRebuild ? "YES" : "NO") << "\n";
    if (!f.faultingModule.empty()) {
        rep << "Faulting Module: " << f.faultingModule << f.faultingOffset << "\n";
    }
    if (hasOwner) {
        rep << "Owning VFS Stratum: [" << (f.culpritIsFork ? "USER FORK" : "BASE PACK") << "] "
            << f.culpritModName << " (Priority #" << f.culpritPriority << ")\n";
        rep << "Virtual File: " << f.culpritFileRel << "\n";
        if (!f.culpritFileSha256.empty()) {
            rep << "SHA-256: " << f.culpritFileSha256 << "\n";
        }
    } else {
        rep << "Owning VFS Stratum: UNATTRIBUTED (Base Game / System / GPU Driver)\n";
    }
    if (!f.stackModules.empty()) {
        rep << "Probable Stack: ";
        for (size_t i = 0; i < std::min<size_t>(5, f.stackModules.size()); ++i) {
            if (i) rep << " -> ";
            rep << f.stackModules[i];
        }
        rep << "\n";
    }
    if (!f.mentionedAssets.empty()) {
        rep << "Referenced Assets: ";
        for (size_t i = 0; i < std::min<size_t>(4, f.mentionedAssets.size()); ++i) {
            if (i) rep << ", ";
            rep << f.mentionedAssets[i];
        }
        rep << "\n";
    }
    rep << "Diagnosis: " << f.diagnosisCode << " (confidence=" << f.confidence << ")";
    f.compactReport = rep.str();
}

} // namespace

VfsAttributionIndex::VfsAttributionIndex(VfsAttributionIndex&& other) noexcept
    : mods(std::move(other.mods)),
      entries(std::move(other.entries)),
      lookupBuilt(other.lookupBuilt),
      byRelPath(std::move(other.byRelPath)),
      byBaseName(std::move(other.byBaseName)) {
    other.lookupBuilt = false;
}

VfsAttributionIndex& VfsAttributionIndex::operator=(VfsAttributionIndex&& other) noexcept {
    if (this != &other) {
        mods        = std::move(other.mods);
        entries     = std::move(other.entries);
        lookupBuilt = other.lookupBuilt;
        byRelPath   = std::move(other.byRelPath);
        byBaseName  = std::move(other.byBaseName);
        other.lookupBuilt = false;
    }
    return *this;
}

uint32_t VfsAttributionIndex::RegisterMod(int modIndex, int priority, const std::string& modName,
                                          bool isFork, const std::wstring& rootDir) {
    uint32_t id = static_cast<uint32_t>(mods.size());
    mods.push_back(VfsModMeta{ modIndex, priority, modName, isFork, rootDir });
    return id;
}

void VfsAttributionIndex::ReserveEntries(size_t n) {
    entries.reserve(n);
}

void VfsAttributionIndex::AddFileCompact(uint32_t modMetaIdx, const std::string& relOrig) {
    if (modMetaIdx >= mods.size()) return;
    entries.push_back(VfsCompactEntry{ modMetaIdx, relOrig });
}

void VfsAttributionIndex::AddFile(int modIndex, int priority, const std::string& modName, bool isFork,
                                  const std::string& relOrig, const std::wstring& fullPath) {
    std::wstring relW = Utf8ToWide(relOrig);
    std::wstring rootDir;
    if (fullPath.size() > relW.size() + 1) {
        rootDir = fullPath.substr(0, fullPath.size() - relW.size() - 1);
    }
    uint32_t modMetaIdx = 0;
    if (!mods.empty() && mods.back().modIndex == modIndex && mods.back().rootDir == rootDir) {
        modMetaIdx = static_cast<uint32_t>(mods.size() - 1);
    } else {
        modMetaIdx = RegisterMod(modIndex, priority, modName, isFork, rootDir);
    }
    AddFileCompact(modMetaIdx, relOrig);
}

void VfsAttributionIndex::EnsureLookupBuilt() const {
    std::lock_guard<std::mutex> lk(lookupMu);
    if (lookupBuilt) return;
    byRelPath.reserve(entries.size());
    byBaseName.reserve(entries.size());
    for (uint32_t i = 0; i < static_cast<uint32_t>(entries.size()); ++i) {
        std::string relLow = ToLowerA(entries[i].relOrig);
        for (char& c : relLow) if (c == '/') c = '\\';
        byRelPath.try_emplace(relLow, i);
        std::string baseLow = BaseNameA(relLow);
        if (!baseLow.empty()) {
            byBaseName.try_emplace(std::move(baseLow), i);
        }
    }
    lookupBuilt = true;
}

bool VfsAttributionIndex::ResolveModuleOrAsset(const std::string& nameOrRel, VfsFileOwner& outOwner) const {
    if (nameOrRel.empty() || entries.empty()) return false;
    EnsureLookupBuilt();

    std::string low = ToLowerA(nameOrRel);
    for (char& c : low) if (c == '/') c = '\\';
    if (low.rfind("data\\", 0) == 0) low = low.substr(5);

    uint32_t foundIdx = ~0u;
    auto it = byRelPath.find(low);
    if (it != byRelPath.end()) {
        foundIdx = it->second;
    } else {
        std::string base = BaseNameA(low);
        auto it2 = byBaseName.find(base);
        if (it2 != byBaseName.end()) {
            foundIdx = it2->second;
        }
    }
    if (foundIdx >= entries.size()) return false;

    const auto& ent = entries[foundIdx];
    if (ent.modMetaIdx >= mods.size()) return false;
    const auto& mod = mods[ent.modMetaIdx];

    outOwner.modIndex = mod.modIndex;
    outOwner.priority = mod.priority;
    outOwner.modName  = mod.modName;
    outOwner.isFork   = mod.isFork;
    outOwner.relPath  = ent.relOrig;
    outOwner.fullPath = mod.rootDir.empty()
        ? Utf8ToWide(ent.relOrig)
        : (mod.rootDir + L"\\" + Utf8ToWide(ent.relOrig));
    return true;
}

SessionForensics ParseSessionForensics(const std::string& vfsLogContent) {
    SessionForensics st{};
    size_t pos = vfsLogContent.rfind("[STRATUM_SESSION]");
    if (pos == std::string::npos) return st;
    size_t eol = vfsLogContent.find_first_of("\r\n", pos);
    std::string line = vfsLogContent.substr(pos, (eol == std::string::npos) ? std::string::npos : (eol - pos));
    st.present = true;

    auto grab = [&](const char* key) -> std::string {
        std::string k = std::string(key) + "=";
        size_t p = line.find(k);
        if (p == std::string::npos) return {};
        p += k.size();
        size_t e = line.find_first_of(" \t\r\n", p);
        return line.substr(p, (e == std::string::npos) ? std::string::npos : (e - p));
    };

    st.timestamp                 = grab("ts");
    st.cleanBase                 = (grab("clean_base") == "1");
    st.userForkActiveCount       = std::atoi(grab("user_fork_active_count").c_str());
    st.userForkMutedCount        = std::atoi(grab("user_fork_muted_count").c_str());
    st.forkOverwriteActive       = (grab("fork_overwrite_active") == "1");
    st.forkOverwriteNeedsRebuild = (grab("fork_overwrite_needs_rebuild") == "1");
    st.cleanSaveShield           = (grab("clean_save_shield") == "1");
    return st;
}

bool ParseSingleCrashLog(const std::string& fileName,
                         const std::string& content,
                         const SessionForensics& session,
                         const VfsAttributionIndex& vfsIndex,
                         const std::string& profileName,
                         const std::string& gameName,
                         CrashFinding& out) {
    auto parsers = CreateRegisteredParsers();
    std::string fnLow = ToLowerA(fileName);
    for (const auto& p : parsers) {
        if (p->CanParse(fnLow, content)) {
            if (p->Parse(fileName, content, out)) {
                AttributeAndDiagnose(out, session, vfsIndex, profileName, gameName, 0);
                return true;
            }
        }
    }
    return false;
}

CrashAnalysisReport AnalyzeCrashLogs(const std::string& profileName,
                                     const std::string& gameName,
                                     const std::wstring& vfsLogPath,
                                     const std::vector<std::wstring>& extraLogDirs,
                                     const VfsAttributionIndex& vfsIndex,
                                     int orphanedMastersCount) {
    CrashAnalysisReport report;
    report.orphanedMastersCount = orphanedMastersCount;
    auto parsers = CreateRegisteredParsers();

    // 1. Inspect Stratum .vfs.log (Session Forensics + 24-frame Abort Interceptor)
    std::string vfsLog;
    if (!vfsLogPath.empty() && ReadUtf8File(vfsLogPath, vfsLog)) {
        report.session = ParseSessionForensics(vfsLog);
        std::string vfsName = BaseNameA(WideToUtf8(vfsLogPath));
        for (const auto& p : parsers) {
            if (p->CanParse(ToLowerA(vfsName), vfsLog)) {
                CrashFinding f;
                if (p->Parse(vfsName, vfsLog, f)) {
                    AttributeAndDiagnose(f, report.session, vfsIndex, profileName, gameName, orphanedMastersCount);
                    report.findings.push_back(std::move(f));
                    break;
                }
            }
        }
    }

    // 2. Scan candidate crash/runtime log directories (F4SE, SKSE, RED4ext, etc.)
    std::set<std::wstring> visited;
    for (const auto& dir : extraLogDirs) {
        if (dir.empty()) continue;
        std::wstring dLow = ToLowerW(dir);
        if (!visited.insert(dLow).second) continue;

        // F4SE loaded plugin count
        std::string f4seLog;
        if (ReadUtf8File(dir + L"\\f4se.log", f4seLog)) {
            size_t p = 0;
            while ((p = f4seLog.find("loaded correctly", p)) != std::string::npos) {
                ++report.f4sePluginsLoaded;
                p += 16;
            }
        }

        // FasterStartup healthy telemetry
        std::string fsLog;
        if (ReadUtf8File(dir + L"\\FasterStartup.log", fsLog)) {
            CrashFinding f;
            f.parserId      = "faster_startup";
            f.engine        = "CreationEngine_FO4";
            f.severity      = "ok";
            f.source        = "FasterStartup Telemetry";
            f.logFile       = "FasterStartup.log";
            f.diagnosisCode = "faster_startup_ok";
            f.confidence    = "high";
            f.summary       = "Warm directory cache synchronized cleanly with StratumVFS v2";
            size_t tailPos  = (fsLog.size() > 600) ? (fsLog.size() - 600) : 0;
            f.detail        = fsLog.substr(tailPos);
            report.findings.push_back(std::move(f));
        }

        // Enumerate crash-*.log, red4ext*.log, stacktrace*.txt
        static const wchar_t* kPatterns[] = { L"\\crash-*.log", L"\\red4ext*.log", L"\\stacktrace*.txt" };
        for (const wchar_t* pat : kPatterns) {
            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileW((dir + pat).c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) continue;
            do {
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
                std::wstring full = dir + L"\\" + fd.cFileName;
                std::string fnUtf8 = WideToUtf8(fd.cFileName);
                std::string raw;
                if (!ReadUtf8File(full, raw)) continue;
                for (const auto& p : parsers) {
                    if (p->CanParse(ToLowerA(fnUtf8), raw)) {
                        CrashFinding f;
                        if (p->Parse(fnUtf8, raw, f)) {
                            AttributeAndDiagnose(f, report.session, vfsIndex, profileName, gameName, orphanedMastersCount);
                            report.findings.push_back(std::move(f));
                            break;
                        }
                    }
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }

    // Sort critical findings above ok telemetry
    std::stable_sort(report.findings.begin(), report.findings.end(), [](const CrashFinding& a, const CrashFinding& b) {
        auto rank = [](const std::string& s) { return s == "critical" ? 0 : (s == "warning" ? 1 : 2); };
        return rank(a.severity) < rank(b.severity);
    });

    bool hasCritical = false;
    for (const auto& f : report.findings) if (f.severity == "critical") { hasCritical = true; break; }
    if (hasCritical) report.status = "CRITICAL";
    else if (!report.findings.empty()) report.status = "ANALYZED";
    else report.status = "CLEAN";
    return report;
}

} // namespace stratum::crash
