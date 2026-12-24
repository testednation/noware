#pragma once

#include <ntddk.h>
#include <intrin.h>
#include "../include/noware/ioctl.h"
#include "noware_km_compat.h"

#define NW_POOL_TAG 'rWoN'

/* Intel VMX MSRs */
#define IA32_FEATURE_CONTROL        0x0000003Au
#define IA32_APIC_BASE              0x0000001Bu
#define IA32_SYSENTER_CS            0x00000174u
#define IA32_SYSENTER_ESP           0x00000175u
#define IA32_SYSENTER_EIP           0x00000176u
#define IA32_DEBUGCTL               0x000001D9u
#define IA32_PAT                    0x00000277u
#define IA32_VMX_BASIC              0x00000480u
#define IA32_VMX_PINBASED_CTLS      0x00000481u
#define IA32_VMX_PROCBASED_CTLS     0x00000482u
#define IA32_VMX_EXIT_CTLS          0x00000483u
#define IA32_VMX_ENTRY_CTLS         0x00000484u
#define IA32_VMX_MISC               0x00000485u
#define IA32_VMX_CR0_FIXED0         0x00000486u
#define IA32_VMX_CR0_FIXED1         0x00000487u
#define IA32_VMX_CR4_FIXED0         0x00000488u
#define IA32_VMX_CR4_FIXED1         0x00000489u
#define IA32_VMX_PROCBASED_CTLS2    0x0000048Bu
#define IA32_VMX_EPT_VPID_CAP       0x0000048Cu
#define IA32_VMX_TRUE_PINBASED_CTLS 0x0000048Du
#define IA32_VMX_TRUE_PROCBASED_CTLS 0x0000048Eu
#define IA32_VMX_TRUE_EXIT_CTLS     0x0000048Fu
#define IA32_VMX_TRUE_ENTRY_CTLS    0x00000490u
#define IA32_EFER                   0xC0000080u
#define IA32_STAR                   0xC0000081u
#define IA32_LSTAR                  0xC0000082u
#define IA32_CSTAR                  0xC0000083u
#define IA32_FMASK                  0xC0000084u
#define IA32_FS_BASE                0xC0000100u
#define IA32_GS_BASE                0xC0000101u
#define IA32_KERNEL_GS_BASE         0xC0000102u

/* VMCS Control bits */
#define PIN_BASED_EXT_INT_EXIT           (1u << 0)
#define PIN_BASED_NMI_EXITING            (1u << 3)

#define CPU_BASED_INTR_WINDOW_EXITING    (1u << 2)
#define CPU_BASED_HLT_EXITING            (1u << 7)
#define CPU_BASED_CR3_LOAD_EXITING       (1u << 15)
#define CPU_BASED_CR3_STORE_EXITING      (1u << 16)
#define CPU_BASED_CR8_LOAD_EXITING       (1u << 19)
#define CPU_BASED_CR8_STORE_EXITING      (1u << 20)
#define CPU_BASED_UNCOND_IO_EXITING      (1u << 24)
#define CPU_BASED_USE_MSR_BITMAPS        (1u << 28)
#define CPU_BASED_ACTIVATE_SECONDARY     (1u << 31)

#define CPU_BASED2_ENABLE_EPT            (1u << 1)
#define CPU_BASED2_ENABLE_RDTSCP         (1u << 3)
#define CPU_BASED2_ENABLE_VPID           (1u << 5)
#define CPU_BASED2_UNRESTRICTED_GUEST    (1u << 7)
#define CPU_BASED2_ENABLE_INVPCID        (1u << 12)

#define VM_EXIT_HOST_ADDR_SPACE_SIZE     (1u << 9)
#define VM_EXIT_SAVE_IA32_EFER           (1u << 20)
#define VM_EXIT_LOAD_IA32_EFER           (1u << 21)

#define VM_ENTRY_IA32E_MODE              (1u << 9)
#define VM_ENTRY_LOAD_IA32_EFER          (1u << 15)

/* VMCS Field Encodings */
#define VMCS_VPID                        0x0000u
#define VMCS_GUEST_ES_SEL                0x0800u
#define VMCS_GUEST_CS_SEL                0x0802u
#define VMCS_GUEST_SS_SEL                0x0804u
#define VMCS_GUEST_DS_SEL                0x0806u
#define VMCS_GUEST_FS_SEL                0x0808u
#define VMCS_GUEST_GS_SEL                0x080Au
#define VMCS_GUEST_LDTR_SEL              0x080Cu
#define VMCS_GUEST_TR_SEL                0x080Eu
#define VMCS_HOST_ES_SEL                 0x0C00u
#define VMCS_HOST_CS_SEL                 0x0C02u
#define VMCS_HOST_SS_SEL                 0x0C04u
#define VMCS_HOST_DS_SEL                 0x0C06u
#define VMCS_HOST_FS_SEL                 0x0C08u
#define VMCS_HOST_GS_SEL                 0x0C0Au
#define VMCS_HOST_TR_SEL                 0x0C0Cu

#define VMCS_MSR_BITMAP                  0x2004u
#define VMCS_EPT_POINTER                 0x201Au
#define VMCS_GUEST_PHYS_ADDR             0x2400u
#define VMCS_LINK_POINTER                0x2800u
#define VMCS_GUEST_IA32_DEBUGCTL         0x2802u
#define VMCS_GUEST_IA32_EFER             0x2806u
#define VMCS_HOST_IA32_EFER              0x2C02u

#define VMCS_PIN_BASED_CTLS              0x4000u
#define VMCS_CPU_BASED_CTLS              0x4002u
#define VMCS_EXCEPTION_BITMAP            0x4004u
#define VMCS_VM_EXIT_CTLS                0x400Cu
#define VMCS_VM_ENTRY_CTLS               0x4012u
#define VMCS_VM_ENTRY_INTR_INFO          0x4016u
#define VMCS_VM_ENTRY_EXCEPTION_ERR      0x4018u
#define VMCS_VM_ENTRY_INSTR_LEN          0x401Au
#define VMCS_CPU_BASED_CTLS2             0x401Eu

#define VMCS_VM_INSTR_ERROR              0x4400u
#define VMCS_EXIT_REASON                 0x4402u
#define VMCS_EXIT_INTR_INFO              0x4404u
#define VMCS_EXIT_INSTR_LEN              0x440Cu
#define VMCS_EXIT_INSTR_INFO             0x440Eu

#define VMCS_GUEST_ES_LIMIT              0x4800u
#define VMCS_GUEST_CS_LIMIT              0x4802u
#define VMCS_GUEST_SS_LIMIT              0x4804u
#define VMCS_GUEST_DS_LIMIT              0x4806u
#define VMCS_GUEST_FS_LIMIT              0x4808u
#define VMCS_GUEST_GS_LIMIT              0x480Au
#define VMCS_GUEST_LDTR_LIMIT            0x480Cu
#define VMCS_GUEST_TR_LIMIT              0x480Eu
#define VMCS_GUEST_GDTR_LIMIT            0x4810u
#define VMCS_GUEST_IDTR_LIMIT            0x4812u
#define VMCS_GUEST_ES_AR                 0x4814u
#define VMCS_GUEST_CS_AR                 0x4816u
#define VMCS_GUEST_SS_AR                 0x4818u
#define VMCS_GUEST_DS_AR                 0x481Au
#define VMCS_GUEST_FS_AR                 0x481Cu
#define VMCS_GUEST_GS_AR                 0x481Eu
#define VMCS_GUEST_LDTR_AR               0x4820u
#define VMCS_GUEST_TR_AR                 0x4822u
#define VMCS_GUEST_INTERRUPTIBILITY      0x4824u
#define VMCS_GUEST_ACTIVITY_STATE        0x4826u
#define VMCS_GUEST_SYSENTER_CS           0x482Au
#define VMCS_HOST_SYSENTER_CS            0x4C00u

#define VMCS_CR0_GUEST_HOST_MASK         0x6000u
#define VMCS_CR4_GUEST_HOST_MASK         0x6002u
#define VMCS_CR0_READ_SHADOW             0x6004u
#define VMCS_CR4_READ_SHADOW             0x6006u
#define VMCS_EXIT_QUALIFICATION          0x6400u
#define VMCS_GUEST_LINEAR_ADDR           0x640Au

#define VMCS_GUEST_CR0                   0x6800u
#define VMCS_GUEST_CR3                   0x6802u
#define VMCS_GUEST_CR4                   0x6804u
#define VMCS_GUEST_ES_BASE               0x6806u
#define VMCS_GUEST_CS_BASE               0x6808u
#define VMCS_GUEST_SS_BASE               0x680Au
#define VMCS_GUEST_DS_BASE               0x680Cu
#define VMCS_GUEST_FS_BASE               0x680Eu
#define VMCS_GUEST_GS_BASE               0x6810u
#define VMCS_GUEST_LDTR_BASE             0x6812u
#define VMCS_GUEST_TR_BASE               0x6814u
#define VMCS_GUEST_GDTR_BASE             0x6816u
#define VMCS_GUEST_IDTR_BASE             0x6818u
#define VMCS_GUEST_DR7                   0x681Au
#define VMCS_GUEST_RSP                   0x681Cu
#define VMCS_GUEST_RIP                   0x681Eu
#define VMCS_GUEST_RFLAGS                0x6820u
#define VMCS_GUEST_SYSENTER_ESP          0x6824u
#define VMCS_GUEST_SYSENTER_EIP          0x6826u

#define VMCS_HOST_CR0                    0x6C00u
#define VMCS_HOST_CR3                    0x6C02u
#define VMCS_HOST_CR4                    0x6C04u
#define VMCS_HOST_FS_BASE                0x6C06u
#define VMCS_HOST_GS_BASE                0x6C08u
#define VMCS_HOST_TR_BASE                0x6C0Au
#define VMCS_HOST_GDTR_BASE              0x6C0Cu
#define VMCS_HOST_IDTR_BASE              0x6C0Eu
#define VMCS_HOST_SYSENTER_ESP           0x6C10u
#define VMCS_HOST_SYSENTER_EIP           0x6C12u
#define VMCS_HOST_RSP                    0x6C14u
#define VMCS_HOST_RIP                    0x6C16u

/* Intel SDM Appendix C Basic Exit Reasons */
#define VMX_EXIT_EXCEPTION_NMI           0
#define VMX_EXIT_EXTERNAL_INTERRUPT      1
#define VMX_EXIT_TRIPLE_FAULT            2
#define VMX_EXIT_INTR_WINDOW             7
#define VMX_EXIT_CPUID                   10
#define VMX_EXIT_HLT                     12
#define VMX_EXIT_VMCALL                  18
#define VMX_EXIT_VMCLEAR                 19
#define VMX_EXIT_VMLAUNCH                20
#define VMX_EXIT_VMPTRLD                 21
#define VMX_EXIT_VMPTRST                 22
#define VMX_EXIT_VMREAD                  23
#define VMX_EXIT_VMRESUME                24
#define VMX_EXIT_VMWRITE                 25
#define VMX_EXIT_VMXOFF                  26
#define VMX_EXIT_VMXON                   27
#define VMX_EXIT_CR_ACCESS               28
#define VMX_EXIT_IO_INSTRUCTION          30
#define VMX_EXIT_RDMSR                   31
#define VMX_EXIT_WRMSR                   32
#define VMX_EXIT_ENTRY_FAIL_GUEST        33
#define VMX_EXIT_EPT_VIOLATION           48
#define VMX_EXIT_EPT_MISCONFIG           49
#define VMX_EXIT_INVEPT                  50
#define VMX_EXIT_INVVPID                 53
#define VMX_EXIT_XSETBV                  55

#define NW_NESTED_VMCS12_REVISION        0x10000001u

#define NW_MAX_VMS        16
#define NW_MAX_VCPUS      16
#define NW_MAX_MEM_SLOTS  32

/* Guest GPR register frame saved/restored by vmx_asm.asm */
typedef struct _NW_GUEST_GPRS {
    ULONG64 rax; /* 0x00 */
    ULONG64 rbx; /* 0x08 */
    ULONG64 rcx; /* 0x10 */
    ULONG64 rdx; /* 0x18 */
    ULONG64 rsi; /* 0x20 */
    ULONG64 rdi; /* 0x28 */
    ULONG64 rbp; /* 0x30 */
    ULONG64 r8;  /* 0x38 */
    ULONG64 r9;  /* 0x40 */
    ULONG64 r10; /* 0x48 */
    ULONG64 r11; /* 0x50 */
    ULONG64 r12; /* 0x58 */
    ULONG64 r13; /* 0x60 */
    ULONG64 r14; /* 0x68 */
    ULONG64 r15; /* 0x70 */
    ULONG64 launched; /* 0x78: 0 = VMLAUNCH, 1 = VMRESUME */
} NW_GUEST_GPRS;

/* Software VMCS12 backing an L1 guest hypervisor's L2 virtual machine */
typedef struct _NW_VMCS12 {
    ULONG32 revision_id;
    ULONG32 abort_indicator;
    ULONG32 launched;
    ULONG32 vm_instr_error;

    /* Controls */
    USHORT  vpid;
    USHORT  pad0;
    ULONG32 pin_based_ctls;
    ULONG32 cpu_based_ctls;
    ULONG32 cpu_based_ctls2;
    ULONG32 exception_bitmap;
    ULONG32 vm_exit_ctls;
    ULONG32 vm_entry_ctls;
    ULONG32 vm_entry_intr_info;
    ULONG32 vm_entry_exception_err;
    ULONG32 vm_entry_instr_len;
    ULONG64 msr_bitmap;
    ULONG64 ept_pointer;
    ULONG64 cr0_guest_host_mask;
    ULONG64 cr4_guest_host_mask;
    ULONG64 cr0_read_shadow;
    ULONG64 cr4_read_shadow;

    /* VM-Exit Information */
    ULONG32 exit_reason;
    ULONG32 exit_intr_info;
    ULONG32 exit_instr_len;
    ULONG32 exit_instr_info;
    ULONG64 exit_qualification;
    ULONG64 guest_linear_addr;
    ULONG64 guest_phys_addr;

    /* L2 Guest State */
    struct nw_sregs guest_sregs;
    ULONG64 guest_rip;
    ULONG64 guest_rsp;
    ULONG64 guest_rflags;
    ULONG64 guest_dr7;
    ULONG64 guest_debugctl;
    ULONG64 guest_link_pointer;
    ULONG32 guest_interruptibility;
    ULONG32 guest_activity_state;
    ULONG32 guest_sysenter_cs;
    ULONG32 pad1;
    ULONG64 guest_sysenter_esp;
    ULONG64 guest_sysenter_eip;

    /* L1 Host State (restored on L2 -> L1 VM-Exit) */
    USHORT  host_es_sel, host_cs_sel, host_ss_sel, host_ds_sel;
    USHORT  host_fs_sel, host_gs_sel, host_tr_sel, pad2;
    ULONG64 host_cr0;
    ULONG64 host_cr3;
    ULONG64 host_cr4;
    ULONG64 host_fs_base;
    ULONG64 host_gs_base;
    ULONG64 host_tr_base;
    ULONG64 host_gdtr_base;
    ULONG64 host_idtr_base;
    ULONG32 host_sysenter_cs;
    ULONG32 pad3;
    ULONG64 host_sysenter_esp;
    ULONG64 host_sysenter_eip;
    ULONG64 host_rsp;
    ULONG64 host_rip;
    ULONG64 host_efer;
} NW_VMCS12;

typedef struct _NW_NESTED_VMX {
    BOOLEAN vmxon_active;
    BOOLEAN vmcs12_loaded;
    BOOLEAN in_l2;
    BOOLEAN pad0;
    ULONG64 vmxon_gpa;
    ULONG64 current_vmcs12_gpa;
    ULONG64 guest_feature_control;
    PVOID   vmcs02_va;
    ULONG64 vmcs02_pa;
    ULONG64 vmcs02_launched;
    NW_VMCS12 vmcs12;
    /* Saved L1 state while L2 is executing on vmcs02 */
    struct nw_sregs l1_sregs;
    ULONG64 l1_rip;
    ULONG64 l1_rsp;
    ULONG64 l1_rflags;
    ULONG64 l1_cr2;
    /* Pre-allocated Shadow EPT (EPT02 = EPT12 -> EPT01) page pool (zero DISPATCH_LEVEL allocs) */
    PVOID   shadow_ept_pool_va;
    ULONG64 shadow_ept_pool_pa;
    ULONG32 shadow_ept_pool_pages;
    ULONG32 shadow_ept_pool_used;
    ULONG64 shadow_eptp;
    ULONG64 cached_ept12_ptr;
    BOOLEAN shadow_ept_active;
} NW_NESTED_VMX;

#define NW_SHADOW_EPT_POOL_PAGES 128u

typedef struct _NW_EPT_PAGE {
    LIST_ENTRY list;
    PVOID va;
    ULONG64 pa;
} NW_EPT_PAGE;

typedef struct _NW_MEM_SLOT {
    BOOLEAN active;
    ULONG32 flags;
    ULONG64 gpa;
    ULONG64 size;
    ULONG64 hva;
    PMDL mdl;
    PVOID sys_va;
} NW_MEM_SLOT;

/* AMD-V / SVM MSRs, Intercepts, Exit Codes & 4KB VMCB Layout (AMD APM Vol. 2) */
#define MSR_AMD_VM_CR                    0xC0010114u
#define MSR_AMD_VM_HSAVE_PA              0xC0010117u
#define AMD_EFER_SVME                    (1ULL << 12)
#define AMD_VM_CR_SVMDIS                 (1ULL << 4)

#define SVM_INTERCEPT_CPUID              (1u << 18)
#define SVM_INTERCEPT_HLT                (1u << 24)
#define SVM_INTERCEPT_IOIO_PROT          (1u << 27)
#define SVM_INTERCEPT_MSR_PROT           (1u << 28)
#define SVM_INTERCEPT_SHUTDOWN           (1u << 31)

#define SVM_INTERCEPT2_VMRUN             (1u << 0)
#define SVM_INTERCEPT2_VMMCALL           (1u << 1)
#define SVM_INTERCEPT2_VMLOAD            (1u << 2)
#define SVM_INTERCEPT2_VMSAVE            (1u << 3)
#define SVM_INTERCEPT2_STGI              (1u << 4)
#define SVM_INTERCEPT2_CLGI              (1u << 5)
#define SVM_INTERCEPT2_SKINIT            (1u << 6)

#define SVM_EXIT_CPUID                   0x072ULL
#define SVM_EXIT_HLT                     0x078ULL
#define SVM_EXIT_IOIO                    0x07BULL
#define SVM_EXIT_MSR                     0x07CULL
#define SVM_EXIT_SHUTDOWN                0x07FULL
#define SVM_EXIT_VMRUN                   0x080ULL
#define SVM_EXIT_VMMCALL                 0x081ULL
#define SVM_EXIT_VMLOAD                  0x082ULL
#define SVM_EXIT_VMSAVE                  0x083ULL
#define SVM_EXIT_STGI                    0x084ULL
#define SVM_EXIT_CLGI                    0x085ULL
#define SVM_EXIT_NPF                     0x400ULL
#define SVM_EXIT_ERR                     0xFFFFFFFFFFFFFFFFULL

#pragma pack(push, 1)
typedef struct _NW_VMCB_SEG {
    USHORT  selector;
    USHORT  attrib;
    ULONG32 limit;
    ULONG64 base;
} NW_VMCB_SEG;

typedef struct _NW_VMCB {
    /* Control Area (0x000 - 0x3FF) */
    ULONG32 intercept_cr;       /* 0x000 */
    ULONG32 intercept_dr;       /* 0x004 */
    ULONG32 intercept_exc;      /* 0x008 */
    ULONG32 intercept_misc1;    /* 0x00C */
    ULONG32 intercept_misc2;    /* 0x010 */
    UCHAR   rsvd0[0x2C];        /* 0x014 - 0x03F */
    ULONG64 iopm_base_pa;       /* 0x040 */
    ULONG64 msrpm_base_pa;      /* 0x048 */
    ULONG64 tsc_offset;         /* 0x050 */
    ULONG32 guest_asid;         /* 0x058 */
    ULONG32 tlb_control;        /* 0x05C */
    ULONG64 v_intr;             /* 0x060 */
    ULONG64 interrupt_shadow;   /* 0x068 */
    ULONG64 exitcode;           /* 0x070 */
    ULONG64 exitinfo1;          /* 0x078 */
    ULONG64 exitinfo2;          /* 0x080 */
    ULONG64 exitintinfo;        /* 0x088 */
    ULONG64 np_enable;          /* 0x090 */
    UCHAR   rsvd1[0x10];        /* 0x098 - 0x0A7 */
    ULONG64 eventinj;           /* 0x0A8 */
    ULONG64 n_cr3;              /* 0x0B0 */
    ULONG64 lbr_virt_enable;    /* 0x0B8 */
    ULONG64 vmcb_clean;         /* 0x0C0 */
    ULONG64 nrip;               /* 0x0C8 */
    UCHAR   num_bytes_fetched;  /* 0x0D0 */
    UCHAR   guest_instr_bytes[15]; /* 0x0D1 - 0x0DF */
    UCHAR   rsvd2[0x320];       /* 0x0E0 - 0x3FF */

    /* State Save Area (0x400 - 0x6FF) */
    NW_VMCB_SEG es;             /* 0x400 */
    NW_VMCB_SEG cs;             /* 0x410 */
    NW_VMCB_SEG ss;             /* 0x420 */
    NW_VMCB_SEG ds;             /* 0x430 */
    NW_VMCB_SEG fs;             /* 0x440 */
    NW_VMCB_SEG gs;             /* 0x450 */
    NW_VMCB_SEG gdtr;           /* 0x460 */
    NW_VMCB_SEG ldtr;           /* 0x470 */
    NW_VMCB_SEG idtr;           /* 0x480 */
    NW_VMCB_SEG tr;             /* 0x490 */
    UCHAR   rsvd3[0x2B];        /* 0x4A0 - 0x4CA */
    UCHAR   cpl;                /* 0x4CB */
    ULONG32 rsvd4;              /* 0x4CC */
    ULONG64 efer;               /* 0x4D0 */
    UCHAR   rsvd5[0x70];        /* 0x4D8 - 0x547 */
    ULONG64 cr4;                /* 0x548 */
    ULONG64 cr3;                /* 0x550 */
    ULONG64 cr0;                /* 0x558 */
    ULONG64 dr7;                /* 0x560 */
    ULONG64 dr6;                /* 0x568 */
    ULONG64 rflags;             /* 0x570 */
    ULONG64 rip;                /* 0x578 */
    UCHAR   rsvd6[0x58];        /* 0x580 - 0x5D7 */
    ULONG64 rsp;                /* 0x5D8 */
    UCHAR   rsvd7[0x18];        /* 0x5E0 - 0x5F7 */
    ULONG64 rax;                /* 0x5F8 */
    ULONG64 star;               /* 0x600 */
    ULONG64 lstar;              /* 0x608 */
    ULONG64 cstar;              /* 0x610 */
    ULONG64 sfmask;             /* 0x618 */
    ULONG64 kernel_gs_base;     /* 0x620 */
    ULONG64 sysenter_cs;        /* 0x628 */
    ULONG64 sysenter_esp;       /* 0x630 */
    ULONG64 sysenter_eip;       /* 0x638 */
    ULONG64 cr2;                /* 0x640 */
    UCHAR   rsvd8[0x20];        /* 0x648 - 0x667 */
    ULONG64 g_pat;              /* 0x668 */
    UCHAR   rsvd9[0x990];       /* 0x670 - 0xFFF (total 4096 bytes) */
} NW_VMCB;
#pragma pack(pop)

typedef struct _NW_NESTED_SVM {
    BOOLEAN svme_enabled;
    BOOLEAN in_l2;
    BOOLEAN gif;
    BOOLEAN pad0;
    ULONG64 hsave_gpa;
    ULONG64 vmcb12_gpa;
    PVOID   vmcb02_va;
    ULONG64 vmcb02_pa;
    PVOID   vmcb12_cache_va;
    ULONG64 l1_rip;
    ULONG64 l1_rsp;
    ULONG64 l1_rax;
    ULONG64 l1_rflags;
    ULONG64 nested_vmrun_count;
} NW_NESTED_SVM;

typedef struct _NW_VCPU {
    BOOLEAN active;
    ULONG32 vcpu_id;
    PVOID vmcs_va;
    ULONG64 vmcs_pa;
    PVOID vmcb_va;
    ULONG64 vmcb_pa;
    PVOID msr_bitmap_va;
    ULONG64 msr_bitmap_pa;
    NW_GUEST_GPRS gprs;
    ULONG64 guest_rip;
    ULONG64 guest_rsp;
    ULONG64 guest_rflags;
    ULONG64 guest_cr2;
    ULONG64 guest_cr8;
    ULONG64 guest_apic_base;
    ULONG64 guest_star;
    ULONG64 guest_lstar;
    ULONG64 guest_cstar;
    ULONG64 guest_fmask;
    ULONG64 guest_kernel_gs_base;
    ULONG64 guest_sysenter_cs;
    ULONG64 guest_sysenter_esp;
    ULONG64 guest_sysenter_eip;
    ULONG64 guest_mtrr_def_type;
    ULONG64 guest_pat;
    PVOID   guest_fx_raw;
    PVOID   guest_fx_va;
    PVOID   host_fx_raw;
    PVOID   host_fx_va;
    BOOLEAN has_pending_irq;
    struct nw_irq_inject pending_irq;
    BOOLEAN vmcs_initialized;
    struct nw_sregs cached_sregs;
    NW_NESTED_VMX nested;
    NW_NESTED_SVM nested_svm;
    FAST_MUTEX lock;
} NW_VCPU;

typedef struct _NW_VM {
    BOOLEAN active;
    BOOLEAN destroying;
    BOOLEAN nested_vtx_enabled;
    volatile LONG ref_count;
    ULONG32 vm_id;
    PFILE_OBJECT owner_file;
    PVOID ept_pml4_va;
    ULONG64 ept_pml4_pa;
    ULONG64 eptp;
    LIST_ENTRY ept_pages;
    NW_MEM_SLOT slots[NW_MAX_MEM_SLOTS];
    KSPIN_LOCK slots_spinlock;
    NW_VCPU vcpus[NW_MAX_VCPUS];
    FAST_MUTEX lock;
} NW_VM;

typedef struct _NW_CPU_STATE {
    BOOLEAN vmx_enabled;
    BOOLEAN svm_enabled;
    PVOID vmxon_va;
    ULONG64 vmxon_pa;
    PVOID hsave_va;
    ULONG64 hsave_pa;
} NW_CPU_STATE;

typedef struct _NW_GLOBAL {
    BOOLEAN vmx_supported;
    BOOLEAN svm_supported;
    BOOLEAN is_amd_svm;
    ULONG64 capabilities;
    ULONG32 vmx_revision_id;
    ULONG32 svm_asid_count;
    ULONG32 cpu_count;
    NW_CPU_STATE* cpus;
    NW_VM vms[NW_MAX_VMS];
    FAST_MUTEX vm_table_lock;
} NW_GLOBAL;

extern NW_GLOBAL g_nw;

#pragma pack(push, 1)
typedef struct _NW_DT_REG {
    USHORT limit;
    ULONG64 base;
} NW_DT_REG;
#pragma pack(pop)

/* MASM / GAS assembly helpers (vmx_asm.asm / vmx_asm_gas.S) */
ULONG64 NwAsmVmxRun(NW_GUEST_GPRS* gprs);
ULONG64 NwAsmSvmRun(ULONG64 vmcb_pa, NW_GUEST_GPRS* gprs);
USHORT  NwAsmReadCs(void);
USHORT  NwAsmReadDs(void);
USHORT  NwAsmReadEs(void);
USHORT  NwAsmReadFs(void);
USHORT  NwAsmReadGs(void);
USHORT  NwAsmReadSs(void);
USHORT  NwAsmReadTr(void);
USHORT  NwAsmReadLdtr(void);
void    NwAsmSgdt(NW_DT_REG* out);
void    NwAsmSidt(NW_DT_REG* out);
void    NwAsmLgdt(const NW_DT_REG* in);
void    NwAsmLidt(const NW_DT_REG* in);
ULONG32 NwAsmLoadAr(USHORT sel);
ULONG32 NwAsmInvept(ULONG64 type, void* desc);
void    NwAsmFxSave(void* buf512);
void    NwAsmFxRstor(const void* buf512);

/* EPT / NPT functions (ept.c) */
NTSTATUS NwEptInitVm(NW_VM* vm);
void     NwEptDestroyVm(NW_VM* vm);
NTSTATUS NwEptSetMemoryRegion(NW_VM* vm, const struct nw_memory_region* req);
BOOLEAN  NwEptReadGuestBytes(NW_VM* vm, ULONG64 gpa, PVOID dst, ULONG32 len);
BOOLEAN  NwEptWriteGuestBytes(NW_VM* vm, ULONG64 gpa, const VOID* src, ULONG32 len);
BOOLEAN  NwTranslateGvaToGpa(NW_VM* vm, ULONG64 cr0, ULONG64 cr3, ULONG64 cr4, ULONG64 efer, ULONG64 gva, ULONG64* out_gpa);
BOOLEAN  NwEptTranslateGpaToHpa(NW_VM* vm, ULONG64 gpa, ULONG64* out_hpa, ULONG64* out_perms);
NTSTATUS NwShadowEptInit(NW_NESTED_VMX* n);
void     NwShadowEptFlush(NW_NESTED_VMX* n);
void     NwShadowEptDestroy(NW_NESTED_VMX* n);
BOOLEAN  NwShadowEptHandleViolation(NW_VM* vm, NW_VCPU* vcpu, ULONG64 l2_gpa, ULONG64 exit_qual);

/* Intel VMX functions (vmx.c) */
NTSTATUS NwVmxGlobalInit(void);
void     NwVmxGlobalShutdown(void);
NTSTATUS NwVcpuInit(NW_VM* vm, ULONG32 vcpu_id);
void     NwVcpuDestroy(NW_VCPU* vcpu);
NTSTATUS NwVcpuGetRegs(NW_VCPU* vcpu, struct nw_regs* regs);
NTSTATUS NwVcpuSetRegs(NW_VCPU* vcpu, const struct nw_regs* regs);
NTSTATUS NwVcpuGetSregs(NW_VCPU* vcpu, struct nw_sregs* sregs);
NTSTATUS NwVcpuSetSregs(NW_VCPU* vcpu, const struct nw_sregs* sregs);
NTSTATUS NwVcpuRun(NW_VM* vm, NW_VCPU* vcpu, struct nw_run_vcpu* run);
void     NwProgramVmcsHostStatePublic(void);
void     NwProgramVmcsControlsAndGuestPublic(NW_VM* vm, NW_VCPU* vcpu, BOOLEAN request_irq_win);
void     NwSyncGuestStateFromVmcsPublic(NW_VCPU* vcpu);
ULONG64* NwGuestGprPtrPublic(NW_VCPU* vcpu, ULONG32 idx);

/* Nested VT-x functions (nested_vmx.c) */
void     NwNestedVmxInitVcpu(NW_VCPU* vcpu);
void     NwNestedVmxDestroyVcpu(NW_VCPU* vcpu);
BOOLEAN  NwNestedReadMsr(NW_VM* vm, NW_VCPU* vcpu, ULONG32 msr, ULONG64* out_val);
BOOLEAN  NwNestedWriteMsr(NW_VM* vm, NW_VCPU* vcpu, ULONG32 msr, ULONG64 val);
BOOLEAN  NwNestedHandleVmxInstruction(NW_VM* vm, NW_VCPU* vcpu, ULONG32 basic_reason, ULONG64 qual, ULONG32 instr_info, ULONG32 ilen);
BOOLEAN  NwNestedReflectL2Exit(NW_VM* vm, NW_VCPU* vcpu, ULONG32 basic_reason, ULONG64 qual, ULONG32 ilen, ULONG32 exit_intr_info);

/* AMD-V / SVM + Nested NPT functions (svm.c) */
NTSTATUS NwSvmGlobalInit(void);
void     NwSvmGlobalShutdown(void);
NTSTATUS NwSvmVcpuInit(NW_VM* vm, ULONG32 vcpu_id);
void     NwSvmVcpuDestroy(NW_VCPU* vcpu);
NTSTATUS NwSvmVcpuRun(NW_VM* vm, NW_VCPU* vcpu, struct nw_run_vcpu* run);
