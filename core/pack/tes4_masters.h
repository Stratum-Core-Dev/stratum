#pragma once
#include "pack_crypto.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace stratum::pack {

// Clean-room Bethesda TES4 binary plugin header parser (.esp / .esm / .esl).
// Reads only the TES4 header + MAST subrecords (typically < 4 KB) in microseconds.
inline bool ExtractTes4Masters(const std::wstring& pluginPath, std::vector<std::string>& outMasters, uint32_t* outFlags = nullptr) {
    outMasters.clear();
    if (outFlags) *outFlags = 0;
    std::wstring lp = ToLongPathW(pluginPath);
    HANDLE h = CreateFileW(lp.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    uint8_t hdr[28]{};
    DWORD rd = 0;
    if (!ReadFile(h, hdr, sizeof(hdr), &rd, nullptr) || rd < 24) {
        CloseHandle(h);
        return false;
    }
    if (std::memcmp(hdr, "TES4", 4) != 0) {
        CloseHandle(h);
        return false;
    }

    if (outFlags) {
        uint32_t fl = 0;
        std::memcpy(&fl, hdr + 8, 4);
        *outFlags = fl;
    }

    uint32_t dataSize = 0;
    std::memcpy(&dataSize, hdr + 4, 4);
    if (dataSize == 0 || dataSize > 4u * 1024u * 1024u) {
        CloseHandle(h);
        return true; // valid TES4 with no subrecords or huge anomalous header
    }

    // Standard Fallout 4 / Skyrim / FNV / FO3 TES4 header is 24 bytes (followed by "HEDR"); Oblivion is 20 bytes.
    size_t headerLen = 24;
    if (rd >= 28 && std::memcmp(hdr + 24, "HEDR", 4) == 0) {
        headerLen = 24;
    } else if (rd >= 24 && std::memcmp(hdr + 20, "HEDR", 4) == 0) {
        headerLen = 20;
    }

    LARGE_INTEGER seekPos{};
    seekPos.QuadPart = static_cast<LONGLONG>(headerLen);
    if (!SetFilePointerEx(h, seekPos, nullptr, FILE_BEGIN)) {
        CloseHandle(h);
        return false;
    }

    std::vector<uint8_t> payload(dataSize);
    DWORD total = 0;
    while (total < dataSize) {
        DWORD chunk = 0;
        if (!ReadFile(h, payload.data() + total, dataSize - total, &chunk, nullptr) || chunk == 0) break;
        total += chunk;
    }
    CloseHandle(h);
    payload.resize(total);

    size_t pos = 0;
    uint32_t nextExtSize = 0;
    while (pos + 6 <= payload.size()) {
        char sig[4];
        std::memcpy(sig, payload.data() + pos, 4);
        uint16_t sz16 = 0;
        std::memcpy(&sz16, payload.data() + pos + 4, 2);
        pos += 6;

        uint32_t subSize = (nextExtSize != 0) ? nextExtSize : static_cast<uint32_t>(sz16);
        nextExtSize = 0;

        if (pos + subSize > payload.size()) break;

        if (std::memcmp(sig, "XXXX", 4) == 0 && subSize == 4) {
            std::memcpy(&nextExtSize, payload.data() + pos, 4);
            pos += 4;
            continue;
        }

        if (std::memcmp(sig, "MAST", 4) == 0 && subSize > 0) {
            const char* p = reinterpret_cast<const char*>(payload.data() + pos);
            size_t len = 0;
            while (len < subSize && p[len] != '\0') ++len;
            if (len > 0) {
                outMasters.emplace_back(p, len);
            }
        }
        pos += subSize;
    }
    return true;
}

// Ultra-fast 12-byte TES4 record header flag read (0x0001=ESM Master, 0x0200=ESL Light, 0x0400=Medium Master).
inline bool ReadTes4HeaderFlags(const std::wstring& pluginPath, uint32_t& outFlags) {
    outFlags = 0;
    std::wstring lp = ToLongPathW(pluginPath);
    HANDLE h = CreateFileW(lp.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    uint8_t hdr[12]{};
    DWORD rd = 0;
    bool ok = ReadFile(h, hdr, sizeof(hdr), &rd, nullptr) && rd == 12 && std::memcmp(hdr, "TES4", 4) == 0;
    CloseHandle(h);
    if (!ok) return false;
    std::memcpy(&outFlags, hdr + 8, 4);
    return true;
}

inline bool IsBethesdaPluginExt(const std::string& lowerPath) {
    return lowerPath.ends_with(".esp") || lowerPath.ends_with(".esm") || lowerPath.ends_with(".esl");
}

} // namespace stratum::pack
