#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <chrono>
#endif
#include "noware/soft_x86.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace noware::softx86 {

SoftX86Machine::SoftX86Machine() : ram_(kMemSize, 0) {
    Reset();
}

void SoftX86Machine::Reset() {
    std::fill(ram_.begin(), ram_.end(), 0);
    // Clear VGA 80x25 text buffer at 0xB8000 with spaces (attr 0x07)
    for (int i = 0; i < kVgaCols * kVgaRows; ++i) {
        ram_[0xB8000 + i * 2] = ' ';
        ram_[0xB8000 + i * 2 + 1] = 0x07;
    }
    ax_ = bx_ = cx_ = dx_ = si_ = di_ = bp_ = 0;
    sp_ = 0x7C00;
    cs_ = ds_ = es_ = ss_ = 0;
    ip_ = 0x7C00;
    flags_ = 0x0202;
    cur_row_ = 0;
    cur_col_ = 0;
    halted_ = false;
    instr_count_ = 0;
    serial_out_.clear();
    key_fifo_.clear();
}

bool SoftX86Machine::LoadBootImageFile(const std::wstring& path, std::string* err) {
#ifdef _WIN32
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (err) *err = "Cannot open boot image file.";
        return false;
    }
    LARGE_INTEGER sz{};
    GetFileSizeEx(h, &sz);
    size_t maxRead = (size_t)std::min<uint64_t>((uint64_t)sz.QuadPart, 4ULL * 1024 * 1024); // up to 4 MB floppy/boot img
    disk_img_.assign(maxRead, 0);
    DWORD rd = 0;
    ReadFile(h, disk_img_.data(), (DWORD)maxRead, &rd, nullptr);
    CloseHandle(h);
#else
    std::string p;
    for (wchar_t c : path) p.push_back((char)(c & 0xFF));
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    if (!f) {
        if (err) *err = "Cannot open boot image file.";
        return false;
    }
    auto sz = f.tellg();
    f.seekg(0, std::ios::beg);
    size_t maxRead = (size_t)std::min<uint64_t>((uint64_t)(sz > 0 ? sz : 0), 4ULL * 1024 * 1024);
    disk_img_.assign(maxRead, 0);
    f.read((char*)disk_img_.data(), (std::streamsize)maxRead);
    size_t rd = (size_t)f.gcount();
#endif
    if (rd < 512) {
        if (err) *err = "Boot image is smaller than 512 bytes.";
        return false;
    }
    Reset();
    std::memcpy(ram_.data() + 0x7C00, disk_img_.data(), 512);
    dx_ = 0x0080; // BIOS boot drive (HDD0)
    return true;
}

void SoftX86Machine::LoadBuiltInDemoBootSector() {
    Reset();
    // Real 16-bit x86 boot sector at 0x7C00 that uses BOTH BIOS INT 10h (VGA) & COM1 (0x3F8)!
    static const uint8_t kDemoBoot[] = {
        0x31, 0xC0,             // xor ax, ax
        0x8E, 0xD8,             // mov ds, ax
        0xBE, 0x20, 0x7C,       // mov si, 0x7C20 (msg)
        0xBA, 0xF8, 0x03,       // mov dx, 0x3F8 (COM1)
        // loop: (0x7C0A)
        0xAC,                   // lodsb
        0x08, 0xC0,             // or al, al
        0x74, 0x09,             // jz done (+9 -> 0x7C18)
        0xEE,                   // out dx, al (COM1 serial)
        0xB4, 0x0E,             // mov ah, 0x0E (BIOS teletype)
        0xCD, 0x10,             // int 0x10 (VGA 80x25)
        0xEB, 0xF4,             // jmp loop (-12 -> 0x7C0A)
        0x90, 0x90,             // padding
        // done: (0x7C18)
        0xB8, 0x37, 0x13,       // mov ax, 0x1337
        0xF4,                   // hlt
        0x90, 0x90, 0x90, 0x90, // pad to 0x7C20
        'N','o','W','a','r','e',' ','v','1','.','1','.','0',' ','S','o','f','t','-','x','8','6',' ',
        'B','I','O','S',' ','(','I','N','T',' ','1','0','h','+','1','3','h','+','C','O','M','1',')',' ',
        'O','K','!','\r','\n',0
    };
    std::memcpy(ram_.data() + 0x7C00, kDemoBoot, sizeof(kDemoBoot));
    ram_[0x7C00 + 510] = 0x55;
    ram_[0x7C00 + 511] = 0xAA;
}

void SoftX86Machine::PushKey(uint8_t ascii, uint8_t scancode) {
    key_fifo_.push_back((uint16_t)(((uint16_t)scancode << 8) | ascii));
}

uint8_t SoftX86Machine::Read8(uint32_t addr) const {
    return (addr < kMemSize) ? ram_[addr] : 0;
}

uint16_t SoftX86Machine::Read16(uint32_t addr) const {
    return (uint16_t)Read8(addr) | ((uint16_t)Read8(addr + 1) << 8);
}

void SoftX86Machine::Write8(uint32_t addr, uint8_t v) {
    if (addr < kMemSize) ram_[addr] = v;
}

void SoftX86Machine::Write16(uint32_t addr, uint16_t v) {
    Write8(addr, (uint8_t)(v & 0xFF));
    Write8(addr + 1, (uint8_t)(v >> 8));
}

void SoftX86Machine::Push16(uint16_t v) {
    sp_ = (uint16_t)(sp_ - 2);
    Write16(Phys(ss_, sp_), v);
}

uint16_t SoftX86Machine::Pop16() {
    uint16_t v = Read16(Phys(ss_, sp_));
    sp_ = (uint16_t)(sp_ + 2);
    return v;
}

void SoftX86Machine::UpdateFlags8(uint16_t res, uint8_t /*a*/, uint8_t /*b*/, bool /*sub*/) {
    flags_ &= ~(0x0041 | 0x0080); // CF, ZF, SF
    if (res > 0xFF) flags_ |= 0x0001;
    if ((res & 0xFF) == 0) flags_ |= 0x0040;
    if (res & 0x80) flags_ |= 0x0080;
}

void SoftX86Machine::UpdateFlags16(uint32_t res, uint16_t /*a*/, uint16_t /*b*/, bool /*sub*/) {
    flags_ &= ~(0x0041 | 0x0080);
    if (res > 0xFFFF) flags_ |= 0x0001;
    if ((res & 0xFFFF) == 0) flags_ |= 0x0040;
    if (res & 0x8000) flags_ |= 0x0080;
}

void SoftX86Machine::VgaPutChar(char c) {
    if (c == '\r') { cur_col_ = 0; return; }
    if (c == '\n') { cur_col_ = 0; cur_row_++; }
    else {
        if (cur_row_ >= 0 && cur_row_ < kVgaRows && cur_col_ >= 0 && cur_col_ < kVgaCols) {
            uint32_t pos = 0xB8000 + (cur_row_ * kVgaCols + cur_col_) * 2;
            ram_[pos] = (uint8_t)c;
            ram_[pos + 1] = 0x0A; // bright green on black
        }
        cur_col_++;
        if (cur_col_ >= kVgaCols) { cur_col_ = 0; cur_row_++; }
    }
    if (cur_row_ >= kVgaRows) {
        // Scroll VGA text buffer up by 1 row
        std::memmove(ram_.data() + 0xB8000, ram_.data() + 0xB8000 + kVgaCols * 2,
                     (kVgaRows - 1) * kVgaCols * 2);
        for (int x = 0; x < kVgaCols; ++x) {
            ram_[0xB8000 + ((kVgaRows - 1) * kVgaCols + x) * 2] = ' ';
            ram_[0xB8000 + ((kVgaRows - 1) * kVgaCols + x) * 2 + 1] = 0x07;
        }
        cur_row_ = kVgaRows - 1;
    }
}

void SoftX86Machine::HandleBiosInt(uint8_t int_no) {
    uint8_t ah = (uint8_t)(ax_ >> 8);
    uint8_t al = (uint8_t)(ax_ & 0xFF);
    if (int_no == 0x10) {
        // BIOS Video Services
        if (ah == 0x0E) {
            VgaPutChar((char)al);
        } else if (ah == 0x00) {
            // Clear screen / set video mode
            for (int i = 0; i < kVgaCols * kVgaRows; ++i) {
                ram_[0xB8000 + i * 2] = ' ';
                ram_[0xB8000 + i * 2 + 1] = 0x07;
            }
            cur_row_ = cur_col_ = 0;
        } else if (ah == 0x02) {
            cur_row_ = (dx_ >> 8) & 0xFF;
            cur_col_ = dx_ & 0xFF;
        } else if (ah == 0x03) {
            dx_ = (uint16_t)(((cur_row_ & 0xFF) << 8) | (cur_col_ & 0xFF));
        }
    } else if (int_no == 0x13) {
        // BIOS Disk Services (CHS Read Sectors: AH=0x02, AL=count, CH=cyl, CL=sector(1-based), DH=head, ES:BX=buf)
        if (ah == 0x00) {
            flags_ &= ~0x0001; // CF=0 success
            ax_ &= 0x00FF;
        } else if (ah == 0x02) {
            uint32_t cyl = ((cx_ >> 8) & 0xFF) | (((cx_ & 0xC0) << 2));
            uint32_t sec = (cx_ & 0x3F);
            uint32_t head = (dx_ >> 8) & 0xFF;
            if (sec == 0) sec = 1;
            // Standard 1.44MB floppy CHS geometry (18 SPT, 2 heads)
            uint32_t lba = ((cyl * 2) + head) * 18 + (sec - 1);
            uint32_t count = al ? al : 1;
            uint32_t byteOff = lba * 512;
            uint32_t dst = Phys(es_, bx_);
            if (byteOff + count * 512 <= disk_img_.size() && dst + count * 512 <= kMemSize) {
                std::memcpy(ram_.data() + dst, disk_img_.data() + byteOff, count * 512);
                flags_ &= ~0x0001; // CF=0
                ax_ = (uint16_t)(count & 0xFF);
            } else {
                flags_ |= 0x0001; // CF=1 error
                ax_ = 0x0400;
            }
        } else if (ah == 0x41) {
            bx_ = 0xAA55;
            cx_ = 0x0001;
            flags_ &= ~0x0001;
        } else {
            flags_ &= ~0x0001;
            ax_ &= 0x00FF;
        }
    } else if (int_no == 0x16) {
        // BIOS Keyboard Services
        if (ah == 0x00 || ah == 0x10) {
            if (!key_fifo_.empty()) {
                ax_ = key_fifo_.front();
                key_fifo_.erase(key_fifo_.begin());
            } else {
                ax_ = 0x1C0D; // Enter key fallback so non-interactive boots don't hang forever
            }
        } else if (ah == 0x01 || ah == 0x11) {
            if (!key_fifo_.empty()) {
                ax_ = key_fifo_.front();
                flags_ &= ~0x0040; // ZF=0 key available
            } else {
                flags_ |= 0x0040; // ZF=1 empty
            }
        }
    } else if (int_no == 0x1A) {
        // BIOS System Timer
#ifdef _WIN32
        uint32_t ticks = (uint32_t)(GetTickCount() / 55);
#else
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        uint32_t ticks = (uint32_t)(ms / 55);
#endif
        cx_ = (uint16_t)(ticks >> 16);
        dx_ = (uint16_t)(ticks & 0xFFFF);
        ax_ = 0;
    } else if (int_no == 0x12) {
        ax_ = 640; // 640 KB conventional memory
    }
}

bool SoftX86Machine::Step(uint32_t max_steps) {
    uint16_t* regs16[8] = { &ax_, &cx_, &dx_, &bx_, &sp_, &bp_, &si_, &di_ };

    for (uint32_t s = 0; s < max_steps && !halted_; ++s) {
        uint8_t op = Read8(Phys(cs_, ip_++));
        ++instr_count_;

        switch (op) {
            case 0x90: // NOP
            case 0xFA: // CLI
            case 0xFB: // STI
            case 0xFC: // CLD
            case 0xFD: // STD
                break;

            case 0xF4: // HLT
                halted_ = true;
                return false;

            // MOV r8, imm8 (0xB0..0xB7)
            case 0xB0: ax_ = (ax_ & 0xFF00) | Read8(Phys(cs_, ip_++)); break;
            case 0xB1: cx_ = (cx_ & 0xFF00) | Read8(Phys(cs_, ip_++)); break;
            case 0xB2: dx_ = (dx_ & 0xFF00) | Read8(Phys(cs_, ip_++)); break;
            case 0xB3: bx_ = (bx_ & 0xFF00) | Read8(Phys(cs_, ip_++)); break;
            case 0xB4: ax_ = (ax_ & 0x00FF) | ((uint16_t)Read8(Phys(cs_, ip_++)) << 8); break;
            case 0xB5: cx_ = (cx_ & 0x00FF) | ((uint16_t)Read8(Phys(cs_, ip_++)) << 8); break;
            case 0xB6: dx_ = (dx_ & 0x00FF) | ((uint16_t)Read8(Phys(cs_, ip_++)) << 8); break;
            case 0xB7: bx_ = (bx_ & 0x00FF) | ((uint16_t)Read8(Phys(cs_, ip_++)) << 8); break;

            // MOV r16, imm16 (0xB8..0xBF)
            case 0xB8: case 0xB9: case 0xBA: case 0xBB:
            case 0xBC: case 0xBD: case 0xBE: case 0xBF: {
                *regs16[op - 0xB8] = Read16(Phys(cs_, ip_));
                ip_ = (uint16_t)(ip_ + 2);
                break;
            }

            // INC/DEC r16 (0x40..0x4F)
            case 0x40: case 0x41: case 0x42: case 0x43:
            case 0x44: case 0x45: case 0x46: case 0x47: {
                uint16_t& r = *regs16[op - 0x40];
                r = (uint16_t)(r + 1);
                UpdateFlags16(r, r, 1, false);
                break;
            }
            case 0x48: case 0x49: case 0x4A: case 0x4B:
            case 0x4C: case 0x4D: case 0x4E: case 0x4F: {
                uint16_t& r = *regs16[op - 0x48];
                r = (uint16_t)(r - 1);
                UpdateFlags16(r, r, 1, true);
                break;
            }

            // PUSH/POP r16 (0x50..0x5F)
            case 0x50: case 0x51: case 0x52: case 0x53:
            case 0x54: case 0x55: case 0x56: case 0x57:
                Push16(*regs16[op - 0x50]); break;
            case 0x58: case 0x59: case 0x5A: case 0x5B:
            case 0x5C: case 0x5D: case 0x5E: case 0x5F:
                *regs16[op - 0x58] = Pop16(); break;

            case 0x31: { // XOR r/m16, r16
                uint8_t modrm = Read8(Phys(cs_, ip_++));
                if ((modrm & 0xC0) == 0xC0) {
                    uint16_t& dst = *regs16[modrm & 7];
                    uint16_t src = *regs16[(modrm >> 3) & 7];
                    dst ^= src;
                    UpdateFlags16(dst, dst, src, false);
                }
                break;
            }
            case 0x08: { // OR r/m8, r8
                uint8_t modrm = Read8(Phys(cs_, ip_++));
                if (modrm == 0xC0) {
                    uint8_t al = (uint8_t)(ax_ & 0xFF);
                    UpdateFlags8(al, al, al, false);
                }
                break;
            }
            case 0x3C: { // CMP AL, imm8
                uint8_t imm = Read8(Phys(cs_, ip_++));
                uint8_t al = (uint8_t)(ax_ & 0xFF);
                UpdateFlags8((uint16_t)(al - imm), al, imm, true);
                break;
            }
            case 0x8E: { // MOV Sreg, r/m16
                uint8_t modrm = Read8(Phys(cs_, ip_++));
                uint16_t val = *regs16[modrm & 7];
                uint8_t sreg = (modrm >> 3) & 7;
                if (sreg == 0) es_ = val;
                else if (sreg == 2) ss_ = val;
                else if (sreg == 3) ds_ = val;
                break;
            }
            case 0xAC: { // LODSB
                uint8_t al = Read8(Phys(ds_, si_++));
                ax_ = (ax_ & 0xFF00) | al;
                break;
            }
            case 0xAA: { // STOSB
                Write8(Phys(es_, di_++), (uint8_t)(ax_ & 0xFF));
                break;
            }
            case 0xEE: { // OUT DX, AL
                if (dx_ == 0x03F8) {
                    char c = (char)(ax_ & 0xFF);
                    serial_out_.push_back(c);
                    if (serial_cb_) serial_cb_(c);
                }
                break;
            }
            case 0xEC: { // IN AL, DX
                if (dx_ == 0x03FD) ax_ = (ax_ & 0xFF00) | 0x60; // COM1 TX ready
                else ax_ &= 0xFF00;
                break;
            }
            case 0xCD: { // INT imm8
                uint8_t ino = Read8(Phys(cs_, ip_++));
                HandleBiosInt(ino);
                break;
            }
            case 0x74: { // JZ rel8
                int8_t rel = (int8_t)Read8(Phys(cs_, ip_++));
                if (flags_ & 0x0040) ip_ = (uint16_t)(ip_ + rel);
                break;
            }
            case 0x75: { // JNZ rel8
                int8_t rel = (int8_t)Read8(Phys(cs_, ip_++));
                if (!(flags_ & 0x0040)) ip_ = (uint16_t)(ip_ + rel);
                break;
            }
            case 0x72: { // JC rel8
                int8_t rel = (int8_t)Read8(Phys(cs_, ip_++));
                if (flags_ & 0x0001) ip_ = (uint16_t)(ip_ + rel);
                break;
            }
            case 0x73: { // JNC rel8
                int8_t rel = (int8_t)Read8(Phys(cs_, ip_++));
                if (!(flags_ & 0x0001)) ip_ = (uint16_t)(ip_ + rel);
                break;
            }
            case 0xEB: { // JMP rel8
                int8_t rel = (int8_t)Read8(Phys(cs_, ip_++));
                ip_ = (uint16_t)(ip_ + rel);
                break;
            }
            case 0xE9: { // JMP rel16
                int16_t rel = (int16_t)Read16(Phys(cs_, ip_));
                ip_ = (uint16_t)(ip_ + 2 + rel);
                break;
            }
            case 0xEA: { // JMP far ptr16:16
                uint16_t off = Read16(Phys(cs_, ip_));
                uint16_t seg = Read16(Phys(cs_, ip_ + 2));
                ip_ = off; cs_ = seg;
                break;
            }
            case 0xE8: { // CALL rel16
                int16_t rel = (int16_t)Read16(Phys(cs_, ip_));
                ip_ = (uint16_t)(ip_ + 2);
                Push16(ip_);
                ip_ = (uint16_t)(ip_ + rel);
                break;
            }
            case 0xC3: // RET
                ip_ = Pop16();
                break;
            case 0xE2: { // LOOP rel8
                int8_t rel = (int8_t)Read8(Phys(cs_, ip_++));
                cx_ = (uint16_t)(cx_ - 1);
                if (cx_ != 0) ip_ = (uint16_t)(ip_ + rel);
                break;
            }
            default:
                // Gracefully halt on unsupported extended protected-mode opcode
                halted_ = true;
                return false;
        }
    }
    return !halted_;
}

std::string SoftX86Machine::GetVgaTextLine(int row) const {
    if (row < 0 || row >= kVgaRows) return "";
    std::string line(kVgaCols, ' ');
    for (int x = 0; x < kVgaCols; ++x) {
        uint8_t ch = ram_[0xB8000 + (row * kVgaCols + x) * 2];
        line[x] = (ch >= 32 && ch < 127) ? (char)ch : ' ';
    }
    while (!line.empty() && line.back() == ' ') line.pop_back();
    return line;
}

} // namespace noware::softx86
