#include "SubstrateHook.h"

#include <android/log.h>
#include <cstring>
#include <mutex>
#include <sys/mman.h>
#include <unistd.h>

#define HOOK_LOG_TAG "MyModHook"
#define HOOK_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, HOOK_LOG_TAG, __VA_ARGS__)

namespace {

std::mutex g_hookMutex;

constexpr size_t kTrampolineSlotSize = 128;
constexpr size_t kTrampolinePageSize = 4096;

uint8_t* g_trampPage = nullptr;
size_t g_trampOffset = 0;

uint8_t* allocTrampoline() {
    if (!g_trampPage || g_trampOffset + kTrampolineSlotSize > kTrampolinePageSize) {
        void* mem = mmap(nullptr, kTrampolinePageSize,
                         PROT_READ | PROT_WRITE | PROT_EXEC,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (mem == MAP_FAILED) {
            HOOK_LOGE("mmap failed for trampoline page");
            return nullptr;
        }
        g_trampPage = static_cast<uint8_t*>(mem);
        g_trampOffset = 0;
    }
    uint8_t* slot = g_trampPage + g_trampOffset;
    g_trampOffset += kTrampolineSlotSize;
    return slot;
}

bool setMemoryProtect(uintptr_t addr, size_t len, int prot) {
    long pageSize = sysconf(_SC_PAGESIZE);
    if (pageSize <= 0) pageSize = 4096;
    uintptr_t pageStart = addr & ~static_cast<uintptr_t>(pageSize - 1);
    uintptr_t pageEnd = (addr + len + static_cast<uintptr_t>(pageSize) - 1) &
                        ~static_cast<uintptr_t>(pageSize - 1);
    return mprotect(reinterpret_cast<void*>(pageStart), pageEnd - pageStart, prot) == 0;
}

inline void clearCache(void* start, size_t len) {
    char* begin = reinterpret_cast<char*>(start);
    __builtin___clear_cache(begin, begin + len);
}

inline bool isThumb32(uint16_t hw) {
    uint16_t top = hw & 0xF800;
    return (top == 0xE800 || top == 0xF000 || top == 0xF800);
}

// Emit 32-bit Thumb-2 LDR.W PC, [PC, #0] + 32-bit absolute address
// Must be 4-byte aligned; inserts 0xBF00 (NOP) if needed.
size_t emitThumbAbsJump(uint8_t* dst, uintptr_t targetWithThumbBit) {
    size_t pos = 0;
    if ((reinterpret_cast<uintptr_t>(dst + pos) & 3u) != 0) {
        uint16_t nop = 0xBF00;
        std::memcpy(dst + pos, &nop, 2);
        pos += 2;
    }
    uint16_t ldr1 = 0xF8DF;
    uint16_t ldr2 = 0xF000;
    uint32_t addr = static_cast<uint32_t>(targetWithThumbBit);
    std::memcpy(dst + pos, &ldr1, 2);
    std::memcpy(dst + pos + 2, &ldr2, 2);
    std::memcpy(dst + pos + 4, &addr, 4);
    return pos + 8;
}

// Relocate a 16-bit Thumb instruction into dst, returning bytes written.
size_t relocateThumb16(uint16_t insn, uintptr_t origPc, uint8_t* dst) {
    // PC in Thumb is (insn_addr + 4)
    // 1. LDR Rt, [PC, #imm8*4] : 0100 1 Rt[2:0] imm8[7:0]
    if ((insn & 0xF800) == 0x4800) {
        uint8_t rt = (insn >> 8) & 0x7;
        uint32_t imm = (insn & 0xFF) << 2;
        uint32_t litAddr = (origPc & ~3u) + imm;
        uint32_t litVal = *reinterpret_cast<uint32_t*>(litAddr);

        // Emit: LDR.W Rt, [PC, #4]; B.N +4; .word litVal (4-byte aligned)
        size_t pos = 0;
        if ((reinterpret_cast<uintptr_t>(dst + pos) & 3u) != 0) {
            uint16_t nop = 0xBF00;
            std::memcpy(dst + pos, &nop, 2);
            pos += 2;
        }
        // At dst+pos (4-byte aligned):
        // +0: LDR.W Rt, [PC, #2] -> PC = (dst+pos)+4, Align(PC,4)+2? Better:
        // +0: LDR.W Rt, [PC, #4] (4 bytes) -> PC = (dst+pos)+4, Align(PC,4)+4 = dst+pos+8
        // +4: B.N +2 (jumps to dst+pos+4+4+4 = dst+pos+12) -> imm11 = 2 (encoding 0xE002)
        // +6: NOP (0xBF00)
        // +8: .word litVal
        // +12: next insn
        uint16_t ldr1 = 0xF8DF;
        uint16_t ldr2 = static_cast<uint16_t>((rt << 12) | 4);
        uint16_t b_skip = 0xE002;
        uint16_t nop = 0xBF00;
        std::memcpy(dst + pos, &ldr1, 2);
        std::memcpy(dst + pos + 2, &ldr2, 2);
        std::memcpy(dst + pos + 4, &b_skip, 2);
        std::memcpy(dst + pos + 6, &nop, 2);
        std::memcpy(dst + pos + 8, &litVal, 4);
        return pos + 12;
    }

    // 2. ADR Rd, #imm8*4 : 1010 0 Rd[2:0] imm8[7:0]
    if ((insn & 0xF800) == 0xA000) {
        uint8_t rd = (insn >> 8) & 0x7;
        uint32_t imm = (insn & 0xFF) << 2;
        uint32_t targetVal = (origPc & ~3u) + imm;
        size_t pos = 0;
        if ((reinterpret_cast<uintptr_t>(dst + pos) & 3u) != 0) {
            uint16_t nop = 0xBF00;
            std::memcpy(dst + pos, &nop, 2);
            pos += 2;
        }
        uint16_t ldr1 = 0xF8DF;
        uint16_t ldr2 = static_cast<uint16_t>((rd << 12) | 4);
        uint16_t b_skip = 0xE002;
        uint16_t nop = 0xBF00;
        std::memcpy(dst + pos, &ldr1, 2);
        std::memcpy(dst + pos + 2, &ldr2, 2);
        std::memcpy(dst + pos + 4, &b_skip, 2);
        std::memcpy(dst + pos + 6, &nop, 2);
        std::memcpy(dst + pos + 8, &targetVal, 4);
        return pos + 12;
    }

    // 3. Unconditional B.N imm11 : 1110 0 imm11
    if ((insn & 0xF800) == 0xE000) {
        int32_t imm11 = insn & 0x7FF;
        if (imm11 & 0x400) imm11 |= ~0x7FF;
        uintptr_t target = static_cast<uintptr_t>(static_cast<intptr_t>(origPc) + (imm11 << 1)) | 1u;
        return emitThumbAbsJump(dst, target);
    }

    // Default: copy verbatim
    std::memcpy(dst, &insn, 2);
    return 2;
}

// Relocate a 32-bit Thumb-2 instruction into dst, returning bytes written.
size_t relocateThumb32(uint16_t hw1, uint16_t hw2, uintptr_t origPc, uint8_t* dst) {
    // 1. LDR.W Rt, [PC, #+/-imm12] : hw1 = 1111 1000 U101 1111 (0xF8DF / 0xF85F)
    if ((hw1 & 0xFF7F) == 0xF85F) {
        bool add = (hw1 & 0x0080) != 0;
        uint8_t rt = (hw2 >> 12) & 0xF;
        uint32_t imm12 = hw2 & 0xFFF;
        uint32_t base = origPc & ~3u;
        uint32_t litAddr = add ? (base + imm12) : (base - imm12);
        uint32_t litVal = *reinterpret_cast<uint32_t*>(litAddr);

        size_t pos = 0;
        if ((reinterpret_cast<uintptr_t>(dst + pos) & 3u) != 0) {
            uint16_t nop = 0xBF00;
            std::memcpy(dst + pos, &nop, 2);
            pos += 2;
        }
        uint16_t ldr1 = 0xF8DF;
        uint16_t ldr2 = static_cast<uint16_t>((rt << 12) | 4);
        uint16_t b_skip = 0xE002;
        uint16_t nop = 0xBF00;
        std::memcpy(dst + pos, &ldr1, 2);
        std::memcpy(dst + pos + 2, &ldr2, 2);
        std::memcpy(dst + pos + 4, &b_skip, 2);
        std::memcpy(dst + pos + 6, &nop, 2);
        std::memcpy(dst + pos + 8, &litVal, 4);
        return pos + 12;
    }

    // 2. BL / BLX / B.W (unconditional): hw1[15:11] == 11110, hw2[15] == 1, hw2[12] == 1
    if ((hw1 & 0xF800) == 0xF000 && (hw2 & 0xD000) == 0xD000) {
        // BL (Thumb) or B.W (unconditional)
        bool isLink = (hw2 & 0x4000) != 0;
        uint32_t S = (hw1 >> 10) & 1;
        uint32_t J1 = (hw2 >> 13) & 1;
        uint32_t J2 = (hw2 >> 11) & 1;
        uint32_t I1 = ~(J1 ^ S) & 1;
        uint32_t I2 = ~(J2 ^ S) & 1;
        uint32_t imm10 = hw1 & 0x3FF;
        uint32_t imm11 = hw2 & 0x7FF;
        int32_t offset = static_cast<int32_t>((S << 24) | (I1 << 23) | (I2 << 22) |
                                              (imm10 << 12) | (imm11 << 1));
        if (S) offset |= static_cast<int32_t>(0xFE000000);
        uintptr_t target = static_cast<uintptr_t>(static_cast<intptr_t>(origPc) + offset) | 1u;
        if (!isLink) {
            return emitThumbAbsJump(dst, target);
        }
        // For BL: emit ADR LR, +10 (or MOV LR, PC; ADD LR, #9) + absolute jump
        // Simpler: PUSH {R0}; LDR.W R0, [PC, #8]; MOV LR, PC; ADD LR, #5; BX R0? No, clobbers R0.
        // Clean Thumb-2 BL trampoline without clobbering any reg:
        // +0: ADR.W LR, +12 (or ADD.W LR, PC, #8) -> wait: LDR.W PC, [PC, #0] sets PC, not LR.
        // We can do:
        // +0: ADD.W LR, PC, #9  (0xF20F 0x0E09) -> PC = +4, LR = +13 (Thumb bit set -> +12)
        // +4: LDR.W PC, [PC, #0] (0xF8DF 0xF000)
        // +8: .word target
        // +12: return point
        size_t pos = 0;
        if ((reinterpret_cast<uintptr_t>(dst + pos) & 3u) != 0) {
            uint16_t nop = 0xBF00;
            std::memcpy(dst + pos, &nop, 2);
            pos += 2;
        }
        uint16_t addLr1 = 0xF20F;
        uint16_t addLr2 = 0x0E09; // ADDW LR, PC, #9 -> (dst+pos+4)+9 = dst+pos+13 = (dst+pos+12)|1
        uint16_t ldr1 = 0xF8DF;
        uint16_t ldr2 = 0xF000;
        uint32_t addr = static_cast<uint32_t>(target);
        std::memcpy(dst + pos, &addLr1, 2);
        std::memcpy(dst + pos + 2, &addLr2, 2);
        std::memcpy(dst + pos + 4, &ldr1, 2);
        std::memcpy(dst + pos + 6, &ldr2, 2);
        std::memcpy(dst + pos + 8, &addr, 4);
        return pos + 12;
    }

    // Default: copy verbatim
    std::memcpy(dst, &hw1, 2);
    std::memcpy(dst + 2, &hw2, 2);
    return 4;
}

bool hookThumb(uintptr_t addrWithThumbBit, void* replace, void** result) {
    uintptr_t base = addrWithThumbBit & ~static_cast<uintptr_t>(1u);
    size_t patchLen = ((base & 3u) == 0) ? 8 : 10;

    uint8_t* tramp = allocTrampoline();
    if (!tramp) return false;

    size_t copyLen = 0;
    size_t trampPos = 0;
    const uint8_t* src = reinterpret_cast<const uint8_t*>(base);

    while (copyLen < patchLen) {
        uint16_t hw1 = 0;
        std::memcpy(&hw1, src + copyLen, 2);
        uintptr_t origPc = base + copyLen + 4;
        if (isThumb32(hw1)) {
            uint16_t hw2 = 0;
            std::memcpy(&hw2, src + copyLen + 2, 2);
            trampPos += relocateThumb32(hw1, hw2, origPc, tramp + trampPos);
            copyLen += 4;
        } else {
            trampPos += relocateThumb16(hw1, origPc, tramp + trampPos);
            copyLen += 2;
        }
    }

    trampPos += emitThumbAbsJump(tramp + trampPos, (base + copyLen) | 1u);
    clearCache(tramp, trampPos);

    if (!setMemoryProtect(base, patchLen, PROT_READ | PROT_WRITE | PROT_EXEC)) {
        HOOK_LOGE("mprotect RWX failed for Thumb target %p", reinterpret_cast<void*>(base));
        return false;
    }

    emitThumbAbsJump(reinterpret_cast<uint8_t*>(base), reinterpret_cast<uintptr_t>(replace));
    clearCache(reinterpret_cast<void*>(base), patchLen);
    setMemoryProtect(base, patchLen, PROT_READ | PROT_EXEC);

    if (result) {
        *result = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(tramp) | 1u);
    }
    return true;
}

bool hookArm(uintptr_t base, void* replace, void** result) {
    constexpr size_t kPatchLen = 8; // LDR PC, [PC, #-4]; .word replace
    uint8_t* tramp = allocTrampoline();
    if (!tramp) return false;

    uint32_t* dst = reinterpret_cast<uint32_t*>(tramp);
    const uint32_t* src = reinterpret_cast<const uint32_t*>(base);
    size_t idx = 0;

    for (size_t i = 0; i < 2; ++i) {
        uint32_t insn = src[i];
        uintptr_t origPc = base + i * 4 + 8;

        // Check ARM LDR Rt, [PC, #+/-imm12] : cond 0101 U001 1111 Rt imm12
        if ((insn & 0x0F7F0000) == 0x051F0000) {
            bool add = (insn & 0x00800000) != 0;
            uint32_t cond = insn & 0xF0000000;
            uint32_t rt = (insn >> 12) & 0xF;
            uint32_t imm12 = insn & 0xFFF;
            uint32_t litAddr = add ? (origPc + imm12) : (origPc - imm12);
            uint32_t litVal = *reinterpret_cast<uint32_t*>(litAddr);

            // Emit: LDR Rt, [PC, #0]; B +4; .word litVal
            dst[idx++] = cond | 0x059F0000 | (rt << 12) | 0; // PC is +8 -> dst[idx+1]
            dst[idx++] = 0xEA000000;                          // B +8 (skips litVal)
            dst[idx++] = litVal;
        } else {
            dst[idx++] = insn;
        }
    }

    // Jump back to base + 8
    dst[idx++] = 0xE51FF004; // LDR PC, [PC, #-4]
    dst[idx++] = static_cast<uint32_t>(base + kPatchLen);

    clearCache(tramp, idx * 4);

    if (!setMemoryProtect(base, kPatchLen, PROT_READ | PROT_WRITE | PROT_EXEC)) {
        HOOK_LOGE("mprotect RWX failed for ARM target %p", reinterpret_cast<void*>(base));
        return false;
    }

    uint32_t* target = reinterpret_cast<uint32_t*>(base);
    target[0] = 0xE51FF004; // LDR PC, [PC, #-4]
    target[1] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(replace));

    clearCache(reinterpret_cast<void*>(base), kPatchLen);
    setMemoryProtect(base, kPatchLen, PROT_READ | PROT_EXEC);

    if (result) {
        *result = reinterpret_cast<void*>(tramp);
    }
    return true;
}

} // namespace

extern "C" bool MSHookFunction(void* symbol, void* replace, void** result) {
    if (!symbol || !replace) return false;
    std::lock_guard<std::mutex> lock(g_hookMutex);

    uintptr_t addr = reinterpret_cast<uintptr_t>(symbol);
    if (addr & 1u) {
        return hookThumb(addr, replace, result);
    }
    return hookArm(addr, replace, result);
}
