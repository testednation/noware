#include "noware/vmm.h"
#include <cstring>

namespace noware::vmm {

namespace {

uint64_t* RegPtr(nw_regs& r, int idx) {
    switch (idx & 15) {
        case 0:  return &r.rax; case 1:  return &r.rcx; case 2:  return &r.rdx; case 3:  return &r.rbx;
        case 4:  return &r.rsp; case 5:  return &r.rbp; case 6:  return &r.rsi; case 7:  return &r.rdi;
        case 8:  return &r.r8;  case 9:  return &r.r9;  case 10: return &r.r10; case 11: return &r.r11;
        case 12: return &r.r12; case 13: return &r.r13; case 14: return &r.r14; case 15: return &r.r15;
    }
    return &r.rax;
}

void WriteRegSized(nw_regs& r, int idx, uint32_t size, uint64_t val) {
    uint64_t* p = RegPtr(r, idx);
    if (size == 1)      *p = (*p & ~0xFFULL) | (val & 0xFFULL);
    else if (size == 2) *p = (*p & ~0xFFFFULL) | (val & 0xFFFFULL);
    else if (size == 4) *p = val & 0xFFFFFFFFULL; // 32-bit write zero-extends in x86-64
    else                *p = val;
}

uint64_t ReadRegSized(nw_regs& r, int idx, uint32_t size) {
    uint64_t v = *RegPtr(r, idx);
    if (size == 1) return v & 0xFFULL;
    if (size == 2) return v & 0xFFFFULL;
    if (size == 4) return v & 0xFFFFFFFFULL;
    return v;
}

constexpr size_t kMaxInsnBytes = 16;

size_t ModRmExtraBytes(const uint8_t* insn, size_t pos) {
    if (pos >= kMaxInsnBytes) return kMaxInsnBytes + 1;
    uint8_t modrm = insn[pos++];
    uint8_t mod = (modrm >> 6) & 3;
    uint8_t rm = modrm & 7;
    if (mod == 3) return pos;
    if (rm == 4) {
        if (pos >= kMaxInsnBytes) return kMaxInsnBytes + 1;
        uint8_t sib = insn[pos++];
        if (mod == 0 && (sib & 7) == 5) pos += 4;
    }
    if (mod == 0 && rm == 5) pos += 4;
    else if (mod == 1) pos += 1;
    else if (mod == 2) pos += 4;
    return pos;
}

} // namespace

bool EmulateMmioInstruction(accel::IVcpu& vcpu, const nw_run_vcpu& run, const AddressSpace& mmio) {
    nw_regs regs{};
    if (!vcpu.GetRegs(regs)) return false;

    const uint8_t* insn = run.instruction_bytes;
    size_t pos = 0;
    bool op_size_16 = false;
    uint8_t rex = 0;

    // Consume legacy & REX prefixes
    while (pos < 8) {
        uint8_t b = insn[pos];
        if (b == 0x66) { op_size_16 = true; pos++; }
        else if (b == 0x67 || b == 0xF0 || b == 0xF2 || b == 0xF3 || b == 0x2E || b == 0x3E || b == 0x26 || b == 0x64 || b == 0x65) {
            pos++;
        } else if ((b & 0xF0) == 0x40) {
            rex = b;
            pos++;
            break;
        } else {
            break;
        }
    }

    if (pos >= kMaxInsnBytes) return false;
    bool rex_w = (rex & 0x08) != 0;
    bool rex_r = (rex & 0x04) != 0;
    uint32_t default_sz = rex_w ? 8 : (op_size_16 ? 2 : 4);
    uint8_t op = insn[pos++];
    uint64_t gpa = run.u.mmio.phys_addr;

    // 0x88: MOV r/m8, r8 | 0x89: MOV r/m, r
    if (op == 0x88 || op == 0x89) {
        if (pos >= kMaxInsnBytes) return false;
        uint32_t sz = (op == 0x88) ? 1 : default_sz;
        int reg = ((insn[pos] >> 3) & 7) | (rex_r ? 8 : 0);
        size_t len = ModRmExtraBytes(insn, pos);
        if (len > kMaxInsnBytes) return false;
        uint64_t val = ReadRegSized(regs, reg, sz);
        mmio.Write(gpa, sz, val);
        regs.rip += len;
        return vcpu.SetRegs(regs);
    }

    // 0x8A: MOV r8, r/m8 | 0x8B: MOV r, r/m
    if (op == 0x8A || op == 0x8B) {
        if (pos >= kMaxInsnBytes) return false;
        uint32_t sz = (op == 0x8A) ? 1 : default_sz;
        int reg = ((insn[pos] >> 3) & 7) | (rex_r ? 8 : 0);
        size_t len = ModRmExtraBytes(insn, pos);
        if (len > kMaxInsnBytes) return false;
        uint64_t val = 0;
        mmio.Read(gpa, sz, val);
        WriteRegSized(regs, reg, sz, val);
        regs.rip += len;
        return vcpu.SetRegs(regs);
    }

    // 0xC6: MOV r/m8, imm8 | 0xC7: MOV r/m, imm16/32
    if (op == 0xC6 || op == 0xC7) {
        uint32_t sz = (op == 0xC6) ? 1 : (op_size_16 ? 2 : 4);
        size_t imm_pos = ModRmExtraBytes(insn, pos);
        if (imm_pos > kMaxInsnBytes || sz > kMaxInsnBytes - imm_pos) return false;
        uint64_t imm = 0;
        std::memcpy(&imm, insn + imm_pos, sz);
        mmio.Write(gpa, rex_w ? 8 : sz, imm);
        regs.rip += imm_pos + sz;
        return vcpu.SetRegs(regs);
    }

    // 0x0F 0xB6 / 0x0F 0xB7: MOVZX r, r/m8 / r/m16
    if (op == 0x0F && pos < kMaxInsnBytes && (insn[pos] == 0xB6 || insn[pos] == 0xB7)) {
        uint32_t src_sz = (insn[pos] == 0xB6) ? 1 : 2;
        pos++;
        if (pos >= kMaxInsnBytes) return false;
        int reg = ((insn[pos] >> 3) & 7) | (rex_r ? 8 : 0);
        size_t len = ModRmExtraBytes(insn, pos);
        if (len > kMaxInsnBytes) return false;
        uint64_t val = 0;
        mmio.Read(gpa, src_sz, val);
        WriteRegSized(regs, reg, default_sz, val);
        regs.rip += len;
        return vcpu.SetRegs(regs);
    }

    // 0xA0 / 0xA1: MOV AL/AX/EAX/RAX, moffs | 0xA2 / 0xA3: MOV moffs, AL/AX/EAX/RAX
    if (op == 0xA0 || op == 0xA1 || op == 0xA2 || op == 0xA3) {
        uint32_t sz = (op == 0xA0 || op == 0xA2) ? 1 : default_sz;
        if (op == 0xA0 || op == 0xA1) {
            uint64_t val = 0;
            mmio.Read(gpa, sz, val);
            WriteRegSized(regs, 0, sz, val);
        } else {
            mmio.Write(gpa, sz, ReadRegSized(regs, 0, sz));
        }
        regs.rip += (run.instruction_length ? run.instruction_length : (pos + 4));
        return vcpu.SetRegs(regs);
    }

    // 0x80 / 0x81 / 0x83: ALU r/m, imm (OR/AND/XOR/CMP on MMIO)
    if (op == 0x80 || op == 0x81 || op == 0x83) {
        if (pos >= kMaxInsnBytes) return false;
        uint32_t sz = (op == 0x80) ? 1 : default_sz;
        int alu_op = (insn[pos] >> 3) & 7;
        size_t imm_pos = ModRmExtraBytes(insn, pos);
        uint32_t imm_sz = (op == 0x80 || op == 0x83) ? 1 : (op_size_16 ? 2 : 4);
        if (imm_pos > kMaxInsnBytes || imm_sz > kMaxInsnBytes - imm_pos) return false;
        int64_t imm = 0;
        if (imm_sz == 1) imm = (int8_t)insn[imm_pos];
        else if (imm_sz == 2) { int16_t v; std::memcpy(&v, insn + imm_pos, 2); imm = v; }
        else { int32_t v; std::memcpy(&v, insn + imm_pos, 4); imm = v; }

        uint64_t val = 0;
        mmio.Read(gpa, sz, val);
        uint64_t res = val;
        bool write_back = true;
        switch (alu_op) {
            case 1: res = val | (uint64_t)imm; break;  // OR
            case 4: res = val & (uint64_t)imm; break;  // AND
            case 6: res = val ^ (uint64_t)imm; break;  // XOR
            case 7: res = val - (uint64_t)imm; write_back = false; break; // CMP
            default: write_back = false; break;
        }
        if (write_back) mmio.Write(gpa, sz, res);
        if ((res & ((sz == 1) ? 0xFFULL : (sz == 2 ? 0xFFFFULL : 0xFFFFFFFFULL))) == 0) regs.rflags |= 0x40;
        else regs.rflags &= ~0x40ULL;
        regs.rip += imm_pos + imm_sz;
        return vcpu.SetRegs(regs);
    }

    // 0xF6 / 0xF7: TEST r/m, imm
    if (op == 0xF6 || op == 0xF7) {
        if (pos >= kMaxInsnBytes) return false;
        uint32_t sz = (op == 0xF6) ? 1 : default_sz;
        int sub = (insn[pos] >> 3) & 7;
        size_t imm_pos = ModRmExtraBytes(insn, pos);
        uint32_t imm_sz = (sub == 0 || sub == 1) ? ((op == 0xF6) ? 1 : (op_size_16 ? 2 : 4)) : 0;
        if (imm_pos > kMaxInsnBytes || imm_sz > kMaxInsnBytes - imm_pos) return false;
        uint64_t imm = 0;
        if (imm_sz) std::memcpy(&imm, insn + imm_pos, imm_sz);
        uint64_t val = 0;
        mmio.Read(gpa, sz, val);
        if ((val & imm) == 0) regs.rflags |= 0x40;
        else regs.rflags &= ~0x40ULL;
        regs.rip += imm_pos + imm_sz;
        return vcpu.SetRegs(regs);
    }

    // Fallback: advance by VMCS-reported instruction length so guest doesn't spin infinitely
    if (run.instruction_length > 0) {
        if (run.u.mmio.is_write) mmio.Write(gpa, 4, regs.rax);
        else {
            uint64_t val = 0;
            mmio.Read(gpa, 4, val);
            regs.rax = val;
        }
        regs.rip += run.instruction_length;
        return vcpu.SetRegs(regs);
    }
    return false;
}

} // namespace noware::vmm
