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
    reboot_requested_ = false;
    unsupported_opcode_ = 0;
    unsupported_ip_ = 0;
    instr_count_ = 0;
    disk_reads_ = 0;
    disk_writes_ = 0;
    serial_out_.clear();
    key_fifo_.clear();
    // Disk backend (callbacks/size/boot drive) survives Reset so INT 19h
    // reboot and LoadBootSector keep the same overlay-backed disk.
}

void SoftX86Machine::AttachDisk(SectorReadFn read_fn, SectorWriteFn write_fn,
                                uint64_t size_bytes, uint8_t boot_drive) {
    disk_read_fn_ = std::move(read_fn);
    disk_write_fn_ = std::move(write_fn);
    disk_size_bytes_ = size_bytes;
    boot_drive_ = boot_drive;
    disk_img_.clear();
}
bool SoftX86Machine::DiskReadSectors(uint64_t lba, uint32_t count, uint8_t* dst) {
    if (disk_read_fn_) {
        if (!disk_read_fn_(lba, count, dst)) return false;
        disk_reads_ += count;
        return true;
    }
    uint64_t off = lba * 512ULL, bytes = (uint64_t)count * 512ULL;
    if (off + bytes > disk_img_.size()) return false;
    std::memcpy(dst, disk_img_.data() + off, (size_t)bytes);
    disk_reads_ += count;
    return true;
}
bool SoftX86Machine::DiskWriteSectors(uint64_t lba, uint32_t count, const uint8_t* src) {
    if (disk_write_fn_) {
        if (!disk_write_fn_(lba, count, src)) return false;
        disk_writes_ += count;
        return true;
    }
    uint64_t off = lba * 512ULL, bytes = (uint64_t)count * 512ULL;
    if (!disk_img_.empty() && off + bytes <= disk_img_.size()) {
        std::memcpy(disk_img_.data() + off, src, (size_t)bytes);
        disk_writes_ += count;
        return true;
    }
    return false; // write-protected: no overlay callback attached
}
bool SoftX86Machine::LoadBootSector(const uint8_t* sector512, uint8_t boot_drive) {
    if (!sector512 || sector512[510] != 0x55 || sector512[511] != 0xAA)
        return false;
    Reset();
    boot_drive_ = boot_drive;
    std::memcpy(ram_.data() + 0x7C00, sector512, 512);
    cs_ = ds_ = es_ = ss_ = 0;
    ip_ = 0x7C00;
    sp_ = 0x7C00;
    dx_ = boot_drive; // DL = boot drive, as BIOS leaves it
    return true;
}
bool SoftX86Machine::LoadBootImageAt(const uint8_t* image, size_t len,
                                     uint16_t segment, uint8_t boot_drive) {
    if (!image || len == 0) return false;
    Reset();
    boot_drive_ = boot_drive;
    uint32_t base = (uint32_t)segment << 4;
    if (base + len > kMemSize) len = kMemSize - base;
    std::memcpy(ram_.data() + base, image, len);
    cs_ = segment; ds_ = es_ = ss_ = 0;
    ip_ = 0;
    sp_ = 0x7C00;
    dx_ = boot_drive;
    return true;
}
std::string SoftX86Machine::GetVgaText() const {
    std::string out;
    for (int r = 0; r < kVgaRows; ++r) {
        std::string line = GetVgaTextLine(r);
        if (line.empty()) continue;
        if (!out.empty()) out += "\n";
        out += line;
    }
    return out;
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
    std::streamoff szv = sz; size_t maxRead = (size_t)std::min<uint64_t>((uint64_t)(szv > 0 ? (uint64_t)szv : 0), 4ULL * 1024 * 1024);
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
            cx_ = 0x0607; // cursor shape
        } else if (ah == 0x0F) { // get video mode: AL=03 text, AH=80 cols
            ax_ = (uint16_t)((80 << 8) | 0x03);
            bx_ = (uint16_t)(bx_ & 0x00FF); // BH = page 0
        } else if (ah == 0x13) { // write string ES:BP, CX=len
            uint16_t len = cx_;
            for (uint16_t i = 0; i < len; ++i)
                VgaPutChar((char)Read8(Phys(es_, (uint16_t)(bp_ + i))));
        } else if (ah == 0x09 || ah == 0x0A) { // write char at cursor
            uint16_t n = cx_ ? cx_ : 1;
            for (uint16_t i = 0; i < n; ++i) VgaPutChar((char)al);
        }
    } else if (int_no == 0x13) {
        // BIOS Disk Services. CHS (AH=02h/03h) with HDD geometry
        // (255 heads/63 spt) for DL>=80h, floppy (2/18) below; EDD LBA
        // packet (AH=42h/43h, DS:SI); params AH=08h; extensions AH=41h.
        // Writes go through the overlay callback only (see AttachDisk).
        auto set_ok = [&](uint32_t count) {
            flags_ &= ~0x0001; // CF=0
            ax_ = (uint16_t)(count & 0xFF);
        };
        auto set_err = [&](uint8_t code) {
            flags_ |= 0x0001; // CF=1
            ax_ = (uint16_t)((code << 8) | (ax_ & 0xFF));
        };
        if (ah == 0x00) { // reset
            flags_ &= ~0x0001;
            ax_ &= 0x00FF;
        } else if (ah == 0x02 || ah == 0x03) {
            uint32_t cyl = ((cx_ >> 8) & 0xFF) | ((cx_ & 0xC0) << 2);
            uint32_t sec = cx_ & 0x3F;
            uint32_t head = (dx_ >> 8) & 0xFF;
            uint8_t drive = dx_ & 0xFF;
            uint32_t heads = drive >= 0x80 ? 255 : 2;
            uint32_t spt = drive >= 0x80 ? 63 : 18;
            if (sec == 0) { set_err(0x01); }
            else {
                uint64_t lba = ((uint64_t)cyl * heads + head) * spt + (sec - 1);
                uint32_t count = al ? al : 1;
                uint32_t dst = Phys(es_, bx_);
                if (dst + count * 512 > kMemSize) set_err(0x09);
                else if (ah == 0x02) {
                    if (DiskReadSectors(lba, count, ram_.data() + dst)) set_ok(count);
                    else set_err(0x04);
                } else {
                    if (DiskWriteSectors(lba, count, ram_.data() + dst)) set_ok(count);
                    else set_err(0x03); // write-protected / overlay refused
                }
            }
        } else if (ah == 0x42 || ah == 0x43) { // EDD LBA packet at DS:SI
            uint32_t pkt = Phys(ds_, si_);
            uint16_t count = Read16(pkt + 2);
            uint16_t buf_off = Read16(pkt + 4);
            uint16_t buf_seg = Read16(pkt + 6);
            uint64_t lba = 0;
            for (int i = 0; i < 8; ++i) lba |= (uint64_t)Read8(pkt + 8 + i) << (8 * i);
            uint32_t dst = Phys(buf_seg, buf_off);
            if (count == 0 || dst + (uint32_t)count * 512 > kMemSize) set_err(0x01);
            else if (ah == 0x42) {
                if (DiskReadSectors(lba, count, ram_.data() + dst)) set_ok(count);
                else set_err(0x04);
            } else {
                if (DiskWriteSectors(lba, count, ram_.data() + dst)) set_ok(count);
                else set_err(0x03);
            }
        } else if (ah == 0x08) { // drive parameters
            uint8_t drive = dx_ & 0xFF;
            uint64_t sectors = disk_size_bytes_ ? disk_size_bytes_ / 512
                              : disk_img_.size() / 512;
            uint32_t heads = drive >= 0x80 ? 255 : 2;
            uint32_t spt = drive >= 0x80 ? 63 : 18;
            uint64_t cyls = sectors ? sectors / ((uint64_t)heads * spt) : 0;
            if (cyls > 1023) cyls = 1023;
            if (cyls) cyls--; // max cylinder index
            cx_ = (uint16_t)(((cyls & 0xFF) << 8) | ((cyls >> 2) & 0xC0) | (spt & 0x3F));
            dx_ = (uint16_t)(((heads - 1) << 8) | 1); // DH=max head, DL=1 drive
            flags_ &= ~0x0001;
            ax_ &= 0x00FF;
        } else if (ah == 0x41) { // EDD extensions present
            if ((bx_ & 0xFFFF) == 0x55AA) {
                bx_ = 0xAA55;
                cx_ = 0x0001; // fixed-disk access subset
                flags_ &= ~0x0001;
            } else set_err(0x01);
        } else if (ah == 0x48) { // EDD drive parameters (DS:SI buffer)
            uint32_t buf = Phys(ds_, si_);
            uint64_t sectors = disk_size_bytes_ ? disk_size_bytes_ / 512
                              : disk_img_.size() / 512;
            Write16(buf + 0, 30); // buffer size
            for (int i = 0; i < 8; ++i)
                Write8(buf + 16 + i, (uint8_t)(sectors >> (8 * i)));
            Write16(buf + 24, 512); // bytes per sector
            flags_ &= ~0x0001;
            ax_ &= 0x00FF;
        } else {
            set_err(0x01); // unsupported function, honestly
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
    } else if (int_no == 0x19 || int_no == 0x18) {
        // Bootstrap loader / ROM BASIC: request reboot; the runner
        // reloads the boot sector (bounded, so boot loops terminate).
        reboot_requested_ = true;
        halted_ = true;
    } else if (int_no == 0x15) {
        // Misc system services: report unsupported via CF+AH=86h, except
        // AH=88h extended memory size.
        if (ah == 0x88) { ax_ = 0x3C00; flags_ &= ~0x0001; } // ~15 MB
        else { ax_ = (uint16_t)((0x86 << 8) | (ax_ & 0xFF)); flags_ |= 0x0001; }
    }
}

bool SoftX86Machine::Step(uint32_t max_steps) {
    uint16_t* regs16[8] = { &ax_, &cx_, &dx_, &bx_, &sp_, &bp_, &si_, &di_ };
    auto get_r8 = [&](int i) -> uint8_t {
        uint16_t v = *regs16[i & 3];
        return (i & 4) ? (uint8_t)(v >> 8) : (uint8_t)v;
    };
    auto set_r8 = [&](int i, uint8_t v) {
        uint16_t& r = *regs16[i & 3];
        r = (i & 4) ? (uint16_t)((r & 0x00FF) | (v << 8))
                    : (uint16_t)((r & 0xFF00) | v);
    };

    for (uint32_t s = 0; s < max_steps && !halted_; ++s) {
        uint32_t instr_ip = Phys(cs_, ip_);
        uint8_t op = Read8(Phys(cs_, ip_++));
        ++instr_count_;
        // Prefixes: segment override (honored), REP (string ops), LOCK
        // (ignored). 0x66/0x67 (32-bit operand/address) are unsupported
        // in this real-mode engine and halt honestly.
        int seg_override = -1; // 0=ES 1=CS 2=SS 3=DS
        bool rep = false;
        while (op == 0x26 || op == 0x2E || op == 0x36 || op == 0x3E ||
               op == 0xF0 || op == 0xF2 || op == 0xF3) {
            if (op == 0x26) seg_override = 0;
            else if (op == 0x2E) seg_override = 1;
            else if (op == 0x36) seg_override = 2;
            else if (op == 0x3E) seg_override = 3;
            else if (op == 0xF3) rep = true;
            op = Read8(Phys(cs_, ip_++));
        }
        if (op == 0x66 || op == 0x67 || op == 0x0F) {
            unsupported_opcode_ = op;
            unsupported_ip_ = instr_ip;
            halted_ = true;
            return false;
        }
        // ModRM decode (16-bit addressing). Sets reg field; ea = physical
        // address, or rm_reg >= 0 for register-direct.
        struct ModRm { int reg = 0; int rm_reg = -1; uint32_t ea = 0; };
        auto decode_modrm = [&]() -> ModRm {
            ModRm m;
            uint8_t modrm = Read8(Phys(cs_, ip_++));
            int mod = modrm >> 6;
            m.reg = (modrm >> 3) & 7;
            int rm = modrm & 7;
            if (mod == 3) { m.rm_reg = rm; return m; }
            uint16_t base = 0;
            bool use_ss = false;
            switch (rm) {
                case 0: base = (uint16_t)(bx_ + si_); break;
                case 1: base = (uint16_t)(bx_ + di_); break;
                case 2: base = (uint16_t)(bp_ + si_); use_ss = true; break;
                case 3: base = (uint16_t)(bp_ + di_); use_ss = true; break;
                case 4: base = si_; break;
                case 5: base = di_; break;
                case 6:
                    if (mod == 0) { base = Read16(Phys(cs_, ip_)); ip_ = (uint16_t)(ip_ + 2); }
                    else { base = bp_; use_ss = true; }
                    break;
                case 7: base = bx_; break;
            }
            if (mod == 1) {
                int8_t d = (int8_t)Read8(Phys(cs_, ip_++));
                base = (uint16_t)(base + d);
            } else if (mod == 2) {
                base = (uint16_t)(base + Read16(Phys(cs_, ip_)));
                ip_ = (uint16_t)(ip_ + 2);
            }
            uint16_t seg = use_ss ? ss_ : ds_;
            if (seg_override == 0) seg = es_;
            else if (seg_override == 1) seg = cs_;
            else if (seg_override == 2) seg = ss_;
            else if (seg_override == 3) seg = ds_;
            m.ea = Phys(seg, base);
            return m;
        };
        auto read_rm8 = [&](const ModRm& m) -> uint8_t {
            return m.rm_reg >= 0 ? get_r8(m.rm_reg) : Read8(m.ea);
        };
        auto write_rm8 = [&](const ModRm& m, uint8_t v) {
            if (m.rm_reg >= 0) set_r8(m.rm_reg, v); else Write8(m.ea, v);
        };
        auto read_rm16 = [&](const ModRm& m) -> uint16_t {
            return m.rm_reg >= 0 ? *regs16[m.rm_reg] : Read16(m.ea);
        };
        auto write_rm16 = [&](const ModRm& m, uint16_t v) {
            if (m.rm_reg >= 0) *regs16[m.rm_reg] = v; else Write16(m.ea, v);
        };
        auto alu8 = [&](int which, uint8_t a, uint8_t b) -> uint8_t {
            uint16_t r = a;
            bool sub = false;
            switch (which) {
                case 0: r = (uint16_t)(a + b); break;
                case 1: r = (uint16_t)(a | b); break;
                case 2: r = (uint16_t)(a + b + (flags_ & 1)); break;
                case 3: r = (uint16_t)(a - b - (flags_ & 1)); sub = true; break;
                case 4: r = (uint16_t)(a & b); break;
                case 5: r = (uint16_t)(a - b); sub = true; break;
                case 6: r = (uint16_t)(a ^ b); break;
                default: r = (uint16_t)(a - b); sub = true; break;
            }
            UpdateFlags8(r, a, b, sub);
            if (which == 1 || which == 4 || which == 6) flags_ &= ~0x0001;
            return (uint8_t)r;
        };
        auto alu16 = [&](int which, uint16_t a, uint16_t b) -> uint16_t {
            uint32_t r = a;
            bool sub = false;
            switch (which) {
                case 0: r = (uint32_t)a + b; break;
                case 1: r = (uint16_t)(a | b); break;
                case 2: r = (uint32_t)a + b + (flags_ & 1); break;
                case 3: r = (uint32_t)a - b - (flags_ & 1); sub = true; break;
                case 4: r = (uint16_t)(a & b); break;
                case 5: r = (uint32_t)a - b; sub = true; break;
                case 6: r = (uint16_t)(a ^ b); break;
                default: r = (uint32_t)a - b; sub = true; break;
            }
            UpdateFlags16(r, a, b, sub);
            if (which == 1 || which == 4 || which == 6) flags_ &= ~0x0001;
            return (uint16_t)r;
        };
        (void)rep;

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
            case 0x88: { auto m = decode_modrm(); write_rm8(m, get_r8(m.reg)); break; }
            case 0x89: { auto m = decode_modrm(); write_rm16(m, *regs16[m.reg]); break; }
            case 0x8A: { auto m = decode_modrm(); set_r8(m.reg, read_rm8(m)); break; }
            case 0x8B: { auto m = decode_modrm(); *regs16[m.reg] = read_rm16(m); break; }
            case 0x8C: { // MOV r/m16, Sreg
                auto m = decode_modrm();
                uint16_t v = m.reg == 0 ? es_ : m.reg == 1 ? cs_ :
                             m.reg == 2 ? ss_ : ds_;
                write_rm16(m, v);
                break;
            }
            case 0xC6: { auto m = decode_modrm(); uint8_t v = Read8(Phys(cs_, ip_++));
                         if (m.reg == 0) write_rm8(m, v); break; }
            case 0xC7: { auto m = decode_modrm(); uint16_t v = Read16(Phys(cs_, ip_));
                         ip_ = (uint16_t)(ip_ + 2);
                         if (m.reg == 0) write_rm16(m, v); break; }
            case 0x80: { auto m = decode_modrm(); uint8_t imm = Read8(Phys(cs_, ip_++));
                         uint8_t r = alu8(m.reg, read_rm8(m), imm);
                         if (m.reg != 7) write_rm8(m, r); break; }
            case 0x81: { auto m = decode_modrm(); uint16_t imm = Read16(Phys(cs_, ip_));
                         ip_ = (uint16_t)(ip_ + 2);
                         uint16_t r = alu16(m.reg, read_rm16(m), imm);
                         if (m.reg != 7) write_rm16(m, r); break; }
            case 0x83: { auto m = decode_modrm();
                         int16_t imm = (int8_t)Read8(Phys(cs_, ip_++));
                         uint16_t r = alu16(m.reg, read_rm16(m), (uint16_t)imm);
                         if (m.reg != 7) write_rm16(m, r); break; }
            case 0x84: { auto m = decode_modrm();
                         alu8(4, read_rm8(m), get_r8(m.reg)); break; }
            case 0x85: { auto m = decode_modrm();
                         alu16(4, read_rm16(m), *regs16[m.reg]); break; }
            case 0x86: { auto m = decode_modrm(); uint8_t a = read_rm8(m);
                         write_rm8(m, get_r8(m.reg)); set_r8(m.reg, a); break; }
            case 0x87: { auto m = decode_modrm(); uint16_t a = read_rm16(m);
                         write_rm16(m, *regs16[m.reg]); *regs16[m.reg] = a; break; }
            case 0xFE: { auto m = decode_modrm();
                         if (m.reg == 0) write_rm8(m, (uint8_t)(read_rm8(m) + 1));
                         else if (m.reg == 1) write_rm8(m, (uint8_t)(read_rm8(m) - 1));
                         break; }
            case 0xFF: { auto m = decode_modrm(); uint16_t v = read_rm16(m);
                         if (m.reg == 0) write_rm16(m, (uint16_t)(v + 1));
                         else if (m.reg == 1) write_rm16(m, (uint16_t)(v - 1));
                         else if (m.reg == 2) { Push16(ip_); ip_ = v; }
                         else if (m.reg == 4) ip_ = v;
                         else if (m.reg == 6) Push16(v);
                         break; }
            case 0xF6: { auto m = decode_modrm();
                         if (m.reg == 0) { uint8_t imm = Read8(Phys(cs_, ip_++));
                                           alu8(4, read_rm8(m), imm); }
                         else if (m.reg == 2) write_rm8(m, (uint8_t)~read_rm8(m));
                         else if (m.reg == 3) { uint8_t v = read_rm8(m);
                             write_rm8(m, alu8(5, 0, v)); }
                         break; }
            case 0xF7: { auto m = decode_modrm();
                         if (m.reg == 0) { uint16_t imm = Read16(Phys(cs_, ip_));
                             ip_ = (uint16_t)(ip_ + 2); alu16(4, read_rm16(m), imm); }
                         else if (m.reg == 2) write_rm16(m, (uint16_t)~read_rm16(m));
                         else if (m.reg == 3) write_rm16(m, alu16(5, 0, read_rm16(m)));
                         break; }
            case 0x68: { uint16_t imm = Read16(Phys(cs_, ip_)); ip_ = (uint16_t)(ip_ + 2);
                         Push16(imm); break; }
            case 0x6A: { int8_t simm = (int8_t)Read8(Phys(cs_, ip_++));
                         Push16((uint16_t)(int16_t)simm); break; }
            case 0xC0: case 0xC1:
            case 0xD0: case 0xD1: case 0xD2: case 0xD3: {
                auto m = decode_modrm();
                int count = 1;
                if (op == 0xC0 || op == 0xC1) count = Read8(Phys(cs_, ip_++)) & 0x1F;
                else if (op == 0xD2 || op == 0xD3) count = (cx_ & 0x1F);
                bool wide = (op & 1) != 0;
                for (int i = 0; i < count; ++i) {
                    if (wide) {
                        uint16_t v = read_rm16(m);
                        uint16_t r = v;
                        uint16_t cf = flags_ & 1;
                        if (m.reg == 4 || m.reg == 6) { flags_ = (flags_ & ~1) | (v >> 15); r = (uint16_t)(v << 1); }
                        else if (m.reg == 5) { flags_ = (flags_ & ~1) | (v & 1); r = (uint16_t)(v >> 1); }
                        else if (m.reg == 7) { flags_ = (flags_ & ~1) | (v & 1);
                            r = (uint16_t)((v >> 1) | (v & 0x8000)); }
                        else if (m.reg == 0) { flags_ = (flags_ & ~1) | (v >> 15);
                            r = (uint16_t)((v << 1) | (v >> 15)); }
                        else if (m.reg == 1) { flags_ = (flags_ & ~1) | (v & 1);
                            r = (uint16_t)((v >> 1) | ((v & 1) << 15)); }
                        else if (m.reg == 2) { flags_ = (flags_ & ~1) | (v >> 15);
                            r = (uint16_t)((v << 1) | cf); }
                        else if (m.reg == 3) { flags_ = (flags_ & ~1) | (v & 1);
                            r = (uint16_t)((v >> 1) | (cf << 15)); }
                        write_rm16(m, r);
                        if (m.reg >= 4) {
                            if (r == 0) flags_ |= 0x40; else flags_ &= ~0x40;
                            if (r & 0x8000) flags_ |= 0x80; else flags_ &= ~0x80;
                        }
                    } else {
                        uint8_t v = read_rm8(m);
                        uint8_t r = v;
                        uint8_t cf = flags_ & 1;
                        if (m.reg == 4 || m.reg == 6) { flags_ = (flags_ & ~1) | (v >> 7); r = (uint8_t)(v << 1); }
                        else if (m.reg == 5) { flags_ = (flags_ & ~1) | (v & 1); r = (uint8_t)(v >> 1); }
                        else if (m.reg == 7) { flags_ = (flags_ & ~1) | (v & 1);
                            r = (uint8_t)((v >> 1) | (v & 0x80)); }
                        else if (m.reg == 0) { flags_ = (flags_ & ~1) | (v >> 7);
                            r = (uint8_t)((v << 1) | (v >> 7)); }
                        else if (m.reg == 1) { flags_ = (flags_ & ~1) | (v & 1);
                            r = (uint8_t)((v >> 1) | ((v & 1) << 7)); }
                        else if (m.reg == 2) { flags_ = (flags_ & ~1) | (v >> 7);
                            r = (uint8_t)((v << 1) | cf); }
                        else if (m.reg == 3) { flags_ = (flags_ & ~1) | (v & 1);
                            r = (uint8_t)((v >> 1) | (cf << 7)); }
                        write_rm8(m, r);
                        if (m.reg >= 4) {
                            if (r == 0) flags_ |= 0x40; else flags_ &= ~0x40;
                            if (r & 0x80) flags_ |= 0x80; else flags_ &= ~0x80;
                        }
                    }
                }
                break;
            }
            case 0xA0: { uint16_t a = Read16(Phys(cs_, ip_)); ip_ = (uint16_t)(ip_ + 2);
                         set_r8(0, Read8(Phys(ds_, a))); break; }
            case 0xA1: { uint16_t a = Read16(Phys(cs_, ip_)); ip_ = (uint16_t)(ip_ + 2);
                         ax_ = Read16(Phys(ds_, a)); break; }
            case 0xA2: { uint16_t a = Read16(Phys(cs_, ip_)); ip_ = (uint16_t)(ip_ + 2);
                         Write8(Phys(ds_, a), get_r8(0)); break; }
            case 0xA3: { uint16_t a = Read16(Phys(cs_, ip_)); ip_ = (uint16_t)(ip_ + 2);
                         Write16(Phys(ds_, a), ax_); break; }
            case 0xA4: case 0xA5: { // MOVSB/MOVSW (REP honored)
                int step = (flags_ & 0x0400) ? -1 : 1;
                uint32_t n = rep ? cx_ : 1;
                for (uint32_t i = 0; i < n; ++i) {
                    if (op == 0xA4) {
                        Write8(Phys(es_, di_), Read8(Phys(ds_, si_)));
                        si_ = (uint16_t)(si_ + step); di_ = (uint16_t)(di_ + step);
                    } else {
                        Write16(Phys(es_, di_), Read16(Phys(ds_, si_)));
                        si_ = (uint16_t)(si_ + 2 * step); di_ = (uint16_t)(di_ + 2 * step);
                    }
                }
                if (rep) cx_ = 0;
                break;
            }
            case 0xAB: { // STOSW
                int step = (flags_ & 0x0400) ? -2 : 2;
                uint32_t n = rep ? cx_ : 1;
                for (uint32_t i = 0; i < n; ++i) {
                    Write16(Phys(es_, di_), ax_);
                    di_ = (uint16_t)(di_ + step);
                }
                if (rep) cx_ = 0;
                break;
            }
            case 0xAD: ax_ = Read16(Phys(ds_, si_));
                       si_ = (uint16_t)(si_ + ((flags_ & 0x0400) ? -2 : 2)); break;
            case 0x06: Push16(es_); break;
            case 0x07: es_ = Pop16(); break;
            case 0x0E: Push16(cs_); break;
            case 0x16: Push16(ss_); break;
            case 0x17: ss_ = Pop16(); break;
            case 0x1E: Push16(ds_); break;
            case 0x1F: ds_ = Pop16(); break;
            case 0x9C: Push16(flags_); break;
            case 0x9D: flags_ = Pop16(); break;
            case 0x9E: flags_ = (uint16_t)((flags_ & 0xFF00) | (ax_ >> 8)); break;
            case 0x9F: ax_ = (uint16_t)((ax_ & 0x00FF) | ((flags_ & 0xFF) << 8)); break;
            case 0x98: ax_ = (ax_ & 0x80) ? (uint16_t)(ax_ | 0xFF00)
                                          : (uint16_t)(ax_ & 0x00FF); break;
            case 0x99: dx_ = (ax_ & 0x8000) ? 0xFFFF : 0; break;
            case 0xF5: flags_ ^= 0x0001; break; // CMC
            case 0xF8: flags_ &= ~0x0001; break; // CLC
            case 0xF9: flags_ |= 0x0001; break;  // STC
            case 0x91: case 0x92: case 0x93: case 0x94:
            case 0x95: case 0x96: case 0x97: {
                uint16_t& r = *regs16[op - 0x90];
                uint16_t t = ax_; ax_ = r; r = t;
                break;
            }
            case 0xC2: { uint16_t imm = Read16(Phys(cs_, ip_));
                         ip_ = Pop16(); sp_ = (uint16_t)(sp_ + imm); break; }
            case 0xCB: ip_ = Pop16(); cs_ = Pop16(); break; // RETF
            case 0xCA: { uint16_t imm = Read16(Phys(cs_, ip_));
                         ip_ = Pop16(); cs_ = Pop16();
                         sp_ = (uint16_t)(sp_ + imm); break; }
            case 0xE0: case 0xE1: case 0xE3: { // LOOPNE/LOOPE/JCXZ
                int8_t rel = (int8_t)Read8(Phys(cs_, ip_++));
                bool take = false;
                if (op == 0xE3) take = cx_ == 0;
                else {
                    cx_ = (uint16_t)(cx_ - 1);
                    take = cx_ != 0 && ((op == 0xE1) == ((flags_ & 0x40) != 0));
                }
                if (take) ip_ = (uint16_t)(ip_ + rel);
                break;
            }
            case 0xE4: { uint8_t port = Read8(Phys(cs_, ip_++));
                         set_r8(0, port == 0x60 ? 0x1C : 0); break; }
            case 0xE6: { uint8_t port = Read8(Phys(cs_, ip_++));
                         if (port == 0xF8 || port == 0x03) {}
                         break; }
            case 0xEF: break; // OUT DX, AX (ignored)
            case 0xED: ax_ = 0; break; // IN AX, DX
            default: {
                // ALU r/m,reg forms 0x00-0x3D (add/or/adc/sbb/and/sub/xor/cmp)
                if (op <= 0x3D && (op & 7) <= 5 && ((op >> 3) & 7) <= 7) {
                    int which = (op >> 3) & 7;
                    int form = op & 7;
                    if (form <= 3) {
                        auto m = decode_modrm();
                        bool wide = form & 1;
                        bool to_reg = form & 2;
                        if (wide) {
                            uint16_t a = to_reg ? *regs16[m.reg] : read_rm16(m);
                            uint16_t b = to_reg ? read_rm16(m) : *regs16[m.reg];
                            uint16_t r = alu16(which, a, b);
                            if (which != 7) {
                                if (to_reg) *regs16[m.reg] = r; else write_rm16(m, r);
                            }
                        } else {
                            uint8_t a = to_reg ? get_r8(m.reg) : read_rm8(m);
                            uint8_t b = to_reg ? read_rm8(m) : get_r8(m.reg);
                            uint8_t r = alu8(which, a, b);
                            if (which != 7) {
                                if (to_reg) set_r8(m.reg, r); else write_rm8(m, r);
                            }
                        }
                        break;
                    }
                    if (form == 4) { // AL, imm8
                        uint8_t imm = Read8(Phys(cs_, ip_++));
                        uint8_t r = alu8(which, get_r8(0), imm);
                        if (which != 7) set_r8(0, r);
                        break;
                    }
                    // form == 5: AX, imm16
                    uint16_t imm = Read16(Phys(cs_, ip_));
                    ip_ = (uint16_t)(ip_ + 2);
                    uint16_t r = alu16(which, ax_, imm);
                    if (which != 7) ax_ = r;
                    break;
                }
                if (op >= 0x70 && op <= 0x7F) { // Jcc rel8
                    int8_t rel = (int8_t)Read8(Phys(cs_, ip_++));
                    bool cf = flags_ & 0x0001, zf = flags_ & 0x0040;
                    bool sf = flags_ & 0x0080;
                    bool take = false;
                    switch (op & 0xF) {
                        case 0x2: take = cf; break;
                        case 0x3: take = !cf; break;
                        case 0x4: take = zf; break;
                        case 0x5: take = !zf; break;
                        case 0x6: take = cf || zf; break;
                        case 0x7: take = !cf && !zf; break;
                        case 0x8: take = sf; break;
                        case 0x9: take = !sf; break;
                        case 0xC: take = sf; break;  // OF untracked: approx
                        case 0xD: take = !sf; break;
                        case 0xE: take = zf || sf; break;
                        case 0xF: take = !zf && !sf; break;
                        default: take = false; break; // JO/JNO/JP/JNP approx
                    }
                    if (take) ip_ = (uint16_t)(ip_ + rel);
                    break;
                }
                // Unsupported opcode: halt honestly and record it.
                unsupported_opcode_ = op;
                unsupported_ip_ = instr_ip;
                halted_ = true;
                return false;
            }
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
