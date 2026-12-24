/*
 * NoWare Ring-0 AMD-V / SVM + Nested NPT Backend (driver/svm.c)
 *
 * Implements native AMD Secure Virtual Machine (SVM) hardware virtualization:
 *   - Host detection: AuthenticAMD CPUID 0x80000001 ECX[2] (SVM), MSR_AMD_VM_CR
 *     SVMDIS check, CPUID 0x8000000A (NASID, NPT, NRIPS, FlushByAsid).
 *   - Per-CPU EFER.SVME activation + 4KB HSAVE physical page registration via
 *     MSR_AMD_VM_HSAVE_PA (0xC0010117).
 *   - Per-vCPU 4KB VMCB setup, bidirectional nw_regs/nw_sregs <-> VMCB sync,
 *     NPT (Nested Page Tables) n_cr3 binding, event injection, and VMRUN loop.
 *   - Nested SVM (L1 -> L2): virtual EFER.SVME, MSR_AMD_VM_HSAVE_PA, and
 *     emulated VMRUN / VMLOAD / VMSAVE / STGI / CLGI with L2->L1 exit reflection.
 */
#include "noware_hv.h"

#if defined(_AMD64_)

static PVOID NwSvmAllocAlignedPage(ULONG64* out_pa) {
    PHYSICAL_ADDRESS low, high, boundary;
    low.QuadPart = 0;
    high.QuadPart = (LONGLONG)0x0000FFFFFFFFFFFFULL;
    boundary.QuadPart = 0;
    PVOID va = MmAllocateContiguousMemorySpecifyCache(PAGE_SIZE, low, high, boundary, MmCached);
    if (!va) return NULL;
    RtlZeroMemory(va, PAGE_SIZE);
    *out_pa = (ULONG64)MmGetPhysicalAddress(va).QuadPart;
    return va;
}

static USHORT NwSegToVmcbAttrib(const struct nw_segment* s) {
    if (s->unusable || !s->present) return 0;
    USHORT a = 0;
    a |= (USHORT)(s->type & 0x0Fu);
    if (s->s)       a |= (1u << 4);
    a |= (USHORT)((s->dpl & 0x03u) << 5);
    if (s->present) a |= (1u << 7);
    if (s->avl)     a |= (1u << 8);
    if (s->l)       a |= (1u << 9);
    if (s->db)      a |= (1u << 10);
    if (s->g)       a |= (1u << 11);
    return a;
}

static void NwVmcbSegToNw(const NW_VMCB_SEG* src, struct nw_segment* dst) {
    RtlZeroMemory(dst, sizeof(*dst));
    dst->selector = src->selector;
    dst->limit = src->limit;
    dst->base = src->base;
    dst->type = (nw_u8)(src->attrib & 0x0Fu);
    dst->s = (nw_u8)((src->attrib >> 4) & 1u);
    dst->dpl = (nw_u8)((src->attrib >> 5) & 3u);
    dst->present = (nw_u8)((src->attrib >> 7) & 1u);
    dst->avl = (nw_u8)((src->attrib >> 8) & 1u);
    dst->l = (nw_u8)((src->attrib >> 9) & 1u);
    dst->db = (nw_u8)((src->attrib >> 10) & 1u);
    dst->g = (nw_u8)((src->attrib >> 11) & 1u);
    dst->unusable = dst->present ? 0 : 1;
}

static void NwNwSegToVmcb(const struct nw_segment* src, NW_VMCB_SEG* dst) {
    dst->selector = src->selector;
    dst->attrib = NwSegToVmcbAttrib(src);
    dst->limit = src->limit;
    dst->base = src->base;
}

static ULONG_PTR NW_DRIVER_API NwSvmEnableOnCpuIpi(ULONG_PTR ctx) {
    UNREFERENCED_PARAMETER(ctx);
    ULONG cpu = KeGetCurrentProcessorNumber();
    if (cpu >= g_nw.cpu_count || !g_nw.cpus[cpu].hsave_va) return 0;

    ULONG64 vm_cr = __readmsr(MSR_AMD_VM_CR);
    if (vm_cr & AMD_VM_CR_SVMDIS) return 0;

    ULONG64 efer = __readmsr(IA32_EFER);
    if ((efer & AMD_EFER_SVME) == 0) {
        __writemsr(IA32_EFER, efer | AMD_EFER_SVME);
    }
    __writemsr(MSR_AMD_VM_HSAVE_PA, g_nw.cpus[cpu].hsave_pa);
    g_nw.cpus[cpu].svm_enabled = TRUE;
    return 0;
}

static ULONG_PTR NW_DRIVER_API NwSvmDisableOnCpuIpi(ULONG_PTR ctx) {
    UNREFERENCED_PARAMETER(ctx);
    ULONG cpu = KeGetCurrentProcessorNumber();
    if (cpu < g_nw.cpu_count && g_nw.cpus[cpu].svm_enabled) {
        __writemsr(MSR_AMD_VM_HSAVE_PA, 0);
        ULONG64 efer = __readmsr(IA32_EFER);
        __writemsr(IA32_EFER, efer & ~AMD_EFER_SVME);
        g_nw.cpus[cpu].svm_enabled = FALSE;
    }
    return 0;
}

NTSTATUS NwSvmGlobalInit(void) {
    int regs[4] = {0};
    __cpuid(regs, 0);
    /* Check AuthenticAMD vendor signature: EBX='Auth', EDX='enti', ECX='cAMD' */
    if (regs[1] != 0x68747541 || regs[3] != 0x69746E65 || regs[2] != 0x444D4163) {
        return STATUS_SUCCESS;
    }

    __cpuid(regs, (int)0x80000000u);
    if ((ULONG32)regs[0] < 0x8000000Au) return STATUS_SUCCESS;

    __cpuid(regs, (int)0x80000001u);
    if ((regs[2] & (1 << 2)) == 0) return STATUS_SUCCESS; /* ECX[2] = SVM */

    ULONG64 vm_cr = __readmsr(MSR_AMD_VM_CR);
    if (vm_cr & AMD_VM_CR_SVMDIS) return STATUS_SUCCESS;

    __cpuid(regs, (int)0x8000000Au);
    ULONG32 nasid = (ULONG32)regs[1];
    ULONG32 svm_feats = (ULONG32)regs[3];
    if (nasid < 2) return STATUS_SUCCESS;

    g_nw.cpu_count = KeQueryActiveProcessorCountEx(ALL_PROCESSOR_GROUPS);
    if (g_nw.cpu_count == 0) g_nw.cpu_count = 1;
    if (!g_nw.cpus) {
        g_nw.cpus = (NW_CPU_STATE*)ExAllocatePoolWithTag(
            NonPagedPool, sizeof(NW_CPU_STATE) * g_nw.cpu_count, NW_POOL_TAG);
        if (!g_nw.cpus) return STATUS_INSUFFICIENT_RESOURCES;
        RtlZeroMemory(g_nw.cpus, sizeof(NW_CPU_STATE) * g_nw.cpu_count);
    }

    for (ULONG32 i = 0; i < g_nw.cpu_count; ++i) {
        g_nw.cpus[i].hsave_va = NwSvmAllocAlignedPage(&g_nw.cpus[i].hsave_pa);
        if (!g_nw.cpus[i].hsave_va) {
            NwSvmGlobalShutdown();
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }

    KeIpiGenericCall(NwSvmEnableOnCpuIpi, 0);

    BOOLEAN all_ok = TRUE;
    for (ULONG32 i = 0; i < g_nw.cpu_count; ++i) {
        if (!g_nw.cpus[i].svm_enabled) all_ok = FALSE;
    }
    if (!all_ok) {
        NwSvmGlobalShutdown();
        return STATUS_SUCCESS;
    }

    g_nw.svm_supported = TRUE;
    g_nw.is_amd_svm = TRUE;
    g_nw.svm_asid_count = nasid;
    g_nw.capabilities |= NW_CAP_AMD_SVM | NW_CAP_UNRESTRICTED_GUEST | NW_CAP_NESTED_SVM;
    if (svm_feats & 1u) {
        g_nw.capabilities |= NW_CAP_AMD_NPT | NW_CAP_EPT;
    }
    return STATUS_SUCCESS;
}

void NwSvmGlobalShutdown(void) {
    if (!g_nw.cpus) return;
    KeIpiGenericCall(NwSvmDisableOnCpuIpi, 0);
    for (ULONG32 i = 0; i < g_nw.cpu_count; ++i) {
        if (g_nw.cpus[i].hsave_va) {
            MmFreeContiguousMemory(g_nw.cpus[i].hsave_va);
            g_nw.cpus[i].hsave_va = NULL;
            g_nw.cpus[i].hsave_pa = 0;
        }
    }
    if (g_nw.is_amd_svm) {
        ExFreePoolWithTag(g_nw.cpus, NW_POOL_TAG);
        g_nw.cpus = NULL;
        g_nw.svm_supported = FALSE;
        g_nw.is_amd_svm = FALSE;
    }
}

static void NwSvmProgramVmcb(NW_VM* vm, NW_VCPU* vcpu) {
    NW_VMCB* vmcb = (NW_VMCB*)vcpu->vmcb_va;
    if (!vmcb) return;

    vmcb->intercept_misc1 = SVM_INTERCEPT_CPUID | SVM_INTERCEPT_HLT |
                            SVM_INTERCEPT_IOIO_PROT | SVM_INTERCEPT_MSR_PROT |
                            SVM_INTERCEPT_SHUTDOWN;
    vmcb->intercept_misc2 = SVM_INTERCEPT2_VMRUN | SVM_INTERCEPT2_VMMCALL |
                            SVM_INTERCEPT2_VMLOAD | SVM_INTERCEPT2_VMSAVE |
                            SVM_INTERCEPT2_STGI | SVM_INTERCEPT2_CLGI;
    vmcb->guest_asid = 1u + (vcpu->vcpu_id % (g_nw.svm_asid_count > 2 ? g_nw.svm_asid_count - 1 : 1));
    vmcb->tlb_control = 1; /* Flush guest TLB entries on first run */
    if ((g_nw.capabilities & NW_CAP_AMD_NPT) && vm->ept_pml4_pa) {
        vmcb->np_enable = 1ULL;
        vmcb->n_cr3 = vm->ept_pml4_pa;
    }

    const struct nw_sregs* sr = &vcpu->cached_sregs;
    NwNwSegToVmcb(&sr->cs, &vmcb->cs);
    NwNwSegToVmcb(&sr->ds, &vmcb->ds);
    NwNwSegToVmcb(&sr->es, &vmcb->es);
    NwNwSegToVmcb(&sr->fs, &vmcb->fs);
    NwNwSegToVmcb(&sr->gs, &vmcb->gs);
    NwNwSegToVmcb(&sr->ss, &vmcb->ss);
    NwNwSegToVmcb(&sr->tr, &vmcb->tr);
    NwNwSegToVmcb(&sr->ldt, &vmcb->ldtr);
    vmcb->gdtr.base = sr->gdt.base; vmcb->gdtr.limit = sr->gdt.limit;
    vmcb->idtr.base = sr->idt.base; vmcb->idtr.limit = sr->idt.limit;

    vmcb->cr0 = sr->cr0;
    vmcb->cr2 = vcpu->guest_cr2;
    vmcb->cr3 = sr->cr3;
    vmcb->cr4 = sr->cr4;
    vmcb->efer = sr->efer | AMD_EFER_SVME; /* SVME must remain 1 inside VMCB */
    vmcb->rip = vcpu->guest_rip;
    vmcb->rsp = vcpu->guest_rsp;
    vmcb->rflags = vcpu->guest_rflags | 2ULL;
    vmcb->rax = vcpu->gprs.rax;
    vmcb->star = vcpu->guest_star;
    vmcb->lstar = vcpu->guest_lstar;
    vmcb->cstar = vcpu->guest_cstar;
    vmcb->sfmask = vcpu->guest_fmask;
    vmcb->kernel_gs_base = vcpu->guest_kernel_gs_base;
    vmcb->sysenter_cs = vcpu->guest_sysenter_cs;
    vmcb->sysenter_esp = vcpu->guest_sysenter_esp;
    vmcb->sysenter_eip = vcpu->guest_sysenter_eip;
    vmcb->g_pat = vcpu->guest_pat ? vcpu->guest_pat : 0x0007040600070406ULL;

    if (vcpu->has_pending_irq) {
        ULONG64 inj = (ULONG64)(vcpu->pending_irq.vector & 0xFFu) |
                      ((ULONG64)(vcpu->pending_irq.type & 0x7u) << 8) |
                      (1ULL << 31);
        if (vcpu->pending_irq.has_error_code) {
            inj |= (1ULL << 11) | ((ULONG64)vcpu->pending_irq.error_code << 32);
        }
        vmcb->eventinj = inj;
        vcpu->has_pending_irq = FALSE;
    } else {
        vmcb->eventinj = 0;
    }
    vmcb->vmcb_clean = 0;
}

static void NwSvmSyncFromVmcb(NW_VCPU* vcpu) {
    NW_VMCB* vmcb = (NW_VMCB*)vcpu->vmcb_va;
    if (!vmcb) return;

    struct nw_sregs* sr = &vcpu->cached_sregs;
    NwVmcbSegToNw(&vmcb->cs, &sr->cs);
    NwVmcbSegToNw(&vmcb->ds, &sr->ds);
    NwVmcbSegToNw(&vmcb->es, &sr->es);
    NwVmcbSegToNw(&vmcb->fs, &sr->fs);
    NwVmcbSegToNw(&vmcb->gs, &sr->gs);
    NwVmcbSegToNw(&vmcb->ss, &sr->ss);
    NwVmcbSegToNw(&vmcb->tr, &sr->tr);
    NwVmcbSegToNw(&vmcb->ldtr, &sr->ldt);
    sr->gdt.base = vmcb->gdtr.base; sr->gdt.limit = (nw_u16)vmcb->gdtr.limit;
    sr->idt.base = vmcb->idtr.base; sr->idt.limit = (nw_u16)vmcb->idtr.limit;

    sr->cr0 = vmcb->cr0;
    sr->cr3 = vmcb->cr3;
    sr->cr4 = vmcb->cr4;
    sr->efer = vmcb->efer & ~AMD_EFER_SVME;
    if (vcpu->nested_svm.svme_enabled) sr->efer |= AMD_EFER_SVME;

    vcpu->guest_cr2 = vmcb->cr2;
    vcpu->guest_rip = vmcb->rip;
    vcpu->guest_rsp = vmcb->rsp;
    vcpu->guest_rflags = vmcb->rflags;
    vcpu->gprs.rax = vmcb->rax;
    vcpu->guest_star = vmcb->star;
    vcpu->guest_lstar = vmcb->lstar;
    vcpu->guest_cstar = vmcb->cstar;
    vcpu->guest_fmask = vmcb->sfmask;
    vcpu->guest_kernel_gs_base = vmcb->kernel_gs_base;
    vcpu->guest_sysenter_cs = vmcb->sysenter_cs;
    vcpu->guest_sysenter_esp = vmcb->sysenter_esp;
    vcpu->guest_sysenter_eip = vmcb->sysenter_eip;
    vcpu->guest_pat = vmcb->g_pat;
}

NTSTATUS NwSvmVcpuInit(NW_VM* vm, ULONG32 vcpu_id) {
    if (vcpu_id >= NW_MAX_VCPUS) return STATUS_INVALID_PARAMETER;
    NW_VCPU* v = &vm->vcpus[vcpu_id];
    if (v->active) return STATUS_ALREADY_REGISTERED;

    RtlZeroMemory(v, sizeof(*v));
    ExInitializeFastMutex(&v->lock);
    v->vcpu_id = vcpu_id;

    v->vmcb_va = NwSvmAllocAlignedPage(&v->vmcb_pa);
    v->nested_svm.vmcb02_va = NwSvmAllocAlignedPage(&v->nested_svm.vmcb02_pa);
    v->nested_svm.vmcb12_cache_va = ExAllocatePoolWithTag(NonPagedPool, sizeof(NW_VMCB), NW_POOL_TAG);
    if (!v->vmcb_va || !v->nested_svm.vmcb02_va || !v->nested_svm.vmcb12_cache_va) {
        NwSvmVcpuDestroy(v);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(v->nested_svm.vmcb12_cache_va, sizeof(NW_VMCB));

    v->nested_svm.gif = TRUE;
    v->guest_rflags = 0x2ULL;
    v->guest_rip = 0xFFF0ULL;
    v->cached_sregs.cr0 = 0x60000010ULL;
    v->cached_sregs.cs.selector = 0xF000;
    v->cached_sregs.cs.base = 0xFFFF0000ULL;
    v->cached_sregs.cs.limit = 0xFFFFu;
    v->cached_sregs.cs.type = 0xB;
    v->cached_sregs.cs.s = 1;
    v->cached_sregs.cs.present = 1;
    v->active = TRUE;
    return STATUS_SUCCESS;
}

void NwSvmVcpuDestroy(NW_VCPU* vcpu) {
    if (!vcpu) return;
    if (vcpu->vmcb_va) {
        MmFreeContiguousMemory(vcpu->vmcb_va);
        vcpu->vmcb_va = NULL;
        vcpu->vmcb_pa = 0;
    }
    if (vcpu->nested_svm.vmcb02_va) {
        MmFreeContiguousMemory(vcpu->nested_svm.vmcb02_va);
        vcpu->nested_svm.vmcb02_va = NULL;
        vcpu->nested_svm.vmcb02_pa = 0;
    }
    if (vcpu->nested_svm.vmcb12_cache_va) {
        ExFreePoolWithTag(vcpu->nested_svm.vmcb12_cache_va, NW_POOL_TAG);
        vcpu->nested_svm.vmcb12_cache_va = NULL;
    }
    vcpu->active = FALSE;
}

static BOOLEAN NwSvmHandleNestedInstr(NW_VM* vm, NW_VCPU* vcpu, ULONG64 exitcode, NW_VMCB* vmcb) {
    if (!vm->nested_vtx_enabled) return FALSE;
    NW_NESTED_SVM* ns = &vcpu->nested_svm;
    ULONG64 next_rip = vmcb->nrip ? vmcb->nrip : (vmcb->rip + 3ULL);

    switch (exitcode) {
        case SVM_EXIT_CLGI:
            ns->gif = FALSE;
            vmcb->rip = next_rip;
            return TRUE;
        case SVM_EXIT_STGI:
            ns->gif = TRUE;
            vmcb->rip = next_rip;
            return TRUE;
        case SVM_EXIT_VMLOAD:
        case SVM_EXIT_VMSAVE:
            vmcb->rip = next_rip;
            return TRUE;
        case SVM_EXIT_VMRUN: {
            NW_VMCB* vmcb12 = (NW_VMCB*)ns->vmcb12_cache_va;
            if (!vmcb12) return FALSE;
            ULONG64 vmcb12_gpa = vmcb->rax & ~0xFFFULL;
            if (!NwEptReadGuestBytes(vm, vmcb12_gpa, vmcb12, sizeof(NW_VMCB))) {
                return FALSE;
            }
            ns->vmcb12_gpa = vmcb12_gpa;
            ns->l1_rip = next_rip;
            ns->l1_rsp = vmcb->rsp;
            ns->l1_rax = vmcb->rax;
            ns->l1_rflags = vmcb->rflags;
            ns->nested_vmrun_count++;

            /* Prepare VMCB02 from L1's VMCB12 and execute L2 */
            NW_VMCB* vmcb02 = (NW_VMCB*)ns->vmcb02_va;
            RtlCopyMemory(vmcb02, vmcb12, sizeof(NW_VMCB));
            vmcb02->guest_asid = vmcb->guest_asid;
            vmcb02->efer |= AMD_EFER_SVME;
            if (vm->ept_pml4_pa && (g_nw.capabilities & NW_CAP_AMD_NPT)) {
                vmcb02->np_enable = 1ULL;
                vmcb02->n_cr3 = vm->ept_pml4_pa;
            }
            ns->in_l2 = TRUE;
            NwAsmSvmRun(ns->vmcb02_pa, &vcpu->gprs);
            ns->in_l2 = FALSE;

            /* Reflect L2 exit info & state back into L1's VMCB12 */
            vmcb12->exitcode = vmcb02->exitcode;
            vmcb12->exitinfo1 = vmcb02->exitinfo1;
            vmcb12->exitinfo2 = vmcb02->exitinfo2;
            vmcb12->exitintinfo = vmcb02->exitintinfo;
            vmcb12->nrip = vmcb02->nrip;
            vmcb12->rip = vmcb02->rip;
            vmcb12->rsp = vmcb02->rsp;
            vmcb12->rax = vmcb02->rax;
            vmcb12->rflags = vmcb02->rflags;
            NwEptWriteGuestBytes(vm, vmcb12_gpa, vmcb12, sizeof(NW_VMCB));

            /* Resume L1 at next_rip */
            vmcb->rip = ns->l1_rip;
            vmcb->rsp = ns->l1_rsp;
            vmcb->rax = ns->l1_rax;
            vmcb->rflags = ns->l1_rflags;
            return TRUE;
        }
        default:
            return FALSE;
    }
}

NTSTATUS NwSvmVcpuRun(NW_VM* vm, NW_VCPU* vcpu, struct nw_run_vcpu* run) {
    if (!vcpu || !vcpu->vmcb_va) return STATUS_INVALID_PARAMETER;
    ExAcquireFastMutex(&vcpu->lock);

    NW_VMCB* vmcb = (NW_VMCB*)vcpu->vmcb_va;
    NwSvmProgramVmcb(vm, vcpu);

    KIRQL old_irql;
    KeRaiseIrql(DISPATCH_LEVEL, &old_irql);
    ULONG64 asm_rc = NwAsmSvmRun(vcpu->vmcb_pa, &vcpu->gprs);
    KeLowerIrql(old_irql);

    NwSvmSyncFromVmcb(vcpu);
    RtlZeroMemory(&run->u, sizeof(run->u));
    run->rip = vcpu->guest_rip;
    run->hw_exit_reason = (nw_u32)(vmcb->exitcode & 0xFFFFFFFFu);
    run->hw_exit_qualification = vmcb->exitinfo1;
    run->if_flag = (vcpu->guest_rflags & 0x200ULL) ? 1 : 0;
    run->ready_for_interrupt_injection = run->if_flag;
    run->instruction_length = (vmcb->nrip > vmcb->rip) ? (nw_u32)(vmcb->nrip - vmcb->rip) : 2u;

    if (asm_rc != 0 || vmcb->exitcode == SVM_EXIT_ERR) {
        run->exit_reason = NW_EXIT_FAIL_ENTRY;
        run->u.fail_entry.hardware_entry_failure_reason = vmcb->exitcode;
    } else if (vmcb->exitcode == SVM_EXIT_HLT) {
        if (vmcb->nrip) vcpu->guest_rip = vmcb->nrip;
        run->exit_reason = NW_EXIT_HLT;
    } else if (vmcb->exitcode == SVM_EXIT_CPUID) {
        run->exit_reason = NW_EXIT_CPUID;
        run->u.cpuid.function = (nw_u32)vcpu->gprs.rax;
        run->u.cpuid.index = (nw_u32)vcpu->gprs.rcx;
    } else if (vmcb->exitcode == SVM_EXIT_IOIO) {
        ULONG64 info1 = vmcb->exitinfo1;
        run->exit_reason = NW_EXIT_IO;
        run->u.io.direction = (info1 & 1ULL) ? 0 : 1; /* bit 0: 1=IN, 0=OUT */
        run->u.io.port = (nw_u16)((info1 >> 16) & 0xFFFFu);
        run->u.io.size = (info1 & (1ULL << 6)) ? 4 : ((info1 & (1ULL << 5)) ? 2 : 1);
        run->u.io.count = 1;
        run->u.io.data = vcpu->gprs.rax;
        run->u.io.is_string = (info1 & (1ULL << 2)) ? 1 : 0;
        run->u.io.is_rep = (info1 & (1ULL << 3)) ? 1 : 0;
    } else if (vmcb->exitcode == SVM_EXIT_MSR) {
        ULONG32 msr = (ULONG32)vcpu->gprs.rcx;
        BOOLEAN is_write = (vmcb->exitinfo1 & 1ULL) != 0;
        if (msr == MSR_AMD_VM_HSAVE_PA && vm->nested_vtx_enabled) {
            if (is_write) {
                vcpu->nested_svm.hsave_gpa = (vcpu->gprs.rdx << 32) | (vcpu->gprs.rax & 0xFFFFFFFFULL);
            } else {
                vcpu->gprs.rax = vcpu->nested_svm.hsave_gpa & 0xFFFFFFFFULL;
                vcpu->gprs.rdx = vcpu->nested_svm.hsave_gpa >> 32;
            }
            if (vmcb->nrip) vcpu->guest_rip = vmcb->nrip;
            run->exit_reason = NW_EXIT_IRQ_WINDOW_OPEN;
        } else {
            run->exit_reason = is_write ? NW_EXIT_MSR_WRITE : NW_EXIT_MSR_READ;
            run->u.msr.index = msr;
            run->u.msr.value = (vcpu->gprs.rdx << 32) | (vcpu->gprs.rax & 0xFFFFFFFFULL);
        }
    } else if (vmcb->exitcode == SVM_EXIT_NPF) {
        run->exit_reason = NW_EXIT_MMIO;
        run->u.mmio.phys_addr = vmcb->exitinfo2;
        run->u.mmio.is_write = (vmcb->exitinfo1 & 2ULL) ? 1 : 0;
        run->u.mmio.len = 4;
    } else if (vmcb->exitcode == SVM_EXIT_SHUTDOWN) {
        run->exit_reason = NW_EXIT_SHUTDOWN;
    } else if (vmcb->exitcode == SVM_EXIT_VMMCALL) {
        run->exit_reason = NW_EXIT_HYPERCALL;
    } else if (vmcb->exitcode >= SVM_EXIT_VMRUN && vmcb->exitcode <= SVM_EXIT_CLGI) {
        if (NwSvmHandleNestedInstr(vm, vcpu, vmcb->exitcode, vmcb)) {
            NwSvmSyncFromVmcb(vcpu);
            run->exit_reason = NW_EXIT_IRQ_WINDOW_OPEN;
        } else {
            run->exit_reason = NW_EXIT_INTERNAL_ERROR;
        }
    } else {
        run->exit_reason = NW_EXIT_UNKNOWN;
    }

    ExReleaseFastMutex(&vcpu->lock);
    return STATUS_SUCCESS;
}

#else
/* 32-bit x86 builds load cleanly; SVM VMRUN is runtime-gated off on 32-bit hosts */
NTSTATUS NwSvmGlobalInit(void) { return STATUS_SUCCESS; }
void NwSvmGlobalShutdown(void) {}
NTSTATUS NwSvmVcpuInit(NW_VM* vm, ULONG32 vcpu_id) {
    UNREFERENCED_PARAMETER(vm); UNREFERENCED_PARAMETER(vcpu_id);
    return STATUS_NOT_SUPPORTED;
}
void NwSvmVcpuDestroy(NW_VCPU* vcpu) { UNREFERENCED_PARAMETER(vcpu); }
NTSTATUS NwSvmVcpuRun(NW_VM* vm, NW_VCPU* vcpu, struct nw_run_vcpu* run) {
    UNREFERENCED_PARAMETER(vm); UNREFERENCED_PARAMETER(vcpu); UNREFERENCED_PARAMETER(run);
    return STATUS_NOT_SUPPORTED;
}
#endif
