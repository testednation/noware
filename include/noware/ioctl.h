#pragma once
/*
 * NoWare KVM-Style Hypervisor ABI (Shared between Ring-0 noware_hv.sys and User-Mode VMM)
 * Pure C-compatible header for WDK kernel compilation and C++20 user-mode compilation.
 */

#ifdef _KERNEL_MODE
#include <ntddk.h>
typedef signed char        nw_s8;
typedef unsigned char      nw_u8;
typedef signed short       nw_s16;
typedef unsigned short     nw_u16;
typedef signed int         nw_s32;
typedef unsigned int       nw_u32;
typedef signed long long   nw_s64;
typedef unsigned long long nw_u64;
#else
#include <stdint.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winioctl.h>
#endif
typedef int8_t   nw_s8;
typedef uint8_t  nw_u8;
typedef int16_t  nw_s16;
typedef uint16_t nw_u16;
typedef int32_t  nw_s32;
typedef uint32_t nw_u32;
typedef int64_t  nw_s64;
typedef uint64_t nw_u64;
#endif

#define NOWARE_HV_API_VERSION 1
#define NOWARE_HV_DEVICE_NAME L"\\Device\\NoWareHV"
#define NOWARE_HV_SYMLINK     L"\\DosDevices\\NoWareHV"
#define NOWARE_HV_USER_PATH   L"\\\\.\\NoWareHV"

#define FILE_DEVICE_NOWARE_HV 0x8050

#if defined(_WIN32) || defined(_KERNEL_MODE)
/* KVM-style IOCTLs */
#define IOCTL_NW_GET_API_VERSION       CTL_CODE(FILE_DEVICE_NOWARE_HV, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_NW_CHECK_CAPS            CTL_CODE(FILE_DEVICE_NOWARE_HV, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_NW_CREATE_VM             CTL_CODE(FILE_DEVICE_NOWARE_HV, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_NW_DESTROY_VM            CTL_CODE(FILE_DEVICE_NOWARE_HV, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_NW_SET_MEMORY_REGION     CTL_CODE(FILE_DEVICE_NOWARE_HV, 0x804, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_NW_CREATE_VCPU           CTL_CODE(FILE_DEVICE_NOWARE_HV, 0x805, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_NW_RUN_VCPU              CTL_CODE(FILE_DEVICE_NOWARE_HV, 0x806, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_NW_GET_REGS              CTL_CODE(FILE_DEVICE_NOWARE_HV, 0x807, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_NW_SET_REGS              CTL_CODE(FILE_DEVICE_NOWARE_HV, 0x808, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_NW_GET_SREGS             CTL_CODE(FILE_DEVICE_NOWARE_HV, 0x809, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_NW_SET_SREGS             CTL_CODE(FILE_DEVICE_NOWARE_HV, 0x80A, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_NW_INJECT_IRQ            CTL_CODE(FILE_DEVICE_NOWARE_HV, 0x80B, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_NW_SET_CPUID             CTL_CODE(FILE_DEVICE_NOWARE_HV, 0x80C, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_NW_GET_DIRTY_LOG         CTL_CODE(FILE_DEVICE_NOWARE_HV, 0x80D, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_NW_GET_MSRS              CTL_CODE(FILE_DEVICE_NOWARE_HV, 0x80E, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_NW_SET_MSRS              CTL_CODE(FILE_DEVICE_NOWARE_HV, 0x80F, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_NW_REGISTER_IOEVENT      CTL_CODE(FILE_DEVICE_NOWARE_HV, 0x810, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_NW_SIGNAL_MSI            CTL_CODE(FILE_DEVICE_NOWARE_HV, 0x811, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_NW_SET_VM_CONFIG         CTL_CODE(FILE_DEVICE_NOWARE_HV, 0x812, METHOD_BUFFERED, FILE_ANY_ACCESS)
#endif

/* Capability flags returned by IOCTL_NW_CHECK_CAPS */
#define NW_CAP_VTX                 (1ULL << 0)
#define NW_CAP_EPT                 (1ULL << 1)
#define NW_CAP_UNRESTRICTED_GUEST  (1ULL << 2)
#define NW_CAP_VPID                (1ULL << 3)
#define NW_CAP_AMD_SVM             (1ULL << 4)
#define NW_CAP_IN_KERNEL_LAPIC     (1ULL << 5)
#define NW_CAP_DIRTY_LOG           (1ULL << 6)
#define NW_CAP_NESTED_VTX          (1ULL << 7)
#define NW_CAP_AMD_NPT             (1ULL << 8)
#define NW_CAP_NESTED_SVM          (1ULL << 9)
#define NW_CAP_ARM64_EL2           (1ULL << 10)

/* VM configuration flags for IOCTL_NW_SET_VM_CONFIG */
#define NW_VM_FLAG_NESTED_VTX      (1U << 0)
#define NW_VM_FLAG_NESTED_SVM      (1U << 1)

/* Memory region flags */
#define NW_MEM_READONLY            (1U << 0)
#define NW_MEM_LOG_DIRTY_PAGES     (1U << 1)

/* VM-Exit reasons returned to user-mode VMM (KVM_EXIT_* equivalents) */
enum nw_exit_reason {
    NW_EXIT_UNKNOWN          = 0,
    NW_EXIT_IO               = 1,
    NW_EXIT_MMIO             = 2,
    NW_EXIT_HLT              = 3,
    NW_EXIT_SHUTDOWN         = 4,
    NW_EXIT_FAIL_ENTRY       = 5,
    NW_EXIT_INTERNAL_ERROR   = 6,
    NW_EXIT_CPUID            = 7,
    NW_EXIT_MSR_READ         = 8,
    NW_EXIT_MSR_WRITE        = 9,
    NW_EXIT_HYPERCALL        = 10,
    NW_EXIT_IRQ_WINDOW_OPEN  = 11,
    NW_EXIT_CANCELLED        = 12,
    NW_EXIT_DEBUG            = 13,
};

#pragma pack(push, 8)

struct nw_caps_info {
    nw_u32 api_version;
    nw_u32 max_vcpus;
    nw_u64 capabilities;
    nw_u32 max_memory_slots;
    nw_u32 reserved;
};

struct nw_create_vm_out {
    nw_u32 vm_id;
    nw_u32 reserved;
};

struct nw_vm_config {
    nw_u32 vm_id;
    nw_u32 flags;
    nw_u64 reserved;
};

struct nw_memory_region {
    nw_u32 vm_id;
    nw_u32 slot;
    nw_u32 flags;
    nw_u32 reserved;
    nw_u64 guest_phys_addr;
    nw_u64 memory_size;
    nw_u64 userspace_addr;
};

struct nw_create_vcpu_in {
    nw_u32 vm_id;
    nw_u32 vcpu_id;
};

struct nw_regs {
    nw_u32 vm_id;
    nw_u32 vcpu_id;
    nw_u64 rax, rbx, rcx, rdx;
    nw_u64 rsi, rdi, rsp, rbp;
    nw_u64 r8,  r9,  r10, r11;
    nw_u64 r12, r13, r14, r15;
    nw_u64 rip, rflags;
};

struct nw_segment {
    nw_u64 base;
    nw_u32 limit;
    nw_u16 selector;
    nw_u8  type;
    nw_u8  present;
    nw_u8  dpl;
    nw_u8  db;
    nw_u8  s;
    nw_u8  l;
    nw_u8  g;
    nw_u8  avl;
    nw_u8  unusable;
    nw_u8  padding;
};

struct nw_dtable {
    nw_u64 base;
    nw_u16 limit;
    nw_u16 padding[3];
};

struct nw_sregs {
    nw_u32 vm_id;
    nw_u32 vcpu_id;
    struct nw_segment cs, ds, es, fs, gs, ss;
    struct nw_segment tr, ldt;
    struct nw_dtable  gdt, idt;
    nw_u64 cr0, cr2, cr3, cr4, cr8;
    nw_u64 efer;
    nw_u64 apic_base;
    nw_u64 interrupt_bitmap[4];
};

struct nw_irq_inject {
    nw_u32 vm_id;
    nw_u32 vcpu_id;
    nw_u32 vector;
    nw_u32 type; /* 0 = external IRQ, 2 = NMI, 3 = hardware exception */
    nw_u32 has_error_code;
    nw_u32 error_code;
};

struct nw_run_vcpu {
    nw_u32 vm_id;
    nw_u32 vcpu_id;
    nw_u32 exit_reason;
    nw_u32 request_interrupt_window;
    nw_u8  ready_for_interrupt_injection;
    nw_u8  if_flag;
    nw_u16 pad0;
    nw_u32 hw_exit_reason;
    nw_u64 hw_exit_qualification;
    nw_u64 rip;
    nw_u32 instruction_length;
    nw_u8  instruction_bytes[16];
    nw_u32 pad1;

    union {
        struct {
            nw_u8  direction; /* 0 = IN, 1 = OUT */
            nw_u8  size;      /* 1, 2, 4 */
            nw_u16 port;
            nw_u32 count;
            nw_u64 data;      /* value for OUT or filled by VMM for IN */
            nw_u8  is_string;
            nw_u8  is_rep;
            nw_u8  pad[6];
        } io;

        struct {
            nw_u64 phys_addr;
            nw_u8  data[8];
            nw_u32 len;
            nw_u8  is_write;
            nw_u8  pad[3];
        } mmio;

        struct {
            nw_u32 index;
            nw_u32 pad;
            nw_u64 value;
        } msr;

        struct {
            nw_u32 function;
            nw_u32 index;
            nw_u32 eax, ebx, ecx, edx;
        } cpuid;

        struct {
            nw_u64 hardware_entry_failure_reason;
        } fail_entry;
    } u;
};

#pragma pack(pop)
