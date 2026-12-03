#include "x64_detour.h"
#include <cstring>

namespace stratum {

bool X64DetourEngine::Init() {
    m_slotCount = 0;
    return true;
}

uint8_t* X64DetourEngine::AllocTrampolinePageRW(void* nearAddr, size_t& outPageSize) {
    outPageSize = 4096;
    if (nearAddr) {
        uintptr_t base = reinterpret_cast<uintptr_t>(nearAddr) & ~static_cast<uintptr_t>(0xFFFFULL);
        for (uintptr_t delta = 0x10000; delta < 0x7FF00000ULL; delta += 0x10000) {
            void* cand = nullptr;
            if (base > delta + 0x10000) {
                cand = VirtualAlloc(reinterpret_cast<void*>(base - delta), outPageSize,
                                    MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            }
            if (!cand) {
                cand = VirtualAlloc(reinterpret_cast<void*>(base + delta), outPageSize,
                                    MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            }
            if (cand) return static_cast<uint8_t*>(cand);
        }
        return nullptr;
    }
    return static_cast<uint8_t*>(
        VirtualAlloc(nullptr, outPageSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
}

bool X64DetourEngine::SealTrampolinePageRX(uint8_t* page, size_t pageSize, size_t codeLen) {
    if (!page || pageSize == 0) return false;
    DWORD oldProt = 0;
    if (!VirtualProtect(page, pageSize, PAGE_EXECUTE_READ, &oldProt)) return false;
    FlushInstructionCache(GetCurrentProcess(), page, codeLen ? codeLen : pageSize);
    return true;
}

void X64DetourEngine::WriteAbsJmp14(uint8_t* dst, void* target) {
    // FF 25 00 00 00 00 <uint64_t addr>
    dst[0] = 0xFF;
    dst[1] = 0x25;
    dst[2] = 0x00;
    dst[3] = 0x00;
    dst[4] = 0x00;
    dst[5] = 0x00;
    uint64_t addr = reinterpret_cast<uint64_t>(target);
    std::memcpy(dst + 6, &addr, 8);
}

// Safely chain our detour in front of an existing jump-hook (e.g. CODEX/AV/EDR/MinHook 5-byte E9 rel32
// or 14-byte FF 25 [rip+0] detour) WITHOUT touching or tampering with the third-party hook's code memory
// OR bytes beyond the existing jump (critical: 5-byte E9 hooks jump back to src+8 inside ntdll stubs!).
bool X64DetourEngine::InstallChainJumpHook(uint8_t* src,
                                           void* chainTarget,
                                           void* detourFn,
                                           size_t patchLen,
                                           void** outOriginal) {
    if (!src || !chainTarget || !detourFn || !outOriginal || m_slotCount >= 32) {
        return false;
    }

    // 5-byte E9 near-relay mode: NEVER overwrite bytes [5..13] so the pre-existing hook's trampoline
    // returning to src+8 (e.g. ntdll syscall continuation `test byte ptr [7FFE0308h], 1; syscall; ret`)
    // remains 100% intact!
    if (patchLen == 5) {
        size_t pageSz = 0;
        uint8_t* tramp = AllocTrampolinePageRW(src, pageSz);
        if (!tramp) return false;

        // [0..13]  = Orig chain trampoline -> chainTarget (third-party hook)
        // [16..29] = Near detour relay     -> detourFn (our hook)
        uint8_t* relay = tramp + 16;
        int64_t rel64 = reinterpret_cast<int64_t>(relay) - reinterpret_cast<int64_t>(src + 5);
        if (rel64 < INT32_MIN || rel64 > INT32_MAX) {
            VirtualFree(tramp, 0, MEM_RELEASE);
            return false;
        }
        WriteAbsJmp14(tramp, chainTarget);
        WriteAbsJmp14(relay, detourFn);
        if (!SealTrampolinePageRX(tramp, pageSz, 30)) {
            VirtualFree(tramp, 0, MEM_RELEASE);
            return false;
        }

        HookSlot& slot = m_slots[m_slotCount++];
        slot.target        = src;
        slot.trampoline    = tramp;
        slot.trampPage     = tramp;
        slot.trampPageSize = pageSz;
        slot.patchLen      = 5;
        std::memcpy(slot.origBytes, src, 5);

        DWORD oldProt = 0;
        if (!VirtualProtect(src, 5, PAGE_EXECUTE_READWRITE, &oldProt)) {
            VirtualFree(tramp, 0, MEM_RELEASE);
            --m_slotCount;
            return false;
        }
        int32_t rel32 = static_cast<int32_t>(rel64);
        src[0] = 0xE9;
        std::memcpy(src + 1, &rel32, 4);
        VirtualProtect(src, 5, oldProt, &oldProt);
        FlushInstructionCache(GetCurrentProcess(), src, 5);

        slot.active = true;
        *outOriginal = tramp;
        return true;
    }

    if (patchLen < 14 || patchLen > 32) {
        return false;
    }
    size_t pageSz = 0;
    uint8_t* tramp = AllocTrampolinePageRW(nullptr, pageSz);
    if (!tramp) return false;

    WriteAbsJmp14(tramp, chainTarget);
    if (!SealTrampolinePageRX(tramp, pageSz, 14)) {
        VirtualFree(tramp, 0, MEM_RELEASE);
        return false;
    }

    HookSlot& slot = m_slots[m_slotCount++];
    slot.target        = src;
    slot.trampoline    = tramp;
    slot.trampPage     = tramp;
    slot.trampPageSize = pageSz;
    slot.patchLen      = patchLen;
    std::memcpy(slot.origBytes, src, patchLen);

    DWORD oldProt = 0;
    if (!VirtualProtect(src, patchLen, PAGE_EXECUTE_READWRITE, &oldProt)) {
        VirtualFree(tramp, 0, MEM_RELEASE);
        --m_slotCount;
        return false;
    }
    WriteAbsJmp14(src, detourFn);
    for (size_t k = 14; k < patchLen; ++k) src[k] = 0x90;
    VirtualProtect(src, patchLen, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), src, patchLen);

    slot.active = true;
    *outOriginal = tramp;
    return true;
}

// Fast, exact hook for standard Windows 10/11 x64 ntdll.dll Nt* syscall stubs:
//   4C 8B D1                 mov r10, rcx
//   B8 xx xx 00 00           mov eax, syscall_num
//   F6 04 25 08 03 FE 7F 01  test byte ptr [7FFE0308h], 1
//   75 03                    jne +3
//   0F 05                    syscall
//   C3                       ret
//   CD 2E                    int 2Eh
//   C3                       ret
// Total stub length is 24 bytes and contains ZERO RIP-relative instructions!
// Also seamlessly chains if an AV/EDR (Kaspersky, ESET, Bitdefender, etc.) already placed
// an E9 rel32, EB rel8 hotpatch, or 14-byte FF 25 [rip+0] detour on the Nt* stub!
bool X64DetourEngine::InstallNtStubHook(void* targetFn, void* detourFn, void** outOriginal) {
    if (!targetFn || !detourFn || !outOriginal || m_slotCount >= 32) return false;
    auto* src = static_cast<uint8_t*>(targetFn);

    // 1. Pre-hooked by CODEX/AV/EDR/MinHook with 5-byte E9 rel32 jump at byte 0 of 24-byte ntdll syscall stub:
    //    Patch ONLY 5 bytes via a near ±2GB relay so bytes [5..23] (where the third-party trampoline jumps back!) stay untouched!
    if (src[0] == 0xE9) {
        int32_t rel = 0;
        std::memcpy(&rel, src + 1, 4);
        void* avTarget = src + 5 + rel;
        return InstallChainJumpHook(src, avTarget, detourFn, 5, outOriginal);
    }

    // 2. Pre-hooked by Windows hotpatch / AV 2-byte short jump EB rel8 (e.g. EB F9 -> 5 bytes before src!)
    if (src[0] == 0xEB) {
        int8_t rel8 = static_cast<int8_t>(src[1]);
        uint8_t* mid = src + 2 + rel8;
        void* finalTarget = mid;
        if (mid[0] == 0xE9) {
            int32_t rel = 0;
            std::memcpy(&rel, mid + 1, 4);
            finalTarget = mid + 5 + rel;
            // Classic hotpatch (EB F9 -> 5-byte E9 at src-5): patch the 5-byte E9 slot directly so src[0..23] stays untouched!
            if (mid == src - 5) {
                return InstallChainJumpHook(mid, finalTarget, detourFn, 5, outOriginal);
            }
        } else if (mid[0] == 0xFF && mid[1] == 0x25) {
            int32_t rel = 0;
            std::memcpy(&rel, mid + 2, 4);
            if (rel == 0) {
                uint64_t addr64 = 0;
                std::memcpy(&addr64, mid + 6, 8);
                finalTarget = reinterpret_cast<void*>(addr64);
            } else {
                uint8_t** slotPtr = reinterpret_cast<uint8_t**>(mid + 6 + rel);
                if (slotPtr && *slotPtr) finalTarget = *slotPtr;
            }
        }
        return InstallChainJumpHook(src, finalTarget, detourFn, 5, outOriginal);
    }

    // 3. Pre-hooked with 14-byte FF 25 00 00 00 00 <uint64 addr> absolute detour
    if (src[0] == 0xFF && src[1] == 0x25) {
        int32_t rel = 0;
        std::memcpy(&rel, src + 2, 4);
        if (rel == 0) {
            uint64_t addr64 = 0;
            std::memcpy(&addr64, src + 6, 8);
            return InstallChainJumpHook(src, reinterpret_cast<void*>(addr64), detourFn, 14, outOriginal);
        }
    }

    // 4. Verify canonical clean Windows 10/11 Nt syscall stub header (4C 8B D1 B8 .. .. 00 00)
    if (src[0] == 0x4C && src[1] == 0x8B && src[2] == 0xD1 && src[3] == 0xB8) {
        size_t stubLen = 0;
        if (src[8] == 0xF6 && src[9] == 0x04 && src[10] == 0x25 &&
            src[16] == 0x75 && src[17] == 0x03 && src[18] == 0x0F && src[19] == 0x05 &&
            src[20] == 0xC3) {
            stubLen = (src[21] == 0xCD && src[22] == 0x2E && src[23] == 0xC3) ? 24 : 21;
        } else if (src[8] == 0x0F && src[9] == 0x05 && src[10] == 0xC3) {
            // Minimal syscall stub (older/emulated): fall back to general if < 14 bytes
            return InstallGeneralHook(targetFn, detourFn, outOriginal);
        }

        if (stubLen >= 21) {
            size_t pageSz = 0;
            uint8_t* tramp = AllocTrampolinePageRW(nullptr, pageSz);
            if (!tramp) return false;
            std::memcpy(tramp, src, stubLen);
            if (!SealTrampolinePageRX(tramp, pageSz, stubLen)) {
                VirtualFree(tramp, 0, MEM_RELEASE);
                return false;
            }

            HookSlot& slot = m_slots[m_slotCount++];
            slot.target        = src;
            slot.trampoline    = tramp;
            slot.trampPage     = tramp;
            slot.trampPageSize = pageSz;
            slot.patchLen      = 14;
            std::memcpy(slot.origBytes, src, 14);

            DWORD oldProt = 0;
            if (!VirtualProtect(src, 14, PAGE_EXECUTE_READWRITE, &oldProt)) {
                VirtualFree(tramp, 0, MEM_RELEASE);
                --m_slotCount;
                return false;
            }
            WriteAbsJmp14(src, detourFn);
            VirtualProtect(src, 14, oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), src, 14);

            slot.active = true;
            *outOriginal = tramp;
            return true;
        }
    }
    return InstallGeneralHook(targetFn, detourFn, outOriginal);
}

// Clean-room x64 instruction length decoder covering standard Windows 10/11 DLL function prologues
// (including Intel CET ENDBR64 F3 0F 1E FA, multi-byte NOPs, REX/ModRM/SIB, SSE/MOVZX, and ALU ops).
size_t X64DetourEngine::DecodeX64InsnLen(const uint8_t* p, bool* hasRipRel, size_t* ripDispOffset) {
    *hasRipRel = false;
    *ripDispOffset = 0;
    size_t i = 0;
    uint8_t rex = 0;
    bool opSizeOverride = false;
    bool repF3 = false;

    // Legacy & REX prefixes
    while (i < 6) {
        uint8_t b = p[i];
        if (b == 0x66) { opSizeOverride = true; i++; }
        else if (b == 0xF3) { repF3 = true; i++; }
        else if (b == 0x67 || b == 0xF0 || b == 0xF2 ||
                 b == 0x2E || b == 0x3E || b == 0x26 || b == 0x36 || b == 0x64 || b == 0x65) { i++; }
        else if (b >= 0x40 && b <= 0x4F) { rex = b; i++; break; }
        else break;
    }
    bool rexW = (rex & 0x08) != 0;

    auto decodeModRM = [&](size_t pos) -> size_t {
        uint8_t modrm = p[pos++];
        uint8_t mod = (modrm >> 6) & 3;
        uint8_t rm  = modrm & 7;
        if (mod != 3 && rm == 4) { // SIB byte
            uint8_t sib = p[pos++];
            uint8_t base = sib & 7;
            if (mod == 0 && base == 5) pos += 4;
        }
        if (mod == 0 && rm == 5) {
            *hasRipRel = true;
            *ripDispOffset = pos;
            pos += 4;
        } else if (mod == 1) {
            pos += 1;
        } else if (mod == 2) {
            pos += 4;
        }
        return pos;
    };

    uint8_t op = p[i++];
    if (op == 0x0F) {
        uint8_t op2 = p[i++];
        // Intel CET ENDBR64 (F3 0F 1E FA) / ENDBR32 (F3 0F 1E FB) / RDSSP
        if (repF3 && op2 == 0x1E && (p[i] == 0xFA || p[i] == 0xFB)) {
            return i + 1;
        }
        // SYSCALL (0F 05), RDTSC (0F 31)
        if (op2 == 0x05 || op2 == 0x31) return i;
        // 0F 1E/1F (multi-byte NOP), 0F 10/11/28/29/B6/B7/BE/BF/AF/40..4F (SSE/MOVZX/MOVSX/IMUL/CMOV)
        if (op2 == 0x1E || op2 == 0x1F || op2 == 0x10 || op2 == 0x11 || op2 == 0x28 || op2 == 0x29 ||
            op2 == 0xB6 || op2 == 0xB7 || op2 == 0xBE || op2 == 0xBF || op2 == 0xAF ||
            (op2 >= 0x40 && op2 <= 0x4F)) {
            return decodeModRM(i);
        }
        // 0F 80..8F rel32 jcc
        if (op2 >= 0x80 && op2 <= 0x8F) return 0; // relative conditional branch - refuse blindly
        return 0;
    }

    // PUSH/POP reg (50..5F), NOP (90)
    if ((op >= 0x50 && op <= 0x5F) || op == 0x90) return i;
    // INT imm8 (CD xx)
    if (op == 0xCD) return i + 1;
    // MOV reg, imm64/imm32 (B8..BF)
    if (op >= 0xB8 && op <= 0xBF) return i + (rexW ? 8 : (opSizeOverride ? 2 : 4));
    // MOV r8, imm8 (B0..B7)
    if (op >= 0xB0 && op <= 0xB7) return i + 1;
    // Standard ALU / MOV / LEA / TEST / XCHG with ModRM:
    // 00..03, 08..0B, 10..13, 18..1B, 20..23, 28..2B, 30..33, 38..3B, 63 (MOVSXD), 84..8B, 8D (LEA)
    if ((op <= 0x3B && (op & 7) <= 3) || op == 0x63 || (op >= 0x84 && op <= 0x8B) || op == 0x8D) {
        return decodeModRM(i);
    }
    // Group 1 imm8: 80, 83; Shift imm8: C0, C1; MOV r/m8, imm8: C6
    if (op == 0x80 || op == 0x83 || op == 0xC0 || op == 0xC1 || op == 0xC6) {
        return decodeModRM(i) + 1;
    }
    // Group 1 imm32: 81; MOV r/m, imm32: C7
    if (op == 0x81 || op == 0xC7) {
        return decodeModRM(i) + (opSizeOverride ? 2 : 4);
    }
    // TEST/NOT/NEG/MUL/DIV (F6 / F7)
    if (op == 0xF6 || op == 0xF7) {
        uint8_t reg = (p[i] >> 3) & 7;
        size_t next = decodeModRM(i);
        if (reg == 0 || reg == 1) next += (op == 0xF6 ? 1 : (opSizeOverride ? 2 : 4));
        return next;
    }
    // FF /6 PUSH r/m64, FF /0 INC, FF /1 DEC
    if (op == 0xFF) {
        uint8_t reg = (p[i] >> 3) & 7;
        if (reg == 0 || reg == 1 || reg == 6) return decodeModRM(i);
        return 0; // FF /2 CALL or FF /4 JMP handled separately
    }
    // SUB/ADD/CMP/TEST AL/RAX, imm
    if (op == 0x04 || op == 0x0C || op == 0x24 || op == 0x2C || op == 0x34 || op == 0x3C || op == 0xA8) return i + 1;
    if (op == 0x05 || op == 0x0D || op == 0x25 || op == 0x2D || op == 0x35 || op == 0x3D || op == 0xA9) return i + (opSizeOverride ? 2 : 4);

    return 0;
}

bool X64DetourEngine::InstallGeneralHook(void* targetFn, void* detourFn, void** outOriginal) {
    if (!targetFn || !detourFn || !outOriginal || m_slotCount >= 32) return false;
    auto* src = static_cast<uint8_t*>(targetFn);

    // 1. Existing 14-byte absolute hook (FF 25 00 00 00 00 <uint64>) vs 6-byte RIP-relative IAT thunk (FF 25 rel32)
    if (src[0] == 0xFF && src[1] == 0x25) {
        int32_t rel = 0;
        std::memcpy(&rel, src + 2, 4);
        if (rel == 0) {
            uint64_t addr64 = 0;
            std::memcpy(&addr64, src + 6, 8);
            return InstallChainJumpHook(src, reinterpret_cast<void*>(addr64), detourFn, 14, outOriginal);
        }
        uint8_t** iatSlot = reinterpret_cast<uint8_t**>(src + 6 + rel);
        if (iatSlot && *iatSlot) {
            src = *iatSlot;
        }
    }

    // 2. Pre-hooked by AV/EDR/CODEX 5-byte E9 rel32 jump at offset 0 — patch ONLY 5 bytes!
    if (src[0] == 0xE9) {
        int32_t rel = 0;
        std::memcpy(&rel, src + 1, 4);
        void* avTarget = src + 5 + rel;
        return InstallChainJumpHook(src, avTarget, detourFn, 5, outOriginal);
    }

    // 3. Measure >= 14 bytes of clean whole instructions
    size_t copyLen = 0;
    bool anyRipRel = false;
    while (copyLen < 14) {
        bool rip = false;
        size_t dispOff = 0;
        size_t len = DecodeX64InsnLen(src + copyLen, &rip, &dispOff);
        if (len == 0 || copyLen + len > 28) return false;
        if (rip) anyRipRel = true;
        copyLen += len;
    }

    // 4. Strict W^X: allocate PAGE_READWRITE (near src if RIP-relative instructions exist), populate, then seal to RX!
    size_t pageSz = 0;
    uint8_t* tramp = AllocTrampolinePageRW(anyRipRel ? static_cast<void*>(src) : nullptr, pageSz);
    if (!tramp) return false;

    std::memcpy(tramp, src, copyLen);

    // Relocate any RIP-relative disp32 operands
    if (anyRipRel) {
        size_t pos = 0;
        while (pos < copyLen) {
            bool rip = false;
            size_t dispOff = 0;
            size_t len = DecodeX64InsnLen(src + pos, &rip, &dispOff);
            if (rip) {
                int32_t oldDisp = 0;
                std::memcpy(&oldDisp, src + pos + dispOff, 4);
                int64_t absTarget = reinterpret_cast<int64_t>(src + pos + len) + oldDisp;
                int64_t newDisp = absTarget - reinterpret_cast<int64_t>(tramp + pos + len);
                if (newDisp < INT32_MIN || newDisp > INT32_MAX) {
                    VirtualFree(tramp, 0, MEM_RELEASE);
                    return false;
                }
                int32_t d32 = static_cast<int32_t>(newDisp);
                std::memcpy(tramp + pos + dispOff, &d32, 4);
            }
            pos += len;
        }
    }

    WriteAbsJmp14(tramp + copyLen, src + copyLen);
    if (!SealTrampolinePageRX(tramp, pageSz, copyLen + 14)) {
        VirtualFree(tramp, 0, MEM_RELEASE);
        return false;
    }

    HookSlot& slot = m_slots[m_slotCount++];
    slot.target        = src;
    slot.trampoline    = tramp;
    slot.trampPage     = tramp;
    slot.trampPageSize = pageSz;
    slot.patchLen      = copyLen;
    std::memcpy(slot.origBytes, src, copyLen);

    DWORD oldProt = 0;
    if (!VirtualProtect(src, copyLen, PAGE_EXECUTE_READWRITE, &oldProt)) {
        VirtualFree(tramp, 0, MEM_RELEASE);
        --m_slotCount;
        return false;
    }
    WriteAbsJmp14(src, detourFn);
    for (size_t k = 14; k < copyLen; k++) src[k] = 0x90;
    VirtualProtect(src, copyLen, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), src, copyLen);

    slot.active = true;
    *outOriginal = tramp;
    return true;
}

void X64DetourEngine::UninstallAll() {
    for (size_t i = m_slotCount; i > 0; i--) {
        HookSlot& slot = m_slots[i - 1];
        if (slot.active && slot.target) {
            DWORD oldProt = 0;
            if (VirtualProtect(slot.target, slot.patchLen, PAGE_EXECUTE_READWRITE, &oldProt)) {
                std::memcpy(slot.target, slot.origBytes, slot.patchLen);
                VirtualProtect(slot.target, slot.patchLen, oldProt, &oldProt);
                FlushInstructionCache(GetCurrentProcess(), slot.target, slot.patchLen);
            }
        }
        if (slot.trampPage) {
            VirtualFree(slot.trampPage, 0, MEM_RELEASE);
            slot.trampPage = nullptr;
            slot.trampoline = nullptr;
        }
        slot.active = false;
    }
    m_slotCount = 0;
}

} // namespace stratum
