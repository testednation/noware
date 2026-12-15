// Native Apple macOS Hypervisor.framework Backend (Intel VT-x x86_64 & Apple Silicon arm64)
// Requires com.apple.security.hypervisor entitlement (see macos/entitlements.plist).
#ifdef __APPLE__

#include "noware/accelerator.h"
#include <Hypervisor/Hypervisor.h>
#if defined(__x86_64__)
#include <Hypervisor/hv.h>
#include <Hypervisor/hv_vmx.h>
#include <cpuid.h>
#endif
#include <sys/sysctl.h>
#include <cstring>
#include <mutex>
#include <vector>

namespace noware::accel {

bool IsAppleHvfAvailable() {
    int hv_support = 0;
    size_t sz = sizeof(hv_support);
    if (sysctlbyname("kern.hv_support", &hv_support, &sz, nullptr, 0) == 0) {
        return hv_support != 0;
    }
    return false;
}

#if defined(__x86_64__)
// =========================================================================
// Intel Mac (x86_64) — Apple Hypervisor.framework VT-x / EPT Backend
// =========================================================================
namespace {

uint64_t AdjustCap(uint64_t val, uint64_t cap) {
    return (val | (cap & 0xFFFFFFFFULL)) & (cap >> 32);
}

class HvfX64Vcpu final : public IVcpu {
public:
    HvfX64Vcpu(uint32_t id, hv_vcpuid_t vcpu) : id_(id), vcpu_(vcpu) {
        uint64_t cap_pin = 0, cap_proc = 0, cap_proc2 = 0, cap_entry = 0;
        hv_vmx_read_capability(HV_VMX_CAP_PINBASED, &cap_pin);
        hv_vmx_read_capability(HV_VMX_CAP_PROCBASED, &cap_proc);
        hv_vmx_read_capability(HV_VMX_CAP_PROCBASED2, &cap_proc2);
        hv_vmx_read_capability(HV_VMX_CAP_ENTRY, &cap_entry);

        hv_vmx_vcpu_write_vmcs(vcpu_, VMCS_CTRL_PIN_BASED, AdjustCap(0, cap_pin));
        hv_vmx_vcpu_write_vmcs(vcpu_, VMCS_CTRL_CPU_BASED,
            AdjustCap(CPU_BASED_HLT | CPU_BASED_UNCOND_IO | CPU_BASED_SECONDARY_CTLS, cap_proc));
        hv_vmx_vcpu_write_vmcs(vcpu_, VMCS_CTRL_CPU_BASED2,
            AdjustCap(CPU_BASED2_EPT | CPU_BASED2_UNRESTRICTED, cap_proc2));
        hv_vmx_vcpu_write_vmcs(vcpu_, VMCS_CTRL_VMENTRY_CONTROLS, AdjustCap(0, cap_entry));
        hv_vmx_vcpu_write_vmcs(vcpu_, VMCS_CTRL_EXC_BITMAP, 0);
        hv_vmx_vcpu_write_vmcs(vcpu_, VMCS_CTRL_CR0_MASK, 0);
        hv_vmx_vcpu_write_vmcs(vcpu_, VMCS_CTRL_CR4_MASK, 0);
    }

    ~HvfX64Vcpu() override {
        hv_vcpu_destroy(vcpu_);
    }

    uint32_t Id() const override { return id_; }

    bool GetRegs(nw_regs& r, std::string*) override {
        auto rd = [&](hv_x86_reg_t reg, nw_u64& dst) {
            uint64_t v = 0; hv_vcpu_read_register(vcpu_, reg, &v); dst = v;
        };
        rd(HV_X86_RAX, r.rax); rd(HV_X86_RBX, r.rbx); rd(HV_X86_RCX, r.rcx); rd(HV_X86_RDX, r.rdx);
        rd(HV_X86_RSI, r.rsi); rd(HV_X86_RDI, r.rdi); rd(HV_X86_RBP, r.rbp); rd(HV_X86_RSP, r.rsp);
        rd(HV_X86_R8,  r.r8);  rd(HV_X86_R9,  r.r9);  rd(HV_X86_R10, r.r10); rd(HV_X86_R11, r.r11);
        rd(HV_X86_R12, r.r12); rd(HV_X86_R13, r.r13); rd(HV_X86_R14, r.r14); rd(HV_X86_R15, r.r15);
        rd(HV_X86_RIP, r.rip); rd(HV_X86_RFLAGS, r.rflags);
        return true;
    }

    bool SetRegs(const nw_regs& r, std::string*) override {
        auto wr = [&](hv_x86_reg_t reg, nw_u64 v) { hv_vcpu_write_register(vcpu_, reg, v); };
        wr(HV_X86_RAX, r.rax); wr(HV_X86_RBX, r.rbx); wr(HV_X86_RCX, r.rcx); wr(HV_X86_RDX, r.rdx);
        wr(HV_X86_RSI, r.rsi); wr(HV_X86_RDI, r.rdi); wr(HV_X86_RBP, r.rbp); wr(HV_X86_RSP, r.rsp);
        wr(HV_X86_R8,  r.r8);  wr(HV_X86_R9,  r.r9);  wr(HV_X86_R10, r.r10); wr(HV_X86_R11, r.r11);
        wr(HV_X86_R12, r.r12); wr(HV_X86_R13, r.r13); wr(HV_X86_R14, r.r14); wr(HV_X86_R15, r.r15);
        wr(HV_X86_RIP, r.rip); wr(HV_X86_RFLAGS, r.rflags | 2ULL);
        return true;
    }

    bool GetSregs(nw_sregs& sr, std::string*) override {
        auto rd_vmcs = [&](uint32_t f) { uint64_t v = 0; hv_vmx_vcpu_read_vmcs(vcpu_, f, &v); return v; };
        auto rd_seg = [&](uint32_t sel, uint32_t base, uint32_t lim, uint32_t ar, nw_segment& s) {
            s.selector = (nw_u16)rd_vmcs(sel);
            s.base     = rd_vmcs(base);
            s.limit    = (nw_u32)rd_vmcs(lim);
            uint64_t a = rd_vmcs(ar);
            s.type     = (nw_u8)(a & 0xF);
            s.s        = (nw_u8)((a >> 4) & 1);
            s.dpl      = (nw_u8)((a >> 5) & 3);
            s.present  = (nw_u8)((a >> 7) & 1);
            s.avl      = (nw_u8)((a >> 12) & 1);
            s.l        = (nw_u8)((a >> 13) & 1);
            s.db       = (nw_u8)((a >> 14) & 1);
            s.g        = (nw_u8)((a >> 15) & 1);
            s.unusable = (nw_u8)((a >> 16) & 1);
        };
        sr.cr0  = rd_vmcs(VMCS_GUEST_CR0);
        sr.cr3  = rd_vmcs(VMCS_GUEST_CR3);
        sr.cr4  = rd_vmcs(VMCS_GUEST_CR4);
        sr.efer = rd_vmcs(VMCS_GUEST_IA32_EFER);
        rd_seg(VMCS_GUEST_CS, VMCS_GUEST_CS_BASE, VMCS_GUEST_CS_LIMIT, VMCS_GUEST_CS_AR, sr.cs);
        rd_seg(VMCS_GUEST_DS, VMCS_GUEST_DS_BASE, VMCS_GUEST_DS_LIMIT, VMCS_GUEST_DS_AR, sr.ds);
        rd_seg(VMCS_GUEST_ES, VMCS_GUEST_ES_BASE, VMCS_GUEST_ES_LIMIT, VMCS_GUEST_ES_AR, sr.es);
        rd_seg(VMCS_GUEST_FS, VMCS_GUEST_FS_BASE, VMCS_GUEST_FS_LIMIT, VMCS_GUEST_FS_AR, sr.fs);
        rd_seg(VMCS_GUEST_GS, VMCS_GUEST_GS_BASE, VMCS_GUEST_GS_LIMIT, VMCS_GUEST_GS_AR, sr.gs);
        rd_seg(VMCS_GUEST_SS, VMCS_GUEST_SS_BASE, VMCS_GUEST_SS_LIMIT, VMCS_GUEST_SS_AR, sr.ss);
        rd_seg(VMCS_GUEST_TR, VMCS_GUEST_TR_BASE, VMCS_GUEST_TR_LIMIT, VMCS_GUEST_TR_AR, sr.tr);
        rd_seg(VMCS_GUEST_LDTR, VMCS_GUEST_LDTR_BASE, VMCS_GUEST_LDTR_LIMIT, VMCS_GUEST_LDTR_AR, sr.ldt);
        sr.gdt.base  = rd_vmcs(VMCS_GUEST_GDTR_BASE);
        sr.gdt.limit = (nw_u16)rd_vmcs(VMCS_GUEST_GDTR_LIMIT);
        sr.idt.base  = rd_vmcs(VMCS_GUEST_IDTR_BASE);
        sr.idt.limit = (nw_u16)rd_vmcs(VMCS_GUEST_IDTR_LIMIT);
        return true;
    }

    bool SetSregs(const nw_sregs& sr, std::string*) override {
        auto wr_seg = [&](uint32_t sel, uint32_t base, uint32_t lim, uint32_t ar, const nw_segment& s) {
            hv_vmx_vcpu_write_vmcs(vcpu_, sel, s.selector);
            hv_vmx_vcpu_write_vmcs(vcpu_, base, s.base);
            hv_vmx_vcpu_write_vmcs(vcpu_, lim, s.limit);
            uint64_t a = s.unusable ? (1ULL << 16) :
                ((uint64_t)(s.type & 0xF) | ((uint64_t)(s.s & 1) << 4) | ((uint64_t)(s.dpl & 3) << 5) |
                 ((uint64_t)(s.present & 1) << 7) | ((uint64_t)(s.avl & 1) << 12) |
                 ((uint64_t)(s.l & 1) << 13) | ((uint64_t)(s.db & 1) << 14) | ((uint64_t)(s.g & 1) << 15));
            hv_vmx_vcpu_write_vmcs(vcpu_, ar, a);
        };
        hv_vmx_vcpu_write_vmcs(vcpu_, VMCS_GUEST_CR0, sr.cr0);
        hv_vmx_vcpu_write_vmcs(vcpu_, VMCS_GUEST_CR3, sr.cr3);
        hv_vmx_vcpu_write_vmcs(vcpu_, VMCS_GUEST_CR4, sr.cr4);
        hv_vmx_vcpu_write_vmcs(vcpu_, VMCS_GUEST_IA32_EFER, sr.efer);
        wr_seg(VMCS_GUEST_CS, VMCS_GUEST_CS_BASE, VMCS_GUEST_CS_LIMIT, VMCS_GUEST_CS_AR, sr.cs);
        wr_seg(VMCS_GUEST_DS, VMCS_GUEST_DS_BASE, VMCS_GUEST_DS_LIMIT, VMCS_GUEST_DS_AR, sr.ds);
        wr_seg(VMCS_GUEST_ES, VMCS_GUEST_ES_BASE, VMCS_GUEST_ES_LIMIT, VMCS_GUEST_ES_AR, sr.es);
        wr_seg(VMCS_GUEST_FS, VMCS_GUEST_FS_BASE, VMCS_GUEST_FS_LIMIT, VMCS_GUEST_FS_AR, sr.fs);
        wr_seg(VMCS_GUEST_GS, VMCS_GUEST_GS_BASE, VMCS_GUEST_GS_LIMIT, VMCS_GUEST_GS_AR, sr.gs);
        wr_seg(VMCS_GUEST_SS, VMCS_GUEST_SS_BASE, VMCS_GUEST_SS_LIMIT, VMCS_GUEST_SS_AR, sr.ss);
        wr_seg(VMCS_GUEST_TR, VMCS_GUEST_TR_BASE, VMCS_GUEST_TR_LIMIT, VMCS_GUEST_TR_AR, sr.tr);
        wr_seg(VMCS_GUEST_LDTR, VMCS_GUEST_LDTR_BASE, VMCS_GUEST_LDTR_LIMIT, VMCS_GUEST_LDTR_AR, sr.ldt);
        hv_vmx_vcpu_write_vmcs(vcpu_, VMCS_GUEST_GDTR_BASE, sr.gdt.base);
        hv_vmx_vcpu_write_vmcs(vcpu_, VMCS_GUEST_GDTR_LIMIT, sr.gdt.limit);
        hv_vmx_vcpu_write_vmcs(vcpu_, VMCS_GUEST_IDTR_BASE, sr.idt.base);
        hv_vmx_vcpu_write_vmcs(vcpu_, VMCS_GUEST_IDTR_LIMIT, sr.idt.limit);

        bool lm = ((sr.efer & (1ULL << 10)) != 0) || (((sr.efer & (1ULL << 8)) != 0) && ((sr.cr0 & (1ULL << 31)) != 0));
        uint64_t cap_entry = 0;
        hv_vmx_read_capability(HV_VMX_CAP_ENTRY, &cap_entry);
        hv_vmx_vcpu_write_vmcs(vcpu_, VMCS_CTRL_VMENTRY_CONTROLS,
            AdjustCap(lm ? VMENTRY_GUEST_IA32E : 0, cap_entry));
        return true;
    }

    bool Run(nw_run_vcpu& run, std::string* err) override {
        for (int iter = 0; iter < 16; ++iter) {
            if (has_irq_) {
                uint64_t rfl = 0;
                hv_vcpu_read_register(vcpu_, HV_X86_RFLAGS, &rfl);
                if (pending_irq_.type != 0 || (rfl & 0x200ULL)) {
                    uint32_t info = (pending_irq_.vector & 0xFFu) | ((pending_irq_.type & 7u) << 8) | (1u << 31);
                    hv_vmx_vcpu_write_vmcs(vcpu_, VMCS_CTRL_VMENTRY_IRQ_INFO, info);
                    has_irq_ = false;
                }
            }
            hv_return_t rc = hv_vcpu_run(vcpu_);
            if (rc != HV_SUCCESS) {
                if (err) *err = "hv_vcpu_run failed (" + std::to_string((int)rc) + ")";
                run.exit_reason = NW_EXIT_FAIL_ENTRY;
                return false;
            }
            uint64_t reason = 0, qual = 0, ilen = 0, rip = 0, rfl = 0;
            hv_vmx_vcpu_read_vmcs(vcpu_, VMCS_RO_EXIT_REASON, &reason);
            hv_vmx_vcpu_read_vmcs(vcpu_, VMCS_RO_EXIT_QUALIFIC, &qual);
            hv_vmx_vcpu_read_vmcs(vcpu_, VMCS_RO_VMEXIT_INSTR_LEN, &ilen);
            hv_vcpu_read_register(vcpu_, HV_X86_RIP, &rip);
            hv_vcpu_read_register(vcpu_, HV_X86_RFLAGS, &rfl);

            run.hw_exit_reason = (nw_u32)reason;
            run.hw_exit_qualification = qual;
            run.rip = rip;
            run.instruction_length = (nw_u32)ilen;
            run.if_flag = (rfl & 0x200ULL) ? 1 : 0;

            uint32_t basic = (uint32_t)(reason & 0xFFFFu);
            if (basic == VMX_REASON_IRQ) {
                run.exit_reason = NW_EXIT_CANCELLED;
                return true;
            }
            if (basic == VMX_REASON_CPUID) {
                uint64_t rax = 0, rcx = 0;
                hv_vcpu_read_register(vcpu_, HV_X86_RAX, &rax);
                hv_vcpu_read_register(vcpu_, HV_X86_RCX, &rcx);
                unsigned a = 0, b = 0, c = 0, d = 0;
                if ((uint32_t)rax == 0x40000000u) {
                    a = 0x40000001u; b = 0x61576F4Eu; c = 0x56486572u; d = 0; // "NoWareHV"
                } else {
                    __cpuid_count((unsigned)rax, (unsigned)rcx, a, b, c, d);
                    if ((uint32_t)rax == 1u) { c &= ~(1u << 5); c |= (1u << 31); }
                }
                hv_vcpu_write_register(vcpu_, HV_X86_RAX, a);
                hv_vcpu_write_register(vcpu_, HV_X86_RBX, b);
                hv_vcpu_write_register(vcpu_, HV_X86_RCX, c);
                hv_vcpu_write_register(vcpu_, HV_X86_RDX, d);
                hv_vcpu_write_register(vcpu_, HV_X86_RIP, rip + ilen);
                continue;
            }
            if (basic == VMX_REASON_IO) {
                uint64_t rax = 0, rcx = 0;
                hv_vcpu_read_register(vcpu_, HV_X86_RAX, &rax);
                hv_vcpu_read_register(vcpu_, HV_X86_RCX, &rcx);
                run.exit_reason = NW_EXIT_IO;
                run.u.io.direction = (qual & (1ULL << 3)) ? 0 : 1;
                run.u.io.size = (nw_u8)((qual & 7ULL) + 1ULL);
                run.u.io.port = (nw_u16)((qual >> 16) & 0xFFFFu);
                run.u.io.is_string = (qual & (1ULL << 4)) ? 1 : 0;
                run.u.io.is_rep = (qual & (1ULL << 5)) ? 1 : 0;
                run.u.io.count = run.u.io.is_rep ? (nw_u32)rcx : 1;
                run.u.io.data = (run.u.io.direction == 1) ? rax : 0;
                hv_vcpu_write_register(vcpu_, HV_X86_RIP, rip + ilen);
                return true;
            }
            if (basic == VMX_REASON_EPT_VIOLATION) {
                uint64_t gpa = 0;
                hv_vmx_vcpu_read_vmcs(vcpu_, VMCS_GUEST_PHYSICAL_ADDRESS, &gpa);
                run.exit_reason = NW_EXIT_MMIO;
                run.u.mmio.phys_addr = gpa;
                run.u.mmio.is_write = (qual & 2ULL) ? 1 : 0;
                return true;
            }
            if (basic == VMX_REASON_HLT) {
                hv_vcpu_write_register(vcpu_, HV_X86_RIP, rip + ilen);
                run.exit_reason = NW_EXIT_HLT;
                return true;
            }
            if (basic == VMX_REASON_TRIPLE_FAULT) {
                run.exit_reason = NW_EXIT_SHUTDOWN;
                return true;
            }
            run.exit_reason = NW_EXIT_UNKNOWN;
            return true;
        }
        run.exit_reason = NW_EXIT_CANCELLED;
        return true;
    }

    bool InjectIrq(const nw_irq_inject& irq, std::string*) override {
        pending_irq_ = irq;
        has_irq_ = true;
        return true;
    }

    void CancelRun() override {
        hv_vcpu_interrupt(&vcpu_, 1);
    }

private:
    uint32_t id_ = 0;
    hv_vcpuid_t vcpu_ = 0;
    nw_irq_inject pending_irq_{};
    bool has_irq_ = false;
};

} // namespace
#elif defined(__aarch64__)
// =========================================================================
// Apple Silicon (arm64) — Apple Hypervisor.framework ARM64 Backend
// =========================================================================
namespace {

class HvfArm64Vcpu final : public IVcpu {
public:
    HvfArm64Vcpu(uint32_t id, hv_vcpu_t vcpu, hv_vcpu_exit_t* exit_info)
        : id_(id), vcpu_(vcpu), exit_(exit_info) {}

    ~HvfArm64Vcpu() override {
        hv_vcpu_destroy(vcpu_);
    }

    uint32_t Id() const override { return id_; }

    bool GetRegs(nw_regs& r, std::string*) override {
        auto rd = [&](hv_reg_t reg, nw_u64& dst) {
            uint64_t v = 0; hv_vcpu_get_reg(vcpu_, reg, &v); dst = v;
        };
        rd(HV_REG_X0, r.rax); rd(HV_REG_X1, r.rbx); rd(HV_REG_X2, r.rcx); rd(HV_REG_X3, r.rdx);
        rd(HV_REG_X4, r.rsi); rd(HV_REG_X5, r.rdi); rd(HV_REG_X29, r.rbp); rd(HV_REG_X30, r.rsp);
        rd(HV_REG_PC, r.rip); rd(HV_REG_CPSR, r.rflags);
        return true;
    }

    bool SetRegs(const nw_regs& r, std::string*) override {
        auto wr = [&](hv_reg_t reg, nw_u64 v) { hv_vcpu_set_reg(vcpu_, reg, v); };
        wr(HV_REG_X0, r.rax); wr(HV_REG_X1, r.rbx); wr(HV_REG_X2, r.rcx); wr(HV_REG_X3, r.rdx);
        wr(HV_REG_X4, r.rsi); wr(HV_REG_X5, r.rdi); wr(HV_REG_X29, r.rbp); wr(HV_REG_X30, r.rsp);
        wr(HV_REG_PC, r.rip); wr(HV_REG_CPSR, r.rflags ? r.rflags : 0x3C5ULL); // EL1h
        return true;
    }

    bool GetSregs(nw_sregs&, std::string*) override { return true; }
    bool SetSregs(const nw_sregs&, std::string*) override { return true; }

    bool Run(nw_run_vcpu& run, std::string* err) override {
        hv_return_t rc = hv_vcpu_run(vcpu_);
        if (rc != HV_SUCCESS) {
            if (err) *err = "hv_vcpu_run (arm64) failed (" + std::to_string((int)rc) + ")";
            run.exit_reason = NW_EXIT_FAIL_ENTRY;
            return false;
        }
        uint64_t pc = 0;
        hv_vcpu_get_reg(vcpu_, HV_REG_PC, &pc);
        run.rip = pc;
        run.hw_exit_reason = (nw_u32)exit_->reason;
        if (exit_->reason == HV_EXIT_REASON_CANCELED || exit_->reason == HV_EXIT_REASON_VTIMER_ACTIVATED) {
            run.exit_reason = NW_EXIT_CANCELLED;
        } else if (exit_->reason == HV_EXIT_REASON_EXCEPTION) {
            uint32_t ec = (uint32_t)((exit_->exception.syndrome >> 26) & 0x3Fu);
            if (ec == 0x24 || ec == 0x25) { // Data Abort -> MMIO
                run.exit_reason = NW_EXIT_MMIO;
                run.u.mmio.phys_addr = exit_->exception.physical_address;
                run.u.mmio.is_write = (exit_->exception.syndrome & (1ULL << 6)) ? 1 : 0;
                run.u.mmio.len = (nw_u32)(1u << ((exit_->exception.syndrome >> 22) & 3u));
            } else if (ec == 0x01) { // WFI/WFE
                hv_vcpu_set_reg(vcpu_, HV_REG_PC, pc + 4);
                run.exit_reason = NW_EXIT_HLT;
            } else if (ec == 0x16 || ec == 0x17) { // HVC/SMC
                run.exit_reason = NW_EXIT_HYPERCALL;
            } else {
                run.exit_reason = NW_EXIT_UNKNOWN;
            }
        } else {
            run.exit_reason = NW_EXIT_UNKNOWN;
        }
        return true;
    }

    bool InjectIrq(const nw_irq_inject&, std::string*) override {
        return hv_vcpu_set_pending_interrupt(vcpu_, HV_INTERRUPT_TYPE_IRQ, true) == HV_SUCCESS;
    }

    void CancelRun() override {
        hv_vcpus_exit(&vcpu_, 1);
    }

private:
    uint32_t id_ = 0;
    hv_vcpu_t vcpu_ = 0;
    hv_vcpu_exit_t* exit_ = nullptr;
};

} // namespace
#endif

class AppleHvfAccelerator final : public IVmAccel {
public:
    AppleHvfAccelerator() = default;
    ~AppleHvfAccelerator() override {
        if (vm_created_) hv_vm_destroy();
    }

    bool Init(std::string* err) {
        if (!IsAppleHvfAvailable()) {
            if (err) *err = "macOS Hypervisor.framework not available on this Mac";
            return false;
        }
#if defined(__aarch64__)
        hv_return_t rc = hv_vm_create(nullptr);
#else
        hv_return_t rc = hv_vm_create(HV_VM_DEFAULT);
#endif
        if (rc != HV_SUCCESS) {
            if (err) *err = "hv_vm_create failed (" + std::to_string((int)rc) + ") — ensure com.apple.security.hypervisor entitlement is signed";
            return false;
        }
        vm_created_ = true;
        return true;
    }

    AccelKind Kind() const override { return AccelKind::AppleHvf; }
    const char* Name() const override {
#if defined(__aarch64__)
        return "Apple Hypervisor.framework (Apple Silicon ARM64)";
#else
        return "Apple Hypervisor.framework (Intel VT-x/EPT)";
#endif
    }

    nw_caps_info Caps() const override {
        nw_caps_info c{};
        c.api_version = NOWARE_HV_API_VERSION;
        c.capabilities = NW_CAP_VTX | NW_CAP_EPT | NW_CAP_UNRESTRICTED_GUEST;
        c.max_vcpus = 16;
        return c;
    }

    bool SetMemoryRegion(uint32_t, uint64_t gpa, uint64_t size, void* host_ptr, uint32_t flags, std::string* err) override {
        hv_memory_flags_t hf = HV_MEMORY_READ | HV_MEMORY_EXEC;
        if (!(flags & NW_MEM_READONLY)) hf |= HV_MEMORY_WRITE;
        hv_return_t rc = hv_vm_map(host_ptr, gpa, size, hf);
        if (rc != HV_SUCCESS) {
            if (err) *err = "hv_vm_map failed (" + std::to_string((int)rc) + ")";
            return false;
        }
        return true;
    }

    std::unique_ptr<IVcpu> CreateVcpu(uint32_t vcpu_id, std::string* err) override {
#if defined(__x86_64__)
        hv_vcpuid_t vc = 0;
        hv_return_t rc = hv_vcpu_create(&vc, HV_VCPU_DEFAULT);
        if (rc != HV_SUCCESS) {
            if (err) *err = "hv_vcpu_create (x86_64) failed (" + std::to_string((int)rc) + ")";
            return nullptr;
        }
        return std::make_unique<HvfX64Vcpu>(vcpu_id, vc);
#elif defined(__aarch64__)
        hv_vcpu_t vc = 0;
        hv_vcpu_exit_t* ex = nullptr;
        hv_return_t rc = hv_vcpu_create(&vc, &ex, nullptr);
        if (rc != HV_SUCCESS) {
            if (err) *err = "hv_vcpu_create (arm64) failed (" + std::to_string((int)rc) + ")";
            return nullptr;
        }
        return std::make_unique<HvfArm64Vcpu>(vcpu_id, vc, ex);
#else
        if (err) *err = "Unsupported Apple CPU architecture";
        return nullptr;
#endif
    }

private:
    bool vm_created_ = false;
};

std::unique_ptr<IVmAccel> CreateAppleHvfAccelerator(std::string* err) {
    auto a = std::make_unique<AppleHvfAccelerator>();
    if (!a->Init(err)) return nullptr;
    return a;
}

} // namespace noware::accel
#endif // __APPLE__
