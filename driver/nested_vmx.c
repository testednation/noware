#include "noware_hv.h"

/*
 * NoWare Ring-0 Nested Intel VT-x Engine (L0 -> L1 -> L2)
 *
 * Implements virtual Intel VMX MSR synthesis, software VMCS12 management,
 * full L1 VMX instruction emulation (VMXON, VMXOFF, VMCLEAR, VMPTRLD,
 * VMPTRST, VMREAD, VMWRITE, VMLAUNCH, VMRESUME, INVEPT, INVVPID), and
 * hardware-accelerated L2 execution via a merged VMCS02 with clean
 * L2 -> L1 VM-exit reflection.
 */

/* Intel SDM Vol. 3C RFLAGS status helpers for VMX instructions */
#define NW_RFLAGS_VMX_STATUS_MASK 0x08D5ULL /* CF(0)|PF(2)|AF(4)|ZF(6)|SF(7)|OF(11) */

static void NwVmxSucceed(NW_VCPU* vcpu) {
    vcpu->guest_rflags &= ~NW_RFLAGS_VMX_STATUS_MASK;
    __vmx_vmwrite(VMCS_GUEST_RFLAGS, vcpu->guest_rflags);
}

static void NwVmxFailInvalid(NW_VCPU* vcpu) {
    vcpu->guest_rflags = (vcpu->guest_rflags & ~NW_RFLAGS_VMX_STATUS_MASK) | 0x1ULL; /* CF=1 */
    __vmx_vmwrite(VMCS_GUEST_RFLAGS, vcpu->guest_rflags);
}

static void NwVmxFailValid(NW_VCPU* vcpu, ULONG32 err) {
    vcpu->nested.vmcs12.vm_instr_error = err;
    vcpu->guest_rflags = (vcpu->guest_rflags & ~NW_RFLAGS_VMX_STATUS_MASK) | 0x40ULL; /* ZF=1 */
    __vmx_vmwrite(VMCS_GUEST_RFLAGS, vcpu->guest_rflags);
}

static ULONG32 NwEncodeArSimple(const struct nw_segment* seg) {
    if (seg->unusable || !seg->present) return 0x10000u;
    ULONG32 ar = 0;
    ar |= (ULONG32)(seg->type & 0xFu);
    ar |= (ULONG32)(seg->s & 1u) << 4;
    ar |= (ULONG32)(seg->dpl & 3u) << 5;
    ar |= (ULONG32)(seg->present & 1u) << 7;
    ar |= (ULONG32)(seg->avl & 1u) << 12;
    ar |= (ULONG32)(seg->l & 1u) << 13;
    ar |= (ULONG32)(seg->db & 1u) << 14;
    ar |= (ULONG32)(seg->g & 1u) << 15;
    return ar;
}

static void NwDecodeArSimple(ULONG32 ar, struct nw_segment* seg) {
    if (ar & 0x10000u) {
        seg->unusable = 1;
        seg->present = 0;
        return;
    }
    seg->unusable = 0;
    seg->type    = (nw_u8)(ar & 0xFu);
    seg->s       = (nw_u8)((ar >> 4) & 1u);
    seg->dpl     = (nw_u8)((ar >> 5) & 3u);
    seg->present = (nw_u8)((ar >> 7) & 1u);
    seg->avl     = (nw_u8)((ar >> 12) & 1u);
    seg->l       = (nw_u8)((ar >> 13) & 1u);
    seg->db      = (nw_u8)((ar >> 14) & 1u);
    seg->g       = (nw_u8)((ar >> 15) & 1u);
}

void NwNestedVmxInitVcpu(NW_VCPU* vcpu) {
    RtlZeroMemory(&vcpu->nested, sizeof(vcpu->nested));
    vcpu->nested.current_vmcs12_gpa = 0xFFFFFFFFFFFFFFFFULL;
    /* Default IA32_FEATURE_CONTROL: unlocked so L1 can write 0x5, or ready for VMX */
    vcpu->nested.guest_feature_control = 0x5ULL; /* Lock + Enable VMX outside SMX */

#if !defined(__i386__) && !defined(_M_IX86)
    PHYSICAL_ADDRESS low = { 0 }, high, align = { 0 };
    high.QuadPart = -1LL;
    vcpu->nested.vmcs02_va = MmAllocateContiguousMemorySpecifyCache(PAGE_SIZE, low, high, align, MmCached);
    if (vcpu->nested.vmcs02_va) {
        RtlZeroMemory(vcpu->nested.vmcs02_va, PAGE_SIZE);
        *(PULONG32)vcpu->nested.vmcs02_va = g_nw.vmx_revision_id;
        vcpu->nested.vmcs02_pa = (ULONG64)MmGetPhysicalAddress(vcpu->nested.vmcs02_va).QuadPart;
    }
    (void)NwShadowEptInit(&vcpu->nested);
#endif
}

void NwNestedVmxDestroyVcpu(NW_VCPU* vcpu) {
    if (!vcpu) return;
    NwShadowEptDestroy(&vcpu->nested);
    if (vcpu->nested.vmcs02_va) {
        MmFreeContiguousMemory(vcpu->nested.vmcs02_va);
        vcpu->nested.vmcs02_va = NULL;
        vcpu->nested.vmcs02_pa = 0;
    }
    vcpu->nested.vmxon_active = FALSE;
    vcpu->nested.vmcs12_loaded = FALSE;
    vcpu->nested.in_l2 = FALSE;
}

BOOLEAN NwNestedReadMsr(NW_VM* vm, NW_VCPU* vcpu, ULONG32 msr, ULONG64* out_val) {
    if (!vm->nested_vtx_enabled || !out_val) return FALSE;

    switch (msr) {
        case IA32_FEATURE_CONTROL:
            *out_val = vcpu->nested.guest_feature_control;
            return TRUE;

        case IA32_VMX_BASIC: {
            /* Revision ID = NW_NESTED_VMCS12_REVISION, VMCS size = 4096 (bits 44:32),
             * WB memory type = 6 (bits 53:50), TRUE controls supported (bit 55). */
            ULONG64 val = (ULONG64)NW_NESTED_VMCS12_REVISION;
            val |= (4096ULL << 32);
            val |= (6ULL << 50);
            val |= (1ULL << 55);
            *out_val = val;
            return TRUE;
        }

        case IA32_VMX_PINBASED_CTLS:
        case IA32_VMX_TRUE_PINBASED_CTLS: {
            ULONG32 must1 = (msr == IA32_VMX_PINBASED_CTLS) ? 0x00000016u : 0x00000016u;
            ULONG32 allow1 = must1 | PIN_BASED_EXT_INT_EXIT | PIN_BASED_NMI_EXITING;
            *out_val = ((ULONG64)allow1 << 32) | (ULONG64)must1;
            return TRUE;
        }

        case IA32_VMX_PROCBASED_CTLS:
        case IA32_VMX_TRUE_PROCBASED_CTLS: {
            ULONG32 must1 = (msr == IA32_VMX_PROCBASED_CTLS) ? 0x0401E172u : 0x04006172u;
            ULONG32 allow1 = must1
                | CPU_BASED_INTR_WINDOW_EXITING
                | CPU_BASED_HLT_EXITING
                | CPU_BASED_CR3_LOAD_EXITING
                | CPU_BASED_CR3_STORE_EXITING
                | CPU_BASED_CR8_LOAD_EXITING
                | CPU_BASED_CR8_STORE_EXITING
                | CPU_BASED_UNCOND_IO_EXITING
                | CPU_BASED_USE_MSR_BITMAPS
                | CPU_BASED_ACTIVATE_SECONDARY;
            *out_val = ((ULONG64)allow1 << 32) | (ULONG64)must1;
            return TRUE;
        }

        case IA32_VMX_PROCBASED_CTLS2: {
            ULONG32 allow1 = CPU_BASED2_ENABLE_EPT | CPU_BASED2_UNRESTRICTED_GUEST | CPU_BASED2_ENABLE_VPID;
            *out_val = ((ULONG64)allow1 << 32);
            return TRUE;
        }

        case IA32_VMX_EXIT_CTLS:
        case IA32_VMX_TRUE_EXIT_CTLS: {
            ULONG32 must1 = (msr == IA32_VMX_EXIT_CTLS) ? 0x00036DFFu : 0x00036DFFu;
            ULONG32 allow1 = must1 | VM_EXIT_HOST_ADDR_SPACE_SIZE | VM_EXIT_SAVE_IA32_EFER | VM_EXIT_LOAD_IA32_EFER;
            *out_val = ((ULONG64)allow1 << 32) | (ULONG64)must1;
            return TRUE;
        }

        case IA32_VMX_ENTRY_CTLS:
        case IA32_VMX_TRUE_ENTRY_CTLS: {
            ULONG32 must1 = (msr == IA32_VMX_ENTRY_CTLS) ? 0x000011FFu : 0x000011FFu;
            ULONG32 allow1 = must1 | VM_ENTRY_IA32E_MODE | VM_ENTRY_LOAD_IA32_EFER;
            *out_val = ((ULONG64)allow1 << 32) | (ULONG64)must1;
            return TRUE;
        }

        case IA32_VMX_MISC:
            *out_val = 0x00040045ULL; /* Preemption timer + activity states + CR3 targets */
            return TRUE;

        case IA32_VMX_CR0_FIXED0:
            *out_val = 0x80000021ULL; /* PE | NE | PG */
            return TRUE;

        case IA32_VMX_CR0_FIXED1:
            *out_val = 0xFFFFFFFFULL;
            return TRUE;

        case IA32_VMX_CR4_FIXED0:
            *out_val = (1ULL << 13); /* VMXE */
            return TRUE;

        case IA32_VMX_CR4_FIXED1:
            *out_val = 0x000027FFULL | (1ULL << 13);
            return TRUE;

        case IA32_VMX_EPT_VPID_CAP:
            /* Execute-only + 4-level walk + WB + 2MB pages + INVEPT single/all + INVVPID */
            *out_val = (1ULL << 0) | (1ULL << 6) | (1ULL << 14) | (1ULL << 16)
                     | (1ULL << 20) | (1ULL << 25) | (1ULL << 26)
                     | (1ULL << 32) | (1ULL << 40) | (1ULL << 41) | (1ULL << 42);
            return TRUE;

        default:
            return FALSE;
    }
}

BOOLEAN NwNestedWriteMsr(NW_VM* vm, NW_VCPU* vcpu, ULONG32 msr, ULONG64 val) {
    if (!vm->nested_vtx_enabled) return FALSE;
    if (msr == IA32_FEATURE_CONTROL) {
        if ((vcpu->nested.guest_feature_control & 1ULL) == 0) {
            vcpu->nested.guest_feature_control = val & 0x7ULL;
        }
        return TRUE;
    }
    if (msr >= IA32_VMX_BASIC && msr <= IA32_VMX_TRUE_ENTRY_CTLS) {
        return TRUE; /* VMX capability MSRs are read-only; ignore benign writes */
    }
    return FALSE;
}

/* Read a VMCS12 field by Intel VMCS encoding */
static BOOLEAN NwVmcs12Read(const NW_VMCS12* v, ULONG32 field, ULONG64* out_val) {
    switch (field) {
        case VMCS_VPID:                  *out_val = v->vpid; return TRUE;
        case VMCS_GUEST_ES_SEL:          *out_val = v->guest_sregs.es.selector; return TRUE;
        case VMCS_GUEST_CS_SEL:          *out_val = v->guest_sregs.cs.selector; return TRUE;
        case VMCS_GUEST_SS_SEL:          *out_val = v->guest_sregs.ss.selector; return TRUE;
        case VMCS_GUEST_DS_SEL:          *out_val = v->guest_sregs.ds.selector; return TRUE;
        case VMCS_GUEST_FS_SEL:          *out_val = v->guest_sregs.fs.selector; return TRUE;
        case VMCS_GUEST_GS_SEL:          *out_val = v->guest_sregs.gs.selector; return TRUE;
        case VMCS_GUEST_LDTR_SEL:        *out_val = v->guest_sregs.ldt.selector; return TRUE;
        case VMCS_GUEST_TR_SEL:          *out_val = v->guest_sregs.tr.selector; return TRUE;
        case VMCS_HOST_ES_SEL:           *out_val = v->host_es_sel; return TRUE;
        case VMCS_HOST_CS_SEL:           *out_val = v->host_cs_sel; return TRUE;
        case VMCS_HOST_SS_SEL:           *out_val = v->host_ss_sel; return TRUE;
        case VMCS_HOST_DS_SEL:           *out_val = v->host_ds_sel; return TRUE;
        case VMCS_HOST_FS_SEL:           *out_val = v->host_fs_sel; return TRUE;
        case VMCS_HOST_GS_SEL:           *out_val = v->host_gs_sel; return TRUE;
        case VMCS_HOST_TR_SEL:           *out_val = v->host_tr_sel; return TRUE;

        case VMCS_MSR_BITMAP:            *out_val = v->msr_bitmap; return TRUE;
        case VMCS_EPT_POINTER:           *out_val = v->ept_pointer; return TRUE;
        case VMCS_GUEST_PHYS_ADDR:       *out_val = v->guest_phys_addr; return TRUE;
        case VMCS_LINK_POINTER:          *out_val = v->guest_link_pointer; return TRUE;
        case VMCS_GUEST_IA32_DEBUGCTL:   *out_val = v->guest_debugctl; return TRUE;
        case VMCS_GUEST_IA32_EFER:       *out_val = v->guest_sregs.efer; return TRUE;
        case VMCS_HOST_IA32_EFER:        *out_val = v->host_efer; return TRUE;

        case VMCS_PIN_BASED_CTLS:        *out_val = v->pin_based_ctls; return TRUE;
        case VMCS_CPU_BASED_CTLS:        *out_val = v->cpu_based_ctls; return TRUE;
        case VMCS_EXCEPTION_BITMAP:      *out_val = v->exception_bitmap; return TRUE;
        case VMCS_VM_EXIT_CTLS:          *out_val = v->vm_exit_ctls; return TRUE;
        case VMCS_VM_ENTRY_CTLS:         *out_val = v->vm_entry_ctls; return TRUE;
        case VMCS_VM_ENTRY_INTR_INFO:    *out_val = v->vm_entry_intr_info; return TRUE;
        case VMCS_VM_ENTRY_EXCEPTION_ERR:*out_val = v->vm_entry_exception_err; return TRUE;
        case VMCS_VM_ENTRY_INSTR_LEN:    *out_val = v->vm_entry_instr_len; return TRUE;
        case VMCS_CPU_BASED_CTLS2:       *out_val = v->cpu_based_ctls2; return TRUE;

        case VMCS_VM_INSTR_ERROR:        *out_val = v->vm_instr_error; return TRUE;
        case VMCS_EXIT_REASON:           *out_val = v->exit_reason; return TRUE;
        case VMCS_EXIT_INTR_INFO:        *out_val = v->exit_intr_info; return TRUE;
        case VMCS_EXIT_INSTR_LEN:        *out_val = v->exit_instr_len; return TRUE;
        case VMCS_EXIT_INSTR_INFO:       *out_val = v->exit_instr_info; return TRUE;

        case VMCS_GUEST_ES_LIMIT:        *out_val = v->guest_sregs.es.limit; return TRUE;
        case VMCS_GUEST_CS_LIMIT:        *out_val = v->guest_sregs.cs.limit; return TRUE;
        case VMCS_GUEST_SS_LIMIT:        *out_val = v->guest_sregs.ss.limit; return TRUE;
        case VMCS_GUEST_DS_LIMIT:        *out_val = v->guest_sregs.ds.limit; return TRUE;
        case VMCS_GUEST_FS_LIMIT:        *out_val = v->guest_sregs.fs.limit; return TRUE;
        case VMCS_GUEST_GS_LIMIT:        *out_val = v->guest_sregs.gs.limit; return TRUE;
        case VMCS_GUEST_LDTR_LIMIT:      *out_val = v->guest_sregs.ldt.limit; return TRUE;
        case VMCS_GUEST_TR_LIMIT:        *out_val = v->guest_sregs.tr.limit; return TRUE;
        case VMCS_GUEST_GDTR_LIMIT:      *out_val = v->guest_sregs.gdt.limit; return TRUE;
        case VMCS_GUEST_IDTR_LIMIT:      *out_val = v->guest_sregs.idt.limit; return TRUE;
        case VMCS_GUEST_ES_AR:           *out_val = NwEncodeArSimple(&v->guest_sregs.es); return TRUE;
        case VMCS_GUEST_CS_AR:           *out_val = NwEncodeArSimple(&v->guest_sregs.cs); return TRUE;
        case VMCS_GUEST_SS_AR:           *out_val = NwEncodeArSimple(&v->guest_sregs.ss); return TRUE;
        case VMCS_GUEST_DS_AR:           *out_val = NwEncodeArSimple(&v->guest_sregs.ds); return TRUE;
        case VMCS_GUEST_FS_AR:           *out_val = NwEncodeArSimple(&v->guest_sregs.fs); return TRUE;
        case VMCS_GUEST_GS_AR:           *out_val = NwEncodeArSimple(&v->guest_sregs.gs); return TRUE;
        case VMCS_GUEST_LDTR_AR:         *out_val = NwEncodeArSimple(&v->guest_sregs.ldt); return TRUE;
        case VMCS_GUEST_TR_AR:           *out_val = NwEncodeArSimple(&v->guest_sregs.tr); return TRUE;
        case VMCS_GUEST_INTERRUPTIBILITY:*out_val = v->guest_interruptibility; return TRUE;
        case VMCS_GUEST_ACTIVITY_STATE:  *out_val = v->guest_activity_state; return TRUE;
        case VMCS_GUEST_SYSENTER_CS:     *out_val = v->guest_sysenter_cs; return TRUE;
        case VMCS_HOST_SYSENTER_CS:      *out_val = v->host_sysenter_cs; return TRUE;

        case VMCS_CR0_GUEST_HOST_MASK:   *out_val = v->cr0_guest_host_mask; return TRUE;
        case VMCS_CR4_GUEST_HOST_MASK:   *out_val = v->cr4_guest_host_mask; return TRUE;
        case VMCS_CR0_READ_SHADOW:       *out_val = v->cr0_read_shadow; return TRUE;
        case VMCS_CR4_READ_SHADOW:       *out_val = v->cr4_read_shadow; return TRUE;
        case VMCS_EXIT_QUALIFICATION:    *out_val = v->exit_qualification; return TRUE;
        case VMCS_GUEST_LINEAR_ADDR:     *out_val = v->guest_linear_addr; return TRUE;

        case VMCS_GUEST_CR0:             *out_val = v->guest_sregs.cr0; return TRUE;
        case VMCS_GUEST_CR3:             *out_val = v->guest_sregs.cr3; return TRUE;
        case VMCS_GUEST_CR4:             *out_val = v->guest_sregs.cr4; return TRUE;
        case VMCS_GUEST_ES_BASE:         *out_val = v->guest_sregs.es.base; return TRUE;
        case VMCS_GUEST_CS_BASE:         *out_val = v->guest_sregs.cs.base; return TRUE;
        case VMCS_GUEST_SS_BASE:         *out_val = v->guest_sregs.ss.base; return TRUE;
        case VMCS_GUEST_DS_BASE:         *out_val = v->guest_sregs.ds.base; return TRUE;
        case VMCS_GUEST_FS_BASE:         *out_val = v->guest_sregs.fs.base; return TRUE;
        case VMCS_GUEST_GS_BASE:         *out_val = v->guest_sregs.gs.base; return TRUE;
        case VMCS_GUEST_LDTR_BASE:       *out_val = v->guest_sregs.ldt.base; return TRUE;
        case VMCS_GUEST_TR_BASE:         *out_val = v->guest_sregs.tr.base; return TRUE;
        case VMCS_GUEST_GDTR_BASE:       *out_val = v->guest_sregs.gdt.base; return TRUE;
        case VMCS_GUEST_IDTR_BASE:       *out_val = v->guest_sregs.idt.base; return TRUE;
        case VMCS_GUEST_DR7:             *out_val = v->guest_dr7; return TRUE;
        case VMCS_GUEST_RSP:             *out_val = v->guest_rsp; return TRUE;
        case VMCS_GUEST_RIP:             *out_val = v->guest_rip; return TRUE;
        case VMCS_GUEST_RFLAGS:          *out_val = v->guest_rflags; return TRUE;
        case VMCS_GUEST_SYSENTER_ESP:    *out_val = v->guest_sysenter_esp; return TRUE;
        case VMCS_GUEST_SYSENTER_EIP:    *out_val = v->guest_sysenter_eip; return TRUE;

        case VMCS_HOST_CR0:              *out_val = v->host_cr0; return TRUE;
        case VMCS_HOST_CR3:              *out_val = v->host_cr3; return TRUE;
        case VMCS_HOST_CR4:              *out_val = v->host_cr4; return TRUE;
        case VMCS_HOST_FS_BASE:          *out_val = v->host_fs_base; return TRUE;
        case VMCS_HOST_GS_BASE:          *out_val = v->host_gs_base; return TRUE;
        case VMCS_HOST_TR_BASE:          *out_val = v->host_tr_base; return TRUE;
        case VMCS_HOST_GDTR_BASE:        *out_val = v->host_gdtr_base; return TRUE;
        case VMCS_HOST_IDTR_BASE:        *out_val = v->host_idtr_base; return TRUE;
        case VMCS_HOST_SYSENTER_ESP:     *out_val = v->host_sysenter_esp; return TRUE;
        case VMCS_HOST_SYSENTER_EIP:     *out_val = v->host_sysenter_eip; return TRUE;
        case VMCS_HOST_RSP:              *out_val = v->host_rsp; return TRUE;
        case VMCS_HOST_RIP:              *out_val = v->host_rip; return TRUE;

        default:
            return FALSE;
    }
}

static BOOLEAN NwVmcs12Write(NW_VMCS12* v, ULONG32 field, ULONG64 val) {
    /* Read-only VM-exit information fields cannot be written by VMWRITE */
    if (((field >> 10) & 3u) == 1u) return FALSE;

    switch (field) {
        case VMCS_VPID:                  v->vpid = (USHORT)val; return TRUE;
        case VMCS_GUEST_ES_SEL:          v->guest_sregs.es.selector = (nw_u16)val; return TRUE;
        case VMCS_GUEST_CS_SEL:          v->guest_sregs.cs.selector = (nw_u16)val; return TRUE;
        case VMCS_GUEST_SS_SEL:          v->guest_sregs.ss.selector = (nw_u16)val; return TRUE;
        case VMCS_GUEST_DS_SEL:          v->guest_sregs.ds.selector = (nw_u16)val; return TRUE;
        case VMCS_GUEST_FS_SEL:          v->guest_sregs.fs.selector = (nw_u16)val; return TRUE;
        case VMCS_GUEST_GS_SEL:          v->guest_sregs.gs.selector = (nw_u16)val; return TRUE;
        case VMCS_GUEST_LDTR_SEL:        v->guest_sregs.ldt.selector = (nw_u16)val; return TRUE;
        case VMCS_GUEST_TR_SEL:          v->guest_sregs.tr.selector = (nw_u16)val; return TRUE;
        case VMCS_HOST_ES_SEL:           v->host_es_sel = (USHORT)val; return TRUE;
        case VMCS_HOST_CS_SEL:           v->host_cs_sel = (USHORT)val; return TRUE;
        case VMCS_HOST_SS_SEL:           v->host_ss_sel = (USHORT)val; return TRUE;
        case VMCS_HOST_DS_SEL:           v->host_ds_sel = (USHORT)val; return TRUE;
        case VMCS_HOST_FS_SEL:           v->host_fs_sel = (USHORT)val; return TRUE;
        case VMCS_HOST_GS_SEL:           v->host_gs_sel = (USHORT)val; return TRUE;
        case VMCS_HOST_TR_SEL:           v->host_tr_sel = (USHORT)val; return TRUE;

        case VMCS_MSR_BITMAP:            v->msr_bitmap = val; return TRUE;
        case VMCS_EPT_POINTER:           v->ept_pointer = val; return TRUE;
        case VMCS_LINK_POINTER:          v->guest_link_pointer = val; return TRUE;
        case VMCS_GUEST_IA32_DEBUGCTL:   v->guest_debugctl = val; return TRUE;
        case VMCS_GUEST_IA32_EFER:       v->guest_sregs.efer = val; return TRUE;
        case VMCS_HOST_IA32_EFER:        v->host_efer = val; return TRUE;

        case VMCS_PIN_BASED_CTLS:        v->pin_based_ctls = (ULONG32)val; return TRUE;
        case VMCS_CPU_BASED_CTLS:        v->cpu_based_ctls = (ULONG32)val; return TRUE;
        case VMCS_EXCEPTION_BITMAP:      v->exception_bitmap = (ULONG32)val; return TRUE;
        case VMCS_VM_EXIT_CTLS:          v->vm_exit_ctls = (ULONG32)val; return TRUE;
        case VMCS_VM_ENTRY_CTLS:         v->vm_entry_ctls = (ULONG32)val; return TRUE;
        case VMCS_VM_ENTRY_INTR_INFO:    v->vm_entry_intr_info = (ULONG32)val; return TRUE;
        case VMCS_VM_ENTRY_EXCEPTION_ERR:v->vm_entry_exception_err = (ULONG32)val; return TRUE;
        case VMCS_VM_ENTRY_INSTR_LEN:    v->vm_entry_instr_len = (ULONG32)val; return TRUE;
        case VMCS_CPU_BASED_CTLS2:       v->cpu_based_ctls2 = (ULONG32)val; return TRUE;

        case VMCS_GUEST_ES_LIMIT:        v->guest_sregs.es.limit = (nw_u32)val; return TRUE;
        case VMCS_GUEST_CS_LIMIT:        v->guest_sregs.cs.limit = (nw_u32)val; return TRUE;
        case VMCS_GUEST_SS_LIMIT:        v->guest_sregs.ss.limit = (nw_u32)val; return TRUE;
        case VMCS_GUEST_DS_LIMIT:        v->guest_sregs.ds.limit = (nw_u32)val; return TRUE;
        case VMCS_GUEST_FS_LIMIT:        v->guest_sregs.fs.limit = (nw_u32)val; return TRUE;
        case VMCS_GUEST_GS_LIMIT:        v->guest_sregs.gs.limit = (nw_u32)val; return TRUE;
        case VMCS_GUEST_LDTR_LIMIT:      v->guest_sregs.ldt.limit = (nw_u32)val; return TRUE;
        case VMCS_GUEST_TR_LIMIT:        v->guest_sregs.tr.limit = (nw_u32)val; return TRUE;
        case VMCS_GUEST_GDTR_LIMIT:      v->guest_sregs.gdt.limit = (nw_u16)val; return TRUE;
        case VMCS_GUEST_IDTR_LIMIT:      v->guest_sregs.idt.limit = (nw_u16)val; return TRUE;
        case VMCS_GUEST_ES_AR:           NwDecodeArSimple((ULONG32)val, &v->guest_sregs.es); return TRUE;
        case VMCS_GUEST_CS_AR:           NwDecodeArSimple((ULONG32)val, &v->guest_sregs.cs); return TRUE;
        case VMCS_GUEST_SS_AR:           NwDecodeArSimple((ULONG32)val, &v->guest_sregs.ss); return TRUE;
        case VMCS_GUEST_DS_AR:           NwDecodeArSimple((ULONG32)val, &v->guest_sregs.ds); return TRUE;
        case VMCS_GUEST_FS_AR:           NwDecodeArSimple((ULONG32)val, &v->guest_sregs.fs); return TRUE;
        case VMCS_GUEST_GS_AR:           NwDecodeArSimple((ULONG32)val, &v->guest_sregs.gs); return TRUE;
        case VMCS_GUEST_LDTR_AR:         NwDecodeArSimple((ULONG32)val, &v->guest_sregs.ldt); return TRUE;
        case VMCS_GUEST_TR_AR:           NwDecodeArSimple((ULONG32)val, &v->guest_sregs.tr); return TRUE;
        case VMCS_GUEST_INTERRUPTIBILITY:v->guest_interruptibility = (ULONG32)val; return TRUE;
        case VMCS_GUEST_ACTIVITY_STATE:  v->guest_activity_state = (ULONG32)val; return TRUE;
        case VMCS_GUEST_SYSENTER_CS:     v->guest_sysenter_cs = (ULONG32)val; return TRUE;
        case VMCS_HOST_SYSENTER_CS:      v->host_sysenter_cs = (ULONG32)val; return TRUE;

        case VMCS_CR0_GUEST_HOST_MASK:   v->cr0_guest_host_mask = val; return TRUE;
        case VMCS_CR4_GUEST_HOST_MASK:   v->cr4_guest_host_mask = val; return TRUE;
        case VMCS_CR0_READ_SHADOW:       v->cr0_read_shadow = val; return TRUE;
        case VMCS_CR4_READ_SHADOW:       v->cr4_read_shadow = val; return TRUE;

        case VMCS_GUEST_CR0:             v->guest_sregs.cr0 = val; return TRUE;
        case VMCS_GUEST_CR3:             v->guest_sregs.cr3 = val; return TRUE;
        case VMCS_GUEST_CR4:             v->guest_sregs.cr4 = val; return TRUE;
        case VMCS_GUEST_ES_BASE:         v->guest_sregs.es.base = val; return TRUE;
        case VMCS_GUEST_CS_BASE:         v->guest_sregs.cs.base = val; return TRUE;
        case VMCS_GUEST_SS_BASE:         v->guest_sregs.ss.base = val; return TRUE;
        case VMCS_GUEST_DS_BASE:         v->guest_sregs.ds.base = val; return TRUE;
        case VMCS_GUEST_FS_BASE:         v->guest_sregs.fs.base = val; return TRUE;
        case VMCS_GUEST_GS_BASE:         v->guest_sregs.gs.base = val; return TRUE;
        case VMCS_GUEST_LDTR_BASE:       v->guest_sregs.ldt.base = val; return TRUE;
        case VMCS_GUEST_TR_BASE:         v->guest_sregs.tr.base = val; return TRUE;
        case VMCS_GUEST_GDTR_BASE:       v->guest_sregs.gdt.base = val; return TRUE;
        case VMCS_GUEST_IDTR_BASE:       v->guest_sregs.idt.base = val; return TRUE;
        case VMCS_GUEST_DR7:             v->guest_dr7 = val; return TRUE;
        case VMCS_GUEST_RSP:             v->guest_rsp = val; return TRUE;
        case VMCS_GUEST_RIP:             v->guest_rip = val; return TRUE;
        case VMCS_GUEST_RFLAGS:          v->guest_rflags = val; return TRUE;
        case VMCS_GUEST_SYSENTER_ESP:    v->guest_sysenter_esp = val; return TRUE;
        case VMCS_GUEST_SYSENTER_EIP:    v->guest_sysenter_eip = val; return TRUE;

        case VMCS_HOST_CR0:              v->host_cr0 = val; return TRUE;
        case VMCS_HOST_CR3:              v->host_cr3 = val; return TRUE;
        case VMCS_HOST_CR4:              v->host_cr4 = val; return TRUE;
        case VMCS_HOST_FS_BASE:          v->host_fs_base = val; return TRUE;
        case VMCS_HOST_GS_BASE:          v->host_gs_base = val; return TRUE;
        case VMCS_HOST_TR_BASE:          v->host_tr_base = val; return TRUE;
        case VMCS_HOST_GDTR_BASE:        v->host_gdtr_base = val; return TRUE;
        case VMCS_HOST_IDTR_BASE:        v->host_idtr_base = val; return TRUE;
        case VMCS_HOST_SYSENTER_ESP:     v->host_sysenter_esp = val; return TRUE;
        case VMCS_HOST_SYSENTER_EIP:     v->host_sysenter_eip = val; return TRUE;
        case VMCS_HOST_RSP:              v->host_rsp = val; return TRUE;
        case VMCS_HOST_RIP:              v->host_rip = val; return TRUE;

        default:
            return FALSE;
    }
}

/* Decode memory operand linear address for VMX instructions (Intel SDM Vol. 3C §27.2.4) */
static BOOLEAN NwDecodeVmxMemOperandGpa(NW_VM* vm, NW_VCPU* vcpu, ULONG64 disp, ULONG32 instr_info, ULONG64* out_gpa) {
    ULONG32 scaling = instr_info & 3u;
    ULONG32 addr_sz = (instr_info >> 7) & 7u; /* 0=16-bit, 1=32-bit, 2=64-bit */
    ULONG32 seg_idx = (instr_info >> 15) & 7u;
    ULONG32 index_reg = (instr_info >> 18) & 0xFu;
    BOOLEAN index_invalid = (instr_info & (1u << 22)) != 0;
    ULONG32 base_reg = (instr_info >> 23) & 0xFu;
    BOOLEAN base_invalid = (instr_info & (1u << 27)) != 0;

    ULONG64 ea = disp;
    if (!base_invalid) {
        ea += *NwGuestGprPtrPublic(vcpu, base_reg);
    }
    if (!index_invalid) {
        ea += (*NwGuestGprPtrPublic(vcpu, index_reg) << scaling);
    }
    if (addr_sz == 0) ea &= 0xFFFFULL;
    else if (addr_sz == 1) ea &= 0xFFFFFFFFULL;

    ULONG64 seg_base = 0;
    if ((vcpu->cached_sregs.efer & (1ULL << 10)) == 0) {
        switch (seg_idx) {
            case 0: seg_base = vcpu->cached_sregs.es.base; break;
            case 1: seg_base = vcpu->cached_sregs.cs.base; break;
            case 2: seg_base = vcpu->cached_sregs.ss.base; break;
            case 3: seg_base = vcpu->cached_sregs.ds.base; break;
            case 4: seg_base = vcpu->cached_sregs.fs.base; break;
            case 5: seg_base = vcpu->cached_sregs.gs.base; break;
        }
    } else if (seg_idx == 4) {
        seg_base = vcpu->cached_sregs.fs.base;
    } else if (seg_idx == 5) {
        seg_base = vcpu->cached_sregs.gs.base;
    }

    ULONG64 gva = seg_base + ea;
    return NwTranslateGvaToGpa(vm, vcpu->cached_sregs.cr0, vcpu->cached_sregs.cr3,
                               vcpu->cached_sregs.cr4, vcpu->cached_sregs.efer, gva, out_gpa);
}

static void NwFlushVmcs12ToGuest(NW_VM* vm, NW_VCPU* vcpu) {
    if (vcpu->nested.vmcs12_loaded && vcpu->nested.current_vmcs12_gpa != 0xFFFFFFFFFFFFFFFFULL) {
        NwEptWriteGuestBytes(vm, vcpu->nested.current_vmcs12_gpa, &vcpu->nested.vmcs12, (ULONG32)sizeof(NW_VMCS12));
    }
}

static BOOLEAN NwEnterL2Guest(NW_VM* vm, NW_VCPU* vcpu, BOOLEAN is_resume) {
    NW_NESTED_VMX* n = &vcpu->nested;
    if (!n->vmcs12_loaded) {
        NwVmxFailInvalid(vcpu);
        return FALSE;
    }
    if (!is_resume && n->vmcs12.launched != 0) {
        NwVmxFailValid(vcpu, 4); /* VMLAUNCH with non-clear VMCS */
        return FALSE;
    }
    if (is_resume && n->vmcs12.launched == 0) {
        NwVmxFailValid(vcpu, 5); /* VMRESUME with non-launched VMCS */
        return FALSE;
    }
    if (!n->vmcs02_va) {
        NwVmxFailValid(vcpu, 7); /* VM entry with invalid control field(s) */
        return FALSE;
    }

    /* Save L1 state so L2 -> L1 exit can restore L1 cleanly */
    n->l1_sregs  = vcpu->cached_sregs;
    n->l1_rip    = vcpu->guest_rip;
    n->l1_rsp    = vcpu->guest_rsp;
    n->l1_rflags = vcpu->guest_rflags;
    n->l1_cr2    = vcpu->guest_cr2;

    /* Switch active hardware VMCS from L1 (vmcs_pa) to L2 (vmcs02_pa) */
    __vmx_vmclear(&vcpu->vmcs_pa);
    vcpu->gprs.launched = 0;

    if (__vmx_vmclear(&n->vmcs02_pa) != 0 || __vmx_vmptrld(&n->vmcs02_pa) != 0) {
        /* Restore vmcs01 cleanly on error */
        __vmx_vmptrld(&vcpu->vmcs_pa);
        NwProgramVmcsHostStatePublic();
        NwProgramVmcsControlsAndGuestPublic(vm, vcpu, FALSE);
        NwVmxFailValid(vcpu, 7);
        return FALSE;
    }

    /* Enable Shadow EPT02 when L1 enables EPT for L2 with a valid EPT12 root */
    BOOLEAN want_shadow_ept = ((n->vmcs12.cpu_based_ctls2 & CPU_BASED2_ENABLE_EPT) != 0)
                           && ((n->vmcs12.ept_pointer & 0x000FFFFFFFFFF000ULL) != 0)
                           && (n->shadow_eptp != 0);
    if (want_shadow_ept) {
        if (n->cached_ept12_ptr != n->vmcs12.ept_pointer) {
            NwShadowEptFlush(n);
            n->cached_ept12_ptr = n->vmcs12.ept_pointer;
        }
        n->shadow_ept_active = TRUE;
    } else {
        n->shadow_ept_active = FALSE;
    }

    /* Load L2 guest architectural state from VMCS12 into vcpu scratch + VMCS02 */
    vcpu->cached_sregs = n->vmcs12.guest_sregs;
    vcpu->guest_rip    = n->vmcs12.guest_rip;
    vcpu->guest_rsp    = n->vmcs12.guest_rsp;
    vcpu->guest_rflags = n->vmcs12.guest_rflags | 0x2ULL;

    n->vmcs12.launched = 1;
    n->in_l2 = TRUE;
    vcpu->gprs.launched = 0;

    NwProgramVmcsHostStatePublic();
    NwProgramVmcsControlsAndGuestPublic(vm, vcpu, FALSE);
    return TRUE;
}

BOOLEAN NwNestedReflectL2Exit(NW_VM* vm, NW_VCPU* vcpu, ULONG32 basic_reason, ULONG64 qual, ULONG32 ilen, ULONG32 exit_intr_info) {
    NW_NESTED_VMX* n = &vcpu->nested;
    if (!n->in_l2) return FALSE;

    /* External interrupts belong to L0 Windows scheduler; let L0 handle and resume L2 on next Run */
    if (basic_reason == VMX_EXIT_EXTERNAL_INTERRUPT) {
        return FALSE;
    }

    /* Shadow EPT02 demand paging: resolve valid EPT12 -> EPT01 translations transparently without exiting to L1 */
    if (basic_reason == VMX_EXIT_EPT_VIOLATION && n->shadow_ept_active) {
        size_t l2_gpa = 0;
        __vmx_vmread(VMCS_GUEST_PHYS_ADDR, &l2_gpa);
        if (NwShadowEptHandleViolation(vm, vcpu, (ULONG64)l2_gpa, qual)) {
            return TRUE; /* Stay in L2 on VMCS02 and re-execute the faulting L2 instruction! */
        }
    }

    /* Save L2 guest state back into VMCS12 */
    n->vmcs12.guest_sregs  = vcpu->cached_sregs;
    n->vmcs12.guest_rip    = vcpu->guest_rip;
    n->vmcs12.guest_rsp    = vcpu->guest_rsp;
    n->vmcs12.guest_rflags = vcpu->guest_rflags;
    n->vmcs12.exit_reason        = basic_reason;
    n->vmcs12.exit_qualification = qual;
    n->vmcs12.exit_instr_len     = ilen;
    n->vmcs12.exit_intr_info     = exit_intr_info;
    if (basic_reason == VMX_EXIT_EPT_VIOLATION) {
        size_t gpa = 0;
        __vmx_vmread(VMCS_GUEST_PHYS_ADDR, &gpa);
        n->vmcs12.guest_phys_addr = (ULONG64)gpa;
    }

    /* Tear down VMCS02 and switch hardware back to L1 VMCS01 */
    __vmx_vmclear(&n->vmcs02_pa);
    n->in_l2 = FALSE;
    n->shadow_ept_active = FALSE;

    __vmx_vmclear(&vcpu->vmcs_pa);
    __vmx_vmptrld(&vcpu->vmcs_pa);
    vcpu->gprs.launched = 0;

    /* Restore L1 host state from VMCS12 host-state area (falling back to saved L1 where unset) */
    vcpu->cached_sregs = n->l1_sregs;
    if (n->vmcs12.host_cr0) vcpu->cached_sregs.cr0 = n->vmcs12.host_cr0;
    if (n->vmcs12.host_cr3) vcpu->cached_sregs.cr3 = n->vmcs12.host_cr3;
    if (n->vmcs12.host_cr4) vcpu->cached_sregs.cr4 = n->vmcs12.host_cr4;
    if (n->vmcs12.host_efer) vcpu->cached_sregs.efer = n->vmcs12.host_efer;
    if (n->vmcs12.host_cs_sel) vcpu->cached_sregs.cs.selector = n->vmcs12.host_cs_sel;
    if (n->vmcs12.host_ds_sel) vcpu->cached_sregs.ds.selector = n->vmcs12.host_ds_sel;
    if (n->vmcs12.host_es_sel) vcpu->cached_sregs.es.selector = n->vmcs12.host_es_sel;
    if (n->vmcs12.host_ss_sel) vcpu->cached_sregs.ss.selector = n->vmcs12.host_ss_sel;
    if (n->vmcs12.host_fs_sel) vcpu->cached_sregs.fs.selector = n->vmcs12.host_fs_sel;
    if (n->vmcs12.host_gs_sel) vcpu->cached_sregs.gs.selector = n->vmcs12.host_gs_sel;
    if (n->vmcs12.host_tr_sel) vcpu->cached_sregs.tr.selector = n->vmcs12.host_tr_sel;
    if (n->vmcs12.host_fs_base) vcpu->cached_sregs.fs.base = n->vmcs12.host_fs_base;
    if (n->vmcs12.host_gs_base) vcpu->cached_sregs.gs.base = n->vmcs12.host_gs_base;
    if (n->vmcs12.host_tr_base) vcpu->cached_sregs.tr.base = n->vmcs12.host_tr_base;
    if (n->vmcs12.host_gdtr_base) vcpu->cached_sregs.gdt.base = n->vmcs12.host_gdtr_base;
    if (n->vmcs12.host_idtr_base) vcpu->cached_sregs.idt.base = n->vmcs12.host_idtr_base;

    vcpu->guest_rip    = n->vmcs12.host_rip ? n->vmcs12.host_rip : n->l1_rip;
    vcpu->guest_rsp    = n->vmcs12.host_rsp ? n->vmcs12.host_rsp : n->l1_rsp;
    vcpu->guest_rflags = 0x2ULL; /* Hardware clears IF/TF/RF on VM-Exit */
    vcpu->guest_cr2    = n->l1_cr2;

    NwProgramVmcsHostStatePublic();
    NwProgramVmcsControlsAndGuestPublic(vm, vcpu, FALSE);
    return TRUE;
}

BOOLEAN NwNestedHandleVmxInstruction(NW_VM* vm, NW_VCPU* vcpu, ULONG32 basic_reason, ULONG64 qual, ULONG32 instr_info, ULONG32 ilen) {
    if (!vm->nested_vtx_enabled) return FALSE;
    NW_NESTED_VMX* n = &vcpu->nested;

    switch (basic_reason) {
        case VMX_EXIT_VMXON: {
            ULONG64 op_gpa = 0, vmxon_gpa = 0;
            ULONG32 rev = 0;
            if ((vcpu->cached_sregs.cr4 & (1ULL << 13)) == 0 ||
                (n->guest_feature_control & 5ULL) != 5ULL) {
                NwVmxFailInvalid(vcpu);
            } else if (n->vmxon_active) {
                NwVmxFailValid(vcpu, 15); /* VMXON executed in VMX root operation */
            } else if (!NwDecodeVmxMemOperandGpa(vm, vcpu, qual, instr_info, &op_gpa) ||
                       !NwEptReadGuestBytes(vm, op_gpa, &vmxon_gpa, 8) ||
                       (vmxon_gpa & 0xFFFULL) != 0 ||
                       !NwEptReadGuestBytes(vm, vmxon_gpa, &rev, 4) ||
                       (rev & 0x7FFFFFFFu) != NW_NESTED_VMCS12_REVISION) {
                NwVmxFailInvalid(vcpu);
            } else {
                n->vmxon_active = TRUE;
                n->vmxon_gpa = vmxon_gpa;
                n->current_vmcs12_gpa = 0xFFFFFFFFFFFFFFFFULL;
                n->vmcs12_loaded = FALSE;
                NwVmxSucceed(vcpu);
            }
            vcpu->guest_rip += ilen;
            __vmx_vmwrite(VMCS_GUEST_RIP, vcpu->guest_rip);
            return TRUE;
        }

        case VMX_EXIT_VMXOFF: {
            if (!n->vmxon_active) {
                NwVmxFailInvalid(vcpu);
            } else {
                NwFlushVmcs12ToGuest(vm, vcpu);
                n->vmxon_active = FALSE;
                n->vmcs12_loaded = FALSE;
                n->vmxon_gpa = 0;
                n->current_vmcs12_gpa = 0xFFFFFFFFFFFFFFFFULL;
                NwVmxSucceed(vcpu);
            }
            vcpu->guest_rip += ilen;
            __vmx_vmwrite(VMCS_GUEST_RIP, vcpu->guest_rip);
            return TRUE;
        }

        case VMX_EXIT_VMCLEAR: {
            ULONG64 op_gpa = 0, target_gpa = 0;
            if (!n->vmxon_active) {
                NwVmxFailInvalid(vcpu);
            } else if (!NwDecodeVmxMemOperandGpa(vm, vcpu, qual, instr_info, &op_gpa) ||
                       !NwEptReadGuestBytes(vm, op_gpa, &target_gpa, 8) ||
                       (target_gpa & 0xFFFULL) != 0 ||
                       target_gpa == n->vmxon_gpa) {
                NwVmxFailValid(vcpu, 2); /* VMCLEAR with invalid physical address / VMXON ptr */
            } else {
                if (n->vmcs12_loaded && n->current_vmcs12_gpa == target_gpa) {
                    n->vmcs12.launched = 0;
                    NwFlushVmcs12ToGuest(vm, vcpu);
                    n->vmcs12_loaded = FALSE;
                    n->current_vmcs12_gpa = 0xFFFFFFFFFFFFFFFFULL;
                } else {
                    ULONG32 zero_launch = 0;
                    NwEptWriteGuestBytes(vm, target_gpa + FIELD_OFFSET(NW_VMCS12, launched), &zero_launch, 4);
                }
                NwVmxSucceed(vcpu);
            }
            vcpu->guest_rip += ilen;
            __vmx_vmwrite(VMCS_GUEST_RIP, vcpu->guest_rip);
            return TRUE;
        }

        case VMX_EXIT_VMPTRLD: {
            ULONG64 op_gpa = 0, target_gpa = 0;
            ULONG32 rev = 0;
            if (!n->vmxon_active) {
                NwVmxFailInvalid(vcpu);
            } else if (!NwDecodeVmxMemOperandGpa(vm, vcpu, qual, instr_info, &op_gpa) ||
                       !NwEptReadGuestBytes(vm, op_gpa, &target_gpa, 8) ||
                       (target_gpa & 0xFFFULL) != 0 ||
                       target_gpa == n->vmxon_gpa ||
                       !NwEptReadGuestBytes(vm, target_gpa, &rev, 4)) {
                NwVmxFailValid(vcpu, 9); /* VMPTRLD with invalid physical address */
            } else if ((rev & 0x7FFFFFFFu) != NW_NESTED_VMCS12_REVISION) {
                NwVmxFailValid(vcpu, 11); /* VMPTRLD with incorrect VMCS revision identifier */
            } else {
                NwFlushVmcs12ToGuest(vm, vcpu);
                RtlZeroMemory(&n->vmcs12, sizeof(n->vmcs12));
                NwEptReadGuestBytes(vm, target_gpa, &n->vmcs12, (ULONG32)sizeof(NW_VMCS12));
                n->vmcs12.revision_id = NW_NESTED_VMCS12_REVISION;
                n->current_vmcs12_gpa = target_gpa;
                n->vmcs12_loaded = TRUE;
                NwVmxSucceed(vcpu);
            }
            vcpu->guest_rip += ilen;
            __vmx_vmwrite(VMCS_GUEST_RIP, vcpu->guest_rip);
            return TRUE;
        }

        case VMX_EXIT_VMPTRST: {
            ULONG64 op_gpa = 0;
            if (!n->vmxon_active) {
                NwVmxFailInvalid(vcpu);
            } else if (!NwDecodeVmxMemOperandGpa(vm, vcpu, qual, instr_info, &op_gpa) ||
                       !NwEptWriteGuestBytes(vm, op_gpa, &n->current_vmcs12_gpa, 8)) {
                NwVmxFailValid(vcpu, 9);
            } else {
                NwVmxSucceed(vcpu);
            }
            vcpu->guest_rip += ilen;
            __vmx_vmwrite(VMCS_GUEST_RIP, vcpu->guest_rip);
            return TRUE;
        }

        case VMX_EXIT_VMREAD: {
            if (!n->vmxon_active || !n->vmcs12_loaded) {
                NwVmxFailInvalid(vcpu);
            } else {
                ULONG32 reg2 = (instr_info >> 28) & 0xFu; /* field encoding register */
                ULONG32 field = (ULONG32)(*NwGuestGprPtrPublic(vcpu, reg2));
                ULONG64 val = 0;
                if (!NwVmcs12Read(&n->vmcs12, field, &val)) {
                    NwVmxFailValid(vcpu, 12); /* Unsupported VMCS component */
                } else {
                    BOOLEAN is_reg = (instr_info & (1u << 10)) != 0;
                    if (is_reg) {
                        ULONG32 reg1 = (instr_info >> 3) & 0xFu;
                        *NwGuestGprPtrPublic(vcpu, reg1) = val;
                        if (reg1 == 4) __vmx_vmwrite(VMCS_GUEST_RSP, vcpu->guest_rsp);
                    } else {
                        ULONG64 op_gpa = 0;
                        ULONG32 sz = ((vcpu->cached_sregs.efer & (1ULL << 10)) != 0) ? 8u : 4u;
                        if (NwDecodeVmxMemOperandGpa(vm, vcpu, qual, instr_info, &op_gpa)) {
                            NwEptWriteGuestBytes(vm, op_gpa, &val, sz);
                        }
                    }
                    NwVmxSucceed(vcpu);
                }
            }
            vcpu->guest_rip += ilen;
            __vmx_vmwrite(VMCS_GUEST_RIP, vcpu->guest_rip);
            return TRUE;
        }

        case VMX_EXIT_VMWRITE: {
            if (!n->vmxon_active || !n->vmcs12_loaded) {
                NwVmxFailInvalid(vcpu);
            } else {
                ULONG32 reg2 = (instr_info >> 28) & 0xFu; /* field encoding register */
                ULONG32 field = (ULONG32)(*NwGuestGprPtrPublic(vcpu, reg2));
                ULONG64 val = 0;
                BOOLEAN is_reg = (instr_info & (1u << 10)) != 0;
                if (is_reg) {
                    ULONG32 reg1 = (instr_info >> 3) & 0xFu;
                    val = *NwGuestGprPtrPublic(vcpu, reg1);
                } else {
                    ULONG64 op_gpa = 0;
                    ULONG32 sz = ((vcpu->cached_sregs.efer & (1ULL << 10)) != 0) ? 8u : 4u;
                    if (NwDecodeVmxMemOperandGpa(vm, vcpu, qual, instr_info, &op_gpa)) {
                        NwEptReadGuestBytes(vm, op_gpa, &val, sz);
                    }
                }
                if (!NwVmcs12Write(&n->vmcs12, field, val)) {
                    NwVmxFailValid(vcpu, 12); /* Unsupported or read-only VMCS component */
                } else {
                    NwVmxSucceed(vcpu);
                }
            }
            vcpu->guest_rip += ilen;
            __vmx_vmwrite(VMCS_GUEST_RIP, vcpu->guest_rip);
            return TRUE;
        }

        case VMX_EXIT_VMLAUNCH:
        case VMX_EXIT_VMRESUME: {
            vcpu->guest_rip += ilen;
            __vmx_vmwrite(VMCS_GUEST_RIP, vcpu->guest_rip);
            if (!n->vmxon_active) {
                NwVmxFailInvalid(vcpu);
                return TRUE;
            }
            /* On success, active VMCS is now vmcs02 and guest_rip is L2's RIP! */
            (void)NwEnterL2Guest(vm, vcpu, basic_reason == VMX_EXIT_VMRESUME);
            return TRUE;
        }

        case VMX_EXIT_INVEPT:
        case VMX_EXIT_INVVPID: {
            if (!n->vmxon_active) {
                NwVmxFailInvalid(vcpu);
            } else {
                if (basic_reason == VMX_EXIT_INVEPT) {
                    NwShadowEptFlush(n);
                }
                struct { ULONG64 eptp; ULONG64 zero; } desc = { vm->eptp, 0 };
                NwAsmInvept(1, &desc);
                NwVmxSucceed(vcpu);
            }
            vcpu->guest_rip += ilen;
            __vmx_vmwrite(VMCS_GUEST_RIP, vcpu->guest_rip);
            return TRUE;
        }

        default:
            return FALSE;
    }
}
