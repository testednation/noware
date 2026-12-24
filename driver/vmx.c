#include "noware_hv.h"

static ULONG32 NwAdjustControls(ULONG32 desired, ULONG32 msr_index) {
    ULONG64 msr = NwReadMsr(msr_index);
    ULONG32 allowed0 = (ULONG32)(msr & 0xFFFFFFFFULL);
    ULONG32 allowed1 = (ULONG32)(msr >> 32);
    return (desired | allowed0) & allowed1;
}

static ULONG64 NwGetSegmentBaseFromGdt(ULONG64 gdt_base, USHORT gdt_limit, USHORT selector) {
    USHORT idx = selector & 0xFFF8u;
    if (idx == 0 || (ULONG32)idx + 7u > (ULONG32)gdt_limit) return 0;
    PUCHAR desc = (PUCHAR)(ULONG_PTR)(gdt_base + idx);
    ULONG64 base = (ULONG64)desc[2]
                 | ((ULONG64)desc[3] << 8)
                 | ((ULONG64)desc[4] << 16)
                 | ((ULONG64)desc[7] << 24);
    /* System descriptors (S=0, e.g. 64-bit TSS/LDT) are 16 bytes wide */
    if ((desc[5] & 0x10u) == 0) {
        if ((ULONG32)idx + 15u <= (ULONG32)gdt_limit) {
            ULONG64 hi = *(PULONG32)(desc + 8);
            base |= (hi << 32);
        }
    }
    return base;
}

static ULONG32 NwEncodeGuestAr(const struct nw_segment* seg) {
    if (seg->unusable || !seg->present) {
        return 0x10000u; /* Unusable bit 16 */
    }
    ULONG32 ar = 0;
    ar |= (ULONG32)(seg->type & 0xF);
    ar |= (ULONG32)(seg->s & 1) << 4;
    ar |= (ULONG32)(seg->dpl & 3) << 5;
    ar |= (ULONG32)(seg->present & 1) << 7;
    ar |= (ULONG32)(seg->avl & 1) << 12;
    ar |= (ULONG32)(seg->l & 1) << 13;
    ar |= (ULONG32)(seg->db & 1) << 14;
    ar |= (ULONG32)(seg->g & 1) << 15;
    return ar;
}

static void NwDecodeGuestAr(ULONG32 ar, struct nw_segment* seg) {
    if (ar & 0x10000u) {
        seg->unusable = 1;
        seg->present = 0;
        return;
    }
    seg->unusable = 0;
    seg->type    = (nw_u8)(ar & 0xF);
    seg->s       = (nw_u8)((ar >> 4) & 1);
    seg->dpl     = (nw_u8)((ar >> 5) & 3);
    seg->present = (nw_u8)((ar >> 7) & 1);
    seg->avl     = (nw_u8)((ar >> 12) & 1);
    seg->l       = (nw_u8)((ar >> 13) & 1);
    seg->db      = (nw_u8)((ar >> 14) & 1);
    seg->g       = (nw_u8)((ar >> 15) & 1);
}

static void NwWriteGuestSeg(ULONG32 sel_f, ULONG32 base_f, ULONG32 lim_f, ULONG32 ar_f, const struct nw_segment* s) {
    __vmx_vmwrite(sel_f, s->selector);
    __vmx_vmwrite(base_f, s->base);
    __vmx_vmwrite(lim_f, s->limit);
    __vmx_vmwrite(ar_f, NwEncodeGuestAr(s));
}

static void NwReadGuestSeg(ULONG32 sel_f, ULONG32 base_f, ULONG32 lim_f, ULONG32 ar_f, struct nw_segment* s) {
    size_t v = 0;
    __vmx_vmread(sel_f, &v);  s->selector = (nw_u16)v;
    __vmx_vmread(base_f, &v); s->base = (nw_u64)v;
    __vmx_vmread(lim_f, &v);  s->limit = (nw_u32)v;
    __vmx_vmread(ar_f, &v);   NwDecodeGuestAr((ULONG32)v, s);
}

static void NwInitDefaultSregs(struct nw_sregs* sr) {
    RtlZeroMemory(sr, sizeof(*sr));
    /* Intel x86 reset state (16-bit real mode) */
    sr->cs.selector = 0xF000; sr->cs.base = 0xFFFF0000ULL; sr->cs.limit = 0xFFFF;
    sr->cs.type = 0xB; sr->cs.s = 1; sr->cs.present = 1;

    struct nw_segment data_seg = { 0 };
    data_seg.selector = 0; data_seg.base = 0; data_seg.limit = 0xFFFF;
    data_seg.type = 3; data_seg.s = 1; data_seg.present = 1;
    sr->ds = sr->es = sr->fs = sr->gs = sr->ss = data_seg;

    sr->tr.selector = 0; sr->tr.base = 0; sr->tr.limit = 0xFFFF;
    sr->tr.type = 0xB; sr->tr.s = 0; sr->tr.present = 1;

    sr->ldt.unusable = 1;
    sr->gdt.limit = 0xFFFF;
    sr->idt.limit = 0xFFFF;
    sr->cr0 = 0x00000030ULL; /* ET | NE */
    sr->cr4 = 0;
    sr->efer = 0;
    sr->apic_base = 0xFEE00900ULL;
}

#if !defined(__i386__) && !defined(_M_IX86)
static BOOLEAN NwReadMsrSafe(ULONG32 msr, ULONG64* out_val) {
    BOOLEAN ok = TRUE;
    ULONG64 val = 0;
    __try {
        val = NwReadMsr(msr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = FALSE;
    }
    if (ok && out_val) *out_val = val;
    return ok;
}

static BOOLEAN NwWriteMsrSafe(ULONG32 msr, ULONG64 val) {
    BOOLEAN ok = TRUE;
    __try {
        NwWriteMsr(msr, val);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = FALSE;
    }
    return ok;
}

static BOOLEAN NwEnableVmxOnCurrentCpu(NW_CPU_STATE* cpu) {
    /* If CR4.VMXE is already set, another hypervisor (e.g. Hyper-V) owns VMX on this CPU! */
    ULONG64 orig_cr4 = __readcr4();
    if ((orig_cr4 & (1ULL << 13)) != 0) {
        return FALSE;
    }

    ULONG64 feat = 0;
    if (!NwReadMsrSafe(IA32_FEATURE_CONTROL, &feat)) {
        return FALSE;
    }
    if ((feat & 1ULL) == 0) {
        /* Unlocked: enable VMX outside SMX and lock */
        if (!NwWriteMsrSafe(IA32_FEATURE_CONTROL, feat | 0x5ULL)) {
            return FALSE;
        }
    } else if ((feat & 4ULL) == 0) {
        return FALSE; /* BIOS locked VMX disabled */
    }

    ULONG64 cr0_f0 = 0, cr0_f1 = 0, cr4_f0 = 0, cr4_f1 = 0;
    if (!NwReadMsrSafe(IA32_VMX_CR0_FIXED0, &cr0_f0) ||
        !NwReadMsrSafe(IA32_VMX_CR0_FIXED1, &cr0_f1) ||
        !NwReadMsrSafe(IA32_VMX_CR4_FIXED0, &cr4_f0) ||
        !NwReadMsrSafe(IA32_VMX_CR4_FIXED1, &cr4_f1)) {
        return FALSE;
    }

    PHYSICAL_ADDRESS low = { 0 }, high, align = { 0 };
    high.QuadPart = -1LL;
    cpu->vmxon_va = MmAllocateContiguousMemorySpecifyCache(PAGE_SIZE, low, high, align, MmCached);
    if (!cpu->vmxon_va) return FALSE;
    RtlZeroMemory(cpu->vmxon_va, PAGE_SIZE);
    *(PULONG32)cpu->vmxon_va = g_nw.vmx_revision_id;
    cpu->vmxon_pa = (ULONG64)MmGetPhysicalAddress(cpu->vmxon_va).QuadPart;

    /* Adjust CR0 & CR4 fixed bits required for VMXON; save originals for rollback */
    ULONG64 orig_cr0 = __readcr0();
    ULONG64 cr0 = (orig_cr0 | cr0_f0) & cr0_f1;
    __writecr0(cr0);

    ULONG64 cr4 = ((orig_cr4 | (1ULL << 13)) | cr4_f0) & cr4_f1;
    __writecr4(cr4);

    if (__vmx_on(&cpu->vmxon_pa) != 0) {
        /* Restore original CR4/CR0 so CR4.VMXE is not left dangling */
        __writecr4(orig_cr4);
        __writecr0(orig_cr0);
        MmFreeContiguousMemory(cpu->vmxon_va);
        cpu->vmxon_va = NULL;
        cpu->vmxon_pa = 0;
        return FALSE;
    }
    cpu->vmx_enabled = TRUE;
    return TRUE;
}
#endif

NTSTATUS NwVmxGlobalInit(void) {
#if defined(__i386__) || defined(_M_IX86)
    /* 32-bit host: the guest GPR frame and VM-entry path are 64-bit, so
     * VMXON is never executed here. The driver still loads, creates the
     * device, and reports capabilities = 0; CREATE_VM is refused with
     * STATUS_NOT_SUPPORTED. No bugcheck-by-design path. */
    g_nw.vmx_supported = FALSE;
    g_nw.capabilities = 0;
    return STATUS_SUCCESS;
#else
    int cpuid_info[4] = { 0 };
    __cpuid(cpuid_info, 1);
    if ((cpuid_info[2] & (1 << 5)) == 0) {
        /* No VT-x: load anyway and report unsupported via caps = 0. */
        g_nw.vmx_supported = FALSE;
        g_nw.capabilities = 0;
        return STATUS_SUCCESS;
    }

    ULONG64 vmx_basic = 0, proc2_cap = 0;
    if (!NwReadMsrSafe(IA32_VMX_BASIC, &vmx_basic) ||
        !NwReadMsrSafe(IA32_VMX_PROCBASED_CTLS2, &proc2_cap)) {
        g_nw.vmx_supported = FALSE;
        g_nw.capabilities = 0;
        return STATUS_SUCCESS;
    }
    g_nw.vmx_revision_id = (ULONG32)(vmx_basic & 0x7FFFFFFFu);
    g_nw.capabilities = NW_CAP_VTX;

    ULONG32 proc2_allowed1 = (ULONG32)(proc2_cap >> 32);
    if (proc2_allowed1 & CPU_BASED2_ENABLE_EPT)         g_nw.capabilities |= NW_CAP_EPT;
    if (proc2_allowed1 & CPU_BASED2_UNRESTRICTED_GUEST) g_nw.capabilities |= NW_CAP_UNRESTRICTED_GUEST;
    if (proc2_allowed1 & CPU_BASED2_ENABLE_VPID)        g_nw.capabilities |= NW_CAP_VPID;

    if ((g_nw.capabilities & NW_CAP_EPT) == 0) {
        g_nw.vmx_supported = FALSE;
        g_nw.capabilities = 0;
        return STATUS_SUCCESS;
    }
    g_nw.capabilities |= NW_CAP_NESTED_VTX;

    g_nw.cpu_count = NwCpuCount();
    g_nw.cpus = (NW_CPU_STATE*)NwAllocZeroedNonPaged(sizeof(NW_CPU_STATE) * g_nw.cpu_count, NW_POOL_TAG);
    if (!g_nw.cpus) return STATUS_INSUFFICIENT_RESOURCES;

    for (ULONG32 i = 0; i < g_nw.cpu_count; ++i) {
        NW_AFF_PREV prev;
        if (!NwPinToCpu(i, &prev)) continue;
        BOOLEAN ok = NwEnableVmxOnCurrentCpu(&g_nw.cpus[i]);
        NwUnpinCpu(&prev);
        if (!ok) {
            /* Graceful passive fallback on auto-start (e.g. Hyper-V active or BIOS locked VT-x off):
             * roll back any CPUs already enabled, expose caps = 0, and let user-mode fall back to WHPX/Soft-x86. */
            NwVmxGlobalShutdown();
            g_nw.capabilities = 0;
            g_nw.vmx_supported = FALSE;
            return STATUS_SUCCESS;
        }
    }

    g_nw.vmx_supported = TRUE;
    return STATUS_SUCCESS;
#endif
}

void NwVmxGlobalShutdown(void) {
    if (!g_nw.cpus) return;
    for (ULONG32 i = 0; i < g_nw.cpu_count; ++i) {
        if (!g_nw.cpus[i].vmx_enabled) continue;
        NW_AFF_PREV prev;
        BOOLEAN disabled = FALSE;
        if (NwPinToCpu(i, &prev)) {
            __vmx_off();
            __writecr4(__readcr4() & ~(ULONG64)(1ULL << 13));
            NwUnpinCpu(&prev);
            disabled = TRUE;
        }
        /* Never free VMXON region if VMXOFF could not execute on that CPU */
        if (disabled && g_nw.cpus[i].vmxon_va) {
            MmFreeContiguousMemory(g_nw.cpus[i].vmxon_va);
            g_nw.cpus[i].vmxon_va = NULL;
            g_nw.cpus[i].vmxon_pa = 0;
        }
        g_nw.cpus[i].vmx_enabled = FALSE;
    }
    ExFreePoolWithTag(g_nw.cpus, NW_POOL_TAG);
    g_nw.cpus = NULL;
    g_nw.vmx_supported = FALSE;
}

NTSTATUS NwVcpuInit(NW_VM* vm, ULONG32 vcpu_id) {
    if (vcpu_id >= NW_MAX_VCPUS) return STATUS_INVALID_PARAMETER;

    ExAcquireFastMutex(&vm->lock);
    NW_VCPU* v = &vm->vcpus[vcpu_id];
    if (v->active) {
        ExReleaseFastMutex(&vm->lock);
        return STATUS_ALREADY_REGISTERED;
    }

    RtlZeroMemory(v, sizeof(*v));
    ExInitializeFastMutex(&v->lock);

    PHYSICAL_ADDRESS low = { 0 }, high, align = { 0 };
    high.QuadPart = -1LL;
    v->vmcs_va = MmAllocateContiguousMemorySpecifyCache(PAGE_SIZE, low, high, align, MmCached);
    v->msr_bitmap_va = MmAllocateContiguousMemorySpecifyCache(PAGE_SIZE, low, high, align, MmCached);
    /* Allocate +16 bytes so FXSAVE64/FXRSTOR64 buffers are strictly 16-byte aligned even under Driver Verifier */
    v->guest_fx_raw = NwAllocZeroedNonPaged(512 + 16, NW_POOL_TAG);
    v->host_fx_raw  = NwAllocZeroedNonPaged(512 + 16, NW_POOL_TAG);
    if (!v->vmcs_va || !v->msr_bitmap_va || !v->guest_fx_raw || !v->host_fx_raw) {
        if (v->vmcs_va) { MmFreeContiguousMemory(v->vmcs_va); v->vmcs_va = NULL; }
        if (v->msr_bitmap_va) { MmFreeContiguousMemory(v->msr_bitmap_va); v->msr_bitmap_va = NULL; }
        if (v->guest_fx_raw) { ExFreePoolWithTag(v->guest_fx_raw, NW_POOL_TAG); v->guest_fx_raw = NULL; }
        if (v->host_fx_raw) { ExFreePoolWithTag(v->host_fx_raw, NW_POOL_TAG); v->host_fx_raw = NULL; }
        ExReleaseFastMutex(&vm->lock);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    v->guest_fx_va = (PVOID)(((ULONG_PTR)v->guest_fx_raw + 15u) & ~(ULONG_PTR)15u);
    v->host_fx_va  = (PVOID)(((ULONG_PTR)v->host_fx_raw + 15u) & ~(ULONG_PTR)15u);
    *(PUSHORT)((PUCHAR)v->guest_fx_va + 0)   = 0x037Fu; /* Default x87 FCW */
    *(PULONG32)((PUCHAR)v->guest_fx_va + 24) = 0x1F80u; /* Default SSE MXCSR */

    RtlZeroMemory(v->vmcs_va, PAGE_SIZE);
    *(PULONG32)v->vmcs_va = g_nw.vmx_revision_id;
    v->vmcs_pa = (ULONG64)MmGetPhysicalAddress(v->vmcs_va).QuadPart;

    /* Intercept all MSR reads/writes by default so guest cannot corrupt host MSRs */
    RtlFillMemory(v->msr_bitmap_va, PAGE_SIZE, 0xFF);
    v->msr_bitmap_pa = (ULONG64)MmGetPhysicalAddress(v->msr_bitmap_va).QuadPart;

    v->vcpu_id = vcpu_id;
    v->guest_rip = 0xFFF0ULL;
    v->guest_rflags = 0x2ULL;
    v->guest_apic_base = 0xFEE00900ULL;
    v->guest_mtrr_def_type = 0ULL; /* Reset state: MTRR disabled until firmware programs it */
    v->guest_pat = 0x0007040600070406ULL;
    NwInitDefaultSregs(&v->cached_sregs);
    NwNestedVmxInitVcpu(v);
    v->active = TRUE;
    ExReleaseFastMutex(&vm->lock);
    return STATUS_SUCCESS;
}

void NwVcpuDestroy(NW_VCPU* vcpu) {
    if (!vcpu || !vcpu->active) return;
    NwNestedVmxDestroyVcpu(vcpu);
    if (vcpu->vmcs_va) {
        MmFreeContiguousMemory(vcpu->vmcs_va);
        vcpu->vmcs_va = NULL;
        vcpu->vmcs_pa = 0;
    }
    if (vcpu->msr_bitmap_va) {
        MmFreeContiguousMemory(vcpu->msr_bitmap_va);
        vcpu->msr_bitmap_va = NULL;
        vcpu->msr_bitmap_pa = 0;
    }
    if (vcpu->guest_fx_raw) {
        ExFreePoolWithTag(vcpu->guest_fx_raw, NW_POOL_TAG);
        vcpu->guest_fx_raw = NULL;
        vcpu->guest_fx_va = NULL;
    }
    if (vcpu->host_fx_raw) {
        ExFreePoolWithTag(vcpu->host_fx_raw, NW_POOL_TAG);
        vcpu->host_fx_raw = NULL;
        vcpu->host_fx_va = NULL;
    }
    vcpu->active = FALSE;
}

NTSTATUS NwVcpuGetRegs(NW_VCPU* vcpu, struct nw_regs* regs) {
    ExAcquireFastMutex(&vcpu->lock);
    regs->rax = vcpu->gprs.rax; regs->rbx = vcpu->gprs.rbx;
    regs->rcx = vcpu->gprs.rcx; regs->rdx = vcpu->gprs.rdx;
    regs->rsi = vcpu->gprs.rsi; regs->rdi = vcpu->gprs.rdi;
    regs->rbp = vcpu->gprs.rbp; regs->rsp = vcpu->guest_rsp;
    regs->r8  = vcpu->gprs.r8;  regs->r9  = vcpu->gprs.r9;
    regs->r10 = vcpu->gprs.r10; regs->r11 = vcpu->gprs.r11;
    regs->r12 = vcpu->gprs.r12; regs->r13 = vcpu->gprs.r13;
    regs->r14 = vcpu->gprs.r14; regs->r15 = vcpu->gprs.r15;
    regs->rip = vcpu->guest_rip;
    regs->rflags = vcpu->guest_rflags;
    ExReleaseFastMutex(&vcpu->lock);
    return STATUS_SUCCESS;
}

NTSTATUS NwVcpuSetRegs(NW_VCPU* vcpu, const struct nw_regs* regs) {
    ExAcquireFastMutex(&vcpu->lock);
    vcpu->gprs.rax = regs->rax; vcpu->gprs.rbx = regs->rbx;
    vcpu->gprs.rcx = regs->rcx; vcpu->gprs.rdx = regs->rdx;
    vcpu->gprs.rsi = regs->rsi; vcpu->gprs.rdi = regs->rdi;
    vcpu->gprs.rbp = regs->rbp; vcpu->guest_rsp = regs->rsp;
    vcpu->gprs.r8  = regs->r8;  vcpu->gprs.r9  = regs->r9;
    vcpu->gprs.r10 = regs->r10; vcpu->gprs.r11 = regs->r11;
    vcpu->gprs.r12 = regs->r12; vcpu->gprs.r13 = regs->r13;
    vcpu->gprs.r14 = regs->r14; vcpu->gprs.r15 = regs->r15;
    vcpu->guest_rip = regs->rip;
    vcpu->guest_rflags = regs->rflags | 0x2ULL;
    ExReleaseFastMutex(&vcpu->lock);
    return STATUS_SUCCESS;
}

NTSTATUS NwVcpuGetSregs(NW_VCPU* vcpu, struct nw_sregs* sregs) {
    ExAcquireFastMutex(&vcpu->lock);
    *sregs = vcpu->cached_sregs;
    sregs->cr2 = vcpu->guest_cr2;
    sregs->cr8 = vcpu->guest_cr8;
    sregs->apic_base = vcpu->guest_apic_base;
    ExReleaseFastMutex(&vcpu->lock);
    return STATUS_SUCCESS;
}

NTSTATUS NwVcpuSetSregs(NW_VCPU* vcpu, const struct nw_sregs* sregs) {
    ExAcquireFastMutex(&vcpu->lock);
    vcpu->cached_sregs = *sregs;
    vcpu->guest_cr2 = sregs->cr2;
    vcpu->guest_cr8 = sregs->cr8;
    vcpu->guest_apic_base = sregs->apic_base;
    ExReleaseFastMutex(&vcpu->lock);
    return STATUS_SUCCESS;
}

static void NwProgramVmcsHostState(void) {
    NW_DT_REG gdtr = { 0 }, idtr = { 0 };
    NwAsmSgdt(&gdtr);
    NwAsmSidt(&idtr);

    USHORT tr = NwAsmReadTr();
    __vmx_vmwrite(VMCS_HOST_ES_SEL, NwAsmReadEs() & 0xF8u);
    __vmx_vmwrite(VMCS_HOST_CS_SEL, NwAsmReadCs() & 0xF8u);
    __vmx_vmwrite(VMCS_HOST_SS_SEL, NwAsmReadSs() & 0xF8u);
    __vmx_vmwrite(VMCS_HOST_DS_SEL, NwAsmReadDs() & 0xF8u);
    __vmx_vmwrite(VMCS_HOST_FS_SEL, NwAsmReadFs() & 0xF8u);
    __vmx_vmwrite(VMCS_HOST_GS_SEL, NwAsmReadGs() & 0xF8u);
    __vmx_vmwrite(VMCS_HOST_TR_SEL, tr & 0xF8u);

    __vmx_vmwrite(VMCS_HOST_CR0, __readcr0());
    __vmx_vmwrite(VMCS_HOST_CR3, __readcr3());
    __vmx_vmwrite(VMCS_HOST_CR4, __readcr4());
    __vmx_vmwrite(VMCS_HOST_FS_BASE, NwReadMsr(IA32_FS_BASE));
    __vmx_vmwrite(VMCS_HOST_GS_BASE, NwReadMsr(IA32_GS_BASE));
    __vmx_vmwrite(VMCS_HOST_TR_BASE, NwGetSegmentBaseFromGdt(gdtr.base, gdtr.limit, tr));
    __vmx_vmwrite(VMCS_HOST_GDTR_BASE, gdtr.base);
    __vmx_vmwrite(VMCS_HOST_IDTR_BASE, idtr.base);

    __vmx_vmwrite(VMCS_HOST_SYSENTER_CS, NwReadMsr(IA32_SYSENTER_CS));
    __vmx_vmwrite(VMCS_HOST_SYSENTER_ESP, NwReadMsr(IA32_SYSENTER_ESP));
    __vmx_vmwrite(VMCS_HOST_SYSENTER_EIP, NwReadMsr(IA32_SYSENTER_EIP));
    __vmx_vmwrite(VMCS_HOST_IA32_EFER, NwReadMsr(IA32_EFER));
}

static void NwProgramVmcsControlsAndGuest(NW_VM* vm, NW_VCPU* vcpu, BOOLEAN request_irq_win) {
    ULONG64 vmx_basic = NwReadMsr(IA32_VMX_BASIC);
    BOOLEAN use_true = (vmx_basic & (1ULL << 55)) != 0;

    ULONG32 pin = NwAdjustControls(
        PIN_BASED_EXT_INT_EXIT | PIN_BASED_NMI_EXITING,
        use_true ? IA32_VMX_TRUE_PINBASED_CTLS : IA32_VMX_PINBASED_CTLS);

    BOOLEAN want_irq_win = request_irq_win || (vcpu->has_pending_irq && ((vcpu->guest_rflags & 0x200ULL) == 0));
    ULONG32 proc_want = CPU_BASED_HLT_EXITING
                      | CPU_BASED_CR8_LOAD_EXITING
                      | CPU_BASED_CR8_STORE_EXITING
                      | CPU_BASED_UNCOND_IO_EXITING
                      | CPU_BASED_USE_MSR_BITMAPS
                      | CPU_BASED_ACTIVATE_SECONDARY;
    if (want_irq_win) proc_want |= CPU_BASED_INTR_WINDOW_EXITING;

    ULONG32 proc = NwAdjustControls(
        proc_want,
        use_true ? IA32_VMX_TRUE_PROCBASED_CTLS : IA32_VMX_PROCBASED_CTLS);

    ULONG32 proc2_want = CPU_BASED2_ENABLE_EPT;
    if (g_nw.capabilities & NW_CAP_UNRESTRICTED_GUEST) proc2_want |= CPU_BASED2_UNRESTRICTED_GUEST;
    if (g_nw.capabilities & NW_CAP_VPID)               proc2_want |= CPU_BASED2_ENABLE_VPID;
    ULONG32 proc2 = NwAdjustControls(proc2_want, IA32_VMX_PROCBASED_CTLS2);

    ULONG32 exit_ctls = NwAdjustControls(
        VM_EXIT_HOST_ADDR_SPACE_SIZE | VM_EXIT_SAVE_IA32_EFER | VM_EXIT_LOAD_IA32_EFER,
        use_true ? IA32_VMX_TRUE_EXIT_CTLS : IA32_VMX_EXIT_CTLS);

    BOOLEAN is_long_mode = ((vcpu->cached_sregs.efer & (1ULL << 10)) != 0)
                        || (((vcpu->cached_sregs.efer & (1ULL << 8)) != 0) && ((vcpu->cached_sregs.cr0 & (1ULL << 31)) != 0));
    ULONG32 entry_want = VM_ENTRY_LOAD_IA32_EFER;
    if (is_long_mode) entry_want |= VM_ENTRY_IA32E_MODE;
    ULONG32 entry_ctls = NwAdjustControls(
        entry_want,
        use_true ? IA32_VMX_TRUE_ENTRY_CTLS : IA32_VMX_ENTRY_CTLS);

    __vmx_vmwrite(VMCS_PIN_BASED_CTLS, pin);
    __vmx_vmwrite(VMCS_CPU_BASED_CTLS, proc);
    __vmx_vmwrite(VMCS_CPU_BASED_CTLS2, proc2);
    __vmx_vmwrite(VMCS_VM_EXIT_CTLS, exit_ctls);
    __vmx_vmwrite(VMCS_VM_ENTRY_CTLS, entry_ctls);
    __vmx_vmwrite(VMCS_EXCEPTION_BITMAP, 0);
    __vmx_vmwrite(VMCS_MSR_BITMAP, vcpu->msr_bitmap_pa);
    ULONG64 active_eptp = (vcpu->nested.in_l2 && vcpu->nested.shadow_ept_active && vcpu->nested.shadow_eptp)
                        ? vcpu->nested.shadow_eptp : vm->eptp;
    __vmx_vmwrite(VMCS_EPT_POINTER, active_eptp);
    if (proc2 & CPU_BASED2_ENABLE_VPID) {
        __vmx_vmwrite(VMCS_VPID, (ULONG64)(vm->vm_id * 32 + vcpu->vcpu_id + 1));
    }

    /* Guest CR0/CR4 fixed-bit handling (with Unrestricted Guest, PE & PG may be 0!) */
    ULONG64 cr0_fixed0 = NwReadMsr(IA32_VMX_CR0_FIXED0);
    ULONG64 cr0_fixed1 = NwReadMsr(IA32_VMX_CR0_FIXED1);
    if (proc2 & CPU_BASED2_UNRESTRICTED_GUEST) {
        cr0_fixed0 &= ~0x80000001ULL; /* Allow PE=0 and PG=0 */
    }
    ULONG64 guest_cr0 = (vcpu->cached_sregs.cr0 | cr0_fixed0) & cr0_fixed1;

    ULONG64 cr4_fixed0 = NwReadMsr(IA32_VMX_CR4_FIXED0);
    ULONG64 cr4_fixed1 = NwReadMsr(IA32_VMX_CR4_FIXED1);
    ULONG64 guest_cr4 = (vcpu->cached_sregs.cr4 | cr4_fixed0) & cr4_fixed1;

    __vmx_vmwrite(VMCS_CR0_GUEST_HOST_MASK, 0);
    __vmx_vmwrite(VMCS_CR4_GUEST_HOST_MASK, (1ULL << 13)); /* Hide host VMXE */
    __vmx_vmwrite(VMCS_CR0_READ_SHADOW, vcpu->cached_sregs.cr0);
    __vmx_vmwrite(VMCS_CR4_READ_SHADOW, vcpu->cached_sregs.cr4);

    __vmx_vmwrite(VMCS_GUEST_CR0, guest_cr0);
    __vmx_vmwrite(VMCS_GUEST_CR3, vcpu->cached_sregs.cr3);
    __vmx_vmwrite(VMCS_GUEST_CR4, guest_cr4);
    __vmx_vmwrite(VMCS_GUEST_DR7, 0x400ULL);
    __vmx_vmwrite(VMCS_GUEST_RSP, vcpu->guest_rsp);
    __vmx_vmwrite(VMCS_GUEST_RIP, vcpu->guest_rip);
    __vmx_vmwrite(VMCS_GUEST_RFLAGS, vcpu->guest_rflags | 0x2ULL);
    __vmx_vmwrite(VMCS_GUEST_IA32_DEBUGCTL, 0);
    __vmx_vmwrite(VMCS_GUEST_IA32_EFER, is_long_mode ? (vcpu->cached_sregs.efer | 0x500ULL) : vcpu->cached_sregs.efer);
    __vmx_vmwrite(VMCS_LINK_POINTER, 0xFFFFFFFFFFFFFFFFULL);
    __vmx_vmwrite(VMCS_GUEST_ACTIVITY_STATE, 0);
    __vmx_vmwrite(VMCS_GUEST_INTERRUPTIBILITY, 0);
    __vmx_vmwrite(VMCS_GUEST_SYSENTER_CS, vcpu->guest_sysenter_cs);
    __vmx_vmwrite(VMCS_GUEST_SYSENTER_ESP, vcpu->guest_sysenter_esp);
    __vmx_vmwrite(VMCS_GUEST_SYSENTER_EIP, vcpu->guest_sysenter_eip);

    NwWriteGuestSeg(VMCS_GUEST_CS_SEL, VMCS_GUEST_CS_BASE, VMCS_GUEST_CS_LIMIT, VMCS_GUEST_CS_AR, &vcpu->cached_sregs.cs);
    NwWriteGuestSeg(VMCS_GUEST_DS_SEL, VMCS_GUEST_DS_BASE, VMCS_GUEST_DS_LIMIT, VMCS_GUEST_DS_AR, &vcpu->cached_sregs.ds);
    NwWriteGuestSeg(VMCS_GUEST_ES_SEL, VMCS_GUEST_ES_BASE, VMCS_GUEST_ES_LIMIT, VMCS_GUEST_ES_AR, &vcpu->cached_sregs.es);
    NwWriteGuestSeg(VMCS_GUEST_FS_SEL, VMCS_GUEST_FS_BASE, VMCS_GUEST_FS_LIMIT, VMCS_GUEST_FS_AR, &vcpu->cached_sregs.fs);
    NwWriteGuestSeg(VMCS_GUEST_GS_SEL, VMCS_GUEST_GS_BASE, VMCS_GUEST_GS_LIMIT, VMCS_GUEST_GS_AR, &vcpu->cached_sregs.gs);
    NwWriteGuestSeg(VMCS_GUEST_SS_SEL, VMCS_GUEST_SS_BASE, VMCS_GUEST_SS_LIMIT, VMCS_GUEST_SS_AR, &vcpu->cached_sregs.ss);
    NwWriteGuestSeg(VMCS_GUEST_TR_SEL, VMCS_GUEST_TR_BASE, VMCS_GUEST_TR_LIMIT, VMCS_GUEST_TR_AR, &vcpu->cached_sregs.tr);
    NwWriteGuestSeg(VMCS_GUEST_LDTR_SEL, VMCS_GUEST_LDTR_BASE, VMCS_GUEST_LDTR_LIMIT, VMCS_GUEST_LDTR_AR, &vcpu->cached_sregs.ldt);

    __vmx_vmwrite(VMCS_GUEST_GDTR_BASE, vcpu->cached_sregs.gdt.base);
    __vmx_vmwrite(VMCS_GUEST_GDTR_LIMIT, vcpu->cached_sregs.gdt.limit);
    __vmx_vmwrite(VMCS_GUEST_IDTR_BASE, vcpu->cached_sregs.idt.base);
    __vmx_vmwrite(VMCS_GUEST_IDTR_LIMIT, vcpu->cached_sregs.idt.limit);

    /* Inject pending external IRQ only when guest IF=1 (or non-external exception/NMI) */
    if (vcpu->has_pending_irq && (vcpu->pending_irq.type != 0 || ((vcpu->guest_rflags & 0x200ULL) != 0))) {
        ULONG32 info = (vcpu->pending_irq.vector & 0xFFu)
                     | ((vcpu->pending_irq.type & 0x7u) << 8)
                     | (1u << 31);
        if (vcpu->pending_irq.has_error_code) {
            info |= (1u << 11);
            __vmx_vmwrite(VMCS_VM_ENTRY_EXCEPTION_ERR, vcpu->pending_irq.error_code);
        }
        __vmx_vmwrite(VMCS_VM_ENTRY_INTR_INFO, info);
        vcpu->has_pending_irq = FALSE;
    } else {
        __vmx_vmwrite(VMCS_VM_ENTRY_INTR_INFO, 0);
    }
}

static void NwSyncGuestStateFromVmcs(NW_VCPU* vcpu) {
    size_t v = 0;
    __vmx_vmread(VMCS_GUEST_RIP, &v);    vcpu->guest_rip = (ULONG64)v;
    __vmx_vmread(VMCS_GUEST_RSP, &v);    vcpu->guest_rsp = (ULONG64)v;
    __vmx_vmread(VMCS_GUEST_RFLAGS, &v); vcpu->guest_rflags = (ULONG64)v;
    __vmx_vmread(VMCS_GUEST_CR0, &v);    vcpu->cached_sregs.cr0 = (ULONG64)v;
    __vmx_vmread(VMCS_GUEST_CR3, &v);    vcpu->cached_sregs.cr3 = (ULONG64)v;
    __vmx_vmread(VMCS_GUEST_CR4, &v);    vcpu->cached_sregs.cr4 = (ULONG64)v & ~(1ULL << 13);
    __vmx_vmread(VMCS_GUEST_IA32_EFER, &v); vcpu->cached_sregs.efer = (ULONG64)v;

    NwReadGuestSeg(VMCS_GUEST_CS_SEL, VMCS_GUEST_CS_BASE, VMCS_GUEST_CS_LIMIT, VMCS_GUEST_CS_AR, &vcpu->cached_sregs.cs);
    NwReadGuestSeg(VMCS_GUEST_DS_SEL, VMCS_GUEST_DS_BASE, VMCS_GUEST_DS_LIMIT, VMCS_GUEST_DS_AR, &vcpu->cached_sregs.ds);
    NwReadGuestSeg(VMCS_GUEST_ES_SEL, VMCS_GUEST_ES_BASE, VMCS_GUEST_ES_LIMIT, VMCS_GUEST_ES_AR, &vcpu->cached_sregs.es);
    NwReadGuestSeg(VMCS_GUEST_FS_SEL, VMCS_GUEST_FS_BASE, VMCS_GUEST_FS_LIMIT, VMCS_GUEST_FS_AR, &vcpu->cached_sregs.fs);
    NwReadGuestSeg(VMCS_GUEST_GS_SEL, VMCS_GUEST_GS_BASE, VMCS_GUEST_GS_LIMIT, VMCS_GUEST_GS_AR, &vcpu->cached_sregs.gs);
    NwReadGuestSeg(VMCS_GUEST_SS_SEL, VMCS_GUEST_SS_BASE, VMCS_GUEST_SS_LIMIT, VMCS_GUEST_SS_AR, &vcpu->cached_sregs.ss);
    NwReadGuestSeg(VMCS_GUEST_TR_SEL, VMCS_GUEST_TR_BASE, VMCS_GUEST_TR_LIMIT, VMCS_GUEST_TR_AR, &vcpu->cached_sregs.tr);
    NwReadGuestSeg(VMCS_GUEST_LDTR_SEL, VMCS_GUEST_LDTR_BASE, VMCS_GUEST_LDTR_LIMIT, VMCS_GUEST_LDTR_AR, &vcpu->cached_sregs.ldt);

    __vmx_vmread(VMCS_GUEST_GDTR_BASE, &v);  vcpu->cached_sregs.gdt.base = (ULONG64)v;
    __vmx_vmread(VMCS_GUEST_GDTR_LIMIT, &v); vcpu->cached_sregs.gdt.limit = (nw_u16)v;
    __vmx_vmread(VMCS_GUEST_IDTR_BASE, &v);  vcpu->cached_sregs.idt.base = (ULONG64)v;
    __vmx_vmread(VMCS_GUEST_IDTR_LIMIT, &v); vcpu->cached_sregs.idt.limit = (nw_u16)v;
    __vmx_vmread(VMCS_GUEST_SYSENTER_CS, &v);  vcpu->guest_sysenter_cs = (ULONG64)v;
    __vmx_vmread(VMCS_GUEST_SYSENTER_ESP, &v); vcpu->guest_sysenter_esp = (ULONG64)v;
    __vmx_vmread(VMCS_GUEST_SYSENTER_EIP, &v); vcpu->guest_sysenter_eip = (ULONG64)v;
}

static BOOLEAN NwIsCanonicalAddr(ULONG64 addr) {
    LONG64 s = (LONG64)addr;
    return ((s >> 47) == 0) || ((s >> 47) == -1);
}

static ULONG64* NwGuestGprPtr(NW_VCPU* vcpu, ULONG32 idx) {
    switch (idx & 15u) {
        case 0:  return &vcpu->gprs.rax; case 1:  return &vcpu->gprs.rcx;
        case 2:  return &vcpu->gprs.rdx; case 3:  return &vcpu->gprs.rbx;
        case 4:  return &vcpu->guest_rsp; case 5: return &vcpu->gprs.rbp;
        case 6:  return &vcpu->gprs.rsi; case 7:  return &vcpu->gprs.rdi;
        case 8:  return &vcpu->gprs.r8;  case 9:  return &vcpu->gprs.r9;
        case 10: return &vcpu->gprs.r10; case 11: return &vcpu->gprs.r11;
        case 12: return &vcpu->gprs.r12; case 13: return &vcpu->gprs.r13;
        case 14: return &vcpu->gprs.r14; case 15: return &vcpu->gprs.r15;
    }
    return &vcpu->gprs.rax;
}

void NwProgramVmcsHostStatePublic(void) { NwProgramVmcsHostState(); }
void NwProgramVmcsControlsAndGuestPublic(NW_VM* vm, NW_VCPU* vcpu, BOOLEAN request_irq_win) {
    NwProgramVmcsControlsAndGuest(vm, vcpu, request_irq_win);
}
void NwSyncGuestStateFromVmcsPublic(NW_VCPU* vcpu) { NwSyncGuestStateFromVmcs(vcpu); }
ULONG64* NwGuestGprPtrPublic(NW_VCPU* vcpu, ULONG32 idx) { return NwGuestGprPtr(vcpu, idx); }

NTSTATUS NwVcpuRun(NW_VM* vm, NW_VCPU* vcpu, struct nw_run_vcpu* run) {
    if (!g_nw.vmx_supported) return STATUS_NOT_SUPPORTED;

    ExAcquireFastMutex(&vcpu->lock);

    /* Pin thread to current logical CPU and raise to DISPATCH_LEVEL so VMCS is never preempted */
    NW_AFF_PREV prev;
    if (!NwPinToCpu(NwCurrentCpuIndex(), &prev)) {
        ExReleaseFastMutex(&vcpu->lock);
        return STATUS_HV_OPERATION_FAILED;
    }

    KIRQL old_irql = PASSIVE_LEVEL;
    KeRaiseIrql(DISPATCH_LEVEL, &old_irql);

    NW_DT_REG saved_gdtr = { 0 }, saved_idtr = { 0 };
    NwAsmSgdt(&saved_gdtr);
    NwAsmSidt(&saved_idtr);

    ULONG64* active_vmcs_pa = vcpu->nested.in_l2 ? &vcpu->nested.vmcs02_pa : &vcpu->vmcs_pa;
    if (__vmx_vmclear(active_vmcs_pa) != 0 || __vmx_vmptrld(active_vmcs_pa) != 0) {
        KeLowerIrql(old_irql);
        NwUnpinCpu(&prev);
        ExReleaseFastMutex(&vcpu->lock);
        return STATUS_HV_OPERATION_FAILED;
    }
    vcpu->gprs.launched = 0;

    NwProgramVmcsHostState();
    NwProgramVmcsControlsAndGuest(vm, vcpu, run->request_interrupt_window != 0);

    /* Flush EPT context for this VM (or Shadow EPT02 when resuming an L2 guest) */
    ULONG64 flush_eptp = (vcpu->nested.in_l2 && vcpu->nested.shadow_ept_active && vcpu->nested.shadow_eptp)
                       ? vcpu->nested.shadow_eptp : vm->eptp;
    struct { ULONG64 eptp; ULONG64 zero; } invept_desc = { flush_eptp, 0 };
    NwAsmInvept(1, &invept_desc);

    BOOLEAN keep_running = TRUE;
    ULONG32 loop_guard = 0;

    while (keep_running && loop_guard++ < 16) {
        /* Strictly isolate ALL non-VMCS host CPU state (CR8/IRQL, CR2, SWAPGS/KERNEL_GS_BASE,
         * SYSCALL MSRs, FXSAVE64 FPU/XMM, GDTR/IDTR) with interrupts disabled across VM-Entry/Exit! */
        NwCli();
        ULONG64 host_cr2   = __readcr2();
        ULONG64 host_kgs   = NwReadMsr(IA32_KERNEL_GS_BASE);
        ULONG64 host_star  = NwReadMsr(IA32_STAR);
        ULONG64 host_lstar = NwReadMsr(IA32_LSTAR);
        ULONG64 host_cstar = NwReadMsr(IA32_CSTAR);
        ULONG64 host_fmask = NwReadMsr(IA32_FMASK);
        NwAsmFxSave(vcpu->host_fx_va);

        /* NOTE: Physical CR8 (Local APIC TPR) is NEVER written with guest CR8!
         * Guest CR8 reads/writes are cleanly trapped via CR8_LOAD/STORE_EXITING so
         * guest MOV CR8, 15 (HIGH_LEVEL) can NEVER block host clock interrupts! */
        NwAsmFxRstor(vcpu->guest_fx_va);
        __writecr2(vcpu->guest_cr2);
        NwWriteMsr(IA32_KERNEL_GS_BASE, vcpu->guest_kernel_gs_base);
        NwWriteMsr(IA32_STAR,  vcpu->guest_star);
        NwWriteMsr(IA32_LSTAR, vcpu->guest_lstar);
        NwWriteMsr(IA32_CSTAR, vcpu->guest_cstar);
        NwWriteMsr(IA32_FMASK, vcpu->guest_fmask);

        ULONG64 rc = NwAsmVmxRun(&vcpu->gprs);

        /* Save guest non-VMCS state & restore exact host CPU state BEFORE re-enabling interrupts */
        vcpu->guest_cr2 = __readcr2();
        vcpu->guest_kernel_gs_base = NwReadMsr(IA32_KERNEL_GS_BASE);
        NwAsmFxSave(vcpu->guest_fx_va);

        NwAsmLgdt(&saved_gdtr);
        NwAsmLidt(&saved_idtr);
        __writecr2(host_cr2);
        NwWriteMsr(IA32_KERNEL_GS_BASE, host_kgs);
        NwWriteMsr(IA32_STAR,  host_star);
        NwWriteMsr(IA32_LSTAR, host_lstar);
        NwWriteMsr(IA32_CSTAR, host_cstar);
        NwWriteMsr(IA32_FMASK, host_fmask);
        NwAsmFxRstor(vcpu->host_fx_va);
        NwSti();

        if (rc != 0) {
            size_t err_code = 0;
            __vmx_vmread(VMCS_VM_INSTR_ERROR, &err_code);
            if (vcpu->nested.in_l2) {
                /* Reflect L2 VM-entry failure cleanly back to L1 guest hypervisor */
                NwNestedReflectL2Exit(vm, vcpu, (ULONG32)(VMX_EXIT_ENTRY_FAIL_GUEST | (1u << 31)),
                                      (ULONG64)err_code, 0, 0);
                continue;
            }
            run->exit_reason = NW_EXIT_FAIL_ENTRY;
            run->u.fail_entry.hardware_entry_failure_reason = (rc << 32) | (ULONG64)err_code;
            break;
        }

        size_t reason_raw = 0, qual = 0, ilen = 0, iinfo = 0, exit_intr = 0;
        __vmx_vmread(VMCS_EXIT_REASON, &reason_raw);
        __vmx_vmread(VMCS_EXIT_QUALIFICATION, &qual);
        __vmx_vmread(VMCS_EXIT_INSTR_LEN, &ilen);
        __vmx_vmread(VMCS_EXIT_INSTR_INFO, &iinfo);
        __vmx_vmread(VMCS_EXIT_INTR_INFO, &exit_intr);

        ULONG32 basic_reason = (ULONG32)(reason_raw & 0xFFFFu);
        NwSyncGuestStateFromVmcs(vcpu);

        /* If an L2 nested guest exited, reflect it back to L1's VM-exit handler */
        if (vcpu->nested.in_l2 &&
            NwNestedReflectL2Exit(vm, vcpu, basic_reason, (ULONG64)qual, (ULONG32)ilen, (ULONG32)exit_intr)) {
            continue;
        }

        /* Keep VM_ENTRY_IA32E_MODE synchronized whenever guest transitions 32-bit <-> 64-bit */
        {
            ULONG64 vmx_basic_cur = NwReadMsr(IA32_VMX_BASIC);
            BOOLEAN use_true_cur = (vmx_basic_cur & (1ULL << 55)) != 0;
            BOOLEAN lm = ((vcpu->cached_sregs.efer & (1ULL << 10)) != 0)
                      || (((vcpu->cached_sregs.efer & (1ULL << 8)) != 0) && ((vcpu->cached_sregs.cr0 & (1ULL << 31)) != 0));
            ULONG32 ew = VM_ENTRY_LOAD_IA32_EFER | (lm ? VM_ENTRY_IA32E_MODE : 0u);
            __vmx_vmwrite(VMCS_VM_ENTRY_CTLS,
                NwAdjustControls(ew, use_true_cur ? IA32_VMX_TRUE_ENTRY_CTLS : IA32_VMX_ENTRY_CTLS));
        }

        run->hw_exit_reason = (nw_u32)reason_raw;
        run->hw_exit_qualification = (nw_u64)qual;
        run->rip = vcpu->guest_rip;
        run->instruction_length = (nw_u32)ilen;
        run->if_flag = (vcpu->guest_rflags & 0x200ULL) ? 1 : 0;
        run->ready_for_interrupt_injection = run->if_flag;

        switch (basic_reason) {
            case VMX_EXIT_EXTERNAL_INTERRUPT:
                /* Drop back to PASSIVE_LEVEL immediately so host Windows DPCs & clock watchdog
                 * run cleanly (prevents 0x133 DPC_WATCHDOG_VIOLATION on CPU-bound guest workloads!). */
                run->exit_reason = NW_EXIT_CANCELLED;
                keep_running = FALSE;
                break;

            case VMX_EXIT_CPUID: {
                ULONG32 leaf = (ULONG32)vcpu->gprs.rax;
                ULONG32 sub  = (ULONG32)vcpu->gprs.rcx;
                int regs[4] = { 0 };
                if (leaf == 0x40000000u) {
                    /* KVM/NoWare Hypervisor CPUID leaf */
                    regs[0] = 0x40000001;
                    regs[1] = 0x61576F4E; /* "NoWa" */
                    regs[2] = 0x56486572; /* "reHV" */
                    regs[3] = 0x00000000;
                } else {
                    __cpuidex(regs, (int)leaf, (int)sub);
                    if (leaf == 1) {
                        regs[1] = (regs[1] & 0x0000FFFF) | ((int)(vcpu->vcpu_id & 0xFF) << 24) | (1 << 16); /* APIC ID = vcpu_id */
                        if (vm->nested_vtx_enabled) {
                            regs[2] |= (1 << 5);  /* Expose Nested Intel VT-x to L1 guest! */
                        } else {
                            regs[2] &= ~(1 << 5); /* Hide VMX */
                        }
                        regs[2] &= ~(1 << 12); /* Hide FMA */
                        regs[2] &= ~(1 << 17); /* Hide PCID */
                        regs[2] &= ~(1 << 21); /* Hide x2APIC so guest uses standard MMIO xAPIC */
                        regs[2] &= ~(1 << 26); /* Hide XSAVE (guest FPU/SSE isolated via FXSAVE64) */
                        regs[2] &= ~(1 << 27); /* Hide OSXSAVE */
                        regs[2] &= ~(1 << 28); /* Hide AVX */
                        regs[2] &= ~(1 << 29); /* Hide F16C */
                        regs[2] |=  (1 << 31); /* Hypervisor present bit */
                    } else if (leaf == 7 && sub == 0) {
                        regs[1] &= ~(1 << 5);  /* Hide AVX2 */
                        regs[1] &= ~(1 << 14); /* Hide MPX */
                        regs[1] &= ~((1 << 16) | (1 << 17) | (1 << 21) | (1 << 26) | (1 << 27) | (1 << 28) | (1 << 30) | (1 << 31)); /* Hide AVX-512 */
                        regs[2] &= ~((1 << 3) | (1 << 4) | (1 << 16)); /* Hide PKU/OSPKE/LA57 */
                    } else if (leaf == 0x0Du) {
                        regs[0] = regs[1] = regs[2] = regs[3] = 0; /* XSAVE disabled */
                    } else if (leaf == 0x0Bu || leaf == 0x1Fu) {
                        regs[3] = (int)vcpu->vcpu_id; /* x2APIC ID matches LocalAPIC ID */
                    } else if (leaf == 0x80000001u) {
                        regs[3] &= ~(1 << 27); /* Hide RDTSCP */
                    } else if (leaf == 0x80000008u) {
                        /* Cap guest MAXPHYADDR to 36 bits (64 GB) matching Ivy Bridge EPT */
                        if ((regs[0] & 0xFF) > 36) {
                            regs[0] = (regs[0] & ~0xFF) | 36;
                        }
                    }
                }
                vcpu->gprs.rax = (ULONG32)regs[0];
                vcpu->gprs.rbx = (ULONG32)regs[1];
                vcpu->gprs.rcx = (ULONG32)regs[2];
                vcpu->gprs.rdx = (ULONG32)regs[3];
                vcpu->guest_rip += ilen;
                __vmx_vmwrite(VMCS_GUEST_RIP, vcpu->guest_rip);
                break;
            }

            case VMX_EXIT_VMCLEAR:
            case VMX_EXIT_VMLAUNCH:
            case VMX_EXIT_VMPTRLD:
            case VMX_EXIT_VMPTRST:
            case VMX_EXIT_VMREAD:
            case VMX_EXIT_VMRESUME:
            case VMX_EXIT_VMWRITE:
            case VMX_EXIT_VMXOFF:
            case VMX_EXIT_VMXON:
            case VMX_EXIT_INVEPT:
            case VMX_EXIT_INVVPID: {
                if (!NwNestedHandleVmxInstruction(vm, vcpu, basic_reason, (ULONG64)qual, (ULONG32)iinfo, (ULONG32)ilen)) {
                    run->exit_reason = NW_EXIT_UNKNOWN;
                    keep_running = FALSE;
                }
                break;
            }

            case VMX_EXIT_CR_ACCESS: {
                ULONG32 cr_num  = (ULONG32)(qual & 0xFu);
                ULONG32 ac_type = (ULONG32)((qual >> 4) & 0x3u);
                ULONG32 gpr_idx = (ULONG32)((qual >> 8) & 0xFu);
                ULONG64* gpr = NwGuestGprPtr(vcpu, gpr_idx);
                if (cr_num == 4 && ac_type == 0) {
                    /* MOV CR4, reg: preserve guest CR4.VMXE shadow when nested VT-x is enabled */
                    ULONG64 val = vm->nested_vtx_enabled ? *gpr : (*gpr & ~(1ULL << 13));
                    ULONG64 cr4_f0 = NwReadMsr(IA32_VMX_CR4_FIXED0);
                    ULONG64 cr4_f1 = NwReadMsr(IA32_VMX_CR4_FIXED1);
                    vcpu->cached_sregs.cr4 = val;
                    __vmx_vmwrite(VMCS_CR4_READ_SHADOW, val);
                    __vmx_vmwrite(VMCS_GUEST_CR4, (val | cr4_f0) & cr4_f1);
                } else if (cr_num == 4 && ac_type == 1) {
                    *gpr = vcpu->cached_sregs.cr4;
                    if (gpr_idx == 4) __vmx_vmwrite(VMCS_GUEST_RSP, vcpu->guest_rsp);
                } else if (cr_num == 0 && ac_type == 0) {
                    ULONG64 cr0_f0 = NwReadMsr(IA32_VMX_CR0_FIXED0) & ~0x80000001ULL;
                    ULONG64 cr0_f1 = NwReadMsr(IA32_VMX_CR0_FIXED1);
                    vcpu->cached_sregs.cr0 = *gpr;
                    __vmx_vmwrite(VMCS_CR0_READ_SHADOW, *gpr);
                    __vmx_vmwrite(VMCS_GUEST_CR0, (*gpr | cr0_f0) & cr0_f1);
                } else if (cr_num == 3 && ac_type == 0) {
                    vcpu->cached_sregs.cr3 = *gpr;
                    __vmx_vmwrite(VMCS_GUEST_CR3, *gpr);
                } else if (cr_num == 8 && ac_type == 0) {
                    /* Virtualized CR8 (TPR): NEVER touches physical Local APIC TPR! */
                    vcpu->guest_cr8 = (*gpr) & 0xFULL;
                } else if (cr_num == 8 && ac_type == 1) {
                    *gpr = vcpu->guest_cr8 & 0xFULL;
                    if (gpr_idx == 4) __vmx_vmwrite(VMCS_GUEST_RSP, vcpu->guest_rsp);
                }
                vcpu->guest_rip += ilen;
                __vmx_vmwrite(VMCS_GUEST_RIP, vcpu->guest_rip);
                break;
            }

            case VMX_EXIT_XSETBV: {
                vcpu->guest_rip += ilen;
                __vmx_vmwrite(VMCS_GUEST_RIP, vcpu->guest_rip);
                break;
            }

            case VMX_EXIT_IO_INSTRUCTION: {
                ULONG32 sz = (ULONG32)((qual & 7ULL) + 1ULL);
                if (sz == 4) sz = 4; else if (sz == 2) sz = 2; else sz = 1;
                nw_u8 dir = (qual & (1ULL << 3)) ? 0 : 1; /* Intel: 1=IN, 0=OUT -> nw: 0=IN, 1=OUT */
                run->exit_reason = NW_EXIT_IO;
                run->u.io.direction = dir;
                run->u.io.size = (nw_u8)sz;
                run->u.io.port = (nw_u16)((qual >> 16) & 0xFFFFu);
                run->u.io.is_string = (qual & (1ULL << 4)) ? 1 : 0;
                run->u.io.is_rep = (qual & (1ULL << 5)) ? 1 : 0;
                run->u.io.count = run->u.io.is_rep ? (nw_u32)vcpu->gprs.rcx : 1;
                run->u.io.data = (dir == 1) ? vcpu->gprs.rax : 0;
                /* Advance RIP past the IN/OUT instruction; for IN, VMM writes result via SetRegs(RAX) */
                vcpu->guest_rip += ilen;
                keep_running = FALSE;
                break;
            }

            case VMX_EXIT_EPT_VIOLATION: {
                size_t gpa = 0;
                __vmx_vmread(VMCS_GUEST_PHYS_ADDR, &gpa);
                run->exit_reason = NW_EXIT_MMIO;
                run->u.mmio.phys_addr = (nw_u64)gpa;
                run->u.mmio.is_write = (qual & 2ULL) ? 1 : 0;
                run->u.mmio.len = 0;
                /* Translate guest linear RIP -> GPA (works in 16-bit, 32-bit, PAE, and 64-bit long mode!) */
                ULONG64 code_gva = ((vcpu->cached_sregs.efer & (1ULL << 10)) != 0)
                                 ? vcpu->guest_rip
                                 : (vcpu->cached_sregs.cs.base + vcpu->guest_rip);
                ULONG64 code_gpa = code_gva;
                if (NwTranslateGvaToGpa(vm, vcpu->cached_sregs.cr0, vcpu->cached_sregs.cr3,
                                        vcpu->cached_sregs.cr4, vcpu->cached_sregs.efer, code_gva, &code_gpa)) {
                    NwEptReadGuestBytes(vm, code_gpa, run->instruction_bytes, 15);
                }
                keep_running = FALSE;
                break;
            }

            case VMX_EXIT_HLT:
                vcpu->guest_rip += ilen;
                run->exit_reason = NW_EXIT_HLT;
                keep_running = FALSE;
                break;

            case VMX_EXIT_INTR_WINDOW:
                run->exit_reason = NW_EXIT_IRQ_WINDOW_OPEN;
                keep_running = FALSE;
                break;

            case VMX_EXIT_RDMSR: {
                ULONG32 idx = (ULONG32)vcpu->gprs.rcx;
                ULONG64 val = 0;
                if (!NwNestedReadMsr(vm, vcpu, idx, &val)) {
                    switch (idx) {
                        case 0x00000010u:         val = __rdtsc(); break; /* IA32_TSC */
                        case IA32_APIC_BASE:      val = vcpu->guest_apic_base; break;
                        case 0x000000FEu:         val = 0x00000508ULL; break; /* IA32_MTRR_CAP */
                        case 0x000001A0u:         val = 0x00000001ULL; break; /* IA32_MISC_ENABLE */
                        case IA32_PAT:            val = vcpu->guest_pat; break;
                        case 0x000002FFu:         val = vcpu->guest_mtrr_def_type; break; /* IA32_MTRR_DEF_TYPE */
                        case IA32_SYSENTER_CS:    val = vcpu->guest_sysenter_cs; break;
                        case IA32_SYSENTER_ESP:   val = vcpu->guest_sysenter_esp; break;
                        case IA32_SYSENTER_EIP:   val = vcpu->guest_sysenter_eip; break;
                        case IA32_EFER:           val = vcpu->cached_sregs.efer; break;
                        case IA32_STAR:           val = vcpu->guest_star; break;
                        case IA32_LSTAR:          val = vcpu->guest_lstar; break;
                        case IA32_CSTAR:          val = vcpu->guest_cstar; break;
                        case IA32_FMASK:          val = vcpu->guest_fmask; break;
                        case IA32_FS_BASE:        val = vcpu->cached_sregs.fs.base; break;
                        case IA32_GS_BASE:        val = vcpu->cached_sregs.gs.base; break;
                        case IA32_KERNEL_GS_BASE: val = vcpu->guest_kernel_gs_base; break;
                        default:                  val = 0; break; /* Safe zero for MTRR/probe MSRs */
                    }
                }
                vcpu->gprs.rax = (ULONG32)(val & 0xFFFFFFFFULL);
                vcpu->gprs.rdx = (ULONG32)(val >> 32);
                vcpu->guest_rip += ilen;
                __vmx_vmwrite(VMCS_GUEST_RIP, vcpu->guest_rip);
                break;
            }

            case VMX_EXIT_WRMSR: {
                ULONG32 idx = (ULONG32)vcpu->gprs.rcx;
                ULONG64 val = (vcpu->gprs.rax & 0xFFFFFFFFULL) | ((vcpu->gprs.rdx & 0xFFFFFFFFULL) << 32);
                if (!NwNestedWriteMsr(vm, vcpu, idx, val)) {
                    switch (idx) {
                        case IA32_EFER: {
                            if ((val & (1ULL << 8)) && (vcpu->cached_sregs.cr0 & (1ULL << 31))) val |= (1ULL << 10);
                            vcpu->cached_sregs.efer = val;
                            __vmx_vmwrite(VMCS_GUEST_IA32_EFER, val);
                            break;
                        }
                        case IA32_APIC_BASE:      vcpu->guest_apic_base = val; break;
                        case IA32_PAT:            vcpu->guest_pat = val; break;
                        case 0x000002FFu:         vcpu->guest_mtrr_def_type = val; break;
                        case IA32_SYSENTER_CS:    vcpu->guest_sysenter_cs = val; __vmx_vmwrite(VMCS_GUEST_SYSENTER_CS, val); break;
                        case IA32_SYSENTER_ESP:   if (NwIsCanonicalAddr(val)) { vcpu->guest_sysenter_esp = val; __vmx_vmwrite(VMCS_GUEST_SYSENTER_ESP, val); } break;
                        case IA32_SYSENTER_EIP:   if (NwIsCanonicalAddr(val)) { vcpu->guest_sysenter_eip = val; __vmx_vmwrite(VMCS_GUEST_SYSENTER_EIP, val); } break;
                        case IA32_STAR:           vcpu->guest_star = val; break;
                        case IA32_LSTAR:          if (NwIsCanonicalAddr(val)) vcpu->guest_lstar = val; break;
                        case IA32_CSTAR:          if (NwIsCanonicalAddr(val)) vcpu->guest_cstar = val; break;
                        case IA32_FMASK:          vcpu->guest_fmask = val & 0xFFFFFFFFULL; break;
                        case IA32_FS_BASE:        if (NwIsCanonicalAddr(val)) { vcpu->cached_sregs.fs.base = val; __vmx_vmwrite(VMCS_GUEST_FS_BASE, val); } break;
                        case IA32_GS_BASE:        if (NwIsCanonicalAddr(val)) { vcpu->cached_sregs.gs.base = val; __vmx_vmwrite(VMCS_GUEST_GS_BASE, val); } break;
                        case IA32_KERNEL_GS_BASE: if (NwIsCanonicalAddr(val)) vcpu->guest_kernel_gs_base = val; break;
                        default:                  break; /* Accept benign MTRR/PAT/BIOS_SIGN writes */
                    }
                }
                vcpu->guest_rip += ilen;
                __vmx_vmwrite(VMCS_GUEST_RIP, vcpu->guest_rip);
                break;
            }

            case VMX_EXIT_TRIPLE_FAULT:
                run->exit_reason = NW_EXIT_SHUTDOWN;
                keep_running = FALSE;
                break;

            default:
                run->exit_reason = (reason_raw & (1u << 31)) ? NW_EXIT_FAIL_ENTRY : NW_EXIT_UNKNOWN;
                keep_running = FALSE;
                break;
        }
    }

    if (keep_running) {
        run->exit_reason = NW_EXIT_CANCELLED;
    }

    active_vmcs_pa = vcpu->nested.in_l2 ? &vcpu->nested.vmcs02_pa : &vcpu->vmcs_pa;
    __vmx_vmclear(active_vmcs_pa);
    vcpu->gprs.launched = 0;

    KeLowerIrql(old_irql);
    NwUnpinCpu(&prev);
    ExReleaseFastMutex(&vcpu->lock);
    return STATUS_SUCCESS;
}
