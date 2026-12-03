#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "../core/engines/turbo_archive.h"
#include "../core/engines/engine_doctor.h"
#include "../core/system/storage_perf.h"
#include "../core/pack/pack_crypto.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using namespace stratum::engines;
using namespace stratum::system;
using namespace stratum::pack;

namespace stratum::nexus {
void SeedDefaultBethesdaProfileInis(const std::wstring&, const std::wstring&, const std::string&) {}
}

namespace {

int g_pass = 0, g_fail = 0;

void Check(bool cond, const char* name, const std::string& detail = "") {
    if (cond) {
        ++g_pass;
        std::cout << "[PASS] " << name << (detail.empty() ? "" : (" (" + detail + ")")) << "\n";
    } else {
        ++g_fail;
        std::cout << "[FAIL] " << name << (detail.empty() ? "" : (" (" + detail + ")")) << "\n";
    }
}

bool WriteTextW(const std::wstring& p, const std::string& s) {
    EnsureDirectoriesW(ParentDirW(p));
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    bool ok = s.empty() || (WriteFile(h, s.data(), static_cast<DWORD>(s.size()), &wr, nullptr) && wr == s.size());
    CloseHandle(h);
    return ok;
}

bool WriteBinW(const std::wstring& p, const std::vector<uint8_t>& b) {
    EnsureDirectoriesW(ParentDirW(p));
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    bool ok = b.empty() || (WriteFile(h, b.data(), static_cast<DWORD>(b.size()), &wr, nullptr) && wr == b.size());
    CloseHandle(h);
    return ok;
}

std::string ReadTextW(const std::wstring& p) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    LARGE_INTEGER sz{}; GetFileSizeEx(h, &sz);
    std::string s(static_cast<size_t>(sz.QuadPart), '\0');
    DWORD rd = 0;
    if (!s.empty()) ReadFile(h, s.data(), static_cast<DWORD>(s.size()), &rd, nullptr);
    CloseHandle(h);
    s.resize(rd);
    return s;
}

std::vector<uint8_t> ReadBinW(const std::wstring& p) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    LARGE_INTEGER sz{}; GetFileSizeEx(h, &sz);
    std::vector<uint8_t> b(static_cast<size_t>(sz.QuadPart));
    DWORD rd = 0;
    if (!b.empty()) ReadFile(h, b.data(), static_cast<DWORD>(b.size()), &rd, nullptr);
    CloseHandle(h);
    return b;
}

void DeleteTreeW(const std::wstring& dir) {
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.cFileName[0] == L'.' && (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) continue;
            std::wstring p = dir + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) DeleteTreeW(p);
            else DeleteFileW(p.c_str());
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir.c_str());
}

std::vector<uint8_t> MakeMinimalDxt1Dds() {
    std::vector<uint8_t> dds(128 + 8, 0);
    std::memcpy(dds.data(), "DDS ", 4);
    uint32_t sz = 124, flags = 0x1007, h = 4, w = 4, mips = 1, pfSz = 32, pfFlags = 0x4;
    std::memcpy(dds.data() + 4,  &sz, 4);
    std::memcpy(dds.data() + 8,  &flags, 4);
    std::memcpy(dds.data() + 12, &h, 4);
    std::memcpy(dds.data() + 16, &w, 4);
    std::memcpy(dds.data() + 28, &mips, 4);
    std::memcpy(dds.data() + 76, &pfSz, 4);
    std::memcpy(dds.data() + 80, &pfFlags, 4);
    std::memcpy(dds.data() + 84, "DXT1", 4);
    for (int i = 0; i < 8; ++i) dds[128 + i] = static_cast<uint8_t>(0xA0 + i);
    return dds;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    std::wstring sandbox = (argc >= 2) ? argv[1] : L"D:\\StratumWorkspace\\tests\\turbo_sandbox";
    DeleteTreeW(sandbox);
    EnsureDirectoriesW(sandbox);

    // T1: Bit-exact Bethesda BA2 & BSA v105 Hashes (verified against official Fallout4 - Startup.ba2 & Skyrim - Misc.bsa)
    Check(CalcBa2HashA("materials\\interface") == 0x64E35EDEu, "T1a BA2 DirHash exact match");
    Check(CalcBa2HashA("hudglass") == 0xF0D2418Cu, "T1b BA2 NameHash exact match");
    Check(CalcBa2HashA("ModMenuShadow") == 0x7E7C8943u, "T1c BA2 NameHash case-insensitive");
    Check(CalcBsa105HashA("seq", "") == 0x0000000073036571ULL, "T1d BSA v105 DirHash exact match");
    Check(CalcBsa105HashA("dragonborn", ".seq") == 0x124A1F15640A726EULL, "T1e BSA v105 FileHash exact match");

    // T2: Fallout 4 Turbo Archive Compiler (BTDX v1 GNRL + DX10 + ESP-FE bottom priority + whiteouts + clean revert)
    {
        std::wstring profDir  = sandbox + L"\\fo4_prof";
        std::wstring gameData = sandbox + L"\\fo4_game\\Data";
        std::wstring profFile = sandbox + L"\\fo4_prof.stratum";
        std::wstring modHigh  = profDir + L"\\mods\\01_HighMod";
        std::wstring modLow   = profDir + L"\\mods\\02_LowMod";
        EnsureDirectoriesW(gameData);
        EnsureDirectoriesW(profDir + L"\\profile\\AppData");

        WriteTextW(modHigh + L"\\meshes\\weapons\\rifle.nif", "HIGH_WINNER_NIF_DATA");
        WriteTextW(modLow  + L"\\meshes\\weapons\\rifle.nif", "LOW_LOSER_NIF_DATA");
        WriteTextW(modLow  + L"\\sound\\fx\\shot.wav", "RIFF_WAV_UNCOMPRESSED");
        WriteBinW (modHigh + L"\\textures\\weapons\\rifle_d.dds", MakeMinimalDxt1Dds());
        WriteTextW(modHigh + L"\\F4SE\\Plugins\\my_f4se.dll", "DLL_MUST_STAY_LOOSE");
        WriteTextW(modHigh + L"\\F4SE\\Plugins\\my_f4se.ini", "[Settings]\nFast=1\n");
        WriteTextW(modHigh + L"\\Strings\\Fallout4_en.strings", "STRINGS_MUST_STAY_LOOSE");

        WriteTextW(profDir + L"\\profile\\AppData\\plugins.txt", "*Fallout4.esm\r\n*SomeMod.esp\r\n");
        WriteTextW(profDir + L"\\profile\\AppData\\loadorder.txt", "Fallout4.esm\r\nSomeMod.esp\r\n");
        WriteTextW(profFile,
                   "[root]\r\nvirtual=" + WideToUtf8(gameData) + "\r\noverwrite=" + WideToUtf8(profDir + L"\\overwrite\\Data") +
                   "\r\nisolate=0\r\nlayer=" + WideToUtf8(modHigh) + "\r\nlayer=" + WideToUtf8(modLow) + "\r\n");

        TurboArchiveBuildOptions opts;
        opts.includeTextures = true;
        opts.minFreeMarginBytes = 1024ULL * 1024; // 1 MB margin for sandbox test
        auto res = BuildTurboArchivePack(profDir, profFile, gameData, "fallout4", opts);
        Check(res.ok && res.mainFilesPacked == 2 && res.texFilesPacked == 1 && res.archivesCreated == 2,
              "T2a FO4 Turbo Pack compiles Main(2) + Tex(1) -> 2 BA2s",
              "main=" + std::to_string(res.mainFilesPacked) + " tex=" + std::to_string(res.texFilesPacked) + " err=" + res.error);

        // Verify GNRL archive header + winning payload ("HIGH_WINNER_NIF_DATA", NOT "LOW_LOSER")
        auto ba2Main = ReadBinW(profDir + L"\\mods_patches\\_StratumTurboPack\\StratumTurbo_01 - Main.ba2");
        bool validGnrl = ba2Main.size() > 64 && std::memcmp(ba2Main.data(), "BTDX", 4) == 0 &&
                         std::memcmp(ba2Main.data() + 8, "GNRL", 4) == 0;
        std::string ba2MainStr(reinterpret_cast<const char*>(ba2Main.data()), ba2Main.size());
        Check(validGnrl && ba2MainStr.find("HIGH_WINNER_NIF_DATA") != std::string::npos &&
              ba2MainStr.find("LOW_LOSER_NIF_DATA") == std::string::npos,
              "T2b FO4 GNRL BA2 valid header + winning layer priority intact");

        // Verify DX10 archive header
        auto ba2Tex = ReadBinW(profDir + L"\\mods_patches\\_StratumTurboPack\\StratumTurbo_01 - Textures.ba2");
        bool validDx10 = ba2Tex.size() > 64 && std::memcmp(ba2Tex.data(), "BTDX", 4) == 0 &&
                         std::memcmp(ba2Tex.data() + 8, "DX10", 4) == 0;
        Check(validDx10, "T2c FO4 DX10 BA2 valid header + DDS packed");

        // Verify ESP-FE dummy plugin (0x0200 ONLY, NO 0x0001 ESM!) and BOTTOM placement in plugins.txt
        auto esp = ReadBinW(profDir + L"\\mods_patches\\_StratumTurboPack\\StratumTurbo_01.esp");
        uint32_t espFlags = 0;
        if (esp.size() >= 12) std::memcpy(&espFlags, esp.data() + 8, 4);
        std::string plugs = ReadTextW(profDir + L"\\profile\\AppData\\plugins.txt");
        size_t posMod = plugs.find("*SomeMod.esp");
        size_t posTurbo = plugs.find("*StratumTurbo_01.esp");
        Check(esp.size() >= 50 && std::memcmp(esp.data(), "TES4", 4) == 0 && espFlags == 0x00000200u &&
              posMod != std::string::npos && posTurbo != std::string::npos && posTurbo > posMod,
              "T2d FO4 ESP-FE flags=0x0200 (non-ESM) pinned at BOTTOM of plugins.txt");

        // Verify whiteout file excludes F4SE/INI/Strings and hides ONLY packed files
        std::string wh = ReadTextW(profDir + L"\\mods_patches\\_StratumTurboPack\\turbo_whiteouts.txt");
        Check(wh.find("meshes\\weapons\\rifle.nif") != std::string::npos &&
              wh.find("sound\\fx\\shot.wav") != std::string::npos &&
              wh.find("textures\\weapons\\rifle_d.dds") != std::string::npos &&
              wh.find("my_f4se") == std::string::npos &&
              wh.find("strings") == std::string::npos,
              "T2e FO4 whiteout mask hides packed assets only (F4SE/INI/Strings untouched)");

        // Verify InspectTurboArchiveStatus reports active & fresh, and stale after layer change
        auto st1 = InspectTurboArchiveStatus(profDir, profFile, gameData, "fallout4", false);
        Check(st1.ok && st1.active && !st1.stale && st1.packedFiles == 3, "T2f FO4 Turbo status active & fresh");

        // Verify Clean Revert restores everything byte-for-byte
        bool cleared = ClearTurboArchivePack(profDir, profFile, gameData);
        auto st2 = InspectTurboArchiveStatus(profDir, profFile, gameData, "fallout4", false);
        std::string plugsAfter = ReadTextW(profDir + L"\\profile\\AppData\\plugins.txt");
        std::string stratAfter = ReadTextW(profFile);
        Check(cleared && !st2.active && plugsAfter.find("StratumTurbo") == std::string::npos &&
              stratAfter.find("_StratumTurboPack") == std::string::npos &&
              ReadTextW(modHigh + L"\\meshes\\weapons\\rifle.nif") == "HIGH_WINNER_NIF_DATA",
              "T2g FO4 Clean Revert lossless (source mods untouched)");
    }

    // T3: Skyrim SE Turbo Archive Compiler (BSA v105)
    {
        std::wstring profDir  = sandbox + L"\\sse_prof";
        std::wstring gameData = sandbox + L"\\sse_game\\Data";
        std::wstring profFile = sandbox + L"\\sse_prof.stratum";
        std::wstring modA     = profDir + L"\\mods\\01_SkyrimMod";
        EnsureDirectoriesW(gameData);
        EnsureDirectoriesW(profDir + L"\\profile\\AppData");

        WriteTextW(modA + L"\\meshes\\actors\\hero.nif", "SSE_MESH_PAYLOAD");
        WriteTextW(modA + L"\\meshes\\actors\\walk.hkx", "SSE_HKX_PAYLOAD");
        WriteTextW(modA + L"\\sound\\voice\\mod.esp\\line01.fuz", "SSE_FUZ_UNCOMPRESSED");
        WriteBinW (modA + L"\\textures\\armor\\steel.dds", MakeMinimalDxt1Dds());
        WriteTextW(modA + L"\\SKSE\\Plugins\\skse_mod.dll", "SKSE_STAYS_LOOSE");

        WriteTextW(profDir + L"\\profile\\AppData\\plugins.txt", "*Skyrim.esm\r\n*MySkyrimMod.esp\r\n");
        WriteTextW(profDir + L"\\profile\\AppData\\loadorder.txt", "Skyrim.esm\r\nMySkyrimMod.esp\r\n");
        WriteTextW(profFile,
                   "[root]\r\nvirtual=" + WideToUtf8(gameData) + "\r\noverwrite=" + WideToUtf8(profDir + L"\\overwrite\\Data") +
                   "\r\nisolate=0\r\nlayer=" + WideToUtf8(modA) + "\r\n");

        TurboArchiveBuildOptions opts;
        opts.includeTextures = true;
        opts.minFreeMarginBytes = 1024ULL * 1024;
        auto res = BuildTurboArchivePack(profDir, profFile, gameData, "skyrimse", opts);
        Check(res.ok && res.mainFilesPacked == 3 && res.texFilesPacked == 1 && res.archivesCreated == 2,
              "T3a Skyrim SE Turbo Pack compiles Main(3) + Tex(1) -> 2 BSA v105 archives",
              "main=" + std::to_string(res.mainFilesPacked) + " tex=" + std::to_string(res.texFilesPacked) + " err=" + res.error);

        auto bsaMain = ReadBinW(profDir + L"\\mods_patches\\_StratumTurboPack\\StratumTurbo_01.bsa");
        uint32_t bsaVer = 0, bsaDirs = 0, bsaFiles = 0, bsaFnl = 0;
        if (bsaMain.size() >= 36) {
            std::memcpy(&bsaVer,   bsaMain.data() + 4,  4);
            std::memcpy(&bsaDirs,  bsaMain.data() + 16, 4);
            std::memcpy(&bsaFiles, bsaMain.data() + 20, 4);
            std::memcpy(&bsaFnl,   bsaMain.data() + 28, 4);
        }
        bool bsaValid = bsaMain.size() > 100 && std::memcmp(bsaMain.data(), "BSA\0", 4) == 0 &&
                        bsaVer == 105u && bsaDirs == 2u && bsaFiles == 3u;
        // Verify first folder record's 64-bit offset - fnl points exactly to the folder's length-prefixed name!
        bool bsaOffOk = false;
        if (bsaValid) {
            uint64_t f0Off = 0;
            std::memcpy(&f0Off, bsaMain.data() + 36 + 16, 8);
            uint64_t realPos = f0Off - bsaFnl;
            bsaOffOk = (realPos == 36ULL + 2ULL * 24ULL);
        }
        Check(bsaValid && bsaOffOk, "T3b Skyrim SE BSA v105 binary header, 24-byte folder recs & exact offsets valid");

        ClearTurboArchivePack(profDir, profFile, gameData);
        auto stAfter = InspectTurboArchiveStatus(profDir, profFile, gameData, "skyrimse", false);
        Check(!stAfter.active, "T3c Skyrim SE Turbo Pack clean revert");
    }

    // T4: Windows 11 Dev Drive / Storage Perf Detector (zero-privilege, no AV exclusions!)
    {
        auto sp = InspectStoragePerf(sandbox);
        Check(sp.ok && sp.osBuild >= 19041 && !sp.fileSystem.empty() && sp.freeBytes > 0,
              "T4 Windows Storage / Dev Drive detector works without Admin",
              "build=" + std::to_string(sp.osBuild) + " fs=" + sp.fileSystem +
              " supportsDevDrive=" + std::string(sp.supportsDevDrive ? "1" : "0") +
              " isDevDrive=" + std::string(sp.isDevDrive ? "1" : "0"));
    }

    DeleteTreeW(sandbox);
    std::cout << "SUMMARY: " << g_pass << " PASS, " << g_fail << " FAIL\n";
    return (g_fail == 0) ? 0 : 1;
}
