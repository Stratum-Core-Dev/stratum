#include "stratum_list.h"
#include "pack_crypto.h"
#include "pack_json.h"
#include "../engines/engine_adapter.h"
#include "../engines/smart_sorter.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <functional>
#include <sstream>
#include <unordered_map>

namespace stratum::pack {

namespace {

std::string ToLowA(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

std::string TrimA(std::string s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

std::string Base64Encode(const uint8_t* data, size_t len) {
    static constexpr char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    size_t i = 0;
    while (i + 2 < len) {
        uint32_t v = (static_cast<uint32_t>(data[i]) << 16) | (static_cast<uint32_t>(data[i + 1]) << 8) | data[i + 2];
        out.push_back(kB64[(v >> 18) & 63]);
        out.push_back(kB64[(v >> 12) & 63]);
        out.push_back(kB64[(v >> 6) & 63]);
        out.push_back(kB64[v & 63]);
        i += 3;
    }
    if (i < len) {
        uint32_t v = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < len) v |= static_cast<uint32_t>(data[i + 1]) << 8;
        out.push_back(kB64[(v >> 18) & 63]);
        out.push_back(kB64[(v >> 12) & 63]);
        out.push_back((i + 1 < len) ? kB64[(v >> 6) & 63] : '=');
        out.push_back('=');
    }
    return out;
}

bool Base64Decode(const std::string& in, std::vector<uint8_t>& out) {
    static int8_t dec[256];
    static bool init = false;
    if (!init) {
        std::memset(dec, -1, sizeof(dec));
        const char* alpha = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int i = 0; i < 64; ++i) dec[static_cast<unsigned char>(alpha[i])] = static_cast<int8_t>(i);
        init = true;
    }
    out.clear();
    out.reserve((in.size() * 3) / 4);
    uint32_t val = 0;
    int bits = -8;
    for (unsigned char c : in) {
        if (c == '=') break;
        int8_t d = dec[c];
        if (d < 0) continue;
        val = (val << 6) | static_cast<uint32_t>(d);
        bits += 6;
        if (bits >= 0) {
            out.push_back(static_cast<uint8_t>((val >> bits) & 0xFF));
            bits -= 8;
        }
    }
    return true;
}

bool ReadBinaryFileLimited(const std::wstring& path, std::vector<uint8_t>& out, uint64_t maxBytes) {
    HANDLE h = CreateFileW(ToLongPathW(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || static_cast<uint64_t>(sz.QuadPart) > maxBytes) {
        CloseHandle(h);
        return false;
    }
    out.resize(static_cast<size_t>(sz.QuadPart));
    DWORD total = 0;
    while (total < out.size()) {
        DWORD rd = 0;
        if (!ReadFile(h, out.data() + total, static_cast<DWORD>(out.size() - total), &rd, nullptr) || rd == 0) break;
        total += rd;
    }
    CloseHandle(h);
    out.resize(total);
    return true;
}

bool WriteBinaryFile(const std::wstring& path, const uint8_t* data, size_t len) {
    EnsureDirectoriesW(ParentDirW(path));
    HANDLE h = CreateFileW(ToLongPathW(path).c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    bool ok = (len == 0) || (WriteFile(h, data, static_cast<DWORD>(len), &wr, nullptr) && wr == len);
    CloseHandle(h);
    return ok;
}

std::string UtcNowIso() {
    SYSTEMTIME st{};
    GetSystemTime(&st);
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%04u-%02u-%02uT%02u:%02u:%02uZ",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
}

struct ParsedMetaIni {
    std::string gameDomain;
    uint64_t modId = 0;
    uint64_t fileId = 0;
    std::string archiveName;
    std::string version;
};

ParsedMetaIni ReadModMetaIni(const std::wstring& modDir) {
    ParsedMetaIni m;
    std::string raw;
    if (!ReadUtf8File(modDir + L"\\meta.ini", raw)) return m;
    std::istringstream iss(raw);
    std::string line;
    while (std::getline(iss, line)) {
        line = TrimA(line);
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = ToLowA(TrimA(line.substr(0, eq)));
        std::string v = TrimA(line.substr(eq + 1));
        if (k == "gamename") m.gameDomain = ToLowA(v);
        else if (k == "modid") { try { m.modId = std::stoull(v); } catch (...) {} }
        else if (k == "fileid") { try { m.fileId = std::stoull(v); } catch (...) {} }
        else if (k == "installationfile") {
            size_t sl = v.find_last_of("\\/");
            m.archiveName = (sl == std::string::npos) ? v : v.substr(sl + 1);
        } else if (k == "version") m.version = v;
    }
    return m;
}

std::wstring Find7ZipExeSL() {
    std::vector<std::wstring> cands;
    wchar_t exeBuf[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        std::wstring exeDir(exeBuf, n);
        size_t sl = exeDir.find_last_of(L"\\/");
        if (sl != std::wstring::npos) {
            exeDir = exeDir.substr(0, sl);
            cands.push_back(exeDir + L"\\7z.exe");
            cands.push_back(exeDir + L"\\7za.exe");
            cands.push_back(exeDir + L"\\tools\\7z.exe");
            size_t sl2 = exeDir.find_last_of(L"\\/");
            if (sl2 != std::wstring::npos) {
                std::wstring parDir = exeDir.substr(0, sl2);
                cands.push_back(parDir + L"\\tools\\7z.exe");
                cands.push_back(parDir + L"\\tools\\7za.exe");
            }
        }
    }
    cands.push_back(L"C:\\Program Files\\7-Zip\\7z.exe");
    cands.push_back(L"C:\\Program Files (x86)\\7-Zip\\7z.exe");
    for (const auto& c : cands) {
        DWORD a = GetFileAttributesW(c.c_str());
        if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) return c;
    }
    return {};
}

bool RunHiddenExtractSL(const std::wstring& exePath, const std::wstring& cmd, const std::wstring& dstDir) {
    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(L'\0');
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exePath.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, dstDir.c_str(), &si, &pi)) {
        return false;
    }
    WaitForSingleObject(pi.hProcess, 120000);
    DWORD ec = 1;
    GetExitCodeProcess(pi.hProcess, &ec);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return ec == 0;
}

bool ExtractArchiveAutoSL(const std::wstring& archivePath, const std::wstring& dstDir) {
    EnsureDirectoriesW(dstDir);
    std::string pathLow = ToLowA(WideToUtf8(archivePath));
    bool is7zOrRar = pathLow.ends_with(".7z") || pathLow.ends_with(".rar");

    wchar_t sysDir[MAX_PATH]{};
    GetSystemDirectoryW(sysDir, MAX_PATH);
    std::wstring tarExe = std::wstring(sysDir) + L"\\tar.exe";
    std::wstring szExe  = Find7ZipExeSL();

    auto try7z = [&]() -> bool {
        if (szExe.empty()) return false;
        std::wstring cmd = L"\"" + szExe + L"\" x -y \"-o" + dstDir + L"\" \"" + archivePath + L"\"";
        return RunHiddenExtractSL(szExe, cmd, dstDir);
    };
    auto tryTar = [&]() -> bool {
        DWORD a = GetFileAttributesW(tarExe.c_str());
        if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_DIRECTORY)) return false;
        std::wstring cmd = L"\"" + tarExe + L"\" -xf \"" + archivePath + L"\" -C \"" + dstDir + L"\"";
        return RunHiddenExtractSL(tarExe, cmd, dstDir);
    };

    if (is7zOrRar) {
        if (try7z()) return true;
        return tryTar();
    }
    if (tryTar()) return true;
    return try7z();
}

std::string SanitizeSlugA(const std::string& raw) {
    std::string out;
    for (unsigned char c : raw) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_') {
            out.push_back(static_cast<char>(c));
        } else if (c == ' ') out.push_back('_');
    }
    return out.empty() ? "stratum_modpack" : out;
}

std::unordered_map<std::string, std::wstring> IndexDownloadsCache(const std::wstring& cacheDir) {
    std::unordered_map<std::string, std::wstring> byNameLow;
    if (cacheDir.empty()) return byNameLow;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(ToLongPathW(cacheDir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return byNameLow;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::string nm = WideToUtf8(fd.cFileName);
        byNameLow[ToLowA(nm)] = cacheDir + L"\\" + fd.cFileName;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return byNameLow;
}

struct StratumLayerEntry {
    std::wstring dir;
    std::string name;
    bool enabled = true;
    bool isFork = false;
};

std::vector<StratumLayerEntry> ParseProfileModLayers(const std::wstring& profilePath) {
    std::vector<StratumLayerEntry> out;
    std::string raw;
    if (!ReadUtf8File(profilePath, raw)) return out;
    std::istringstream iss(raw);
    std::string line;
    while (std::getline(iss, line)) {
        std::string t = TrimA(line);
        bool en = true, isFork = false;
        std::string val;
        if (t.rfind("layer=", 0) == 0)                 { val = t.substr(6); }
        else if (t.rfind("#disabled_layer=", 0) == 0)  { val = t.substr(16); en = false; }
        else if (t.rfind("fork_layer=", 0) == 0)       { val = t.substr(11); isFork = true; }
        else if (t.rfind("#disabled_fork_layer=", 0) == 0) { val = t.substr(21); isFork = true; en = false; }
        else continue;
        val = TrimA(val);
        if (val.empty()) continue;
        std::wstring wp = Utf8ToWide(val);
        size_t sl = val.find_last_of("\\/");
        std::string nm = (sl == std::string::npos) ? val : val.substr(sl + 1);
        out.push_back(StratumLayerEntry{ wp, nm, en, isFork });
    }
    return out;
}

std::string ComputeCanonicalPayloadHash(const JsonValue::Object& bodyNoSig) {
    std::string canon = SerializeJson(bodyNoSig, 0);
    return Sha256Bytes(reinterpret_cast<const uint8_t*>(canon.data()), canon.size());
}

} // namespace

StratumListCompileResult CompileStratumList(const StratumListCompileOptions& opt) {
    StratumListCompileResult res;
    if (opt.profilePath.empty() || opt.outFilePath.empty()) {
        res.error = "missing_paths";
        return res;
    }

    auto layers = ParseProfileModLayers(opt.profilePath);
    auto cacheIdx = IndexDownloadsCache(opt.downloadsCacheDir);

    JsonValue::Array modsArr;
    JsonValue::Array inlineArr;

    constexpr uint64_t kMaxInlineFileBytes = 512ULL * 1024; // 512 KB Zero-DMCA cap per author config/patch!

    for (const auto& l : layers) {
        std::string lowNm = ToLowA(l.name);
        bool isConflictPatchLayer = (lowNm == "_stratumconflictpatch");

        JsonValue::Object mo;
        mo["name"]    = l.name;
        mo["enabled"] = l.enabled;
        mo["isFork"]  = l.isFork;

        ParsedMetaIni meta = ReadModMetaIni(l.dir);
        std::string srcKind = isConflictPatchLayer ? "inline_patch" : "local_archive";
        if (meta.modId > 0) srcKind = "nexus";

        // Try matching archive in downloads_cache by meta.ini installationFile OR <modName>.zip
        std::wstring matchedArchive;
        if (!meta.archiveName.empty()) {
            auto it = cacheIdx.find(ToLowA(meta.archiveName));
            if (it != cacheIdx.end()) matchedArchive = it->second;
        }
        if (matchedArchive.empty()) {
            auto it = cacheIdx.find(lowNm + ".zip");
            if (it != cacheIdx.end()) matchedArchive = it->second;
        }
        if (matchedArchive.empty()) {
            auto it = cacheIdx.find(lowNm + ".7z");
            if (it != cacheIdx.end()) matchedArchive = it->second;
        }

        std::string archSha;
        std::string archName = meta.archiveName;
        if (!matchedArchive.empty()) {
            uint64_t aSz = 0;
            Sha256File(matchedArchive, archSha, aSz);
            size_t sl = matchedArchive.find_last_of(L"\\/");
            archName = WideToUtf8((sl == std::wstring::npos) ? matchedArchive : matchedArchive.substr(sl + 1));
            ++res.archivesMatched;
        }

        mo["source"]          = srcKind;
        mo["nexusGameDomain"] = meta.gameDomain;
        mo["nexusModId"]      = meta.modId;
        mo["nexusFileId"]     = meta.fileId;
        mo["version"]         = meta.version;
        mo["archiveName"]     = archName;
        mo["archiveSha256"]   = archSha;

        // Hash files inside layer (for SHA-256 verification, and inline embed if author's _StratumConflictPatch!)
        JsonValue::Array fileArr;
        uint32_t fCount = 0;
        uint64_t fBytes = 0;
        std::function<void(const std::wstring&, const std::string&, int)> walkMod =
            [&](const std::wstring& dir, const std::string& relPref, int depth) {
                if (depth > 8 || fCount >= 5000) return;
                WIN32_FIND_DATAW fd{};
                HANDLE h = FindFirstFileW(ToLongPathW(dir + L"\\*").c_str(), &fd);
                if (h == INVALID_HANDLE_VALUE) return;
                do {
                    if (fd.cFileName[0] == L'.' &&
                        (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
                    std::wstring nm = fd.cFileName;
                    std::string nmA = WideToUtf8(nm);
                    std::string rel = relPref.empty() ? nmA : (relPref + "\\" + nmA);
                    std::wstring full = dir + L"\\" + nm;
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                        walkMod(full, rel, depth + 1);
                    } else {
                        std::string lowF = ToLowA(nmA);
                        if (lowF == "meta.ini" || lowF == ".stratum_tool_meta.json") continue;
                        uint64_t sz = 0;
                        std::string sha;
                        if (Sha256File(full, sha, sz) && !sha.empty()) {
                            ++fCount;
                            ++res.filesHashed;
                            fBytes += sz;
                            JsonValue::Object fo;
                            fo["rel"]    = rel;
                            fo["sha256"] = sha;
                            fo["size"]   = sz;
                            fileArr.push_back(std::move(fo));

                            if (isConflictPatchLayer && opt.includeInlinePatches && sz <= kMaxInlineFileBytes) {
                                std::vector<uint8_t> bytes;
                                if (ReadBinaryFileLimited(full, bytes, kMaxInlineFileBytes)) {
                                    JsonValue::Object inl;
                                    inl["slot"]    = "conflict_patch";
                                    inl["relPath"] = rel;
                                    inl["sha256"]  = sha;
                                    inl["b64"]     = Base64Encode(bytes.data(), bytes.size());
                                    inlineArr.push_back(std::move(inl));
                                    ++res.inlineFilesEmbedded;
                                }
                            }
                        }
                    }
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            };
        walkMod(l.dir, "", 0);

        mo["fileCount"]  = static_cast<uint64_t>(fCount);
        mo["totalBytes"] = fBytes;
        mo["files"]      = std::move(fileArr);
        modsArr.push_back(std::move(mo));
        ++res.modsExported;
    }

    // Embed isolated profile config files (INI / JSON / CFG, <= 512 KB, never saves!)
    if (opt.includeInlinePatches && !opt.profileDir.empty()) {
        auto collectConfigs = [&](const std::wstring& dir, const std::string& slot) {
            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileW(ToLongPathW(dir + L"\\*").c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) return;
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                std::string nm = WideToUtf8(fd.cFileName);
                std::string low = ToLowA(nm);
                if (low == "plugins.txt" || low == "loadorder.txt" || low.ends_with(".stratum.orig") || low.ends_with(".stratum.created")) continue;
                if (!(low.ends_with(".ini") || low.ends_with(".json") || low.ends_with(".cfg") || low.ends_with(".settings"))) continue;
                std::wstring full = dir + L"\\" + fd.cFileName;
                std::vector<uint8_t> bytes;
                if (ReadBinaryFileLimited(full, bytes, kMaxInlineFileBytes)) {
                    JsonValue::Object inl;
                    inl["slot"]    = slot;
                    inl["relPath"] = nm;
                    inl["sha256"]  = Sha256Bytes(bytes.data(), bytes.size());
                    inl["b64"]     = Base64Encode(bytes.data(), bytes.size());
                    inlineArr.push_back(std::move(inl));
                    ++res.inlineFilesEmbedded;
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        };
        collectConfigs(opt.profileDir + L"\\profile\\Documents", "profile_docs");
        collectConfigs(opt.profileDir + L"\\profile\\AppData",   "profile_appdata");
    }

    // Load order & Lock pins
    JsonValue::Array loArr;
    if (!opt.profileDir.empty()) {
        std::string ptRaw;
        if (ReadUtf8File(opt.profileDir + L"\\profile\\AppData\\plugins.txt", ptRaw)) {
            std::istringstream iss(ptRaw);
            std::string ln;
            while (std::getline(iss, ln)) {
                ln = TrimA(ln);
                if (!ln.empty() && ln[0] != '#') loArr.push_back(ln);
            }
        }
    }
    auto locks = stratum::engines::LoadLockedItems(opt.profileDir);
    JsonValue::Array lockArr;
    for (const auto& lk : locks) lockArr.push_back(lk);
    res.lockedPluginsCount = static_cast<uint32_t>(locks.size());

    JsonValue::Array toolsArr;
    for (const auto& t : opt.requiredTools) toolsArr.push_back(t);

    JsonValue::Object payload;
    payload["schema"]          = "stratum-modlist/1";
    payload["name"]            = opt.packName.empty() ? "STRATUM Modpack" : opt.packName;
    payload["version"]         = opt.version.empty() ? "1.0.0" : opt.version;
    payload["author"]          = opt.author.empty() ? "Community" : opt.author;
    payload["description"]     = opt.description;
    payload["createdUtc"]      = UtcNowIso();
    payload["engineId"]        = opt.engineId;
    payload["gameName"]        = opt.gameName;
    payload["archetype"]       = opt.archetype;
    payload["loadOrderFormat"] = opt.loadOrderFormat;
    payload["requiredTools"]   = std::move(toolsArr);
    payload["mods"]            = std::move(modsArr);
    payload["loadOrder"]       = std::move(loArr);
    payload["lockedItems"]     = std::move(lockArr);
    payload["inlineFiles"]     = std::move(inlineArr);

    std::string digest = ComputeCanonicalPayloadHash(payload);
    JsonValue::Object envelope;
    envelope["schema"]         = "stratum-modlist/1";
    envelope["manifestSha256"] = digest;
    envelope["payload"]        = std::move(payload);

    std::string serialized = SerializeJson(envelope, 2);
    EnsureDirectoriesW(ParentDirW(opt.outFilePath));
    if (!WriteUtf8File(opt.outFilePath, serialized)) {
        res.error = "write_stratumlist_failed";
        return res;
    }

    res.ok             = true;
    res.outPath        = WideToUtf8(opt.outFilePath);
    res.manifestSha256 = digest;
    res.outputBytes    = serialized.size();
    return res;
}

StratumListInspectResult InspectStratumList(const std::wstring& listPath,
                                            const std::wstring& downloadsCacheDir) {
    StratumListInspectResult res;
    std::string raw;
    if (!ReadUtf8File(listPath, raw)) {
        res.error = "cannot_read_stratumlist";
        return res;
    }
    JsonValue env;
    std::string err;
    if (!ParseJson(raw, env, err) || !env.isObject()) {
        res.error = "invalid_json:" + err;
        return res;
    }
    const JsonValue* pay = env.get("payload");
    if (!pay || !pay->isObject()) {
        res.error = "missing_payload";
        return res;
    }
    std::string declaredSha = env.get("manifestSha256") ? env.get("manifestSha256")->asString() : "";
    std::string actualSha   = ComputeCanonicalPayloadHash(pay->asObject());
    res.manifestSha256      = declaredSha;
    res.integrityOk         = (!declaredSha.empty() && ToLowA(declaredSha) == ToLowA(actualSha));

    res.name        = pay->get("name")        ? pay->get("name")->asString()        : "";
    res.version     = pay->get("version")     ? pay->get("version")->asString()     : "";
    res.author      = pay->get("author")      ? pay->get("author")->asString()      : "";
    res.description = pay->get("description") ? pay->get("description")->asString() : "";
    res.engineId    = pay->get("engineId")    ? pay->get("engineId")->asString()    : "";
    res.gameName    = pay->get("gameName")    ? pay->get("gameName")->asString()    : "";
    res.archetype   = pay->get("archetype")   ? pay->get("archetype")->asString()   : "";

    if (const auto* rt = pay->get("requiredTools"); rt && rt->isArray()) {
        for (const auto& t : rt->asArray()) if (t.isString()) res.requiredTools.push_back(t.asString());
    }
    if (const auto* inl = pay->get("inlineFiles"); inl && inl->isArray()) {
        res.inlinePatches = static_cast<uint32_t>(inl->asArray().size());
    }

    auto cacheIdx = IndexDownloadsCache(downloadsCacheDir);
    if (const auto* mods = pay->get("mods"); mods && mods->isArray()) {
        res.totalMods = static_cast<uint32_t>(mods->asArray().size());
        for (const auto& m : mods->asArray()) {
            if (!m.isObject()) continue;
            std::string src = m.get("source") ? m.get("source")->asString() : "";
            if (src == "inline_patch") { ++res.matchedInCache; continue; }
            std::string aName = m.get("archiveName") ? m.get("archiveName")->asString() : "";
            std::string mName = m.get("name")        ? m.get("name")->asString()        : "";
            if (!aName.empty() && cacheIdx.count(ToLowA(aName))) {
                ++res.matchedInCache;
            } else if (!mName.empty() && (cacheIdx.count(ToLowA(mName) + ".zip") || cacheIdx.count(ToLowA(mName) + ".7z") || cacheIdx.count(ToLowA(mName) + ".rar"))) {
                ++res.matchedInCache;
            } else {
                ++res.missingDownloads;
                res.missingArchiveNames.push_back(!aName.empty() ? aName : mName);
            }
        }
    }

    res.ok = true;
    return res;
}

StratumListInstallResult InstallOrUpgradeStratumList(const std::wstring& listPath,
                                                     const std::wstring& workspaceRoot,
                                                     const std::wstring& profilesRoot,
                                                     const std::string& targetSlugIn,
                                                     const std::wstring& gameDir,
                                                     const std::wstring& downloadsCacheDir) {
    StratumListInstallResult res;
    std::string raw;
    if (!ReadUtf8File(listPath, raw)) { res.error = "cannot_read_stratumlist"; return res; }
    JsonValue env;
    std::string err;
    if (!ParseJson(raw, env, err) || !env.isObject()) { res.error = "invalid_json"; return res; }
    const JsonValue* pay = env.get("payload");
    if (!pay || !pay->isObject()) { res.error = "missing_payload"; return res; }

    std::string declaredSha = env.get("manifestSha256") ? env.get("manifestSha256")->asString() : "";
    std::string actualSha   = ComputeCanonicalPayloadHash(pay->asObject());
    if (declaredSha.empty() || ToLowA(declaredSha) != ToLowA(actualSha)) {
        res.error = "manifest_integrity_mismatch";
        return res;
    }

    std::string packName = pay->get("name")     ? pay->get("name")->asString()     : "STRATUM_Pack";
    std::string engineId = pay->get("engineId") ? pay->get("engineId")->asString() : "fallout4";
    std::string slug     = SanitizeSlugA(targetSlugIn.empty() ? packName : targetSlugIn);

    std::wstring profDir  = profilesRoot + L"\\" + Utf8ToWide(slug);
    std::wstring profFile = profilesRoot + L"\\" + Utf8ToWide(slug) + L".stratum";
    res.profileSlug = slug;
    res.profilePath = WideToUtf8(profFile);

    // ANTI-RULE-11: If profile ALREADY exists, preserve ALL existing User Fork layers & saves!
    std::vector<std::string> preservedForkLines;
    std::string existingProfileRaw;
    if (ReadUtf8File(profFile, existingProfileRaw)) {
        res.upgraded = true;
        std::istringstream eiss(existingProfileRaw);
        std::string eln;
        while (std::getline(eiss, eln)) {
            std::string t = TrimA(eln);
            if (t.rfind("fork_layer=", 0) == 0 || t.rfind("#disabled_fork_layer=", 0) == 0) {
                preservedForkLines.push_back(t);
            }
        }
        res.preservedForkLayers = static_cast<uint32_t>(preservedForkLines.size());
    }

    EnsureDirectoriesW(profDir + L"\\mods");
    EnsureDirectoriesW(profDir + L"\\mods_patches\\_StratumConflictPatch");
    EnsureDirectoriesW(profDir + L"\\user_fork");
    EnsureDirectoriesW(profDir + L"\\overwrite\\Root");
    EnsureDirectoriesW(profDir + L"\\overwrite\\Data");
    EnsureDirectoriesW(profDir + L"\\overwrite\\ForkData");
    EnsureDirectoriesW(profDir + L"\\profile\\Documents\\Saves");
    EnsureDirectoriesW(profDir + L"\\profile\\AppData");
    EnsureDirectoriesW(profDir + L"\\snapshots");

    // Extract matched archives into profDir\mods\<modName>
    auto cacheIdx = IndexDownloadsCache(downloadsCacheDir);
    std::vector<std::pair<std::wstring, bool>> baseLayers;

    if (const auto* mods = pay->get("mods"); mods && mods->isArray()) {
        for (const auto& m : mods->asArray()) {
            if (!m.isObject()) continue;
            std::string mName   = m.get("name")        ? m.get("name")->asString()        : "";
            bool enabled        = m.get("enabled")     ? m.get("enabled")->asBool()       : true;
            std::string src     = m.get("source")      ? m.get("source")->asString()      : "";
            std::string aName   = m.get("archiveName") ? m.get("archiveName")->asString() : "";
            std::string aShaExp = m.get("archiveSha256") ? m.get("archiveSha256")->asString() : "";
            if (mName.empty()) continue;

            if (src == "inline_patch" || ToLowA(mName) == "_stratumconflictpatch") {
                baseLayers.push_back({ profDir + L"\\mods_patches\\_StratumConflictPatch", enabled });
                ++res.modsInstalled;
                continue;
            }

            std::wstring modDst = profDir + L"\\mods\\" + Utf8ToWide(mName);
            std::wstring arcPath;
            if (!aName.empty() && cacheIdx.count(ToLowA(aName))) arcPath = cacheIdx[ToLowA(aName)];
            else if (cacheIdx.count(ToLowA(mName) + ".zip"))     arcPath = cacheIdx[ToLowA(mName) + ".zip"];
            else if (cacheIdx.count(ToLowA(mName) + ".7z"))      arcPath = cacheIdx[ToLowA(mName) + ".7z"];
            else if (cacheIdx.count(ToLowA(mName) + ".rar"))     arcPath = cacheIdx[ToLowA(mName) + ".rar"];

            if (!arcPath.empty()) {
                // Verify archive SHA-256 if declared
                if (!aShaExp.empty()) {
                    uint64_t aSz = 0;
                    std::string gotSha;
                    if (!Sha256File(arcPath, gotSha, aSz) || ToLowA(gotSha) != ToLowA(aShaExp)) {
                        res.error = "archive_sha256_mismatch:" + aName;
                        return res;
                    }
                }
                if (ExtractArchiveAutoSL(arcPath, modDst)) {
                    ++res.archivesExtracted;
                    ++res.modsInstalled;
                    baseLayers.push_back({ modDst, enabled });
                } else {
                    ++res.missingArchives;
                }
            } else {
                ++res.missingArchives;
            }
        }
    }

    // Restore embedded author configs & conflict patches (Zero-DMCA inlineFiles)
    if (const auto* inl = pay->get("inlineFiles"); inl && inl->isArray()) {
        for (const auto& f : inl->asArray()) {
            if (!f.isObject()) continue;
            std::string slot = f.get("slot")    ? f.get("slot")->asString()    : "";
            std::string rel  = f.get("relPath") ? f.get("relPath")->asString() : "";
            std::string b64  = f.get("b64")     ? f.get("b64")->asString()     : "";
            if (rel.empty() || b64.empty() || rel.find("..") != std::string::npos) continue;
            std::vector<uint8_t> bytes;
            if (!Base64Decode(b64, bytes)) continue;

            std::wstring dstRoot;
            if (slot == "conflict_patch")       dstRoot = profDir + L"\\mods_patches\\_StratumConflictPatch";
            else if (slot == "profile_docs")    dstRoot = profDir + L"\\profile\\Documents";
            else if (slot == "profile_appdata") dstRoot = profDir + L"\\profile\\AppData";
            else continue;

            if (WriteBinaryFile(dstRoot + L"\\" + Utf8ToWide(rel), bytes.data(), bytes.size())) {
                ++res.inlineFilesRestored;
            }
        }
    }

    // Restore load order (plugins.txt) & Lock pins (loadorder_locks.json)
    if (const auto* lo = pay->get("loadOrder"); lo && lo->isArray() && !lo->asArray().empty()) {
        std::ostringstream oss;
        oss << "# Installed from .stratumlist (" << packName << ")\n";
        for (const auto& v : lo->asArray()) if (v.isString()) oss << v.asString() << "\n";
        WriteUtf8File(profDir + L"\\profile\\AppData\\plugins.txt", oss.str());
    }
    if (const auto* lks = pay->get("lockedItems"); lks && lks->isArray() && !lks->asArray().empty()) {
        std::set<std::string> lockSet;
        for (const auto& v : lks->asArray()) if (v.isString()) lockSet.insert(ToLowA(v.asString()));
        if (stratum::engines::SaveLockedItems(profDir, lockSet)) {
            res.locksRestored = static_cast<uint32_t>(lockSet.size());
        }
    }

    // Build / upgrade .stratum profile via active engine adapter, preserving all User Fork layers on top!
    auto adapter = stratum::engines::CreateAdapterById(engineId, workspaceRoot);
    std::vector<std::wstring> enabledDirs;
    for (const auto& bl : baseLayers) if (bl.second) enabledDirs.push_back(bl.first);
    std::string stratumText = adapter->BuildStratumProfile(slug, profDir, gameDir, enabledDirs);

    // Inject display_name header + any disabled base layers + preserved User Fork layers!
    std::string headerAdd = "# display_name=" + packName + "\n";
    if (!preservedForkLines.empty()) {
        std::string marker = "isolate=0\n";
        size_t pos = stratumText.rfind(marker);
        if (pos != std::string::npos) {
            std::ostringstream forkBlk;
            forkBlk << "# --- PRESERVED USER FORK (Anti-Rule-11) ---\n";
            for (const auto& fl : preservedForkLines) forkBlk << fl << "\n";
            stratumText.insert(pos + marker.size(), forkBlk.str());
        }
    }
    if (!WriteUtf8File(profFile, headerAdd + stratumText)) {
        res.error = "write_profile_failed";
        return res;
    }

    res.ok = true;
    return res;
}

} // namespace stratum::pack
