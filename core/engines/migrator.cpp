#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include "migrator.h"
#include "engine_adapter.h"

#include "../nexus/collection_autopilot.h"
#include "../pack/pack_crypto.h"
#include "../pack/pack_json.h"

#include <algorithm>
#include <cctype>
#include <set>
#include <sstream>

using namespace stratum::pack;

namespace stratum::engines {

namespace {

std::string TrimA(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

std::string ToLowerA(const std::string& s) {
    std::string out = s;
    for (char& c : out) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

bool DirExistsW(const std::wstring& p) {
    if (p.empty()) return false;
    DWORD a = GetFileAttributesW(ToLongPathW(p).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool FileExistsW(const std::wstring& p) {
    if (p.empty()) return false;
    DWORD a = GetFileAttributesW(ToLongPathW(p).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::wstring EnvVarW(const wchar_t* name) {
    wchar_t buf[1024]{};
    DWORD n = GetEnvironmentVariableW(name, buf, 1024);
    return (n > 0 && n < 1024) ? std::wstring(buf, n) : L"";
}

// Unwrap MO2 / Qt QSettings path encodings: `@ByteArray(D:\\Steam\\Fallout 4)`, forward slashes, `%BASE_DIR%`
std::string UnwrapMo2Path(const std::string& raw, const std::string& baseDir) {
    std::string s = TrimA(raw);
    if (s.size() >= 12 && s.rfind("@ByteArray(", 0) == 0 && s.back() == ')') {
        s = s.substr(11, s.size() - 12);
    }
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
        s = s.substr(1, s.size() - 2);
    }
    // Unescape double backslashes and normalize slashes
    std::string unesc;
    unesc.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size() && s[i + 1] == '\\') {
            unesc.push_back('\\');
            ++i;
        } else if (s[i] == '/') {
            unesc.push_back('\\');
        } else {
            unesc.push_back(s[i]);
        }
    }
    // Expand %BASE_DIR%
    if (!baseDir.empty()) {
        size_t pos = 0;
        while ((pos = unesc.find("%BASE_DIR%", pos)) != std::string::npos) {
            unesc.replace(pos, 10, baseDir);
            pos += baseDir.size();
        }
    }
    while (unesc.size() > 3 && unesc.back() == '\\') unesc.pop_back();
    return unesc;
}

std::string MapMo2GameNameToEngineId(const std::string& gameName, const std::string& gamePath) {
    std::string low = ToLowerA(gameName);
    if (low.find("fallout 4") != std::string::npos || low == "fallout4") return "fallout4";
    if (low.find("skyrim") != std::string::npos) return "skyrimse";
    if (low.find("cyberpunk") != std::string::npos) return "cyberpunk2077";
    if (low.find("baldur") != std::string::npos || low == "bg3") return "bg3";
    if (low.find("starfield") != std::string::npos) return "starfield";
    if (low.find("new vegas") != std::string::npos || low == "falloutnv") return "falloutnv";
    if (low.find("witcher 3") != std::string::npos) return "witcher3";
    if (low.find("stalker 2") != std::string::npos || low.find("s.t.a.l.k.e.r. 2") != std::string::npos) return "stalker2";
    if (low.find("stardew") != std::string::npos) return "stardewvalley";
    if (low.find("bannerlord") != std::string::npos) return "bannerlord";
    if (low.find("oblivion") != std::string::npos) return "oblivionremastered";
    if (low.find("hogwarts") != std::string::npos) return "hogwartslegacy";
    if (low.find("kingdom come") != std::string::npos) return "kcd2";
    if (low.find("elden ring") != std::string::npos) return "eldenring";
    return InferEngineIdFromVirtualPath(gamePath);
}

struct ParsedMo2ModLine {
    std::string name;
    bool enabled = true;
};

// Parse MO2 modlist.txt: top of file = HIGHEST priority (matching STRATUM .stratum layer order verbatim!)
std::vector<ParsedMo2ModLine> ParseMo2Modlist(const std::wstring& modlistPath, const std::wstring& modsDir) {
    std::vector<ParsedMo2ModLine> out;
    std::string raw;
    if (!ReadUtf8File(modlistPath, raw)) return out;
    if (raw.size() >= 3 && static_cast<unsigned char>(raw[0]) == 0xEF &&
        static_cast<unsigned char>(raw[1]) == 0xBB && static_cast<unsigned char>(raw[2]) == 0xBF) {
        raw.erase(0, 3);
    }
    std::istringstream iss(raw);
    std::string line;
    while (std::getline(iss, line)) {
        line = TrimA(line);
        if (line.empty() || line[0] == '#' || line[0] == '*') continue;
        char prefix = line[0];
        if (prefix != '+' && prefix != '-') continue;
        std::string name = TrimA(line.substr(1));
        if (name.empty()) continue;
        // Skip MO2 visual separators
        if (ToLowerA(name).ends_with("_separator")) continue;
        if (!modsDir.empty() && !DirExistsW(modsDir + L"\\" + Utf8ToWide(name))) continue;
        out.push_back(ParsedMo2ModLine{ std::move(name), prefix == '+' });
    }
    return out;
}

uint32_t CopyDirRecursiveSafe(const std::wstring& srcDir, const std::wstring& dstDir) {
    if (!DirExistsW(srcDir)) return 0;
    EnsureDirectoriesW(dstDir);
    std::wstring pat = ToLongPathW(srcDir + L"\\*");
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(pat.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return 0;
    uint32_t cnt = 0;
    do {
        if (fd.cFileName[0] == L'.' &&
            (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
        std::wstring s = srcDir + L"\\" + fd.cFileName;
        std::wstring d = dstDir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            cnt += CopyDirRecursiveSafe(s, d);
        } else {
            if (CopyFileW(ToLongPathW(s).c_str(), ToLongPathW(d).c_str(), FALSE)) ++cnt;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return cnt;
}

std::string SanitizeSlug(const std::string& raw, const std::string& fallback) {
    std::string slug;
    for (unsigned char c : raw) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_') {
            slug.push_back(static_cast<char>(c));
        } else if (c == ' ') {
            slug.push_back('_');
        }
    }
    return slug.empty() ? fallback : slug;
}

std::wstring ParentDirLocalW(std::wstring p) {
    while (p.size() > 3 && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
    size_t pos = p.find_last_of(L"\\/");
    if (pos == std::wstring::npos || pos < 2) return L"";
    return p.substr(0, pos);
}

std::wstring BaseNameLocalW(std::wstring p) {
    while (p.size() > 3 && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
    size_t pos = p.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? p : p.substr(pos + 1);
}

bool IsPortableProfileConfigFileW(const std::wstring& fileName) {
    std::wstring low = fileName;
    for (wchar_t& c : low) if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    // Skip MO2 internal metadata & load-order files (handled separately in profile\AppData)
    if (low == L"plugins.txt" || low == L"loadorder.txt" || low == L"archives.txt" ||
        low == L"modlist.txt" || low == L"lockedorder.txt" || low == L"settings.ini" ||
        low == L"initweaks.ini" || low == L"modsettings.lsx" || low == L"launcherdata.xml" ||
        low == L"steam_autocloud.vdf") {
        return false;
    }
    size_t dot = low.rfind(L'.');
    if (dot == std::wstring::npos) return false;
    std::wstring ext = low.substr(dot);
    return (ext == L".ini" || ext == L".cfg" || ext == L".json" || ext == L".xml" ||
            ext == L".lsx" || ext == L".settings" || ext == L".toml" || ext == L".yaml" ||
            ext == L".yml" || ext == L".conf");
}

uint32_t CopyTopLevelConfigsW(const std::wstring& srcDir, const std::wstring& dstDir, bool overwriteExisting) {
    if (!DirExistsW(srcDir)) return 0;
    EnsureDirectoriesW(dstDir);
    constexpr uint64_t kMaxBytes = 2ULL * 1024 * 1024;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(ToLongPathW(srcDir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    uint32_t cnt = 0;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
        if (fd.cFileName[0] == L'.') continue;
        uint64_t sz = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
        if (sz == 0 || sz > kMaxBytes) continue;
        std::wstring nm = fd.cFileName;
        if (!IsPortableProfileConfigFileW(nm)) continue;
        if (CopyFileW(ToLongPathW(srcDir + L"\\" + nm).c_str(),
                      ToLongPathW(dstDir + L"\\" + nm).c_str(),
                      overwriteExisting ? FALSE : TRUE)) {
            ++cnt;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return cnt;
}

} // namespace

uint32_t SyncRuntimeStateDocsConfigs(const std::wstring& mo2BaseDir,
                                     const std::wstring& dstDocs,
                                     bool overwriteExisting) {
    if (mo2BaseDir.empty() || dstDocs.empty()) return 0;
    std::wstring cleanBase = mo2BaseDir;
    while (cleanBase.size() > 3 && (cleanBase.back() == L'\\' || cleanBase.back() == L'/')) cleanBase.pop_back();
    std::wstring leafLow = ToLowerW(BaseNameLocalW(cleanBase));
    std::wstring p1 = ParentDirLocalW(cleanBase);
    std::wstring p2 = ParentDirLocalW(p1);

    std::vector<std::wstring> runtimeRoots;
    if (!p2.empty() && DirExistsW(p2 + L"\\Runtime")) runtimeRoots.push_back(p2 + L"\\Runtime");
    if (!p1.empty() && DirExistsW(p1 + L"\\Runtime")) runtimeRoots.push_back(p1 + L"\\Runtime");
    if (DirExistsW(cleanBase + L"\\Runtime")) runtimeRoots.push_back(cleanBase + L"\\Runtime");

    std::vector<std::pair<bool, std::wstring>> stateDocsDirs;
    std::set<std::wstring> seen;
    for (const auto& rtRoot : runtimeRoots) {
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(ToLongPathW(rtRoot + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
            if (fd.cFileName[0] == L'.') continue;
            std::wstring subName = fd.cFileName;
            std::wstring cand = rtRoot + L"\\" + subName + L"\\State\\Documents";
            if (!DirExistsW(cand)) {
                cand = rtRoot + L"\\" + subName + L"\\Documents";
                if (!DirExistsW(cand)) continue;
            }
            std::wstring key = ToLowerW(cand);
            if (!seen.insert(key).second) continue;
            bool exactMatch = (!leafLow.empty() && ToLowerW(subName) == leafLow);
            stateDocsDirs.emplace_back(exactMatch, std::move(cand));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }

    // Apply non-matching runtimes first and exact profile-name match last (highest priority)
    std::stable_sort(stateDocsDirs.begin(), stateDocsDirs.end(),
                     [](const auto& a, const auto& b) { return !a.first && b.first; });

    uint32_t copied = 0;
    for (const auto& entry : stateDocsDirs) {
        copied += CopyTopLevelConfigsW(entry.second, dstDocs, overwriteExisting);
    }
    return copied;
}

uint32_t SyncSiblingRuntimeDocsFromStratum(const std::string& stratumContent,
                                           const std::wstring& dstDocs,
                                           bool overwriteExisting) {
    if (stratumContent.empty() || dstDocs.empty()) return 0;
    std::set<std::wstring> candidateMo2Bases;
    std::istringstream iss(stratumContent);
    std::string line;
    while (std::getline(iss, line)) {
        std::string t = TrimA(line);
        if (t.rfind("layer=", 0) != 0) continue;
        std::wstring layerPath = Utf8ToWide(TrimA(t.substr(6)));
        std::wstring modsParent = ParentDirLocalW(layerPath);
        if (modsParent.empty()) continue;
        if (ToLowerW(BaseNameLocalW(modsParent)) == L"mods") {
            std::wstring mo2Base = ParentDirLocalW(modsParent);
            if (!mo2Base.empty()) candidateMo2Bases.insert(mo2Base);
        }
    }
    uint32_t copied = 0;
    for (const auto& base : candidateMo2Bases) {
        copied += SyncRuntimeStateDocsConfigs(base, dstDocs, overwriteExisting);
    }
    return copied;
}

Mo2InstanceInfo InspectMo2Instance(const std::wstring& mo2Dir, const std::wstring& workspaceRoot) {
    Mo2InstanceInfo info;
    std::wstring cleanDir = mo2Dir;
    while (cleanDir.size() > 3 && (cleanDir.back() == L'\\' || cleanDir.back() == L'/')) cleanDir.pop_back();
    info.mo2Dir = WideToUtf8(cleanDir);

    std::wstring iniPath = cleanDir + L"\\ModOrganizer.ini";
    std::string raw;
    bool hasIni = ReadUtf8File(iniPath, raw);

    // Universal auto-discovery for portable MO2 / standalone USVFS folder layouts:
    // Handles direct MO2 dirs, nested \MO\ folders, \Storage\<Pack>\, and \InstalledProfiles\<Pack>\Storage\<Pack>\!
    if (!hasIni) {
        std::wstring resolvedRoot;
        auto hasMo2Tree = [](const std::wstring& d) -> bool {
            return DirExistsW(d + L"\\mods") && DirExistsW(d + L"\\profiles");
        };
        auto findChildPack = [&](const std::wstring& parent) -> std::wstring {
            if (!DirExistsW(parent)) return {};
            WIN32_FIND_DATAW sfd{};
            HANDLE sh = FindFirstFileW((parent + L"\\*").c_str(), &sfd);
            if (sh == INVALID_HANDLE_VALUE) return {};
            std::wstring found;
            do {
                if ((sfd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 || sfd.cFileName[0] == L'.') continue;
                std::wstring cand = parent + L"\\" + sfd.cFileName;
                if (hasMo2Tree(cand)) { found = cand; break; }
            } while (FindNextFileW(sh, &sfd));
            FindClose(sh);
            return found;
        };

        if (FileExistsW(cleanDir + L"\\MO\\ModOrganizer.ini")) {
            cleanDir = cleanDir + L"\\MO";
            iniPath = cleanDir + L"\\ModOrganizer.ini";
            hasIni = ReadUtf8File(iniPath, raw);
            resolvedRoot = cleanDir;
        } else if (hasMo2Tree(cleanDir)) {
            resolvedRoot = cleanDir;
        } else if (hasMo2Tree(cleanDir + L"\\MO")) {
            resolvedRoot = cleanDir + L"\\MO";
        } else {
            resolvedRoot = findChildPack(cleanDir + L"\\Storage");
            if (resolvedRoot.empty() && DirExistsW(cleanDir + L"\\InstalledProfiles")) {
                WIN32_FIND_DATAW pfd{};
                HANDLE ph = FindFirstFileW((cleanDir + L"\\InstalledProfiles\\*").c_str(), &pfd);
                if (ph != INVALID_HANDLE_VALUE) {
                    do {
                        if ((pfd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 || pfd.cFileName[0] == L'.') continue;
                        std::wstring sub = cleanDir + L"\\InstalledProfiles\\" + pfd.cFileName;
                        resolvedRoot = findChildPack(sub + L"\\Storage");
                        if (!resolvedRoot.empty()) break;
                        if (hasMo2Tree(sub)) { resolvedRoot = sub; break; }
                    } while (FindNextFileW(ph, &pfd));
                    FindClose(ph);
                }
            }
        }
        if (resolvedRoot.empty()) {
            info.error = "mo2_ini_not_found";
            return info;
        }
        cleanDir = resolvedRoot;
        info.mo2Dir = WideToUtf8(cleanDir);
    }

    std::string baseDir = info.mo2Dir;
    std::string modsRaw, profsRaw, owRaw, gamePathRaw;
    std::string curSec;

    if (hasIni) {
        std::istringstream iss(raw);
        std::string line;
        while (std::getline(iss, line)) {
            std::string t = TrimA(line);
            if (t.empty() || t[0] == ';' || t[0] == '#') continue;
            if (t.front() == '[' && t.back() == ']') {
                curSec = ToLowerA(TrimA(t.substr(1, t.size() - 2)));
                continue;
            }
            size_t eq = t.find('=');
            if (eq == std::string::npos) continue;
            std::string k = ToLowerA(TrimA(t.substr(0, eq)));
            std::string v = TrimA(t.substr(eq + 1));

            if (curSec == "general") {
                if (k == "gamename") info.gameName = UnwrapMo2Path(v, baseDir);
                else if (k == "gamepath") gamePathRaw = v;
                else if (k == "selected_profile") info.selectedProfile = UnwrapMo2Path(v, baseDir);
            } else if (curSec == "settings") {
                if (k == "base_directory") {
                    std::string bd = UnwrapMo2Path(v, info.mo2Dir);
                    if (!bd.empty()) baseDir = bd;
                } else if (k == "mod_directory") modsRaw = v;
                else if (k == "profiles_directory") profsRaw = v;
                else if (k == "overwrite_directory") owRaw = v;
            }
        }
    }

    info.gameDir      = UnwrapMo2Path(gamePathRaw, baseDir);
    info.modsDir      = modsRaw.empty()  ? (baseDir + "\\mods")      : UnwrapMo2Path(modsRaw, baseDir);
    info.profilesDir  = profsRaw.empty() ? (baseDir + "\\profiles")  : UnwrapMo2Path(profsRaw, baseDir);
    info.overwriteDir = owRaw.empty()    ? (baseDir + "\\overwrite") : UnwrapMo2Path(owRaw, baseDir);

    // Enumerate portable MO2 profiles directory (read-only!)
    std::wstring profsW = Utf8ToWide(info.profilesDir);
    std::wstring modsW  = Utf8ToWide(info.modsDir);
    std::string inferredEngineFromIni;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((profsW + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
            if (fd.cFileName[0] == L'.') continue;
            std::wstring pDir = profsW + L"\\" + fd.cFileName;
            std::wstring ml   = pDir + L"\\modlist.txt";
            if (!FileExistsW(ml)) continue;

            auto mods = ParseMo2Modlist(ml, modsW);
            Mo2ProfileSummary ps;
            ps.name = WideToUtf8(fd.cFileName);
            for (const auto& m : mods) {
                if (m.enabled) ++ps.enabledMods;
                else ++ps.disabledMods;
            }
            bool hasFo4Ini = FileExistsW(pDir + L"\\Fallout4.ini") || FileExistsW(pDir + L"\\Fallout4Custom.ini");
            bool hasSseIni = FileExistsW(pDir + L"\\skyrim.ini")   || FileExistsW(pDir + L"\\skyrimcustom.ini");
            bool hasSfIni  = FileExistsW(pDir + L"\\StarfieldCustom.ini");
            if (inferredEngineFromIni.empty()) {
                if (hasFo4Ini) inferredEngineFromIni = "fallout4";
                else if (hasSseIni) inferredEngineFromIni = "skyrimse";
                else if (hasSfIni) inferredEngineFromIni = "starfield";
            }
            ps.hasPluginsTxt   = FileExistsW(pDir + L"\\plugins.txt");
            ps.hasLoadOrderTxt = FileExistsW(pDir + L"\\loadorder.txt");
            ps.hasInis         = hasFo4Ini || hasSseIni || hasSfIni;
            info.profiles.push_back(std::move(ps));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }

    info.engineId = hasIni ? MapMo2GameNameToEngineId(info.gameName, info.gameDir)
                           : (!inferredEngineFromIni.empty() ? inferredEngineFromIni : "fallout4");
    if (info.gameName.empty()) {
        if (info.engineId == "skyrimse") info.gameName = "Skyrim Special Edition";
        else if (info.engineId == "starfield") info.gameName = "Starfield";
        else info.gameName = "Fallout 4";
    }

    // If gameDir wasn't set or moved, try auto-discovered / user-linked installDir for this engineId
    if (info.gameDir.empty() || !DirExistsW(Utf8ToWide(info.gameDir))) {
        auto detected = DiscoverAllGames(workspaceRoot);
        for (const auto& g : detected) {
            if (g.engineId == info.engineId && g.detected && !g.installDir.empty()) {
                info.gameDir = WideToUtf8(g.installDir);
                break;
            }
        }
    }

    info.valid = !info.profiles.empty() || DirExistsW(modsW);
    if (!info.valid) info.error = "no_mo2_profiles_or_mods";
    return info;
}

std::vector<Mo2InstanceInfo> DiscoverGlobalMo2Instances(const std::wstring& workspaceRoot) {
    std::vector<Mo2InstanceInfo> out;
    std::wstring la = EnvVarW(L"LOCALAPPDATA");
    if (la.empty()) return out;
    std::wstring root = la + L"\\ModOrganizer";
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((root + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 || fd.cFileName[0] == L'.') continue;
            auto inst = InspectMo2Instance(root + L"\\" + fd.cFileName, workspaceRoot);
            if (inst.valid) out.push_back(std::move(inst));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    return out;
}

MigrationResult ImportMo2Profile(const std::wstring& mo2Dir,
                                 const std::string& mo2ProfileName,
                                 const std::wstring& workspaceRoot,
                                 const std::string& targetSlug,
                                 bool copyOverwrite) {
    MigrationResult res;
    auto inst = InspectMo2Instance(mo2Dir, workspaceRoot);
    if (!inst.valid) {
        res.error = inst.error.empty() ? "invalid_mo2_dir" : inst.error;
        return res;
    }

    std::string chosenProf = mo2ProfileName;
    if (chosenProf.empty() && !inst.selectedProfile.empty()) chosenProf = inst.selectedProfile;
    if (chosenProf.empty() && !inst.profiles.empty()) chosenProf = inst.profiles.front().name;
    if (chosenProf.empty()) {
        res.error = "no_mo2_profile_selected";
        return res;
    }

    std::wstring gameDirW = Utf8ToWide(inst.gameDir);
    auto adapter = CreateAdapterById(inst.engineId, workspaceRoot);
    std::wstring mainExe, prefL;
    bool seFound = false;
    if (!adapter->ValidateInstallDir(gameDirW, mainExe, prefL, seFound)) {
        res.error = "game_dir_invalid";
        return res;
    }

    std::wstring modsW = Utf8ToWide(inst.modsDir);
    std::wstring srcProfDir = Utf8ToWide(inst.profilesDir) + L"\\" + Utf8ToWide(chosenProf);
    auto parsedMods = ParseMo2Modlist(srcProfDir + L"\\modlist.txt", modsW);

    std::string slug = SanitizeSlug(targetSlug.empty() ? ("mo2_" + chosenProf) : targetSlug, "mo2_imported");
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

    // Generate clean base .stratum profile, then inject exact MO2 enabled + disabled layers!
    std::string baseStratum = adapter->BuildStratumProfile(slug, profRoot, gameDirW);
    std::string targetMount = adapter->ModsMountRelative();
    std::wstring modsVirt = targetMount.empty() ? gameDirW : (gameDirW + L"\\" + Utf8ToWide(targetMount));
    std::string targetVirtLow = ToLowerA(WideToUtf8(modsVirt));

    std::istringstream iss(baseStratum);
    std::ostringstream oss;
    std::string line;
    bool inTargetRoot = false;
    bool emitted = false;
    auto emitMo2Layers = [&]() {
        oss << "# --- IMPORTED FROM MOD ORGANIZER 2 (" << chosenProf << ") — 100% READ-ONLY ZERO-COPY ---\n";
        for (const auto& m : parsedMods) {
            std::wstring fullMod = modsW + L"\\" + Utf8ToWide(m.name);
            if (m.enabled) {
                oss << "layer=" << WideToUtf8(fullMod) << "\n";
                ++res.enabledMods;
            } else {
                oss << "#disabled_layer=" << WideToUtf8(fullMod) << "\n";
                ++res.disabledMods;
            }
        }
        emitted = true;
    };

    while (std::getline(iss, line)) {
        std::string t = TrimA(line);
        if (t == "[root]") {
            if (inTargetRoot && !emitted) emitMo2Layers();
            inTargetRoot = false;
            oss << line << "\n";
            continue;
        }
        if (t.rfind("virtual=", 0) == 0) {
            std::string vLow = ToLowerA(TrimA(t.substr(8)));
            inTargetRoot = (vLow == targetVirtLow);
        }
        oss << line << "\n";
    }
    if (inTargetRoot && !emitted) emitMo2Layers();

    std::wstring outPath = profilesRoot + L"\\" + Utf8ToWide(slug) + L".stratum";
    if (!WriteUtf8File(outPath, oss.str())) {
        res.error = "write_stratum_failed";
        return res;
    }

    // Copy load order & isolated profile INIs (strictly READ-ONLY from MO2!)
    std::wstring dstAppData = profRoot + L"\\profile\\AppData";
    std::wstring dstDocs    = profRoot + L"\\profile\\Documents";
    if (FileExistsW(srcProfDir + L"\\plugins.txt")) {
        res.copiedPlugins = (CopyFileW((srcProfDir + L"\\plugins.txt").c_str(), (dstAppData + L"\\plugins.txt").c_str(), FALSE) != 0);
    }
    if (FileExistsW(srcProfDir + L"\\loadorder.txt")) {
        res.copiedLoadOrder = (CopyFileW((srcProfDir + L"\\loadorder.txt").c_str(), (dstAppData + L"\\loadorder.txt").c_str(), FALSE) != 0);
    }
    if (FileExistsW(srcProfDir + L"\\archives.txt")) {
        CopyFileW((srcProfDir + L"\\archives.txt").c_str(), (dstAppData + L"\\archives.txt").c_str(), FALSE);
    }

    // 1. Copy all portable profile configs (.ini/.cfg/.json/.xml/.settings/etc.) from MO2 profile (read-only!)
    res.copiedIniCount += CopyTopLevelConfigsW(srcProfDir, dstDocs, true);

    // 2. If this MO2 instance sits beside a live Runtime\*\State\Documents folder (portable Storage/Runtime layout),
    //    overlay its live runtime configs into profile\Documents!
    res.copiedIniCount += SyncRuntimeStateDocsConfigs(Utf8ToWide(inst.mo2Dir), dstDocs, true);

    // 3. Universal 14-engine non-overwriting fallback: seed any missing host display/graphics/controls configs
    //    from each isolate=1 root (handles MO2 LocalSettings=false and all non-Bethesda engines!).
    res.copiedIniCount += SeedIsolatedProfileConfigsFromStratum(oss.str(), false);

    // 4. Normalize foreign isolated sLocalSavePath (__MO_Saves\, __*\) -> Saves\ so saves work out-of-the-box!
    if (adapter->LoadOrderFormat() == "bethesda_plugins_txt") {
        stratum::nexus::EnsureAndNormalizeProfileSavesDir(profRoot, adapter->Id());
    }

    if (copyOverwrite && !inst.overwriteDir.empty()) {
        std::wstring dstOw = targetMount.empty() ? (profRoot + L"\\overwrite\\Root") : (profRoot + L"\\overwrite\\Data");
        res.copiedOverwriteFiles = CopyDirRecursiveSafe(Utf8ToWide(inst.overwriteDir), dstOw);
    }

    res.ok          = true;
    res.engineId    = adapter->Id();
    res.profileId   = "custom-" + slug;
    res.profilePath = WideToUtf8(outPath);
    return res;
}

MigrationResult ImportVortexStaging(const std::wstring& stagingDir,
                                    const std::string& engineId,
                                    const std::wstring& gameDirOverride,
                                    const std::wstring& workspaceRoot,
                                    const std::string& targetSlug) {
    MigrationResult res;
    std::wstring cleanStage = stagingDir;
    while (cleanStage.size() > 3 && (cleanStage.back() == L'\\' || cleanStage.back() == L'/')) cleanStage.pop_back();
    if (!DirExistsW(cleanStage)) {
        res.error = "staging_dir_not_found";
        return res;
    }

    std::string eid = engineId.empty() ? InferEngineIdFromVirtualPath(WideToUtf8(cleanStage)) : engineId;
    auto adapter = CreateAdapterById(eid, workspaceRoot);

    std::wstring gameDirW = gameDirOverride;
    if (gameDirW.empty()) {
        auto detected = DiscoverAllGames(workspaceRoot);
        for (const auto& g : detected) {
            if (g.engineId == adapter->Id() && g.detected && !g.installDir.empty()) {
                gameDirW = g.installDir;
                break;
            }
        }
    }
    std::wstring mainExe, prefL;
    bool seFound = false;
    if (!adapter->ValidateInstallDir(gameDirW, mainExe, prefL, seFound)) {
        res.error = "game_dir_invalid";
        return res;
    }

    // Collect Vortex mod folders (excluding Vortex metadata folders/files)
    std::vector<std::wstring> modFolders;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((cleanStage + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
            if (fd.cFileName[0] == L'.') continue;
            std::wstring fn = fd.cFileName;
            std::wstring low = ToLowerW(fn);
            if (low.rfind(L"__", 0) == 0 || low == L"vortex_backup") continue;
            modFolders.push_back(cleanStage + L"\\" + fn);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::sort(modFolders.begin(), modFolders.end());

    std::string slug = SanitizeSlug(targetSlug.empty() ? ("vortex_" + adapter->Id()) : targetSlug, "vortex_imported");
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

    std::string content = adapter->BuildStratumProfile(slug, profRoot, gameDirW, modFolders);
    std::wstring outPath = profilesRoot + L"\\" + Utf8ToWide(slug) + L".stratum";
    if (!WriteUtf8File(outPath, content)) {
        res.error = "write_stratum_failed";
        return res;
    }

    // Universal 14-engine config seeding: inherit player's existing isolated display/graphics/controls configs
    res.copiedIniCount += SeedIsolatedProfileConfigsFromStratum(content, false);
    if (adapter->LoadOrderFormat() == "bethesda_plugins_txt") {
        stratum::nexus::SeedDefaultBethesdaProfileInis(profRoot, gameDirW, adapter->Id());
    }

    res.ok          = true;
    res.engineId    = adapter->Id();
    res.profileId   = "custom-" + slug;
    res.profilePath = WideToUtf8(outPath);
    res.enabledMods = static_cast<uint32_t>(modFolders.size());
    return res;
}

} // namespace stratum::engines
