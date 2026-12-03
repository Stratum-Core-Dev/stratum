#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include "config_overlay.h"

#include "../pack/pack_crypto.h"
#include "../pack/pack_json.h"

#include <compressapi.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <set>
#include <sstream>

using namespace stratum::pack;

namespace stratum::config {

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

std::string ToUpperA(const std::string& s) {
    std::string out = s;
    for (char& c : out) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return out;
}

bool IsNumericLiteral(const std::string& v) {
    if (v.empty()) return false;
    size_t i = 0;
    if (v[i] == '-' || v[i] == '+') ++i;
    if (i >= v.size()) return false;
    bool hasDigit = false, hasDot = false;
    for (; i < v.size(); ++i) {
        if (v[i] >= '0' && v[i] <= '9') {
            hasDigit = true;
        } else if (v[i] == '.' && !hasDot) {
            hasDot = true;
        } else {
            return false;
        }
    }
    return hasDigit;
}

std::string InferValueType(const std::string& rawVal, bool wasQuoted) {
    if (wasQuoted) return "string";
    std::string low = ToLowerA(rawVal);
    if (low == "true" || low == "false") return "bool";
    if (IsNumericLiteral(rawVal)) return "number";
    return "string";
}

// Split an INI/TOML RHS into value + optional trailing inline comment (respecting double/single quotes!)
void SplitValueAndComment(const std::string& rhs, bool isToml, std::string& outVal, std::string& outComment, bool& outQuoted) {
    bool inDbl = false, inSgl = false;
    size_t cPos = std::string::npos;
    for (size_t i = 0; i < rhs.size(); ++i) {
        char c = rhs[i];
        if (c == '"' && !inSgl && (i == 0 || rhs[i - 1] != '\\')) inDbl = !inDbl;
        else if (c == '\'' && !inDbl) inSgl = !inSgl;
        else if (!inDbl && !inSgl) {
            if (c == '#' || (!isToml && c == ';')) {
                cPos = i;
                break;
            }
        }
    }
    std::string vPart = TrimA(cPos == std::string::npos ? rhs : rhs.substr(0, cPos));
    outComment = (cPos == std::string::npos) ? "" : TrimA(rhs.substr(cPos));
    outQuoted = false;
    if (isToml && vPart.size() >= 2 &&
        ((vPart.front() == '"' && vPart.back() == '"') || (vPart.front() == '\'' && vPart.back() == '\''))) {
        outQuoted = true;
        outVal = vPart.substr(1, vPart.size() - 2);
    } else {
        outVal = vPart;
    }
}

std::string FormatTomlValue(const std::string& val, const std::string& origRhsTrim) {
    std::string low = ToLowerA(val);
    if (low == "true" || low == "false") return low;
    if (IsNumericLiteral(val)) return val;
    if (!val.empty() && (val.front() == '[' || val.front() == '{')) return val;
    if (!origRhsTrim.empty() && origRhsTrim.front() == '\'' && val.find('\'') == std::string::npos) {
        return "'" + val + "'";
    }
    std::string esc;
    esc.push_back('"');
    for (char c : val) {
        if (c == '\\' || c == '"') esc.push_back('\\');
        esc.push_back(c);
    }
    esc.push_back('"');
    return esc;
}

std::string PatchMapKey(const std::string& section, const std::string& key) {
    return ToLowerA(section) + "\x1f" + ToLowerA(key);
}

std::string JsonScalarToString(const JsonValue& v, std::string& outType) {
    if (v.isBool()) {
        outType = "bool";
        return v.asBool() ? "true" : "false";
    }
    if (std::holds_alternative<int64_t>(v.data)) {
        outType = "number";
        return std::to_string(std::get<int64_t>(v.data));
    }
    if (std::holds_alternative<uint64_t>(v.data)) {
        outType = "number";
        return std::to_string(std::get<uint64_t>(v.data));
    }
    if (v.isString()) {
        outType = "string";
        return v.asString();
    }
    outType = "string";
    return SerializeJson(v, 0);
}

JsonValue StringToJsonValueLike(const std::string& newVal, const JsonValue* orig) {
    std::string low = ToLowerA(newVal);
    if ((orig && orig->isBool()) || low == "true" || low == "false") {
        if (low == "true" || low == "1") return JsonValue(true);
        if (low == "false" || low == "0") return JsonValue(false);
    }
    if (orig && (std::holds_alternative<int64_t>(orig->data) || std::holds_alternative<uint64_t>(orig->data))) {
        char* endp = nullptr;
        long long iv = std::strtoll(newVal.c_str(), &endp, 10);
        if (endp && *endp == '\0' && !newVal.empty()) return JsonValue(static_cast<int64_t>(iv));
    }
    if (!orig && IsNumericLiteral(newVal) && newVal.find('.') == std::string::npos) {
        char* endp = nullptr;
        long long iv = std::strtoll(newVal.c_str(), &endp, 10);
        if (endp && *endp == '\0') return JsonValue(static_cast<int64_t>(iv));
    }
    return JsonValue(newVal);
}

// ==================== BASE64URL HELPERS ====================
static constexpr char kB64Url[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

std::string Base64UrlEncode(const std::vector<uint8_t>& in) {
    std::string out;
    out.reserve(((in.size() + 2) / 3) * 4);
    size_t i = 0;
    while (i < in.size()) {
        uint32_t b0 = in[i++];
        bool has1 = (i < in.size());
        uint32_t b1 = has1 ? in[i++] : 0;
        bool has2 = (i < in.size());
        uint32_t b2 = has2 ? in[i++] : 0;
        uint32_t triple = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kB64Url[(triple >> 18) & 0x3F]);
        out.push_back(kB64Url[(triple >> 12) & 0x3F]);
        if (has1) out.push_back(kB64Url[(triple >> 6) & 0x3F]);
        if (has2) out.push_back(kB64Url[triple & 0x3F]);
    }
    return out;
}

bool Base64UrlDecode(const std::string& in, std::vector<uint8_t>& out) {
    static int8_t rev[256];
    static bool init = false;
    if (!init) {
        std::memset(rev, -1, sizeof(rev));
        for (int i = 0; i < 64; ++i) rev[static_cast<uint8_t>(kB64Url[i])] = static_cast<int8_t>(i);
        rev[static_cast<uint8_t>('+')] = 62;
        rev[static_cast<uint8_t>('/')] = 63;
        init = true;
    }
    out.clear();
    uint32_t buf = 0;
    int bits = 0;
    for (unsigned char c : in) {
        if (c == '=' || c == ' ' || c == '\r' || c == '\n' || c == '\t') continue;
        int8_t v = rev[c];
        if (v < 0) return false;
        buf = (buf << 6) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<uint8_t>((buf >> bits) & 0xFF));
        }
    }
    return true;
}

uint32_t ParseHex4Bytes(const std::string& hex8) {
    if (hex8.size() < 8) return 0;
    return static_cast<uint32_t>(std::strtoul(hex8.substr(0, 8).c_str(), nullptr, 16));
}

// ==================== FOMOD XML & COPY HELPERS ====================
bool ReadXmlTextAutoEncoding(const std::wstring& path, std::string& outUtf8) {
    HANDLE h = CreateFileW(ToLongPathW(path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 16 * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    std::vector<uint8_t> bytes(static_cast<size_t>(sz.QuadPart));
    DWORD rd = 0;
    BOOL ok = ReadFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &rd, nullptr);
    CloseHandle(h);
    if (!ok || rd == 0) return false;
    bytes.resize(rd);

    // UTF-16 LE BOM (very common in real Nexus FOMOD ModuleConfig.xml!)
    if (bytes.size() >= 2 && bytes[0] == 0xFF && bytes[1] == 0xFE) {
        size_t wlen = (bytes.size() - 2) / 2;
        std::wstring w(wlen, L'\0');
        std::memcpy(w.data(), bytes.data() + 2, wlen * 2);
        outUtf8 = WideToUtf8(w);
        return true;
    }
    // UTF-16 BE BOM
    if (bytes.size() >= 2 && bytes[0] == 0xFE && bytes[1] == 0xFF) {
        size_t wlen = (bytes.size() - 2) / 2;
        std::wstring w(wlen, L'\0');
        for (size_t i = 0; i < wlen; ++i) {
            w[i] = static_cast<wchar_t>((static_cast<uint16_t>(bytes[2 + i * 2]) << 8) | bytes[3 + i * 2]);
        }
        outUtf8 = WideToUtf8(w);
        return true;
    }
    // UTF-8 BOM
    size_t off = (bytes.size() >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF) ? 3 : 0;
    outUtf8.assign(reinterpret_cast<const char*>(bytes.data() + off), bytes.size() - off);
    return true;
}

std::string UnescapeXmlEntities(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '&') {
            if (in.compare(i, 4, "&lt;") == 0)       { out.push_back('<');  i += 3; continue; }
            if (in.compare(i, 4, "&gt;") == 0)       { out.push_back('>');  i += 3; continue; }
            if (in.compare(i, 5, "&amp;") == 0)      { out.push_back('&');  i += 4; continue; }
            if (in.compare(i, 6, "&quot;") == 0)     { out.push_back('"');  i += 5; continue; }
            if (in.compare(i, 6, "&apos;") == 0)     { out.push_back('\''); i += 5; continue; }
        }
        out.push_back(in[i]);
    }
    return out;
}

std::string GetXmlAttr(const std::string& tagContent, const std::string& attrName) {
    std::string lowTag = ToLowerA(tagContent);
    std::string lowAttr = ToLowerA(attrName) + "=";
    size_t pos = 0;
    while ((pos = lowTag.find(lowAttr, pos)) != std::string::npos) {
        if (pos > 0 && std::isalnum(static_cast<unsigned char>(lowTag[pos - 1]))) {
            pos += lowAttr.size();
            continue;
        }
        size_t q = pos + lowAttr.size();
        while (q < tagContent.size() && (tagContent[q] == ' ' || tagContent[q] == '\t')) ++q;
        if (q < tagContent.size() && (tagContent[q] == '"' || tagContent[q] == '\'')) {
            char quote = tagContent[q++];
            size_t endQ = tagContent.find(quote, q);
            if (endQ != std::string::npos) {
                return UnescapeXmlEntities(tagContent.substr(q, endQ - q));
            }
        }
        pos += lowAttr.size();
    }
    return {};
}

std::wstring NormalizeRelSubpathW(const std::string& relUtf8) {
    std::string s = TrimA(relUtf8);
    for (char& c : s) if (c == '/') c = '\\';
    while (!s.empty() && s.front() == '\\') s.erase(s.begin());
    while (!s.empty() && s.back() == '\\') s.pop_back();
    if (s == ".") s.clear();
    return Utf8ToWide(s);
}

uint32_t CopyDirRecursiveCount(const std::wstring& srcDir, const std::wstring& dstDir) {
    EnsureDirectoriesW(dstDir);
    std::wstring pat = ToLongPathW(srcDir + L"\\*");
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(pat.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return 0;
    uint32_t copied = 0;
    do {
        if (fd.cFileName[0] == L'.' &&
            (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
        std::wstring lowName = ToLowerW(fd.cFileName);
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && lowName == L"fomod") continue;
        std::wstring s = srcDir + L"\\" + fd.cFileName;
        std::wstring d = dstDir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            copied += CopyDirRecursiveCount(s, d);
        } else {
            if (CopyFileW(ToLongPathW(s).c_str(), ToLongPathW(d).c_str(), FALSE)) ++copied;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return copied;
}

uint32_t ExecuteFomodCopy(const FomodFileCopy& fc, const std::wstring& sourceRoot, const std::wstring& targetDir) {
    std::wstring srcRel = NormalizeRelSubpathW(fc.source);
    std::wstring dstRel = NormalizeRelSubpathW(fc.destination);
    // Normalize leading "Data\" in destination so Bethesda mods mount cleanly onto Game\Data!
    std::wstring dstLow = ToLowerW(dstRel);
    if (dstLow == L"data") {
        dstRel.clear();
    } else if (dstLow.rfind(L"data\\", 0) == 0) {
        dstRel = dstRel.substr(5);
    }

    std::wstring srcFull = srcRel.empty() ? sourceRoot : (sourceRoot + L"\\" + srcRel);
    DWORD attr = GetFileAttributesW(ToLongPathW(srcFull).c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) return 0;

    if (fc.isFolder || (attr & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        std::wstring dstFull = dstRel.empty() ? targetDir : (targetDir + L"\\" + dstRel);
        return CopyDirRecursiveCount(srcFull, dstFull);
    } else {
        size_t slash = srcRel.find_last_of(L'\\');
        std::wstring srcBase = (slash == std::wstring::npos) ? srcRel : srcRel.substr(slash + 1);
        std::wstring dstFull;
        if (dstRel.empty()) {
            dstFull = targetDir + L"\\" + srcBase;
        } else {
            // Check if destination looks like a directory (ends with slash in raw XML, already exists as dir, or lacks extension while source has one)
            bool rawTrailSlash = (!fc.destination.empty() && (fc.destination.back() == '\\' || fc.destination.back() == '/'));
            std::wstring cand = targetDir + L"\\" + dstRel;
            DWORD dAttr = GetFileAttributesW(ToLongPathW(cand).c_str());
            bool isExistingDir = (dAttr != INVALID_FILE_ATTRIBUTES && (dAttr & FILE_ATTRIBUTE_DIRECTORY) != 0);
            size_t dSlash = dstRel.find_last_of(L'\\');
            std::wstring dstBase = (dSlash == std::wstring::npos) ? dstRel : dstRel.substr(dSlash + 1);
            bool srcHasExt = (srcBase.find(L'.') != std::wstring::npos);
            bool dstHasExt = (dstBase.find(L'.') != std::wstring::npos);
            if (rawTrailSlash || isExistingDir || (srcHasExt && !dstHasExt)) {
                dstFull = cand + L"\\" + srcBase;
            } else {
                dstFull = cand;
            }
        }
        EnsureDirectoriesW(ParentDirW(dstFull));
        return CopyFileW(ToLongPathW(srcFull).c_str(), ToLongPathW(dstFull).c_str(), FALSE) ? 1u : 0u;
    }
}

bool EvalConditionalPattern(const FomodConditionalPattern& pat, const std::map<std::string, std::string>& flags) {
    if (pat.flagDeps.empty()) return true;
    bool isOr = (ToLowerA(pat.op) == "or");
    for (const auto& fd : pat.flagDeps) {
        std::string cur;
        for (const auto& kv : flags) {
            if (ToLowerA(kv.first) == ToLowerA(fd.flag)) { cur = kv.second; break; }
        }
        bool match = (ToLowerA(cur) == ToLowerA(fd.value));
        if (isOr && match) return true;
        if (!isOr && !match) return false;
    }
    return !isOr;
}

} // namespace

// ==================== 1. CONFIG OVERLAY IMPLEMENTATION ====================
std::string DetectConfigFormat(const std::string& relPath) {
    std::string low = ToLowerA(relPath);
    if (low.ends_with(".toml")) return "toml";
    if (low.ends_with(".json")) return "json";
    return "ini";
}

std::vector<ConfigEntry> ParseConfigEntries(const std::string& format, const std::string& rawText) {
    std::vector<ConfigEntry> out;
    if (format == "json") {
        JsonValue root;
        std::string err;
        if (!ParseJson(rawText, root, err) || !root.isObject()) return out;
        for (const auto& kv : root.asObject()) {
            if (kv.second.isObject()) {
                for (const auto& sub : kv.second.asObject()) {
                    if (sub.second.isObject() || sub.second.isArray()) continue;
                    std::string vt;
                    std::string val = JsonScalarToString(sub.second, vt);
                    out.push_back(ConfigEntry{ kv.first, sub.first, val, val, vt, "", false });
                }
            } else if (!kv.second.isArray()) {
                std::string vt;
                std::string val = JsonScalarToString(kv.second, vt);
                out.push_back(ConfigEntry{ "", kv.first, val, val, vt, "", false });
            }
        }
        return out;
    }

    bool isToml = (format == "toml");
    std::istringstream iss(rawText);
    std::string line;
    std::string curSec;
    while (std::getline(iss, line)) {
        std::string t = TrimA(line);
        if (t.empty() || t[0] == '#' || (!isToml && t[0] == ';')) continue;
        if (t.front() == '[') {
            size_t rb = t.find(']');
            if (rb != std::string::npos && rb > 1) {
                curSec = TrimA(t.substr(1, rb - 1));
            }
            continue;
        }
        size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string k = TrimA(t.substr(0, eq));
        std::string rhs = TrimA(t.substr(eq + 1));
        if (k.empty()) continue;

        std::string val, comment;
        bool quoted = false;
        SplitValueAndComment(rhs, isToml, val, comment, quoted);
        std::string vt = InferValueType(val, quoted);
        out.push_back(ConfigEntry{ curSec, k, val, val, vt, comment, false });
    }
    return out;
}

std::vector<ConfigEntry> MergeEntriesWithPatch(const std::vector<ConfigEntry>& baseEntries,
                                               const ConfigFilePatch* patch) {
    std::vector<ConfigEntry> out = baseEntries;
    if (!patch || patch->items.empty()) return out;

    std::map<std::string, size_t> indexMap;
    for (size_t i = 0; i < out.size(); ++i) {
        indexMap[PatchMapKey(out[i].section, out[i].key)] = i;
    }
    for (const auto& pi : patch->items) {
        std::string mk = PatchMapKey(pi.section, pi.key);
        auto it = indexMap.find(mk);
        if (it != indexMap.end()) {
            auto& e = out[it->second];
            e.value = pi.value;
            e.modified = (e.value != e.baseValue);
        } else {
            // New custom key added by user patch (not present in upstream base)
            ConfigEntry ne;
            ne.section   = pi.section;
            ne.key       = pi.key;
            ne.baseValue = pi.baseValue;
            ne.value     = pi.value;
            ne.valueType = InferValueType(pi.value, false);
            ne.modified  = true;
            indexMap[mk] = out.size();
            out.push_back(std::move(ne));
        }
    }
    return out;
}

std::string ApplyDiffPatchToText(const std::string& format,
                                 const std::string& baseRawText,
                                 const std::vector<ConfigPatchItem>& patches) {
    if (patches.empty()) return baseRawText;

    if (format == "json") {
        JsonValue root;
        std::string err;
        if (!ParseJson(baseRawText, root, err) || !root.isObject()) {
            root = JsonValue::Object{};
        }
        auto& rootObj = std::get<JsonValue::Object>(root.data);
        for (const auto& p : patches) {
            if (p.section.empty()) {
                auto it = rootObj.find(p.key);
                const JsonValue* orig = (it != rootObj.end()) ? &it->second : nullptr;
                rootObj[p.key] = StringToJsonValueLike(p.value, orig);
            } else {
                auto secIt = rootObj.find(p.section);
                if (secIt == rootObj.end() || !secIt->second.isObject()) {
                    rootObj[p.section] = JsonValue::Object{};
                    secIt = rootObj.find(p.section);
                }
                auto& subObj = std::get<JsonValue::Object>(secIt->second.data);
                auto kit = subObj.find(p.key);
                const JsonValue* orig = (kit != subObj.end()) ? &kit->second : nullptr;
                subObj[p.key] = StringToJsonValueLike(p.value, orig);
            }
        }
        return SerializeJson(root, 2) + "\n";
    }

    bool isToml = (format == "toml");
    std::map<std::string, ConfigPatchItem> pending;
    for (const auto& p : patches) pending[PatchMapKey(p.section, p.key)] = p;
    std::set<std::string> appliedKeys;

    // Split preserving lines cleanly
    std::vector<std::string> lines;
    {
        std::istringstream iss(baseRawText);
        std::string ln;
        while (std::getline(iss, ln)) {
            if (!ln.empty() && ln.back() == '\r') ln.pop_back();
            lines.push_back(std::move(ln));
        }
    }

    std::string curSec;
    std::ostringstream oss;
    auto emitMissingForSection = [&](const std::string& secLow) {
        for (const auto& p : patches) {
            std::string mk = PatchMapKey(p.section, p.key);
            if (!appliedKeys.count(mk) && ToLowerA(p.section) == secLow) {
                std::string formatted = isToml ? FormatTomlValue(p.value, "") : p.value;
                oss << p.key << " = " << formatted << "\n";
                appliedKeys.insert(mk);
            }
        }
    };

    for (const auto& rawLine : lines) {
        std::string t = TrimA(rawLine);
        if (!t.empty() && t.front() == '[') {
            size_t rb = t.find(']');
            if (rb != std::string::npos && rb > 1) {
                // Flush any new keys belonging to the section we are leaving
                emitMissingForSection(ToLowerA(curSec));
                curSec = TrimA(t.substr(1, rb - 1));
            }
            oss << rawLine << "\n";
            continue;
        }
        if (!t.empty() && t[0] != '#' && (isToml || t[0] != ';')) {
            size_t eq = rawLine.find('=');
            if (eq != std::string::npos) {
                std::string lhs = rawLine.substr(0, eq);
                std::string keyClean = TrimA(lhs);
                std::string mk = PatchMapKey(curSec, keyClean);
                auto pit = pending.find(mk);
                if (pit != pending.end()) {
                    std::string rhsOrig = TrimA(rawLine.substr(eq + 1));
                    std::string origVal, comment;
                    bool quoted = false;
                    SplitValueAndComment(rhsOrig, isToml, origVal, comment, quoted);
                    std::string formatted = isToml ? FormatTomlValue(pit->second.value, rhsOrig) : pit->second.value;
                    oss << keyClean << " = " << formatted;
                    if (!comment.empty()) oss << " " << comment;
                    oss << "\n";
                    appliedKeys.insert(mk);
                    continue;
                }
            }
        }
        oss << rawLine << "\n";
    }
    // Flush any remaining keys in current section
    emitMissingForSection(ToLowerA(curSec));

    // Flush keys for brand-new sections that didn't exist in base file
    std::map<std::string, std::vector<ConfigPatchItem>> newSections;
    for (const auto& p : patches) {
        std::string mk = PatchMapKey(p.section, p.key);
        if (!appliedKeys.count(mk)) newSections[p.section].push_back(p);
    }
    for (const auto& kv : newSections) {
        if (!kv.first.empty()) oss << "\n[" << kv.first << "]\n";
        for (const auto& p : kv.second) {
            std::string formatted = isToml ? FormatTomlValue(p.value, "") : p.value;
            oss << p.key << " = " << formatted << "\n";
        }
    }
    return oss.str();
}

std::map<std::string, ConfigFilePatch> LoadProfileConfigPatches(const std::wstring& profileDir) {
    std::map<std::string, ConfigFilePatch> out;
    std::string raw;
    JsonValue j;
    std::string err;
    if (!ReadUtf8File(profileDir + L"\\config_patches.json", raw) || !ParseJson(raw, j, err) || !j.isObject()) {
        return out;
    }
    auto* files = j.get("files");
    if (!files || !files->isArray()) return out;
    for (const auto& f : files->asArray()) {
        if (!f.isObject()) continue;
        ConfigFilePatch fp;
        if (auto* v = f.get("relPath")) fp.relPath = v->asString();
        if (auto* v = f.get("format"))  fp.format  = v->asString();
        if (fp.format.empty()) fp.format = DetectConfigFormat(fp.relPath);
        if (auto* arr = f.get("items"); arr && arr->isArray()) {
            for (const auto& it : arr->asArray()) {
                if (!it.isObject()) continue;
                ConfigPatchItem pi;
                if (auto* v = it.get("section"))   pi.section   = v->asString();
                if (auto* v = it.get("key"))       pi.key       = v->asString();
                if (auto* v = it.get("value"))     pi.value     = v->asString();
                if (auto* v = it.get("baseValue")) pi.baseValue = v->asString();
                if (!pi.key.empty()) fp.items.push_back(std::move(pi));
            }
        }
        if (!fp.relPath.empty() && !fp.items.empty()) {
            out[ToLowerA(fp.relPath)] = std::move(fp);
        }
    }
    return out;
}

bool SaveProfileConfigPatches(const std::wstring& profileDir,
                              const std::map<std::string, ConfigFilePatch>& patches) {
    JsonValue::Array filesArr;
    for (const auto& kv : patches) {
        const auto& fp = kv.second;
        if (fp.items.empty()) continue;
        JsonValue::Object fo;
        fo["relPath"] = fp.relPath;
        fo["format"]  = fp.format;
        JsonValue::Array itemsArr;
        for (const auto& it : fp.items) {
            JsonValue::Object io;
            io["section"]   = it.section;
            io["key"]       = it.key;
            io["value"]     = it.value;
            io["baseValue"] = it.baseValue;
            itemsArr.push_back(std::move(io));
        }
        fo["items"] = std::move(itemsArr);
        filesArr.push_back(std::move(fo));
    }
    JsonValue::Object root;
    root["schema"] = "stratum-config-patches/1";
    root["files"]  = std::move(filesArr);
    EnsureDirectoriesW(profileDir);
    return WriteUtf8File(profileDir + L"\\config_patches.json", SerializeJson(root, 2));
}

// ==================== 2. SHAREABLE PROFILE CODES ====================
bool EncodeShareCode(const std::string& jsonPayload,
                     const std::string& gameTag,
                     std::string& outCode,
                     std::string& outShortId) {
    if (jsonPayload.empty() || jsonPayload.size() > 4 * 1024 * 1024) return false;
    std::string sha = Sha256Bytes(reinterpret_cast<const uint8_t*>(jsonPayload.data()), jsonPayload.size());
    uint32_t crc4 = ParseHex4Bytes(sha);
    outShortId = ToUpperA(sha.substr(0, 4));

    std::string cleanTag;
    for (char c : gameTag) {
        if (std::isalnum(static_cast<unsigned char>(c))) cleanTag.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    }
    if (cleanTag.empty()) cleanTag = "MOD";

    // Try XPRESS_HUFF compression via Windows Cabinet.dll
    uint8_t flags = 0;
    std::vector<uint8_t> body;
    COMPRESSOR_HANDLE hComp = nullptr;
    if (CreateCompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &hComp)) {
        SIZE_T compSize = 0;
        PVOID srcPtr = const_cast<char*>(jsonPayload.data());
        Compress(hComp, srcPtr, jsonPayload.size(), nullptr, 0, &compSize);
        if (compSize > 0 && compSize <= 8 * 1024 * 1024) {
            std::vector<uint8_t> tmp(compSize);
            SIZE_T written = 0;
            if (Compress(hComp, srcPtr, jsonPayload.size(), tmp.data(), tmp.size(), &written) && written > 0 && written < jsonPayload.size()) {
                tmp.resize(written);
                body = std::move(tmp);
                flags = 1;
            }
        }
        CloseCompressor(hComp);
    }
    if (flags == 0) {
        body.assign(jsonPayload.begin(), jsonPayload.end());
    }

    // Bind SHA-256 checksum over BOTH uncompressed JSON and exact encoded payload bytes (zero trailing-bit malleability!)
    std::vector<uint8_t> macBuf;
    macBuf.reserve(jsonPayload.size() + body.size() + 1);
    macBuf.push_back(flags);
    macBuf.insert(macBuf.end(), jsonPayload.begin(), jsonPayload.end());
    macBuf.insert(macBuf.end(), body.begin(), body.end());
    std::string macSha = Sha256Bytes(macBuf.data(), macBuf.size());
    crc4 = ParseHex4Bytes(macSha);
    outShortId = ToUpperA(macSha.substr(0, 4));

    // Binary envelope: [version:1][flags:1][rawLen:4 LE][sha32:4 LE][payload...]
    uint32_t rawLen = static_cast<uint32_t>(jsonPayload.size());
    std::vector<uint8_t> env(10 + body.size());
    env[0] = 1;
    env[1] = flags;
    std::memcpy(env.data() + 2, &rawLen, 4);
    std::memcpy(env.data() + 6, &crc4, 4);
    std::memcpy(env.data() + 10, body.data(), body.size());

    outCode = "STRATUM-1-" + cleanTag + "-" + outShortId + "-" + Base64UrlEncode(env);
    return true;
}

bool DecodeShareCode(const std::string& code,
                     std::string& outJsonPayload,
                     std::string& outTag,
                     std::string& outShortId,
                     std::string& outError) {
    std::string s = TrimA(code);
    if (s.rfind("STRATUM-1-", 0) != 0) {
        outError = "invalid_prefix";
        return false;
    }
    size_t p1 = 10;
    size_t d1 = s.find('-', p1);
    if (d1 == std::string::npos) { outError = "malformed_header"; return false; }
    outTag = s.substr(p1, d1 - p1);
    size_t d2 = s.find('-', d1 + 1);
    if (d2 == std::string::npos) { outError = "malformed_header"; return false; }
    outShortId = s.substr(d1 + 1, d2 - (d1 + 1));
    std::string b64 = s.substr(d2 + 1);

    std::vector<uint8_t> env;
    if (!Base64UrlDecode(b64, env) || env.size() < 11) {
        outError = "bad_base64";
        return false;
    }
    if (env[0] != 1) {
        outError = "unsupported_version";
        return false;
    }
    uint8_t flags = env[1];
    uint32_t rawLen = 0, expectedCrc = 0;
    std::memcpy(&rawLen, env.data() + 2, 4);
    std::memcpy(&expectedCrc, env.data() + 6, 4);
    if (rawLen == 0 || rawLen > 8 * 1024 * 1024) {
        outError = "invalid_length";
        return false;
    }

    if (flags == 1) {
        DECOMPRESSOR_HANDLE hDec = nullptr;
        if (!CreateDecompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &hDec)) {
            outError = "decompressor_init_failed";
            return false;
        }
        std::string out(rawLen, '\0');
        SIZE_T written = 0;
        BOOL ok = Decompress(hDec, env.data() + 10, env.size() - 10, out.data(), out.size(), &written);
        CloseDecompressor(hDec);
        if (!ok || written != rawLen) {
            outError = "decompress_failed";
            return false;
        }
        outJsonPayload = std::move(out);
    } else if (flags == 0) {
        if (env.size() - 10 != rawLen) { outError = "raw_length_mismatch"; return false; }
        outJsonPayload.assign(reinterpret_cast<const char*>(env.data() + 10), rawLen);
    } else {
        outError = "unknown_codec";
        return false;
    }

    std::vector<uint8_t> macBuf;
    macBuf.reserve(outJsonPayload.size() + (env.size() - 10) + 1);
    macBuf.push_back(flags);
    macBuf.insert(macBuf.end(), outJsonPayload.begin(), outJsonPayload.end());
    macBuf.insert(macBuf.end(), env.begin() + 10, env.end());
    std::string sha = Sha256Bytes(macBuf.data(), macBuf.size());
    uint32_t actualCrc = ParseHex4Bytes(sha);
    if (actualCrc != expectedCrc) {
        outError = "checksum_mismatch";
        outJsonPayload.clear();
        return false;
    }
    return true;
}

// ==================== 3. FOMOD XML PARSER & SELECTION MEMORY ====================
bool ParseFomodModuleConfigXml(const std::wstring& xmlPath, FomodConfig& outCfg) {
    outCfg = FomodConfig{};
    std::string xml;
    if (!ReadXmlTextAutoEncoding(xmlPath, xml)) return false;

    bool inRequired = false;
    bool inSteps = false;
    bool inPluginFiles = false;
    bool inPluginDesc = false;
    bool inCondFlags = false;
    bool inCondInstalls = false;
    bool inPatFiles = false;
    std::string curFlagName;

    FomodStep* curStep = nullptr;
    FomodGroup* curGroup = nullptr;
    FomodPluginOption* curPlug = nullptr;
    FomodConditionalPattern* curPat = nullptr;

    size_t pos = 0;
    while (pos < xml.size()) {
        size_t lt = xml.find('<', pos);
        if (lt == std::string::npos) break;

        // Capture inner text between previous '>' and this '<'
        if (lt > pos) {
            std::string text = TrimA(UnescapeXmlEntities(xml.substr(pos, lt - pos)));
            if (!text.empty()) {
                if (inPluginDesc && curPlug) {
                    if (!curPlug->description.empty()) curPlug->description += " ";
                    curPlug->description += text;
                } else if (inCondFlags && curPlug && !curFlagName.empty()) {
                    curPlug->conditionFlags[curFlagName] = text;
                }
            }
        }

        // Skip XML comments <!-- ... -->
        if (xml.compare(lt, 4, "<!--") == 0) {
            size_t endC = xml.find("-->", lt + 4);
            if (endC == std::string::npos) break;
            pos = endC + 3;
            continue;
        }
        // Skip processing instructions <? ... ?>
        if (xml.compare(lt, 2, "<?") == 0) {
            size_t endPi = xml.find("?>", lt + 2);
            if (endPi == std::string::npos) break;
            pos = endPi + 2;
            continue;
        }

        size_t gt = xml.find('>', lt + 1);
        if (gt == std::string::npos) break;
        std::string inner = TrimA(xml.substr(lt + 1, gt - (lt + 1)));
        pos = gt + 1;
        if (inner.empty()) continue;

        bool isClose = (inner.front() == '/');
        bool isSelfClose = (!isClose && inner.back() == '/');
        std::string body = inner;
        if (isClose) body = TrimA(body.substr(1));
        if (isSelfClose) body = TrimA(body.substr(0, body.size() - 1));

        size_t sp = 0;
        while (sp < body.size() && !std::isspace(static_cast<unsigned char>(body[sp]))) ++sp;
        std::string tag = ToLowerA(body.substr(0, sp));

        if (!isClose) {
            if (tag == "modulename") {
                size_t closeM = xml.find('<', pos);
                if (closeM != std::string::npos) {
                    outCfg.moduleName = TrimA(UnescapeXmlEntities(xml.substr(pos, closeM - pos)));
                }
            } else if (tag == "requiredinstallfiles") {
                inRequired = !isSelfClose;
            } else if (tag == "installsteps") {
                inSteps = !isSelfClose;
            } else if (tag == "installstep" && inSteps) {
                outCfg.steps.push_back(FomodStep{ GetXmlAttr(body, "name"), {} });
                curStep = &outCfg.steps.back();
                curGroup = nullptr;
                curPlug = nullptr;
            } else if (tag == "group" && curStep) {
                std::string gName = GetXmlAttr(body, "name");
                std::string gType = GetXmlAttr(body, "type");
                if (gType.empty()) gType = "SelectAny";
                curStep->groups.push_back(FomodGroup{ gName, gType, {} });
                curGroup = &curStep->groups.back();
                curPlug = nullptr;
            } else if (tag == "plugin" && curGroup) {
                curGroup->plugins.push_back(FomodPluginOption{ GetXmlAttr(body, "name"), "", {}, {} });
                curPlug = &curGroup->plugins.back();
            } else if (tag == "description" && curPlug) {
                inPluginDesc = !isSelfClose;
            } else if (tag == "files" && curPlug) {
                inPluginFiles = !isSelfClose;
            } else if (tag == "conditionflags" && curPlug) {
                inCondFlags = !isSelfClose;
            } else if (tag == "flag" && inCondFlags && curPlug) {
                curFlagName = GetXmlAttr(body, "name");
            } else if (tag == "conditionalfileinstalls") {
                inCondInstalls = !isSelfClose;
            } else if (tag == "pattern" && inCondInstalls) {
                outCfg.conditionalPatterns.push_back(FomodConditionalPattern{});
                curPat = &outCfg.conditionalPatterns.back();
                inPatFiles = false;
            } else if (tag == "dependencies" && curPat) {
                std::string op = GetXmlAttr(body, "operator");
                if (!op.empty()) curPat->op = op;
            } else if (tag == "flagdependency" && curPat) {
                FomodFlagDep dep;
                dep.flag  = GetXmlAttr(body, "flag");
                dep.value = GetXmlAttr(body, "value");
                if (!dep.flag.empty()) curPat->flagDeps.push_back(std::move(dep));
            } else if (tag == "files" && curPat) {
                inPatFiles = !isSelfClose;
            } else if ((tag == "file" || tag == "folder") && (inRequired || inPluginFiles || inPatFiles)) {
                FomodFileCopy fc;
                fc.source      = GetXmlAttr(body, "source");
                fc.destination = GetXmlAttr(body, "destination");
                fc.isFolder    = (tag == "folder");
                if (!fc.source.empty() || fc.isFolder) {
                    if (inRequired) outCfg.requiredFiles.push_back(std::move(fc));
                    else if (inPatFiles && curPat) curPat->files.push_back(std::move(fc));
                    else if (curPlug) curPlug->files.push_back(std::move(fc));
                }
            }
        } else {
            if (tag == "requiredinstallfiles") inRequired = false;
            else if (tag == "installsteps")    { inSteps = false; curStep = nullptr; curGroup = nullptr; curPlug = nullptr; }
            else if (tag == "installstep")     { curStep = nullptr; curGroup = nullptr; curPlug = nullptr; }
            else if (tag == "group")           { curGroup = nullptr; curPlug = nullptr; }
            else if (tag == "plugin")          { curPlug = nullptr; inPluginDesc = false; inPluginFiles = false; inCondFlags = false; }
            else if (tag == "description")     inPluginDesc = false;
            else if (tag == "files")           { inPluginFiles = false; inPatFiles = false; }
            else if (tag == "conditionflags")  { inCondFlags = false; curFlagName.clear(); }
            else if (tag == "flag")            curFlagName.clear();
            else if (tag == "conditionalfileinstalls") { inCondInstalls = false; curPat = nullptr; inPatFiles = false; }
            else if (tag == "pattern")         { curPat = nullptr; inPatFiles = false; }
        }
    }

    return !outCfg.steps.empty() || !outCfg.requiredFiles.empty() || !outCfg.conditionalPatterns.empty() || !outCfg.moduleName.empty();
}

std::vector<FomodMemoryRecord> LoadFomodMemory(const std::wstring& profileDir) {
    std::vector<FomodMemoryRecord> out;
    std::string raw;
    JsonValue j;
    std::string err;
    if (!ReadUtf8File(profileDir + L"\\fomod_memory.json", raw) || !ParseJson(raw, j, err) || !j.isObject()) {
        return out;
    }
    auto* recs = j.get("records");
    if (!recs || !recs->isArray()) return out;
    for (const auto& r : recs->asArray()) {
        if (!r.isObject()) continue;
        FomodMemoryRecord m;
        if (auto* v = r.get("modKey"))     m.modKey     = v->asString();
        if (auto* v = r.get("modName"))    m.modName    = v->asString();
        if (auto* v = r.get("modVersion")) m.modVersion = v->asString();
        if (auto* v = r.get("savedAt"))    m.savedAt    = v->asString();
        if (auto* s = r.get("selections"); s && s->isObject()) {
            for (const auto& kv : s->asObject()) {
                if (!kv.second.isArray()) continue;
                std::vector<std::string> opts;
                for (const auto& x : kv.second.asArray()) if (x.isString()) opts.push_back(x.asString());
                m.selections[kv.first] = std::move(opts);
            }
        }
        if (!m.modKey.empty()) out.push_back(std::move(m));
    }
    return out;
}

bool SaveFomodMemory(const std::wstring& profileDir, const std::vector<FomodMemoryRecord>& records) {
    JsonValue::Array arr;
    for (const auto& m : records) {
        JsonValue::Object o;
        o["modKey"]     = m.modKey;
        o["modName"]    = m.modName;
        o["modVersion"] = m.modVersion;
        o["savedAt"]    = m.savedAt;
        JsonValue::Object sel;
        for (const auto& kv : m.selections) {
            JsonValue::Array oa;
            for (const auto& opt : kv.second) oa.push_back(opt);
            sel[kv.first] = std::move(oa);
        }
        o["selections"] = std::move(sel);
        arr.push_back(std::move(o));
    }
    JsonValue::Object root;
    root["schema"]  = "stratum-fomod-memory/1";
    root["records"] = std::move(arr);
    EnsureDirectoriesW(profileDir);
    return WriteUtf8File(profileDir + L"\\fomod_memory.json", SerializeJson(root, 2));
}

FomodReplayResult ReplayFomodSelection(const FomodConfig& cfg,
                                       const FomodMemoryRecord& mem,
                                       const std::wstring& sourceRoot,
                                       const std::wstring& targetDir) {
    FomodReplayResult res;
    if (!EnsureDirectoriesW(targetDir)) {
        res.error = "mkdir_failed";
        return res;
    }

    // 1. Always install <requiredInstallFiles>
    for (const auto& fc : cfg.requiredFiles) {
        res.copiedFiles += ExecuteFomodCopy(fc, sourceRoot, targetDir);
    }

    // Track remembered options so we can report removed/missing ones
    std::set<std::string> matchedSaved;
    std::set<std::string> allSaved;
    for (const auto& kv : mem.selections) {
        for (const auto& opt : kv.second) {
            allSaved.insert(ToLowerA(kv.first) + "::" + ToLowerA(opt));
        }
    }

    // 2. Walk every Step -> Group -> Plugin and match remembered selections
    std::map<std::string, std::string> activeFlags;
    for (const auto& step : cfg.steps) {
        for (const auto& grp : step.groups) {
            std::string gk = step.name + "::" + grp.name;
            // Case-insensitive lookup in mem.selections
            const std::vector<std::string>* chosen = nullptr;
            std::string matchedKey = gk;
            for (const auto& kv : mem.selections) {
                if (ToLowerA(kv.first) == ToLowerA(gk)) {
                    chosen = &kv.second;
                    matchedKey = kv.first;
                    break;
                }
            }

            std::set<std::string> chosenLow;
            if (chosen) {
                for (const auto& x : *chosen) chosenLow.insert(ToLowerA(x));
            }

            for (const auto& plug : grp.plugins) {
                std::string pLow = ToLowerA(plug.name);
                if (chosen && chosenLow.count(pLow)) {
                    matchedSaved.insert(ToLowerA(matchedKey) + "::" + pLow);
                    res.matchedChoices++;
                    res.appliedOptions.push_back(gk + " -> " + plug.name);
                    for (const auto& fc : plug.files) {
                        res.copiedFiles += ExecuteFomodCopy(fc, sourceRoot, targetDir);
                    }
                    for (const auto& fk : plug.conditionFlags) {
                        activeFlags[fk.first] = fk.second;
                    }
                } else if (!chosen) {
                    // Brand-new Step/Group in v2.0 not present in v1.0 memory!
                    res.newOptions.push_back(gk + " -> " + plug.name);
                }
            }
        }
    }

    // 3. Evaluate <conditionalFileInstalls> against collected conditionFlags!
    for (const auto& pat : cfg.conditionalPatterns) {
        if (EvalConditionalPattern(pat, activeFlags)) {
            for (const auto& fc : pat.files) {
                res.copiedFiles += ExecuteFomodCopy(fc, sourceRoot, targetDir);
            }
        }
    }

    for (const auto& kv : mem.selections) {
        for (const auto& opt : kv.second) {
            std::string key = ToLowerA(kv.first) + "::" + ToLowerA(opt);
            if (!matchedSaved.count(key)) {
                res.missingOptions.push_back(kv.first + " -> " + opt);
            }
        }
    }

    res.ok = true;
    return res;
}

FomodReplayResult ReplayFomodCollectionChoices(const FomodConfig& cfg,
                                               const std::vector<FomodCollectionStepChoice>& stepChoices,
                                               const std::wstring& sourceRoot,
                                               const std::wstring& targetDir) {
    FomodReplayResult res;
    if (!EnsureDirectoriesW(targetDir)) {
        res.error = "mkdir_failed";
        return res;
    }

    for (const auto& fc : cfg.requiredFiles) {
        res.copiedFiles += ExecuteFomodCopy(fc, sourceRoot, targetDir);
    }

    std::map<std::string, std::string> activeFlags;
    for (size_t si = 0; si < stepChoices.size(); ++si) {
        const auto& optStep = stepChoices[si];
        const FomodStep* xStep = nullptr;
        // Prefer positional match first when step name is empty ("") or matches at same index!
        if (si < cfg.steps.size() && (optStep.name.empty() || ToLowerA(cfg.steps[si].name) == ToLowerA(optStep.name))) {
            xStep = &cfg.steps[si];
        }
        if (!xStep && !optStep.name.empty()) {
            for (const auto& st : cfg.steps) {
                if (ToLowerA(st.name) == ToLowerA(optStep.name)) { xStep = &st; break; }
            }
        }
        if (!xStep && si < cfg.steps.size()) xStep = &cfg.steps[si];
        if (!xStep) continue;

        for (size_t gi = 0; gi < optStep.groups.size(); ++gi) {
            const auto& optGrp = optStep.groups[gi];
            const FomodGroup* xGrp = nullptr;
            if (gi < xStep->groups.size() && (optGrp.name.empty() || ToLowerA(xStep->groups[gi].name) == ToLowerA(optGrp.name))) {
                xGrp = &xStep->groups[gi];
            }
            if (!xGrp && !optGrp.name.empty()) {
                for (const auto& g : xStep->groups) {
                    if (ToLowerA(g.name) == ToLowerA(optGrp.name)) { xGrp = &g; break; }
                }
            }
            if (!xGrp && gi < xStep->groups.size()) xGrp = &xStep->groups[gi];
            if (!xGrp) continue;

            for (const auto& ch : optGrp.choices) {
                const FomodPluginOption* xPlug = nullptr;
                for (const auto& p : xGrp->plugins) {
                    if (ToLowerA(p.name) == ToLowerA(ch.name)) { xPlug = &p; break; }
                }
                if (!xPlug && ch.idx >= 0 && static_cast<size_t>(ch.idx) < xGrp->plugins.size()) {
                    xPlug = &xGrp->plugins[static_cast<size_t>(ch.idx)];
                }
                if (!xPlug) continue;

                res.matchedChoices++;
                res.appliedOptions.push_back(xStep->name + "::" + xGrp->name + " -> " + xPlug->name);
                for (const auto& fc : xPlug->files) {
                    res.copiedFiles += ExecuteFomodCopy(fc, sourceRoot, targetDir);
                }
                for (const auto& fk : xPlug->conditionFlags) {
                    activeFlags[fk.first] = fk.second;
                }
            }
        }
    }

    for (const auto& pat : cfg.conditionalPatterns) {
        if (EvalConditionalPattern(pat, activeFlags)) {
            for (const auto& fc : pat.files) {
                res.copiedFiles += ExecuteFomodCopy(fc, sourceRoot, targetDir);
            }
        }
    }

    res.ok = true;
    return res;
}

} // namespace stratum::config
