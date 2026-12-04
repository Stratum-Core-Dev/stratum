#include "tweak_studio.h"
#include "../pack/pack_crypto.h"
#include "../pack/pack_json.h"

#include <windows.h>
#include <algorithm>
#include <cctype>
#include <set>
#include <sstream>

using namespace stratum::pack;

namespace stratum::config {

namespace {

std::string TrimStr(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

std::string LowStr(const std::string& s) {
    std::string out = s;
    for (char& c : out) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

bool FileExistsLocal(const std::wstring& p) {
    if (p.empty()) return false;
    DWORD a = GetFileAttributesW(ToLongPathW(p).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool DirExistsLocal(const std::wstring& p) {
    if (p.empty()) return false;
    DWORD a = GetFileAttributesW(ToLongPathW(p).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool LoadSchemaJson(const TweakTargetContext& ctx, JsonValue& outSchema, std::string& outSchemaName) {
    std::vector<std::string> cands;
    if (!ctx.tweakProfile.empty()) cands.push_back(LowStr(ctx.tweakProfile));
    if (!ctx.archetype.empty() && LowStr(ctx.archetype) != LowStr(ctx.tweakProfile)) cands.push_back(LowStr(ctx.archetype));
    cands.push_back("generic");

    for (const auto& nm : cands) {
        std::wstring p = ctx.workspaceRoot + L"\\engines\\tweaks\\" + Utf8ToWide(nm) + L".json";
        std::string raw, err;
        if (ReadUtf8File(p, raw) && ParseJson(raw, outSchema, err) && outSchema.isObject()) {
            outSchemaName = nm;
            return true;
        }
    }
    return false;
}

// Parse INI file into map<lowSection, map<lowKey, value>>
std::map<std::string, std::map<std::string, std::string>> ParseIniValues(const std::string& raw) {
    std::map<std::string, std::map<std::string, std::string>> out;
    std::istringstream iss(raw);
    std::string line, curSec;
    bool firstLine = true;
    while (std::getline(iss, line)) {
        if (firstLine && line.size() >= 3 &&
            static_cast<unsigned char>(line[0]) == 0xEF &&
            static_cast<unsigned char>(line[1]) == 0xBB &&
            static_cast<unsigned char>(line[2]) == 0xBF) {
            line = line.substr(3);
        }
        firstLine = false;
        std::string tr = TrimStr(line);
        if (tr.empty() || tr[0] == ';' || tr[0] == '#') continue;
        if (tr.front() == '[' && tr.back() == ']' && tr.size() >= 2) {
            curSec = LowStr(TrimStr(tr.substr(1, tr.size() - 2)));
            continue;
        }
        size_t eq = tr.find('=');
        if (eq == std::string::npos) continue;
        std::string k = LowStr(TrimStr(tr.substr(0, eq)));
        std::string v = TrimStr(tr.substr(eq + 1));
        if (!k.empty()) out[curSec][k] = v;
    }
    return out;
}

// Lossless comment-preserving INI updater for a batch of (section, key, value) edits
std::string PatchIniText(const std::string& raw,
                         const std::vector<std::tuple<std::string, std::string, std::string>>& edits) {
    // Strip UTF-8 BOM if present
    std::string src = raw;
    if (src.size() >= 3 &&
        static_cast<unsigned char>(src[0]) == 0xEF &&
        static_cast<unsigned char>(src[1]) == 0xBB &&
        static_cast<unsigned char>(src[2]) == 0xBF) {
        src = src.substr(3);
    }

    std::vector<std::string> lines;
    {
        std::istringstream iss(src);
        std::string ln;
        while (std::getline(iss, ln)) {
            if (!ln.empty() && ln.back() == '\r') ln.pop_back();
            lines.push_back(std::move(ln));
        }
    }

    for (const auto& ed : edits) {
        const std::string& sec = std::get<0>(ed);
        const std::string& key = std::get<1>(ed);
        const std::string& val = std::get<2>(ed);
        std::string secLow = LowStr(sec);
        std::string keyLow = LowStr(key);

        std::string curSec;
        int secStartIdx = -1;
        int secLastLineIdx = -1;
        bool replaced = false;

        for (size_t i = 0; i < lines.size(); ++i) {
            std::string tr = TrimStr(lines[i]);
            if (!tr.empty() && tr.front() == '[' && tr.back() == ']' && tr.size() >= 2) {
                curSec = LowStr(TrimStr(tr.substr(1, tr.size() - 2)));
                if (curSec == secLow) {
                    secStartIdx = static_cast<int>(i);
                    secLastLineIdx = static_cast<int>(i);
                }
                continue;
            }
            if (curSec == secLow) {
                if (!tr.empty()) secLastLineIdx = static_cast<int>(i);
                if (!tr.empty() && tr[0] != ';' && tr[0] != '#') {
                    size_t eq = tr.find('=');
                    if (eq != std::string::npos) {
                        std::string k = LowStr(TrimStr(tr.substr(0, eq)));
                        if (k == keyLow) {
                            lines[i] = key + "=" + val;
                            replaced = true;
                            break;
                        }
                    }
                }
            }
        }

        if (!replaced) {
            if (secStartIdx >= 0) {
                lines.insert(lines.begin() + secLastLineIdx + 1, key + "=" + val);
            } else {
                if (!lines.empty() && !lines.back().empty()) lines.push_back("");
                lines.push_back("[" + sec + "]");
                lines.push_back(key + "=" + val);
            }
        }
    }

    std::ostringstream oss;
    for (const auto& l : lines) oss << l << "\r\n";
    return oss.str();
}

// Read Cyberpunk 2077 UserSettings.json options[] into map<lowName, stringVal>
std::map<std::string, std::string> ParseCp77UserSettings(const std::string& raw) {
    std::map<std::string, std::string> out;
    JsonValue j; std::string err;
    if (!ParseJson(raw, j, err) || !j.isObject()) return out;
    auto* dataArr = j.get("data");
    if (!dataArr || !dataArr->isArray()) return out;
    for (const auto& grp : dataArr->asArray()) {
        if (!grp.isObject()) continue;
        auto* opts = grp.get("options");
        if (!opts || !opts->isArray()) continue;
        for (const auto& opt : opts->asArray()) {
            if (!opt.isObject()) continue;
            auto* nm = opt.get("name");
            auto* vl = opt.get("value");
            if (!nm || !nm->isString() || !vl) continue;
            std::string valStr;
            if (vl->isBool()) valStr = vl->asBool() ? "1" : "0";
            else if (std::holds_alternative<int64_t>(vl->data)) valStr = std::to_string(std::get<int64_t>(vl->data));
            else if (std::holds_alternative<uint64_t>(vl->data)) valStr = std::to_string(std::get<uint64_t>(vl->data));
            else if (vl->isString()) valStr = vl->asString();
            out[LowStr(nm->asString())] = valStr;
        }
    }
    return out;
}

// Patch Cyberpunk 2077 UserSettings.json cleanly (creates minimal valid structure if file didn't exist yet)
bool PatchCp77UserSettings(const std::wstring& path,
                           const std::vector<std::pair<std::string, std::string>>& edits) {
    JsonValue j;
    std::string raw, err;
    if (!ReadUtf8File(path, raw) || !ParseJson(raw, j, err) || !j.isObject()) {
        JsonValue::Object root;
        root["version"] = static_cast<int64_t>(2);
        JsonValue::Object grp;
        grp["group_name"] = "/graphics/basic";
        grp["options"] = JsonValue::Array{};
        JsonValue::Array dArr;
        dArr.push_back(std::move(grp));
        root["data"] = std::move(dArr);
        j = std::move(root);
    }

    auto& rootObj = std::get<JsonValue::Object>(j.data);
    if (rootObj.find("data") == rootObj.end() || !rootObj["data"].isArray()) {
        JsonValue::Object grp;
        grp["group_name"] = "/graphics/basic";
        grp["options"] = JsonValue::Array{};
        JsonValue::Array dArr;
        dArr.push_back(std::move(grp));
        rootObj["data"] = std::move(dArr);
    }
    auto& dataArr = std::get<JsonValue::Array>(rootObj["data"].data);

    for (const auto& ed : edits) {
        const std::string& optName = ed.first;
        const std::string& valStr  = ed.second;
        std::string lowName = LowStr(optName);
        bool updated = false;

        for (auto& grp : dataArr) {
            if (!grp.isObject()) continue;
            auto& gObj = std::get<JsonValue::Object>(grp.data);
            auto oit = gObj.find("options");
            if (oit == gObj.end() || !oit->second.isArray()) continue;
            auto& opts = std::get<JsonValue::Array>(oit->second.data);
            for (auto& opt : opts) {
                if (!opt.isObject()) continue;
                auto& oObj = std::get<JsonValue::Object>(opt.data);
                auto nit = oObj.find("name");
                if (nit != oObj.end() && nit->second.isString() && LowStr(nit->second.asString()) == lowName) {
                    auto vit = oObj.find("value");
                    if (vit != oObj.end() && vit->second.isBool()) {
                        vit->second = (valStr == "1" || LowStr(valStr) == "true");
                    } else if (vit != oObj.end() && std::holds_alternative<int64_t>(vit->second.data)) {
                        vit->second = static_cast<int64_t>(std::strtoll(valStr.c_str(), nullptr, 10));
                    } else if (vit != oObj.end() && std::holds_alternative<uint64_t>(vit->second.data)) {
                        vit->second = static_cast<uint64_t>(std::strtoull(valStr.c_str(), nullptr, 10));
                    } else {
                        oObj["value"] = (valStr == "1" || LowStr(valStr) == "true") ? JsonValue(true)
                                      : (valStr == "0" || LowStr(valStr) == "false") ? JsonValue(false)
                                      : JsonValue(valStr);
                    }
                    updated = true;
                    break;
                }
            }
            if (updated) break;
        }
        if (!updated && !dataArr.empty() && dataArr[0].isObject()) {
            auto& gObj = std::get<JsonValue::Object>(dataArr[0].data);
            if (gObj.find("options") == gObj.end() || !gObj["options"].isArray()) gObj["options"] = JsonValue::Array{};
            auto& opts = std::get<JsonValue::Array>(gObj["options"].data);
            JsonValue::Object o;
            o["name"] = optName;
            if (valStr == "1" || valStr == "0") {
                o["type"] = "bool";
                o["value"] = (valStr == "1");
            } else {
                o["type"] = "string";
                o["value"] = valStr;
            }
            opts.push_back(std::move(o));
        }
    }

    EnsureDirectoriesW(ParentDirW(path));
    return WriteUtf8File(path, SerializeJson(j, 2));
}

void EnsureBackupMarkerBeforeEdit(const std::wstring& targetPath) {
    std::wstring bakPath = targetPath + L".stratum.orig";
    std::wstring crtPath = targetPath + L".stratum.created";
    if (FileExistsLocal(bakPath) || FileExistsLocal(crtPath)) return;
    EnsureDirectoriesW(ParentDirW(targetPath));
    if (FileExistsLocal(targetPath)) {
        CopyFileW(ToLongPathW(targetPath).c_str(), ToLongPathW(bakPath).c_str(), TRUE);
    } else {
        WriteUtf8File(crtPath, "created_by_stratum_tweak_studio\n");
    }
}

} // namespace

std::wstring ResolveTweakSlotPath(const TweakTargetContext& ctx, const std::string& slot, bool& outIsCp77Json) {
    outIsCp77Json = false;
    std::wstring docsDir = !ctx.docsProfileDir.empty() ? ctx.docsProfileDir : (ctx.profileDir + L"\\profile\\Documents");
    std::wstring appDir  = !ctx.appDataProfileDir.empty() ? ctx.appDataProfileDir : (ctx.profileDir + L"\\profile\\AppData");
    std::wstring rootOw  = !ctx.overwriteRoot.empty() ? ctx.overwriteRoot : (ctx.profileDir + L"\\overwrite\\Root");
    std::string eid = LowStr(ctx.engineId);

    if (slot == "@prefs" || slot == "@custom" || slot == "@main") {
        std::wstring prefix = L"Fallout4";
        if (eid == "skyrimse" || eid == "skyrimvr") prefix = L"Skyrim";
        else if (eid == "starfield") prefix = L"Starfield";
        else if (eid == "falloutnv" || eid == "fallout3") prefix = L"Fallout";
        else if (eid == "oblivion" || eid == "oblivionremastered") prefix = L"Oblivion";
        if (slot == "@prefs")  return docsDir + L"\\" + prefix + L"Prefs.ini";
        if (slot == "@custom") return docsDir + L"\\" + prefix + L"Custom.ini";
        return docsDir + L"\\" + prefix + L".ini";
    }
    if (slot == "@engine" || slot == "@gameuser") {
        std::wstring cfgWin = appDir + L"\\Config\\Windows";
        std::wstring cfgNoEd = appDir + L"\\Config\\WindowsNoEditor";
        std::wstring chosen = DirExistsLocal(cfgNoEd) && !DirExistsLocal(cfgWin) ? cfgNoEd : cfgWin;
        return chosen + (slot == "@engine" ? L"\\Engine.ini" : L"\\GameUserSettings.ini");
    }
    if (slot == "@usersettings") {
        if (eid == "cyberpunk2077") {
            outIsCp77Json = true;
            return appDir + L"\\UserSettings.json";
        }
        return docsDir + L"\\user.settings";
    }
    if (slot == "@bepinex") {
        return rootOw + L"\\BepInEx\\config\\BepInEx.cfg";
    }
    return ctx.profileDir + L"\\profile\\stratum_tweaks.ini";
}

bool BuildTweakStudioStateJson(const TweakTargetContext& ctx, std::string& outJson, std::string& outError) {
    JsonValue schema;
    std::string schemaName;
    if (!LoadSchemaJson(ctx, schema, schemaName)) {
        outError = "tweak_schema_not_found";
        return false;
    }

    auto* ctrlArr = schema.get("controls");
    std::map<std::string, std::wstring> slotPaths;
    std::map<std::string, bool> slotIsCp77;
    std::map<std::string, std::map<std::string, std::map<std::string, std::string>>> iniCache;
    std::map<std::string, std::map<std::string, std::string>> cp77Cache;

    bool hasBackups = false;
    if (ctrlArr && ctrlArr->isArray()) {
        for (const auto& c : ctrlArr->asArray()) {
            if (!c.isObject()) continue;
            std::string slot = c.get("slot") ? c.get("slot")->asString() : "@profile_cfg";
            if (slotPaths.count(slot)) continue;
            bool isCp = false;
            std::wstring p = ResolveTweakSlotPath(ctx, slot, isCp);
            slotPaths[slot] = p;
            slotIsCp77[slot] = isCp;
            if (FileExistsLocal(p + L".stratum.orig") || FileExistsLocal(p + L".stratum.created")) hasBackups = true;
            std::string raw;
            if (ReadUtf8File(p, raw)) {
                if (isCp) cp77Cache[slot] = ParseCp77UserSettings(raw);
                else      iniCache[slot]  = ParseIniValues(raw);
            }
        }
    }

    JsonValue::Array enrichedControls;
    uint32_t modifiedCount = 0;
    if (ctrlArr && ctrlArr->isArray()) {
        for (const auto& c : ctrlArr->asArray()) {
            if (!c.isObject()) continue;
            JsonValue::Object co = c.asObject();
            std::string slot = co.count("slot") ? co["slot"].asString() : "@profile_cfg";
            std::string sec  = co.count("section") ? co["section"].asString() : "";
            std::string key  = co.count("key") ? co["key"].asString() : "";
            std::string jNm  = co.count("jsonName") ? co["jsonName"].asString() : "";
            std::string defV = co.count("defaultVal") ? co["defaultVal"].asString() : "";

            std::string curV = defV;
            bool foundOnDisk = false;
            if (slotIsCp77[slot] && !jNm.empty()) {
                auto& cm = cp77Cache[slot];
                auto it = cm.find(LowStr(jNm));
                if (it != cm.end()) { curV = it->second; foundOnDisk = true; }
            } else {
                auto& im = iniCache[slot];
                auto sit = im.find(LowStr(sec));
                if (sit != im.end()) {
                    auto kit = sit->second.find(LowStr(key));
                    if (kit != sit->second.end()) { curV = kit->second; foundOnDisk = true; }
                }
            }
            bool isMod = foundOnDisk && (LowStr(curV) != LowStr(defV));
            if (isMod) ++modifiedCount;
            co["currentVal"]  = curV;
            co["foundOnDisk"] = foundOnDisk;
            co["modified"]    = isMod;
            enrichedControls.push_back(std::move(co));
        }
    }

    JsonValue::Object filesMap;
    for (const auto& kv : slotPaths) {
        filesMap[kv.first] = WideToUtf8(kv.second);
    }

    JsonValue::Object resp;
    resp["ok"]            = true;
    resp["schemaName"]    = schemaName;
    resp["archetype"]     = ctx.archetype;
    resp["engineId"]      = ctx.engineId;
    resp["titleEn"]       = schema.get("titleEn") ? schema.get("titleEn")->asString() : "STRATUM Tweak Studio";
    resp["titleRu"]       = schema.get("titleRu") ? schema.get("titleRu")->asString() : "Студия твиков STRATUM";
    resp["subtitleEn"]    = schema.get("subtitleEn") ? schema.get("subtitleEn")->asString() : "";
    resp["subtitleRu"]    = schema.get("subtitleRu") ? schema.get("subtitleRu")->asString() : "";
    resp["presets"]       = schema.get("presets") ? *schema.get("presets") : JsonValue(JsonValue::Array{});
    resp["controls"]      = std::move(enrichedControls);
    resp["targetFiles"]   = std::move(filesMap);
    resp["hasBackups"]    = hasBackups;
    resp["modifiedCount"] = static_cast<uint64_t>(modifiedCount);
    outJson = SerializeJson(resp, 0);
    return true;
}

TweakApplyResult ApplyTweakStudioValues(const TweakTargetContext& ctx,
                                        const std::map<std::string, std::string>& controlValues) {
    TweakApplyResult res;
    JsonValue schema;
    std::string schemaName;
    if (!LoadSchemaJson(ctx, schema, schemaName)) {
        res.error = "tweak_schema_not_found";
        return res;
    }

    auto* ctrlArr = schema.get("controls");
    if (!ctrlArr || !ctrlArr->isArray()) {
        res.error = "empty_tweak_schema";
        return res;
    }

    // Group edits by target slot
    struct SlotBatch {
        std::wstring path;
        bool isCp77 = false;
        std::vector<std::tuple<std::string, std::string, std::string>> iniEdits;
        std::vector<std::pair<std::string, std::string>> cp77Edits;
    };
    std::map<std::string, SlotBatch> batches;

    for (const auto& c : ctrlArr->asArray()) {
        if (!c.isObject()) continue;
        std::string id = c.get("id") ? c.get("id")->asString() : "";
        auto vit = controlValues.find(id);
        if (vit == controlValues.end()) continue;

        std::string slot = c.get("slot") ? c.get("slot")->asString() : "@profile_cfg";
        std::string sec  = c.get("section") ? c.get("section")->asString() : "General";
        std::string key  = c.get("key") ? c.get("key")->asString() : "";
        std::string jNm  = c.get("jsonName") ? c.get("jsonName")->asString() : key;

        auto& b = batches[slot];
        if (b.path.empty()) {
            b.path = ResolveTweakSlotPath(ctx, slot, b.isCp77);
        }
        if (b.isCp77) {
            b.cp77Edits.emplace_back(jNm, vit->second);
        } else if (!key.empty()) {
            b.iniEdits.emplace_back(sec, key, vit->second);
        }
        res.appliedKeys++;
    }

    for (const auto& kv : batches) {
        const auto& b = kv.second;
        EnsureBackupMarkerBeforeEdit(b.path);
        bool ok = false;
        if (b.isCp77) {
            ok = PatchCp77UserSettings(b.path, b.cp77Edits);
        } else {
            std::string existing;
            ReadUtf8File(b.path, existing);
            std::string patched = PatchIniText(existing, b.iniEdits);
            EnsureDirectoriesW(ParentDirW(b.path));
            ok = WriteUtf8File(b.path, patched);
        }
        if (!ok) {
            res.error = "write_failed_" + WideToUtf8(b.path);
            return res;
        }
        res.filesModified++;
        res.touchedFiles.push_back(WideToUtf8(b.path));
    }

    res.ok = true;
    return res;
}

TweakRevertResult RevertTweakStudio(const TweakTargetContext& ctx) {
    TweakRevertResult res;
    JsonValue schema;
    std::string schemaName;
    if (!LoadSchemaJson(ctx, schema, schemaName)) {
        res.error = "tweak_schema_not_found";
        return res;
    }

    std::set<std::string> slots;
    if (auto* ctrlArr = schema.get("controls"); ctrlArr && ctrlArr->isArray()) {
        for (const auto& c : ctrlArr->asArray()) {
            if (c.isObject() && c.get("slot")) slots.insert(c.get("slot")->asString());
        }
    }

    for (const auto& slot : slots) {
        bool isCp = false;
        std::wstring p = ResolveTweakSlotPath(ctx, slot, isCp);
        std::wstring bakPath = p + L".stratum.orig";
        std::wstring crtPath = p + L".stratum.created";
        if (FileExistsLocal(bakPath)) {
            if (CopyFileW(ToLongPathW(bakPath).c_str(), ToLongPathW(p).c_str(), FALSE)) {
                DeleteFileW(ToLongPathW(bakPath).c_str());
                res.filesRestored++;
                res.restoredFiles.push_back(WideToUtf8(p));
            }
        } else if (FileExistsLocal(crtPath)) {
            DeleteFileW(ToLongPathW(p).c_str());
            DeleteFileW(ToLongPathW(crtPath).c_str());
            res.filesRestored++;
            res.restoredFiles.push_back(WideToUtf8(p));
        }
    }

    res.ok = true;
    return res;
}

} // namespace stratum::config
