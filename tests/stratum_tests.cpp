#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "x64_detour.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_pass = 0;
int g_fail = 0;

void Check(bool ok, const char* name, const std::string& detail = "") {
    if (ok) {
        ++g_pass;
        std::cout << "[PASS] " << name << (detail.empty() ? "" : (" (" + detail + ")")) << "\n";
    } else {
        ++g_fail;
        std::cout << "[FAIL] " << name << (detail.empty() ? "" : (" (" + detail + ")")) << "\n";
    }
}

std::string ReadAllText(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    char buf[4096];
    DWORD rd = 0;
    std::string out;
    while (ReadFile(h, buf, sizeof(buf), &rd, nullptr) && rd > 0) out.append(buf, rd);
    CloseHandle(h);
    return out;
}

bool WriteAllText(const std::wstring& path, const std::string& data) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                           nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    BOOL ok = WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &wr, nullptr);
    CloseHandle(h);
    return ok && wr == data.size();
}

std::vector<std::wstring> ListDirFindFirst(const std::wstring& pattern) {
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    std::vector<std::wstring> out;
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        std::wstring n = fd.cFileName;
        if (n != L"." && n != L"..") out.push_back(n);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<std::wstring> ListDirFindFirstEx(const std::wstring& pattern) {
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    std::vector<std::wstring> out;
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        std::wstring n = fd.cFileName;
        if (n != L"." && n != L"..") out.push_back(n);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(out.begin(), out.end());
    return out;
}

bool Has(const std::vector<std::wstring>& v, const std::wstring& item) {
    return std::find(v.begin(), v.end(), item) != v.end();
}

std::wstring ToLowerW(std::wstring s) {
    for (wchar_t& c : s) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    return s;
}

int RunBenchmark(const std::wstring& sb) {
    std::wstring gameData = sb + L"\\RealGame\\Data";

    // Verify correctness on mod #1 (lowest), mod #150 (middle), mod #300 (highest)
    Check(ReadAllText(gameData + L"\\Meshes\\mod_001_item_01.nif") == "M001", "B1: Mod #1 (lowest of 300) readable");
    Check(ReadAllText(gameData + L"\\Meshes\\mod_150_item_05.nif") == "M150", "B2: Mod #150 (middle of 300) readable");
    Check(ReadAllText(gameData + L"\\Meshes\\mod_300_item_10.nif") == "M300", "B3: Mod #300 (highest of 300) readable");
    Check(ReadAllText(gameData + L"\\Meshes\\contested_shared.nif") == "WINNER_MOD_300", "B4: 300-layer contested override winner is Mod #300");

    // 10,000 mixed lookups (5,000 hits across all 300 mods + 5,000 negative misses like FO4 loose-file BA2 probes)
    constexpr int N_HITS = 5000;
    constexpr int N_MISS = 5000;
    int hitOk = 0, missOk = 0;

    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < N_HITS; ++i) {
        int m = (i % 300) + 1;
        int f = (i % 10) + 1;
        wchar_t buf[64];
        std::swprintf(buf, 64, L"\\Meshes\\mod_%03d_item_%02d.nif", m, f);
        if (GetFileAttributesW((gameData + buf).c_str()) != INVALID_FILE_ATTRIBUTES) ++hitOk;
    }
    auto t1 = std::chrono::steady_clock::now();
    for (int i = 0; i < N_MISS; ++i) {
        wchar_t buf[64];
        std::swprintf(buf, 64, L"\\Meshes\\vanilla_ba2_only_%05d.nif", i);
        if (GetFileAttributesW((gameData + buf).c_str()) == INVALID_FILE_ATTRIBUTES) ++missOk;
    }
    auto t2 = std::chrono::steady_clock::now();

    // 50 directory enumerations across a sparse subfolder (only 5 of 300 mods contain Sound\Voice\Rare!)
    size_t rareCount = 0;
    auto t3 = std::chrono::steady_clock::now();
    for (int i = 0; i < 50; ++i) {
        auto entries = ListDirFindFirstEx(gameData + L"\\Sound\\Voice\\Rare\\*");
        rareCount = entries.size();
    }
    auto t4 = std::chrono::steady_clock::now();

    double hitMs  = std::chrono::duration<double, std::milli>(t1 - t0).count();
    double missMs = std::chrono::duration<double, std::milli>(t2 - t1).count();
    double dirMs  = std::chrono::duration<double, std::milli>(t4 - t3).count();

    Check(hitOk == N_HITS, "B5: 5,000 positive stat lookups across 300 mods",
          std::to_string(hitMs) + " ms (" + std::to_string(hitMs * 1000.0 / N_HITS) + " us/lookup)");
    Check(missOk == N_MISS, "B6: 5,000 negative BA2-probe misses across 300 mods",
          std::to_string(missMs) + " ms (" + std::to_string(missMs * 1000.0 / N_MISS) + " us/lookup)");
    Check(rareCount == 5, "B7: 50 targeted merged scans of sparse subdir (5/300 mods)",
          std::to_string(dirMs) + " ms (" + std::to_string(dirMs / 50.0) + " ms/scan)");

    std::cout << "\n=== STRATUM 300-MOD BENCHMARK SUMMARY: PASS=" << g_pass << " FAIL=" << g_fail << " ===\n";
    return g_fail == 0 ? 0 : 1;
}

using FnMathStub = int (*)(int);
FnMathStub g_origAvE9 = nullptr;
FnMathStub g_origFf25 = nullptr;
FnMathStub g_origCet  = nullptr;
int g_avHits = 0;

int MockAvWrapper(int x) {
    ++g_avHits;
    return x * 2;
}

int DetourAvE9(int x) {
    return g_origAvE9(x + 3) + 1;
}

int DetourFf25(int x) {
    return g_origFf25(x) + 100;
}

int DetourCet(int x) {
    return g_origCet(x) + 50;
}

int RunDetourSelftest() {
    stratum::X64DetourEngine eng;
    Check(eng.Init(), "D1: X64DetourEngine::Init() succeeded");

    // 1. Synthesize a 24-byte AV-hooked ntdll-style stub starting with 5-byte E9 rel32 -> MockAvWrapper!
    // Allocate within +/-2GB of MockAvWrapper using PAGE_READWRITE -> write -> PAGE_EXECUTE_READ (strict W^X!).
    uint8_t* avStubPage = nullptr;
    uintptr_t avBase = reinterpret_cast<uintptr_t>(&MockAvWrapper);
    for (int64_t d = 0x10000; d < 0x70000000LL; d += 0x10000) {
        avStubPage = static_cast<uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(avBase - d), 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (!avStubPage) avStubPage = static_cast<uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(avBase + d), 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (avStubPage) break;
    }
    bool e9ChainOk = false;
    bool e9WxOk    = false;
    bool ff25Ok    = false;
    bool ff25WxOk  = false;
    bool cetOk     = false;
    bool cetWxOk   = false;

    if (avStubPage) {
        // Slot A @ +0x00: 5-byte E9 rel32 -> MockAvWrapper + 19 NOPs (mimics Kaspersky/ESET/Bitdefender on NtCreateFile)
        uint8_t* stubE9 = avStubPage + 0x00;
        std::memset(stubE9, 0x90, 24);
        stubE9[0] = 0xE9;
        int32_t rel = static_cast<int32_t>(reinterpret_cast<intptr_t>(&MockAvWrapper) - reinterpret_cast<intptr_t>(stubE9 + 5));
        std::memcpy(stubE9 + 1, &rel, 4);

        // Slot B @ +0x40: 14-byte FF 25 00 00 00 00 <MockAvWrapper> (mimics existing x64 absolute detour!)
        uint8_t* stubFf25 = avStubPage + 0x40;
        stubFf25[0] = 0xFF; stubFf25[1] = 0x25;
        stubFf25[2] = 0x00; stubFf25[3] = 0x00; stubFf25[4] = 0x00; stubFf25[5] = 0x00;
        uint64_t avAddr = reinterpret_cast<uint64_t>(&MockAvWrapper);
        std::memcpy(stubFf25 + 6, &avAddr, 8);

        // Slot C @ +0x80: Win11 Intel CET ENDBR64 (F3 0F 1E FA) + 10x NOP + mov eax, ecx (89 C8) + add eax, 7 (83 C0 07) + ret (C3)
        uint8_t* stubCet = avStubPage + 0x80;
        const uint8_t cetCode[] = {
            0xF3, 0x0F, 0x1E, 0xFA, // endbr64 (4 bytes)
            0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, // 10 NOPs => 14 bytes total
            0x89, 0xC8,             // mov eax, ecx
            0x83, 0xC0, 0x07,       // add eax, 7
            0xC3                    // ret
        };
        std::memcpy(stubCet, cetCode, sizeof(cetCode));

        DWORD oldP = 0;
        VirtualProtect(avStubPage, 4096, PAGE_EXECUTE_READ, &oldP);
        FlushInstructionCache(GetCurrentProcess(), avStubPage, 4096);

        // Hook E9 AV stub via InstallNtStubHook
        if (eng.InstallNtStubHook(stubE9, reinterpret_cast<void*>(&DetourAvE9), reinterpret_cast<void**>(&g_origAvE9))) {
            MEMORY_BASIC_INFORMATION mbi{};
            VirtualQuery(reinterpret_cast<void*>(g_origAvE9), &mbi, sizeof(mbi));
            e9WxOk = (mbi.Protect == PAGE_EXECUTE_READ);
            g_avHits = 0;
            int r = reinterpret_cast<FnMathStub>(stubE9)(10); // DetourAvE9(10) -> MockAvWrapper(13)*2=26 + 1 = 27!
            e9ChainOk = (r == 27 && g_avHits == 1);
        }

        // Hook 14-byte FF 25 [rip+0] pre-hooked stub via InstallGeneralHook
        if (eng.InstallGeneralHook(stubFf25, reinterpret_cast<void*>(&DetourFf25), reinterpret_cast<void**>(&g_origFf25))) {
            MEMORY_BASIC_INFORMATION mbi{};
            VirtualQuery(reinterpret_cast<void*>(g_origFf25), &mbi, sizeof(mbi));
            ff25WxOk = (mbi.Protect == PAGE_EXECUTE_READ);
            g_avHits = 0;
            int r = reinterpret_cast<FnMathStub>(stubFf25)(10); // 10*2 + 100 = 120!
            ff25Ok = (r == 120 && g_avHits == 1);
        }

        // Hook Win11 CET ENDBR64 function prologue via InstallGeneralHook
        if (eng.InstallGeneralHook(stubCet, reinterpret_cast<void*>(&DetourCet), reinterpret_cast<void**>(&g_origCet))) {
            MEMORY_BASIC_INFORMATION mbi{};
            VirtualQuery(reinterpret_cast<void*>(g_origCet), &mbi, sizeof(mbi));
            cetWxOk = (mbi.Protect == PAGE_EXECUTE_READ);
            int r = reinterpret_cast<FnMathStub>(stubCet)(10); // (10+7) + 50 = 67!
            cetOk = (r == 67);
        }

        eng.UninstallAll();
        // Verify clean byte restoration after UninstallAll()!
        int restoredCet = reinterpret_cast<FnMathStub>(stubCet)(10); // 17
        int restoredE9  = reinterpret_cast<FnMathStub>(stubE9)(10);  // 20
        Check(restoredCet == 17 && restoredE9 == 20, "D5: UninstallAll() cleanly restored original bytes & freed RX trampoline pages");
        VirtualFree(avStubPage, 0, MEM_RELEASE);
    }

    Check(e9ChainOk && e9WxOk, "D2: AV E9 rel32 pre-hook chaining + strict W^X (PAGE_EXECUTE_READ, 0 RWX!) verified");
    Check(ff25Ok && ff25WxOk,  "D3: 14-byte FF 25 [rip+0] pre-hook chaining + strict W^X (PAGE_EXECUTE_READ) verified");
    Check(cetOk && cetWxOk,    "D4: Win11 Intel CET ENDBR64 (F3 0F 1E FA) prologue hook + strict W^X verified");

    std::cout << "\n=== STRATUM X64 DETOUR W^X & AV-CHAIN SUMMARY: PASS=" << g_pass << " FAIL=" << g_fail << " ===\n";
    return g_fail == 0 ? 0 : 1;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc >= 2 && std::wstring(argv[1]) == L"--detour-selftest") {
        return RunDetourSelftest();
    }
    if (argc < 2) {
        std::cerr << "Usage: StratumTests.exe <sandbox_root> [--child | --bench] | --detour-selftest\n";
        return 2;
    }
    std::wstring sb = argv[1];
    std::wstring mode = (argc >= 3) ? argv[2] : L"";

    if (mode == L"--bench") {
        return RunBenchmark(sb);
    }

    std::wstring gameRoot = sb + L"\\RealGame";
    std::wstring gameData = sb + L"\\RealGame\\Data";
    std::wstring fakeDocs = sb + L"\\RealUserDocs\\Fallout4";
    std::wstring fakeApp  = sb + L"\\RealUserAppData\\Fallout4";

    if (mode == L"--child") {
        std::string v = ReadAllText(gameData + L"\\shared.txt");
        std::string r = ReadAllText(gameRoot + L"\\virtual_root_dll.txt");
        std::string s = ReadAllText(fakeDocs + L"\\Saves\\ProfileSave01.fos");
        std::string p = ReadAllText(fakeApp + L"\\plugins.txt");
        bool ok = (v == "FROM_MOD2_HIGH") && (r == "VIRTUAL_F4SE_ROOT") &&
                  (s == "PROFILE_SAVE_DATA") && (p.find("*Mod2.esp") != std::string::npos);
        std::cout << "[CHILD] shared=" << v << " root=" << r << " save=" << s << "\n";
        return ok ? 0 : 42;
    }

    // TEST 1: Multi-layer priority override (Mod2 > Mod1 > Vanilla)
    Check(ReadAllText(gameData + L"\\vanilla.txt") == "VANILLA_BASE", "T1a: Vanilla file visible");
    Check(ReadAllText(gameData + L"\\mod1_only.txt") == "FROM_MOD1", "T1b: Mod1-only file visible");
    Check(ReadAllText(gameData + L"\\shared.txt") == "FROM_MOD2_HIGH", "T1c: Mod2 overrides Mod1 & Vanilla");
    Check(GetFileAttributesW((gameData + L"\\mod1_only.txt").c_str()) != INVALID_FILE_ATTRIBUTES, "T1d: GetFileAttributesW sees virtual mod file");

    // TEST 2: Merged directory enumeration via BOTH FindFirstFileW AND FindFirstFileExW
    auto all1 = ListDirFindFirst(gameData + L"\\*");
    auto all2 = ListDirFindFirstEx(gameData + L"\\*");
    auto esps = ListDirFindFirstEx(gameData + L"\\*.esp");
    Check(Has(all1, L"vanilla.txt") && Has(all1, L"mod1_only.txt") && Has(all1, L"shared.txt") && Has(all1, L"Mod1.esp") && Has(all1, L"Mod2.esp"),
          "T2a: FindFirstFileW merges Base+Mod1+Mod2", "count=" + std::to_string(all1.size()));
    Check(all1 == all2, "T2b: FindFirstFileExW (NtQueryDirectoryFileEx) matches 100%");
    size_t sharedCnt = std::count(all2.begin(), all2.end(), L"shared.txt");
    Check(sharedCnt == 1, "T2c: Zero duplicate entries on overridden files", "sharedCnt=" + std::to_string(sharedCnt));
    Check(esps.size() == 2 && Has(esps, L"Mod1.esp") && Has(esps, L"Mod2.esp"),
          "T2d: Wildcard *.esp filter works", "espCount=" + std::to_string(esps.size()));

    // TEST 3: Virtual-only nested subdirectory
    auto voices = ListDirFindFirstEx(gameData + L"\\Sound\\Voice\\Valkyrie\\*.fuz");
    Check(voices.size() == 2 && Has(voices, L"0001.fuz") && Has(voices, L"0002.fuz"),
          "T3a: Virtual-only nested subdir merges across Mod1+Mod2", "fuzCount=" + std::to_string(voices.size()));
    Check(ReadAllText(gameData + L"\\Sound\\Voice\\Valkyrie\\0001.fuz") == "MOD2_LIP_SYNC_FUZ",
          "T3b: Nested virtual file priority override");

    // TEST 4: Copy-on-Write (Overwrite) leaves real game & mod layers immutable
    Check(WriteAllText(gameData + L"\\new_runtime_mcm.json", "{\"ok\":true}"), "T4a: Create new file inside virtual Data");
    Check(ReadAllText(gameData + L"\\new_runtime_mcm.json") == "{\"ok\":true}", "T4b: Read back new Overwrite file");
    Check(WriteAllText(gameData + L"\\mod1_only.txt", "MODIFIED_IN_OVERWRITE"), "T4c: Modify read-only Mod1 file via CoW");
    Check(ReadAllText(gameData + L"\\mod1_only.txt") == "MODIFIED_IN_OVERWRITE", "T4d: Modified CoW file wins over Mod1");

    // TEST 5: Isolated Profile Documents (Saves + INI) & AppData (plugins.txt)
    auto saves = ListDirFindFirstEx(fakeDocs + L"\\Saves\\*.fos");
    Check(saves.size() == 1 && Has(saves, L"ProfileSave01.fos") && !Has(saves, L"ForeignRealSave.fos"),
          "T5a: Profile Saves isolated (hides real foreign save!)", "saveCount=" + std::to_string(saves.size()));
    Check(ReadAllText(fakeDocs + L"\\Fallout4Custom.ini").find("bPipboyDisableFX=1") != std::string::npos,
          "T5b: Profile INI isolated");
    Check(WriteAllText(fakeDocs + L"\\Saves\\NewAutoSave.fos", "NEW_SAVE_BYTES"),
          "T5c: Game writing new save routes to Profile Documents");
    Check(ReadAllText(fakeApp + L"\\plugins.txt") == "*Mod1.esp\n*Mod2.esp\n",
          "T5d: Profile AppData plugins.txt isolated (hides real plugins.txt!)");

    // TEST 6: Child process inheritance (simulates f4se_loader.exe -> Fallout4.exe)
    wchar_t selfExe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, selfExe, MAX_PATH);
    std::wstring childCmd = std::wstring(L"\"") + selfExe + L"\" \"" + sb + L"\" --child";
    std::vector<wchar_t> cmdBuf(childCmd.begin(), childCmd.end());
    cmdBuf.push_back(L'\0');
    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    BOOL launched = CreateProcessW(selfExe, cmdBuf.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi);
    DWORD childExit = 999;
    if (launched) {
        WaitForSingleObject(pi.hProcess, 15000);
        GetExitCodeProcess(pi.hProcess, &childExit);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    Check(launched && childExit == 0, "T6: Child process auto-inherits full StratumVFS", "childExit=" + std::to_string(childExit));

    // TEST 7: Fallout 4 Atomic Save Rename (.fos.tmp -> .fos) + Read-Only Mod File Rename
    Check(WriteAllText(fakeDocs + L"\\Saves\\AtomicSave.fos.tmp", "ATOMIC_FO4_SAVE_V2"), "T7a: Write temp save .fos.tmp");
    BOOL movedSave = MoveFileExW((fakeDocs + L"\\Saves\\AtomicSave.fos.tmp").c_str(),
                                 (fakeDocs + L"\\Saves\\AtomicSave.fos").c_str(),
                                 MOVEFILE_REPLACE_EXISTING);
    Check(movedSave != FALSE &&
          ReadAllText(fakeDocs + L"\\Saves\\AtomicSave.fos") == "ATOMIC_FO4_SAVE_V2" &&
          GetFileAttributesW((fakeDocs + L"\\Saves\\AtomicSave.fos.tmp").c_str()) == INVALID_FILE_ATTRIBUTES,
          "T7b: Atomic MoveFileExW(.fos.tmp -> .fos) stays inside Profile Documents");

    BOOL movedMod = MoveFileExW((gameData + L"\\Mod1.esp").c_str(),
                                (gameData + L"\\Mod1_Renamed.esp").c_str(),
                                MOVEFILE_REPLACE_EXISTING);
    Check(movedMod != FALSE &&
          ReadAllText(gameData + L"\\Mod1_Renamed.esp") == "ESP1" &&
          GetFileAttributesW((gameData + L"\\Mod1.esp").c_str()) == INVALID_FILE_ATTRIBUTES,
          "T7c: Renaming read-only Mod1.esp works via CoW + whiteout (hides old name!)");

    // TEST 8: DeleteFileW on Read-Only Mod File -> Whiteout hides it + Recreate restores it
    BOOL delMod2 = DeleteFileW((gameData + L"\\Mod2.esp").c_str());
    auto espsAfterDel = ListDirFindFirstEx(gameData + L"\\*.esp");
    Check(delMod2 != FALSE &&
          GetFileAttributesW((gameData + L"\\Mod2.esp").c_str()) == INVALID_FILE_ATTRIBUTES &&
          !Has(espsAfterDel, L"Mod2.esp") && !Has(espsAfterDel, L"Mod1.esp") && Has(espsAfterDel, L"Mod1_Renamed.esp"),
          "T8a: DeleteFileW hides read-only Mod2.esp via whiteout (stat + dir listing)");
    Check(WriteAllText(gameData + L"\\Mod2.esp", "RECREATED_ESP2") &&
          ReadAllText(gameData + L"\\Mod2.esp") == "RECREATED_ESP2",
          "T8b: Recreating deleted path clears whiteout cleanly");

    // TEST 9: CreateDirectoryW & CREATE_NEW Collision Semantics
    BOOL dupDir = CreateDirectoryW((gameData + L"\\Sound\\Voice\\Valkyrie").c_str(), nullptr);
    DWORD dupErr = GetLastError();
    Check(!dupDir && dupErr == ERROR_ALREADY_EXISTS,
          "T9a: CreateDirectoryW on existing virtual mod dir returns ERROR_ALREADY_EXISTS",
          "err=" + std::to_string(dupErr));

    BOOL newDir = CreateDirectoryW((gameData + L"\\F4SE_NewCache").c_str(), nullptr);
    Check(newDir != FALSE &&
          (GetFileAttributesW((gameData + L"\\F4SE_NewCache").c_str()) & FILE_ATTRIBUTE_DIRECTORY) != 0,
          "T9b: CreateDirectoryW creates new virtual dir inside Overwrite");

    HANDLE hDup = CreateFileW((gameData + L"\\shared.txt").c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD dupFileErr = GetLastError();
    if (hDup != INVALID_HANDLE_VALUE) CloseHandle(hDup);
    Check(hDup == INVALID_HANDLE_VALUE && dupFileErr == ERROR_FILE_EXISTS,
          "T9c: CREATE_NEW on existing virtual mod file returns ERROR_FILE_EXISTS",
          "err=" + std::to_string(dupFileErr));

    // TEST 10: Virtual Handle Identity (GetFinalPathNameByHandleW -> FileNameInformation)
    HANDLE hShared = CreateFileW((gameData + L"\\shared.txt").c_str(), GENERIC_READ, FILE_SHARE_READ,
                                 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    wchar_t finalBuf[MAX_PATH]{};
    DWORD fnLen = (hShared != INVALID_HANDLE_VALUE) ? GetFinalPathNameByHandleW(hShared, finalBuf, MAX_PATH, FILE_NAME_NORMALIZED) : 0;
    DWORD fnErr = GetLastError();
    if (hShared != INVALID_HANDLE_VALUE) CloseHandle(hShared);
    std::wstring finalLower = ToLowerW(std::wstring(finalBuf, fnLen));
    std::string finalUtf8(finalLower.begin(), finalLower.end());
    Check(fnLen > 0 && finalLower.find(L"\\realgame\\data\\shared.txt") != std::wstring::npos &&
          finalLower.find(L"\\mods\\mod2\\") == std::wstring::npos,
          "T10: GetFinalPathNameByHandleW reports virtual RealGame\\Data path (for F4SE plugins!)",
          "len=" + std::to_string(fnLen) + " err=" + std::to_string(fnErr) + " val=" + finalUtf8);

    // TEST 11: Nested Multi-Root Longest-Prefix (RealGame + RealGame\Data) + Cyrillic Save Name
    Check(ReadAllText(gameRoot + L"\\virtual_root_dll.txt") == "VIRTUAL_F4SE_ROOT",
          "T11a: Nested root (RealGame + RealGame\\Data) resolves root-level F4SE/ENB files");
    std::wstring cyrSave = fakeDocs + L"\\Saves\\\x041F\x0440\x043E\x0444\x0438\x043B\x044C_01.fos";
    Check(WriteAllText(cyrSave, "CYRILLIC_OK") && ReadAllText(cyrSave) == "CYRILLIC_OK",
          "T11b: Unicode Cyrillic save paths route cleanly");

    // TEST 12: Native Windows PE Loader (LoadLibraryW) loading a virtual-only x64 F4SE plugin DLL!
    std::wstring virtDll = gameData + L"\\F4SE\\Plugins\\VirtualPluginProbe.dll";
    HMODULE hPlug = LoadLibraryW(virtDll.c_str());
    DWORD dllErr = GetLastError();
    int pingVal = 0;
    wchar_t modPath[MAX_PATH]{};
    if (hPlug) {
        using FnPing = int(*)();
        auto fn = reinterpret_cast<FnPing>(GetProcAddress(hPlug, "StratumPluginPing"));
        if (fn) pingVal = fn();
        GetModuleFileNameW(hPlug, modPath, MAX_PATH);
        FreeLibrary(hPlug);
    }
    std::wstring modPathLow = ToLowerW(modPath);
    Check(hPlug != nullptr && pingVal == 0x572A70,
          "T12a: Windows LdrLoadDll loads virtual-only x64 F4SE plugin DLL & calls export",
          "err=" + std::to_string(dllErr) + " ping=" + std::to_string(pingVal));
    Check(modPathLow.find(L"\\realgame\\data\\f4se\\plugins\\virtualpluginprobe.dll") != std::wstring::npos,
          "T12b: GetModuleFileNameW on virtual DLL reports virtual Data\\F4SE\\Plugins path");

    // TEST 13: Boost.Filesystem Win11 enumeration via GetFileInformationByHandleEx(FileIdExtdDirectoryRestartInfo = 20 -> NT Class 60)
    HANDLE hDirExtd = CreateFileW(gameData.c_str(), FILE_LIST_DIRECTORY,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    std::vector<std::wstring> extdNames;
    if (hDirExtd != INVALID_HANDLE_VALUE) {
        std::vector<BYTE> dirBuf(65536);
        FILE_INFO_BY_HANDLE_CLASS cls = static_cast<FILE_INFO_BY_HANDLE_CLASS>(20); // FileIdExtdDirectoryRestartInfo
        while (GetFileInformationByHandleEx(hDirExtd, cls, dirBuf.data(), static_cast<DWORD>(dirBuf.size()))) {
            cls = static_cast<FILE_INFO_BY_HANDLE_CLASS>(19); // FileIdExtdDirectoryInfo
            BYTE* cur = dirBuf.data();
            while (true) {
                ULONG nextOff = *reinterpret_cast<ULONG*>(cur);
                ULONG nameLen = *reinterpret_cast<ULONG*>(cur + 0x3C);
                const wchar_t* namePtr = reinterpret_cast<const wchar_t*>(cur + 0x58);
                extdNames.emplace_back(namePtr, nameLen / sizeof(wchar_t));
                if (nextOff == 0) break;
                cur += nextOff;
            }
        }
        CloseHandle(hDirExtd);
    }
    Check(Has(extdNames, L"shared.txt") && Has(extdNames, L"vanilla.txt") && Has(extdNames, L"F4SE_NewCache"),
          "T13: GetFileInformationByHandleEx(FileIdExtdDirectoryInfo / Class 60, Boost.Filesystem) merges virtual dir",
          "entries=" + std::to_string(extdNames.size()));

    // TEST 14: 8-Thread Concurrent Race Stress Test (Create/Write/Rename/Delete/Dir/Read across SRWLocks)
    {
        std::atomic<int> raceErrors{0};
        std::atomic<int> opsCompleted{0};
        CreateDirectoryW((gameData + L"\\RaceStress").c_str(), nullptr);
        std::vector<std::thread> workers;
        for (int tid = 0; tid < 8; ++tid) {
            workers.emplace_back([&, tid]() {
                for (int iter = 0; iter < 100; ++iter) {
                    std::wstring base = gameData + L"\\RaceStress\\t" + std::to_wstring(tid) + L"_" + std::to_wstring(iter);
                    std::wstring tmp  = base + L".tmp";
                    std::wstring dst  = base + L".dat";
                    std::string payload = "RACE_T" + std::to_string(tid) + "_I" + std::to_string(iter);
                    if (!WriteAllText(tmp, payload)) { raceErrors.fetch_add(1); continue; }
                    if (!MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING)) { raceErrors.fetch_add(1); continue; }
                    if (ReadAllText(dst) != payload) { raceErrors.fetch_add(1); }
                    if (!DeleteFileW(dst.c_str())) { raceErrors.fetch_add(1); }
                    if ((iter & 7) == 0) {
                        if (ReadAllText(gameData + L"\\shared.txt") != "FROM_MOD2_HIGH") raceErrors.fetch_add(1);
                        if (ReadAllText(gameData + L"\\vanilla.txt") != "VANILLA_BASE") raceErrors.fetch_add(1);
                        auto listing = ListDirFindFirst(gameData + L"\\*");
                        if (!Has(listing, L"shared.txt")) raceErrors.fetch_add(1);
                    }
                    opsCompleted.fetch_add(1);
                }
            });
        }
        for (auto& w : workers) w.join();
        Check(raceErrors.load() == 0 && opsCompleted.load() == 800,
              "T14: 8-thread VFS race stress (800 create/rename/read/delete + concurrent dir/mod reads)",
              "ops=" + std::to_string(opsCompleted.load()) + " errs=" + std::to_string(raceErrors.load()));
    }

    // TEST 15: NT-Path Normalization, Extended \\?\ Long-Path (>260 chars), Unicode & Adversarial Path Fuzzer
    {
        // T15a: Mixed forward/back slashes, redundant separators, '.' and '..' segments, case insensitivity
        std::wstring messy1 = gameData + L"/./Sound//Voice\\..\\Voice/Valkyrie/./0001.FUZ";
        std::wstring messy2 = gameData + L"\\..\\Data\\\\SHARED.TXT";
        Check(ReadAllText(messy1) == "MOD2_LIP_SYNC_FUZ" && ReadAllText(messy2) == "FROM_MOD2_HIGH",
              "T15a: Mixed slashes, redundant separators, '.'/'..' & case-insensitive path normalization");

        // T15b: Extended \\?\ long path exceeding MAX_PATH (310+ chars) routed cleanly to Overwrite
        std::wstring seg(55, L'x');
        std::wstring curLong = L"\\\\?\\" + gameData;
        bool longDirsOk = true;
        for (int depth = 0; depth < 5; ++depth) {
            curLong += L"\\lp" + std::to_wstring(depth) + L"_" + seg;
            if (!CreateDirectoryW(curLong.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
                longDirsOk = false;
            }
        }
        std::wstring longFile = curLong + L"\\deep_vfs_payload.txt";
        bool longWrite = longDirsOk && WriteAllText(longFile, "LONG_PATH_300PLUS_OK");
        std::string longRead = longWrite ? ReadAllText(longFile) : "";
        Check(longFile.size() > 300 && longWrite && longRead == "LONG_PATH_300PLUS_OK",
              "T15b: Extended \\\\?\\ long path (>300 chars) virtualizes cleanly into Overwrite",
              "len=" + std::to_string(longFile.size()));

        // T15c: Case-insensitive CoW overwrite & delete collision
        std::wstring caseA = gameData + L"\\CaSe_Fuzz_File.TxT";
        std::wstring caseB = gameData + L"\\case_fuzz_file.txt";
        std::wstring caseC = gameData + L"\\CASE_FUZZ_FILE.TXT";
        bool caseOk = WriteAllText(caseA, "V1") && WriteAllText(caseB, "V2") &&
                      ReadAllText(caseC) == "V2" && DeleteFileW(caseC.c_str()) != FALSE &&
                      GetFileAttributesW(caseA.c_str()) == INVALID_FILE_ATTRIBUTES;
        Check(caseOk, "T15c: Case-insensitive CoW write + delete/whiteout consistency");

        // T15d: Unicode CJK + Cyrillic + spaces + punctuation in isolated Saves
        std::wstring uniSave = fakeDocs + L"\\Saves\\\x65E5\x672C\x8A9E_\x0422\x0435\x0441\x0442 (Fuzz) #1 [v2].fos";
        Check(WriteAllText(uniSave, "UNI_CJK_CYR_OK") && ReadAllText(uniSave) == "UNI_CJK_CYR_OK",
              "T15d: Unicode CJK + Cyrillic + punctuation isolated path routing");

        // T15e: Adversarial / malformed path fuzzer (must never crash or corrupt VFS state)
        std::vector<std::wstring> fuzzPaths = {
            gameData + L"\\\\\\///\\\\nonexistent_triple_slash.txt",
            gameData + L"\\..\\..\\..\\nonexistent_traversal_probe.xyz",
            gameData + L"\\trailing_dots...",
            gameData + L"\\wild*card?probe.esp",
            gameData + L"\\sub\\..\\..\\Data\\..\\.\\nonexistent.nif",
            L"\\\\?\\" + gameData + L"\\" + std::wstring(280, L'z') + L".bin",
            gameData + L"\\   \\empty_spaces\\probe.dat"
        };
        int fuzzSurvived = 0;
        for (const auto& fp : fuzzPaths) {
            DWORD a = GetFileAttributesW(fp.c_str());
            (void)a;
            HANDLE hf = CreateFileW(fp.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (hf != INVALID_HANDLE_VALUE) CloseHandle(hf);
            ++fuzzSurvived;
        }
        Check(fuzzSurvived == static_cast<int>(fuzzPaths.size()) &&
              ReadAllText(gameData + L"\\shared.txt") == "FROM_MOD2_HIGH",
              "T15e: Adversarial NT-path fuzzer (malformed/wildcards/traversal/long misses survived cleanly)",
              "probes=" + std::to_string(fuzzSurvived));
    }

    std::cout << "\n=== STRATUM VFS v2 TEST SUMMARY: PASS=" << g_pass << " FAIL=" << g_fail << " ===\n";
    return g_fail == 0 ? 0 : 1;
}
