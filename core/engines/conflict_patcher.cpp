#include "conflict_patcher.h"
#include "../pack/pack_crypto.h"
#include "../pack/pack_json.h"
#include "../pack/tes4_masters.h"

#include <windows.h>
#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

using namespace stratum::pack;

namespace stratum::engines {

namespace {

static constexpr wchar_t kPatchFolderName[] = L"_StratumConflictPatch";
static constexpr char    kMergedEspName[]   = "StratumMergedPatch.esp";

std::string LowA(const std::string& s) {
    std::string out = s;
    for (char& c : out) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

std::string TrimA(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

bool FileExistsL(const std::wstring& p) {
    if (p.empty()) return false;
    DWORD a = GetFileAttributesW(ToLongPathW(p).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool DirExistsL(const std::wstring& p) {
    if (p.empty()) return false;
    DWORD a = GetFileAttributesW(ToLongPathW(p).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

void DeleteDirRecursiveL(const std::wstring& dir) {
    if (!DirExistsL(dir)) return;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(ToLongPathW(dir + L"\\*").c_str(), FindExInfoBasic, &fd,
                                FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.cFileName[0] == L'.' &&
                (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
            std::wstring full = dir + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                DeleteDirRecursiveL(full);
            } else {
                SetFileAttributesW(ToLongPathW(full).c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(ToLongPathW(full).c_str());
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(ToLongPathW(dir).c_str());
}

void WalkLayerFiles(const std::wstring& baseDir, const std::wstring& relPrefix,
                    std::vector<std::pair<std::string, uint64_t>>& out) {
    std::wstring pat = ToLongPathW(baseDir + (relPrefix.empty() ? L"\\*" : (L"\\" + relPrefix + L"\\*")));
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(pat.c_str(), FindExInfoBasic, &fd,
                                FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == L'.' &&
            (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
        std::wstring childRel = relPrefix.empty() ? std::wstring(fd.cFileName) : (relPrefix + L"\\" + fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            WalkLayerFiles(baseDir, childRel, out);
        } else {
            uint64_t sz = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
            out.emplace_back(WideToUtf8(childRel), sz);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

bool IsIgnoredMergeFile(const std::string& relLow) {
    if (relLow.rfind("fomod\\", 0) == 0) return true;
    size_t sl = relLow.find_last_of("\\/");
    std::string base = (sl == std::string::npos) ? relLow : relLow.substr(sl + 1);
    if (base == ".stratum_meta.json" || base == "meta.ini" || base == "manifest.json" ||
        base == "readme.txt" || base == "license.txt" || base == "credits.txt" ||
        base == "changelog.txt" || base == "changes.txt" || base == "info.xml") {
        return true;
    }
    return false;
}

// ==================== PART A: UNIVERSAL MULTI-ENGINE CONFIG / JSON / SCRIPT MERGERS ====================

// Recursively merge JSON objects: base = lower priority, overlay = higher priority.
// Counts how many keys from `base` survived into merged output that were NOT present in `overlay` (rescued!).
uint32_t MergeJsonObjectsRecursive(const JsonValue& base, const JsonValue& overlay, JsonValue& outMerged) {
    if (!base.isObject() || !overlay.isObject()) {
        outMerged = overlay;
        return 0;
    }
    const auto& bObj = base.asObject();
    const auto& oObj = overlay.asObject();
    JsonValue::Object res = bObj;
    uint32_t rescued = 0;

    for (const auto& kv : bObj) {
        if (oObj.find(kv.first) == oObj.end()) {
            ++rescued; // this key from lower-priority mod would have been wiped out without merge!
        }
    }
    for (const auto& kv : oObj) {
        auto bit = bObj.find(kv.first);
        if (bit != bObj.end() && bit->second.isObject() && kv.second.isObject()) {
            JsonValue sub;
            rescued += MergeJsonObjectsRecursive(bit->second, kv.second, sub);
            res[kv.first] = std::move(sub);
        } else {
            res[kv.first] = kv.second;
        }
    }
    outMerged = std::move(res);
    return rescued;
}

struct IniSectionData {
    std::string origName;
    std::vector<std::pair<std::string, std::string>> orderedKeys; // (origKey, val)
    std::unordered_map<std::string, size_t> keyIdxByLow;
};

struct IniDoc {
    std::vector<IniSectionData> sections;
    std::unordered_map<std::string, size_t> secIdxByLow;

    void Set(const std::string& sec, const std::string& key, const std::string& val) {
        std::string sLow = LowA(sec);
        std::string kLow = LowA(key);
        auto sit = secIdxByLow.find(sLow);
        size_t sIdx = 0;
        if (sit == secIdxByLow.end()) {
            sIdx = sections.size();
            secIdxByLow[sLow] = sIdx;
            sections.push_back(IniSectionData{ sec, {}, {} });
        } else {
            sIdx = sit->second;
        }
        auto& sd = sections[sIdx];
        auto kit = sd.keyIdxByLow.find(kLow);
        if (kit == sd.keyIdxByLow.end()) {
            sd.keyIdxByLow[kLow] = sd.orderedKeys.size();
            sd.orderedKeys.emplace_back(key, val);
        } else {
            sd.orderedKeys[kit->second].second = val;
        }
    }

    bool HasKey(const std::string& secLow, const std::string& keyLow) const {
        auto sit = secIdxByLow.find(secLow);
        if (sit == secIdxByLow.end()) return false;
        return sections[sit->second].keyIdxByLow.count(keyLow) > 0;
    }

    std::string Serialize() const {
        std::ostringstream oss;
        oss << "; Automatically merged by STRATUM Native Conflict Patcher\r\n";
        for (const auto& s : sections) {
            if (!s.origName.empty()) oss << "\r\n[" << s.origName << "]\r\n";
            for (const auto& kv : s.orderedKeys) {
                oss << kv.first << "=" << kv.second << "\r\n";
            }
        }
        return oss.str();
    }
};

IniDoc ParseIniDoc(const std::string& raw) {
    IniDoc doc;
    std::istringstream iss(raw);
    std::string ln, curSec;
    bool first = true;
    while (std::getline(iss, ln)) {
        if (first && ln.size() >= 3 &&
            static_cast<unsigned char>(ln[0]) == 0xEF &&
            static_cast<unsigned char>(ln[1]) == 0xBB &&
            static_cast<unsigned char>(ln[2]) == 0xBF) {
            ln = ln.substr(3);
        }
        first = false;
        std::string tr = TrimA(ln);
        if (tr.empty() || tr[0] == ';' || tr[0] == '#') continue;
        if (tr.front() == '[' && tr.back() == ']' && tr.size() >= 2) {
            curSec = TrimA(tr.substr(1, tr.size() - 2));
            continue;
        }
        size_t eq = tr.find('=');
        if (eq == std::string::npos) continue;
        std::string k = TrimA(tr.substr(0, eq));
        std::string v = TrimA(tr.substr(eq + 1));
        if (!k.empty()) doc.Set(curSec, k, v);
    }
    return doc;
}

// Merge top-level YAML blocks (e.g., Cyberpunk 2077 TweakXL r6\tweaks\*.yaml) by top-level key
bool MergeYamlFiles(const std::vector<std::string>& rawsLowToHigh, std::string& outMerged, uint32_t& outRescued) {
    outRescued = 0;
    auto parseBlocks = [](const std::string& raw) {
        std::vector<std::pair<std::string, std::string>> blocks;
        std::istringstream iss(raw);
        std::string ln, curKey, curBody;
        auto flush = [&]() {
            if (!curKey.empty()) blocks.emplace_back(curKey, curBody);
            curKey.clear();
            curBody.clear();
        };
        while (std::getline(iss, ln)) {
            if (!ln.empty() && ln.back() == '\r') ln.pop_back();
            std::string tr = TrimA(ln);
            if (tr.empty() || tr[0] == '#') {
                if (!curKey.empty()) curBody += ln + "\n";
                continue;
            }
            bool indented = (ln[0] == ' ' || ln[0] == '\t' || ln[0] == '-');
            size_t colon = ln.find(':');
            if (!indented && colon != std::string::npos) {
                flush();
                curKey = TrimA(ln.substr(0, colon));
                curBody = ln + "\n";
            } else {
                if (!curKey.empty()) curBody += ln + "\n";
            }
        }
        flush();
        return blocks;
    };

    if (rawsLowToHigh.size() < 2) return false;
    auto winnerBlocks = parseBlocks(rawsLowToHigh.back());
    std::set<std::string> winnerKeys;
    for (const auto& b : winnerBlocks) winnerKeys.insert(LowA(b.first));

    std::vector<std::pair<std::string, std::string>> merged;
    std::unordered_map<std::string, size_t> keyPos;
    for (size_t idx = 0; idx < rawsLowToHigh.size(); ++idx) {
        auto blks = parseBlocks(rawsLowToHigh[idx]);
        for (const auto& b : blks) {
            std::string kl = LowA(b.first);
            auto it = keyPos.find(kl);
            if (it == keyPos.end()) {
                keyPos[kl] = merged.size();
                merged.push_back(b);
            } else {
                merged[it->second].second = b.second;
            }
        }
    }
    for (const auto& b : merged) {
        if (!winnerKeys.count(LowA(b.first))) ++outRescued;
    }
    if (outRescued == 0) return false;

    std::ostringstream oss;
    oss << "# Automatically merged by STRATUM Native Conflict Patcher\n";
    for (const auto& b : merged) oss << b.second;
    outMerged = oss.str();
    return true;
}

// ==================== PART B: CREATION ENGINE BINARY TES4 MERGER (LVLI / LVLN / LVSP / FLST -> ESP-FE) ====================

struct CanonFormId {
    std::string masterLow;
    uint32_t    localId = 0; // 24-bit form ID (0x00FFFFFF)
    bool operator==(const CanonFormId& o) const { return localId == o.localId && masterLow == o.masterLow; }
    bool operator<(const CanonFormId& o) const {
        if (masterLow != o.masterLow) return masterLow < o.masterLow;
        return localId < o.localId;
    }
};

struct LvloItem {
    uint16_t    level = 1;
    uint16_t    pad1  = 0;
    CanonFormId ref;
    uint16_t    count = 1;
    uint16_t    pad2  = 0;
    bool operator==(const LvloItem& o) const {
        return level == o.level && count == o.count && ref == o.ref;
    }
};

struct ParsedSubrecord {
    char sig[4]{};
    std::vector<uint8_t> data;
};

struct ParsedTes4ListRecord {
    std::string recType; // "LVLI" | "LVLN" | "LVSP" | "FLST"
    CanonFormId id;
    uint32_t    flags = 0;
    uint16_t    formVersion = 131;
    std::string pluginName;
    std::vector<ParsedSubrecord> nonListSubrecords; // EDID, OBND, LVLD, LVLM, LVLF, etc.
    std::vector<LvloItem> lvloItems;
    std::vector<CanonFormId> flstItems;
};

bool ReadBinaryFileWhole(const std::wstring& path, std::vector<uint8_t>& out, size_t maxBytes = 128u * 1024u * 1024u) {
    out.clear();
    HANDLE h = CreateFileW(ToLongPathW(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 24 || static_cast<size_t>(sz.QuadPart) > maxBytes) {
        CloseHandle(h);
        return false;
    }
    out.resize(static_cast<size_t>(sz.QuadPart));
    size_t total = 0;
    while (total < out.size()) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(out.size() - total, 4u * 1024u * 1024u));
        DWORD rd = 0;
        if (!ReadFile(h, out.data() + total, chunk, &rd, nullptr) || rd == 0) break;
        total += rd;
    }
    CloseHandle(h);
    out.resize(total);
    return total >= 24;
}

inline uint32_t RdU32(const uint8_t* p) { uint32_t v = 0; std::memcpy(&v, p, 4); return v; }
inline uint16_t RdU16(const uint8_t* p) { uint16_t v = 0; std::memcpy(&v, p, 2); return v; }

inline void WrU32(std::vector<uint8_t>& b, uint32_t v) {
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
    b.insert(b.end(), p, p + 4);
}
inline void WrU16(std::vector<uint8_t>& b, uint16_t v) {
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
    b.insert(b.end(), p, p + 2);
}
inline void WrSig(std::vector<uint8_t>& b, const char s[4]) {
    b.insert(b.end(), reinterpret_cast<const uint8_t*>(s), reinterpret_cast<const uint8_t*>(s) + 4);
}

CanonFormId ResolveFormId(uint32_t rawFid, const std::vector<std::string>& mastersLow, const std::string& selfLow) {
    uint32_t modIdx = (rawFid >> 24) & 0xFFu;
    uint32_t loc    = rawFid & 0x00FFFFFFu;
    if (modIdx < mastersLow.size()) return CanonFormId{ mastersLow[modIdx], loc };
    return CanonFormId{ selfLow, loc };
}

void ScanPluginListRecords(const std::wstring& pluginPath,
                           const std::string& pluginName,
                           std::map<std::string, std::string>& masterCanonCase,
                           std::map<CanonFormId, std::vector<ParsedTes4ListRecord>>& outByForm,
                           float& outHedrVer,
                           uint16_t& outFormVer) {
    std::vector<uint8_t> buf;
    if (!ReadBinaryFileWhole(pluginPath, buf)) return;
    if (buf.size() < 24 || std::memcmp(buf.data(), "TES4", 4) != 0) return;

    // Detect 24-byte (FO4/SSE/FNV) vs 20-byte (Oblivion) record header
    size_t recHdrLen = 24;
    if (buf.size() >= 28 && std::memcmp(buf.data() + 24, "HEDR", 4) == 0) recHdrLen = 24;
    else if (buf.size() >= 24 && std::memcmp(buf.data() + 20, "HEDR", 4) == 0) recHdrLen = 20;
    if (recHdrLen != 24) return; // focus strictly on 24-byte TES4 headers (FO4 / SSE / Starfield / FNV / FO3)

    uint32_t tes4DataSz = RdU32(buf.data() + 4);
    uint16_t hdrFormVer = RdU16(buf.data() + 20);
    if (hdrFormVer > 0) outFormVer = hdrFormVer;

    std::vector<std::string> mastersLow;
    std::string selfLow = LowA(pluginName);
    masterCanonCase[selfLow] = pluginName;

    // Parse TES4 header subrecords for MAST & HEDR
    size_t pos = recHdrLen;
    size_t tes4End = std::min(buf.size(), recHdrLen + static_cast<size_t>(tes4DataSz));
    uint32_t extSubSz = 0;
    while (pos + 6 <= tes4End) {
        const char* sig = reinterpret_cast<const char*>(buf.data() + pos);
        uint16_t sz16 = RdU16(buf.data() + pos + 4);
        pos += 6;
        uint32_t subSz = extSubSz ? extSubSz : static_cast<uint32_t>(sz16);
        extSubSz = 0;
        if (pos + subSz > tes4End) break;
        if (std::memcmp(sig, "XXXX", 4) == 0 && subSz == 4) {
            extSubSz = RdU32(buf.data() + pos);
        } else if (std::memcmp(sig, "HEDR", 4) == 0 && subSz >= 4) {
            float v = 1.0f;
            std::memcpy(&v, buf.data() + pos, 4);
            if (v >= 0.9f && v <= 2.5f) outHedrVer = v;
        } else if (std::memcmp(sig, "MAST", 4) == 0 && subSz > 0) {
            const char* p = reinterpret_cast<const char*>(buf.data() + pos);
            size_t len = 0;
            while (len < subSz && p[len] != '\0') ++len;
            if (len > 0) {
                std::string mOrig(p, len);
                std::string mLow = LowA(mOrig);
                mastersLow.push_back(mLow);
                if (!masterCanonCase.count(mLow)) masterCanonCase[mLow] = mOrig;
            }
        }
        pos += subSz;
    }

    // Stream top-level GRUP blocks in O(1) skip for irrelevant groups!
    size_t cur = tes4End;
    while (cur + 24 <= buf.size()) {
        if (std::memcmp(buf.data() + cur, "GRUP", 4) != 0) {
            // Unexpected record outside GRUP: advance past it safely
            uint32_t rSz = RdU32(buf.data() + cur + 4);
            if (cur + 24 + rSz > buf.size()) break;
            cur += 24 + rSz;
            continue;
        }
        uint32_t grpSize = RdU32(buf.data() + cur + 4);
        uint32_t grpType = RdU32(buf.data() + cur + 12);
        if (grpSize < 24 || cur + grpSize > buf.size()) break;

        char label[5]{};
        std::memcpy(label, buf.data() + cur + 8, 4);
        bool interesting = (grpType == 0) &&
            (std::memcmp(label, "LVLI", 4) == 0 ||
             std::memcmp(label, "LVLN", 4) == 0 ||
             std::memcmp(label, "LVSP", 4) == 0 ||
             std::memcmp(label, "FLST", 4) == 0);

        if (!interesting) {
            cur += grpSize; // O(1) skip over WRLD/CELL/REFR/NPC_/WEAP/etc.!
            continue;
        }

        size_t rPos = cur + 24;
        size_t grpEnd = cur + grpSize;
        while (rPos + 24 <= grpEnd) {
            char rSig[5]{};
            std::memcpy(rSig, buf.data() + rPos, 4);
            uint32_t rDataSz = RdU32(buf.data() + rPos + 4);
            uint32_t rFlags  = RdU32(buf.data() + rPos + 8);
            uint32_t rFid    = RdU32(buf.data() + rPos + 12);
            uint16_t rFVer   = RdU16(buf.data() + rPos + 20);
            if (rPos + 24 + rDataSz > grpEnd) break;

            // Skip compressed (0x00040000) or deleted (0x00000020) records safely
            if ((rFlags & 0x00040000u) == 0 && (rFlags & 0x00000020u) == 0 &&
                (std::strcmp(rSig, "LVLI") == 0 || std::strcmp(rSig, "LVLN") == 0 ||
                 std::strcmp(rSig, "LVSP") == 0 || std::strcmp(rSig, "FLST") == 0)) {

                ParsedTes4ListRecord rec;
                rec.recType     = rSig;
                rec.id          = ResolveFormId(rFid, mastersLow, selfLow);
                rec.flags       = rFlags;
                rec.formVersion = rFVer;
                rec.pluginName  = pluginName;

                size_t sPos = rPos + 24;
                size_t sEnd = sPos + rDataSz;
                uint32_t nextExt = 0;
                while (sPos + 6 <= sEnd) {
                    const char* sSig = reinterpret_cast<const char*>(buf.data() + sPos);
                    uint16_t s16 = RdU16(buf.data() + sPos + 4);
                    sPos += 6;
                    uint32_t sLen = nextExt ? nextExt : static_cast<uint32_t>(s16);
                    nextExt = 0;
                    if (sPos + sLen > sEnd) break;

                    if (std::memcmp(sSig, "XXXX", 4) == 0 && sLen == 4) {
                        nextExt = RdU32(buf.data() + sPos);
                    } else if (rec.recType != "FLST" && std::memcmp(sSig, "LVLO", 4) == 0 && sLen == 12) {
                        LvloItem item;
                        item.level = RdU16(buf.data() + sPos + 0);
                        item.pad1  = RdU16(buf.data() + sPos + 2);
                        item.ref   = ResolveFormId(RdU32(buf.data() + sPos + 4), mastersLow, selfLow);
                        item.count = RdU16(buf.data() + sPos + 8);
                        item.pad2  = RdU16(buf.data() + sPos + 10);
                        rec.lvloItems.push_back(std::move(item));
                    } else if (rec.recType != "FLST" && std::memcmp(sSig, "LLCT", 4) == 0) {
                        // Recomputed dynamically during serialization
                    } else if (rec.recType == "FLST" && std::memcmp(sSig, "LNAM", 4) == 0 && sLen == 4) {
                        rec.flstItems.push_back(ResolveFormId(RdU32(buf.data() + sPos), mastersLow, selfLow));
                    } else {
                        ParsedSubrecord ps;
                        std::memcpy(ps.sig, sSig, 4);
                        ps.data.assign(buf.data() + sPos, buf.data() + sPos + sLen);
                        rec.nonListSubrecords.push_back(std::move(ps));
                    }
                    sPos += sLen;
                }
                outByForm[rec.id].push_back(std::move(rec));
            }
            rPos += 24 + rDataSz;
        }
        cur += grpSize;
    }
}

bool WriteMergedTes4Esp(const std::wstring& outEspPath,
                        float hedrVer,
                        uint16_t formVer,
                        const std::vector<std::string>& masterOrigNames,
                        const std::unordered_map<std::string, uint8_t>& masterIdxByLow,
                        const std::map<std::string, std::vector<ParsedTes4ListRecord>>& mergedByType) {
    auto encodeFid = [&](const CanonFormId& c) -> uint32_t {
        auto it = masterIdxByLow.find(c.masterLow);
        uint8_t idx = (it != masterIdxByLow.end()) ? it->second : static_cast<uint8_t>(masterOrigNames.size());
        return (static_cast<uint32_t>(idx) << 24) | (c.localId & 0x00FFFFFFu);
    };

    // Build GRUP payloads first so we know exact total record count for HEDR
    uint32_t totalRecsAndGrups = 0;
    std::vector<uint8_t> grupsBytes;

    for (const char* grpSig : { "LVLI", "LVLN", "LVSP", "FLST" }) {
        auto git = mergedByType.find(grpSig);
        if (git == mergedByType.end() || git->second.empty()) continue;

        std::vector<uint8_t> grpBody;
        for (const auto& rec : git->second) {
            std::vector<uint8_t> subPayload;
            for (const auto& ps : rec.nonListSubrecords) {
                if (ps.data.size() > 65535) continue;
                WrSig(subPayload, ps.sig);
                WrU16(subPayload, static_cast<uint16_t>(ps.data.size()));
                subPayload.insert(subPayload.end(), ps.data.begin(), ps.data.end());
            }
            if (rec.recType != "FLST") {
                uint8_t llct = static_cast<uint8_t>(std::min<size_t>(255, rec.lvloItems.size()));
                WrSig(subPayload, "LLCT");
                WrU16(subPayload, 1);
                subPayload.push_back(llct);
                for (size_t k = 0; k < llct; ++k) {
                    const auto& it = rec.lvloItems[k];
                    WrSig(subPayload, "LVLO");
                    WrU16(subPayload, 12);
                    WrU16(subPayload, it.level);
                    WrU16(subPayload, it.pad1);
                    WrU32(subPayload, encodeFid(it.ref));
                    WrU16(subPayload, it.count);
                    WrU16(subPayload, it.pad2);
                }
            } else {
                for (const auto& fid : rec.flstItems) {
                    WrSig(subPayload, "LNAM");
                    WrU16(subPayload, 4);
                    WrU32(subPayload, encodeFid(fid));
                }
            }

            // 24-byte TES4 record header
            WrSig(grpBody, rec.recType.c_str());
            WrU32(grpBody, static_cast<uint32_t>(subPayload.size()));
            WrU32(grpBody, rec.flags & ~0x00040000u); // ensure uncompressed
            WrU32(grpBody, encodeFid(rec.id));
            WrU32(grpBody, 0);
            WrU16(grpBody, rec.formVersion ? rec.formVersion : formVer);
            WrU16(grpBody, 0);
            grpBody.insert(grpBody.end(), subPayload.begin(), subPayload.end());
            totalRecsAndGrups++;
        }

        // 24-byte GRUP header
        WrSig(grupsBytes, "GRUP");
        WrU32(grupsBytes, static_cast<uint32_t>(24 + grpBody.size()));
        WrSig(grupsBytes, grpSig);
        WrU32(grupsBytes, 0); // Top-level GRUP type
        WrU32(grupsBytes, 0);
        WrU32(grupsBytes, 0);
        grupsBytes.insert(grupsBytes.end(), grpBody.begin(), grpBody.end());
        totalRecsAndGrups++;
    }

    // Build TES4 header payload: HEDR + CNAM + SNAM + MAST/DATA
    std::vector<uint8_t> tes4Sub;
    WrSig(tes4Sub, "HEDR");
    WrU16(tes4Sub, 12);
    const uint8_t* vp = reinterpret_cast<const uint8_t*>(&hedrVer);
    tes4Sub.insert(tes4Sub.end(), vp, vp + 4);
    WrU32(tes4Sub, totalRecsAndGrups);
    WrU32(tes4Sub, 0x00000800u);

    const std::string author = "STRATUM Native Conflict Patcher";
    WrSig(tes4Sub, "CNAM");
    WrU16(tes4Sub, static_cast<uint16_t>(author.size() + 1));
    tes4Sub.insert(tes4Sub.end(), author.begin(), author.end());
    tes4Sub.push_back(0);

    for (const auto& mName : masterOrigNames) {
        WrSig(tes4Sub, "MAST");
        WrU16(tes4Sub, static_cast<uint16_t>(mName.size() + 1));
        tes4Sub.insert(tes4Sub.end(), mName.begin(), mName.end());
        tes4Sub.push_back(0);
        WrSig(tes4Sub, "DATA");
        WrU16(tes4Sub, 8);
        for (int z = 0; z < 8; ++z) tes4Sub.push_back(0);
    }

    std::vector<uint8_t> finalFile;
    finalFile.reserve(24 + tes4Sub.size() + grupsBytes.size());
    WrSig(finalFile, "TES4");
    WrU32(finalFile, static_cast<uint32_t>(tes4Sub.size()));
    WrU32(finalFile, 0x00000200u); // ESL light flag (ESP-FE -> 0 full ESP slots!)
    WrU32(finalFile, 0);
    WrU32(finalFile, 0);
    WrU16(finalFile, formVer);
    WrU16(finalFile, 0);
    finalFile.insert(finalFile.end(), tes4Sub.begin(), tes4Sub.end());
    finalFile.insert(finalFile.end(), grupsBytes.begin(), grupsBytes.end());

    EnsureDirectoriesW(ParentDirW(outEspPath));
    HANDLE h = CreateFileW(ToLongPathW(outEspPath).c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    BOOL ok = WriteFile(h, finalFile.data(), static_cast<DWORD>(finalFile.size()), &wr, nullptr) && wr == finalFile.size();
    CloseHandle(h);
    return ok == TRUE;
}

// Mount or remove _StratumConflictPatch layer inside the profile's .stratum file (top of Base layers, below User Fork!)
bool UpdateStratumPatchLayer(const std::wstring& profilePath, const std::wstring& patchDir, bool mount) {
    std::string raw;
    if (!ReadUtf8File(profilePath, raw)) return false;
    std::string patchUtf8 = WideToUtf8(patchDir);
    std::string patchLow  = LowA(patchUtf8);

    std::vector<std::string> lines;
    {
        std::istringstream iss(raw);
        std::string ln;
        while (std::getline(iss, ln)) {
            if (!ln.empty() && ln.back() == '\r') ln.pop_back();
            std::string tr = TrimA(ln);
            if (tr.rfind("layer=", 0) == 0 && LowA(TrimA(tr.substr(6))) == patchLow) continue;
            if (tr.rfind("#disabled_layer=", 0) == 0 && LowA(TrimA(tr.substr(16))) == patchLow) continue;
            lines.push_back(std::move(ln));
        }
    }

    if (mount) {
        // Insert right before the first `layer=` inside the main Data/Mods [root] block (highest base priority!)
        int insertAt = -1;
        int firstDataOw = -1;
        bool inRoot = false;
        bool isIso = false;
        for (size_t i = 0; i < lines.size(); ++i) {
            std::string tr = TrimA(lines[i]);
            if (tr == "[root]") { inRoot = true; isIso = false; continue; }
            if (!inRoot) continue;
            if (tr == "isolate=1") { isIso = true; continue; }
            if (isIso) continue;
            if (tr.rfind("overwrite=", 0) == 0 || tr.rfind("fork_overwrite=", 0) == 0) {
                firstDataOw = static_cast<int>(i);
            }
            if (tr.rfind("layer=", 0) == 0 || tr.rfind("#disabled_layer=", 0) == 0) {
                insertAt = static_cast<int>(i);
                break;
            }
        }
        if (insertAt >= 0) {
            lines.insert(lines.begin() + insertAt, "layer=" + patchUtf8);
        } else if (firstDataOw >= 0) {
            lines.insert(lines.begin() + firstDataOw + 1, "layer=" + patchUtf8);
        }
    }

    std::ostringstream oss;
    for (const auto& l : lines) oss << l << "\r\n";
    return WriteUtf8File(profilePath, oss.str());
}

void UpdatePluginsTxtForMergedEsp(const std::wstring& pluginsTxtPath, bool enable) {
    if (pluginsTxtPath.empty() || !FileExistsL(pluginsTxtPath)) return;
    std::string raw;
    if (!ReadUtf8File(pluginsTxtPath, raw)) return;
    std::string mergedLow = LowA(kMergedEspName);

    std::vector<std::string> lines;
    std::istringstream iss(raw);
    std::string ln;
    while (std::getline(iss, ln)) {
        if (!ln.empty() && ln.back() == '\r') ln.pop_back();
        std::string tr = TrimA(ln);
        std::string nm = (!tr.empty() && tr[0] == '*') ? TrimA(tr.substr(1)) : tr;
        if (LowA(nm) == mergedLow) continue;
        lines.push_back(std::move(ln));
    }

    if (enable) {
        // Insert right before any StratumTurbo_*.esp dummy loaders (or at the very bottom)
        size_t pos = lines.size();
        for (size_t i = 0; i < lines.size(); ++i) {
            std::string tr = TrimA(lines[i]);
            std::string nm = (!tr.empty() && tr[0] == '*') ? TrimA(tr.substr(1)) : tr;
            if (LowA(nm).rfind("stratumturbo_", 0) == 0) { pos = i; break; }
        }
        lines.insert(lines.begin() + static_cast<ptrdiff_t>(pos), std::string("*") + kMergedEspName);
    }

    std::ostringstream oss;
    for (const auto& l : lines) oss << l << "\r\n";
    WriteUtf8File(pluginsTxtPath, oss.str());
}

} // namespace

ConflictPatchReport RunNativeConflictPatcher(const ConflictPatchContext& ctx, bool dryRun) {
    ConflictPatchReport rep;
    rep.archetype = ctx.archetype;
    std::wstring patchDir = ctx.profileDir + L"\\mods_patches\\" + kPatchFolderName;
    rep.patchDir = WideToUtf8(patchDir);
    rep.patchActive = DirExistsL(patchDir);

    std::wstring patchDirLow = patchDir;
    for (wchar_t& c : patchDirLow) c = static_cast<wchar_t>(towlower(c));

    // Filter out our own patch / turbo synthetic layers from input list
    std::vector<PatchLayerInput> srcLayers;
    for (const auto& l : ctx.activeLayersHighToLow) {
        std::wstring low = l.rootDir;
        for (wchar_t& c : low) c = static_cast<wchar_t>(towlower(c));
        if (low == patchDirLow || low.find(L"_stratumconflictpatch") != std::wstring::npos ||
            low.find(L"_stratumturbopack") != std::wstring::npos) continue;
        srcLayers.push_back(l);
    }

    if (!dryRun) {
        DeleteDirRecursiveL(patchDir);
    }

    // ==================== 1. UNIVERSAL MULTI-ENGINE TEXT / JSON / INI / YAML / PAK SCAN ====================
    struct LayerFileHit {
        size_t layerIdx; // index in srcLayers (0 = highest priority)
        std::string origRel;
        uint64_t size;
    };
    std::unordered_map<std::string, std::vector<LayerFileHit>> filesByRelLow;
    std::unordered_map<std::string, std::wstring> pluginWinningPath; // for TES4 part

    for (size_t li = 0; li < srcLayers.size(); ++li) {
        std::vector<std::pair<std::string, uint64_t>> files;
        WalkLayerFiles(srcLayers[li].rootDir, L"", files);
        for (const auto& f : files) {
            std::string relLow = LowA(f.first);
            if (relLow.find('\\') == std::string::npos && IsBethesdaPluginExt(relLow)) {
                if (pluginWinningPath.find(relLow) == pluginWinningPath.end()) {
                    pluginWinningPath[relLow] = srcLayers[li].rootDir + L"\\" + Utf8ToWide(f.first);
                }
            }
            if (IsIgnoredMergeFile(relLow)) continue;
            bool isMergeable =
                relLow.ends_with(".json") || relLow.ends_with(".ini") || relLow.ends_with(".cfg") ||
                relLow.ends_with(".yaml") || relLow.ends_with(".yml") || relLow.ends_with(".pak");
            if (!isMergeable) continue;
            if (!relLow.ends_with(".pak") && f.second > 2u * 1024u * 1024u) continue;
            filesByRelLow[relLow].push_back(LayerFileHit{ li, f.first, f.second });
        }
    }

    bool wroteAnything = false;

    for (const auto& kv : filesByRelLow) {
        if (kv.second.size() < 2) continue;
        const std::string& relLow = kv.first;
        // Order hits LOWEST-priority -> HIGHEST-priority for clean layered merge
        std::vector<LayerFileHit> hits = kv.second;
        std::sort(hits.begin(), hits.end(), [](const LayerFileHit& a, const LayerFileHit& b) {
            return a.layerIdx > b.layerIdx; // larger index = lower priority first!
        });

        std::vector<std::string> srcNames;
        for (const auto& h : hits) srcNames.push_back(srcLayers[h.layerIdx].name);

        if (relLow.ends_with(".pak")) {
            rep.uePakConflicts++;
            rep.items.push_back(ConflictPatchItem{
                "ue_pak", hits.back().origRel, std::move(srcNames), 0,
                "Winning PAK priority: " + srcLayers[hits.back().layerIdx].name
            });
            continue;
        }

        rep.textConflictsAnalyzed++;
        std::vector<std::string> raws;
        bool allRead = true;
        for (const auto& h : hits) {
            std::string r;
            if (!ReadUtf8File(srcLayers[h.layerIdx].rootDir + L"\\" + Utf8ToWide(h.origRel), r)) {
                allRead = false;
                break;
            }
            raws.push_back(std::move(r));
        }
        if (!allRead || raws.size() < 2) continue;

        if (relLow.ends_with(".json")) {
            std::vector<JsonValue> parsed;
            bool allObj = true;
            for (const auto& r : raws) {
                JsonValue j; std::string jErr;
                if (!ParseJson(r, j, jErr) || !j.isObject()) { allObj = false; break; }
                parsed.push_back(std::move(j));
            }
            if (allObj && parsed.size() >= 2) {
                JsonValue acc = parsed[0];
                for (size_t k = 1; k < parsed.size(); ++k) {
                    JsonValue next;
                    MergeJsonObjectsRecursive(acc, parsed[k], next);
                    acc = std::move(next);
                }
                // Count how many keys survived in `acc` that were absent in highest-priority winner!
                JsonValue dummy;
                uint32_t rescued = MergeJsonObjectsRecursive(acc, parsed.back(), dummy);
                if (rescued > 0) {
                    rep.textFilesMerged++;
                    rep.textKeysRescued += rescued;
                    if (!dryRun) {
                        std::wstring outP = patchDir + L"\\" + Utf8ToWide(hits.back().origRel);
                        EnsureDirectoriesW(ParentDirW(outP));
                        if (WriteUtf8File(outP, SerializeJson(acc, 2))) wroteAnything = true;
                    }
                    rep.items.push_back(ConflictPatchItem{
                        "json", hits.back().origRel, std::move(srcNames), rescued,
                        "Deep JSON object merge rescued " + std::to_string(rescued) + " key(s)"
                    });
                }
            }
        } else if (relLow.ends_with(".ini") || relLow.ends_with(".cfg")) {
            IniDoc merged;
            for (const auto& r : raws) {
                IniDoc d = ParseIniDoc(r);
                for (const auto& s : d.sections) {
                    for (const auto& ek : s.orderedKeys) merged.Set(s.origName, ek.first, ek.second);
                }
            }
            IniDoc winner = ParseIniDoc(raws.back());
            uint32_t rescued = 0;
            for (const auto& s : merged.sections) {
                std::string sLow = LowA(s.origName);
                for (const auto& ek : s.orderedKeys) {
                    if (!winner.HasKey(sLow, LowA(ek.first))) ++rescued;
                }
            }
            if (rescued > 0) {
                rep.textFilesMerged++;
                rep.textKeysRescued += rescued;
                if (!dryRun) {
                    std::wstring outP = patchDir + L"\\" + Utf8ToWide(hits.back().origRel);
                    EnsureDirectoriesW(ParentDirW(outP));
                    if (WriteUtf8File(outP, merged.Serialize())) wroteAnything = true;
                }
                rep.items.push_back(ConflictPatchItem{
                    "ini", hits.back().origRel, std::move(srcNames), rescued,
                    "INI/CFG section merge rescued " + std::to_string(rescued) + " key(s)"
                });
            }
        } else if (relLow.ends_with(".yaml") || relLow.ends_with(".yml")) {
            std::string mergedYml;
            uint32_t rescued = 0;
            if (MergeYamlFiles(raws, mergedYml, rescued) && rescued > 0) {
                rep.textFilesMerged++;
                rep.textKeysRescued += rescued;
                if (!dryRun) {
                    std::wstring outP = patchDir + L"\\" + Utf8ToWide(hits.back().origRel);
                    EnsureDirectoriesW(ParentDirW(outP));
                    if (WriteUtf8File(outP, mergedYml)) wroteAnything = true;
                }
                rep.items.push_back(ConflictPatchItem{
                    "yaml_script", hits.back().origRel, std::move(srcNames), rescued,
                    "YAML/TweakXL merge rescued " + std::to_string(rescued) + " block(s)"
                });
            }
        }
    }

    // ==================== 2. CREATION ENGINE NATIVE BINARY TES4 MERGER (LVLI / LVLN / LVSP / FLST) ====================
    std::wstring pluginsTxt = ctx.appDataProfileDir.empty() ? L"" : (ctx.appDataProfileDir + L"\\plugins.txt");
    if (ctx.loadOrderFormat == "bethesda_plugins_txt" && FileExistsL(pluginsTxt)) {
        // Also index vanilla Data\ and overwrite\Data plugins
        auto scanDirPlugins = [&](const std::wstring& dir, bool overwriteExisting) {
            if (dir.empty()) return;
            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileExW(ToLongPathW(dir + L"\\*").c_str(), FindExInfoBasic, &fd,
                                        FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
            if (h == INVALID_HANDLE_VALUE) return;
            do {
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
                std::string low = LowA(WideToUtf8(fd.cFileName));
                if (IsBethesdaPluginExt(low)) {
                    if (overwriteExisting || pluginWinningPath.find(low) == pluginWinningPath.end()) {
                        pluginWinningPath[low] = dir + L"\\" + fd.cFileName;
                    }
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        };
        scanDirPlugins(ctx.dataDir, false);
        scanDirPlugins(ctx.overwriteData, true);

        // Parse enabled plugins from plugins.txt
        std::vector<std::string> activePlugins;
        std::string pRaw;
        if (ReadUtf8File(pluginsTxt, pRaw)) {
            std::istringstream iss(pRaw);
            std::string ln;
            while (std::getline(iss, ln)) {
                ln = TrimA(ln);
                if (ln.empty() || ln[0] == '#') continue;
                if (ln[0] == '*') {
                    std::string nm = TrimA(ln.substr(1));
                    std::string low = LowA(nm);
                    if (low == LowA(kMergedEspName) || low.rfind("stratumturbo_", 0) == 0) continue;
                    activePlugins.push_back(nm);
                }
            }
        }

        // Also scan base official master if present in dataDir so base entries are known
        std::map<std::string, std::string> masterCanonCase;
        std::map<CanonFormId, std::vector<ParsedTes4ListRecord>> byForm;
        float hedrVer = 1.0f;
        uint16_t formVer = 131;

        for (const auto& pName : activePlugins) {
            auto pit = pluginWinningPath.find(LowA(pName));
            if (pit == pluginWinningPath.end()) continue;
            rep.tes4PluginsScanned++;
            ScanPluginListRecords(pit->second, pName, masterCanonCase, byForm, hedrVer, formVer);
        }

        std::map<std::string, std::vector<ParsedTes4ListRecord>> mergedByType;
        std::set<std::string> neededMastersLow;

        for (const auto& kv : byForm) {
            const auto& touches = kv.second;
            if (touches.size() < 2) continue;

            // Highest-priority plugin is touches.back() (last in plugins.txt!)
            const auto& winner = touches.back();
            ParsedTes4ListRecord mergedRec = winner;
            uint32_t rescued = 0;

            if (winner.recType != "FLST") {
                std::vector<LvloItem> unionItems = winner.lvloItems;
                for (size_t ti = 0; ti + 1 < touches.size(); ++ti) {
                    for (const auto& item : touches[ti].lvloItems) {
                        bool exists = false;
                        for (const auto& ex : unionItems) {
                            if (ex == item) { exists = true; break; }
                        }
                        if (!exists && unionItems.size() < 255) {
                            unionItems.push_back(item);
                            ++rescued;
                        }
                    }
                }
                if (rescued == 0) continue;
                mergedRec.lvloItems = std::move(unionItems);
                for (const auto& it : mergedRec.lvloItems) neededMastersLow.insert(it.ref.masterLow);
            } else {
                std::vector<CanonFormId> unionFids = winner.flstItems;
                for (size_t ti = 0; ti + 1 < touches.size(); ++ti) {
                    for (const auto& fid : touches[ti].flstItems) {
                        bool exists = false;
                        for (const auto& ex : unionFids) {
                            if (ex == fid) { exists = true; break; }
                        }
                        if (!exists) {
                            unionFids.push_back(fid);
                            ++rescued;
                        }
                    }
                }
                if (rescued == 0) continue;
                mergedRec.flstItems = std::move(unionFids);
                for (const auto& f : mergedRec.flstItems) neededMastersLow.insert(f.masterLow);
            }

            neededMastersLow.insert(mergedRec.id.masterLow);
            std::vector<std::string> srcPlugs;
            for (const auto& t : touches) srcPlugs.push_back(t.pluginName);

            char fidHex[32]{};
            std::snprintf(fidHex, sizeof(fidHex), "0x%06X", mergedRec.id.localId);
            std::string mDisp = masterCanonCase.count(mergedRec.id.masterLow)
                ? masterCanonCase[mergedRec.id.masterLow] : mergedRec.id.masterLow;

            rep.tes4RecordsMerged++;
            rep.tes4EntriesRescued += rescued;
            rep.items.push_back(ConflictPatchItem{
                "tes4_" + LowA(mergedRec.recType),
                mDisp + ":" + fidHex,
                std::move(srcPlugs),
                rescued,
                mergedRec.recType + " union rescued " + std::to_string(rescued) + " entry(s) into ESP-FE"
            });
            mergedByType[mergedRec.recType].push_back(std::move(mergedRec));
        }

        if (rep.tes4RecordsMerged > 0) {
            rep.mergedPluginName = kMergedEspName;
            if (!dryRun) {
                // Order masters deterministically: official/base first, then in activePlugins order
                std::vector<std::string> masterOrigNames;
                std::unordered_map<std::string, uint8_t> masterIdxByLow;
                auto addMaster = [&](const std::string& low) {
                    if (masterIdxByLow.count(low) || !neededMastersLow.count(low)) return;
                    if (masterOrigNames.size() >= 253) return;
                    masterIdxByLow[low] = static_cast<uint8_t>(masterOrigNames.size());
                    masterOrigNames.push_back(masterCanonCase.count(low) ? masterCanonCase[low] : low);
                };
                // Put .esm / official masters first
                for (const auto& ml : neededMastersLow) {
                    if (ml.ends_with(".esm")) addMaster(ml);
                }
                for (const auto& ap : activePlugins) addMaster(LowA(ap));
                for (const auto& ml : neededMastersLow) addMaster(ml);

                std::wstring espOut = patchDir + L"\\" + Utf8ToWide(kMergedEspName);
                if (WriteMergedTes4Esp(espOut, hedrVer, formVer, masterOrigNames, masterIdxByLow, mergedByType)) {
                    wroteAnything = true;
                    UpdatePluginsTxtForMergedEsp(pluginsTxt, true);
                }
            }
        }
    }

    if (!dryRun) {
        if (wroteAnything) {
            UpdateStratumPatchLayer(ctx.profilePath, patchDir, true);
            rep.patchActive = true;
        } else {
            UpdateStratumPatchLayer(ctx.profilePath, patchDir, false);
            if (!pluginsTxt.empty()) UpdatePluginsTxtForMergedEsp(pluginsTxt, false);
            rep.patchActive = false;
        }
    }

    rep.ok = true;
    return rep;
}

bool RevertNativeConflictPatch(const ConflictPatchContext& ctx, std::string& outError) {
    std::wstring patchDir = ctx.profileDir + L"\\mods_patches\\" + kPatchFolderName;
    DeleteDirRecursiveL(patchDir);
    if (!UpdateStratumPatchLayer(ctx.profilePath, patchDir, false)) {
        outError = "failed_updating_stratum_profile";
        return false;
    }
    if (ctx.loadOrderFormat == "bethesda_plugins_txt" && !ctx.appDataProfileDir.empty()) {
        UpdatePluginsTxtForMergedEsp(ctx.appDataProfileDir + L"\\plugins.txt", false);
    }
    return true;
}

} // namespace stratum::engines
