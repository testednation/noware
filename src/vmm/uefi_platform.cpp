#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "noware/vmm.h"
#include <algorithm>
#include <cstring>
#include <vector>

namespace noware::vmm {

// =========================================================================
// 1. i440FX Host Bridge (0:0.0), PIIX3 ISA (0:1.0), PIIX4 PM (0:1.3)
// =========================================================================
class I440fxHostBridge final : public IPciDevice {
public:
    I440fxHostBridge() {
        InitStandardConfig(0x1AF4, 0x1100);
        cfg_[0x08] = 0x02; // rev
        cfg_[0x0E] = 0x00; // single function
        // PAM0..PAM6 (0x59..0x5F) = RW RAM/ROM decode
        cfg_[0x59] = 0x30;
        for (int i = 0x5A; i <= 0x5F; ++i) cfg_[i] = 0x33;
        cfg_[0x72] = 0x02; // SMRAM closed
    }
    const char* Name() const override { return "i440FX-HostBridge"; }
    uint16_t VendorId() const override { return 0x8086; }
    uint16_t DeviceId() const override { return 0x1237; }
    uint8_t  ClassCode() const override { return 0x06; }
    uint8_t  SubClass() const override { return 0x00; }
};

class Piix3IsaBridge final : public IPciDevice {
public:
    Piix3IsaBridge() {
        InitStandardConfig(0x1AF4, 0x1100);
        cfg_[0x0E] = 0x80; // multi-function (fn0=ISA, fn1=IDE, fn3=PM)
        // PIRQ routing defaults
        cfg_[0x60] = 11; cfg_[0x61] = 11; cfg_[0x62] = 10; cfg_[0x63] = 10;
    }
    const char* Name() const override { return "PIIX3-ISA"; }
    uint16_t VendorId() const override { return 0x8086; }
    uint16_t DeviceId() const override { return 0x7000; }
    uint8_t  ClassCode() const override { return 0x06; }
    uint8_t  SubClass() const override { return 0x01; }
};

class Piix4PmDevice final : public IPciDevice, public IIoDevice {
public:
    explicit Piix4PmDevice(std::function<void()> on_shutdown)
        : on_shutdown_(std::move(on_shutdown))
    {
        InitStandardConfig(0x1AF4, 0x1100);
        uint32_t pmbase = 0x0601u; // I/O base 0x0600
        std::memcpy(cfg_ + 0x40, &pmbase, 4);
        cfg_[0x80] = 0x01; // PMIOSE enable
        QueryPerformanceFrequency(&qpf_);
        QueryPerformanceCounter(&qpc0_);
    }
    const char* Name() const override { return "PIIX4-ACPI-PM"; }
    uint16_t VendorId() const override { return 0x8086; }
    uint16_t DeviceId() const override { return 0x7113; }
    uint8_t  ClassCode() const override { return 0x06; }
    uint8_t  SubClass() const override { return 0x80; }

    uint64_t Read(uint64_t offset, uint32_t) override {
        if (offset == 0x00) return pm1_sts_;
        if (offset == 0x02) return pm1_en_;
        if (offset == 0x04) return pm1_cnt_;
        if (offset == 0x08) {
            // 3.579545 MHz ACPI PM Timer (24-bit wrapping counter) — vital for OVMF MicroSecondDelay!
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            double sec = (double)(now.QuadPart - qpc0_.QuadPart) / (double)qpf_.QuadPart;
            uint64_t ticks = (uint64_t)(sec * 3579545.0);
            return ticks & 0x00FFFFFFULL;
        }
        return 0;
    }

    void Write(uint64_t offset, uint32_t, uint64_t value) override {
        if (offset == 0x00) pm1_sts_ &= ~(uint16_t)value;
        else if (offset == 0x02) pm1_en_ = (uint16_t)value;
        else if (offset == 0x04) {
            pm1_cnt_ = (uint16_t)value;
            // SLP_EN (bit 13) -> ACPI S5 poweroff
            if ((pm1_cnt_ & (1u << 13)) && on_shutdown_) on_shutdown_();
        }
    }

private:
    std::function<void()> on_shutdown_;
    LARGE_INTEGER qpf_{}, qpc0_{};
    uint16_t pm1_sts_ = 0, pm1_en_ = 0, pm1_cnt_ = 0;
};

// =========================================================================
// 2. QEMU Debug Console (Port 0x402) — Streams OVMF SEC/PEI/DXE Debug Logs!
// =========================================================================
class QemuDebugConsole final : public IIoDevice {
public:
    using Callback = std::function<void(char)>;
    explicit QemuDebugConsole(Callback cb) : cb_(std::move(cb)) {}
    const char* Name() const override { return "QEMU-DebugCon"; }
    uint64_t Read(uint64_t, uint32_t) override { return 0xE9; }
    void Write(uint64_t, uint32_t, uint64_t value) override {
        if (cb_) cb_((char)(value & 0xFF));
    }
private:
    Callback cb_;
};

// =========================================================================
// 3. QEMU fw_cfg Device (0x510 selector, 0x511 data, 0x514-0x51B DMA)
// =========================================================================
class FwCfgDevice final : public IIoDevice {
public:
    FwCfgDevice(GuestMemory& mem, uint64_t ram_size, uint16_t nb_cpus)
        : mem_(mem), ram_size_(ram_size), nb_cpus_(nb_cpus)
    {
        // Build e820 table (16-byte/20-byte entries) for etc/e820
        struct E820Entry { uint64_t addr; uint64_t len; uint32_t type; };
        std::vector<uint8_t> e820_blob;
        auto push_e820 = [&](uint64_t a, uint64_t l, uint32_t t) {
            E820Entry e{ a, l, t };
            const uint8_t* p = reinterpret_cast<const uint8_t*>(&e);
            e820_blob.insert(e820_blob.end(), p, p + sizeof(e));
        };
        push_e820(0, ram_size_, 1 /* E820_RAM */);
        AddFile("etc/e820", e820_blob);

        uint32_t boot_wait = 0;
        AddFile("etc/boot-fail-wait", std::vector<uint8_t>(reinterpret_cast<uint8_t*>(&boot_wait),
                                                           reinterpret_cast<uint8_t*>(&boot_wait) + 4));
    }

    const char* Name() const override { return "QEMU-fw_cfg"; }

    void AddFile(const std::string& name, std::vector<uint8_t> data) {
        uint16_t sel = (uint16_t)(0x0020 + files_.size());
        files_.push_back({ sel, name, std::move(data) });
    }

    uint64_t Read(uint64_t offset, uint32_t size) override {
        if (offset == 1) { // Data port 0x511
            uint64_t out = 0;
            for (uint32_t i = 0; i < size; ++i) {
                uint8_t b = ReadByte();
                out |= ((uint64_t)b << (i * 8));
            }
            return out;
        }
        if (offset == 4) return 0x554D4551u; // "QEMU" signature high/low on DMA read
        if (offset == 8) return 0x47464320u; // " CFG"
        return 0;
    }

    void Write(uint64_t offset, uint32_t size, uint64_t value) override {
        if (offset == 0) { // Selector 0x510
            selector_ = (uint16_t)value;
            data_offset_ = 0;
            PrepareItem();
            return;
        }
        if (offset == 4 && size == 4) { // DMA addr high (big-endian)
            dma_addr_ = ((uint64_t)_byteswap_ulong((unsigned long)value) << 32) | (dma_addr_ & 0xFFFFFFFFULL);
            return;
        }
        if (offset == 8 && size == 4) { // DMA addr low (big-endian) -> triggers DMA!
            dma_addr_ = (dma_addr_ & 0xFFFFFFFF00000000ULL) | (uint64_t)_byteswap_ulong((unsigned long)value);
            ExecuteDma();
            return;
        }
    }

private:
    struct FileItem {
        uint16_t selector;
        std::string name;
        std::vector<uint8_t> data;
    };

    void PrepareItem() {
        cur_buf_.clear();
        switch (selector_) {
            case 0x0000: // FW_CFG_SIGNATURE
                cur_buf_ = { 'Q', 'E', 'M', 'U' };
                break;
            case 0x0001: { // FW_CFG_ID: bit 0 = traditional, bit 1 = DMA
                uint32_t id = 0x03;
                cur_buf_.assign(reinterpret_cast<uint8_t*>(&id), reinterpret_cast<uint8_t*>(&id) + 4);
                break;
            }
            case 0x0003: { // FW_CFG_RAM_SIZE
                cur_buf_.assign(reinterpret_cast<uint8_t*>(&ram_size_), reinterpret_cast<uint8_t*>(&ram_size_) + 8);
                break;
            }
            case 0x0004: { // FW_CFG_NOGRAPHIC = 0 (we have GOP graphics!)
                uint16_t ng = 0;
                cur_buf_.assign(reinterpret_cast<uint8_t*>(&ng), reinterpret_cast<uint8_t*>(&ng) + 2);
                break;
            }
            case 0x0005: { // FW_CFG_NB_CPUS
                cur_buf_.assign(reinterpret_cast<uint8_t*>(&nb_cpus_), reinterpret_cast<uint8_t*>(&nb_cpus_) + 2);
                break;
            }
            case 0x000F: { // FW_CFG_MAX_CPUS
                cur_buf_.assign(reinterpret_cast<uint8_t*>(&nb_cpus_), reinterpret_cast<uint8_t*>(&nb_cpus_) + 2);
                break;
            }
            case 0x0019: { // FW_CFG_FILE_DIR (big-endian count + 64-byte entries)
                uint32_t cnt_be = _byteswap_ulong((unsigned long)files_.size());
                cur_buf_.insert(cur_buf_.end(), reinterpret_cast<uint8_t*>(&cnt_be), reinterpret_cast<uint8_t*>(&cnt_be) + 4);
                for (const auto& f : files_) {
                    uint8_t ent[64]{};
                    uint32_t sz_be = _byteswap_ulong((unsigned long)f.data.size());
                    uint16_t sel_be = _byteswap_ushort(f.selector);
                    std::memcpy(ent + 0, &sz_be, 4);
                    std::memcpy(ent + 4, &sel_be, 2);
                    std::strncpy(reinterpret_cast<char*>(ent + 8), f.name.c_str(), 55);
                    cur_buf_.insert(cur_buf_.end(), ent, ent + 64);
                }
                break;
            }
            default: {
                for (const auto& f : files_) {
                    if (f.selector == selector_) { cur_buf_ = f.data; break; }
                }
                break;
            }
        }
    }

    uint8_t ReadByte() {
        if (data_offset_ < cur_buf_.size()) return cur_buf_[data_offset_++];
        return 0;
    }

    void ExecuteDma() {
        #pragma pack(push, 1)
        struct FwCfgDmaAccess {
            uint32_t control_be;
            uint32_t length_be;
            uint64_t address_be;
        } dma{};
        #pragma pack(pop)
        if (!mem_.Read(dma_addr_, &dma, sizeof(dma))) return;

        uint32_t ctrl = _byteswap_ulong(dma.control_be);
        uint32_t len  = _byteswap_ulong(dma.length_be);
        uint64_t addr = _byteswap_uint64(dma.address_be);

        if (ctrl & (1u << 3)) { // SELECT
            selector_ = (uint16_t)((ctrl >> 16) & 0xFFFFu);
            data_offset_ = 0;
            PrepareItem();
        }
        if (ctrl & (1u << 1)) { // READ (device -> guest RAM)
            std::vector<uint8_t> tmp(len, 0);
            for (uint32_t i = 0; i < len; ++i) tmp[i] = ReadByte();
            mem_.Write(addr, tmp.data(), len);
        } else if (ctrl & (1u << 2)) { // SKIP
            data_offset_ += len;
        }
        uint32_t zero = 0;
        mem_.Write(dma_addr_, &zero, 4); // Clear control -> signals DMA complete!
    }

    GuestMemory& mem_;
    uint64_t ram_size_ = 0;
    uint16_t nb_cpus_ = 1;
    uint16_t selector_ = 0;
    size_t data_offset_ = 0;
    uint64_t dma_addr_ = 0;
    std::vector<uint8_t> cur_buf_;
    std::vector<FileItem> files_;
};

// =========================================================================
// 4. Bochs / QEMU Standard VGA PCI Device (0x1234:0x1111) for OVMF UEFI GOP!
// =========================================================================
class BochsVgaPciDevice final : public IPciDevice, public IIoDevice {
public:
    BochsVgaPciDevice(uint8_t* vram_host_ptr, uint32_t vram_size, gpu::FramebufferHub& fb)
        : vram_(vram_host_ptr), vram_size_(vram_size), fb_(fb)
    {
        InitStandardConfig(0x1AF4, 0x1100);
        ConfigureBar(0, vram_size_, false, false); // BAR0 = Linear Framebuffer (e.g., 0xE0000000)
        // Pre-program BAR0 to 0xE0000000
        uint32_t bar0 = 0xE0000000u;
        std::memcpy(cfg_ + 0x10, &bar0, 4);
        vbe_regs_[0] = 0xB0C5; // VBE_DISPI_ID5
        vbe_regs_[1] = 1024;   // XRES
        vbe_regs_[2] = 768;    // YRES
        vbe_regs_[3] = 32;     // BPP
    }

    const char* Name() const override { return "Bochs-UEFI-GOP-VGA"; }
    uint16_t VendorId() const override { return 0x1234; }
    uint16_t DeviceId() const override { return 0x1111; }
    uint8_t  ClassCode() const override { return 0x03; }
    uint8_t  SubClass() const override { return 0x00; }

    bool IsEnabled() const { return (vbe_regs_[4] & 1u) != 0; }
    uint32_t Width() const { return vbe_regs_[1] ? vbe_regs_[1] : 1024; }
    uint32_t Height() const { return vbe_regs_[2] ? vbe_regs_[2] : 768; }
    uint32_t Bpp() const { return vbe_regs_[3] ? vbe_regs_[3] : 32; }

    uint64_t Read(uint64_t offset, uint32_t) override {
        if (offset == 0) return vbe_index_;
        if (offset == 1 || offset == 2) {
            if (vbe_index_ == 0) return 0xB0C5;
            if (vbe_index_ == 0x0A) return vram_size_ / 65536u; // VBE_DISPI_INDEX_VIDEO_MEMORY_64K (16 MB -> 1080p!)
            if (vbe_index_ < 16) return vbe_regs_[vbe_index_];
            return 0;
        }
        return 0;
    }

    void Write(uint64_t offset, uint32_t, uint64_t value) override {
        if (offset == 0) { vbe_index_ = (uint16_t)value; return; }
        if (offset == 1 || offset == 2) {
            if (vbe_index_ < 16) {
                vbe_regs_[vbe_index_] = (uint16_t)value;
                if (vbe_index_ == 4 && (value & 1u)) { // VBE_DISPI_ENABLED
                    fb_.Resize(Width(), Height());
                }
            }
        }
    }

    // Copies the guest's UEFI GOP linear framebuffer into FramebufferHub for UI presentation
    void FlushToFramebuffer() {
        if (!vram_ || !IsEnabled()) return;
        uint32_t w = Width(), h = Height(), bpp = Bpp();
        if (w == 0 || h == 0 || w > 3840 || h > 2160) return;
        if (bpp == 32 && (uint64_t)w * h * 4 <= vram_size_) {
            fb_.UpdateFull(reinterpret_cast<const uint32_t*>(vram_), w, h);
        }
    }

private:
    uint8_t* vram_ = nullptr;
    uint32_t vram_size_ = 0;
    gpu::FramebufferHub& fb_;
    uint16_t vbe_index_ = 0;
    uint16_t vbe_regs_[16]{};
};

// =========================================================================
// 5. Local APIC MMIO (0xFEE00000) & IOAPIC MMIO (0xFEC00000)
// =========================================================================
class LocalApicMmio final : public IIoDevice {
public:
    const char* Name() const override { return "LocalAPIC"; }
    uint64_t Read(uint64_t offset, uint32_t) override {
        switch (offset & 0xFF0) {
            case 0x020: return 0;            // APIC ID = 0
            case 0x030: return 0x00050014u;  // Version (Integrated APIC, 6 LVT entries)
            case 0x080: return tpr_;         // TPR
            case 0x0F0: return svr_;         // Spurious Interrupt Vector
            case 0x300: return icr_lo_;      // ICR Low (delivery status idle)
            case 0x310: return icr_hi_;      // ICR High
            case 0x320: return lvt_timer_;
            case 0x380: return timer_init_;
            case 0x390: return timer_init_ ? (timer_init_ / 2) : 0; // Ticking current count
            case 0x3E0: return timer_div_;
            default: return 0;
        }
    }
    void Write(uint64_t offset, uint32_t, uint64_t value) override {
        uint32_t v = (uint32_t)value;
        switch (offset & 0xFF0) {
            case 0x080: tpr_ = v; break;
            case 0x0F0: svr_ = v; break;
            case 0x300: icr_lo_ = v & ~(1u << 12); break; // Clear delivery status immediately
            case 0x310: icr_hi_ = v; break;
            case 0x320: lvt_timer_ = v; break;
            case 0x380: timer_init_ = v; break;
            case 0x3E0: timer_div_ = v; break;
            default: break;
        }
    }
private:
    uint32_t tpr_ = 0, svr_ = 0x1FF, icr_lo_ = 0, icr_hi_ = 0;
    uint32_t lvt_timer_ = 0x10000, timer_init_ = 0, timer_div_ = 0;
};

class IoApicMmio final : public IIoDevice {
public:
    const char* Name() const override { return "IOAPIC"; }
    uint64_t Read(uint64_t offset, uint32_t) override {
        if (offset == 0x00) return reg_sel_;
        if (offset == 0x10) {
            if (reg_sel_ == 0x00) return 0;
            if (reg_sel_ == 0x01) return 0x00170011u; // 24 entries, version 0x11
            if (reg_sel_ >= 0x10 && reg_sel_ < 0x40) return redtbl_[reg_sel_ - 0x10];
        }
        return 0;
    }
    void Write(uint64_t offset, uint32_t, uint64_t value) override {
        if (offset == 0x00) reg_sel_ = (uint32_t)value;
        else if (offset == 0x10 && reg_sel_ >= 0x10 && reg_sel_ < 0x40) {
            redtbl_[reg_sel_ - 0x10] = (uint32_t)value;
        }
    }
private:
    uint32_t reg_sel_ = 0;
    uint32_t redtbl_[48]{};
};

// Factory helpers exported to vm_machine.cpp
std::shared_ptr<IPciDevice> CreateI440fxHostBridge() { return std::make_shared<I440fxHostBridge>(); }
std::shared_ptr<IPciDevice> CreatePiix3IsaBridge()   { return std::make_shared<Piix3IsaBridge>(); }
std::shared_ptr<IPciDevice> CreatePiix4PmDevice(std::function<void()> on_shutdown, IIoDevice** out_io) {
    auto p = std::make_shared<Piix4PmDevice>(std::move(on_shutdown));
    if (out_io) *out_io = p.get();
    return p;
}
std::unique_ptr<IIoDevice> CreateQemuDebugConsole(std::function<void(char)> cb) {
    return std::make_unique<QemuDebugConsole>(std::move(cb));
}
std::unique_ptr<IIoDevice> CreateFwCfgDevice(GuestMemory& mem, uint64_t ram_size, uint16_t nb_cpus) {
    return std::make_unique<FwCfgDevice>(mem, ram_size, nb_cpus);
}
std::unique_ptr<IIoDevice> CreateLocalApicMmio() { return std::make_unique<LocalApicMmio>(); }
std::unique_ptr<IIoDevice> CreateIoApicMmio()    { return std::make_unique<IoApicMmio>(); }
std::shared_ptr<IPciDevice> CreateBochsVgaDevice(uint8_t* vram, uint32_t vram_size, gpu::FramebufferHub& fb,
                                                 IIoDevice** out_io, std::function<void()>* out_flush) {
    auto d = std::make_shared<BochsVgaPciDevice>(vram, vram_size, fb);
    if (out_io) *out_io = d.get();
    if (out_flush) *out_flush = [d]() { d->FlushToFramebuffer(); };
    return d;
}

} // namespace noware::vmm
