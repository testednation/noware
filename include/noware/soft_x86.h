#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace noware::softx86 {

// Pack 2: Bootable 16-bit Real-Mode + 32-bit x86 Software CPU + BIOS Interrupt Engine
// Supports INT 10h (VGA 80x25 text + teletype), INT 13h (disk/floppy/MBR sector read),
// INT 16h (keyboard), INT 1Ah (timer), and COM1 (0x3F8) serial console.
// Runs on ANY Windows x64/x86/XP machine with ZERO VT-x/WHPX hardware required!
class SoftX86Machine {
public:
    static constexpr uint32_t kMemSize = 1024 * 1024; // 1 MB real-mode address space
    static constexpr int kVgaCols = 80;
    static constexpr int kVgaRows = 25;

    SoftX86Machine();

    void Reset();
    bool LoadBootImageFile(const std::wstring& path, std::string* err = nullptr);
    void LoadBuiltInDemoBootSector();
    void PushKey(uint8_t ascii, uint8_t scancode = 0);

    // ---- Legacy BIOS boot path (v2.6.1) ----
    // Disk backend for INT 13h: 512-byte sectors by LBA. Reads come from
    // the live-test base+CoW overlay view; writes (AH=03h/43h) go ONLY
    // through the write callback (the overlay) — never the real disk.
    // No write callback = write-protected (CF=1, AH=03h).
    using SectorReadFn = std::function<bool(uint64_t lba, uint32_t count, uint8_t* dst)>;
    using SectorWriteFn = std::function<bool(uint64_t lba, uint32_t count, const uint8_t* src)>;
    void AttachDisk(SectorReadFn read_fn, SectorWriteFn write_fn,
                    uint64_t size_bytes, uint8_t boot_drive = 0x80);
    // Load a 512-byte boot sector at 0000:7C00, DL=boot drive, DS=ES=SS=0,
    // SP=7C00. Returns false if the 55 AA signature is missing.
    bool LoadBootSector(const uint8_t* sector512, uint8_t boot_drive = 0x80);
    // Load an El Torito boot image at segment:0000 (no-emulation/floppy).
    bool LoadBootImageAt(const uint8_t* image, size_t len, uint16_t segment,
                         uint8_t boot_drive);
    std::string GetVgaText() const; // all non-empty 80x25 rows, \n-joined
    bool RebootRequested() const { return reboot_requested_; } // INT 19h
    uint8_t UnsupportedOpcode() const { return unsupported_opcode_; }
    uint32_t UnsupportedOpcodeIp() const { return unsupported_ip_; }
    uint64_t DiskReads() const { return disk_reads_; }
    uint64_t DiskWrites() const { return disk_writes_; }

    // Execute up to max_steps instructions; returns false if HLT reached
    bool Step(uint32_t max_steps);

    const std::string& SerialOutput() const { return serial_out_; }
    std::string GetVgaTextLine(int row) const;
    uint64_t InstructionsExecuted() const { return instr_count_; }
    bool IsHalted() const { return halted_; }
    uint16_t RegAX() const { return ax_; }

    void SetSerialCallback(std::function<void(char)> cb) { serial_cb_ = std::move(cb); }

private:
    uint8_t  Read8(uint32_t addr) const;
    uint16_t Read16(uint32_t addr) const;
    void     Write8(uint32_t addr, uint8_t v);
    void     Write16(uint32_t addr, uint16_t v);
    uint32_t Phys(uint16_t seg, uint16_t off) const { return (((uint32_t)seg << 4) + off) & 0xFFFFF; }
    void     Push16(uint16_t v);
    uint16_t Pop16();
    void     UpdateFlags8(uint16_t res, uint8_t a, uint8_t b, bool sub);
    void     UpdateFlags16(uint32_t res, uint16_t a, uint16_t b, bool sub);
    void     HandleBiosInt(uint8_t int_no);
    void     VgaPutChar(char c);

    std::vector<uint8_t> ram_;
    std::vector<uint8_t> disk_img_;
    uint16_t ax_ = 0, bx_ = 0, cx_ = 0, dx_ = 0;
    uint16_t si_ = 0, di_ = 0, bp_ = 0, sp_ = 0x7C00;
    uint16_t cs_ = 0, ds_ = 0, es_ = 0, ss_ = 0;
    uint16_t ip_ = 0x7C00;
    uint16_t flags_ = 0x0202; // IF=1
    int cur_row_ = 0, cur_col_ = 0;
    bool halted_ = false;
    bool reboot_requested_ = false;
    uint8_t unsupported_opcode_ = 0;
    uint32_t unsupported_ip_ = 0;
    uint64_t instr_count_ = 0;
    SectorReadFn disk_read_fn_;
    SectorWriteFn disk_write_fn_;
    uint64_t disk_size_bytes_ = 0;
    uint8_t boot_drive_ = 0x80;
    uint64_t disk_reads_ = 0, disk_writes_ = 0;
    bool DiskReadSectors(uint64_t lba, uint32_t count, uint8_t* dst);
    bool DiskWriteSectors(uint64_t lba, uint32_t count, const uint8_t* src);
    std::string serial_out_;
    std::vector<uint16_t> key_fifo_;
    std::function<void(char)> serial_cb_;
};

} // namespace noware::softx86
