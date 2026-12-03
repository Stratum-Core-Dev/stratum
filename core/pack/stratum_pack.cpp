#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "pack_crypto.h"
#include "pack_json.h"
#include "tes4_masters.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace stratum::pack;

namespace {

std::string NowUtcIso8601() {
    SYSTEMTIME st{};
    GetSystemTime(&st);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%04u-%02u-%02uT%02u:%02u:%02uZ",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
}

std::string SanitizeId(const std::string& name) {
    std::string out;
    for (unsigned char c : name) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_') out.push_back(static_cast<char>(c));
        else if (c >= 'A' && c <= 'Z') out.push_back(static_cast<char>(c - 'A' + 'a'));
        else if (c == ' ' || c == '.') out.push_back('-');
    }
    return out.empty() ? "stratum-pack" : out;
}

std::string CodecToString(BlobCodec c) {
    switch (c) {
        case BlobCodec::Raw:        return "raw";
        case BlobCodec::XpressHuff: return "xpress_huff";
        case BlobCodec::Lzms:       return "lzms";
    }
    return "raw";
}

BlobCodec StringToCodec(const std::string& s) {
    if (s == "xpress_huff") return BlobCodec::XpressHuff;
    if (s == "lzms")        return BlobCodec::Lzms;
    return BlobCodec::Raw;
}

std::string RelToForwardUtf8(const std::wstring& relW) {
    std::string u = WideToUtf8(relW);
    for (char& c : u) if (c == '\\') c = '/';
    return u;
}

std::wstring ForwardUtf8ToBackW(const std::string& relU) {
    std::wstring w = Utf8ToWide(relU);
    for (wchar_t& c : w) if (c == L'/') c = L'\\';
    return w;
}

void WalkFilesRecursive(const std::wstring& baseDir, const std::wstring& relPrefix,
                        std::vector<std::wstring>& outRelPaths) {
    std::wstring pattern = ToLongPathW(baseDir + (relPrefix.empty() ? L"\\*" : (L"\\" + relPrefix + L"\\*")));
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return;

    do {
        if (fd.cFileName[0] == L'.' &&
            (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) {
            continue;
        }
        std::wstring childRel = relPrefix.empty() ? std::wstring(fd.cFileName) : (relPrefix + L"\\" + fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            WalkFilesRecursive(baseDir, childRel, outRelPaths);
        } else {
            outRelPaths.push_back(std::move(childRel));
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

std::vector<std::wstring> ParseActiveModsFromProfile(const std::wstring& profileDir, const std::wstring& modsDir) {
    std::vector<std::wstring> mods;
    std::string raw;
    if (!profileDir.empty() && ReadUtf8File(profileDir + L"\\modlist.txt", raw)) {
        std::istringstream iss(raw);
        std::string line;
        while (std::getline(iss, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
            if (!line.empty() && line[0] == '+') {
                std::wstring name = Utf8ToWide(line.substr(1));
                DWORD attr = GetFileAttributesW((modsDir + L"\\" + name).c_str());
                if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                    mods.push_back(std::move(name));
                }
            }
        }
        if (!mods.empty()) return mods;
    }

    // Fallback: enumerate all subdirectories of modsDir sorted alphabetically
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW((modsDir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.cFileName[0] == L'.' &&
                (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) mods.emplace_back(fd.cFileName);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::sort(mods.begin(), mods.end());
    return mods;
}

template <typename Fn>
void ParallelFor(size_t count, unsigned threads, Fn&& fn) {
    if (count == 0) return;
    unsigned nWorkers = std::max(1u, std::min<unsigned>(threads, static_cast<unsigned>(count)));
    if (nWorkers == 1) {
        for (size_t i = 0; i < count; ++i) fn(i);
        return;
    }
    std::atomic<size_t> nextIdx{0};
    std::vector<std::thread> pool;
    pool.reserve(nWorkers);
    for (unsigned t = 0; t < nWorkers; ++t) {
        pool.emplace_back([&]() {
            while (true) {
                size_t i = nextIdx.fetch_add(1, std::memory_order_relaxed);
                if (i >= count) break;
                fn(i);
            }
        });
    }
    for (auto& th : pool) th.join();
}

struct ObjectRecord {
    std::string sha256;
    uint64_t rawSize = 0;
    uint64_t storedSize = 0;
    BlobCodec codec = BlobCodec::Raw;
    std::string relBlobPath;
};

struct FileEntry {
    std::string relPath; // forward-slash UTF-8
    uint64_t size = 0;
    std::string sha256;
};

struct ModManifestEntry {
    std::string name;
    bool enabled = true;
    std::vector<FileEntry> files;
};

struct PackManifest {
    std::string format = "stratum-pack/1";
    std::string packId;
    std::string packName;
    std::string version;
    std::string createdUtc;
    std::string gameName = "Fallout 4";
    std::vector<FileEntry> gameRequiredFiles;
    std::vector<ModManifestEntry> mods; // highest priority first
    std::vector<FileEntry> profileDocs;
    std::vector<FileEntry> profileAppData;
    std::map<std::string, ObjectRecord> objects; // keyed by sha256
    uint64_t totalFiles = 0;
    uint64_t rawTotalBytes = 0;
    uint64_t uniqueRawBytes = 0;
    uint64_t storedTotalBytes = 0;
};

JsonValue FileEntryToJson(const FileEntry& f) {
    JsonValue::Object o;
    o["path"] = f.relPath;
    o["size"] = f.size;
    o["sha256"] = f.sha256;
    return o;
}

FileEntry FileEntryFromJson(const JsonValue& v) {
    FileEntry f;
    if (auto* p = v.get("path"))   f.relPath = p->asString();
    if (auto* s = v.get("size"))   f.size    = s->asUint64();
    if (auto* h = v.get("sha256")) f.sha256  = h->asString();
    return f;
}

JsonValue ManifestToJson(const PackManifest& m) {
    JsonValue::Object root;
    root["format"]     = m.format;
    root["packId"]     = m.packId;
    root["packName"]   = m.packName;
    root["version"]    = m.version;
    root["createdUtc"] = m.createdUtc;

    JsonValue::Object game;
    game["name"] = m.gameName;
    JsonValue::Array req;
    for (const auto& f : m.gameRequiredFiles) req.push_back(FileEntryToJson(f));
    game["requiredFiles"] = std::move(req);
    root["game"] = std::move(game);

    JsonValue::Array modsArr;
    for (const auto& mod : m.mods) {
        JsonValue::Object mo;
        mo["name"] = mod.name;
        mo["enabled"] = mod.enabled;
        JsonValue::Array fa;
        fa.reserve(mod.files.size());
        for (const auto& f : mod.files) fa.push_back(FileEntryToJson(f));
        mo["files"] = std::move(fa);
        modsArr.push_back(std::move(mo));
    }
    root["mods"] = std::move(modsArr);

    JsonValue::Object prof;
    JsonValue::Array docsArr, appArr;
    for (const auto& f : m.profileDocs)    docsArr.push_back(FileEntryToJson(f));
    for (const auto& f : m.profileAppData) appArr.push_back(FileEntryToJson(f));
    prof["documents"] = std::move(docsArr);
    prof["appData"]   = std::move(appArr);
    root["profile"]   = std::move(prof);

    JsonValue::Array objsArr;
    objsArr.reserve(m.objects.size());
    for (const auto& kv : m.objects) {
        const auto& ob = kv.second;
        JsonValue::Object oo;
        oo["sha256"]     = ob.sha256;
        oo["rawSize"]    = ob.rawSize;
        oo["storedSize"] = ob.storedSize;
        oo["codec"]      = CodecToString(ob.codec);
        oo["blob"]       = ob.relBlobPath;
        objsArr.push_back(std::move(oo));
    }
    root["objects"] = std::move(objsArr);

    JsonValue::Object stats;
    stats["modCount"]         = static_cast<uint64_t>(m.mods.size());
    stats["totalFiles"]       = m.totalFiles;
    stats["uniqueBlobs"]      = static_cast<uint64_t>(m.objects.size());
    stats["rawTotalBytes"]    = m.rawTotalBytes;
    stats["uniqueRawBytes"]   = m.uniqueRawBytes;
    stats["dedupSavedBytes"]  = (m.rawTotalBytes >= m.uniqueRawBytes) ? (m.rawTotalBytes - m.uniqueRawBytes) : 0ull;
    stats["storedTotalBytes"] = m.storedTotalBytes;
    root["stats"] = std::move(stats);

    return root;
}

bool LoadManifestFromFile(const std::wstring& path, PackManifest& out) {
    std::string raw;
    if (!ReadUtf8File(path, raw)) return false;
    JsonValue root;
    std::string err;
    if (!ParseJson(raw, root, err) || !root.isObject()) {
        std::cerr << "[StratumPack] JSON parse error: " << err << "\n";
        return false;
    }
    if (auto* v = root.get("format"))     out.format     = v->asString();
    if (auto* v = root.get("packId"))     out.packId     = v->asString();
    if (auto* v = root.get("packName"))   out.packName   = v->asString();
    if (auto* v = root.get("version"))    out.version    = v->asString();
    if (auto* v = root.get("createdUtc")) out.createdUtc = v->asString();

    if (auto* g = root.get("game")) {
        if (auto* gn = g->get("name")) out.gameName = gn->asString();
        if (auto* rf = g->get("requiredFiles")) {
            for (const auto& item : rf->asArray()) out.gameRequiredFiles.push_back(FileEntryFromJson(item));
        }
    }
    if (auto* ms = root.get("mods")) {
        for (const auto& m : ms->asArray()) {
            ModManifestEntry me;
            if (auto* n = m.get("name"))    me.name    = n->asString();
            if (auto* e = m.get("enabled")) me.enabled = e->asBool(true);
            if (auto* fs = m.get("files")) {
                me.files.reserve(fs->asArray().size());
                for (const auto& f : fs->asArray()) me.files.push_back(FileEntryFromJson(f));
            }
            out.mods.push_back(std::move(me));
        }
    }
    if (auto* p = root.get("profile")) {
        if (auto* ds = p->get("documents")) {
            for (const auto& f : ds->asArray()) out.profileDocs.push_back(FileEntryFromJson(f));
        }
        if (auto* as = p->get("appData")) {
            for (const auto& f : as->asArray()) out.profileAppData.push_back(FileEntryFromJson(f));
        }
    }
    if (auto* os = root.get("objects")) {
        for (const auto& o : os->asArray()) {
            ObjectRecord ob;
            if (auto* v = o.get("sha256"))     ob.sha256      = v->asString();
            if (auto* v = o.get("rawSize"))    ob.rawSize     = v->asUint64();
            if (auto* v = o.get("storedSize")) ob.storedSize  = v->asUint64();
            if (auto* v = o.get("codec"))      ob.codec       = StringToCodec(v->asString());
            if (auto* v = o.get("blob"))       ob.relBlobPath = v->asString();
            if (!ob.sha256.empty()) out.objects[ob.sha256] = std::move(ob);
        }
    }
    if (auto* st = root.get("stats")) {
        if (auto* v = st->get("totalFiles"))       out.totalFiles       = v->asUint64();
        if (auto* v = st->get("rawTotalBytes"))    out.rawTotalBytes    = v->asUint64();
        if (auto* v = st->get("uniqueRawBytes"))   out.uniqueRawBytes   = v->asUint64();
        if (auto* v = st->get("storedTotalBytes")) out.storedTotalBytes = v->asUint64();
    }
    return true;
}

struct ForkLayerRecord {
    std::string pathUtf8;
    bool enabled = true;
};

std::string TrimLineA(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

std::vector<ForkLayerRecord> ExtractExistingForkLayers(const std::wstring& profilePath) {
    std::vector<ForkLayerRecord> out;
    std::string raw;
    if (!ReadUtf8File(profilePath, raw)) return out;
    std::istringstream iss(raw);
    std::string line;
    while (std::getline(iss, line)) {
        std::string t = TrimLineA(line);
        if (t.rfind("fork_layer=", 0) == 0) {
            out.push_back(ForkLayerRecord{ TrimLineA(t.substr(11)), true });
        } else if (t.rfind("#disabled_fork_layer=", 0) == 0) {
            out.push_back(ForkLayerRecord{ TrimLineA(t.substr(21)), false });
        }
    }
    return out;
}

bool FindPrimaryStratumFile(const std::wstring& targetDir, std::wstring& outPath) {
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((targetDir + L"\\*.stratum").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            outPath = targetDir + L"\\" + fd.cFileName;
            found = true;
            break;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return found;
}

bool GenerateStratumProfileFile(const PackManifest& manifest,
                                const std::wstring& targetDir,
                                const std::wstring& gameDir,
                                const std::wstring& docsVirtualRoot,
                                const std::wstring& appDataVirtualRoot,
                                std::wstring& outProfilePath,
                                size_t* outPreservedForks = nullptr) {
    EnsureDirectoriesW(targetDir + L"\\overwrite\\Root");
    EnsureDirectoriesW(targetDir + L"\\overwrite\\Data");
    EnsureDirectoriesW(targetDir + L"\\overwrite\\ForkData");
    EnsureDirectoriesW(targetDir + L"\\user_fork");
    EnsureDirectoriesW(targetDir + L"\\profile\\Documents\\Saves");
    EnsureDirectoriesW(targetDir + L"\\profile\\Documents\\F4SE");
    EnsureDirectoriesW(targetDir + L"\\profile\\AppData");

    outProfilePath = targetDir + L"\\" + Utf8ToWide(manifest.packId) + L".stratum";
    auto existingForks = ExtractExistingForkLayers(outProfilePath);
    if (outPreservedForks) *outPreservedForks = existingForks.size();

    std::wstring docsVirt = docsVirtualRoot;
    if (docsVirt.empty()) {
        wchar_t up[MAX_PATH]{};
        if (GetEnvironmentVariableW(L"USERPROFILE", up, MAX_PATH) > 0) {
            docsVirt = std::wstring(up) + L"\\Documents\\My Games\\Fallout4";
        }
    }
    std::wstring appVirt = appDataVirtualRoot;
    if (appVirt.empty()) {
        wchar_t la[MAX_PATH]{};
        if (GetEnvironmentVariableW(L"LOCALAPPDATA", la, MAX_PATH) > 0) {
            appVirt = std::wstring(la) + L"\\Fallout4";
        }
    }

    std::ostringstream oss;
    oss << "# Auto-generated by StratumPack (" << manifest.packName << " v" << manifest.version << ")\n";
    oss << "# Anti-Rule-11 Protected: User Fork Strata are preserved across every delta update\n";
    oss << "[root]\n";
    oss << "virtual=" << WideToUtf8(gameDir) << "\n";
    oss << "overwrite=" << WideToUtf8(targetDir + L"\\overwrite\\Root") << "\n";
    oss << "isolate=0\n\n";

    oss << "[root]\n";
    oss << "virtual=" << WideToUtf8(gameDir + L"\\Data") << "\n";
    oss << "overwrite=" << WideToUtf8(targetDir + L"\\overwrite\\Data") << "\n";
    oss << "fork_overwrite=" << WideToUtf8(targetDir + L"\\overwrite\\ForkData") << "\n";
    oss << "isolate=0\n";
    if (!existingForks.empty()) {
        oss << "# --- USER FORK STRATA (Anti-Rule-11 Protected) ---\n";
        for (const auto& fk : existingForks) {
            oss << (fk.enabled ? "fork_layer=" : "#disabled_fork_layer=") << fk.pathUtf8 << "\n";
        }
    }
    oss << "# --- BASE PACK STRATA (Managed by StratumPack) ---\n";
    for (const auto& mod : manifest.mods) {
        if (!mod.enabled) continue;
        oss << "layer=" << WideToUtf8(targetDir + L"\\mods\\") << mod.name << "\n";
    }
    oss << "\n";

    if (!docsVirt.empty()) {
        oss << "[root]\n";
        oss << "virtual=" << WideToUtf8(docsVirt) << "\n";
        oss << "overwrite=" << WideToUtf8(targetDir + L"\\profile\\Documents") << "\n";
        oss << "isolate=1\n\n";
    }
    if (!appVirt.empty()) {
        oss << "[root]\n";
        oss << "virtual=" << WideToUtf8(appVirt) << "\n";
        oss << "overwrite=" << WideToUtf8(targetDir + L"\\profile\\AppData") << "\n";
        oss << "isolate=1\n";
    }

    return WriteUtf8File(outProfilePath, oss.str());
}

bool VerifyGameFiles(const PackManifest& manifest, const std::wstring& gameDir) {
    bool allOk = true;
    for (const auto& req : manifest.gameRequiredFiles) {
        std::wstring full = gameDir + L"\\" + ForwardUtf8ToBackW(req.relPath);
        std::string actualSha;
        uint64_t actualSz = 0;
        if (!Sha256File(full, actualSha, actualSz)) {
            std::cerr << "[GAME CHECK FAIL] Missing: " << req.relPath << "\n";
            allOk = false;
        } else if (actualSz != req.size || actualSha != req.sha256) {
            std::cerr << "[GAME CHECK FAIL] Hash mismatch on " << req.relPath
                      << " (expected " << req.sha256.substr(0, 12) << "..., got " << actualSha.substr(0, 12) << "...)\n";
            allOk = false;
        }
    }
    return allOk;
}

// ==================== SUBCOMMAND 1: COMPILE ====================

int CmdCompile(const std::map<std::string, std::wstring>& opts, const std::set<std::string>& flags) {
    auto getReq = [&](const char* k) -> std::wstring {
        auto it = opts.find(k);
        return it == opts.end() ? L"" : it->second;
    };
    std::wstring packNameW = getReq("--name");
    std::wstring versionW  = getReq("--version");
    std::wstring gameDir   = getReq("--game");
    std::wstring modsDir   = getReq("--mods");
    std::wstring profDir   = getReq("--profile");
    std::wstring outRepo   = getReq("--out");

    if (packNameW.empty() || versionW.empty() || modsDir.empty() || outRepo.empty()) {
        std::cerr << "Usage: StratumPack.exe compile --name <Name> --version <Ver> --mods <ModsDir> --out <RepoDir> "
                  << "[--game <GameDir>] [--profile <ProfileDir>] [--manifest-only] [--lzms] [--threads N]\n";
        return 2;
    }

    bool manifestOnly = flags.count("--manifest-only") > 0;
    bool preferLzms   = flags.count("--lzms") > 0;
    unsigned threads  = std::max(1u, std::min(12u, std::thread::hardware_concurrency()));
    if (opts.count("--threads")) {
        unsigned t = static_cast<unsigned>(std::wcstoul(opts.at("--threads").c_str(), nullptr, 10));
        if (t >= 1 && t <= 64) threads = t;
    }

    auto t0 = std::chrono::steady_clock::now();

    PackManifest manifest;
    manifest.packName   = WideToUtf8(packNameW);
    manifest.packId     = SanitizeId(manifest.packName);
    manifest.version    = WideToUtf8(versionW);
    manifest.createdUtc = NowUtcIso8601();

    // 1. Hash key game executables (if --game provided)
    if (!gameDir.empty()) {
        for (const wchar_t* gFile : { L"Fallout4.exe", L"f4se_loader.exe" }) {
            std::wstring full = gameDir + L"\\" + gFile;
            if (GetFileAttributesW(full.c_str()) != INVALID_FILE_ATTRIBUTES) {
                std::string sha;
                uint64_t sz = 0;
                if (Sha256File(full, sha, sz)) {
                    manifest.gameRequiredFiles.push_back(FileEntry{ WideToUtf8(gFile), sz, sha });
                }
            }
        }
    }

    // 2. Discover active mods & all files
    std::vector<std::wstring> activeMods = ParseActiveModsFromProfile(profDir, modsDir);
    struct ScanJob {
        enum Kind { ModFile, ProfDoc, ProfApp } kind;
        size_t modIdx = 0;
        std::wstring srcFull;
        std::wstring relW;
        std::string sha256;
        uint64_t size = 0;
        bool ok = false;
    };

    std::vector<ScanJob> jobs;
    manifest.mods.resize(activeMods.size());
    for (size_t i = 0; i < activeMods.size(); ++i) {
        manifest.mods[i].name = WideToUtf8(activeMods[i]);
        manifest.mods[i].enabled = true;
        std::wstring modRoot = modsDir + L"\\" + activeMods[i];
        std::vector<std::wstring> rels;
        WalkFilesRecursive(modRoot, L"", rels);
        std::sort(rels.begin(), rels.end());
        for (auto& r : rels) {
            jobs.push_back(ScanJob{ ScanJob::ModFile, i, modRoot + L"\\" + r, std::move(r), {}, 0, false });
        }
    }

    // 3. Discover profile INI & load order files (read-only)
    if (!profDir.empty()) {
        for (const wchar_t* docF : { L"Fallout4.ini", L"Fallout4Prefs.ini", L"Fallout4Custom.ini" }) {
            std::wstring full = profDir + L"\\" + docF;
            if (GetFileAttributesW(full.c_str()) != INVALID_FILE_ATTRIBUTES) {
                jobs.push_back(ScanJob{ ScanJob::ProfDoc, 0, full, docF, {}, 0, false });
            }
        }
        for (const wchar_t* appF : { L"plugins.txt", L"loadorder.txt", L"DLCList.txt" }) {
            std::wstring full = profDir + L"\\" + appF;
            if (GetFileAttributesW(full.c_str()) != INVALID_FILE_ATTRIBUTES) {
                jobs.push_back(ScanJob{ ScanJob::ProfApp, 0, full, appF, {}, 0, false });
            }
        }
    }

    // 4. Multithreaded hardware SHA-256 hashing across all files!
    std::atomic<uint64_t> hashedBytes{0};
    std::atomic<size_t> hashErrors{0};
    std::mutex errMu;
    ParallelFor(jobs.size(), threads, [&](size_t idx) {
        auto& j = jobs[idx];
        if (Sha256File(j.srcFull, j.sha256, j.size)) {
            j.ok = true;
            hashedBytes.fetch_add(j.size, std::memory_order_relaxed);
        } else {
            DWORD e = GetLastError();
            size_t n = hashErrors.fetch_add(1, std::memory_order_relaxed);
            if (n < 5) {
                std::lock_guard<std::mutex> lk(errMu);
                std::cerr << "  [HASH ERR " << e << "] " << WideToUtf8(j.srcFull) << "\n";
            }
        }
    });

    auto tHash = std::chrono::steady_clock::now();
    if (hashErrors.load() > 0) {
        std::cerr << "[StratumPack] ERROR: Failed to hash " << hashErrors.load() << " files!\n";
        return 4;
    }

    // 5. Deduplicate unique blobs & populate manifest structure
    struct UniqueBlobJob {
        std::string sha256;
        uint64_t rawSize = 0;
        std::wstring sampleSrc;
        std::wstring sampleRel;
        ObjectRecord rec;
        bool ok = false;
    };
    std::unordered_map<std::string, size_t> shaToUniqueIdx;
    std::vector<UniqueBlobJob> uniqueJobs;

    for (const auto& j : jobs) {
        FileEntry fe{ RelToForwardUtf8(j.relW), j.size, j.sha256 };
        if (j.kind == ScanJob::ModFile)      manifest.mods[j.modIdx].files.push_back(fe);
        else if (j.kind == ScanJob::ProfDoc) manifest.profileDocs.push_back(fe);
        else                                 manifest.profileAppData.push_back(fe);

        ++manifest.totalFiles;
        manifest.rawTotalBytes += j.size;

        if (shaToUniqueIdx.find(j.sha256) == shaToUniqueIdx.end()) {
            shaToUniqueIdx[j.sha256] = uniqueJobs.size();
            uniqueJobs.push_back(UniqueBlobJob{ j.sha256, j.size, j.srcFull, j.relW, {}, false });
            manifest.uniqueRawBytes += j.size;
        }
    }

    // 6. Store unique blobs into CAS repository in parallel (unless --manifest-only)
    EnsureDirectoriesW(outRepo);
    std::atomic<size_t> storeErrors{0};
    if (!manifestOnly) {
        ParallelFor(uniqueJobs.size(), threads, [&](size_t idx) {
            auto& u = uniqueJobs[idx];
            u.rec.sha256 = u.sha256;
            u.rec.rawSize = u.rawSize;
            if (StoreCasObject(u.sampleSrc, outRepo, u.sha256, u.rawSize, preferLzms, u.sampleRel,
                               u.rec.codec, u.rec.storedSize, u.rec.relBlobPath)) {
                u.ok = true;
            } else {
                storeErrors.fetch_add(1, std::memory_order_relaxed);
            }
        });
        if (storeErrors.load() > 0) {
            std::cerr << "[StratumPack] ERROR: Failed storing " << storeErrors.load() << " CAS blobs!\n";
            return 5;
        }
        for (const auto& u : uniqueJobs) {
            manifest.storedTotalBytes += u.rec.storedSize;
            manifest.objects[u.sha256] = u.rec;
        }
    } else {
        for (const auto& u : uniqueJobs) {
            ObjectRecord ob{ u.sha256, u.rawSize, u.rawSize, BlobCodec::Raw,
                             "objects/" + u.sha256.substr(0, 2) + "/" + u.sha256.substr(2, 2) + "/" + u.sha256 + ".raw" };
            manifest.storedTotalBytes += ob.storedSize;
            manifest.objects[u.sha256] = std::move(ob);
        }
    }

    // 7. Write manifest.spack.json
    std::wstring manifestPath = outRepo + L"\\manifest.spack.json";
    if (!WriteUtf8File(manifestPath, SerializeJson(ManifestToJson(manifest), 2))) {
        std::cerr << "[StratumPack] Failed to write manifest.spack.json\n";
        return 6;
    }

    auto tEnd = std::chrono::steady_clock::now();
    double hashSec = std::chrono::duration<double>(tHash - t0).count();
    double totSec  = std::chrono::duration<double>(tEnd - t0).count();
    double rawMB   = static_cast<double>(manifest.rawTotalBytes) / (1024.0 * 1024.0);
    double uniqMB  = static_cast<double>(manifest.uniqueRawBytes) / (1024.0 * 1024.0);
    double dedupMB = rawMB - uniqMB;
    double storMB  = static_cast<double>(manifest.storedTotalBytes) / (1024.0 * 1024.0);
    double mbps    = (hashSec > 0.0001) ? (rawMB / hashSec) : 0.0;

    std::printf("[StratumPack compile] OK! pack=%s v%s | mods=%zu | files=%llu | uniqueBlobs=%zu (dups=%llu)\n",
                manifest.packId.c_str(), manifest.version.c_str(), manifest.mods.size(),
                static_cast<unsigned long long>(manifest.totalFiles),
                uniqueJobs.size(),
                static_cast<unsigned long long>(manifest.totalFiles - uniqueJobs.size()));
    std::printf("  Raw: %.2f MB | Unique: %.2f MB (Dedup saved: %.2f MB) | CAS Stored: %.2f MB\n",
                rawMB, uniqMB, dedupMB, storMB);
    std::printf("  Hash time: %.3f s (%.1f MB/s across %u threads) | Total time: %.3f s%s\n",
                hashSec, mbps, threads, totSec, manifestOnly ? " [manifest-only]" : "");
    return 0;
}

// ==================== SUBCOMMAND 2: INSTALL ====================

int CmdInstall(const std::map<std::string, std::wstring>& opts, const std::set<std::string>& flags) {
    auto getOpt = [&](const char* k) -> std::wstring {
        auto it = opts.find(k);
        return it == opts.end() ? L"" : it->second;
    };
    std::wstring repoDir   = getOpt("--repo");
    std::wstring gameDir   = getOpt("--game");
    std::wstring targetDir = getOpt("--target");
    std::wstring docsVirt  = getOpt("--docs-root");
    std::wstring appVirt   = getOpt("--appdata-root");

    if (repoDir.empty() || gameDir.empty() || targetDir.empty()) {
        std::cerr << "Usage: StratumPack.exe install --repo <RepoDir> --game <GameDir> --target <InstallDir> "
                  << "[--hardlink] [--prune] [--skip-game-check] [--docs-root <Dir>] [--appdata-root <Dir>] [--threads N]\n";
        return 2;
    }

    bool useHardlink   = flags.count("--hardlink") > 0;
    bool pruneStale    = flags.count("--prune") > 0;
    bool skipGameCheck = flags.count("--skip-game-check") > 0;
    unsigned threads   = std::max(1u, std::min(12u, std::thread::hardware_concurrency()));
    if (opts.count("--threads")) {
        unsigned t = static_cast<unsigned>(std::wcstoul(opts.at("--threads").c_str(), nullptr, 10));
        if (t >= 1 && t <= 64) threads = t;
    }

    auto t0 = std::chrono::steady_clock::now();
    PackManifest manifest;
    if (!LoadManifestFromFile(repoDir + L"\\manifest.spack.json", manifest)) {
        std::cerr << "[StratumPack install] Failed to load manifest.spack.json\n";
        return 3;
    }

    if (!skipGameCheck && !manifest.gameRequiredFiles.empty()) {
        if (!VerifyGameFiles(manifest, gameDir)) {
            std::cerr << "[StratumPack install] Base game verification FAILED (wrong version or corrupted game)!\n";
            return 4;
        }
    }

    struct MatJob {
        std::wstring dstFull;
        std::wstring blobFull;
        BlobCodec codec;
        uint64_t rawSize;
        std::string sha256;
    };
    std::vector<MatJob> jobs;
    std::unordered_set<std::wstring> expectedModFilesLower;

    auto addFileJob = [&](const std::wstring& dstFull, const FileEntry& fe, bool trackMod) -> bool {
        auto oit = manifest.objects.find(fe.sha256);
        if (oit == manifest.objects.end()) {
            std::cerr << "[StratumPack install] Missing object record for " << fe.relPath << "\n";
            return false;
        }
        std::wstring blobFull = repoDir + L"\\" + ForwardUtf8ToBackW(oit->second.relBlobPath);
        jobs.push_back(MatJob{ dstFull, std::move(blobFull), oit->second.codec, fe.size, fe.sha256 });
        if (trackMod) expectedModFilesLower.insert(ToLowerW(dstFull));
        return true;
    };

    for (const auto& mod : manifest.mods) {
        if (!mod.enabled) continue;
        std::wstring modRoot = targetDir + L"\\mods\\" + Utf8ToWide(mod.name);
        EnsureDirectoriesW(modRoot);
        for (const auto& fe : mod.files) {
            if (!addFileJob(modRoot + L"\\" + ForwardUtf8ToBackW(fe.relPath), fe, true)) return 5;
        }
    }
    for (const auto& fe : manifest.profileDocs) {
        if (!addFileJob(targetDir + L"\\profile\\Documents\\" + ForwardUtf8ToBackW(fe.relPath), fe, false)) return 5;
    }
    for (const auto& fe : manifest.profileAppData) {
        if (!addFileJob(targetDir + L"\\profile\\AppData\\" + ForwardUtf8ToBackW(fe.relPath), fe, false)) return 5;
    }

    std::atomic<size_t> skipped{0}, written{0}, failed{0};
    ParallelFor(jobs.size(), threads, [&](size_t idx) {
        const auto& j = jobs[idx];
        // Incremental skip if file already matches size + SHA-256
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        std::wstring dstLp = ToLongPathW(j.dstFull);
        if (GetFileAttributesExW(dstLp.c_str(), GetFileExInfoStandard, &fad)) {
            uint64_t curSz = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
            if (curSz == j.rawSize) {
                std::string curSha;
                uint64_t s = 0;
                if (Sha256File(j.dstFull, curSha, s) && curSha == j.sha256) {
                    skipped.fetch_add(1, std::memory_order_relaxed);
                    return;
                }
            }
        }
        if (MaterializeCasObject(j.blobFull, j.dstFull, j.codec, j.rawSize, j.sha256, useHardlink, true)) {
            written.fetch_add(1, std::memory_order_relaxed);
        } else {
            failed.fetch_add(1, std::memory_order_relaxed);
        }
    });

    if (failed.load() > 0) {
        std::cerr << "[StratumPack install] ERROR: Failed materializing " << failed.load() << " files!\n";
        return 6;
    }

    size_t pruned = 0;
    if (pruneStale) {
        std::wstring modsBase = targetDir + L"\\mods";
        std::vector<std::wstring> existing;
        WalkFilesRecursive(modsBase, L"", existing);
        for (const auto& rel : existing) {
            std::wstring full = modsBase + L"\\" + rel;
            if (expectedModFilesLower.find(ToLowerW(full)) == expectedModFilesLower.end()) {
                SetFileAttributesW(full.c_str(), FILE_ATTRIBUTE_NORMAL);
                if (DeleteFileW(full.c_str())) ++pruned;
            }
        }
    }

    // Save installed manifest copy + generate ready-to-run .stratum profile (preserving User Fork Strata!)
    WriteUtf8File(targetDir + L"\\installed.spack.json", SerializeJson(ManifestToJson(manifest), 2));
    std::wstring profilePath;
    size_t preservedForks = 0;
    if (!GenerateStratumProfileFile(manifest, targetDir, gameDir, docsVirt, appVirt, profilePath, &preservedForks)) {
        std::cerr << "[StratumPack install] Failed to generate .stratum profile!\n";
        return 7;
    }

    double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("[StratumPack install] OK! pack=%s v%s | written=%zu | skipped=%zu | pruned=%zu | preservedForks=%zu | hardlink=%s | time=%.3f s\n",
                manifest.packId.c_str(), manifest.version.c_str(),
                written.load(), skipped.load(), pruned, preservedForks, useHardlink ? "ON" : "OFF", sec);
    std::printf("  Profile ready: %s\n", WideToUtf8(profilePath).c_str());
    return 0;
}

// ==================== SUBCOMMAND 3: VERIFY (+ --repair) ====================

int CmdVerify(const std::map<std::string, std::wstring>& opts, const std::set<std::string>& flags) {
    auto getOpt = [&](const char* k) -> std::wstring {
        auto it = opts.find(k);
        return it == opts.end() ? L"" : it->second;
    };
    std::wstring manifestPath = getOpt("--manifest");
    std::wstring targetDir    = getOpt("--target");
    std::wstring gameDir      = getOpt("--game");
    std::wstring repoDir      = getOpt("--repo");
    bool doRepair             = flags.count("--repair") > 0;
    bool useHardlink          = flags.count("--hardlink") > 0;

    if (manifestPath.empty() && !targetDir.empty()) {
        manifestPath = targetDir + L"\\installed.spack.json";
    }
    if (manifestPath.empty() || targetDir.empty()) {
        std::cerr << "Usage: StratumPack.exe verify --target <InstallDir> [--manifest <manifest.spack.json>] "
                  << "[--game <GameDir>] [--repair --repo <RepoDir>] [--threads N]\n";
        return 2;
    }

    unsigned threads = std::max(1u, std::min(12u, std::thread::hardware_concurrency()));
    PackManifest manifest;
    if (!LoadManifestFromFile(manifestPath, manifest)) {
        std::cerr << "[StratumPack verify] Failed to load manifest\n";
        return 3;
    }

    if (!gameDir.empty() && !manifest.gameRequiredFiles.empty()) {
        if (!VerifyGameFiles(manifest, gameDir)) return 4;
    }

    struct CheckJob {
        std::wstring dstFull;
        FileEntry fe;
        int status = 0; // 0=ok, 1=missing, 2=corrupted
    };
    std::vector<CheckJob> jobs;
    for (const auto& mod : manifest.mods) {
        if (!mod.enabled) continue;
        std::wstring modRoot = targetDir + L"\\mods\\" + Utf8ToWide(mod.name);
        for (const auto& fe : mod.files) {
            jobs.push_back(CheckJob{ modRoot + L"\\" + ForwardUtf8ToBackW(fe.relPath), fe, 0 });
        }
    }
    for (const auto& fe : manifest.profileDocs) {
        jobs.push_back(CheckJob{ targetDir + L"\\profile\\Documents\\" + ForwardUtf8ToBackW(fe.relPath), fe, 0 });
    }
    for (const auto& fe : manifest.profileAppData) {
        jobs.push_back(CheckJob{ targetDir + L"\\profile\\AppData\\" + ForwardUtf8ToBackW(fe.relPath), fe, 0 });
    }

    std::atomic<size_t> okCnt{0}, missCnt{0}, corrCnt{0}, repCnt{0}, repFail{0};
    ParallelFor(jobs.size(), threads, [&](size_t idx) {
        auto& j = jobs[idx];
        std::wstring dstLp = ToLongPathW(j.dstFull);
        if (GetFileAttributesW(dstLp.c_str()) == INVALID_FILE_ATTRIBUTES) {
            j.status = 1;
            missCnt.fetch_add(1, std::memory_order_relaxed);
        } else {
            std::string sha;
            uint64_t sz = 0;
            if (Sha256File(j.dstFull, sha, sz) && sz == j.fe.size && sha == j.fe.sha256) {
                j.status = 0;
                okCnt.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            j.status = 2;
            corrCnt.fetch_add(1, std::memory_order_relaxed);
        }

        if (doRepair && !repoDir.empty()) {
            auto oit = manifest.objects.find(j.fe.sha256);
            if (oit != manifest.objects.end()) {
                std::wstring blobFull = repoDir + L"\\" + ForwardUtf8ToBackW(oit->second.relBlobPath);
                if (MaterializeCasObject(blobFull, j.dstFull, oit->second.codec, j.fe.size, j.fe.sha256, useHardlink, true)) {
                    repCnt.fetch_add(1, std::memory_order_relaxed);
                    return;
                }
            }
            repFail.fetch_add(1, std::memory_order_relaxed);
        }
    });

    std::printf("[StratumPack verify] total=%zu | OK=%zu | MISSING=%zu | CORRUPTED=%zu",
                jobs.size(), okCnt.load(), missCnt.load(), corrCnt.load());
    if (doRepair) {
        std::printf(" | REPAIRED=%zu | REPAIR_FAILED=%zu", repCnt.load(), repFail.load());
    }
    std::printf("\n");

    if (doRepair) {
        return (repFail.load() == 0 && (missCnt.load() + corrCnt.load() == repCnt.load())) ? 0 : 1;
    }
    return (missCnt.load() == 0 && corrCnt.load() == 0) ? 0 : 1;
}

// ==================== SUBCOMMAND 4: DIFF (v1 -> v2 DELTA) ====================

int CmdDiff(const std::map<std::string, std::wstring>& opts) {
    auto getOpt = [&](const char* k) -> std::wstring {
        auto it = opts.find(k);
        return it == opts.end() ? L"" : it->second;
    };
    std::wstring fromPath = getOpt("--from");
    std::wstring toPath   = getOpt("--to");
    std::wstring toRepo   = getOpt("--to-repo");
    std::wstring outDir   = getOpt("--out");

    if (fromPath.empty() || toPath.empty() || toRepo.empty() || outDir.empty()) {
        std::cerr << "Usage: StratumPack.exe diff --from <v1/manifest.spack.json> --to <v2/manifest.spack.json> "
                  << "--to-repo <v2_repo> --out <DeltaOutDir>\n";
        return 2;
    }

    PackManifest v1, v2;
    if (!LoadManifestFromFile(fromPath, v1) || !LoadManifestFromFile(toPath, v2)) {
        std::cerr << "[StratumPack diff] Failed to load manifests\n";
        return 3;
    }

    // Build flat path -> sha maps for v1 and v2 mods
    std::map<std::string, std::string> v1ModFiles, v2ModFiles;
    for (const auto& m : v1.mods) {
        if (!m.enabled) continue;
        for (const auto& f : m.files) v1ModFiles[m.name + "/" + f.relPath] = f.sha256;
    }
    for (const auto& m : v2.mods) {
        if (!m.enabled) continue;
        for (const auto& f : m.files) v2ModFiles[m.name + "/" + f.relPath] = f.sha256;
    }

    JsonValue::Array removedPaths;
    for (const auto& kv : v1ModFiles) {
        if (v2ModFiles.find(kv.first) == v2ModFiles.end()) removedPaths.push_back(kv.first);
    }

    // Determine exact CAS blobs needed by v2 that did NOT exist in v1!
    std::vector<ObjectRecord> newBlobs;
    uint64_t deltaStoredBytes = 0;
    for (const auto& kv : v2.objects) {
        if (v1.objects.find(kv.first) == v1.objects.end()) {
            newBlobs.push_back(kv.second);
            deltaStoredBytes += kv.second.storedSize;
        }
    }

    EnsureDirectoriesW(outDir);
    for (const auto& ob : newBlobs) {
        std::wstring src = toRepo + L"\\" + ForwardUtf8ToBackW(ob.relBlobPath);
        std::wstring dst = outDir + L"\\" + ForwardUtf8ToBackW(ob.relBlobPath);
        EnsureDirectoriesW(ParentDirW(dst));
        if (!CopyFileW(src.c_str(), dst.c_str(), FALSE)) {
            std::cerr << "[StratumPack diff] Failed to copy delta blob: " << ob.relBlobPath << "\n";
            return 4;
        }
    }

    JsonValue::Object deltaObj;
    deltaObj["format"]           = "stratum-delta/1";
    deltaObj["packId"]           = v2.packId;
    deltaObj["fromVersion"]      = v1.version;
    deltaObj["toVersion"]        = v2.version;
    deltaObj["createdUtc"]       = NowUtcIso8601();
    deltaObj["removedModFiles"]  = std::move(removedPaths);
    deltaObj["newBlobCount"]     = static_cast<uint64_t>(newBlobs.size());
    deltaObj["deltaStoredBytes"] = deltaStoredBytes;
    deltaObj["fullStoredBytes"]  = v2.storedTotalBytes;

    WriteUtf8File(outDir + L"\\delta.sdelta.json", SerializeJson(deltaObj, 2));
    WriteUtf8File(outDir + L"\\manifest.spack.json", SerializeJson(ManifestToJson(v2), 2));

    double pct = (v2.storedTotalBytes > 0) ? (100.0 * static_cast<double>(deltaStoredBytes) / static_cast<double>(v2.storedTotalBytes)) : 0.0;
    std::printf("[StratumPack diff] OK! %s -> %s | newBlobs=%zu | delta=%.2f KB / full=%.2f KB (%.1f%% of full)\n",
                v1.version.c_str(), v2.version.c_str(), newBlobs.size(),
                static_cast<double>(deltaStoredBytes) / 1024.0,
                static_cast<double>(v2.storedTotalBytes) / 1024.0, pct);
    return 0;
}

// ==================== SUBCOMMAND 5: APPLY-DELTA ====================

int CmdApplyDelta(const std::map<std::string, std::wstring>& opts, const std::set<std::string>& flags) {
    auto getOpt = [&](const char* k) -> std::wstring {
        auto it = opts.find(k);
        return it == opts.end() ? L"" : it->second;
    };
    std::wstring deltaDir  = getOpt("--delta");
    std::wstring targetDir = getOpt("--target");
    std::wstring gameDir   = getOpt("--game");
    std::wstring docsVirt  = getOpt("--docs-root");
    std::wstring appVirt   = getOpt("--appdata-root");

    if (deltaDir.empty() || targetDir.empty() || gameDir.empty()) {
        std::cerr << "Usage: StratumPack.exe apply-delta --delta <DeltaDir> --target <InstallDir> --game <GameDir> "
                  << "[--hardlink] [--docs-root <Dir>] [--appdata-root <Dir>]\n";
        return 2;
    }

    std::string rawDelta;
    JsonValue deltaJson;
    std::string err;
    if (!ReadUtf8File(deltaDir + L"\\delta.sdelta.json", rawDelta) || !ParseJson(rawDelta, deltaJson, err)) {
        std::cerr << "[StratumPack apply-delta] Invalid delta.sdelta.json: " << err << "\n";
        return 3;
    }

    // 1. Delete files removed in the new version (NEVER touches profile Saves or Overwrite!)
    size_t deleted = 0;
    if (auto* rem = deltaJson.get("removedModFiles")) {
        for (const auto& item : rem->asArray()) {
            std::wstring full = targetDir + L"\\mods\\" + ForwardUtf8ToBackW(item.asString());
            if (GetFileAttributesW(full.c_str()) != INVALID_FILE_ATTRIBUTES) {
                SetFileAttributesW(full.c_str(), FILE_ATTRIBUTE_NORMAL);
                if (DeleteFileW(full.c_str())) ++deleted;
            }
        }
    }

    // 2. Delegate incremental install to CmdInstall using deltaDir as repo (unchanged files already match SHA-256 and are skipped!)
    std::map<std::string, std::wstring> instOpts = opts;
    instOpts["--repo"] = deltaDir;
    std::set<std::string> instFlags = flags;
    instFlags.insert("--prune");
    int rc = CmdInstall(instOpts, instFlags);
    if (rc == 0) {
        std::wstring profPath;
        size_t forkCount = 0;
        size_t forkOverridesNewBase = 0;
        size_t orphanedMasters = 0;
        size_t forkOverwriteFiles = 0;

        if (FindPrimaryStratumFile(targetDir, profPath)) {
            auto forks = ExtractExistingForkLayers(profPath);
            forkCount = forks.size();

            // Check if ForkOverwrite (BodySlide / Pandora / Synthesis outputs) has files needing rebuild
            std::vector<std::wstring> forkOwFiles;
            WalkFilesRecursive(targetDir + L"\\overwrite\\ForkData", L"", forkOwFiles);
            forkOverwriteFiles = forkOwFiles.size();

            PackManifest newMan;
            if (forkCount > 0 && LoadManifestFromFile(targetDir + L"\\installed.spack.json", newMan)) {
                std::unordered_set<std::string> baseRelSet;
                std::unordered_set<std::string> availablePluginsLower;

                // 1. Collect base game Data\ plugins (.esm/.esl/.esp)
                WIN32_FIND_DATAW gfd{};
                HANDLE gh = FindFirstFileW((gameDir + L"\\Data\\*").c_str(), &gfd);
                if (gh != INVALID_HANDLE_VALUE) {
                    do {
                        if ((gfd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                            std::string fn = WideToUtf8(ToLowerW(gfd.cFileName));
                            if (IsBethesdaPluginExt(fn)) availablePluginsLower.insert(fn);
                        }
                    } while (FindNextFileW(gh, &gfd));
                    FindClose(gh);
                }

                // 2. Collect new v2 Base Pack files & plugins
                for (const auto& m : newMan.mods) {
                    if (!m.enabled) continue;
                    for (const auto& f : m.files) {
                        std::string low = f.relPath;
                        for (char& c : low) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                        baseRelSet.insert(low);
                        if (low.find('/') == std::string::npos && IsBethesdaPluginExt(low)) {
                            availablePluginsLower.insert(low);
                        }
                    }
                }

                // 3. Collect all enabled User Fork files & plugins first (so Fork plugins can depend on other Fork plugins)
                struct ForkScan { std::wstring rootW; std::vector<std::wstring> relFiles; };
                std::vector<ForkScan> forkScans;
                for (const auto& fk : forks) {
                    if (!fk.enabled) continue;
                    ForkScan fs;
                    fs.rootW = Utf8ToWide(fk.pathUtf8);
                    WalkFilesRecursive(fs.rootW, L"", fs.relFiles);
                    for (const auto& relW : fs.relFiles) {
                        std::string relU = RelToForwardUtf8(relW);
                        for (char& c : relU) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                        if (baseRelSet.count(relU)) ++forkOverridesNewBase;
                        if (relU.find('/') == std::string::npos && IsBethesdaPluginExt(relU)) {
                            availablePluginsLower.insert(relU);
                        }
                    }
                    forkScans.push_back(std::move(fs));
                }

                // 4. Orphaned TES4 Master Check on every plugin in User Fork!
                for (const auto& fs : forkScans) {
                    for (const auto& relW : fs.relFiles) {
                        std::string relU = RelToForwardUtf8(relW);
                        std::string low = relU;
                        for (char& c : low) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                        if (low.find('/') != std::string::npos || !IsBethesdaPluginExt(low)) continue;
                        std::vector<std::string> masters;
                        if (ExtractTes4Masters(fs.rootW + L"\\" + relW, masters)) {
                            for (const auto& mast : masters) {
                                std::string mLow = mast;
                                for (char& c : mLow) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                                if (!availablePluginsLower.count(mLow)) {
                                    ++orphanedMasters;
                                    std::printf("  [ORPHANED MASTER WARNING] Fork plugin '%s' requires missing master '%s'!\n",
                                                relU.c_str(), mast.c_str());
                                }
                            }
                        }
                    }
                }
            }

            // 5. Write ForkOverwrite rebuild advisory marker if user had generated outputs (BodySlide/Pandora/Synthesis)
            if (forkOverwriteFiles > 0) {
                JsonValue::Object notice;
                notice["fromVersion"]        = deltaJson.get("fromVersion") ? deltaJson.get("fromVersion")->asString() : "";
                notice["toVersion"]          = deltaJson.get("toVersion")   ? deltaJson.get("toVersion")->asString()   : "";
                notice["forkOverwriteFiles"] = static_cast<uint64_t>(forkOverwriteFiles);
                notice["createdUtc"]         = NowUtcIso8601();
                WriteUtf8File(targetDir + L"\\.fork_rebuild_needed.json", SerializeJson(notice, 2));
            }
        }
        std::printf("[StratumPack apply-delta] Upgraded cleanly to v%s (removedFiles=%zu, preservedForks=%zu, forkOverridesBase=%zu, orphanedMasters=%zu, forkRebuildNeeded=%zu, user Saves preserved!)\n",
                    deltaJson.get("toVersion") ? deltaJson.get("toVersion")->asString().c_str() : "?",
                    deleted, forkCount, forkOverridesNewBase, orphanedMasters, static_cast<size_t>(forkOverwriteFiles > 0 ? 1 : 0));
    }
    return rc;
}

// ==================== SUBCOMMAND 6: FORK-ADD / FORK-LIST (ANTI-RULE-11 CLI) ====================

bool CopyDirectoryRecursive(const std::wstring& srcDir, const std::wstring& dstDir) {
    if (!EnsureDirectoriesW(dstDir)) return false;
    std::vector<std::wstring> relFiles;
    WalkFilesRecursive(srcDir, L"", relFiles);
    for (const auto& rel : relFiles) {
        std::wstring s = ToLongPathW(srcDir + L"\\" + rel);
        std::wstring d = ToLongPathW(dstDir + L"\\" + rel);
        EnsureDirectoriesW(ParentDirW(dstDir + L"\\" + rel));
        if (!CopyFileW(s.c_str(), d.c_str(), FALSE)) return false;
    }
    return true;
}

int CmdForkAdd(const std::map<std::string, std::wstring>& opts, const std::set<std::string>& flags) {
    auto getOpt = [&](const char* k) -> std::wstring {
        auto it = opts.find(k);
        return it == opts.end() ? L"" : it->second;
    };
    std::wstring targetDir = getOpt("--target");
    std::wstring modSrc    = getOpt("--mod");
    std::wstring customName = getOpt("--name");
    bool doCopy = flags.count("--copy") > 0;

    if (targetDir.empty() || modSrc.empty()) {
        std::cerr << "Usage: StratumPack.exe fork-add --target <InstallDir> --mod <UserModDir> [--copy] [--name <Name>]\n";
        return 2;
    }
    DWORD attr = GetFileAttributesW(modSrc.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        std::cerr << "[StratumPack fork-add] Mod directory not found: " << WideToUtf8(modSrc) << "\n";
        return 3;
    }

    std::wstring profPath;
    if (!FindPrimaryStratumFile(targetDir, profPath)) {
        std::cerr << "[StratumPack fork-add] No .stratum profile found in: " << WideToUtf8(targetDir) << "\n";
        return 4;
    }

    std::wstring mountPath = modSrc;
    if (doCopy) {
        std::wstring nameW = customName;
        if (nameW.empty()) {
            size_t slash = modSrc.find_last_of(L"\\/");
            nameW = (slash == std::wstring::npos) ? modSrc : modSrc.substr(slash + 1);
        }
        mountPath = targetDir + L"\\user_fork\\" + nameW;
        if (!CopyDirectoryRecursive(modSrc, mountPath)) {
            std::cerr << "[StratumPack fork-add] Failed copying user mod into user_fork\\\n";
            return 5;
        }
    }

    std::string raw;
    if (!ReadUtf8File(profPath, raw)) return 6;
    std::string mountUtf8 = WideToUtf8(mountPath);

    // Inject fork_layer= at the top of the Data [root] section (avoiding duplicates)
    std::istringstream iss(raw);
    std::ostringstream oss;
    std::string line;
    bool inDataRoot = false;
    bool inserted = false;
    while (std::getline(iss, line)) {
        std::string t = TrimLineA(line);
        if (t == "[root]") { inDataRoot = false; oss << line << "\n"; continue; }
        if (t.rfind("virtual=", 0) == 0) {
            std::string low = TrimLineA(t.substr(8));
            for (char& c : low) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            inDataRoot = low.ends_with("\\data");
            oss << line << "\n";
            continue;
        }
        if (inDataRoot && (t == "fork_layer=" + mountUtf8 || t == "#disabled_fork_layer=" + mountUtf8)) {
            continue; // deduplicate
        }
        if (inDataRoot && !inserted && (t.rfind("fork_layer=", 0) == 0 || t.rfind("layer=", 0) == 0 || t.rfind("# --- BASE PACK", 0) == 0)) {
            oss << "fork_layer=" << mountUtf8 << "\n";
            inserted = true;
        }
        oss << line << "\n";
    }
    if (inDataRoot && !inserted) {
        oss << "fork_layer=" << mountUtf8 << "\n";
    }
    if (!WriteUtf8File(profPath, oss.str())) return 7;
    std::printf("[StratumPack fork-add] Pinned User Fork Layer: %s (Anti-Rule-11 Protected)\n", mountUtf8.c_str());
    return 0;
}

int CmdForkList(const std::map<std::string, std::wstring>& opts) {
    auto it = opts.find("--target");
    if (it == opts.end() || it->second.empty()) {
        std::cerr << "Usage: StratumPack.exe fork-list --target <InstallDir>\n";
        return 2;
    }
    std::wstring profPath;
    if (!FindPrimaryStratumFile(it->second, profPath)) {
        std::cerr << "[StratumPack fork-list] No .stratum profile found\n";
        return 3;
    }
    auto forks = ExtractExistingForkLayers(profPath);
    std::printf("[StratumPack fork-list] count=%zu\n", forks.size());
    for (size_t i = 0; i < forks.size(); ++i) {
        std::printf("  [%zu] (%s) %s\n", i + 1, forks[i].enabled ? "ON" : "OFF", forks[i].pathUtf8.c_str());
    }
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    if (argc < 2) {
        std::cout << "STRATUM Pack Engine (Clean-Room CAS Compiler / Installer / Delta Updater)\n"
                  << "Commands:\n"
                  << "  compile      --name <N> --version <V> --mods <Dir> --out <Repo> [--game <Dir>] [--profile <Dir>] [--manifest-only] [--lzms]\n"
                  << "  install      --repo <Repo> --game <Dir> --target <Dir> [--hardlink] [--prune] [--skip-game-check]\n"
                  << "  verify       --target <Dir> [--manifest <File>] [--game <Dir>] [--repair --repo <Repo>]\n"
                  << "  diff         --from <v1.json> --to <v2.json> --to-repo <v2Repo> --out <DeltaDir>\n"
                  << "  apply-delta  --delta <DeltaDir> --target <Dir> --game <Dir> [--hardlink]\n"
                  << "  fork-add     --target <Dir> --mod <UserModDir> [--copy] [--name <Name>]\n"
                  << "  fork-list    --target <Dir>\n";
        return 2;
    }

    if (!InitCrypto()) {
        std::cerr << "[StratumPack] Failed to initialize Windows CNG SHA-256!\n";
        return 10;
    }

    std::string cmd = WideToUtf8(argv[1]);
    std::map<std::string, std::wstring> opts;
    std::set<std::string> flags;

    static const std::set<std::string> kBoolFlags = {
        "--manifest-only", "--lzms", "--hardlink", "--prune", "--skip-game-check", "--repair", "--copy"
    };

    for (int i = 2; i < argc; ++i) {
        std::string a = WideToUtf8(argv[i]);
        if (kBoolFlags.count(a)) {
            flags.insert(a);
        } else if (a.rfind("--", 0) == 0 && i + 1 < argc) {
            opts[a] = argv[++i];
        }
    }

    int rc = 2;
    if (cmd == "compile")          rc = CmdCompile(opts, flags);
    else if (cmd == "install")     rc = CmdInstall(opts, flags);
    else if (cmd == "verify")      rc = CmdVerify(opts, flags);
    else if (cmd == "diff")        rc = CmdDiff(opts);
    else if (cmd == "apply-delta") rc = CmdApplyDelta(opts, flags);
    else if (cmd == "fork-add")    rc = CmdForkAdd(opts, flags);
    else if (cmd == "fork-list")   rc = CmdForkList(opts);
    else std::cerr << "Unknown command: " << cmd << "\n";

    ShutdownCrypto();
    return rc;
}
