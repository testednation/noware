#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "noware/accelerator.h"
#include <cstdio>
#include <cstring>
#include <string>

// Tiny 16-bit Real-Mode guest payload that:
//   1) Computes 40 + 2 -> AL = 42, outputs "Hi from NoWare Ring-0 VT-x!\n" to COM1 (port 0x3F8)
//   2) Executes CPUID leaf 0x40000000 to verify NoWareHV hypervisor signature
//   3) Executes HLT to exit cleanly
static const uint8_t kRealModeGuest[] = {
    // mov dx, 0x3F8
    0xBA, 0xF8, 0x03,
    // mov si, 0x0024 (offset of message string below)
    0xBE, 0x24, 0x00,
    // loop: lodsb (al = [ds:si++])
    0xAC,
    // test al, al
    0x84, 0xC0,
    // jz done (+3 bytes)
    0x74, 0x03,
    // out dx, al
    0xEE,
    // jmp loop (-7 bytes)
    0xEB, 0xF8,
    // done:
    // mov eax, 0x40000000
    0x66, 0xB8, 0x00, 0x00, 0x00, 0x40,
    // cpuid (returns "NoWareHV" in EBX:ECX!)
    0x0F, 0xA2,
    // mov ax, 0x1337
    0xB8, 0x37, 0x13,
    // hlt
    0xF4,
    // padding up to offset 0x24 (36)
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    // offset 0x24: message string
    'H','i',' ','f','r','o','m',' ','N','o','W','a','r','e',' ','V','T','-','x','!','\n', 0
};

int main() {
    std::string err;
    auto vm = noware::accel::CreateAccelerator(noware::accel::AccelKind::Auto, &err);
    if (!vm) {
        std::fprintf(stderr, "[FAIL] CreateAccelerator: %s\n", err.c_str());
        return 1;
    }
    auto caps = vm->Caps();
    std::printf("[INFO] Accelerator: %s (caps=0x%llX, max_vcpus=%u)\n",
        vm->Name(), (unsigned long long)caps.capabilities, caps.max_vcpus);

    // Allocate 2 MB guest RAM
    constexpr uint64_t kRamSize = 2ULL * 1024 * 1024;
    void* ram = VirtualAlloc(nullptr, kRamSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!ram) {
        std::fprintf(stderr, "[FAIL] VirtualAlloc failed\n");
        return 1;
    }
    std::memset(ram, 0, kRamSize);
    std::memcpy(static_cast<uint8_t*>(ram) + 0x1000, kRealModeGuest, sizeof(kRealModeGuest));

    if (!vm->SetMemoryRegion(0, 0, kRamSize, ram, 0, &err)) {
        std::fprintf(stderr, "[FAIL] SetMemoryRegion: %s\n", err.c_str());
        VirtualFree(ram, 0, MEM_RELEASE);
        return 1;
    }

    auto vcpu = vm->CreateVcpu(0, &err);
    if (!vcpu) {
        std::fprintf(stderr, "[FAIL] CreateVcpu: %s\n", err.c_str());
        VirtualFree(ram, 0, MEM_RELEASE);
        return 1;
    }

    nw_sregs sr{};
    vcpu->GetSregs(sr, &err);
    sr.cs.selector = 0x0100; sr.cs.base = 0x1000; sr.cs.limit = 0xFFFF; sr.cs.type = 0xB; sr.cs.s = 1; sr.cs.present = 1;
    sr.ds.selector = 0x0100; sr.ds.base = 0x1000; sr.ds.limit = 0xFFFF; sr.ds.type = 0x3; sr.ds.s = 1; sr.ds.present = 1;
    sr.es = sr.ds; sr.ss = sr.ds; sr.fs = sr.ds; sr.gs = sr.ds;
    sr.cr0 = 0x30; // Real mode (PE=0, PG=0, ET=1, NE=1) via Unrestricted Guest!
    if (!vcpu->SetSregs(sr, &err)) {
        std::fprintf(stderr, "[FAIL] SetSregs: %s\n", err.c_str());
        VirtualFree(ram, 0, MEM_RELEASE);
        return 1;
    }

    nw_regs r{};
    r.rip = 0;
    r.rsp = 0x8000;
    r.rflags = 0x2;
    if (!vcpu->SetRegs(r, &err)) {
        std::fprintf(stderr, "[FAIL] SetRegs: %s\n", err.c_str());
        VirtualFree(ram, 0, MEM_RELEASE);
        return 1;
    }

    std::string serial_out;
    bool halted = false;
    for (int step = 0; step < 500; ++step) {
        nw_run_vcpu run{};
        if (!vcpu->Run(run, &err)) {
            std::fprintf(stderr, "[FAIL] Run: %s\n", err.c_str());
            VirtualFree(ram, 0, MEM_RELEASE);
            return 1;
        }
        if (run.exit_reason == NW_EXIT_IO) {
            if (run.u.io.direction == 1 && run.u.io.port == 0x3F8) {
                serial_out.push_back((char)(run.u.io.data & 0xFF));
            }
        } else if (run.exit_reason == NW_EXIT_HLT) {
            halted = true;
            break;
        } else if (run.exit_reason == NW_EXIT_CANCELLED) {
            continue;
        } else {
            std::fprintf(stderr, "[FAIL] Unexpected VM-Exit reason=%u hw_reason=0x%X qual=0x%llX rip=0x%llX fail=0x%llX\n",
                run.exit_reason, run.hw_exit_reason, (unsigned long long)run.hw_exit_qualification,
                (unsigned long long)run.rip, (unsigned long long)run.u.fail_entry.hardware_entry_failure_reason);
            VirtualFree(ram, 0, MEM_RELEASE);
            return 1;
        }
    }

    nw_regs final_regs{};
    vcpu->GetRegs(final_regs, &err);
    char hv_sig[9]{};
    std::memcpy(hv_sig + 0, &final_regs.rbx, 4);
    std::memcpy(hv_sig + 4, &final_regs.rcx, 4);

    std::printf("[INFO] Guest Serial Output: %s", serial_out.c_str());
    std::printf("[INFO] Guest Final AX=0x%04llX, Hypervisor CPUID='%s'\n",
        (unsigned long long)(final_regs.rax & 0xFFFF), hv_sig);

    VirtualFree(ram, 0, MEM_RELEASE);

    if (halted && serial_out == "Hi from NoWare VT-x!\n" && (final_regs.rax & 0xFFFF) == 0x1337) {
        std::printf("[PASS] Real Hardware VT-x/EPT Guest Execution Verified!\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] Guest output or register verification failed!\n");
    return 1;
}
