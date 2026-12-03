#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>

namespace {

std::string ReadSmall(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    char buf[4096];
    DWORD rd = 0;
    std::string out;
    if (ReadFile(h, buf, sizeof(buf), &rd, nullptr) && rd > 0) out.assign(buf, rd);
    CloseHandle(h);
    return out;
}

bool WriteSmall(const std::wstring& path, const std::string& data) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                           nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    BOOL ok = WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &wr, nullptr);
    CloseHandle(h);
    return ok && wr == data.size();
}

} // namespace

int wmain() {
    // Runs as child spawned & DLL-injected by REAL f4se_loader.exe!
    wchar_t docsRoot[MAX_PATH]{};
    wchar_t appRoot[MAX_PATH]{};
    GetEnvironmentVariableW(L"USERPROFILE", docsRoot, MAX_PATH);
    GetEnvironmentVariableW(L"LOCALAPPDATA", appRoot, MAX_PATH);

    std::wstring docsFo4 = std::wstring(docsRoot) + L"\\Documents\\My Games\\Fallout4";
    std::wstring appFo4  = std::wstring(appRoot)  + L"\\Fallout4";
    std::wstring gameData = L"D:\\SteamLibrary\\steamapps\\common\\Fallout 4\\Data";

    int pass = 0, fail = 0;
    std::string report;
    auto check = [&](bool ok, const char* name) {
        if (ok) { ++pass; report += std::string("[PASS] ") + name + "\n"; }
        else    { ++fail; report += std::string("[FAIL] ") + name + "\n"; }
    };

    // Pre-load Fallout 4's real msvcr110.dll + ucrtbase.dll BEFORE first file open (just like GFSDK_GodraysLib.x64.dll in Fallout4.exe!)
    HMODULE hMsvcr110 = LoadLibraryW(L"D:\\SteamLibrary\\steamapps\\common\\Fallout 4\\msvcr110.dll");
    HMODULE hUcrt     = LoadLibraryW(L"ucrtbase.dll");

    // 1. Real Fallout4.esm (~400 MB) accessible via StratumVFS merge
    DWORD esmAttr = GetFileAttributesW((gameData + L"\\Fallout4.esm").c_str());
    check(esmAttr != INVALID_FILE_ATTRIBUTES, "F1: Real Fallout4.esm visible inside virtualized Data");

    // 2. Virtual-only mod file visible in Data alongside real Fallout4.esm (triggers Hook_NtCreateFile -> deferred MaxStdIO!)
    check(ReadSmall(gameData + L"\\StratumLiveMod.esp") == "STRATUM_LIVE_ESP",
          "F2: Virtual-only StratumLiveMod.esp readable inside real Fallout 4\\Data");

    using FnGetMaxStdio = int (__cdecl*)();
    int ucrtMax = 0, msvcr110Max = 0;
    if (hUcrt) {
        if (auto fn = reinterpret_cast<FnGetMaxStdio>(GetProcAddress(hUcrt, "_getmaxstdio"))) ucrtMax = fn();
    }
    if (hMsvcr110) {
        if (auto fn = reinterpret_cast<FnGetMaxStdio>(GetProcAddress(hMsvcr110, "_getmaxstdio"))) msvcr110Max = fn();
    }
    check(ucrtMax >= 8192 && (!hMsvcr110 || msvcr110Max >= 2048),
          "F2b: Deferred MaxStdIO raised ucrtbase=8192 AND msvcr110=2048 without crashing f4se_loader!");

    // 3. StratumVFS_x64.dll auto-inherited from real f4se_loader.exe
    check(GetModuleHandleW(L"StratumVFS_x64.dll") != nullptr,
          "F3: StratumVFS_x64.dll auto-injected into child spawned by real f4se_loader.exe");

    // 4. Real f4se_loader.exe ALSO successfully injected its -altdll (StratumProbeF4SE.dll)
    HMODULE hF4se = GetModuleHandleW(L"StratumProbeF4SE.dll");
    check(hF4se != nullptr,
          "F4: Real f4se_loader.exe injected virtual-only StratumProbeF4SE.dll cleanly (coexists with StratumVFS!)");

    // 5. Isolated AppData plugins.txt hides real user plugins
    std::string plugins = ReadSmall(appFo4 + L"\\plugins.txt");
    check(plugins == "*StratumLiveMod.esp\n",
          "F5: Isolated AppData\\Local\\Fallout4\\plugins.txt active inside real child");

    // 6. Isolated Documents\My Games\Fallout4\F4SE\f4se_loader.log written by real f4se_loader.exe
    std::string loaderLog = ReadSmall(docsFo4 + L"\\F4SE\\f4se_loader.log");
    check(loaderLog.find("f4se loader") != std::string::npos,
          "F6: Real f4se_loader.exe wrote f4se_loader.log into isolated Profile Documents!");

    // 7. Write a simulated Fallout 4 atomic save (.fos.tmp -> .fos) inside isolated Profile Documents
    bool tmpOk = WriteSmall(docsFo4 + L"\\Saves\\StratumDryRun.fos.tmp", "FO4_DRYRUN_SAVE");
    bool mvOk = tmpOk && MoveFileExW((docsFo4 + L"\\Saves\\StratumDryRun.fos.tmp").c_str(),
                                     (docsFo4 + L"\\Saves\\StratumDryRun.fos").c_str(),
                                     MOVEFILE_REPLACE_EXISTING) != FALSE;
    check(mvOk && ReadSmall(docsFo4 + L"\\Saves\\StratumDryRun.fos") == "FO4_DRYRUN_SAVE",
          "F7: Simulated atomic Fallout 4 save (.fos.tmp -> .fos) routed to isolated Profile Documents");

    report += "SUMMARY: PASS=" + std::to_string(pass) + " FAIL=" + std::to_string(fail) + "\n";
    WriteSmall(docsFo4 + L"\\stratum_probe_report.txt", report);
    std::cout << report;
    return fail == 0 ? 0 : 1;
}
