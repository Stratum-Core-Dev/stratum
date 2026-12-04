#include "engine_adapter.h"
#include "../pack/pack_crypto.h"
#include "../pack/pack_json.h"
#include "../nexus/collection_autopilot.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <functional>
#include <set>
#include <sstream>

using namespace stratum::pack;

namespace stratum::engines {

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

bool FileExistsW(const std::wstring& p) {
    DWORD a = GetFileAttributesW(ToLongPathW(p).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool DirExistsW(const std::wstring& p) {
    DWORD a = GetFileAttributesW(ToLongPathW(p).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

std::wstring EnvVarW(const wchar_t* name) {
    wchar_t buf[1024]{};
    DWORD n = GetEnvironmentVariableW(name, buf, 1024);
    if (n == 0 || n >= 1024) return {};
    return std::wstring(buf, n);
}

std::wstring ResolveDocumentsDirW() {
    wchar_t buf[MAX_PATH]{};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, SHGFP_TYPE_CURRENT, buf)) && buf[0] != L'\0') {
        std::wstring d = buf;
        while (d.size() > 3 && (d.back() == L'\\' || d.back() == L'/')) d.pop_back();
        return d;
    }
    std::wstring up = EnvVarW(L"USERPROFILE");
    return up.empty() ? L"C:\\Users\\Public\\Documents" : (up + L"\\Documents");
}

bool ReadRegStringW(HKEY root, const wchar_t* subKey, const wchar_t* valueName, std::wstring& outVal) {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(root, subKey, 0, KEY_READ | KEY_WOW64_32KEY, &hk) != ERROR_SUCCESS) {
        if (RegOpenKeyExW(root, subKey, 0, KEY_READ | KEY_WOW64_64KEY, &hk) != ERROR_SUCCESS) {
            return false;
        }
    }
    wchar_t buf[1024]{};
    DWORD sz = sizeof(buf);
    DWORD type = 0;
    LSTATUS st = RegQueryValueExW(hk, valueName, nullptr, &type, reinterpret_cast<LPBYTE>(buf), &sz);
    RegCloseKey(hk);
    if (st != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) return false;
    outVal = buf;
    return !outVal.empty();
}

std::string UnescapeVdfPath(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\\' && i + 1 < raw.size() && raw[i + 1] == '\\') {
            out.push_back('\\');
            ++i;
        } else if (raw[i] == '/') {
            out.push_back('\\');
        } else {
            out.push_back(raw[i]);
        }
    }
    while (out.size() > 3 && out.back() == '\\') out.pop_back();
    return out;
}

// Parse key-value pairs like `"key"   "value"` from Valve VDF / ACF files
std::vector<std::pair<std::string, std::string>> ParseVdfKeyValues(const std::string& text) {
    std::vector<std::pair<std::string, std::string>> out;
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        std::vector<std::string> quoted;
        size_t pos = 0;
        while (pos < line.size()) {
            size_t q1 = line.find('"', pos);
            if (q1 == std::string::npos) break;
            size_t q2 = q1 + 1;
            std::string tok;
            while (q2 < line.size()) {
                if (line[q2] == '\\' && q2 + 1 < line.size() && line[q2 + 1] == '"') {
                    tok.push_back('"');
                    q2 += 2;
                } else if (line[q2] == '"') {
                    break;
                } else {
                    tok.push_back(line[q2++]);
                }
            }
            quoted.push_back(std::move(tok));
            pos = q2 + 1;
        }
        if (quoted.size() >= 2) {
            out.emplace_back(ToLowerA(quoted[0]), quoted[1]);
        }
    }
    return out;
}

// Shared Bethesda plugins.txt parser/writer (*Plugin.esp = enabled, Plugin.esp = disabled)
std::vector<LoadOrderEntry> ParseBethesdaPluginsTxt(const std::wstring& filePath) {
    std::vector<LoadOrderEntry> out;
    std::string raw;
    if (!ReadUtf8File(filePath, raw)) return out;
    std::istringstream iss(raw);
    std::string line;
    int idx = 0;
    while (std::getline(iss, line)) {
        line = TrimA(line);
        if (line.empty() || line[0] == '#') continue;
        bool en = false;
        if (line[0] == '*') { en = true; line = TrimA(line.substr(1)); }
        if (!line.empty()) out.push_back(LoadOrderEntry{ line, en, ++idx });
    }
    return out;
}

bool WriteBethesdaPluginsTxt(const std::wstring& filePath, const std::vector<LoadOrderEntry>& entries) {
    std::ostringstream oss;
    oss << "# Generated by STRATUM Multi-Engine Adapter\n";
    for (const auto& e : entries) {
        if (e.name.empty()) continue;
        oss << (e.enabled ? "*" : "") << e.name << "\n";
    }
    EnsureDirectoriesW(ParentDirW(filePath));
    return WriteUtf8File(filePath, oss.str());
}

// ==================== ADAPTER 1: FALLOUT 4 (CREATION ENGINE) ====================
class Fallout4Adapter final : public IEngineAdapter {
public:
    std::string Id() const override { return "fallout4"; }
    std::string DisplayName() const override { return "Fallout 4"; }
    std::string ShortTag() const override { return "FO4"; }
    std::string EngineFamily() const override { return "Creation Engine"; }
    std::string Archetype() const override { return "creation"; }
    std::string LoadOrderFormat() const override { return "bethesda_plugins_txt"; }
    std::string ModsMountRelative() const override { return "Data"; }
    uint32_t SteamAppId() const override { return 377160; }
    std::string GogGameId() const override { return "1998527297"; }
    std::string ScriptExtenderName() const override { return "F4SE"; }
    std::vector<std::string> ProcessNames() const override { return { "Fallout4.exe", "f4se_loader.exe" }; }
    std::vector<std::string> CrashParsers() const override { return { "stratum_abort", "buffout4" }; }

    bool ValidateInstallDir(const std::wstring& dir, std::wstring& outMainExe,
                            std::wstring& outPreferredLauncher, bool& outSeFound) const override {
        std::wstring mainExe = dir + L"\\Fallout4.exe";
        if (!FileExistsW(mainExe)) return false;
        outMainExe = mainExe;
        std::wstring se = dir + L"\\f4se_loader.exe";
        outSeFound = FileExistsW(se);
        outPreferredLauncher = outSeFound ? se : mainExe;
        return true;
    }

    std::string BuildStratumProfile(const std::string& profileName, const std::wstring& profileDir,
                                    const std::wstring& gameDir, const std::vector<std::wstring>& initialLayers) const override {
        std::wstring docsRoot = ResolveDocumentsDirW();
        std::wstring la = EnvVarW(L"LOCALAPPDATA");
        std::wstring docsVirt = docsRoot + L"\\My Games\\Fallout4";
        std::wstring appVirt  = la.empty() ? L"C:\\Users\\Public\\AppData\\Local\\Fallout4" : (la + L"\\Fallout4");

        std::ostringstream oss;
        oss << "# STRATUM Multi-Engine Profile (" << profileName << ")\n";
        oss << "# engine=fallout4\n";
        oss << "# game_name=Fallout 4\n\n";
        oss << "[root]\nvirtual=" << WideToUtf8(gameDir) << "\noverwrite=" << WideToUtf8(profileDir + L"\\overwrite\\Root") << "\nisolate=0\n\n";
        oss << "[root]\nvirtual=" << WideToUtf8(gameDir + L"\\Data") << "\noverwrite=" << WideToUtf8(profileDir + L"\\overwrite\\Data")
            << "\nfork_overwrite=" << WideToUtf8(profileDir + L"\\overwrite\\ForkData") << "\nisolate=0\n";
        for (const auto& l : initialLayers) oss << "layer=" << WideToUtf8(l) << "\n";
        oss << "\n[root]\nvirtual=" << WideToUtf8(docsVirt) << "\noverwrite=" << WideToUtf8(profileDir + L"\\profile\\Documents") << "\nisolate=1\n\n";
        oss << "[root]\nvirtual=" << WideToUtf8(appVirt) << "\noverwrite=" << WideToUtf8(profileDir + L"\\profile\\AppData") << "\nisolate=1\n";
        return oss.str();
    }

    std::vector<LoadOrderEntry> ParseLoadOrder(const std::wstring& filePath) const override {
        return ParseBethesdaPluginsTxt(filePath);
    }
    bool WriteLoadOrder(const std::wstring& filePath, const std::vector<LoadOrderEntry>& entries) const override {
        return WriteBethesdaPluginsTxt(filePath, entries);
    }
    std::wstring ProfileLoadOrderPath(const std::wstring& profileDir) const override {
        return profileDir + L"\\profile\\AppData\\plugins.txt";
    }
};

// ==================== ADAPTER 2: SKYRIM SPECIAL EDITION / AE ====================
class SkyrimSEAdapter final : public IEngineAdapter {
public:
    std::string Id() const override { return "skyrimse"; }
    std::string DisplayName() const override { return "Skyrim Special Edition"; }
    std::string ShortTag() const override { return "SSE"; }
    std::string EngineFamily() const override { return "Creation Engine"; }
    std::string Archetype() const override { return "creation"; }
    std::string LoadOrderFormat() const override { return "bethesda_plugins_txt"; }
    std::string ModsMountRelative() const override { return "Data"; }
    uint32_t SteamAppId() const override { return 489830; }
    std::string GogGameId() const override { return "1711230643"; }
    std::string ScriptExtenderName() const override { return "SKSE64"; }
    std::vector<std::string> ProcessNames() const override { return { "SkyrimSE.exe", "skse64_loader.exe" }; }
    std::vector<std::string> CrashParsers() const override { return { "stratum_abort", "crash_logger_sse" }; }

    bool ValidateInstallDir(const std::wstring& dir, std::wstring& outMainExe,
                            std::wstring& outPreferredLauncher, bool& outSeFound) const override {
        std::wstring mainExe = dir + L"\\SkyrimSE.exe";
        if (!FileExistsW(mainExe)) return false;
        outMainExe = mainExe;
        std::wstring se = dir + L"\\skse64_loader.exe";
        outSeFound = FileExistsW(se);
        outPreferredLauncher = outSeFound ? se : mainExe;
        return true;
    }

    std::string BuildStratumProfile(const std::string& profileName, const std::wstring& profileDir,
                                    const std::wstring& gameDir, const std::vector<std::wstring>& initialLayers) const override {
        std::wstring docsRoot = ResolveDocumentsDirW();
        std::wstring la = EnvVarW(L"LOCALAPPDATA");
        std::wstring docsVirt = docsRoot + L"\\My Games\\Skyrim Special Edition";
        std::wstring appVirt  = la.empty() ? L"C:\\Users\\Public\\AppData\\Local\\Skyrim Special Edition" : (la + L"\\Skyrim Special Edition");

        std::ostringstream oss;
        oss << "# STRATUM Multi-Engine Profile (" << profileName << ")\n";
        oss << "# engine=skyrimse\n";
        oss << "# game_name=Skyrim Special Edition\n\n";
        oss << "[root]\nvirtual=" << WideToUtf8(gameDir) << "\noverwrite=" << WideToUtf8(profileDir + L"\\overwrite\\Root") << "\nisolate=0\n\n";
        oss << "[root]\nvirtual=" << WideToUtf8(gameDir + L"\\Data") << "\noverwrite=" << WideToUtf8(profileDir + L"\\overwrite\\Data")
            << "\nfork_overwrite=" << WideToUtf8(profileDir + L"\\overwrite\\ForkData") << "\nisolate=0\n";
        for (const auto& l : initialLayers) oss << "layer=" << WideToUtf8(l) << "\n";
        oss << "\n[root]\nvirtual=" << WideToUtf8(docsVirt) << "\noverwrite=" << WideToUtf8(profileDir + L"\\profile\\Documents") << "\nisolate=1\n\n";
        oss << "[root]\nvirtual=" << WideToUtf8(appVirt) << "\noverwrite=" << WideToUtf8(profileDir + L"\\profile\\AppData") << "\nisolate=1\n";
        return oss.str();
    }

    std::vector<LoadOrderEntry> ParseLoadOrder(const std::wstring& filePath) const override {
        return ParseBethesdaPluginsTxt(filePath);
    }
    bool WriteLoadOrder(const std::wstring& filePath, const std::vector<LoadOrderEntry>& entries) const override {
        return WriteBethesdaPluginsTxt(filePath, entries);
    }
    std::wstring ProfileLoadOrderPath(const std::wstring& profileDir) const override {
        return profileDir + L"\\profile\\AppData\\plugins.txt";
    }
};

// ==================== ADAPTER 3: CYBERPUNK 2077 (REDENGINE 4 — NON-BETHESDA!) ====================
class Cyberpunk2077Adapter final : public IEngineAdapter {
public:
    std::string Id() const override { return "cyberpunk2077"; }
    std::string DisplayName() const override { return "Cyberpunk 2077"; }
    std::string ShortTag() const override { return "CP77"; }
    std::string EngineFamily() const override { return "REDengine 4"; }
    std::string Archetype() const override { return "redengine"; }
    std::string LoadOrderFormat() const override { return "redengine_modlist"; }
    std::string ModsMountRelative() const override { return ""; } // Root-mounted: archive\pc\mod, red4ext\, r6\, bin\x64\plugins
    uint32_t SteamAppId() const override { return 1091500; }
    std::string GogGameId() const override { return "1423049311"; }
    std::string ScriptExtenderName() const override { return "RED4ext"; }
    std::vector<std::string> ProcessNames() const override { return { "Cyberpunk2077.exe" }; }
    std::vector<std::string> CrashParsers() const override { return { "stratum_abort", "red4ext" }; }

    bool ValidateInstallDir(const std::wstring& dir, std::wstring& outMainExe,
                            std::wstring& outPreferredLauncher, bool& outSeFound) const override {
        std::wstring mainExe = dir + L"\\bin\\x64\\Cyberpunk2077.exe";
        if (!FileExistsW(mainExe)) return false;
        outMainExe = mainExe;
        outPreferredLauncher = mainExe;
        outSeFound = FileExistsW(dir + L"\\red4ext\\RED4ext.dll") || FileExistsW(dir + L"\\bin\\x64\\winmm.dll");
        return true;
    }

    std::string BuildStratumProfile(const std::string& profileName, const std::wstring& profileDir,
                                    const std::wstring& gameDir, const std::vector<std::wstring>& initialLayers) const override {
        std::wstring up = EnvVarW(L"USERPROFILE");
        std::wstring la = EnvVarW(L"LOCALAPPDATA");
        std::wstring savesVirt = up.empty() ? L"C:\\Users\\Public\\Saved Games\\CD Projekt Red\\Cyberpunk 2077"
                                            : (up + L"\\Saved Games\\CD Projekt Red\\Cyberpunk 2077");
        std::wstring cfgVirt   = la.empty() ? L"C:\\Users\\Public\\AppData\\Local\\CD Projekt Red\\Cyberpunk 2077"
                                            : (la + L"\\CD Projekt Red\\Cyberpunk 2077");

        std::ostringstream oss;
        oss << "# STRATUM Multi-Engine Profile (" << profileName << ")\n";
        oss << "# engine=cyberpunk2077\n";
        oss << "# game_name=Cyberpunk 2077\n\n";
        // REDengine mounts ALL mod trees (archive\pc\mod, red4ext, r6\scripts, r6\tweaks, bin\x64\plugins) directly over Game Root!
        oss << "[root]\nvirtual=" << WideToUtf8(gameDir) << "\noverwrite=" << WideToUtf8(profileDir + L"\\overwrite\\Root")
            << "\nfork_overwrite=" << WideToUtf8(profileDir + L"\\overwrite\\ForkData") << "\nisolate=0\n";
        for (const auto& l : initialLayers) oss << "layer=" << WideToUtf8(l) << "\n";
        oss << "\n[root]\nvirtual=" << WideToUtf8(savesVirt) << "\noverwrite=" << WideToUtf8(profileDir + L"\\profile\\Documents") << "\nisolate=1\n\n";
        oss << "[root]\nvirtual=" << WideToUtf8(cfgVirt) << "\noverwrite=" << WideToUtf8(profileDir + L"\\profile\\AppData") << "\nisolate=1\n";
        return oss.str();
    }

    // Cyberpunk 2077 REDmod / ArchiveXL modlist.txt: one .archive filename per line (highest priority first)
    std::vector<LoadOrderEntry> ParseLoadOrder(const std::wstring& filePath) const override {
        std::vector<LoadOrderEntry> out;
        std::string raw;
        if (!ReadUtf8File(filePath, raw)) return out;
        std::istringstream iss(raw);
        std::string line;
        int idx = 0;
        while (std::getline(iss, line)) {
            line = TrimA(line);
            if (line.empty()) continue;
            bool en = true;
            if (line[0] == '#') {
                std::string rest = TrimA(line.substr(1));
                if (ToLowerA(rest).ends_with(".archive")) {
                    en = false;
                    line = rest;
                } else continue;
            }
            out.push_back(LoadOrderEntry{ line, en, ++idx });
        }
        return out;
    }

    bool WriteLoadOrder(const std::wstring& filePath, const std::vector<LoadOrderEntry>& entries) const override {
        std::ostringstream oss;
        oss << "# STRATUM REDengine Archive Load Order (highest priority first)\n";
        for (const auto& e : entries) {
            if (e.name.empty()) continue;
            oss << (e.enabled ? "" : "# ") << e.name << "\n";
        }
        EnsureDirectoriesW(ParentDirW(filePath));
        return WriteUtf8File(filePath, oss.str());
    }

    std::wstring ProfileLoadOrderPath(const std::wstring& profileDir) const override {
        return profileDir + L"\\overwrite\\Root\\archive\\pc\\mod\\modlist.txt";
    }
};

// ==================== ADAPTER 4: BALDUR'S GATE 3 (DIVINITY ENGINE 4) ====================
class BaldursGate3Adapter final : public IEngineAdapter {
public:
    std::string Id() const override { return "bg3"; }
    std::string DisplayName() const override { return "Baldur's Gate 3"; }
    std::string ShortTag() const override { return "BG3"; }
    std::string EngineFamily() const override { return "Divinity Engine 4"; }
    std::string Archetype() const override { return "divinity"; }
    std::string LoadOrderFormat() const override { return "bg3_modsettings_lsx"; }
    std::string ModsMountRelative() const override { return "Mods"; }
    uint32_t SteamAppId() const override { return 1086940; }
    std::string GogGameId() const override { return "1456460669"; }
    std::string ScriptExtenderName() const override { return "BG3SE"; }
    std::vector<std::string> ProcessNames() const override { return { "bg3_dx11.exe", "bg3.exe" }; }
    std::vector<std::string> CrashParsers() const override { return { "stratum_abort" }; }

    bool ValidateInstallDir(const std::wstring& dir, std::wstring& outMainExe,
                            std::wstring& outPreferredLauncher, bool& outSeFound) const override {
        std::wstring dx11 = dir + L"\\bin\\bg3_dx11.exe";
        std::wstring vk   = dir + L"\\bin\\bg3.exe";
        if (FileExistsW(dx11)) outMainExe = dx11;
        else if (FileExistsW(vk)) outMainExe = vk;
        else return false;
        outPreferredLauncher = outMainExe;
        outSeFound = FileExistsW(dir + L"\\bin\\DWrite.dll");
        return true;
    }

    std::string BuildStratumProfile(const std::string& profileName, const std::wstring& profileDir,
                                    const std::wstring& gameDir, const std::vector<std::wstring>& initialLayers) const override {
        std::wstring la = EnvVarW(L"LOCALAPPDATA");
        std::wstring larianVirt = la.empty() ? L"C:\\Users\\Public\\AppData\\Local\\Larian Studios\\Baldur's Gate 3"
                                             : (la + L"\\Larian Studios\\Baldur's Gate 3");
        std::ostringstream oss;
        oss << "# STRATUM Multi-Engine Profile (" << profileName << ")\n";
        oss << "# engine=bg3\n";
        oss << "# game_name=Baldur's Gate 3\n\n";
        oss << "[root]\nvirtual=" << WideToUtf8(gameDir) << "\noverwrite=" << WideToUtf8(profileDir + L"\\overwrite\\Root") << "\nisolate=0\n\n";
        oss << "[root]\nvirtual=" << WideToUtf8(larianVirt + L"\\Mods") << "\noverwrite=" << WideToUtf8(profileDir + L"\\overwrite\\Mods")
            << "\nfork_overwrite=" << WideToUtf8(profileDir + L"\\overwrite\\ForkData") << "\nisolate=0\n";
        for (const auto& l : initialLayers) oss << "layer=" << WideToUtf8(l) << "\n";
        oss << "\n[root]\nvirtual=" << WideToUtf8(larianVirt + L"\\PlayerProfiles") << "\noverwrite=" << WideToUtf8(profileDir + L"\\profile\\AppData") << "\nisolate=1\n";
        return oss.str();
    }

    // Parse BG3 modsettings.lsx (<attribute id="Name" ... value="ModName"/> inside <node id="ModuleShortDesc">)
    std::vector<LoadOrderEntry> ParseLoadOrder(const std::wstring& filePath) const override {
        std::vector<LoadOrderEntry> out;
        std::string raw;
        if (!ReadUtf8File(filePath, raw)) return out;
        size_t pos = 0;
        int idx = 0;
        while ((pos = raw.find("id=\"Name\"", pos)) != std::string::npos) {
            size_t vPos = raw.find("value=\"", pos);
            if (vPos == std::string::npos || vPos > pos + 120) { pos += 9; continue; }
            vPos += 7;
            size_t vEnd = raw.find('"', vPos);
            if (vEnd == std::string::npos) break;
            std::string modName = raw.substr(vPos, vEnd - vPos);
            if (!modName.empty()) out.push_back(LoadOrderEntry{ modName, true, ++idx });
            pos = vEnd + 1;
        }
        return out;
    }

    bool WriteLoadOrder(const std::wstring& filePath, const std::vector<LoadOrderEntry>& entries) const override {
        std::ostringstream oss;
        oss << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            << "<save><version major=\"4\" minor=\"0\" revision=\"9\" build=\"331\"/>\n"
            << "<region id=\"ModuleSettings\"><node id=\"root\"><children><node id=\"Mods\"><children>\n";
        for (const auto& e : entries) {
            if (!e.enabled || e.name.empty()) continue;
            oss << "  <node id=\"ModuleShortDesc\"><attribute id=\"Name\" type=\"LSString\" value=\"" << e.name << "\"/></node>\n";
        }
        oss << "</children></node></children></node></region></save>\n";
        EnsureDirectoriesW(ParentDirW(filePath));
        return WriteUtf8File(filePath, oss.str());
    }

    std::wstring ProfileLoadOrderPath(const std::wstring& profileDir) const override {
        return profileDir + L"\\profile\\AppData\\Public\\modsettings.lsx";
    }
};

// ==================== ADAPTER 5: MOUNT & BLADE II: BANNERLORD (TALEWORLDS ENGINE — NATIVE FLAGSHIP!) ====================
std::string ExtractXmlAttrCI(const std::string& tag, const std::string& attrLow) {
    std::string low = ToLowerA(tag);
    size_t p = 0;
    while ((p = low.find(attrLow, p)) != std::string::npos) {
        if (p > 0 && std::isalnum(static_cast<unsigned char>(low[p - 1]))) { p += attrLow.size(); continue; }
        size_t after = p + attrLow.size();
        while (after < low.size() && (low[after] == ' ' || low[after] == '\t')) ++after;
        if (after >= low.size() || low[after] != '=') { p += attrLow.size(); continue; }
        ++after;
        while (after < low.size() && (low[after] == ' ' || low[after] == '\t')) ++after;
        if (after >= tag.size() || (tag[after] != '"' && tag[after] != '\'')) { p += attrLow.size(); continue; }
        char q = tag[after++];
        size_t end = tag.find(q, after);
        if (end == std::string::npos) return {};
        return TrimA(tag.substr(after, end - after));
    }
    return {};
}

int BannerlordCoreTier(const std::string& idLow, bool isOfficial) {
    // Tier 0: Canonical pre-Native BUTR/Harmony loader libraries (strict Bannerlord load order!)
    if (idLow == "bannerlord.harmony")        return 0;
    if (idLow == "bannerlord.butterlib")      return 1;
    if (idLow == "bannerlord.uiextenderex")   return 2;
    if (idLow == "bannerlord.mboptionscreen" || idLow.rfind("mcm.", 0) == 0) return 3;
    // Tier 1: Official TaleWorlds modules
    if (idLow == "native")        return 10;
    if (idLow == "sandboxcore")   return 11;
    if (idLow == "birthanddeath") return 12;
    if (idLow == "custombattle")  return 13;
    if (idLow == "sandbox")       return 14;
    if (idLow == "storymode")     return 15;
    if (idLow == "fastmode")      return 16;
    if (idLow == "navaldic" || idLow == "navaldLC" || idLow == "navaldlc") return 17;
    if (isOfficial)               return 19;
    // Tier 2: Community gameplay & conversion modules
    return 50;
}

} // namespace (temporarily close anonymous namespace to export Bannerlord helpers in stratum::engines)

bool ParseBannerlordSubModuleXml(const std::wstring& subModuleXmlPath, BannerlordModuleMeta& outMeta) {
    outMeta = BannerlordModuleMeta{};
    std::string raw;
    if (!ReadUtf8File(subModuleXmlPath, raw) || raw.empty()) return false;
    outMeta.moduleDir = ParentDirW(subModuleXmlPath);

    std::string low = ToLowerA(raw);
    // Walk XML tags sequentially to extract <Id>, <Name>, <Version>, <Official>, <DependedModule>, <DependedModuleMetadata>
    size_t pos = 0;
    bool inSubModules = false;
    while ((pos = raw.find('<', pos)) != std::string::npos) {
        size_t end = raw.find('>', pos + 1);
        if (end == std::string::npos) break;
        std::string tag = raw.substr(pos + 1, end - pos - 1);
        std::string tagLow = ToLowerA(TrimA(tag));
        pos = end + 1;

        if (tagLow.empty() || tagLow[0] == '?' || tagLow[0] == '!') continue;
        if (tagLow.rfind("submodules", 0) == 0) { inSubModules = true; continue; }
        if (tagLow.rfind("/submodules", 0) == 0) { inSubModules = false; continue; }
        if (inSubModules) continue; // Do not confuse <SubModule><Name> with top-level module <Name>

        auto tagNameStarts = [&](const char* nm) {
            size_t len = std::strlen(nm);
            return tagLow.rfind(nm, 0) == 0 && (tagLow.size() == len || tagLow[len] == ' ' || tagLow[len] == '\t' || tagLow[len] == '\r' || tagLow[len] == '\n' || tagLow[len] == '/');
        };

        if (tagNameStarts("id") && outMeta.id.empty()) {
            outMeta.id = ExtractXmlAttrCI(tag, "value");
        } else if (tagNameStarts("name") && outMeta.name.empty()) {
            outMeta.name = ExtractXmlAttrCI(tag, "value");
        } else if (tagNameStarts("version") && outMeta.version.empty()) {
            outMeta.version = ExtractXmlAttrCI(tag, "value");
        } else if (tagNameStarts("official")) {
            std::string v = ToLowerA(ExtractXmlAttrCI(tag, "value"));
            outMeta.official = (v == "true" || v == "1");
        } else if (tagNameStarts("moduletype")) {
            std::string v = ToLowerA(ExtractXmlAttrCI(tag, "value"));
            if (v == "official" || v == "officialoptional") outMeta.official = true;
        } else if (tagNameStarts("modulecategory")) {
            std::string v = ToLowerA(ExtractXmlAttrCI(tag, "value"));
            if (v == "multiplayer") outMeta.multiplayerOnly = true;
        } else if (tagNameStarts("dependedmodule")) {
            std::string depId = ExtractXmlAttrCI(tag, "id");
            if (!depId.empty()) {
                std::string ord = ToLowerA(ExtractXmlAttrCI(tag, "order"));
                if (ord == "loadafterthis") {
                    outMeta.loadAfterThis.push_back(depId);
                } else {
                    outMeta.dependedModules.push_back(depId);
                }
            }
        }
    }
    return !outMeta.id.empty();
}

std::vector<BannerlordModuleMeta> SortBannerlordModules(const std::vector<BannerlordModuleMeta>& modules) {
    // Deduplicate by lowercase module Id (highest-priority caller entry wins)
    std::vector<BannerlordModuleMeta> uniq;
    std::set<std::string> seen;
    for (const auto& m : modules) {
        if (m.id.empty()) continue;
        if (seen.insert(ToLowerA(m.id)).second) uniq.push_back(m);
    }
    size_t n = uniq.size();
    if (n <= 1) return uniq;

    std::vector<int> tier(n);
    std::vector<std::string> idLow(n);
    for (size_t i = 0; i < n; ++i) {
        idLow[i] = ToLowerA(uniq[i].id);
        tier[i] = BannerlordCoreTier(idLow[i], uniq[i].official);
    }

    auto findIdx = [&](const std::string& depId) -> int {
        std::string dl = ToLowerA(depId);
        for (size_t i = 0; i < n; ++i) if (idLow[i] == dl) return static_cast<int>(i);
        return -1;
    };

    // Build directed dependency DAG: edge u -> v means u MUST load BEFORE v
    std::vector<std::vector<size_t>> adj(n);
    std::vector<int> indeg(n, 0);
    std::set<std::pair<size_t, size_t>> edgeSet;
    auto addEdge = [&](size_t u, size_t v) {
        if (u == v) return;
        // Respect strict canonical tier ordering (never force a community mod before Harmony/Native!)
        if (tier[u] > tier[v] && tier[v] < 50) return;
        if (edgeSet.insert({ u, v }).second) {
            adj[u].push_back(v);
            indeg[v]++;
        }
    };

    for (size_t i = 0; i < n; ++i) {
        for (const auto& dep : uniq[i].dependedModules) {
            int di = findIdx(dep);
            if (di >= 0) addEdge(static_cast<size_t>(di), i);
        }
        for (const auto& afterId : uniq[i].loadAfterThis) {
            int ai = findIdx(afterId);
            if (ai >= 0) addEdge(i, static_cast<size_t>(ai));
        }
        // Implicit rule: all Tier 0 core libs before Native; all official base modules before community mods
        if (tier[i] >= 50) {
            for (size_t j = 0; j < n; ++j) {
                if (tier[j] < 50) addEdge(j, i);
            }
        }
    }

    // Kahn's topological sort with deterministic priority by (tier, original index)
    std::vector<bool> used(n, false);
    std::vector<BannerlordModuleMeta> out;
    out.reserve(n);
    for (size_t step = 0; step < n; ++step) {
        size_t best = n;
        for (size_t i = 0; i < n; ++i) {
            if (used[i] || indeg[i] > 0) continue;
            if (best == n || tier[i] < tier[best] || (tier[i] == tier[best] && i < best)) {
                best = i;
            }
        }
        if (best == n) {
            // Break cycle deterministically by lowest tier then index
            for (size_t i = 0; i < n; ++i) {
                if (used[i]) continue;
                if (best == n || tier[i] < tier[best] || (tier[i] == tier[best] && i < best)) best = i;
            }
        }
        used[best] = true;
        out.push_back(uniq[best]);
        for (size_t v : adj[best]) indeg[v]--;
    }
    return out;
}

namespace {

class BannerlordAdapter final : public IEngineAdapter {
public:
    std::string Id() const override { return "bannerlord"; }
    std::string DisplayName() const override { return "Mount & Blade II: Bannerlord"; }
    std::string ShortTag() const override { return "M&B2"; }
    std::string EngineFamily() const override { return "TaleWorlds Engine"; }
    std::string Archetype() const override { return "taleworlds"; }
    std::string LoadOrderFormat() const override { return "bannerlord_launcher_xml"; }
    std::string ModsMountRelative() const override { return "Modules"; }
    uint32_t SteamAppId() const override { return 261550; }
    std::string GogGameId() const override { return "1802539526"; }
    std::string ScriptExtenderName() const override { return "BLSE"; }
    std::vector<std::string> ProcessNames() const override {
        return {
            "Bannerlord.exe",
            "Bannerlord.Native.exe",
            "Bannerlord.BLSE.Standalone.exe",
            "Bannerlord.BLSE.Launcher.exe",
            "TaleWorlds.MountAndBlade.Launcher.exe"
        };
    }
    std::vector<std::string> CrashParsers() const override { return { "stratum_abort" }; }

    bool ValidateInstallDir(const std::wstring& dir, std::wstring& outMainExe,
                            std::wstring& outPreferredLauncher, bool& outSeFound) const override {
        std::wstring binDir = dir + L"\\bin\\Win64_Shipping_Client";
        std::wstring mainExe = binDir + L"\\Bannerlord.exe";
        std::wstring nativeExe = binDir + L"\\Bannerlord.Native.exe";
        if (FileExistsW(mainExe)) outMainExe = mainExe;
        else if (FileExistsW(nativeExe)) outMainExe = nativeExe;
        else return false;

        std::wstring blseStandalone = binDir + L"\\Bannerlord.BLSE.Standalone.exe";
        std::wstring blseLauncher   = binDir + L"\\Bannerlord.BLSE.Launcher.exe";
        if (FileExistsW(blseStandalone)) {
            outSeFound = true;
            outPreferredLauncher = blseStandalone;
        } else if (FileExistsW(blseLauncher)) {
            outSeFound = true;
            outPreferredLauncher = blseLauncher;
        } else {
            outSeFound = false;
            outPreferredLauncher = outMainExe;
        }
        return true;
    }

    std::string BuildStratumProfile(const std::string& profileName, const std::wstring& profileDir,
                                    const std::wstring& gameDir, const std::vector<std::wstring>& initialLayers) const override {
        std::wstring docsVirt = ResolveDocumentsDirW() + L"\\Mount and Blade II Bannerlord";
        std::wstring progDataVirt = L"C:\\ProgramData\\Mount and Blade II Bannerlord";

        std::ostringstream oss;
        oss << "# STRATUM Multi-Engine Profile (" << profileName << ")\n";
        oss << "# engine=bannerlord\n";
        oss << "# game_name=Mount & Blade II: Bannerlord\n\n";
        oss << "[root]\nvirtual=" << WideToUtf8(gameDir) << "\noverwrite=" << WideToUtf8(profileDir + L"\\overwrite\\Root") << "\nisolate=0\n\n";
        oss << "[root]\nvirtual=" << WideToUtf8(gameDir + L"\\Modules") << "\noverwrite=" << WideToUtf8(profileDir + L"\\overwrite\\Data")
            << "\nfork_overwrite=" << WideToUtf8(profileDir + L"\\overwrite\\ForkData") << "\nisolate=0\n";
        for (const auto& l : initialLayers) oss << "layer=" << WideToUtf8(l) << "\n";
        oss << "\n[root]\nvirtual=" << WideToUtf8(docsVirt) << "\noverwrite=" << WideToUtf8(profileDir + L"\\profile\\Documents") << "\nisolate=1\n\n";
        oss << "[root]\nvirtual=" << WideToUtf8(progDataVirt) << "\noverwrite=" << WideToUtf8(profileDir + L"\\profile\\AppData") << "\nisolate=1\n";
        return oss.str();
    }

    // Parse TaleWorlds LauncherData.xml (<SingleplayerData><ModDatas><UserModData><Id>...</Id><IsSelected>true</IsSelected></UserModData>)
    std::vector<LoadOrderEntry> ParseLoadOrder(const std::wstring& filePath) const override {
        std::vector<LoadOrderEntry> out;
        std::string raw;
        if (!ReadUtf8File(filePath, raw)) return out;

        size_t spPos = raw.find("<SingleplayerData>");
        size_t spEnd = raw.find("</SingleplayerData>");
        std::string region = (spPos != std::string::npos && spEnd != std::string::npos && spEnd > spPos)
            ? raw.substr(spPos, spEnd - spPos)
            : raw;

        size_t pos = 0;
        int idx = 0;
        while ((pos = region.find("<UserModData>", pos)) != std::string::npos) {
            size_t end = region.find("</UserModData>", pos);
            if (end == std::string::npos) break;
            std::string block = region.substr(pos, end - pos);
            pos = end + 14;

            auto extractTag = [&](const std::string& t) -> std::string {
                std::string open = "<" + t + ">";
                std::string close = "</" + t + ">";
                size_t a = block.find(open);
                size_t b = block.find(close);
                if (a == std::string::npos || b == std::string::npos || b <= a + open.size()) return {};
                return TrimA(block.substr(a + open.size(), b - (a + open.size())));
            };

            std::string id = extractTag("Id");
            std::string sel = ToLowerA(extractTag("IsSelected"));
            if (!id.empty()) {
                out.push_back(LoadOrderEntry{ id, (sel == "true" || sel == "1"), ++idx });
            }
        }
        return out;
    }

    bool WriteLoadOrder(const std::wstring& filePath, const std::vector<LoadOrderEntry>& entries) const override {
        std::ostringstream oss;
        oss << "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
            << "<UserData xmlns:xsd=\"http://www.w3.org/2001/XMLSchema\" xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\">\n"
            << "  <GameType>Singleplayer</GameType>\n"
            << "  <SingleplayerData>\n"
            << "    <ModDatas>\n";
        for (const auto& e : entries) {
            if (e.name.empty()) continue;
            oss << "      <UserModData>\n"
                << "        <Id>" << e.name << "</Id>\n"
                << "        <IsSelected>" << (e.enabled ? "true" : "false") << "</IsSelected>\n"
                << "      </UserModData>\n";
        }
        oss << "    </ModDatas>\n"
            << "  </SingleplayerData>\n"
            << "  <MultiplayerData>\n"
            << "    <ModDatas />\n"
            << "  </MultiplayerData>\n"
            << "</UserData>\n";
        EnsureDirectoriesW(ParentDirW(filePath));
        return WriteUtf8File(filePath, oss.str());
    }

    std::wstring ProfileLoadOrderPath(const std::wstring& profileDir) const override {
        return profileDir + L"\\profile\\Documents\\Configs\\LauncherData.xml";
    }
};

// ==================== DATA-DRIVEN JSON CATALOG v2 ADAPTER (EXTENSIBLE TO 50-300+ GAMES ACROSS 12 ARCHETYPES!) ====================
struct JsonEngineDef {
    std::string id, displayName, shortTag, engineFamily, archetype, tweakProfile, gogGameId;
    std::string mainExeRel, altExeRel, seExeRel, scriptExtenderName;
    std::string modsMountRel, loadOrderFormat, docsVirtSuffix, appDataVirtSuffix, roamingVirtSuffix, localLowVirtSuffix;
    uint32_t steamAppId = 0;
    std::vector<std::string> crashParsers;
    std::vector<EngineToolHint> tools;
};

static std::string InferArchetypeFromFamily(const std::string& fam, const std::string& loFmt) {
    std::string low = ToLowerA(fam);
    if (loFmt == "bethesda_plugins_txt" || low.find("creation") != std::string::npos || low.find("gamebryo") != std::string::npos) return "creation";
    if (loFmt == "ue_paks" || low.find("unreal") != std::string::npos) return "unreal";
    if (low.find("unity") != std::string::npos || low.find("bepinex") != std::string::npos) return "unity";
    if (low.find("redengine") != std::string::npos) return "redengine";
    if (low.find("re engine") != std::string::npos) return "re_engine";
    if (low.find("divinity") != std::string::npos || low.find("larian") != std::string::npos) return "divinity";
    if (low.find("taleworlds") != std::string::npos) return "taleworlds";
    if (low.find("fromsoftware") != std::string::npos) return "fromsoftware";
    if (low.find("clausewitz") != std::string::npos || low.find("paradox") != std::string::npos) return "paradox";
    if (low.find("cryengine") != std::string::npos) return "cryengine";
    if (low.find("monogame") != std::string::npos || low.find("xna") != std::string::npos) return "monogame";
    return "generic";
}

class GenericJsonEngineAdapter final : public IEngineAdapter {
public:
    explicit GenericJsonEngineAdapter(JsonEngineDef def) : def_(std::move(def)) {}

    std::string Id() const override { return def_.id; }
    std::string DisplayName() const override { return def_.displayName; }
    std::string ShortTag() const override { return def_.shortTag; }
    std::string EngineFamily() const override { return def_.engineFamily; }
    std::string Archetype() const override {
        return !def_.archetype.empty() ? def_.archetype : InferArchetypeFromFamily(def_.engineFamily, def_.loadOrderFormat);
    }
    std::string TweakProfile() const override {
        return !def_.tweakProfile.empty() ? def_.tweakProfile : Archetype();
    }
    std::vector<EngineToolHint> KnownTools() const override {
        auto out = DefaultToolsForArchetype(Archetype());
        for (const auto& t : def_.tools) out.push_back(t);
        return out;
    }
    std::string LoadOrderFormat() const override { return def_.loadOrderFormat; }
    std::string ModsMountRelative() const override { return def_.modsMountRel; }
    uint32_t SteamAppId() const override { return def_.steamAppId; }
    std::string GogGameId() const override { return def_.gogGameId; }
    std::string ScriptExtenderName() const override { return def_.scriptExtenderName; }
    std::vector<std::string> ProcessNames() const override {
        auto baseOf = [](const std::string& r) {
            size_t p = r.find_last_of("\\/");
            return p == std::string::npos ? r : r.substr(p + 1);
        };
        std::vector<std::string> out;
        if (!def_.mainExeRel.empty()) out.push_back(baseOf(def_.mainExeRel));
        if (!def_.altExeRel.empty())  out.push_back(baseOf(def_.altExeRel));
        if (!def_.seExeRel.empty())   out.push_back(baseOf(def_.seExeRel));
        return out;
    }
    std::vector<std::string> CrashParsers() const override { return def_.crashParsers; }

    bool ValidateInstallDir(const std::wstring& dir, std::wstring& outMainExe,
                            std::wstring& outPreferredLauncher, bool& outSeFound) const override {
        std::wstring mainCand = dir + L"\\" + Utf8ToWide(def_.mainExeRel);
        if (FileExistsW(mainCand)) {
            outMainExe = mainCand;
        } else if (!def_.altExeRel.empty() && FileExistsW(dir + L"\\" + Utf8ToWide(def_.altExeRel))) {
            outMainExe = dir + L"\\" + Utf8ToWide(def_.altExeRel);
        } else {
            return false;
        }
        outSeFound = false;
        outPreferredLauncher = outMainExe;
        if (!def_.seExeRel.empty()) {
            std::wstring seCand = dir + L"\\" + Utf8ToWide(def_.seExeRel);
            if (FileExistsW(seCand)) {
                outSeFound = true;
                outPreferredLauncher = seCand;
            }
        }
        return true;
    }

    std::string BuildStratumProfile(const std::string& profileName, const std::wstring& profileDir,
                                    const std::wstring& gameDir, const std::vector<std::wstring>& initialLayers) const override {
        std::wstring up = EnvVarW(L"USERPROFILE");
        std::wstring la = EnvVarW(L"LOCALAPPDATA");
        std::wstring ro = EnvVarW(L"APPDATA");
        std::wstring modsVirt = def_.modsMountRel.empty() ? gameDir : (gameDir + L"\\" + Utf8ToWide(def_.modsMountRel));

        std::ostringstream oss;
        oss << "# STRATUM Multi-Engine Profile (" << profileName << ")\n";
        oss << "# engine=" << def_.id << "\n";
        oss << "# archetype=" << Archetype() << "\n";
        oss << "# game_name=" << def_.displayName << "\n\n";
        if (!def_.modsMountRel.empty()) {
            oss << "[root]\nvirtual=" << WideToUtf8(gameDir) << "\noverwrite=" << WideToUtf8(profileDir + L"\\overwrite\\Root") << "\nisolate=0\n\n";
        }
        oss << "[root]\nvirtual=" << WideToUtf8(modsVirt) << "\noverwrite=" << WideToUtf8(profileDir + L"\\overwrite\\Data")
            << "\nfork_overwrite=" << WideToUtf8(profileDir + L"\\overwrite\\ForkData") << "\nisolate=0\n";
        for (const auto& l : initialLayers) oss << "layer=" << WideToUtf8(l) << "\n";
        oss << "\n";
        if (!def_.docsVirtSuffix.empty() && !up.empty()) {
            std::wstring docsVirt;
            std::string sufLow = ToLowerA(def_.docsVirtSuffix);
            if (sufLow.rfind("documents\\", 0) == 0 || sufLow.rfind("documents/", 0) == 0) {
                docsVirt = ResolveDocumentsDirW() + L"\\" + Utf8ToWide(def_.docsVirtSuffix.substr(10));
            } else {
                docsVirt = up + L"\\" + Utf8ToWide(def_.docsVirtSuffix);
            }
            oss << "[root]\nvirtual=" << WideToUtf8(docsVirt)
                << "\noverwrite=" << WideToUtf8(profileDir + L"\\profile\\Documents") << "\nisolate=1\n\n";
        }
        if (!def_.appDataVirtSuffix.empty() && !la.empty()) {
            oss << "[root]\nvirtual=" << WideToUtf8(la + L"\\" + Utf8ToWide(def_.appDataVirtSuffix))
                << "\noverwrite=" << WideToUtf8(profileDir + L"\\profile\\AppData") << "\nisolate=1\n\n";
        }
        if (!def_.roamingVirtSuffix.empty() && !ro.empty()) {
            oss << "[root]\nvirtual=" << WideToUtf8(ro + L"\\" + Utf8ToWide(def_.roamingVirtSuffix))
                << "\noverwrite=" << WideToUtf8(profileDir + L"\\profile\\Roaming") << "\nisolate=1\n\n";
        }
        if (!def_.localLowVirtSuffix.empty() && !up.empty()) {
            oss << "[root]\nvirtual=" << WideToUtf8(up + L"\\AppData\\LocalLow\\" + Utf8ToWide(def_.localLowVirtSuffix))
                << "\noverwrite=" << WideToUtf8(profileDir + L"\\profile\\LocalLow") << "\nisolate=1\n\n";
        }
        return oss.str();
    }

    std::vector<LoadOrderEntry> ParseLoadOrder(const std::wstring& filePath) const override {
        if (def_.loadOrderFormat == "bethesda_plugins_txt") return ParseBethesdaPluginsTxt(filePath);
        std::vector<LoadOrderEntry> out;
        std::string raw;
        if (!ReadUtf8File(filePath, raw)) return out;
        std::istringstream iss(raw);
        std::string line;
        int idx = 0;
        while (std::getline(iss, line)) {
            line = TrimA(line);
            if (line.empty() || line[0] == '#') continue;
            out.push_back(LoadOrderEntry{ line, true, ++idx });
        }
        return out;
    }

    bool WriteLoadOrder(const std::wstring& filePath, const std::vector<LoadOrderEntry>& entries) const override {
        if (def_.loadOrderFormat == "bethesda_plugins_txt") return WriteBethesdaPluginsTxt(filePath, entries);
        std::ostringstream oss;
        oss << "# STRATUM Load Order (" << def_.displayName << ")\n";
        for (const auto& e : entries) {
            if (!e.name.empty()) oss << (e.enabled ? "" : "# ") << e.name << "\n";
        }
        EnsureDirectoriesW(ParentDirW(filePath));
        return WriteUtf8File(filePath, oss.str());
    }

    std::wstring ProfileLoadOrderPath(const std::wstring& profileDir) const override {
        if (def_.loadOrderFormat == "bethesda_plugins_txt") return profileDir + L"\\profile\\AppData\\plugins.txt";
        return profileDir + L"\\profile\\AppData\\loadorder.txt";
    }

private:
    JsonEngineDef def_;
};

std::vector<JsonEngineDef> LoadCatalogDefs(const std::wstring& workspaceRoot) {
    std::vector<JsonEngineDef> out;
    if (workspaceRoot.empty()) return out;
    std::string raw;
    JsonValue j;
    std::string err;
    if (!ReadUtf8File(workspaceRoot + L"\\engines\\catalog.json", raw) || !ParseJson(raw, j, err) || !j.isObject()) {
        return out;
    }
    auto* arr = j.get("engines");
    if (!arr || !arr->isArray()) return out;
    for (const auto& item : arr->asArray()) {
        if (!item.isObject()) continue;
        auto gs = [&](const char* k) -> std::string {
            auto* v = item.get(k);
            return (v && v->isString()) ? v->asString() : "";
        };
        JsonEngineDef d;
        d.id                 = gs("id");
        d.displayName        = gs("displayName");
        d.shortTag           = gs("shortTag");
        d.engineFamily       = gs("engineFamily");
        d.archetype          = gs("archetype");
        d.tweakProfile       = gs("tweakProfile");
        d.gogGameId          = gs("gogGameId");
        d.mainExeRel         = gs("mainExeRel");
        d.altExeRel          = gs("altExeRel");
        d.seExeRel           = gs("seExeRel");
        d.scriptExtenderName = gs("scriptExtenderName");
        d.modsMountRel       = gs("modsMountRel");
        d.loadOrderFormat    = gs("loadOrderFormat");
        d.docsVirtSuffix     = gs("docsVirtSuffix");
        d.appDataVirtSuffix  = gs("appDataVirtSuffix");
        d.roamingVirtSuffix  = gs("roamingVirtSuffix");
        d.localLowVirtSuffix = gs("localLowVirtSuffix");
        if (auto* v = item.get("steamAppId")) d.steamAppId = static_cast<uint32_t>(v->asUint64());
        if (auto* cp = item.get("crashParsers"); cp && cp->isArray()) {
            for (const auto& x : cp->asArray()) if (x.isString()) d.crashParsers.push_back(x.asString());
        }
        if (auto* ts = item.get("tools"); ts && ts->isArray()) {
            for (const auto& t : ts->asArray()) {
                if (!t.isObject()) continue;
                EngineToolHint th;
                if (auto* v = t.get("exe"))      th.exeLow      = ToLowerA(v->asString());
                if (auto* v = t.get("name"))     th.displayName = v->asString();
                if (auto* v = t.get("category")) th.category    = v->asString();
                if (auto* v = t.get("args"))     th.defaultArgs = v->asString();
                if (!th.exeLow.empty() && !th.displayName.empty()) d.tools.push_back(std::move(th));
            }
        }
        if (!d.id.empty() && !d.mainExeRel.empty()) out.push_back(std::move(d));
    }
    return out;
}

} // namespace

std::vector<EngineToolHint> DefaultToolsForArchetype(const std::string& archetype) {
    std::string a = ToLowerA(archetype);
    if (a == "creation") {
        return {
            { "fo4edit.exe",                           "FO4Edit",                  "xEdit",     "" },
            { "fo4edit64.exe",                         "FO4Edit (64-bit)",         "xEdit",     "" },
            { "sseedit.exe",                           "SSEEdit",                  "xEdit",     "" },
            { "sseedit64.exe",                         "SSEEdit (64-bit)",         "xEdit",     "" },
            { "xtesedit64.exe",                        "xTESEdit (64-bit)",        "xEdit",     "" },
            { "xedit64.exe",                           "xEdit (64-bit)",           "xEdit",     "" },
            { "sf1edit64.exe",                         "SF1Edit (64-bit)",         "xEdit",     "" },
            { "fnvedit.exe",                           "FNVEdit",                  "xEdit",     "" },
            { "fo3edit.exe",                           "FO3Edit",                  "xEdit",     "" },
            { "tes4edit.exe",                          "TES4Edit",                 "xEdit",     "" },
            { "bodyslide x64.exe",                     "BodySlide x64",            "BodySlide", "" },
            { "bodyslide.exe",                         "BodySlide",                "BodySlide", "" },
            { "outfitstudio x64.exe",                  "Outfit Studio x64",        "BodySlide", "" },
            { "pandora behaviour engine+.exe",         "Pandora Behaviour Engine+","Animation", "" },
            { "nemesis unlimited behavior engine.exe", "Nemesis Behavior Engine",  "Animation", "" },
            { "dyndolodx64.exe",                       "DynDOLOD x64",             "LOD",       "" },
            { "texgenx64.exe",                         "TexGen x64",               "LOD",       "" },
            { "xlodgenx64.exe",                        "xLODGen x64",              "LOD",       "" },
            { "sselodgenx64.exe",                      "SSELODGen x64",            "LOD",       "" },
            { "synthesis.exe",                         "Synthesis Patcher",        "Patcher",   "" },
            { "creationkit.exe",                       "Creation Kit",             "Official",  "" },
            { "wrye bash.exe",                         "Wrye Bash",                "Utility",   "" },
            { "bethini.exe",                           "BethINI",                  "Config",    "" }
        };
    }
    if (a == "redengine") {
        return {
            { "wolvenkit.exe",           "WolvenKit",             "Modding",      "" },
            { "wolvenkit.cli.exe",       "WolvenKit CLI",         "Modding",      "" },
            { "redmod.exe",              "REDmod CLI",            "Official",     "" },
            { "witcherscriptmerger.exe", "Witcher Script Merger", "ScriptMerger", "" },
            { "witcher3modmanager.exe",  "Witcher 3 Mod Manager", "Utility",      "" }
        };
    }
    if (a == "unreal") {
        return {
            { "fmodel.exe",     "FModel Asset Viewer", "Assets",  "" },
            { "unrealpak.exe",  "UnrealPak CLI",       "Packer",  "" },
            { "repak.exe",      "repak CLI",           "Packer",  "" }
        };
    }
    if (a == "unity") {
        return {
            { "unitymodmanager.exe", "Unity Mod Manager", "Loader",  "" },
            { "rimpy.exe",           "RimPy Mod Manager", "Utility", "" },
            { "rimsort.exe",         "RimSort",           "Utility", "" }
        };
    }
    if (a == "divinity") {
        return {
            { "bg3modmanager.exe", "BG3 Mod Manager", "Utility", "" },
            { "converterapp.exe",  "LSLib Converter", "Packer",  "" }
        };
    }
    if (a == "re_engine") {
        return {
            { "modmanager.exe", "Fluffy Mod Manager", "Utility", "" }
        };
    }
    if (a == "fromsoftware") {
        return {
            { "modengine2_launcher.exe", "ModEngine 2",  "Loader",  "" },
            { "smithbox.exe",            "Smithbox",     "Editor",  "" },
            { "dsmapstudio.exe",         "DSMapStudio",  "Editor",  "" },
            { "uxm.exe",                 "UXM Unpacker", "Packer",  "" }
        };
    }
    if (a == "taleworlds") {
        return {
            { "bannerlord.blse.launcherex.exe", "BLSE LauncherEx", "Loader", "" },
            { "butrloader.exe",                 "BUTRLoader",      "Loader", "" }
        };
    }
    return {};
}

std::vector<EngineToolHint> IEngineAdapter::KnownTools() const {
    return DefaultToolsForArchetype(Archetype());
}

std::vector<std::unique_ptr<IEngineAdapter>> CreateAllAdapters(const std::wstring& workspaceRoot) {
    std::vector<std::unique_ptr<IEngineAdapter>> v;
    v.push_back(std::make_unique<Fallout4Adapter>());
    v.push_back(std::make_unique<SkyrimSEAdapter>());
    v.push_back(std::make_unique<Cyberpunk2077Adapter>());
    v.push_back(std::make_unique<BaldursGate3Adapter>());
    v.push_back(std::make_unique<BannerlordAdapter>());

    std::set<std::string> nativeIds = { "fallout4", "skyrimse", "cyberpunk2077", "bg3", "bannerlord" };
    for (auto& def : LoadCatalogDefs(workspaceRoot)) {
        if (!nativeIds.count(ToLowerA(def.id))) {
            v.push_back(std::make_unique<GenericJsonEngineAdapter>(std::move(def)));
        }
    }
    return v;
}

std::unique_ptr<IEngineAdapter> CreateAdapterById(const std::string& engineId, const std::wstring& workspaceRoot) {
    std::string low = ToLowerA(engineId);
    if (low == "fallout4" || low == "fo4")       return std::make_unique<Fallout4Adapter>();
    if (low == "skyrimse" || low == "sse")       return std::make_unique<SkyrimSEAdapter>();
    if (low == "cyberpunk2077" || low == "cp77") return std::make_unique<Cyberpunk2077Adapter>();
    if (low == "bg3" || low == "baldursgate3")   return std::make_unique<BaldursGate3Adapter>();
    if (low == "bannerlord" || low == "m&b2" || low == "mountandblade2bannerlord") return std::make_unique<BannerlordAdapter>();
    for (auto& def : LoadCatalogDefs(workspaceRoot)) {
        if (ToLowerA(def.id) == low || ToLowerA(def.shortTag) == low) {
            return std::make_unique<GenericJsonEngineAdapter>(std::move(def));
        }
    }
    return std::make_unique<Fallout4Adapter>();
}

std::string InferEngineIdFromVirtualPath(const std::string& virtualRootUtf8) {
    std::string low = ToLowerA(virtualRootUtf8);
    if (low.find("cyberpunk 2077") != std::string::npos || low.find("cyberpunk2077") != std::string::npos) return "cyberpunk2077";
    if (low.find("skyrim") != std::string::npos) return "skyrimse";
    if (low.find("baldur") != std::string::npos || low.find("larian") != std::string::npos) return "bg3";
    if (low.find("starfield") != std::string::npos) return "starfield";
    if (low.find("stalker2") != std::string::npos || low.find("stalker 2") != std::string::npos) return "stalker2";
    if (low.find("witcher 3") != std::string::npos) return "witcher3";
    if (low.find("new vegas") != std::string::npos || low.find("falloutnv") != std::string::npos) return "falloutnv";
    if (low.find("stardew") != std::string::npos) return "stardewvalley";
    if (low.find("bannerlord") != std::string::npos) return "bannerlord";
    if (low.find("oblivion") != std::string::npos) return "oblivionremastered";
    return "fallout4";
}

std::vector<std::wstring> DiscoverSteamLibraryRoots(const std::wstring& overrideSteamRoot) {
    std::vector<std::wstring> roots;
    std::set<std::wstring> seen;
    auto addRoot = [&](const std::wstring& r) {
        if (r.empty()) return;
        std::wstring clean = r;
        for (wchar_t& c : clean) if (c == L'/') c = L'\\';
        while (clean.size() > 3 && clean.back() == L'\\') clean.pop_back();
        if (!DirExistsW(clean)) return;
        if (seen.insert(ToLowerW(clean)).second) roots.push_back(clean);
    };

    std::vector<std::wstring> steamBases;
    if (!overrideSteamRoot.empty()) {
        steamBases.push_back(overrideSteamRoot);
    } else {
        std::wstring regPath;
        if (ReadRegStringW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", regPath)) steamBases.push_back(regPath);
        if (ReadRegStringW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Valve\\Steam", L"InstallPath", regPath)) steamBases.push_back(regPath);
        steamBases.push_back(L"C:\\Program Files (x86)\\Steam");
        steamBases.push_back(L"C:\\Program Files\\Steam");
        steamBases.push_back(L"D:\\Steam");
        steamBases.push_back(L"D:\\SteamLibrary");
        steamBases.push_back(L"E:\\SteamLibrary");
    }

    for (const auto& base : steamBases) {
        addRoot(base);
        // Parse steamapps\libraryfolders.vdf to discover ALL Steam library folders across drives!
        std::string vdfRaw;
        if (ReadUtf8File(base + L"\\steamapps\\libraryfolders.vdf", vdfRaw) ||
            ReadUtf8File(base + L"\\config\\libraryfolders.vdf", vdfRaw)) {
            auto kvs = ParseVdfKeyValues(vdfRaw);
            for (const auto& kv : kvs) {
                if (kv.first == "path") {
                    addRoot(Utf8ToWide(UnescapeVdfPath(kv.second)));
                }
            }
        }
    }
    return roots;
}

bool FindSteamGameByAppId(uint32_t appId, const std::vector<std::wstring>& steamLibs, std::wstring& outInstallDir) {
    if (appId == 0) return false;
    std::wstring acfName = L"appmanifest_" + std::to_wstring(appId) + L".acf";
    for (const auto& lib : steamLibs) {
        std::wstring acfPath = lib + L"\\steamapps\\" + acfName;
        std::string raw;
        if (!ReadUtf8File(acfPath, raw)) continue;
        auto kvs = ParseVdfKeyValues(raw);
        for (const auto& kv : kvs) {
            if (kv.first == "installdir" && !kv.second.empty()) {
                std::wstring cand = lib + L"\\steamapps\\common\\" + Utf8ToWide(kv.second);
                if (DirExistsW(cand)) {
                    outInstallDir = cand;
                    return true;
                }
            }
        }
    }
    return false;
}

bool FindGogGameById(const std::string& gogId, std::wstring& outInstallDir) {
    if (gogId.empty()) return false;
    std::wstring subKey = L"SOFTWARE\\GOG.com\\Games\\" + Utf8ToWide(gogId);
    std::wstring p;
    if (ReadRegStringW(HKEY_LOCAL_MACHINE, subKey.c_str(), L"path", p) && DirExistsW(p)) {
        outInstallDir = p;
        return true;
    }
    return false;
}

bool FindEpicGameByAdapter(const IEngineAdapter& adapter, std::wstring& outInstallDir) {
    std::wstring manifestsDir = L"C:\\ProgramData\\Epic\\EpicGamesLauncher\\Data\\Manifests";
    if (!DirExistsW(manifestsDir)) return false;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((manifestsDir + L"\\*.item").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::string raw, err;
        JsonValue j;
        if (!ReadUtf8File(manifestsDir + L"\\" + fd.cFileName, raw) || !ParseJson(raw, j, err) || !j.isObject()) continue;
        auto* loc = j.get("InstallLocation");
        if (!loc || !loc->isString() || loc->asString().empty()) continue;
        std::wstring cand = Utf8ToWide(loc->asString());
        while (cand.size() > 3 && (cand.back() == L'\\' || cand.back() == L'/')) cand.pop_back();
        if (!DirExistsW(cand)) continue;
        std::wstring mainExe, prefLauncher;
        bool seFound = false;
        if (adapter.ValidateInstallDir(cand, mainExe, prefLauncher, seFound)) {
            outInstallDir = cand;
            found = true;
            break;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return found;
}

std::wstring ResolveProfilesRoot(const std::wstring& workspaceRoot) {
    std::wstring defRoot = workspaceRoot + L"\\profiles";
    if (workspaceRoot.empty()) return defRoot;
    std::string raw, err;
    JsonValue j;
    if (!ReadUtf8File(workspaceRoot + L"\\stratum.settings.json", raw) || !ParseJson(raw, j, err) || !j.isObject()) {
        return defRoot;
    }
    if (auto* v = j.get("profilesDir"); v && v->isString()) {
        std::string p = TrimA(v->asString());
        while (p.size() > 3 && (p.back() == '\\' || p.back() == '/')) p.pop_back();
        if (!p.empty()) return Utf8ToWide(p);
    }
    return defRoot;
}

std::map<std::string, std::wstring> LoadCustomGamePaths(const std::wstring& workspaceRoot) {
    std::map<std::string, std::wstring> out;
    if (workspaceRoot.empty()) return out;
    std::string raw, err;
    JsonValue j;
    if (!ReadUtf8File(workspaceRoot + L"\\stratum.settings.json", raw) || !ParseJson(raw, j, err) || !j.isObject()) {
        return out;
    }
    if (auto* m = j.get("customGamePaths"); m && m->isObject()) {
        for (const auto& [k, v] : m->asObject()) {
            if (!v.isString()) continue;
            std::string p = TrimA(v.asString());
            while (p.size() > 3 && (p.back() == '\\' || p.back() == '/')) p.pop_back();
            if (!p.empty()) out[ToLowerA(k)] = Utf8ToWide(p);
        }
    }
    return out;
}

std::string ReadPeFileVersion(const std::wstring& exePath) {
    DWORD handle = 0;
    DWORD sz = GetFileVersionInfoSizeW(exePath.c_str(), &handle);
    if (sz == 0) return {};
    std::vector<uint8_t> buf(sz);
    if (!GetFileVersionInfoW(exePath.c_str(), 0, sz, buf.data())) return {};
    VS_FIXEDFILEINFO* ffi = nullptr;
    UINT len = 0;
    if (!VerQueryValueW(buf.data(), L"\\", reinterpret_cast<void**>(&ffi), &len) || !ffi || len < sizeof(VS_FIXEDFILEINFO)) {
        return {};
    }
    char out[64];
    std::snprintf(out, sizeof(out), "%u.%u.%u.%u",
                  static_cast<unsigned>(HIWORD(ffi->dwFileVersionMS)),
                  static_cast<unsigned>(LOWORD(ffi->dwFileVersionMS)),
                  static_cast<unsigned>(HIWORD(ffi->dwFileVersionLS)),
                  static_cast<unsigned>(LOWORD(ffi->dwFileVersionLS)));
    return out;
}

std::string ReadPeProductVersion(const std::wstring& exePath) {
    DWORD handle = 0;
    DWORD sz = GetFileVersionInfoSizeW(exePath.c_str(), &handle);
    if (sz == 0) return {};
    std::vector<uint8_t> buf(sz);
    if (!GetFileVersionInfoW(exePath.c_str(), 0, sz, buf.data())) return {};

    auto queryStr = [&](const std::wstring& subBlock) -> std::string {
        wchar_t* val = nullptr;
        UINT len = 0;
        if (VerQueryValueW(buf.data(), subBlock.c_str(), reinterpret_cast<void**>(&val), &len) && val && len > 0) {
            std::wstring ws(val);
            std::string s = TrimA(WideToUtf8(ws));
            if (!s.empty()) return s;
        }
        return {};
    };

    struct LangCp { WORD lang; WORD cp; };
    LangCp* trans = nullptr;
    UINT transLen = 0;
    if (VerQueryValueW(buf.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&trans), &transLen) &&
        trans && transLen >= sizeof(LangCp)) {
        wchar_t blk[128];
        std::swprintf(blk, 128, L"\\StringFileInfo\\%04x%04x\\ProductVersion", trans[0].lang, trans[0].cp);
        std::string s = queryStr(blk);
        if (!s.empty()) return s;
    }
    std::string fallback = queryStr(L"\\StringFileInfo\\040904b0\\ProductVersion");
    if (!fallback.empty()) return fallback;
    fallback = queryStr(L"\\StringFileInfo\\040904e4\\ProductVersion");
    if (!fallback.empty()) return fallback;

    VS_FIXEDFILEINFO* ffi = nullptr;
    UINT len = 0;
    if (VerQueryValueW(buf.data(), L"\\", reinterpret_cast<void**>(&ffi), &len) && ffi && len >= sizeof(VS_FIXEDFILEINFO)) {
        char out[64];
        std::snprintf(out, sizeof(out), "%u.%u.%u.%u",
                      static_cast<unsigned>(HIWORD(ffi->dwProductVersionMS)),
                      static_cast<unsigned>(LOWORD(ffi->dwProductVersionMS)),
                      static_cast<unsigned>(HIWORD(ffi->dwProductVersionLS)),
                      static_cast<unsigned>(LOWORD(ffi->dwProductVersionLS)));
        return out;
    }
    return {};
}

std::string DetectSemanticGameVersion(const std::string& engineId, const std::wstring& gameDir, const std::wstring& mainExe) {
    std::string low = ToLowerA(engineId);
    if (low == "cyberpunk2077") {
        std::string pv = ReadPeProductVersion(mainExe);
        if (!pv.empty()) return pv;
    }
    if (low == "bannerlord" && !gameDir.empty()) {
        // Bannerlord stores its real release version in bin\Win64_Shipping_Client\Version.xml or Modules\Native\SubModule.xml (e.g. Value="v1.5.7")
        std::string xml;
        if (ReadUtf8File(gameDir + L"\\bin\\Win64_Shipping_Client\\Version.xml", xml) ||
            ReadUtf8File(gameDir + L"\\Modules\\Native\\Version.xml", xml) ||
            ReadUtf8File(gameDir + L"\\Modules\\Native\\SubModule.xml", xml)) {
            std::string xmlLow = ToLowerA(xml);
            size_t vp = xmlLow.find("value=\"");
            while (vp != std::string::npos) {
                size_t start = vp + 7;
                size_t end = xml.find('"', start);
                if (end != std::string::npos && end > start) {
                    std::string tok = TrimA(xml.substr(start, end - start));
                    if (!tok.empty() && (tok[0] == 'v' || tok[0] == 'V' || tok[0] == 'e' || tok[0] == 'E')) {
                        tok.erase(tok.begin());
                    }
                    if (tok.size() >= 3 && std::isdigit(static_cast<unsigned char>(tok[0])) && tok.find('.') != std::string::npos) {
                        return tok;
                    }
                }
                vp = xmlLow.find("value=\"", vp + 7);
            }
        }
    }
    std::string fv = ReadPeFileVersion(mainExe);
    if (!fv.empty()) return fv;
    return ReadPeProductVersion(mainExe);
}

std::vector<DetectedGameInfo> DiscoverAllGames(const std::wstring& workspaceRoot, const std::wstring& overrideSteamRoot) {
    auto adapters = CreateAllAdapters(workspaceRoot);
    auto steamLibs = DiscoverSteamLibraryRoots(overrideSteamRoot);
    auto customPaths = overrideSteamRoot.empty() ? LoadCustomGamePaths(workspaceRoot) : std::map<std::string, std::wstring>{};
    std::vector<DetectedGameInfo> out;

    auto classifyStore = [](const std::wstring& dir) -> std::string {
        WIN32_FIND_DATAW fd{};
        HANDLE hg = FindFirstFileW(ToLongPathW(dir + L"\\goggame-*.info").c_str(), &fd);
        if (hg != INVALID_HANDLE_VALUE) { FindClose(hg); return "GOG"; }
        if (DirExistsW(dir + L"\\.egstore")) return "Epic";
        std::wstring low = ToLowerW(dir);
        if (low.find(L"steamapps\\common") != std::wstring::npos ||
            FileExistsW(dir + L"\\steam_api64.dll") ||
            FileExistsW(dir + L"\\bin\\x64\\steam_api64.dll")) {
            return "Steam";
        }
        return "Custom";
    };

    for (const auto& ad : adapters) {
        DetectedGameInfo info;
        info.engineId           = ad->Id();
        info.displayName        = ad->DisplayName();
        info.shortTag           = ad->ShortTag();
        info.engineFamily       = ad->EngineFamily();
        info.archetype          = ad->Archetype();
        info.loadOrderFormat    = ad->LoadOrderFormat();
        info.modsMountRel       = ad->ModsMountRelative();
        info.steamAppId         = ad->SteamAppId();
        info.gogGameId          = ad->GogGameId();
        info.scriptExtenderName = ad->ScriptExtenderName();
        info.isFlagship         = (info.engineId == "fallout4" || info.engineId == "skyrimse" ||
                                   info.engineId == "cyberpunk2077" || info.engineId == "bg3" ||
                                   info.engineId == "bannerlord");
        info.crashParsers       = ad->CrashParsers();

        std::wstring foundDir;
        std::string store;
        auto cIt = customPaths.find(ToLowerA(ad->Id()));
        if (cIt != customPaths.end() && DirExistsW(cIt->second)) {
            std::wstring mExe, pLnch; bool seF = false;
            if (ad->ValidateInstallDir(cIt->second, mExe, pLnch, seF)) {
                foundDir = cIt->second;
                store    = classifyStore(foundDir);
            }
        }
        if (foundDir.empty()) {
            if (FindSteamGameByAppId(ad->SteamAppId(), steamLibs, foundDir)) {
                store = "Steam";
            } else if (overrideSteamRoot.empty() && FindGogGameById(ad->GogGameId(), foundDir)) {
                store = "GOG";
            } else if (overrideSteamRoot.empty() && FindEpicGameByAdapter(*ad, foundDir)) {
                store = "Epic";
            }
        }

        if (!foundDir.empty()) {
            std::wstring mainExe, prefLauncher;
            bool seFound = false;
            if (ad->ValidateInstallDir(foundDir, mainExe, prefLauncher, seFound)) {
                info.detected            = true;
                info.storefront          = store;
                info.installDir          = foundDir;
                info.launchExePath       = prefLauncher;
                info.scriptExtenderFound = seFound;
                info.exeVersion          = DetectSemanticGameVersion(info.engineId, foundDir, mainExe);
            }
        }
        out.push_back(std::move(info));
    }
    return out;
}

bool CreateEngineProfileOnDisk(const IEngineAdapter& adapter,
                               const std::wstring& workspaceRoot,
                               const std::string& profileSlug,
                               const std::wstring& gameDir,
                               std::wstring& outProfilePath,
                               std::string& outError) {
    std::wstring mainExe, prefLauncher;
    bool seFound = false;
    if (!adapter.ValidateInstallDir(gameDir, mainExe, prefLauncher, seFound)) {
        outError = "invalid_game_dir";
        return false;
    }

    std::string slug;
    for (unsigned char c : profileSlug) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_') {
            slug.push_back(static_cast<char>(c));
        } else if (c == ' ') slug.push_back('_');
    }
    if (slug.empty()) slug = adapter.Id() + "_profile";

    std::wstring profilesRoot = ResolveProfilesRoot(workspaceRoot);
    std::wstring profRoot = profilesRoot + L"\\" + Utf8ToWide(slug);
    EnsureDirectoriesW(profRoot + L"\\overwrite\\Root");
    EnsureDirectoriesW(profRoot + L"\\overwrite\\Data");
    EnsureDirectoriesW(profRoot + L"\\overwrite\\ForkData");
    EnsureDirectoriesW(profRoot + L"\\overwrite\\Mods");
    EnsureDirectoriesW(profRoot + L"\\user_fork");
    EnsureDirectoriesW(profRoot + L"\\profile\\Documents\\Saves");
    EnsureDirectoriesW(profRoot + L"\\profile\\AppData");
    EnsureDirectoriesW(profRoot + L"\\snapshots");

    outProfilePath = profilesRoot + L"\\" + Utf8ToWide(slug) + L".stratum";
    std::string content = adapter.BuildStratumProfile(slug, profRoot, gameDir);
    if (!WriteUtf8File(outProfilePath, content)) {
        outError = "write_failed";
        return false;
    }
    // Universal 14-engine profile config seeding: copy player's existing display/controls/graphics configs
    // into this profile's own isolated profile\Documents & profile\AppData folders (skips saves/logs/caches!).
    SeedIsolatedProfileConfigsFromStratum(content, false);
    if (adapter.LoadOrderFormat() == "bethesda_plugins_txt") {
        stratum::nexus::SeedDefaultBethesdaProfileInis(profRoot, gameDir, adapter.Id());
    }
    return true;
}

uint32_t SeedIsolatedProfileConfigsFromStratum(const std::string& stratumContent, bool overwriteExisting) {
    struct IsoPair { std::wstring virtDir; std::wstring owDir; };
    std::vector<IsoPair> pairs;
    {
        std::istringstream iss(stratumContent);
        std::string line;
        bool inRoot = false;
        std::string curVirt, curOw;
        bool curIso = false;
        auto flush = [&]() {
            if (inRoot && curIso && !curVirt.empty() && !curOw.empty()) {
                pairs.push_back(IsoPair{ Utf8ToWide(curVirt), Utf8ToWide(curOw) });
            }
            curVirt.clear(); curOw.clear(); curIso = false;
        };
        while (std::getline(iss, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            std::string t = TrimA(line);
            if (t.empty() || t[0] == '#' || t[0] == ';') continue;
            if (t == "[root]") { flush(); inRoot = true; continue; }
            if (!inRoot) continue;
            size_t eq = t.find('=');
            if (eq == std::string::npos) continue;
            std::string k = TrimA(t.substr(0, eq));
            std::string v = TrimA(t.substr(eq + 1));
            if (k == "virtual") curVirt = v;
            else if (k == "overwrite") curOw = v;
            else if (k == "isolate") curIso = (v == "1" || v == "true");
        }
        flush();
    }

    auto isSkippedDir = [](const std::wstring& nameLow) -> bool {
        if (nameLow.empty() || nameLow == L"." || nameLow == L"..") return true;
        if (nameLow == L"saves" || nameLow == L"save" || nameLow == L"savegames" ||
            nameLow == L"gamesaves" || nameLow == L"game saves" || nameLow == L"savedata" ||
            nameLow == L"story" || nameLow == L"logs" || nameLow == L"f4se" || nameLow == L"skse" ||
            nameLow == L"sfse" || nameLow == L"obse" || nameLow == L"nvse" ||
            nameLow == L"shadercache" || nameLow == L"cache" || nameLow == L"caches" ||
            nameLow == L"crash" || nameLow == L"crashes" || nameLow == L"crashdumps" ||
            nameLow == L"screenshots" || nameLow == L"webcache" || nameLow == L"temp" ||
            nameLow == L"tmp" || nameLow == L"backup" || nameLow == L"backups" ||
            nameLow == L"dlc" || nameLow == L"mods" || nameLow == L"levelcache" ||
            nameLow == L"downloads" || nameLow == L"paks" || nameLow == L"profiles_backup") {
            return true;
        }
        if (nameLow.rfind(L"__", 0) == 0 ||
            nameLow.rfind(L"autosave", 0) == 0 || nameLow.rfind(L"quicksave", 0) == 0 ||
            nameLow.rfind(L"manualsave", 0) == 0 || nameLow.rfind(L"endgamesave", 0) == 0 ||
            nameLow.rfind(L"pointofnoreturn", 0) == 0 || nameLow.rfind(L"save_", 0) == 0 ||
            nameLow.rfind(L"crash", 0) == 0) {
            return true;
        }
        return false;
    };

    auto isConfigFile = [](const std::wstring& nameLow) -> bool {
        // Never overwrite profile-owned load order files or Steam Cloud markers with host ones
        if (nameLow == L"plugins.txt" || nameLow == L"loadorder.txt" ||
            nameLow == L"archives.txt" || nameLow == L"modsettings.lsx" ||
            nameLow == L"launcherdata.xml" || nameLow == L"contentcatalog.txt" ||
            nameLow == L"dlclist.txt" || nameLow == L"steam_autocloud.vdf") {
            return false;
        }
        size_t dot = nameLow.rfind(L'.');
        if (dot == std::wstring::npos) return false;
        std::wstring ext = nameLow.substr(dot);
        return (ext == L".ini" || ext == L".cfg" || ext == L".json" || ext == L".xml" ||
                ext == L".lsx" || ext == L".settings" || ext == L".toml" || ext == L".vdf" ||
                ext == L".yaml" || ext == L".yml" || ext == L".txt" || ext == L".conf");
    };

    uint32_t copied = 0;
    constexpr uint64_t kMaxConfigBytes = 2ULL * 1024 * 1024; // 2 MB cap (strictly configs, never saves/dumps)

    std::function<void(const std::wstring&, const std::wstring&, int)> copyConfigsRec =
        [&](const std::wstring& srcDir, const std::wstring& dstDir, int depth) {
            if (depth > 3) return;
            DWORD a = GetFileAttributesW(ToLongPathW(srcDir).c_str());
            if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_DIRECTORY) == 0) return;

            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileW(ToLongPathW(srcDir + L"\\*").c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) return;
            do {
                if (fd.cFileName[0] == L'.' &&
                    (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) {
                    continue;
                }
                std::wstring nm = fd.cFileName;
                std::wstring nmLow = nm;
                for (wchar_t& c : nmLow) if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
                std::wstring srcFull = srcDir + L"\\" + nm;
                std::wstring dstFull = dstDir + L"\\" + nm;

                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) continue;
                    if (isSkippedDir(nmLow)) continue;
                    copyConfigsRec(srcFull, dstFull, depth + 1);
                } else {
                    uint64_t sz = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
                    if (sz == 0 || sz > kMaxConfigBytes) continue;
                    if (!isConfigFile(nmLow)) continue;
                    EnsureDirectoriesW(dstDir);
                    if (CopyFileW(ToLongPathW(srcFull).c_str(), ToLongPathW(dstFull).c_str(), overwriteExisting ? FALSE : TRUE)) {
                        ++copied;
                    }
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        };

    for (const auto& p : pairs) {
        if (CompareStringOrdinal(p.virtDir.c_str(), -1, p.owDir.c_str(), -1, TRUE) == CSTR_EQUAL) continue;
        copyConfigsRec(p.virtDir, p.owDir, 0);
    }
    return copied;
}

} // namespace stratum::engines
