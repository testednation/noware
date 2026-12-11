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
    uint64_t instr_count_ = 0;
    std::string serial_out_;
    std::vector<uint16_t> key_fifo_;
    std::function<void(char)> serial_cb_;
};

} // namespace noware::softx86
