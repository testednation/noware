#pragma once
/*
 * Kernel-mode portability shims for the NoWare ring-0 driver.
 *
 * The WDK/MSVC route (build_driver.cmd) provides VMX intrinsics and the
 * processor-group affinity APIs natively. The mingw-w64 cross-build
 * (build_driver_mingw.sh, llvm-mingw clang) does not declare the VMX
 * intrinsics, so they are provided here as inline-assembly wrappers with
 * the same semantics (return 0 on success, nonzero on VMfail, matching
 * MSVC). No WDK headers are copied; these are clean-room declarations
 * written from the Intel SDM instruction definitions.
 *
 * Also here: a zeroed non-paged pool allocator using
 * ExAllocatePoolWithTag (available since Windows XP) instead of
 * ExAllocatePool2 (Windows 10 2004+ only), so the x86 driver can load
 * on XP SP3, and processor-affinity helpers (group APIs on x64/Win7+,
 * legacy affinity-mask APIs on x86/XP).
 */

#if defined(_MSC_VER)
#define NW_KM_INLINE static __inline
#else
#define NW_KM_INLINE static __inline __attribute__((always_inline))
#endif

#ifndef STATUS_HV_OPERATION_FAILED
#define STATUS_HV_OPERATION_FAILED ((NTSTATUS)0xC0351001L)
#endif

/* Zero-initialized non-paged pool (ExAllocatePool2(POOL_FLAG_NON_PAGED)
 * semantics, XP-compatible). */
NW_KM_INLINE PVOID NwAllocZeroedNonPaged(SIZE_T size, ULONG tag) {
    PVOID p = ExAllocatePoolWithTag(NonPagedPool, size, tag);
    if (p) RtlZeroMemory(p, size);
    return p;
}

#if defined(__i386__) || defined(_M_IX86)
#define NW_DRIVER_API __stdcall
#else
#define NW_DRIVER_API
#endif

#if defined(_MSC_VER)
#define NwCli() _disable()
#define NwSti() _enable()
#define NwReadMsr(msr) __readmsr(msr)
#define NwWriteMsr(msr, val) __writemsr((msr), (val))
#endif
#if !defined(_MSC_VER)
#if !defined(__has_builtin)
#define __has_builtin(x) 0
#endif
#if !__has_builtin(__cpuidex)
NW_KM_INLINE void __cpuidex(int regs[4], int leaf, int subleaf) {
#if defined(__x86_64__)
    __asm__ volatile("cpuid" : "=a"(regs[0]), "=b"(regs[1]), "=c"(regs[2]), "=d"(regs[3])
                     : "a"(leaf), "c"(subleaf));
#else
    __asm__ volatile("push %%ebx; cpuid; mov %%ebx, %1; pop %%ebx"
                     : "=a"(regs[0]), "=r"(regs[1]), "=c"(regs[2]), "=d"(regs[3])
                     : "a"(leaf), "c"(subleaf));
#endif
}
#endif
/* ---- VMX intrinsics (clang/mingw) ---- */
#if defined(__x86_64__)
typedef ULONG64 NW_NATURAL;
#else
typedef ULONG32 NW_NATURAL;
#endif

NW_KM_INLINE unsigned char __vmx_on(ULONG64* phys) {
    unsigned char fail;
    __asm__ volatile("vmxon %1; setbe %0"
                     : "=r"(fail) : "m"(*phys) : "cc", "memory");
    return fail;
}
NW_KM_INLINE void __vmx_off(void) {
    __asm__ volatile("vmxoff" ::: "cc", "memory");
}
NW_KM_INLINE unsigned char __vmx_vmclear(ULONG64* phys) {
    unsigned char fail;
    __asm__ volatile("vmclear %1; setbe %0"
                     : "=r"(fail) : "m"(*phys) : "cc", "memory");
    return fail;
}
NW_KM_INLINE unsigned char __vmx_vmptrld(ULONG64* phys) {
    unsigned char fail;
    __asm__ volatile("vmptrld %1; setbe %0"
                     : "=r"(fail) : "m"(*phys) : "cc", "memory");
    return fail;
}
NW_KM_INLINE unsigned char __vmx_vmread(size_t field, size_t* value) {
    unsigned char fail;
    NW_NATURAL v;
    __asm__ volatile("vmread %2, %1; setbe %0"
                     : "=r"(fail), "=r"(v) : "r"((NW_NATURAL)field) : "cc");
    *value = (size_t)v;
    return fail;
}
NW_KM_INLINE unsigned char __vmx_vmwrite(size_t field, ULONG64 value) {
    unsigned char fail;
    __asm__ volatile("vmwrite %2, %1; setbe %0"
                     : "=r"(fail)
                     : "r"((NW_NATURAL)field), "r"((NW_NATURAL)value)
                     : "cc");
    return fail;
}
NW_KM_INLINE void NwCli(void) { __asm__ volatile("cli" ::: "memory"); }
NW_KM_INLINE void NwSti(void) { __asm__ volatile("sti" ::: "memory"); }
NW_KM_INLINE void __writecr2(ULONG64 value) {
    __asm__ volatile("mov %0, %%cr2" ::"r"((NW_NATURAL)value) : "memory");
}
NW_KM_INLINE ULONG64 NwReadMsr(ULONG32 msr) {
    ULONG32 lo = 0, hi = 0;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((ULONG64)hi << 32) | (ULONG64)lo;
}
NW_KM_INLINE void NwWriteMsr(ULONG32 msr, ULONG64 val) {
    ULONG32 lo = (ULONG32)(val & 0xFFFFFFFFu);
    ULONG32 hi = (ULONG32)(val >> 32);
    __asm__ volatile("wrmsr" : : "c"(msr), "a"(lo), "d"(hi) : "memory");
}
#endif /* !_MSC_VER */

/* ---- Processor affinity helpers ---- */
#if defined(__i386__) || defined(_M_IX86)
/* x86 / Windows XP: legacy affinity-mask APIs only (no processor groups).
 * The x86 driver is runtime-gated (see NwVmxGlobalInit): VMXON is never
 * executed on a 32-bit host because the guest GPR frame / VM-entry path
 * is 64-bit. These helpers exist so the full source compiles and links
 * against XP-available imports only. */
typedef KAFFINITY NW_AFF_PREV;
NW_KM_INLINE ULONG32 NwCpuCount(void) {
    KAFFINITY mask = KeQueryActiveProcessors();
    ULONG32 n = 0;
    while (mask) { n += (ULONG32)(mask & 1); mask >>= 1; }
    return n ? n : 1;
}
NW_KM_INLINE BOOLEAN NwPinToCpu(ULONG32 index, NW_AFF_PREV* prev) {
    if (index >= 32) return FALSE;
    *prev = KeQueryActiveProcessors();
    KeSetSystemAffinityThread((KAFFINITY)1 << index);
    return TRUE;
}
NW_KM_INLINE void NwUnpinCpu(NW_AFF_PREV* prev) {
    (void)prev;
    KeRevertToUserAffinityThread();
}
NW_KM_INLINE ULONG32 NwCurrentCpuIndex(void) {
    return (ULONG32)KeGetCurrentProcessorNumber();
}
#else
/* x64 / Windows 7+: processor-group APIs (all groups, >64 CPUs). */
typedef GROUP_AFFINITY NW_AFF_PREV;
NW_KM_INLINE ULONG32 NwCpuCount(void) {
    return KeQueryActiveProcessorCountEx(ALL_PROCESSOR_GROUPS);
}
NW_KM_INLINE BOOLEAN NwPinToCpu(ULONG32 index, NW_AFF_PREV* prev) {
    PROCESSOR_NUMBER pn;
    GROUP_AFFINITY aff;
    RtlZeroMemory(&aff, sizeof(aff));
    RtlZeroMemory(prev, sizeof(*prev));
    if (!NT_SUCCESS(KeGetProcessorNumberFromIndex(index, &pn))) return FALSE;
    aff.Group = pn.Group;
    aff.Mask = (KAFFINITY)1 << pn.Number;
    KeSetSystemGroupAffinityThread(&aff, prev);
    return TRUE;
}
NW_KM_INLINE void NwUnpinCpu(NW_AFF_PREV* prev) {
    KeRevertToUserGroupAffinityThread(prev);
}
NW_KM_INLINE ULONG32 NwCurrentCpuIndex(void) {
    PROCESSOR_NUMBER pn;
    KeGetCurrentProcessorNumberEx(&pn);
    return KeGetProcessorIndexFromNumber(&pn);
}
#endif
