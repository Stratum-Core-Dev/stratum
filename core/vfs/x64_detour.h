#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>

namespace stratum {

struct HookSlot {
    uint8_t* target = nullptr;
    uint8_t* trampoline = nullptr;
    uint8_t* trampPage = nullptr;
    size_t   trampPageSize = 0;
    uint8_t  origBytes[32]{};
    size_t   patchLen = 0;
    bool     active = false;
};

class X64DetourEngine {
public:
    bool Init();
    bool InstallNtStubHook(void* targetFn, void* detourFn, void** outOriginal);
    bool InstallGeneralHook(void* targetFn, void* detourFn, void** outOriginal);
    void UninstallAll();

private:
    HookSlot m_slots[32]{};
    size_t   m_slotCount = 0;

    // Strict W^X page lifecycle: allocate PAGE_READWRITE, populate, then seal to PAGE_EXECUTE_READ (0 RWX pages!).
    static uint8_t* AllocTrampolinePageRW(void* nearAddr, size_t& outPageSize);
    static bool     SealTrampolinePageRX(uint8_t* page, size_t pageSize, size_t codeLen);
    bool            InstallChainJumpHook(uint8_t* src, void* chainTarget, void* detourFn, size_t patchLen, void** outOriginal);
    static void     WriteAbsJmp14(uint8_t* dst, void* target);
    static size_t   DecodeX64InsnLen(const uint8_t* p, bool* hasRipRel, size_t* ripDispOffset);
};

} // namespace stratum
