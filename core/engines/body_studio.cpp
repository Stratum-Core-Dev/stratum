#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "body_studio.h"
#include "../pack/pack_json.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace fs = std::filesystem;

namespace stratum::engines {

namespace {

std::wstring Utf8ToW(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string WToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::string ToLowerA(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::wstring ToLowerW(std::wstring s) {
    for (wchar_t& c : s) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        else if (c > 127) c = static_cast<wchar_t>(std::towlower(c));
    }
    return s;
}

std::string TrimA(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

std::wstring NormalizePathKeyW(const std::wstring& p) {
    std::wstring low = ToLowerW(p);
    for (wchar_t& c : low) if (c == L'/') c = L'\\';
    while (!low.empty() && low.back() == L'\\') low.pop_back();
    return low;
}

bool DirExistsW(const std::wstring& p) {
    if (p.empty()) return false;
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool FileExistsW(const std::wstring& p) {
    if (p.empty()) return false;
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool ReadFileSmallUtf8(const std::wstring& path, std::string& out, size_t maxBytes = 8 * 1024 * 1024) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || static_cast<size_t>(sz.QuadPart) > maxBytes) {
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
    if (out.size() >= 3 && (unsigned char)out[0] == 0xEF && (unsigned char)out[1] == 0xBB && (unsigned char)out[2] == 0xBF) {
        out.erase(0, 3);
    }
    return true;
}

bool WriteFileUtf8(const std::wstring& path, const std::string& content) {
    std::error_code ec;
    fs::path p(path);
    if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                           nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    BOOL ok = content.empty() ? TRUE : WriteFile(h, content.data(), static_cast<DWORD>(content.size()), &wr, nullptr);
    CloseHandle(h);
    return ok != FALSE && wr == content.size();
}

std::string XmlDecode(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '&') {
            if (in.compare(i, 5, "&amp;") == 0) { out.push_back('&'); i += 4; continue; }
            if (in.compare(i, 4, "&lt;") == 0) { out.push_back('<'); i += 3; continue; }
            if (in.compare(i, 4, "&gt;") == 0) { out.push_back('>'); i += 3; continue; }
            if (in.compare(i, 6, "&quot;") == 0) { out.push_back('"'); i += 5; continue; }
            if (in.compare(i, 6, "&apos;") == 0) { out.push_back('\''); i += 5; continue; }
            if (i + 3 < in.size() && in[i + 1] == '#') {
                size_t semi = in.find(';', i + 2);
                if (semi != std::string::npos && semi - i <= 8) {
                    int code = 0;
                    if (in[i + 2] == 'x' || in[i + 2] == 'X') {
                        code = std::strtol(in.substr(i + 3, semi - i - 3).c_str(), nullptr, 16);
                    } else {
                        code = std::strtol(in.substr(i + 2, semi - i - 2).c_str(), nullptr, 10);
                    }
                    if (code > 0 && code < 128) {
                        out.push_back(static_cast<char>(code));
                        i = semi;
                        continue;
                    }
                }
            }
        }
        out.push_back(in[i]);
    }
    return out;
}

std::string XmlEscape(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 16);
    for (char c : in) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&apos;"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

// Extracts attribute value from a single XML opening tag string (e.g. `<Preset name="Foo" set="Bar">`).
std::string GetXmlAttr(const std::string& tag, const std::string& attrName) {
    std::string lowTag = ToLowerA(tag);
    std::string needle = ToLowerA(attrName) + "=";
    size_t pos = 0;
    while ((pos = lowTag.find(needle, pos)) != std::string::npos) {
        if (pos > 0 && lowTag[pos - 1] != ' ' && lowTag[pos - 1] != '\t' &&
            lowTag[pos - 1] != '\r' && lowTag[pos - 1] != '\n') {
            pos += needle.size();
            continue;
        }
        size_t valStart = pos + needle.size();
        while (valStart < tag.size() && (tag[valStart] == ' ' || tag[valStart] == '\t')) ++valStart;
        if (valStart >= tag.size()) return {};
        char q = tag[valStart];
        if (q == '"' || q == '\'') {
            size_t endQ = tag.find(q, valStart + 1);
            if (endQ == std::string::npos) return {};
            return XmlDecode(tag.substr(valStart + 1, endQ - valStart - 1));
        }
        pos += needle.size();
    }
    return {};
}

// Extracts inner text of `<TagName ...>TEXT</TagName>` within block.
std::string GetXmlElementText(const std::string& block, const std::string& elemName) {
    std::string low = ToLowerA(block);
    std::string openNeedle = "<" + ToLowerA(elemName);
    size_t p = 0;
    while ((p = low.find(openNeedle, p)) != std::string::npos) {
        size_t after = p + openNeedle.size();
        if (after < low.size() && low[after] != '>' && low[after] != ' ' && low[after] != '\t' && low[after] != '/') {
            p = after;
            continue;
        }
        size_t gt = low.find('>', after);
        if (gt == std::string::npos) return {};
        if (gt > 0 && low[gt - 1] == '/') return {}; // self-closing
        std::string closeNeedle = "</" + ToLowerA(elemName) + ">";
        size_t cl = low.find(closeNeedle, gt + 1);
        if (cl == std::string::npos) return {};
        return XmlDecode(TrimA(block.substr(gt + 1, cl - (gt + 1))));
    }
    return {};
}

std::string InferModNameFromLayer(const std::wstring& layerDir) {
    std::error_code ec;
    fs::path p(layerDir);
    std::wstring name = p.filename().wstring();
    if (ToLowerW(name) == L"data" && p.has_parent_path()) {
        name = p.parent_path().filename().wstring();
    }
    return WToUtf8(name);
}

std::string ClassifyBodyFamily(const std::string& presetName, const std::string& baseSet, const std::vector<std::string>& groups) {
    std::string joined = ToLowerA(presetName + " " + baseSet);
    for (const auto& g : groups) joined += " " + ToLowerA(g);
    if (joined.find("3bbb") != std::string::npos || joined.find("3ba") != std::string::npos) return "3BA / 3BBB";
    if (joined.find("bhunp") != std::string::npos || joined.find("unp") != std::string::npos) return "BHUNP / UNP";
    if (joined.find("bodytalk") != std::string::npos || joined.find("himbo") != std::string::npos ||
        joined.find("sos") != std::string::npos || joined.find("male") != std::string::npos) return "BodyTalk / Male";
    if (joined.find("fusion") != std::string::npos) return "Fusion Girl";
    if (joined.find("cbbe") != std::string::npos) return "CBBE";
    return "Other";
}

bool IsLikelyBodyOutfit(const std::string& name, const std::string& outputPath, const std::string& outputFile) {
    std::string n = ToLowerA(name);
    std::string op = ToLowerA(outputPath);
    std::string of = ToLowerA(outputFile);
    if (op.find("characterassets") != std::string::npos ||
        of.find("femalebody") != std::string::npos ||
        of.find("malebody") != std::string::npos ||
        of.find("femalehands") != std::string::npos ||
        of.find("femalefeet") != std::string::npos ||
        of.find("1stpersonfemale") != std::string::npos) {
        return true;
    }
    if (n.find("cbbe body") != std::string::npos || n.find("3ba") != std::string::npos ||
        n.find("3bbb") != std::string::npos || n.find("bhunp") != std::string::npos ||
        n.find("bodytalk") != std::string::npos || n.find("fusion girl") != std::string::npos ||
        n.find("hands") != std::string::npos || n.find("feet") != std::string::npos ||
        n.find("nevernude") != std::string::npos || n.find("underwear") != std::string::npos ||
        n.find("physics") != std::string::npos) {
        return true;
    }
    return false;
}

int ClampScore(double v) {
    if (v < 5.0) return 5;
    if (v > 100.0) return 100;
    return static_cast<int>(std::lround(v));
}

void ComputePresetSilhouette(const std::vector<std::pair<std::string, double>>& sliders, BodySlidePreset& p) {
    double bust = 50.0;
    double waist = 50.0;
    double hips = 50.0;
    bool allZero = true;

    for (const auto& [rawName, val] : sliders) {
        if (std::fabs(val) > 0.01) allZero = false;
        std::string k = ToLowerA(rawName);
        double d = val * 0.45; // 100 slider -> +45 visual shift
        if (k == "breasts" || k == "breastsnewsh" || k == "breastssh" || k == "breastsfantasy" || k == "bigtorso") {
            bust += d * 0.65;
        } else if (k == "breastssmall" || k == "breastsflat" || k == "breastsflatness") {
            bust -= d * 0.65;
        } else if (k == "pushup" || k == "breastscleavage" || k == "breastgravity2") {
            bust += d * 0.15;
        } else if (k == "waist" || k == "slimwaist") {
            waist -= d * 0.55; // Higher Waist slider in CBBE = narrower waist
        } else if (k == "chubbywaist" || k == "belly" || k == "applecheeks" || k == "pregnancybelly" || k == "widewaistline") {
            waist += d * 0.55;
        } else if (k == "butt" || k == "buttshape2" || k == "bigbutt" || k == "chubbybutt" || k == "hipbone" || k == "hips") {
            hips += d * 0.50;
        } else if (k == "thighs" || k == "chubbylegs" || k == "doublemelon") {
            hips += d * 0.25;
        } else if (k == "buttsmall" || k == "slimthighs") {
            hips -= d * 0.50;
        }
    }

    std::string lowName = ToLowerA(p.name);
    p.isZeroed = (lowName.find("zeroed") != std::string::npos ||
                  lowName.find("zero slider") != std::string::npos ||
                  (sliders.empty() && lowName.find("zero") != std::string::npos) ||
                  (!sliders.empty() && allZero));
    if (p.isZeroed) {
        p.bust = 50;
        p.waist = 50;
        p.hips = 50;
    } else {
        p.bust = ClampScore(bust);
        p.waist = ClampScore(waist);
        p.hips = ClampScore(hips);
    }
}

void ParsePresetsFile(const std::wstring& xmlFile,
                      const std::string& modName,
                      std::unordered_set<std::string>& seenPresetsLower,
                      std::vector<BodySlidePreset>& outPresets) {
    std::string raw;
    if (!ReadFileSmallUtf8(xmlFile, raw)) return;
    std::string low = ToLowerA(raw);
    std::string xmlUtf8 = WToUtf8(xmlFile);

    size_t pos = 0;
    while ((pos = low.find("<preset", pos)) != std::string::npos) {
        size_t after = pos + 7;
        if (after < low.size() && low[after] != ' ' && low[after] != '\t' && low[after] != '>' && low[after] != '\r' && low[after] != '\n') {
            pos = after;
            continue;
        }
        size_t openEnd = low.find('>', after);
        if (openEnd == std::string::npos) break;
        bool selfClosing = (openEnd > pos && raw[openEnd - 1] == '/');
        std::string openTag = raw.substr(pos, openEnd - pos + 1);

        size_t bodyEnd = openEnd + 1;
        if (!selfClosing) {
            size_t cl = low.find("</preset>", openEnd + 1);
            if (cl == std::string::npos) break;
            bodyEnd = cl;
            pos = cl + 9;
        } else {
            pos = openEnd + 1;
        }

        std::string pName = TrimA(GetXmlAttr(openTag, "name"));
        if (pName.empty()) continue;
        std::string key = ToLowerA(pName);
        if (seenPresetsLower.count(key)) continue;

        BodySlidePreset pr;
        pr.name = pName;
        pr.baseSet = TrimA(GetXmlAttr(openTag, "set"));
        pr.modName = modName;
        pr.xmlPath = xmlUtf8;

        std::vector<std::pair<std::string, double>> sliders;
        if (!selfClosing && bodyEnd > openEnd + 1) {
            std::string body = raw.substr(openEnd + 1, bodyEnd - (openEnd + 1));
            std::string lowBody = ToLowerA(body);

            // Parse <Group name="..."/>
            size_t gp = 0;
            while ((gp = lowBody.find("<group", gp)) != std::string::npos) {
                size_t ge = lowBody.find('>', gp);
                if (ge == std::string::npos) break;
                std::string gName = TrimA(GetXmlAttr(body.substr(gp, ge - gp + 1), "name"));
                if (!gName.empty()) pr.groups.push_back(gName);
                gp = ge + 1;
            }

            // Parse <SetSlider name="..." size="big" value="..."/>
            size_t sp = 0;
            while ((sp = lowBody.find("<setslider", sp)) != std::string::npos) {
                size_t se = lowBody.find('>', sp);
                if (se == std::string::npos) break;
                std::string sTag = body.substr(sp, se - sp + 1);
                std::string sName = TrimA(GetXmlAttr(sTag, "name"));
                std::string sSize = ToLowerA(TrimA(GetXmlAttr(sTag, "size")));
                std::string sVal = TrimA(GetXmlAttr(sTag, "value"));
                if (!sName.empty() && !sVal.empty() && (sSize.empty() || sSize == "big")) {
                    double v = std::strtod(sVal.c_str(), nullptr);
                    sliders.emplace_back(sName, v);
                }
                sp = se + 1;
            }
        }

        pr.family = ClassifyBodyFamily(pr.name, pr.baseSet, pr.groups);
        ComputePresetSilhouette(sliders, pr);
        seenPresetsLower.insert(key);
        outPresets.push_back(std::move(pr));
    }
}

void ParseGroupsFile(const std::wstring& xmlFile,
                     std::unordered_map<std::string, std::vector<std::string>>& memberToGroups,
                     std::map<std::string, std::unordered_set<std::string>>& groupMembers) {
    std::string raw;
    if (!ReadFileSmallUtf8(xmlFile, raw)) return;
    std::string low = ToLowerA(raw);

    size_t pos = 0;
    while ((pos = low.find("<group", pos)) != std::string::npos) {
        size_t after = pos + 6;
        if (after < low.size() && low[after] != ' ' && low[after] != '\t' && low[after] != '>') {
            pos = after;
            continue;
        }
        size_t openEnd = low.find('>', after);
        if (openEnd == std::string::npos) break;
        if (raw[openEnd - 1] == '/') { pos = openEnd + 1; continue; }
        size_t cl = low.find("</group>", openEnd + 1);
        if (cl == std::string::npos) break;

        std::string gName = TrimA(GetXmlAttr(raw.substr(pos, openEnd - pos + 1), "name"));
        std::string body = raw.substr(openEnd + 1, cl - (openEnd + 1));
        std::string lowBody = ToLowerA(body);
        pos = cl + 8;
        if (gName.empty()) continue;

        size_t mp = 0;
        while ((mp = lowBody.find("<member", mp)) != std::string::npos) {
            size_t me = lowBody.find('>', mp);
            if (me == std::string::npos) break;
            std::string mName = TrimA(GetXmlAttr(body.substr(mp, me - mp + 1), "name"));
            if (!mName.empty()) {
                std::string mLow = ToLowerA(mName);
                auto& gv = memberToGroups[mLow];
                if (std::find(gv.begin(), gv.end(), gName) == gv.end()) gv.push_back(gName);
                groupMembers[gName].insert(mLow);
            }
            mp = me + 1;
        }
    }
}

void ParseOspFile(const std::wstring& ospFile,
                  const std::string& modName,
                  const std::unordered_map<std::string, std::vector<std::string>>& memberToGroups,
                  std::unordered_set<std::string>& seenOutfitsLower,
                  std::vector<BodySlideOutfit>& outOutfits) {
    std::string raw;
    if (!ReadFileSmallUtf8(ospFile, raw)) return;
    std::string low = ToLowerA(raw);

    size_t pos = 0;
    while ((pos = low.find("<sliderset", pos)) != std::string::npos) {
        size_t after = pos + 10;
        if (after < low.size() && low[after] != ' ' && low[after] != '\t' && low[after] != '>') {
            pos = after;
            continue;
        }
        size_t openEnd = low.find('>', after);
        if (openEnd == std::string::npos) break;
        if (raw[openEnd - 1] == '/') { pos = openEnd + 1; continue; }
        size_t cl = low.find("</sliderset>", openEnd + 1);
        if (cl == std::string::npos) break;

        std::string sName = TrimA(GetXmlAttr(raw.substr(pos, openEnd - pos + 1), "name"));
        std::string body = raw.substr(openEnd + 1, cl - (openEnd + 1));
        pos = cl + 12;

        if (sName.empty()) continue;
        std::string key = ToLowerA(sName);
        if (seenOutfitsLower.count(key)) continue;

        BodySlideOutfit o;
        o.name = sName;
        o.modName = modName;
        o.outputPath = GetXmlElementText(body, "OutputPath");
        o.outputFile = GetXmlElementText(body, "OutputFile");
        auto it = memberToGroups.find(key);
        if (it != memberToGroups.end()) o.groups = it->second;
        o.isBody = IsLikelyBodyOutfit(o.name, o.outputPath, o.outputFile);

        seenOutfitsLower.insert(key);
        outOutfits.push_back(std::move(o));
    }
}

struct BodySlideSourceRoot {
    std::wstring bsDir;
    std::string modName;
};

std::vector<BodySlideSourceRoot> CollectBodySlideSourceRoots(const std::vector<std::wstring>& activeLayers,
                                                             const std::wstring& outputDir,
                                                             const std::wstring& bodySlideExeDir) {
    std::vector<BodySlideSourceRoot> roots;
    std::unordered_set<std::wstring> seen;
    std::wstring outKey = NormalizePathKeyW(outputDir);

    auto tryAdd = [&](const std::wstring& candDir, const std::string& modName) {
        if (!DirExistsW(candDir)) return;
        std::wstring k = NormalizePathKeyW(candDir);
        if (seen.count(k)) return;
        seen.insert(k);
        roots.push_back(BodySlideSourceRoot{ candDir, modName });
    };

    for (const auto& layer : activeLayers) {
        std::wstring lk = NormalizePathKeyW(layer);
        if (!outKey.empty() && lk == outKey) continue;
        if (lk.find(L"_bs_vfs_cfg") != std::wstring::npos || lk.find(L"_bs_vfs_ow") != std::wstring::npos) continue;
        std::string modName = InferModNameFromLayer(layer);
        tryAdd(layer + L"\\Tools\\BodySlide", modName);
        tryAdd(layer + L"\\Data\\Tools\\BodySlide", modName);
        // Also support direct BodySlide root if someone mounted a standalone Tools\BodySlide dir
        if (DirExistsW(layer + L"\\SliderSets") || DirExistsW(layer + L"\\SliderPresets")) {
            tryAdd(layer, modName);
        }
    }

    if (!bodySlideExeDir.empty() && DirExistsW(bodySlideExeDir)) {
        tryAdd(bodySlideExeDir, "BodySlide");
    }
    return roots;
}

std::wstring FindBodySlideExeInternal(const std::wstring& workspaceRoot,
                                      const std::wstring& profileDir,
                                      const std::wstring& dataDir,
                                      const std::vector<std::wstring>& activeLayers,
                                      const std::string& boundExe) {
    if (!boundExe.empty()) {
        std::wstring w = Utf8ToW(boundExe);
        if (FileExistsW(w)) return w;
    }

    auto checkBsDir = [](const std::wstring& dir) -> std::wstring {
        if (!DirExistsW(dir)) return {};
        const wchar_t* cands[] = { L"BodySlide x64.exe", L"BodySlide.exe" };
        for (const wchar_t* c : cands) {
            std::wstring p = dir + L"\\" + c;
            if (FileExistsW(p)) return p;
        }
        return {};
    };

    // 1. Active VFS layers
    for (const auto& layer : activeLayers) {
        if (auto f = checkBsDir(layer + L"\\Tools\\BodySlide"); !f.empty()) return f;
        if (auto f = checkBsDir(layer + L"\\Data\\Tools\\BodySlide"); !f.empty()) return f;
        if (auto f = checkBsDir(layer); !f.empty()) return f;
    }

    // 2. Profile mods/ and user_fork/ (even if installed as unpacked mod folder)
    std::error_code ec;
    const wchar_t* scanRoots[] = { L"mods", L"user_fork" };
    for (const wchar_t* sub : scanRoots) {
        fs::path root = fs::path(profileDir) / sub;
        if (!fs::exists(root, ec) || !fs::is_directory(root, ec)) continue;
        for (const auto& entry : fs::directory_iterator(root, ec)) {
            if (!entry.is_directory(ec)) continue;
            std::wstring base = entry.path().wstring();
            if (auto f = checkBsDir(base + L"\\Tools\\BodySlide"); !f.empty()) return f;
            if (auto f = checkBsDir(base + L"\\Data\\Tools\\BodySlide"); !f.empty()) return f;
            if (auto f = checkBsDir(base); !f.empty()) return f;
        }
    }

    // 3. Workspace tools\bodyslide & Game Data\Tools\BodySlide
    if (!workspaceRoot.empty()) {
        if (auto f = checkBsDir(workspaceRoot + L"\\tools\\bodyslide"); !f.empty()) return f;
        if (auto f = checkBsDir(workspaceRoot + L"\\tools\\bodyslide\\Tools\\BodySlide"); !f.empty()) return f;
    }
    if (!dataDir.empty()) {
        if (auto f = checkBsDir(dataDir + L"\\Tools\\BodySlide"); !f.empty()) return f;
    }
    return {};
}

void CountOutputFiles(const std::wstring& outputDir, int& nifCount, int& triCount, uint64_t& totalBytes) {
    nifCount = 0;
    triCount = 0;
    totalBytes = 0;
    std::error_code ec;
    if (!fs::exists(outputDir, ec) || !fs::is_directory(outputDir, ec)) return;
    for (const auto& entry : fs::recursive_directory_iterator(outputDir, fs::directory_options::skip_permission_denied, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        std::wstring ext = ToLowerW(entry.path().extension().wstring());
        if (ext == L".nif") {
            ++nifCount;
            totalBytes += entry.file_size(ec);
        } else if (ext == L".tri") {
            ++triCount;
            totalBytes += entry.file_size(ec);
        }
    }
}

std::string CurrentUtcIso8601() {
    std::time_t now = std::time(nullptr);
    std::tm utc{};
    gmtime_s(&utc, &now);
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02dZ",
                  utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday,
                  utc.tm_hour, utc.tm_min, utc.tm_sec);
    return buf;
}

std::wstring QuoteWinArg(const std::wstring& a) {
    if (a.empty()) return L"\"\"";
    bool need = (a.find_first_of(L" \t\"") != std::wstring::npos);
    if (!need) return a;
    std::wstring out = L"\"";
    for (wchar_t c : a) {
        if (c == L'"') out += L"\\\"";
        else out.push_back(c);
    }
    if (!out.empty() && out.back() == L'\\') out.push_back(L'\\');
    out.push_back(L'"');
    return out;
}

std::string ReadTailLines(const std::wstring& path, size_t maxChars = 1200) {
    std::string raw;
    if (!ReadFileSmallUtf8(path, raw, 2 * 1024 * 1024)) return {};
    if (raw.size() <= maxChars) return raw;
    return raw.substr(raw.size() - maxChars);
}

} // namespace

int BodySlideTargetGameCode(const std::string& engineId, std::string* outGameTag) {
    std::string id = ToLowerA(engineId);
    auto ret = [&](int code, const char* tag) {
        if (outGameTag) *outGameTag = tag;
        return code;
    };
    if (id == "fallout3" || id == "fo3") return ret(0, "Fallout3");
    if (id == "falloutnv" || id == "fnv") return ret(1, "FalloutNewVegas");
    if (id == "skyrim" || id == "skyrimle") return ret(2, "Skyrim");
    if (id == "fallout4" || id == "fo4") return ret(3, "Fallout4");
    if (id == "skyrimse" || id == "skyrim_se" || id == "skyrim_ae") return ret(4, "SkyrimSpecialEdition");
    if (id == "fallout4vr" || id == "fo4vr") return ret(5, "Fallout4VR");
    if (id == "skyrimvr") return ret(6, "SkyrimVR");
    if (id == "oblivion") return ret(8, "Oblivion");
    if (id == "starfield") return ret(9, "Starfield");
    if (outGameTag) outGameTag->clear();
    return -1;
}

std::wstring GetBodyStudioOutputDir(const std::wstring& profileDir) {
    return profileDir + L"\\mods_generated\\BodySlide_Output";
}

BodyStudioInspectResult InspectBodyStudio(const std::wstring& workspaceRoot,
                                          const std::wstring& profileDir,
                                          const std::wstring& dataDir,
                                          const std::string& engineId,
                                          const std::vector<std::wstring>& activeLayers,
                                          const std::string& boundBodySlideExe,
                                          bool outputLayerMounted) {
    BodyStudioInspectResult res;
    res.engineId = engineId;
    res.targetGameCode = BodySlideTargetGameCode(engineId, &res.targetGameTag);
    res.supported = (res.targetGameCode >= 0);

    std::wstring outDir = GetBodyStudioOutputDir(profileDir);
    res.outputDir = WToUtf8(outDir);
    res.outputLayerMounted = outputLayerMounted;
    CountOutputFiles(outDir, res.outputNifCount, res.outputTriCount, res.outputTotalBytes);

    // Read last build metadata if present
    std::string metaRaw;
    if (ReadFileSmallUtf8(outDir + L"\\.stratum_bodyslide_meta.json", metaRaw, 64 * 1024)) {
        stratum::pack::JsonValue jv;
        std::string metaErr;
        if (stratum::pack::ParseJson(metaRaw, jv, metaErr)) {
            if (auto* p = jv.get("presetName")) res.lastPreset = p->asString();
            if (auto* t = jv.get("builtAt")) res.lastBuiltAt = t->asString();
            if (auto* n = jv.get("outfitsRequested")) res.lastOutfitsRequested = static_cast<int>(n->asUint64());
        }
    }

    if (!res.supported) {
        res.ok = true;
        return res;
    }

    std::wstring bsExe = FindBodySlideExeInternal(workspaceRoot, profileDir, dataDir, activeLayers, boundBodySlideExe);
    if (!bsExe.empty()) {
        res.bodySlideFound = true;
        res.bodySlideExe = WToUtf8(bsExe);
        fs::path p(bsExe);
        res.bodySlideDir = WToUtf8(p.parent_path().wstring());
    }

    // Detect BodyGen / OBody across active layers
    for (const auto& layer : activeLayers) {
        if (DirExistsW(layer + L"\\F4SE\\Plugins\\F4EE\\BodyGen") ||
            DirExistsW(layer + L"\\SKSE\\Plugins\\CharGen\\BodyGen") ||
            DirExistsW(layer + L"\\SKSE\\Plugins\\OBody") ||
            FileExistsW(layer + L"\\SKSE\\Plugins\\OBody.dll")) {
            res.bodyGenDetected = true;
            res.bodyGenModName = InferModNameFromLayer(layer);
            break;
        }
    }

    std::wstring bsDirW = res.bodySlideFound ? Utf8ToW(res.bodySlideDir) : L"";
    auto sourceRoots = CollectBodySlideSourceRoots(activeLayers, outDir, bsDirW);
    res.sourceLayerCount = static_cast<int>(sourceRoots.size());

    // Pass 1: SliderGroups\*.xml (build outfit -> group map across all active layers)
    std::unordered_map<std::string, std::vector<std::string>> memberToGroups;
    std::map<std::string, std::unordered_set<std::string>> groupMembers;
    std::error_code ec;
    for (const auto& sr : sourceRoots) {
        fs::path gDir = fs::path(sr.bsDir) / L"SliderGroups";
        if (!fs::exists(gDir, ec) || !fs::is_directory(gDir, ec)) continue;
        for (const auto& entry : fs::directory_iterator(gDir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            if (ToLowerW(entry.path().extension().wstring()) != L".xml") continue;
            ParseGroupsFile(entry.path().wstring(), memberToGroups, groupMembers);
        }
    }

    // Pass 2: SliderPresets\*.xml
    std::unordered_set<std::string> seenPresets;
    for (const auto& sr : sourceRoots) {
        fs::path pDir = fs::path(sr.bsDir) / L"SliderPresets";
        if (!fs::exists(pDir, ec) || !fs::is_directory(pDir, ec)) continue;
        for (const auto& entry : fs::directory_iterator(pDir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            if (ToLowerW(entry.path().extension().wstring()) != L".xml") continue;
            ParsePresetsFile(entry.path().wstring(), sr.modName, seenPresets, res.presets);
        }
    }

    // Pass 3: SliderSets\*.osp
    std::unordered_set<std::string> seenOutfits;
    for (const auto& sr : sourceRoots) {
        fs::path sDir = fs::path(sr.bsDir) / L"SliderSets";
        if (!fs::exists(sDir, ec) || !fs::is_directory(sDir, ec)) continue;
        for (const auto& entry : fs::directory_iterator(sDir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            if (ToLowerW(entry.path().extension().wstring()) != L".osp") continue;
            ParseOspFile(entry.path().wstring(), sr.modName, memberToGroups, seenOutfits, res.outfits);
        }
    }

    // Compute accurate group counts ONLY for outfits actually present in active layers!
    std::map<std::string, int> activeGroupCounts;
    for (const auto& o : res.outfits) {
        for (const auto& g : o.groups) activeGroupCounts[g]++;
    }
    for (const auto& [gName, cnt] : activeGroupCounts) {
        res.groups.push_back(BodySlideGroup{ gName, cnt });
    }
    std::sort(res.groups.begin(), res.groups.end(), [](const BodySlideGroup& a, const BodySlideGroup& b) {
        if (a.memberCount != b.memberCount) return a.memberCount > b.memberCount;
        return ToLowerA(a.name) < ToLowerA(b.name);
    });

    // Pick recommended preset (Zeroed Sliders when BodyGen is active)
    for (const auto& pr : res.presets) {
        if (pr.isZeroed) {
            if (res.recommendedPreset.empty() || ToLowerA(pr.name).find("cbbe zeroed") != std::string::npos) {
                res.recommendedPreset = pr.name;
            }
        }
    }

    // Sort presets: Zeroed first if BodyGen detected, then alphabetical
    std::sort(res.presets.begin(), res.presets.end(), [&](const BodySlidePreset& a, const BodySlidePreset& b) {
        if (res.bodyGenDetected && a.isZeroed != b.isZeroed) return a.isZeroed > b.isZeroed;
        return ToLowerA(a.name) < ToLowerA(b.name);
    });

    // Sort outfits: Body outfits first, then by modName, then by outfit name
    std::sort(res.outfits.begin(), res.outfits.end(), [](const BodySlideOutfit& a, const BodySlideOutfit& b) {
        if (a.isBody != b.isBody) return a.isBody > b.isBody;
        std::string ma = ToLowerA(a.modName), mb = ToLowerA(b.modName);
        if (ma != mb) return ma < mb;
        return ToLowerA(a.name) < ToLowerA(b.name);
    });

    res.ok = true;
    return res;
}

bool PrepareBodySlideVfsSession(const std::wstring& profilePath,
                                const std::wstring& profileDir,
                                const std::wstring& dataDir,
                                const std::string& engineId,
                                const std::vector<std::wstring>& activeLayers,
                                const std::wstring& bodySlideExePath,
                                const std::wstring& outputDir,
                                std::wstring& outSessionStratumPath,
                                std::wstring& outSessionOwDir,
                                std::string& outError) {
    std::string gameTag;
    int gameCode = BodySlideTargetGameCode(engineId, &gameTag);
    if (gameCode < 0) {
        outError = "Engine does not support BodySlide: " + engineId;
        return false;
    }
    if (!FileExistsW(bodySlideExePath)) {
        outError = "BodySlide executable not found: " + WToUtf8(bodySlideExePath);
        return false;
    }

    std::error_code ec;
    std::wstring genDir = profileDir + L"\\mods_generated";
    std::wstring cfgLayerRoot = genDir + L"\\_bs_vfs_cfg";
    std::wstring cfgBsDir = cfgLayerRoot + L"\\Tools\\BodySlide";
    outSessionOwDir = genDir + L"\\_bs_vfs_ow";
    fs::create_directories(cfgBsDir, ec);
    fs::create_directories(outSessionOwDir, ec);
    fs::create_directories(outputDir, ec);

    std::string dataWithSlash = WToUtf8(dataDir);
    if (!dataWithSlash.empty() && dataWithSlash.back() != '\\') dataWithSlash.push_back('\\');
    std::string outWithSlash = WToUtf8(outputDir);
    if (!outWithSlash.empty() && outWithSlash.back() != '\\') outWithSlash.push_back('\\');

    // Write native BodySlide <Config> XML overlay (never touches original mod Config.xml!)
    std::ostringstream cfgXml;
    cfgXml << "<Config>\n"
           << "    <TargetGame>" << gameCode << "</TargetGame>\n"
           << "    <WarnMissingGamePath>false</WarnMissingGamePath>\n"
           << "    <BSATextureScan>false</BSATextureScan>\n"
           << "    <GameDataPaths>\n"
           << "        <" << gameTag << ">" << XmlEscape(dataWithSlash) << "</" << gameTag << ">\n"
           << "    </GameDataPaths>\n"
           << "    <GameDataPath>" << XmlEscape(dataWithSlash) << "</GameDataPath>\n"
           << "    <OutputDataPath>" << XmlEscape(outWithSlash) << "</OutputDataPath>\n"
           << "    <LogLevel>3</LogLevel>\n"
           << "    <Language>-1</Language>\n"
           << "    <DefaultGroups includeInBuild=\"true\"></DefaultGroups>\n"
           << "</Config>\n";

    if (!WriteFileUtf8(cfgBsDir + L"\\Config.xml", cfgXml.str())) {
        outError = "Failed to write virtual BodySlide Config.xml";
        return false;
    }

    std::string origStratum;
    if (!ReadFileSmallUtf8(profilePath, origStratum)) {
        outError = "Failed to read profile manifest: " + WToUtf8(profilePath);
        return false;
    }

    std::wstring bsPhysicalDir = fs::path(bodySlideExePath).parent_path().wstring();
    std::wstring bsPhysicalKey = NormalizePathKeyW(bsPhysicalDir);
    std::wstring dataKey = NormalizePathKeyW(dataDir);

    auto sourceRoots = CollectBodySlideSourceRoots(activeLayers, outputDir, L"");

    // Emit session .stratum:
    // 1) All original roots (with cfgLayerRoot added at top of Data root)
    // 2) Virtualized [root] mapped to BodySlide's own physical directory so BodySlide.exe sees
    //    our Config.xml AND every active mod's SliderPresets / SliderGroups / SliderSets / ShapeData!
    std::istringstream iss(origStratum);
    std::ostringstream oss;
    std::string line;
    bool inDataRoot = false;
    bool insertedCfgInData = false;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string t = TrimA(line);
        oss << line << "\n";
        if (t == "[root]") {
            inDataRoot = false;
        } else if (t.rfind("virtual=", 0) == 0) {
            std::wstring vk = NormalizePathKeyW(Utf8ToW(TrimA(t.substr(8))));
            inDataRoot = (!dataKey.empty() && vk == dataKey);
        } else if (inDataRoot && !insertedCfgInData && t.rfind("isolate=", 0) == 0) {
            oss << "layer=" << WToUtf8(cfgLayerRoot) << "\n";
            insertedCfgInData = true;
        }
    }

    oss << "\n[root]\n"
        << "virtual=" << WToUtf8(bsPhysicalDir) << "\n"
        << "overwrite=" << WToUtf8(outSessionOwDir) << "\n"
        << "isolate=0\n"
        << "layer=" << WToUtf8(cfgBsDir) << "\n";
    for (const auto& sr : sourceRoots) {
        if (NormalizePathKeyW(sr.bsDir) == bsPhysicalKey) continue;
        oss << "layer=" << WToUtf8(sr.bsDir) << "\n";
    }

    outSessionStratumPath = genDir + L"\\_bs_session.stratum";
    if (!WriteFileUtf8(outSessionStratumPath, oss.str())) {
        outError = "Failed to write temporary BodySlide VFS session manifest";
        return false;
    }
    return true;
}

BodyStudioBuildResult RunBodyStudioBuild(const BodyStudioBuildRequest& req,
                                         const std::wstring& runnerExePath,
                                         const std::wstring& vfsDllPath,
                                         std::atomic<bool>& cancelFlag,
                                         std::function<void(const BodyStudioBuildProgress&)> onProgress) {
    BodyStudioBuildResult res;
    auto tStart = std::chrono::steady_clock::now();

    std::wstring outDir = GetBodyStudioOutputDir(req.profileDir);
    res.outputDir = WToUtf8(outDir);

    std::wstring bsExe = FindBodySlideExeInternal(req.workspaceRoot, req.profileDir, req.dataDir,
                                                  req.activeLayers, req.bodySlideExe);
    if (bsExe.empty() || !FileExistsW(bsExe)) {
        res.error = "BodySlide executable not found. Install BodySlide from Tool Hub or add it as a mod first.";
        return res;
    }

    std::string mode = req.mode.empty() ? "outfits" : ToLowerA(req.mode);
    if (mode == "group" && req.groupName.empty()) {
        res.error = "No slider group specified";
        return res;
    }
    if (mode != "group" && req.outfits.empty()) {
        res.error = "No outfits selected to build";
        return res;
    }

    std::error_code ec;
    if (req.cleanOutput && fs::exists(outDir, ec)) {
        fs::remove_all(outDir, ec);
    }
    fs::create_directories(outDir, ec);

    std::wstring sessionStratum, sessionOwDir;
    std::string prepErr;
    if (!PrepareBodySlideVfsSession(req.profilePath, req.profileDir, req.dataDir, req.engineId,
                                    req.activeLayers, bsExe, outDir,
                                    sessionStratum, sessionOwDir, prepErr)) {
        res.error = prepErr;
        return res;
    }

    // Build batches: group outfits without commas into chunks of 25 (-b "A,B,C"); outfits with commas run individually.
    struct BatchItem {
        bool isGroup = false;
        std::string argValue;
        std::string label;
        int count = 0;
    };
    std::vector<BatchItem> batches;
    int totalOutfits = 0;

    if (mode == "group") {
        batches.push_back(BatchItem{ true, req.groupName, "Group: " + req.groupName, 1 });
        totalOutfits = 1;
    } else {
        std::vector<std::string> chunk;
        size_t chunkChars = 0;
        constexpr size_t kMaxBatchSize = 100;
        constexpr size_t kMaxBatchChars = 12000;
        auto flushChunk = [&]() {
            if (chunk.empty()) return;
            std::string joined;
            for (size_t i = 0; i < chunk.size(); ++i) {
                if (i) joined.push_back(',');
                joined += chunk[i];
            }
            std::string lbl = chunk.front();
            if (chunk.size() > 1) lbl += " (+" + std::to_string(chunk.size() - 1) + ")";
            batches.push_back(BatchItem{ false, joined, lbl, static_cast<int>(chunk.size()) });
            chunk.clear();
            chunkChars = 0;
        };
        for (const auto& o : req.outfits) {
            if (o.empty()) continue;
            ++totalOutfits;
            if (o.find(',') != std::string::npos) {
                flushChunk();
                batches.push_back(BatchItem{ false, o, o, 1 });
            } else {
                if (!chunk.empty() && (chunk.size() >= kMaxBatchSize || chunkChars + o.size() + 1 > kMaxBatchChars)) {
                    flushChunk();
                }
                chunk.push_back(o);
                chunkChars += o.size() + 1;
            }
        }
        flushChunk();
    }

    std::string presetArg = req.presetName;
    if (!req.presetXmlPath.empty() && !req.presetName.empty() && FileExistsW(Utf8ToW(req.presetXmlPath))) {
        presetArg = req.presetXmlPath + "?" + req.presetName;
    }

    int doneOutfits = 0;
    for (size_t bi = 0; bi < batches.size(); ++bi) {
        if (cancelFlag.load(std::memory_order_acquire)) {
            res.cancelled = true;
            res.error = "Build cancelled by user";
            break;
        }

        const auto& b = batches[bi];
        if (onProgress) {
            int curNif = 0, curTri = 0;
            uint64_t curBytes = 0;
            CountOutputFiles(outDir, curNif, curTri, curBytes);
            onProgress(BodyStudioBuildProgress{
                static_cast<int>(bi + 1),
                static_cast<int>(batches.size()),
                doneOutfits,
                totalOutfits,
                curNif,
                curTri,
                "building",
                b.label
            });
        }

        std::wstring cmdLine;
        std::wstring appPath;
        if (req.directExeNoVfs) {
            appPath = bsExe;
            cmdLine = QuoteWinArg(bsExe);
        } else {
            appPath = runnerExePath;
            cmdLine = QuoteWinArg(runnerExePath) + L" --quiet --no-prewarm " +
                      QuoteWinArg(sessionStratum) + L" " +
                      QuoteWinArg(vfsDllPath) + L" " +
                      QuoteWinArg(bsExe);
        }
        cmdLine += L" -q";
        if (req.buildMorphs) cmdLine += L" -tri";
        cmdLine += L" -t " + QuoteWinArg(outDir);
        if (!presetArg.empty()) cmdLine += L" -p " + QuoteWinArg(Utf8ToW(presetArg));
        if (b.isGroup) cmdLine += L" -gbuild " + QuoteWinArg(Utf8ToW(b.argValue));
        else cmdLine += L" -b " + QuoteWinArg(Utf8ToW(b.argValue));

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
        cmdBuf.push_back(L'\0');

        HANDLE hJob = CreateJobObjectW(nullptr, nullptr);
        if (hJob) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
            jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
        }

        BOOL started = CreateProcessW(appPath.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE,
                                      CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi);
        if (!started) {
            if (hJob) CloseHandle(hJob);
            res.batchesFailed++;
            res.error = "Failed to launch BodySlide runner (Win32 error " + std::to_string(GetLastError()) + ")";
            break;
        }
        if (hJob) AssignProcessToJobObject(hJob, pi.hProcess);
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);

        // Wait with 150ms cancellation checks and a generous 180s per-batch safety cap
        auto batchStart = std::chrono::steady_clock::now();
        bool timedOut = false;
        while (true) {
            DWORD waitRes = WaitForSingleObject(pi.hProcess, 150);
            if (waitRes == WAIT_OBJECT_0) break;
            if (cancelFlag.load(std::memory_order_acquire)) {
                res.cancelled = true;
                if (hJob) TerminateJobObject(hJob, 1);
                TerminateProcess(pi.hProcess, 1);
                WaitForSingleObject(pi.hProcess, 3000);
                break;
            }
            auto sec = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::steady_clock::now() - batchStart).count();
            if (sec > 180) {
                timedOut = true;
                if (hJob) TerminateJobObject(hJob, 2);
                TerminateProcess(pi.hProcess, 2);
                WaitForSingleObject(pi.hProcess, 3000);
                break;
            }
        }

        DWORD exitCode = 0;
        GetExitCodeProcess(pi.hProcess, &exitCode);
        CloseHandle(pi.hProcess);
        if (hJob) CloseHandle(hJob);

        res.batchesRun++;
        if (res.cancelled) {
            res.error = "Build cancelled by user";
            break;
        }
        if (timedOut) {
            res.batchesFailed++;
            res.error = "BodySlide batch timed out on: " + b.label;
            break;
        }
        if (exitCode != 0) {
            res.batchesFailed++;
        }
        doneOutfits += b.count;
    }

    CountOutputFiles(outDir, res.nifCount, res.triCount, res.totalBytes);
    res.elapsedMs = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - tStart).count());
    res.lastLogTail = ReadTailLines(sessionOwDir + L"\\Log_BS.txt", 1200);

    if (!res.cancelled && res.batchesFailed == 0 && (res.nifCount > 0 || res.triCount > 0)) {
        res.ok = true;
        // Write build metadata JSON into BodySlide_Output
        stratum::pack::JsonValue::Object meta;
        meta["presetName"] = req.presetName;
        meta["builtAt"] = CurrentUtcIso8601();
        meta["outfitsRequested"] = static_cast<int64_t>(totalOutfits);
        meta["nifCount"] = static_cast<int64_t>(res.nifCount);
        meta["triCount"] = static_cast<int64_t>(res.triCount);
        meta["buildMorphs"] = req.buildMorphs;
        meta["engineId"] = req.engineId;
        WriteFileUtf8(outDir + L"\\.stratum_bodyslide_meta.json", stratum::pack::SerializeJson(meta, 2));
    } else if (!res.cancelled && res.error.empty()) {
        res.error = "BodySlide finished without generating .nif files. Check preset compatibility or open BodySlide GUI to inspect.";
    }

    if (onProgress) {
        onProgress(BodyStudioBuildProgress{
            static_cast<int>(batches.size()),
            static_cast<int>(batches.size()),
            doneOutfits,
            totalOutfits,
            res.nifCount,
            res.triCount,
            res.ok ? "done" : (res.cancelled ? "cancelled" : "error"),
            res.ok ? "Completed" : res.error
        });
    }
    return res;
}

bool ClearBodyStudioOutputFiles(const std::wstring& profileDir, std::string& outError) {
    std::error_code ec;
    std::wstring outDir = GetBodyStudioOutputDir(profileDir);
    if (fs::exists(outDir, ec)) {
        fs::remove_all(outDir, ec);
        if (ec) {
            outError = "Failed to remove BodySlide_Output: " + ec.message();
            return false;
        }
    }
    // Also remove temporary session artifacts
    std::wstring genDir = profileDir + L"\\mods_generated";
    fs::remove(genDir + L"\\_bs_session.stratum", ec);
    fs::remove(genDir + L"\\_bs_session.stratum.vfs.log", ec);
    fs::remove_all(genDir + L"\\_bs_vfs_cfg", ec);
    fs::remove_all(genDir + L"\\_bs_vfs_ow", ec);
    return true;
}

} // namespace stratum::engines
