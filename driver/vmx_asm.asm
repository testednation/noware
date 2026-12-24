; NoWare Ring-0 Intel VT-x MASM x64 Assembly Trampoline & Segment Helpers
; Calling convention: Microsoft x64 ABI (rcx, rdx, r8, r9; callee-saved: rbx, rbp, rdi, rsi, r12-r15)

.code

VMCS_HOST_RSP EQU 06C14h
VMCS_HOST_RIP EQU 06C16h

; ULONG64 NwAsmVmxRun(NW_GUEST_GPRS* gprs)
; Returns:
;   0 = Normal VM-Exit occurred and guest GPRs were saved back into gprs
;   1 = VMLAUNCH/VMRESUME failed with CF=1 (VMfailInvalid)
;   2 = VMLAUNCH/VMRESUME failed with ZF=1 (VMfailValid - check VM_INSTR_ERROR)
NwAsmVmxRun PROC
    ; Save all callee-saved host registers + flags + pointer to NW_GUEST_GPRS
    pushfq
    push rbx
    push rbp
    push rdi
    push rsi
    push r12
    push r13
    push r14
    push r15
    push rcx                ; [rsp] = NW_GUEST_GPRS* pointer on host stack

    ; Program VMCS HOST_RSP = current rsp, HOST_RIP = NwVmxExitTrampoline
    mov rax, VMCS_HOST_RSP
    vmwrite rax, rsp
    lea rdx, NwVmxExitTrampoline
    mov rax, VMCS_HOST_RIP
    vmwrite rax, rdx

    ; Check gprs->launched (offset 0x78) before clobbering registers
    mov rax, qword ptr [rcx + 78h]
    test rax, rax
    jnz DoVmResume

    ; Load all guest GPRs from NW_GUEST_GPRS (rcx loaded last!)
    mov rax, qword ptr [rcx + 00h]
    mov rbx, qword ptr [rcx + 08h]
    mov rdx, qword ptr [rcx + 18h]
    mov rsi, qword ptr [rcx + 20h]
    mov rdi, qword ptr [rcx + 28h]
    mov rbp, qword ptr [rcx + 30h]
    mov r8,  qword ptr [rcx + 38h]
    mov r9,  qword ptr [rcx + 40h]
    mov r10, qword ptr [rcx + 48h]
    mov r11, qword ptr [rcx + 50h]
    mov r12, qword ptr [rcx + 58h]
    mov r13, qword ptr [rcx + 60h]
    mov r14, qword ptr [rcx + 68h]
    mov r15, qword ptr [rcx + 70h]
    mov rcx, qword ptr [rcx + 10h]

    vmlaunch
    jmp VmxEntryFailed

DoVmResume:
    mov rax, qword ptr [rcx + 00h]
    mov rbx, qword ptr [rcx + 08h]
    mov rdx, qword ptr [rcx + 18h]
    mov rsi, qword ptr [rcx + 20h]
    mov rdi, qword ptr [rcx + 28h]
    mov rbp, qword ptr [rcx + 30h]
    mov r8,  qword ptr [rcx + 38h]
    mov r9,  qword ptr [rcx + 40h]
    mov r10, qword ptr [rcx + 48h]
    mov r11, qword ptr [rcx + 50h]
    mov r12, qword ptr [rcx + 58h]
    mov r13, qword ptr [rcx + 60h]
    mov r14, qword ptr [rcx + 68h]
    mov r15, qword ptr [rcx + 70h]
    mov rcx, qword ptr [rcx + 10h]

    vmresume

VmxEntryFailed:
    ; VMLAUNCH/VMRESUME fell through -> error!
    mov rax, 1
    jc VmxRestoreHost
    mov rax, 2
    jmp VmxRestoreHost

NwVmxExitTrampoline:
    ; On VM-Exit, hardware restores HOST_RSP -> [rsp] is NW_GUEST_GPRS*
    ; Temporarily save guest rcx on stack so we can use rcx as base pointer
    push rcx
    mov rcx, qword ptr [rsp + 8]    ; NW_GUEST_GPRS*

    mov qword ptr [rcx + 00h], rax
    mov qword ptr [rcx + 08h], rbx
    pop rax                         ; guest rcx
    mov qword ptr [rcx + 10h], rax
    mov qword ptr [rcx + 18h], rdx
    mov qword ptr [rcx + 20h], rsi
    mov qword ptr [rcx + 28h], rdi
    mov qword ptr [rcx + 30h], rbp
    mov qword ptr [rcx + 38h], r8
    mov qword ptr [rcx + 40h], r9
    mov qword ptr [rcx + 48h], r10
    mov qword ptr [rcx + 50h], r11
    mov qword ptr [rcx + 58h], r12
    mov qword ptr [rcx + 60h], r13
    mov qword ptr [rcx + 68h], r14
    mov qword ptr [rcx + 70h], r15
    mov qword ptr [rcx + 78h], 1    ; Mark VMCS as launched!

    xor rax, rax                    ; Return 0 (normal VM-Exit)

VmxRestoreHost:
    pop rcx                         ; discard saved NW_GUEST_GPRS*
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
NwAsmVmxRun ENDP

NwAsmReadCs PROC
    mov ax, cs
    ret
NwAsmReadCs ENDP

NwAsmReadDs PROC
    mov ax, ds
    ret
NwAsmReadDs ENDP

NwAsmReadEs PROC
    mov ax, es
    ret
NwAsmReadEs ENDP

NwAsmReadFs PROC
    mov ax, fs
    ret
NwAsmReadFs ENDP

NwAsmReadGs PROC
    mov ax, gs
    ret
NwAsmReadGs ENDP

NwAsmReadSs PROC
    mov ax, ss
    ret
NwAsmReadSs ENDP

NwAsmReadTr PROC
    str ax
    ret
NwAsmReadTr ENDP

NwAsmReadLdtr PROC
    sldt ax
    ret
NwAsmReadLdtr ENDP

NwAsmSgdt PROC
    sgdt fword ptr [rcx]
    ret
NwAsmSgdt ENDP

NwAsmSidt PROC
    sidt fword ptr [rcx]
    ret
NwAsmSidt ENDP

NwAsmLgdt PROC
    lgdt fword ptr [rcx]
    ret
NwAsmLgdt ENDP

NwAsmLidt PROC
    lidt fword ptr [rcx]
    ret
NwAsmLidt ENDP

NwAsmLoadAr PROC
    xor eax, eax
    lar eax, ecx
    ret
NwAsmLoadAr ENDP

; ULONG32 NwAsmInvept(ULONG64 type, void* desc)
NwAsmInvept PROC
    invept rcx, oword ptr [rdx]
    setb al
    movzx eax, al
    ret
NwAsmInvept ENDP

NwAsmFxSave PROC
    fxsave64 [rcx]
    ret
NwAsmFxSave ENDP

NwAsmFxRstor PROC
    fxrstor64 [rcx]
    ret
NwAsmFxRstor ENDP

; ULONG64 NwAsmSvmRun(ULONG64 vmcb_pa [rcx], NW_GUEST_GPRS* gprs [rdx])
NwAsmSvmRun PROC
    pushfq
    push rbx
    push rbp
    push rdi
    push rsi
    push r12
    push r13
    push r14
    push r15
    push rcx                ; [rsp + 8] = vmcb_pa
    push rdx                ; [rsp + 0] = NW_GUEST_GPRS*

    mov rbx, qword ptr [rdx + 08h]
    mov rcx, qword ptr [rdx + 10h]
    mov rsi, qword ptr [rdx + 20h]
    mov rdi, qword ptr [rdx + 28h]
    mov rbp, qword ptr [rdx + 30h]
    mov r8,  qword ptr [rdx + 38h]
    mov r9,  qword ptr [rdx + 40h]
    mov r10, qword ptr [rdx + 48h]
    mov r11, qword ptr [rdx + 50h]
    mov r12, qword ptr [rdx + 58h]
    mov r13, qword ptr [rdx + 60h]
    mov r14, qword ptr [rdx + 68h]
    mov r15, qword ptr [rdx + 70h]
    mov rax, qword ptr [rsp + 8]    ; rax = vmcb_pa
    mov rdx, qword ptr [rdx + 18h]

    ; VMLOAD / VMRUN / VMSAVE (raw opcodes for MASM compatibility)
    db 0Fh, 01h, 0DAh               ; vmload rax
    db 0Fh, 01h, 0D8h               ; vmrun  rax
    db 0Fh, 01h, 0DBh               ; vmsave rax

    push rdx
    mov rdx, qword ptr [rsp + 8]    ; NW_GUEST_GPRS*
    mov qword ptr [rdx + 08h], rbx
    mov qword ptr [rdx + 10h], rcx
    pop rax
    mov qword ptr [rdx + 18h], rax
    mov qword ptr [rdx + 20h], rsi
    mov qword ptr [rdx + 28h], rdi
    mov qword ptr [rdx + 30h], rbp
    mov qword ptr [rdx + 38h], r8
    mov qword ptr [rdx + 40h], r9
    mov qword ptr [rdx + 48h], r10
    mov qword ptr [rdx + 50h], r11
    mov qword ptr [rdx + 58h], r12
    mov qword ptr [rdx + 60h], r13
    mov qword ptr [rdx + 68h], r14
    mov qword ptr [rdx + 70h], r15
    mov qword ptr [rdx + 78h], 1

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
NwAsmSvmRun ENDP

END
