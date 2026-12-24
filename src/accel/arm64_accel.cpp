// NoWare Windows on ARM64 (aarch64) Accelerator & EL2 MMIO Trap Support (src/accel/arm64_accel.cpp)
// Detects ARM64 host capabilities (WHPX ARM64 / EL2), initializes AArch64 EL1h
// reset vCPU context (X0 = DTB GPA), and decodes ESR_EL2 Data Abort MMIO traps.

#include "noware/v212_features.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace noware::arm64 {

Arm64HostCaps ProbeArm64Host() {
    Arm64HostCaps c{};
    c.gicv3_emulation_ready = true;
#if defined(_M_ARM64) || defined(__aarch64__)
    c.is_arm64_host = true;
    c.cpu_model = "AArch64 ARMv8/v9 Host";
#ifdef _WIN32
    HMODULE hWhp = LoadLibraryA("WinHvPlatform.dll");
    if (hWhp) {
        c.whpx_arm64_available = true;
        c.el2_virt_supported = true;
        FreeLibrary(hWhp);
    }
#endif
#else
    c.is_arm64_host = false;
    c.cpu_model = "x86/x64 Host (ARM64 cross-decode mode)";
#endif
    return c;
}

Arm64VcpuContext CreateResetArm64Vcpu(uint64_t entry_pc, uint64_t dtb_gpa) {
    Arm64VcpuContext ctx{};
    ctx.x[0] = dtb_gpa;   // Linux ARM64 boot protocol: X0 = physical address of DTB
    ctx.pc = entry_pc;
    ctx.pstate = 0x3C5ULL; // EL1h (M=0b0101), D/A/I/F masked
    ctx.sctlr_el1 = 0x00C50838ULL; // Little-endian, MMU off, caches off at reset
    return ctx;
}

// Decodes AArch64 ESR_EL2 syndrome register for Data Abort from lower EL (EC = 0x24)
// ISS bits: [24] ISV, [23:22] SAS (0=1B,1=2B,2=4B,3=8B), [20:16] SRT, [6] WNR
bool DecodeAArch64MmioTrap(uint32_t esr_el2, uint32_t& out_len, bool& out_is_write, uint32_t& out_reg_idx) {
    uint32_t ec = (esr_el2 >> 26) & 0x3Fu;
    if (ec != 0x24u) return false; // Not Data Abort from lower EL
    bool isv = ((esr_el2 >> 24) & 1u) != 0;
    if (!isv) return false;
    uint32_t sas = (esr_el2 >> 22) & 0x3u;
    out_len = 1u << sas; // 1, 2, 4, or 8 bytes
    out_reg_idx = (esr_el2 >> 16) & 0x1Fu;
    out_is_write = ((esr_el2 >> 6) & 1u) != 0;
    return true;
}

} // namespace noware::arm64
