/* NoWare ring-0 VT-x assembly helpers, GNU assembler (Intel syntax).
 * Faithful translation of vmx_asm.asm (MASM, WDK route) for the
 * mingw-w64 cross-build. Microsoft x64 ABI: rcx, rdx, r8, r9;
 * callee-saved rbx, rbp, rdi, rsi, r12-r15.
 * The 32-bit build provides the segment/FX helpers and a refusing
 * NwAsmVmxRun stub: the guest GPR frame is 64-bit, so VM-entry is
 * runtime-gated off on 32-bit hosts (see NwVmxGlobalInit). */
    .intel_syntax noprefix
    .text

#if defined(__x86_64__)
    .equ VMCS_HOST_RSP, 0x6C14
    .equ VMCS_HOST_RIP, 0x6C16

/* ULONG64 NwAsmVmxRun(NW_GUEST_GPRS* gprs)
 * 0 = normal VM-exit, guest GPRs saved back
 * 1 = VMfailInvalid (CF=1), 2 = VMfailValid (ZF=1) */
    .globl NwAsmVmxRun
NwAsmVmxRun:
    pushfq
    push rbx
    push rbp
    push rdi
    push rsi
    push r12
    push r13
    push r14
    push r15
    push rcx                /* [rsp] = NW_GUEST_GPRS* */

    mov rax, VMCS_HOST_RSP
    vmwrite rax, rsp
    lea rdx, [rip + NwVmxExitTrampoline]
    mov rax, VMCS_HOST_RIP
    vmwrite rax, rdx

    mov rax, qword ptr [rcx + 0x78]   /* gprs->launched */
    test rax, rax
    jnz DoVmResume

    mov rax, qword ptr [rcx + 0x00]
    mov rbx, qword ptr [rcx + 0x08]
    mov rdx, qword ptr [rcx + 0x18]
    mov rsi, qword ptr [rcx + 0x20]
    mov rdi, qword ptr [rcx + 0x28]
    mov rbp, qword ptr [rcx + 0x30]
    mov r8,  qword ptr [rcx + 0x38]
    mov r9,  qword ptr [rcx + 0x40]
    mov r10, qword ptr [rcx + 0x48]
    mov r11, qword ptr [rcx + 0x50]
    mov r12, qword ptr [rcx + 0x58]
    mov r13, qword ptr [rcx + 0x60]
    mov r14, qword ptr [rcx + 0x68]
    mov r15, qword ptr [rcx + 0x70]
    mov rcx, qword ptr [rcx + 0x10]

    vmlaunch
    jmp VmxEntryFailed

DoVmResume:
    mov rax, qword ptr [rcx + 0x00]
    mov rbx, qword ptr [rcx + 0x08]
    mov rdx, qword ptr [rcx + 0x18]
    mov rsi, qword ptr [rcx + 0x20]
    mov rdi, qword ptr [rcx + 0x28]
    mov rbp, qword ptr [rcx + 0x30]
    mov r8,  qword ptr [rcx + 0x38]
    mov r9,  qword ptr [rcx + 0x40]
    mov r10, qword ptr [rcx + 0x48]
    mov r11, qword ptr [rcx + 0x50]
    mov r12, qword ptr [rcx + 0x58]
    mov r13, qword ptr [rcx + 0x60]
    mov r14, qword ptr [rcx + 0x68]
    mov r15, qword ptr [rcx + 0x70]
    mov rcx, qword ptr [rcx + 0x10]

    vmresume

VmxEntryFailed:
    mov rax, 1
    jc VmxRestoreHost
    mov rax, 2
    jmp VmxRestoreHost

NwVmxExitTrampoline:
    /* HOST_RSP restored by hardware: [rsp] = NW_GUEST_GPRS* */
    push rcx
    mov rcx, qword ptr [rsp + 8]
    mov qword ptr [rcx + 0x00], rax
    mov qword ptr [rcx + 0x08], rbx
    pop rax                         /* guest rcx */
    mov qword ptr [rcx + 0x10], rax
    mov qword ptr [rcx + 0x18], rdx
    mov qword ptr [rcx + 0x20], rsi
    mov qword ptr [rcx + 0x28], rdi
    mov qword ptr [rcx + 0x30], rbp
    mov qword ptr [rcx + 0x38], r8
    mov qword ptr [rcx + 0x40], r9
    mov qword ptr [rcx + 0x48], r10
    mov qword ptr [rcx + 0x50], r11
    mov qword ptr [rcx + 0x58], r12
    mov qword ptr [rcx + 0x60], r13
    mov qword ptr [rcx + 0x68], r14
    mov qword ptr [rcx + 0x70], r15
    mov qword ptr [rcx + 0x78], 1   /* launched */
    xor rax, rax

VmxRestoreHost:
    pop rcx
    pop r15
    pop r14
    pop r13
    pop r12
    pop rsi
    pop rdi
    pop rbp
    pop rbx
    popfq
    ret

    .globl NwAsmReadCs
NwAsmReadCs:  mov ax, cs
    ret
    .globl NwAsmReadDs
NwAsmReadDs:  mov ax, ds
    ret
    .globl NwAsmReadEs
NwAsmReadEs:  mov ax, es
    ret
    .globl NwAsmReadFs
NwAsmReadFs:  mov ax, fs
    ret
    .globl NwAsmReadGs
NwAsmReadGs:  mov ax, gs
    ret
    .globl NwAsmReadSs
NwAsmReadSs:  mov ax, ss
    ret
    .globl NwAsmReadTr
NwAsmReadTr:  str ax
    ret
    .globl NwAsmReadLdtr
NwAsmReadLdtr: sldt ax
    ret
    .globl NwAsmSgdt
NwAsmSgdt: sgdt fword ptr [rcx]
    ret
    .globl NwAsmSidt
NwAsmSidt: sidt fword ptr [rcx]
    ret
    .globl NwAsmLgdt
NwAsmLgdt: lgdt fword ptr [rcx]
    ret
    .globl NwAsmLidt
NwAsmLidt: lidt fword ptr [rcx]
    ret
    .globl NwAsmLoadAr
NwAsmLoadAr:
    xor eax, eax
    lar eax, ecx
    ret
/* ULONG32 NwAsmInvept(ULONG64 type, void* desc) */
    .globl NwAsmInvept
NwAsmInvept:
    invept rcx, xmmword ptr [rdx]
    setb al
    movzx eax, al
    ret
    .globl NwAsmFxSave
NwAsmFxSave: fxsave64 [rcx]
    ret
    .globl NwAsmFxRstor
NwAsmFxRstor: fxrstor64 [rcx]
    ret

/* ULONG64 NwAsmSvmRun(ULONG64 vmcb_pa [rcx], NW_GUEST_GPRS* gprs [rdx])
 * Executes AMD-V VMLOAD / VMRUN / VMSAVE while preserving all host callee-saved
 * registers. Guest RAX/RSP/RIP/RFLAGS are automatically loaded/saved by VMCB. */
    .globl NwAsmSvmRun
NwAsmSvmRun:
    pushfq
    push rbx
    push rbp
    push rdi
    push rsi
    push r12
    push r13
    push r14
    push r15
    push rcx                /* [rsp + 8] = vmcb_pa */
    push rdx                /* [rsp + 0] = NW_GUEST_GPRS* */

    mov rbx, qword ptr [rdx + 0x08]
    mov rcx, qword ptr [rdx + 0x10]
    mov rsi, qword ptr [rdx + 0x20]
    mov rdi, qword ptr [rdx + 0x28]
    mov rbp, qword ptr [rdx + 0x30]
    mov r8,  qword ptr [rdx + 0x38]
    mov r9,  qword ptr [rdx + 0x40]
    mov r10, qword ptr [rdx + 0x48]
    mov r11, qword ptr [rdx + 0x50]
    mov r12, qword ptr [rdx + 0x58]
    mov r13, qword ptr [rdx + 0x60]
    mov r14, qword ptr [rdx + 0x68]
    mov r15, qword ptr [rdx + 0x70]
    mov rax, qword ptr [rsp + 8]    /* rax = vmcb_pa */
    mov rdx, qword ptr [rdx + 0x18]

    vmload rax
    vmrun  rax
    vmsave rax

    /* Save guest GPRs back to NW_GUEST_GPRS* (rdx saved via push) */
    push rdx
    mov rdx, qword ptr [rsp + 8]    /* NW_GUEST_GPRS* */
    mov qword ptr [rdx + 0x08], rbx
    mov qword ptr [rdx + 0x10], rcx
    pop rax                         /* guest rdx */
    mov qword ptr [rdx + 0x18], rax
    mov qword ptr [rdx + 0x20], rsi
    mov qword ptr [rdx + 0x28], rdi
    mov qword ptr [rdx + 0x30], rbp
    mov qword ptr [rdx + 0x38], r8
    mov qword ptr [rdx + 0x40], r9
    mov qword ptr [rdx + 0x48], r10
    mov qword ptr [rdx + 0x50], r11
    mov qword ptr [rdx + 0x58], r12
    mov qword ptr [rdx + 0x60], r13
    mov qword ptr [rdx + 0x68], r14
    mov qword ptr [rdx + 0x70], r15
    mov qword ptr [rdx + 0x78], 1   /* launched */

    xor rax, rax
    pop rdx
    pop rcx
    pop r15
    pop r14
    pop r13
    pop r12
    pop rsi
    pop rdi
    pop rbp
    pop rbx
    popfq
    ret

#else
/* ---- 32-bit (x86) helpers: cdecl, args on stack ---- */
    .globl _NwAsmVmxRun
_NwAsmVmxRun:
    mov eax, 1              /* refuse: 64-bit guest frame, gated off */
    xor edx, edx
    ret
    .globl _NwAsmSvmRun
_NwAsmSvmRun:
    mov eax, 1              /* refuse: 64-bit guest frame, gated off */
    xor edx, edx
    ret
    ret
    .globl _NwAsmReadCs
_NwAsmReadCs:  mov ax, cs
    ret
    .globl _NwAsmReadDs
_NwAsmReadDs:  mov ax, ds
    ret
    .globl _NwAsmReadEs
_NwAsmReadEs:  mov ax, es
    ret
    .globl _NwAsmReadFs
_NwAsmReadFs:  mov ax, fs
    ret
    .globl _NwAsmReadGs
_NwAsmReadGs:  mov ax, gs
    ret
    .globl _NwAsmReadSs
_NwAsmReadSs:  mov ax, ss
    ret
    .globl _NwAsmReadTr
_NwAsmReadTr:  str ax
    ret
    .globl _NwAsmReadLdtr
_NwAsmReadLdtr: sldt ax
    ret
    .globl _NwAsmSgdt
_NwAsmSgdt:
    mov eax, dword ptr [esp + 4]
    sgdt fword ptr [eax]
    ret
    .globl _NwAsmSidt
_NwAsmSidt:
    mov eax, dword ptr [esp + 4]
    sidt fword ptr [eax]
    ret
    .globl _NwAsmLgdt
_NwAsmLgdt:
    mov eax, dword ptr [esp + 4]
    lgdt fword ptr [eax]
    ret
    .globl _NwAsmLidt
_NwAsmLidt:
    mov eax, dword ptr [esp + 4]
    lidt fword ptr [eax]
    ret
    .globl _NwAsmLoadAr
_NwAsmLoadAr:
    xor eax, eax
    mov ecx, dword ptr [esp + 4]
    lar eax, ecx
    ret
    .globl _NwAsmInvept
_NwAsmInvept:
    mov eax, 1              /* refuse on 32-bit host */
    ret
    .globl _NwAsmFxSave
_NwAsmFxSave:
    mov eax, dword ptr [esp + 4]
    fxsave [eax]
    ret
    .globl _NwAsmFxRstor
_NwAsmFxRstor:
    mov eax, dword ptr [esp + 4]
    fxrstor [eax]
    ret
#endif
