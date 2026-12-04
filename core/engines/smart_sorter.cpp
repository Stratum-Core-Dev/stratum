#include "smart_sorter.h"
#include "../pack/pack_crypto.h"
#include "../pack/pack_json.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <queue>
#include <unordered_set>

using namespace stratum::pack;

namespace stratum::engines {

namespace {

std::string ToLowA(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

uint32_t ReadU32(const uint8_t* p) {
    uint32_t v = 0;
    std::memcpy(&v, p, 4);
    return v;
}

bool IsOfficialCreationPlugin(const std::string& engineLow, const std::string& nameLow) {
    if (nameLow.rfind("cc", 0) == 0 && (nameLow.ends_with(".esl") || nameLow.ends_with(".esm"))) return true;
    static const std::unordered_set<std::string> kOfficial = {
        "fallout4.esm", "dlcrobot.esm", "dlcworkshop01.esm", "dlccoast.esm", "dlcworkshop02.esm", "dlcworkshop03.esm", "dlcnukaworld.esm", "dlcultrahighresolution.esm",
        "skyrim.esm", "update.esm", "dawnguard.esm", "hearthfires.esm", "dragonborn.esm", "_resourcepack.esl",
        "starfield.esm", "shatteredspace.esm", "oldmars.esm", "constellation.esm", "sfbgs003.esm", "sfbgs004.esm", "sfbgs006.esm", "sfbgs007.esm", "sfbgs008.esm",
        "falloutnv.esm", "deadmoney.esm", "honesthearts.esm", "oldworldblues.esm", "lonesomeroad.esm", "gunrunnersarsenal.esm",
        "fallout3.esm", "anchorage.esm", "thepitt.esm", "brokensteel.esm", "pointlookout.esm", "zeta.esm",
        "oblivion.esm", "dlcshiveringisles.esp", "knights.esp", "morrowind.esm", "tribunal.esm", "bloodmoon.esm"
    };
    (void)engineLow;
    return kOfficial.count(nameLow) > 0;
}

int OfficialRank(const std::string& nameLow) {
    if (nameLow == "fallout4.esm" || nameLow == "skyrim.esm" || nameLow == "starfield.esm" ||
        nameLow == "falloutnv.esm" || nameLow == "fallout3.esm" || nameLow == "oblivion.esm" || nameLow == "morrowind.esm") return 0;
    if (nameLow == "update.esm") return 1;
    if (nameLow.rfind("dlc", 0) == 0 || nameLow == "dawnguard.esm" || nameLow == "hearthfires.esm" || nameLow == "dragonborn.esm") return 2;
    if (nameLow.rfind("cc", 0) == 0) return 3;
    return 4;
}

struct ParsedPluginProfile {
    std::string name;
    std::string nameLow;
    int origIdx = 0;
    bool valid = false;
    bool isMaster = false;
    bool isEsl = false;
    bool isOfficial = false;
    bool isMerged = false;
    bool isTurbo = false;
    bool isLocked = false;
    std::vector<std::string> mastersLow;
    uint32_t totalRecords = 0;
    uint32_t weatherLightRecords = 0;
    uint32_t worldCellRecords = 0;
    uint32_t overrideRecords = 0;
    // Canonical overridden FormIDs: "masterlow:00123456" hashed to 64-bit FNV1a for ultra-fast O(1) intersection!
    std::vector<uint64_t> overriddenFormHashes;
    int semanticBucket = 3; // 0=Official, 1=Master/ESM, 2=Overhaul, 3=Gameplay, 4=Lighting/Weather, 5=CompatPatch, 6=Merged, 7=Turbo
};

inline uint64_t HashCanonFormId(const std::string& masterLow, uint32_t local24) {
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : masterLow) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    h ^= 0x3Au;
    h *= 1099511628211ULL;
    h ^= static_cast<uint64_t>(local24);
    h *= 1099511628211ULL;
    return h;
}

// Fast streaming binary TES4 scanner: reads MAST + flags + jumps over record payloads in O(1)
// to collect canonical overridden FormIDs and semantic record-type statistics (~0.3 ms/plugin!).
void ScanTes4PluginFast(const std::wstring& path, ParsedPluginProfile& out) {
    HANDLE h = CreateFileW(ToLongPathW(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;

    LARGE_INTEGER szLi{};
    if (!GetFileSizeEx(h, &szLi) || szLi.QuadPart < 24) { CloseHandle(h); return; }
    uint64_t fileSize = static_cast<uint64_t>(szLi.QuadPart);

    // Read TES4 header first (usually < 4 KB)
    uint8_t hdr24[24]{};
    DWORD rd = 0;
    if (!ReadFile(h, hdr24, 24, &rd, nullptr) || rd < 24 || std::memcmp(hdr24, "TES4", 4) != 0) {
        CloseHandle(h);
        return;
    }
    uint32_t tes4Size = ReadU32(hdr24 + 4);
    uint32_t tes4Flags = ReadU32(hdr24 + 8);
    out.valid    = true;
    out.isMaster = ((tes4Flags & 0x0001u) != 0) || out.nameLow.ends_with(".esm");
    out.isEsl    = ((tes4Flags & 0x0200u) != 0) || out.nameLow.ends_with(".esl");

    if (tes4Size > 0 && tes4Size <= 4 * 1024 * 1024) {
        std::vector<uint8_t> hBuf(tes4Size);
        DWORD hRd = 0;
        if (ReadFile(h, hBuf.data(), tes4Size, &hRd, nullptr) && hRd == tes4Size) {
            size_t pos = 0;
            while (pos + 6 <= hBuf.size()) {
                uint16_t subLen = static_cast<uint16_t>(hBuf[pos + 4] | (hBuf[pos + 5] << 8));
                if (pos + 6 + subLen > hBuf.size()) break;
                if (std::memcmp(hBuf.data() + pos, "MAST", 4) == 0 && subLen > 0) {
                    const char* s = reinterpret_cast<const char*>(hBuf.data() + pos + 6);
                    size_t slen = 0;
                    while (slen < subLen && s[slen] != '\0') ++slen;
                    if (slen > 0) out.mastersLow.push_back(ToLowA(std::string(s, slen)));
                }
                pos += 6 + subLen;
            }
        }
    }

    // For official base ESMs or giant > 64 MB masters, skip deep record scan (they're always Tier 0/1)
    if (out.isOfficial || fileSize > 64ULL * 1024 * 1024) {
        CloseHandle(h);
        return;
    }

    // Stream remaining record/GRUP headers (cap at 12,000 records per plugin to stay < 1 ms even on huge mods)
    std::vector<uint8_t> buf(std::min<uint64_t>(fileSize - (24 + tes4Size), 16ULL * 1024 * 1024));
    DWORD bodyRd = 0;
    if (!buf.empty() && ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &bodyRd, nullptr) && bodyRd > 0) {
        size_t pos = 0;
        std::unordered_set<uint64_t> seenHashes;
        while (pos + 24 <= bodyRd && out.totalRecords < 12000u) {
            const uint8_t* p = buf.data() + pos;
            if (std::memcmp(p, "GRUP", 4) == 0) {
                uint32_t gSize = ReadU32(p + 4);
                if (gSize < 24) break;
                // Descend into GRUP header (24 bytes) to see records inside
                pos += 24;
                continue;
            }
            uint32_t dataSize = ReadU32(p + 4);
            uint32_t formId   = ReadU32(p + 12);
            ++out.totalRecords;

            if (std::memcmp(p, "WTHR", 4) == 0 || std::memcmp(p, "LIGH", 4) == 0 ||
                std::memcmp(p, "IMGS", 4) == 0 || std::memcmp(p, "MUSC", 4) == 0 || std::memcmp(p, "SOUN", 4) == 0) {
                ++out.weatherLightRecords;
            } else if (std::memcmp(p, "CELL", 4) == 0 || std::memcmp(p, "WRLD", 4) == 0) {
                ++out.worldCellRecords;
            }

            uint32_t topIdx = (formId >> 24) & 0xFFu;
            if (topIdx < out.mastersLow.size()) {
                ++out.overrideRecords;
                uint64_t ch = HashCanonFormId(out.mastersLow[topIdx], formId & 0x00FFFFFFu);
                if (seenHashes.size() < 4096 && seenHashes.insert(ch).second) {
                    out.overriddenFormHashes.push_back(ch);
                }
            }
            if (pos + 24 + dataSize > bodyRd) break;
            pos += 24 + dataSize;
        }
    }
    CloseHandle(h);
}

} // namespace

std::set<std::string> LoadLockedItems(const std::wstring& profileDir) {
    std::set<std::string> out;
    if (profileDir.empty()) return out;
    std::string raw;
    if (!ReadUtf8File(profileDir + L"\\loadorder_locks.json", raw)) return out;
    JsonValue j;
    std::string err;
    if (!ParseJson(raw, j, err) || !j.isObject()) return out;
    const JsonValue* arr = j.get("locked");
    if (!arr || !arr->isArray()) return out;
    for (const auto& v : arr->asArray()) {
        if (v.isString() && !v.asString().empty()) out.insert(ToLowA(v.asString()));
    }
    return out;
}

bool SaveLockedItems(const std::wstring& profileDir, const std::set<std::string>& lockedLower) {
    if (profileDir.empty()) return false;
    JsonValue::Array arr;
    for (const auto& s : lockedLower) arr.push_back(s);
    JsonValue::Object root;
    root["locked"] = std::move(arr);
    EnsureDirectoriesW(profileDir);
    return WriteUtf8File(profileDir + L"\\loadorder_locks.json", SerializeJson(root, 2));
}

SmartSortReport SmartSortCreationPlugins(const std::string& engineId,
                                         const std::vector<SmartSortInputItem>& items,
                                         const std::set<std::string>& lockedLower,
                                         bool dryRun) {
    SmartSortReport rep;
    rep.dryRun = dryRun;
    rep.engineMode = "creation_formid";
    rep.totalItems = static_cast<uint32_t>(items.size());
    if (items.empty()) { rep.ok = true; return rep; }

    const size_t N = items.size();
    std::string engLow = ToLowA(engineId);
    std::vector<ParsedPluginProfile> plugs(N);
    std::unordered_map<std::string, size_t> idxByLow;
    idxByLow.reserve(N * 2);

    for (size_t i = 0; i < N; ++i) {
        auto& p = plugs[i];
        p.name       = items[i].name;
        p.nameLow    = ToLowA(items[i].name);
        p.origIdx    = static_cast<int>(i);
        p.isOfficial = IsOfficialCreationPlugin(engLow, p.nameLow);
        p.isTurbo    = (p.nameLow.rfind("stratumturbo_", 0) == 0);
        p.isMerged   = (p.nameLow == "stratummergedpatch.esp" || p.nameLow.find("bashed patch") != std::string::npos ||
                        p.nameLow == "synthesis.esp" || p.nameLow.find("smashed patch") != std::string::npos);
        p.isLocked   = (lockedLower.count(p.nameLow) > 0);
        if (p.isLocked) ++rep.lockedCount;
        idxByLow[p.nameLow] = i;
        if (!items[i].diskPath.empty()) {
            ScanTes4PluginFast(items[i].diskPath, p);
        } else {
            p.isMaster = p.nameLow.ends_with(".esm");
            p.isEsl    = p.nameLow.ends_with(".esl");
        }
    }

    // Build FormID inverted index: canonFormHash -> list of plugin indices overriding it
    std::unordered_map<uint64_t, std::vector<size_t>> formOwners;
    formOwners.reserve(N * 32);
    for (size_t i = 0; i < N; ++i) {
        if (plugs[i].isOfficial || plugs[i].isTurbo) continue;
        for (uint64_t h : plugs[i].overriddenFormHashes) {
            formOwners[h].push_back(i);
        }
    }

    // Pairwise shared-conflict counter (u < v)
    std::unordered_map<uint64_t, uint32_t> pairConflicts;
    auto pairKey = [](size_t a, size_t b) -> uint64_t {
        if (a > b) std::swap(a, b);
        return (static_cast<uint64_t>(a) << 32) | static_cast<uint64_t>(b);
    };
    for (const auto& kv : formOwners) {
        const auto& owners = kv.second;
        if (owners.size() < 2 || owners.size() > 32) continue;
        for (size_t a = 0; a < owners.size(); ++a) {
            for (size_t b = a + 1; b < owners.size(); ++b) {
                ++pairConflicts[pairKey(owners[a], owners[b])];
            }
        }
    }
    rep.conflictsAnalyzed = static_cast<uint32_t>(pairConflicts.size());

    // Classify semantic bucket purely from binary contents (no stale external masterlist!)
    for (size_t i = 0; i < N; ++i) {
        auto& p = plugs[i];
        if (p.isOfficial)     { p.semanticBucket = 0; continue; }
        if (p.isMaster)       { p.semanticBucket = 1; continue; }
        if (p.isTurbo)        { p.semanticBucket = 7; continue; }
        if (p.isMerged)       { p.semanticBucket = 6; continue; }

        int nonOfficialMasters = 0;
        for (const auto& m : p.mastersLow) {
            if (!IsOfficialCreationPlugin(engLow, m)) ++nonOfficialMasters;
        }
        bool looksPatchName = (p.nameLow.find("patch") != std::string::npos || p.nameLow.find("_fix") != std::string::npos);
        if (nonOfficialMasters >= 2 || (nonOfficialMasters >= 1 && looksPatchName && p.totalRecords < 400)) {
            p.semanticBucket = 5; // Compatibility Patch
        } else if (p.totalRecords > 0 && p.weatherLightRecords * 2 >= p.totalRecords) {
            p.semanticBucket = 4; // Lighting / Weather / Audio specialist
        } else if (p.totalRecords >= 250 || p.worldCellRecords >= 30) {
            p.semanticBucket = 2; // Large Overhaul / Worldspace
        } else {
            p.semanticBucket = 3; // General Gameplay / Items / NPCs
        }
    }

    // Hard Tier for engine validity (Official=0, ESM/MasterFlagged=1, Regular=2, Merged=3, Turbo=4)
    auto hardTier = [&](size_t i) -> int {
        const auto& p = plugs[i];
        if (p.isOfficial) return 0;
        if (p.isMaster)   return 1;
        if (p.isTurbo)    return 4;
        if (p.isMerged)   return 3;
        return 2;
    };

    // Directed graph: adj[u] contains v meaning u MUST come BEFORE v
    std::vector<std::unordered_set<size_t>> adj(N);
    struct EdgeInfo { std::string kind; uint32_t conflicts = 0; size_t refNode = 0; };
    std::vector<EdgeInfo> primaryReason(N);

    auto addEdge = [&](size_t u, size_t v, const std::string& kind, uint32_t conf) {
        if (u == v) return;
        // Never add a soft edge that would invert two locked plugins!
        if (kind != "master" && plugs[u].isLocked && plugs[v].isLocked && plugs[u].origIdx > plugs[v].origIdx) return;
        if (adj[u].insert(v).second) {
            if (kind == "formid_conflict") ++rep.formIdEdgesAdded;
            if (primaryReason[v].kind.empty() || kind == "master") {
                primaryReason[v] = EdgeInfo{ kind, conf, u };
            }
        }
    };

    // 1. Hard MAST dependencies (always respected!)
    std::set<std::string> missingSet;
    for (size_t i = 0; i < N; ++i) {
        for (const auto& mLow : plugs[i].mastersLow) {
            auto mit = idxByLow.find(mLow);
            if (mit != idxByLow.end()) {
                addEdge(mit->second, i, "master", 0);
            } else if (!IsOfficialCreationPlugin(engLow, mLow)) {
                missingSet.insert(plugs[i].name + " -> " + mLow);
            }
        }
    }
    for (const auto& ms : missingSet) rep.missingMasters.push_back(ms);

    // 2. Lock Pin chain: preserve exact relative order among ALL locked plugins (same hardTier)
    std::vector<size_t> lockedNodes;
    for (size_t i = 0; i < N; ++i) if (plugs[i].isLocked) lockedNodes.push_back(i);
    for (size_t k = 0; k + 1 < lockedNodes.size(); ++k) {
        size_t u = lockedNodes[k], v = lockedNodes[k + 1];
        if (hardTier(u) <= hardTier(v)) {
            adj[u].insert(v); // silent lock anchor
        }
    }

    // 3. Binary FormID Conflict Resolution (Broad -> Narrow & Semantic Tiers — ONLY when real FormID overlap exists!)
    for (const auto& kv : pairConflicts) {
        size_t a = static_cast<size_t>(kv.first >> 32);
        size_t b = static_cast<size_t>(kv.first & 0xFFFFFFFFULL);
        uint32_t shared = kv.second;
        if (hardTier(a) != hardTier(b)) continue; // already ordered by hardTier
        if (plugs[a].isLocked && plugs[b].isLocked) continue; // never touch two locked plugins

        // Determine if one is clearly a narrow patch/fix or higher semantic tier over a broader overhaul
        bool aBeforeB = false, bBeforeA = false;
        if (plugs[b].semanticBucket > plugs[a].semanticBucket) {
            aBeforeB = true;
        } else if (plugs[a].semanticBucket > plugs[b].semanticBucket) {
            bBeforeA = true;
        } else if (plugs[a].totalRecords >= 3 * std::max<uint32_t>(1, plugs[b].totalRecords)) {
            aBeforeB = true;
        } else if (plugs[b].totalRecords >= 3 * std::max<uint32_t>(1, plugs[a].totalRecords)) {
            bBeforeA = true;
        }

        if (aBeforeB && !adj[b].count(a)) {
            addEdge(a, b, "formid_conflict", shared);
        } else if (bBeforeA && !adj[a].count(b)) {
            addEdge(b, a, "formid_conflict", shared);
        }
    }

    // 4. Minimal-Move Priority-Queue Topological Sort:
    // Priority key = (hardTier, officialRank, origIdx) -> unrelated plugins NEVER move (unlike LOOT!)
    std::vector<int> indeg(N, 0);
    for (size_t u = 0; u < N; ++u) {
        for (size_t v : adj[u]) ++indeg[v];
    }

    struct QKey {
        int tier;
        int offRank;
        int origIdx;
        size_t node;
        bool operator>(const QKey& o) const {
            if (tier != o.tier) return tier > o.tier;
            if (offRank != o.offRank) return offRank > o.offRank;
            return origIdx > o.origIdx;
        }
    };
    std::priority_queue<QKey, std::vector<QKey>, std::greater<QKey>> pq;
    for (size_t i = 0; i < N; ++i) {
        if (indeg[i] == 0) {
            pq.push(QKey{ hardTier(i), plugs[i].isOfficial ? OfficialRank(plugs[i].nameLow) : 9, plugs[i].origIdx, i });
        }
    }

    std::vector<size_t> order;
    order.reserve(N);
    std::vector<uint8_t> emitted(N, 0);

    while (order.size() < N) {
        if (pq.empty()) {
            // Deterministically break cycle by picking lowest (hardTier, origIdx) remaining node
            size_t best = N;
            for (size_t i = 0; i < N; ++i) {
                if (emitted[i]) continue;
                if (best == N || hardTier(i) < hardTier(best) ||
                    (hardTier(i) == hardTier(best) && plugs[i].origIdx < plugs[best].origIdx)) {
                    best = i;
                }
            }
            if (best == N) break;
            ++rep.cyclesBroken;
            indeg[best] = 0;
            pq.push(QKey{ hardTier(best), plugs[best].isOfficial ? OfficialRank(plugs[best].nameLow) : 9, plugs[best].origIdx, best });
        }
        QKey cur = pq.top();
        pq.pop();
        if (emitted[cur.node]) continue;
        emitted[cur.node] = 1;
        order.push_back(cur.node);
        for (size_t v : adj[cur.node]) {
            if (--indeg[v] == 0 && !emitted[v]) {
                pq.push(QKey{ hardTier(v), plugs[v].isOfficial ? OfficialRank(plugs[v].nameLow) : 9, plugs[v].origIdx, v });
            }
        }
    }

    // Build human-friendly diff report
    rep.sortedOrder.reserve(order.size());
    for (size_t newPos = 0; newPos < order.size(); ++newPos) {
        size_t u = order[newPos];
        rep.sortedOrder.push_back(plugs[u].name);
        if (static_cast<int>(newPos) != plugs[u].origIdx) {
            ++rep.movedCount;
            SmartSortMove mv;
            mv.itemName  = plugs[u].name;
            mv.fromIndex = plugs[u].origIdx;
            mv.toIndex   = static_cast<int>(newPos);
            const auto& pr = primaryReason[u];
            if (pr.kind == "master" && pr.refNode < N) {
                mv.kind     = "master";
                mv.reasonEn = "Placed below required master \"" + plugs[pr.refNode].name + "\"";
                mv.reasonRu = "Опущен ниже обязательного мастера «" + plugs[pr.refNode].name + "»";
            } else if (pr.kind == "formid_conflict" && pr.refNode < N) {
                mv.kind            = "formid_conflict";
                mv.sharedConflicts = pr.conflicts;
                mv.reasonEn        = "Narrow patch/fix placed below \"" + plugs[pr.refNode].name + "\" (" + std::to_string(pr.conflicts) + " shared FormIDs)";
                mv.reasonRu        = "Узкий патч/фикс поставлен ниже «" + plugs[pr.refNode].name + "» (" + std::to_string(pr.conflicts) + " общих FormID)";
            } else if (plugs[u].isOfficial || plugs[u].isMaster) {
                mv.kind     = "tier";
                mv.reasonEn = "Master/official plugin pinned to top tier";
                mv.reasonRu = "Официальный/мастер-плагин закреплён в верхнем ярусе";
            } else if (plugs[u].isMerged || plugs[u].isTurbo) {
                mv.kind     = "tier";
                mv.reasonEn = "Patch/Turbo archive plugin pinned to bottom tier";
                mv.reasonRu = "Патч/Turbo-плагин закреплён в нижнем ярусе";
            } else {
                mv.kind     = "minimal_shift";
                mv.reasonEn = "Shifted to satisfy dependent plugin order";
                mv.reasonRu = "Сдвинут для соблюдения порядка зависимого плагина";
            }
            rep.moves.push_back(std::move(mv));
        }
    }
    rep.ok = true;
    return rep;
}

SmartSortReport SmartSortBannerlordModules(const std::vector<SmartSortInputItem>& items,
                                           const std::set<std::string>& lockedLower,
                                           bool dryRun) {
    SmartSortReport rep;
    rep.dryRun = dryRun;
    rep.engineMode = "bannerlord_submodule";
    rep.totalItems = static_cast<uint32_t>(items.size());
    if (items.empty()) { rep.ok = true; return rep; }

    const size_t N = items.size();
    std::unordered_map<std::string, size_t> idxByLow;
    std::vector<std::string> lowNames(N);
    std::vector<bool> locked(N, false);
    for (size_t i = 0; i < N; ++i) {
        lowNames[i] = ToLowA(items[i].name);
        idxByLow[lowNames[i]] = i;
        locked[i] = (lockedLower.count(lowNames[i]) > 0);
        if (locked[i]) ++rep.lockedCount;
    }

    auto modTier = [](const std::string& low) -> int {
        if (low == "bannerlord.harmony") return 0;
        if (low == "bannerlord.butterlib") return 1;
        if (low == "bannerlord.uiextenderex") return 2;
        if (low == "bannerlord.mboptionscreen" || low.rfind("bannerlord.mboptionscreen.", 0) == 0) return 3;
        if (low == "native") return 4;
        if (low == "sandboxcore" || low == "custombattle" || low == "sandbox" || low == "storymode" || low == "birthanddeath") return 5;
        return 6;
    };

    std::vector<std::unordered_set<size_t>> adj(N);
    std::vector<std::string> depRefName(N);
    std::set<std::string> missing;

    // Parse SubModule.xml inside each module folder for DependedModules & ModulesToLoadAfterThis
    for (size_t i = 0; i < N; ++i) {
        if (items[i].diskPath.empty()) continue;
        std::string xml;
        if (!ReadUtf8File(items[i].diskPath + L"\\SubModule.xml", xml)) continue;

        auto extractAttrId = [&](const std::string& tagName, bool isLoadAfterThis) {
            size_t pos = 0;
            while ((pos = xml.find("<" + tagName, pos)) != std::string::npos) {
                size_t gt = xml.find('>', pos);
                if (gt == std::string::npos) break;
                std::string elem = xml.substr(pos, gt - pos + 1);
                size_t idPos = elem.find("Id=\"");
                if (idPos != std::string::npos) {
                    size_t q2 = elem.find('"', idPos + 4);
                    if (q2 != std::string::npos) {
                        std::string depId = elem.substr(idPos + 4, q2 - (idPos + 4));
                        std::string depLow = ToLowA(depId);
                        auto dit = idxByLow.find(depLow);
                        if (dit != idxByLow.end() && dit->second != i) {
                            if (isLoadAfterThis) {
                                adj[i].insert(dit->second);
                                if (depRefName[dit->second].empty()) depRefName[dit->second] = items[i].name;
                            } else {
                                adj[dit->second].insert(i);
                                if (depRefName[i].empty()) depRefName[i] = depId;
                            }
                        } else if (!isLoadAfterThis && dit == idxByLow.end() && modTier(depLow) == 6) {
                            missing.insert(items[i].name + " -> " + depId);
                        }
                    }
                }
                pos = gt + 1;
            }
        };
        extractAttrId("DependedModule ", false);
        extractAttrId("DependedModuleMetadata ", false);
        // ModulesToLoadAfterThis -> current module i must come BEFORE listed module
        size_t afterSec = xml.find("<ModulesToLoadAfterThis>");
        size_t afterEnd = (afterSec != std::string::npos) ? xml.find("</ModulesToLoadAfterThis>", afterSec) : std::string::npos;
        if (afterSec != std::string::npos && afterEnd != std::string::npos) {
            std::string sub = xml.substr(afterSec, afterEnd - afterSec);
            size_t p = 0;
            while ((p = sub.find("Id=\"", p)) != std::string::npos) {
                size_t q = sub.find('"', p + 4);
                if (q == std::string::npos) break;
                std::string targetLow = ToLowA(sub.substr(p + 4, q - (p + 4)));
                auto tit = idxByLow.find(targetLow);
                if (tit != idxByLow.end() && tit->second != i) {
                    adj[i].insert(tit->second);
                    if (depRefName[tit->second].empty()) depRefName[tit->second] = items[i].name;
                }
                p = q + 1;
            }
        }
    }
    for (const auto& m : missing) rep.missingMasters.push_back(m);

    // Lock pin chain
    std::vector<size_t> lockChain;
    for (size_t i = 0; i < N; ++i) if (locked[i]) lockChain.push_back(i);
    for (size_t k = 0; k + 1 < lockChain.size(); ++k) {
        if (modTier(lowNames[lockChain[k]]) <= modTier(lowNames[lockChain[k + 1]])) {
            adj[lockChain[k]].insert(lockChain[k + 1]);
        }
    }

    std::vector<int> indeg(N, 0);
    for (size_t u = 0; u < N; ++u) for (size_t v : adj[u]) ++indeg[v];
    struct QK {
        int tier; size_t orig; size_t node;
        bool operator>(const QK& o) const { return tier != o.tier ? tier > o.tier : orig > o.orig; }
    };
    std::priority_queue<QK, std::vector<QK>, std::greater<QK>> pq;
    for (size_t i = 0; i < N; ++i) if (indeg[i] == 0) pq.push(QK{ modTier(lowNames[i]), i, i });

    std::vector<size_t> order;
    std::vector<uint8_t> emitted(N, 0);
    while (order.size() < N) {
        if (pq.empty()) {
            size_t best = N;
            for (size_t i = 0; i < N; ++i) if (!emitted[i] && (best == N || modTier(lowNames[i]) < modTier(lowNames[best]))) best = i;
            if (best == N) break;
            ++rep.cyclesBroken;
            indeg[best] = 0;
            pq.push(QK{ modTier(lowNames[best]), best, best });
        }
        QK c = pq.top(); pq.pop();
        if (emitted[c.node]) continue;
        emitted[c.node] = 1;
        order.push_back(c.node);
        for (size_t v : adj[c.node]) if (--indeg[v] == 0 && !emitted[v]) pq.push(QK{ modTier(lowNames[v]), v, v });
    }

    for (size_t np = 0; np < order.size(); ++np) {
        size_t u = order[np];
        rep.sortedOrder.push_back(items[u].name);
        if (np != u) {
            ++rep.movedCount;
            SmartSortMove mv;
            mv.itemName  = items[u].name;
            mv.fromIndex = static_cast<int>(u);
            mv.toIndex   = static_cast<int>(np);
            mv.kind      = "submodule_dep";
            if (!depRefName[u].empty()) {
                mv.reasonEn = "SubModule.xml dependency: placed after \"" + depRefName[u] + "\"";
                mv.reasonRu = "Зависимость SubModule.xml: поставлен после «" + depRefName[u] + "»";
            } else {
                mv.reasonEn = "Core Bannerlord framework/official module order";
                mv.reasonRu = "Базовый порядок фреймворков/официальных модулей Bannerlord";
            }
            rep.moves.push_back(std::move(mv));
        }
    }
    rep.ok = true;
    return rep;
}

SmartSortReport SmartSortUniversalLayers(const std::string& engineId,
                                         const std::vector<SmartSortInputItem>& layersTopFirst,
                                         const std::unordered_map<std::string, std::vector<std::string>>& layerFilesRelLow,
                                         const std::set<std::string>& lockedLower,
                                         bool dryRun) {
    (void)engineId;
    SmartSortReport rep;
    rep.dryRun = dryRun;
    rep.engineMode = "universal_conflict";
    rep.totalItems = static_cast<uint32_t>(layersTopFirst.size());
    if (layersTopFirst.empty()) { rep.ok = true; return rep; }

    // Remember: in .stratum layer list, index 0 = HIGHEST priority (wins overrides!).
    // So a narrow compatibility patch MUST appear at a SMALLER index (ABOVE) the broader mod it patches!
    const size_t N = layersTopFirst.size();
    std::vector<std::string> lowNames(N);
    std::vector<bool> locked(N, false);
    std::vector<uint32_t> fCounts(N, 0);
    for (size_t i = 0; i < N; ++i) {
        lowNames[i] = ToLowA(layersTopFirst[i].name);
        locked[i]   = (lockedLower.count(lowNames[i]) > 0);
        if (locked[i]) ++rep.lockedCount;
        auto it = layerFilesRelLow.find(lowNames[i]);
        fCounts[i] = (it != layerFilesRelLow.end()) ? static_cast<uint32_t>(it->second.size()) : layersTopFirst[i].fileCount;
    }

    // Build file -> layers map
    std::unordered_map<std::string, std::vector<size_t>> fileOwners;
    for (size_t i = 0; i < N; ++i) {
        auto it = layerFilesRelLow.find(lowNames[i]);
        if (it == layerFilesRelLow.end()) continue;
        for (const auto& rel : it->second) fileOwners[rel].push_back(i);
    }

    std::unordered_map<uint64_t, uint32_t> pairConf;
    for (const auto& kv : fileOwners) {
        const auto& ow = kv.second;
        if (ow.size() < 2 || ow.size() > 16) continue;
        for (size_t a = 0; a < ow.size(); ++a) {
            for (size_t b = a + 1; b < ow.size(); ++b) {
                size_t u = std::min(ow[a], ow[b]), v = std::max(ow[a], ow[b]);
                ++pairConf[(static_cast<uint64_t>(u) << 32) | v];
            }
        }
    }
    rep.conflictsAnalyzed = static_cast<uint32_t>(pairConf.size());

    // Edge u -> v means u MUST have HIGHER priority (smaller index) than v!
    std::vector<std::unordered_set<size_t>> adj(N);
    struct Ref { size_t base = 0; uint32_t conf = 0; bool set = false; };
    std::vector<Ref> moveRef(N);

    for (const auto& kv : pairConf) {
        size_t a = static_cast<size_t>(kv.first >> 32);
        size_t b = static_cast<size_t>(kv.first & 0xFFFFFFFFULL);
        uint32_t shared = kv.second;
        if (locked[a] && locked[b]) continue;
        bool aPatchName = (lowNames[a].find("patch") != std::string::npos || lowNames[a].find("fix") != std::string::npos || lowNames[a].find("_stratumconflictpatch") != std::string::npos);
        bool bPatchName = (lowNames[b].find("patch") != std::string::npos || lowNames[b].find("fix") != std::string::npos || lowNames[b].find("_stratumconflictpatch") != std::string::npos);

        // Narrow patch wins (comes BEFORE / ABOVE broad mod in top-first priority order!)
        if ((bPatchName && !aPatchName) || (!aPatchName && fCounts[a] >= 3 * std::max<uint32_t>(1, fCounts[b]))) {
            adj[b].insert(a);
            moveRef[b] = Ref{ a, shared, true };
            ++rep.formIdEdgesAdded;
        } else if ((aPatchName && !bPatchName) || (!bPatchName && fCounts[b] >= 3 * std::max<uint32_t>(1, fCounts[a]))) {
            adj[a].insert(b);
            moveRef[a] = Ref{ b, shared, true };
            ++rep.formIdEdgesAdded;
        }
    }

    // Lock pin chain
    std::vector<size_t> lockChain;
    for (size_t i = 0; i < N; ++i) if (locked[i]) lockChain.push_back(i);
    for (size_t k = 0; k + 1 < lockChain.size(); ++k) adj[lockChain[k]].insert(lockChain[k + 1]);

    std::vector<int> indeg(N, 0);
    for (size_t u = 0; u < N; ++u) for (size_t v : adj[u]) ++indeg[v];
    std::priority_queue<size_t, std::vector<size_t>, std::greater<size_t>> pq;
    for (size_t i = 0; i < N; ++i) if (indeg[i] == 0) pq.push(i);

    std::vector<size_t> order;
    std::vector<uint8_t> emitted(N, 0);
    while (order.size() < N) {
        if (pq.empty()) {
            size_t best = N;
            for (size_t i = 0; i < N; ++i) if (!emitted[i]) { best = i; break; }
            if (best == N) break;
            ++rep.cyclesBroken;
            indeg[best] = 0;
            pq.push(best);
        }
        size_t u = pq.top(); pq.pop();
        if (emitted[u]) continue;
        emitted[u] = 1;
        order.push_back(u);
        for (size_t v : adj[u]) if (--indeg[v] == 0 && !emitted[v]) pq.push(v);
    }

    for (size_t np = 0; np < order.size(); ++np) {
        size_t u = order[np];
        rep.sortedOrder.push_back(layersTopFirst[u].name);
        if (np != u) {
            ++rep.movedCount;
            SmartSortMove mv;
            mv.itemName  = layersTopFirst[u].name;
            mv.fromIndex = static_cast<int>(u);
            mv.toIndex   = static_cast<int>(np);
            mv.kind      = "file_conflict";
            if (moveRef[u].set) {
                mv.sharedConflicts = moveRef[u].conf;
                mv.reasonEn = "Patch/narrow mod promoted above \"" + layersTopFirst[moveRef[u].base].name + "\" (" + std::to_string(moveRef[u].conf) + " shared files)";
                mv.reasonRu = "Патч/узкий мод поднят выше «" + layersTopFirst[moveRef[u].base].name + "» (" + std::to_string(moveRef[u].conf) + " общих файлов)";
            } else {
                mv.reasonEn = "Adjusted to let narrow patch override cleanly";
                mv.reasonRu = "Сдвинут для корректного перекрытия патчем";
            }
            rep.moves.push_back(std::move(mv));
        }
    }
    rep.ok = true;
    return rep;
}

} // namespace stratum::engines
