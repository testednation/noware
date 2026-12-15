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
    uint8_t  IrqPin() const override { return 0; }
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
    uint8_t  IrqPin() const override { return 0; }
};

class Piix4PmDevice final : public IPciDevice, public IIoDevice {
public:
    Piix4PmDevice(std::function<void()> on_shutdown, IIrqSink* irq = nullptr)
        : on_shutdown_(std::move(on_shutdown)), irq_(irq)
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

    void PressPowerButton() {
        pm1_sts_ |= (1u << 8); // PWRBTN_STS
        if (irq_) irq_->SetIrqLine(9, true); // ACPI SCI IRQ 9
    }

    uint64_t Read(uint64_t offset, uint32_t size) override {
        if (offset == 0x00) {
            if (size == 4) return (uint32_t)pm1_sts_ | ((uint32_t)pm1_en_ << 16);
            return pm1_sts_;
        }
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

    void Write(uint64_t offset, uint32_t size, uint64_t value) override {
        if (offset == 0x00) {
            pm1_sts_ &= ~(uint16_t)(value & 0xFFFFu);
            if (size == 4) pm1_en_ = (uint16_t)((value >> 16) & 0xFFFFu);
        }
        else if (offset == 0x02) pm1_en_ = (uint16_t)value;
        else if (offset == 0x04) {
            pm1_cnt_ = (uint16_t)(value | 1u); // Keep SCI_EN (bit 0) active in hardware-ACPI mode
            // SLP_EN (bit 13) -> ACPI S5 poweroff
            if ((pm1_cnt_ & (1u << 13)) && on_shutdown_) on_shutdown_();
        }
    }

private:
    std::function<void()> on_shutdown_;
    IIrqSink* irq_ = nullptr;
    LARGE_INTEGER qpf_{}, qpc0_{};
    uint16_t pm1_sts_ = 0, pm1_en_ = 0, pm1_cnt_ = 1; // SCI_EN=1 on boot so Windows acpi.sys enters ACPI mode cleanly!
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

        // Build full ACPI 2.0 tables (DSDT, FACS, FADT, MADT, HPET, RSDT, XSDT, RSDP + QEMU table-loader)
        // Required by OVMF QemuFwCfgAcpiPlatform.efi and Windows Server 2025 / Win11 winload.efi!
        BuildAcpiFwCfgFiles();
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

    void BuildAcpiFwCfgFiles() {
        #pragma pack(push, 1)
        struct AcpiHdr {
            char sig[4];
            uint32_t len;
            uint8_t rev;
            uint8_t cksum;
            char oem_id[6];
            char oem_tbl[8];
            uint32_t oem_rev;
            char creator_id[4];
            uint32_t creator_rev;
        };
        struct AcpiGas {
            uint8_t space_id;
            uint8_t bit_width;
            uint8_t bit_offset;
            uint8_t access_size;
            uint64_t address;
        };
        struct BiosLinkerEntry {
            uint32_t command;
            union {
                struct { char file[56]; uint32_t align; uint8_t zone; } alloc;
                struct { char dest[56]; char src[56]; uint32_t offset; uint8_t size; } ptr;
                struct { char file[56]; uint32_t offset; uint32_t start; uint32_t length; } cksum;
                uint8_t pad[124];
            };
        };
        #pragma pack(pop)
        static_assert(sizeof(AcpiHdr) == 36);
        static_assert(sizeof(BiosLinkerEntry) == 128);

        std::vector<uint8_t> tables;
        std::vector<uint8_t> loader;

        auto align_up = [&](size_t a) {
            while (tables.size() % a != 0) tables.push_back(0);
        };
        auto init_hdr = [](AcpiHdr& h, const char sig[4], uint32_t len, uint8_t rev) {
            std::memset(&h, 0, sizeof(h));
            std::memcpy(h.sig, sig, 4);
            h.len = len;
            h.rev = rev;
            std::memcpy(h.oem_id, "NOWARE", 6);
            std::memcpy(h.oem_tbl, "NOWAREVM", 8);
            h.oem_rev = 1;
            std::memcpy(h.creator_id, "NWVM", 4);
            h.creator_rev = 1;
        };
        auto emit_cmd = [&](const BiosLinkerEntry& e) {
            const uint8_t* p = reinterpret_cast<const uint8_t*>(&e);
            loader.insert(loader.end(), p, p + sizeof(e));
        };
        auto cmd_alloc = [&](const char* file, uint32_t align, uint8_t zone) {
            BiosLinkerEntry e{};
            e.command = 1;
            std::strncpy(e.alloc.file, file, 55);
            e.alloc.align = align;
            e.alloc.zone = zone;
            emit_cmd(e);
        };
        auto cmd_ptr = [&](const char* dest, const char* src, uint32_t off, uint8_t sz) {
            BiosLinkerEntry e{};
            e.command = 2;
            std::strncpy(e.ptr.dest, dest, 55);
            std::strncpy(e.ptr.src, src, 55);
            e.ptr.offset = off;
            e.ptr.size = sz;
            emit_cmd(e);
        };
        auto cmd_cksum = [&](const char* file, uint32_t off, uint32_t start, uint32_t len) {
            BiosLinkerEntry e{};
            e.command = 3;
            std::strncpy(e.cksum.file, file, 55);
            e.cksum.offset = off;
            e.cksum.start = start;
            e.cksum.length = len;
            emit_cmd(e);
        };

        // Allocate blobs first
        cmd_alloc("etc/acpi/tables", 64, 1 /* HIGH */);
        cmd_alloc("etc/acpi/rsdp",   16, 2 /* FSEG */);

        // 1. DSDT (Valid ACPI 2.0 AML: Scope(\_SB_) { Device(PCI0) { _HID, _ADR, _UID, _BBN, _CRS(Bus+IO+MMIO) } } + \_S5_)
        align_up(16);
        uint32_t dsdt_off = (uint32_t)tables.size();
        auto encode_pkg = [](std::vector<uint8_t>& out, const std::vector<uint8_t>& body) {
            size_t len = body.size() + 1;
            if (len < 64) {
                out.push_back((uint8_t)len);
            } else {
                len = body.size() + 2;
                out.push_back((uint8_t)(0x40u | (len & 0x0Fu)));
                out.push_back((uint8_t)((len >> 4) & 0xFFu));
            }
            out.insert(out.end(), body.begin(), body.end());
        };

        // Build ResourceTemplate buffer for PCI0._CRS (Bus 0..255, I/O 0..0CF7 & 0D00..FFFF, 32-bit MMIO C0000000..FEBFFFFF)
        std::vector<uint8_t> crs_bytes;
        auto push_word_desc = [&](uint8_t rtype, uint8_t tflags, uint16_t mn, uint16_t mx, uint16_t ln) {
            uint8_t d[16] = {
                0x88, 0x0D, 0x00, rtype, 0x0C /* MinFixed|MaxFixed */, tflags,
                0, 0, // Granularity
                (uint8_t)(mn & 0xFF), (uint8_t)(mn >> 8),
                (uint8_t)(mx & 0xFF), (uint8_t)(mx >> 8),
                0, 0, // Translation
                (uint8_t)(ln & 0xFF), (uint8_t)(ln >> 8)
            };
            crs_bytes.insert(crs_bytes.end(), d, d + 16);
        };
        auto push_dword_mem = [&](uint32_t mn, uint32_t mx, uint32_t ln) {
            uint8_t d[26] = { 0x87, 0x17, 0x00, 0x00 /* Mem */, 0x0C, 0x01 /* RW */ };
            std::memcpy(d + 10, &mn, 4);
            std::memcpy(d + 14, &mx, 4);
            std::memcpy(d + 22, &ln, 4);
            crs_bytes.insert(crs_bytes.end(), d, d + 26);
        };
        push_word_desc(0x02 /* Bus */, 0x00, 0x0000, 0x00FF, 0x0100);
        // IO(Decode16, 0x0CF8, 0x0CF8, 0x01, 0x08) — PCI Config Space Address/Data
        static const uint8_t kPciCfgIo[8] = { 0x47, 0x01, 0xF8, 0x0C, 0xF8, 0x0C, 0x01, 0x08 };
        crs_bytes.insert(crs_bytes.end(), kPciCfgIo, kPciCfgIo + 8);
        push_word_desc(0x01 /* IO  */, 0x03, 0x0000, 0x0CF7, 0x0CF8);
        push_word_desc(0x01 /* IO  */, 0x03, 0x0D00, 0xFFFF, 0xF300);
        push_dword_mem(0xC0000000u, 0xFEBFFFFFu, 0x3EC00000u);
        crs_bytes.push_back(0x79); crs_bytes.push_back(0x00); // EndTag

        // BufferOp (0x11) + PkgLength + BytePrefix(0x0A) + crs_bytes.size() + crs_bytes
        std::vector<uint8_t> buf_body;
        buf_body.push_back(0x0A);
        buf_body.push_back((uint8_t)crs_bytes.size());
        buf_body.insert(buf_body.end(), crs_bytes.begin(), crs_bytes.end());

        // Build ISA bridge child devices: KBD (PNP0303, IO 0x60/0x64, IRQ 1) + MOU (PNP0F13, IRQ 12)
        // Required by Windows i8042prt.sys on UEFI systems so clicking & typing inside Windows guests work out of the box!
        std::vector<uint8_t> kbd_crs = {
            0x47, 0x01, 0x60, 0x00, 0x60, 0x00, 0x01, 0x01, // IO(Decode16, 0x60, 0x60, 1, 1)
            0x47, 0x01, 0x64, 0x00, 0x64, 0x00, 0x01, 0x01, // IO(Decode16, 0x64, 0x64, 1, 1)
            0x22, 0x02, 0x00,                               // IRQNoFlags() {1}
            0x79, 0x00                                      // EndTag
        };
        std::vector<uint8_t> kbd_buf = { 0x0A, (uint8_t)kbd_crs.size() };
        kbd_buf.insert(kbd_buf.end(), kbd_crs.begin(), kbd_crs.end());
        std::vector<uint8_t> kbd_body = {
            'K', 'B', 'D', '_',
            0x08, '_', 'H', 'I', 'D', 0x0C, 0x41, 0xD0, 0x03, 0x03, // EisaId("PNP0303")
            0x08, '_', 'S', 'T', 'A', 0x0A, 0x0F,                   // Present|Enabled|Func
            0x08, '_', 'C', 'R', 'S', 0x11
        };
        encode_pkg(kbd_body, kbd_buf);

        std::vector<uint8_t> mou_crs = {
            0x22, 0x00, 0x10,                               // IRQNoFlags() {12}
            0x79, 0x00                                      // EndTag
        };
        std::vector<uint8_t> mou_buf = { 0x0A, (uint8_t)mou_crs.size() };
        mou_buf.insert(mou_buf.end(), mou_crs.begin(), mou_crs.end());
        std::vector<uint8_t> mou_body = {
            'M', 'O', 'U', '_',
            0x08, '_', 'H', 'I', 'D', 0x0C, 0x41, 0xD0, 0x0F, 0x13, // EisaId("PNP0F13")
            0x08, '_', 'S', 'T', 'A', 0x0A, 0x0F,                   // Present|Enabled|Func
            0x08, '_', 'C', 'R', 'S', 0x11
        };
        encode_pkg(mou_body, mou_buf);

        std::vector<uint8_t> isa_body = {
            'I', 'S', 'A', '_',
            0x08, '_', 'A', 'D', 'R', 0x0C, 0x00, 0x00, 0x01, 0x00, // PCI Dev 1, Func 0 (PIIX3 ISA Bridge)
            0x5B, 0x82
        };
        encode_pkg(isa_body, kbd_body);
        isa_body.push_back(0x5B); isa_body.push_back(0x82);
        encode_pkg(isa_body, mou_body);

        std::vector<uint8_t> pci0_body = {
            'P', 'C', 'I', '0',
            0x08, '_', 'H', 'I', 'D', 0x0C, 0x41, 0xD0, 0x0A, 0x03, // Name(_HID, EisaId("PNP0A03"))
            0x08, '_', 'A', 'D', 'R', 0x00,                         // Name(_ADR, 0)
            0x08, '_', 'U', 'I', 'D', 0x00,                         // Name(_UID, 0)
            0x08, '_', 'B', 'B', 'N', 0x00,                         // Name(_BBN, 0)
            0x08, '_', 'C', 'R', 'S', 0x11                          // Name(_CRS, Buffer(...) { ... })
        };
        encode_pkg(pci0_body, buf_body);
        pci0_body.push_back(0x5B); pci0_body.push_back(0x82);       // Device(ISA_) { KBD_, MOU_ }
        encode_pkg(pci0_body, isa_body);

        std::vector<uint8_t> sb_body = { '\\', '_', 'S', 'B', '_', 0x5B, 0x82 }; // Scope(\_SB_) { Device(PCI0) ... }
        encode_pkg(sb_body, pci0_body);

        std::vector<uint8_t> dsdt_aml;
        dsdt_aml.push_back(0x10); // ScopeOp
        encode_pkg(dsdt_aml, sb_body);
        static const uint8_t kS5Pkg[] = {
            0x08, '\\', '_', 'S', '5', '_', 0x12, 0x06, 0x04, 0x00, 0x00, 0x00, 0x00
        };
        dsdt_aml.insert(dsdt_aml.end(), kS5Pkg, kS5Pkg + sizeof(kS5Pkg));

        uint32_t dsdt_len = (uint32_t)(sizeof(AcpiHdr) + dsdt_aml.size());
        AcpiHdr dsdt_h{};
        init_hdr(dsdt_h, "DSDT", dsdt_len, 2);
        tables.insert(tables.end(), reinterpret_cast<uint8_t*>(&dsdt_h), reinterpret_cast<uint8_t*>(&dsdt_h) + sizeof(dsdt_h));
        tables.insert(tables.end(), dsdt_aml.begin(), dsdt_aml.end());
        cmd_cksum("etc/acpi/tables", dsdt_off + 9, dsdt_off, dsdt_len);

        // 2. FACS (64-byte aligned, 64 bytes)
        align_up(64);
        uint32_t facs_off = (uint32_t)tables.size();
        std::vector<uint8_t> facs(64, 0);
        std::memcpy(facs.data(), "FACS", 4);
        uint32_t facs_len = 64;
        std::memcpy(facs.data() + 4, &facs_len, 4);
        tables.insert(tables.end(), facs.begin(), facs.end());

        // 3. FADT ("FACP", rev 3, 244 bytes)
        align_up(16);
        uint32_t fadt_off = (uint32_t)tables.size();
        std::vector<uint8_t> fadt(244, 0);
        AcpiHdr fadt_h{};
        init_hdr(fadt_h, "FACP", 244, 3);
        std::memcpy(fadt.data(), &fadt_h, sizeof(fadt_h));
        auto put16 = [&](size_t o, uint16_t v) { std::memcpy(fadt.data() + o, &v, 2); };
        auto put32 = [&](size_t o, uint32_t v) { std::memcpy(fadt.data() + o, &v, 4); };
        auto put64 = [&](size_t o, uint64_t v) { std::memcpy(fadt.data() + o, &v, 8); };
        auto put_gas = [&](size_t o, uint8_t sp, uint8_t bw, uint8_t asz, uint64_t addr) {
            AcpiGas g{ sp, bw, 0, asz, addr };
            std::memcpy(fadt.data() + o, &g, sizeof(g));
        };
        put32(36, facs_off); // FIRMWARE_CTRL
        put32(40, dsdt_off); // DSDT
        fadt[45] = 1;        // Preferred_PM_Profile = Desktop
        put16(46, 9);        // SCI_INT = 9
        put32(56, 0x0600);   // PM1a_EVT_BLK
        put32(64, 0x0604);   // PM1a_CNT_BLK
        put32(76, 0x0608);   // PM_TMR_BLK
        fadt[88] = 4;        // PM1_EVT_LEN
        fadt[89] = 2;        // PM1_CNT_LEN
        fadt[91] = 4;        // PM_TMR_LEN
        put16(96, 0x0FFF);   // P_LVL2_LAT (disabled)
        put16(98, 0x0FFF);   // P_LVL3_LAT (disabled)
        fadt[108] = 0x32;    // CENTURY CMOS register
        put16(109, 0x0003);  // IAPC_BOOT_ARCH: LEGACY_DEVICES | 8042
        put32(112, (1u << 0) | (1u << 4) | (1u << 5)); // WBINVD | PWR_BUTTON | SLP_BUTTON (24-bit PM timer)
        put64(132, facs_off); // X_FIRMWARE_CTRL
        put64(140, dsdt_off); // X_DSDT
        put_gas(148, 1, 32, 2, 0x0600); // X_PM1a_EVT_BLK
        put_gas(172, 1, 16, 2, 0x0604); // X_PM1a_CNT_BLK
        put_gas(208, 1, 32, 3, 0x0608); // X_PM_TMR_BLK
        tables.insert(tables.end(), fadt.begin(), fadt.end());
        cmd_ptr("etc/acpi/tables", "etc/acpi/tables", fadt_off + 36,  4);
        cmd_ptr("etc/acpi/tables", "etc/acpi/tables", fadt_off + 40,  4);
        cmd_ptr("etc/acpi/tables", "etc/acpi/tables", fadt_off + 132, 8);
        cmd_ptr("etc/acpi/tables", "etc/acpi/tables", fadt_off + 140, 8);
        cmd_cksum("etc/acpi/tables", fadt_off + 9, fadt_off, 244);

        // 4. MADT ("APIC", rev 3)
        align_up(16);
        uint32_t madt_off = (uint32_t)tables.size();
        std::vector<uint8_t> madt_body;
        uint32_t lapic_addr = 0xFEE00000u, madt_flags = 1u; // PCAT_COMPAT
        madt_body.insert(madt_body.end(), reinterpret_cast<uint8_t*>(&lapic_addr), reinterpret_cast<uint8_t*>(&lapic_addr) + 4);
        madt_body.insert(madt_body.end(), reinterpret_cast<uint8_t*>(&madt_flags), reinterpret_cast<uint8_t*>(&madt_flags) + 4);
        for (uint16_t c = 0; c < nb_cpus_; ++c) {
            uint8_t lapic_ent[8] = { 0, 8, (uint8_t)c, (uint8_t)c, 1, 0, 0, 0 }; // Local APIC enabled
            madt_body.insert(madt_body.end(), lapic_ent, lapic_ent + 8);
        }
        // I/O APIC entry (type 1, len 12)
        uint8_t ioapic_ent[12] = { 1, 12, 0, 0, 0x00, 0x00, 0xC0, 0xFE, 0, 0, 0, 0 };
        madt_body.insert(madt_body.end(), ioapic_ent, ioapic_ent + 12);
        // ISO: IRQ 0 -> GSI 2 (type 2, len 10)
        uint8_t iso0[10] = { 2, 10, 0, 0, 2, 0, 0, 0, 0, 0 };
        madt_body.insert(madt_body.end(), iso0, iso0 + 10);
        // ISO: IRQ 9 -> GSI 9 active-low level (flags=0x0D)
        uint8_t iso9[10] = { 2, 10, 0, 9, 9, 0, 0, 0, 0x0D, 0 };
        madt_body.insert(madt_body.end(), iso9, iso9 + 10);
        uint32_t madt_len = (uint32_t)(sizeof(AcpiHdr) + madt_body.size());
        AcpiHdr madt_h{};
        init_hdr(madt_h, "APIC", madt_len, 3);
        tables.insert(tables.end(), reinterpret_cast<uint8_t*>(&madt_h), reinterpret_cast<uint8_t*>(&madt_h) + sizeof(madt_h));
        tables.insert(tables.end(), madt_body.begin(), madt_body.end());
        cmd_cksum("etc/acpi/tables", madt_off + 9, madt_off, madt_len);

        // 5. HPET ("HPET", rev 1, 56 bytes) -> 0xFED00000
        align_up(16);
        uint32_t hpet_off = (uint32_t)tables.size();
        std::vector<uint8_t> hpet(56, 0);
        AcpiHdr hpet_h{};
        init_hdr(hpet_h, "HPET", 56, 1);
        std::memcpy(hpet.data(), &hpet_h, sizeof(hpet_h));
        uint32_t hpet_id = 0x8086A201u;
        std::memcpy(hpet.data() + 36, &hpet_id, 4);
        AcpiGas hpet_gas{ 0 /* System Memory */, 64, 0, 0, 0xFED00000ULL };
        std::memcpy(hpet.data() + 40, &hpet_gas, sizeof(hpet_gas));
        uint16_t min_tick = 128;
        std::memcpy(hpet.data() + 53, &min_tick, 2);
        tables.insert(tables.end(), hpet.begin(), hpet.end());
        cmd_cksum("etc/acpi/tables", hpet_off + 9, hpet_off, 56);

        // 6. RSDT (32-bit pointers to FADT, MADT, HPET)
        align_up(16);
        uint32_t rsdt_off = (uint32_t)tables.size();
        uint32_t rsdt_entries[3] = { fadt_off, madt_off, hpet_off };
        uint32_t rsdt_len = (uint32_t)(sizeof(AcpiHdr) + sizeof(rsdt_entries));
        AcpiHdr rsdt_h{};
        init_hdr(rsdt_h, "RSDT", rsdt_len, 1);
        tables.insert(tables.end(), reinterpret_cast<uint8_t*>(&rsdt_h), reinterpret_cast<uint8_t*>(&rsdt_h) + sizeof(rsdt_h));
        tables.insert(tables.end(), reinterpret_cast<uint8_t*>(rsdt_entries), reinterpret_cast<uint8_t*>(rsdt_entries) + sizeof(rsdt_entries));
        for (int i = 0; i < 3; ++i) cmd_ptr("etc/acpi/tables", "etc/acpi/tables", rsdt_off + 36 + i * 4, 4);
        cmd_cksum("etc/acpi/tables", rsdt_off + 9, rsdt_off, rsdt_len);

        // 7. XSDT (64-bit pointers to FADT, MADT, HPET)
        align_up(16);
        uint32_t xsdt_off = (uint32_t)tables.size();
        uint64_t xsdt_entries[3] = { fadt_off, madt_off, hpet_off };
        uint32_t xsdt_len = (uint32_t)(sizeof(AcpiHdr) + sizeof(xsdt_entries));
        AcpiHdr xsdt_h{};
        init_hdr(xsdt_h, "XSDT", xsdt_len, 1);
        tables.insert(tables.end(), reinterpret_cast<uint8_t*>(&xsdt_h), reinterpret_cast<uint8_t*>(&xsdt_h) + sizeof(xsdt_h));
        tables.insert(tables.end(), reinterpret_cast<uint8_t*>(xsdt_entries), reinterpret_cast<uint8_t*>(xsdt_entries) + sizeof(xsdt_entries));
        for (int i = 0; i < 3; ++i) cmd_ptr("etc/acpi/tables", "etc/acpi/tables", xsdt_off + 36 + i * 8, 8);
        cmd_cksum("etc/acpi/tables", xsdt_off + 9, xsdt_off, xsdt_len);

        // 8. RSDP (36 bytes, ACPI 2.0)
        std::vector<uint8_t> rsdp(36, 0);
        std::memcpy(rsdp.data() + 0, "RSD PTR ", 8);
        std::memcpy(rsdp.data() + 9, "NOWARE", 6);
        rsdp[15] = 2; // Revision 2
        std::memcpy(rsdp.data() + 16, &rsdt_off, 4);
        uint32_t rsdp_len = 36;
        std::memcpy(rsdp.data() + 20, &rsdp_len, 4);
        uint64_t xsdt_off64 = xsdt_off;
        std::memcpy(rsdp.data() + 24, &xsdt_off64, 8);
        cmd_ptr("etc/acpi/rsdp", "etc/acpi/tables", 16, 4);
        cmd_ptr("etc/acpi/rsdp", "etc/acpi/tables", 24, 8);
        cmd_cksum("etc/acpi/rsdp", 8,  0, 20);
        cmd_cksum("etc/acpi/rsdp", 32, 0, 36);

        AddFile("etc/acpi/tables", std::move(tables));
        AddFile("etc/acpi/rsdp",   std::move(rsdp));
        AddFile("etc/table-loader", std::move(loader));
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
    BochsVgaPciDevice(uint8_t* vram_host_ptr, uint32_t vram_size, gpu::FramebufferHub& fb,
                      std::function<void(uint64_t)> on_bar0_mapped = {})
        : vram_(vram_host_ptr), vram_size_(vram_size), fb_(fb), on_bar0_mapped_(std::move(on_bar0_mapped))
    {
        InitStandardConfig(0x1AF4, 0x1100);
        ConfigureBar(0, vram_size_, false, false); // BAR0 = Linear Framebuffer (e.g., 0xE0000000 or OVMF-assigned)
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
    uint8_t  IrqPin() const override { return 0; }

    void OnBarMapped(int bar_index, uint64_t addr, uint64_t /*size*/, bool is_io) override {
        if (bar_index == 0 && !is_io && addr != 0 && addr != current_bar0_) {
            current_bar0_ = addr;
            if (on_bar0_mapped_) on_bar0_mapped_(addr);
        }
    }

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
        uint32_t stride = (vbe_regs_[6] >= w && vbe_regs_[6] <= 4096) ? vbe_regs_[6] : w;
        if (bpp == 32 && (uint64_t)stride * h * 4 <= vram_size_) {
            if (stride == w) {
                fb_.UpdateFull(reinterpret_cast<const uint32_t*>(vram_), w, h);
            } else {
                fb_.Resize(w, h);
                fb_.UpdateRegion(0, 0, w, h, reinterpret_cast<const uint32_t*>(vram_), stride);
            }
        }
    }

private:
    uint8_t* vram_ = nullptr;
    uint32_t vram_size_ = 0;
    gpu::FramebufferHub& fb_;
    std::function<void(uint64_t)> on_bar0_mapped_;
    uint64_t current_bar0_ = 0xE0000000ULL;
    uint16_t vbe_index_ = 0;
    uint16_t vbe_regs_[16]{};
};

// =========================================================================
// 5. Local APIC MMIO (0xFEE00000) & IOAPIC MMIO (0xFEC00000)
// =========================================================================
class LocalApicMmio final : public IIoDevice {
public:
    LocalApicMmio(IIrqSink* irq, std::function<void(uint32_t, uint8_t)> on_sipi = {})
        : irq_(irq), on_sipi_(std::move(on_sipi))
    {
        QueryPerformanceFrequency(&qpf_);
        QueryPerformanceCounter(&timer_start_);
    }
    const char* Name() const override { return "LocalAPIC"; }

    uint32_t TimerDivisor() const {
        uint32_t d = ((timer_div_ & 0x8u) >> 1) | (timer_div_ & 0x3u);
        if (d == 7) return 1;
        return 2u << d;
    }

    void SetIrr(uint32_t vec) {
        if (vec < 256) irr_[vec >> 5] |= (1u << (vec & 31));
    }
    void MoveIrrToIsr(uint32_t vec) {
        if (vec < 256) {
            irr_[vec >> 5] &= ~(1u << (vec & 31));
            isr_[vec >> 5] |= (1u << (vec & 31));
        }
    }

    void Tick() {
        if (!irq_ || timer_init_ == 0) return;
        if (lvt_timer_ & (1u << 16)) return; // Masked
        uint32_t vec = lvt_timer_ & 0xFFu;
        if (vec < 0x10) return;
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        double sec = (double)(now.QuadPart - timer_start_.QuadPart) / (double)qpf_.QuadPart;
        bool periodic = (lvt_timer_ & (1u << 17)) != 0;
        if (periodic && sec < 0.001) return; // Cap periodic delivery at <= 1000 Hz
        double rate = 100000000.0 / (double)TimerDivisor();
        uint64_t elapsed = (uint64_t)(sec * rate);
        if (elapsed >= timer_init_) {
            irq_->TriggerMsi(0, vec);
            if (periodic) {
                timer_start_ = now;
            } else { // One-shot
                timer_init_ = 0;
            }
        }
    }

    uint64_t Read(uint64_t offset, uint32_t) override {
        uint64_t reg = offset & 0xFF0;
        if (reg >= 0x100 && reg <= 0x170) return isr_[(reg - 0x100) >> 4];
        if (reg >= 0x200 && reg <= 0x270) return irr_[(reg - 0x200) >> 4];
        switch (reg) {
            case 0x020: return 0;            // APIC ID = 0
            case 0x030: return 0x00050014u;  // Version (Integrated APIC, 6 LVT entries)
            case 0x080: return tpr_;         // TPR
            case 0x0A0: {                    // PPR = max(TPR[7:4], HighestISR[7:4]) << 4
                uint32_t hi_isr_cls = 0;
                for (int i = 7; i >= 0; --i) {
                    if (isr_[i]) {
                        unsigned long bit = 0;
                        _BitScanReverse(&bit, isr_[i]);
                        hi_isr_cls = ((uint32_t)(i * 32 + bit)) >> 4;
                        break;
                    }
                }
                uint32_t tpr_cls = (tpr_ >> 4) & 0xFu;
                return (hi_isr_cls > tpr_cls ? hi_isr_cls : tpr_cls) << 4;
            }
            case 0x0D0: return ldr_;         // Logical Destination Register
            case 0x0E0: return dfr_;         // Destination Format Register (0xFFFFFFFF = Flat)
            case 0x0F0: return svr_;         // Spurious Interrupt Vector
            case 0x300: return icr_lo_;      // ICR Low (delivery status idle)
            case 0x310: return icr_hi_;      // ICR High
            case 0x320: return lvt_timer_;
            case 0x380: return timer_init_;
            case 0x390: {
                if (timer_init_ == 0) return 0;
                LARGE_INTEGER now{};
                QueryPerformanceCounter(&now);
                double sec = (double)(now.QuadPart - timer_start_.QuadPart) / (double)qpf_.QuadPart;
                double rate = 100000000.0 / (double)TimerDivisor();
                uint64_t elapsed = (uint64_t)(sec * rate);
                if (lvt_timer_ & (1u << 17)) { // Periodic
                    return timer_init_ - (uint32_t)(elapsed % ((uint64_t)timer_init_ + 1));
                }
                return (elapsed >= timer_init_) ? 0 : (timer_init_ - (uint32_t)elapsed);
            }
            case 0x3E0: return timer_div_;
            default: return 0;
        }
    }
    void Write(uint64_t offset, uint32_t, uint64_t value) override {
        uint32_t v = (uint32_t)value;
        switch (offset & 0xFF0) {
            case 0x080: tpr_ = v; break;
            case 0x0B0: { // EOI: clear highest-priority bit in ISR
                for (int i = 7; i >= 0; --i) {
                    if (isr_[i]) {
                        unsigned long bit = 0;
                        _BitScanReverse(&bit, isr_[i]);
                        isr_[i] &= ~(1u << bit);
                        break;
                    }
                }
                break;
            }
            case 0x0D0: ldr_ = v & 0xFF000000u; break;
            case 0x0E0: dfr_ = (v & 0xF0000000u) | 0x0FFFFFFFu; break;
            case 0x0F0: svr_ = v; break;
            case 0x300: {
                icr_lo_ = v & ~(1u << 12); // Clear delivery status immediately
                uint32_t deliv_mode = (v >> 8) & 7u;
                bool     logical    = (v & (1u << 11)) != 0;
                uint32_t shorthand  = (v >> 18) & 3u;
                uint32_t dest_id    = (icr_hi_ >> 24) & 0xFFu;
                uint32_t vec        = v & 0xFFu;
                // Deliver Fixed/Lowest-Priority IPI targeting CPU 0 (Physical OR Logical destination mode!)
                if ((deliv_mode == 0u || deliv_mode == 1u) && irq_ && vec >= 0x10) {
                    bool hits_self = (shorthand == 1u || shorthand == 2u);
                    if (shorthand == 0u) {
                        if (!logical) {
                            hits_self = (dest_id == 0u || dest_id == 0xFFu);
                        } else {
                            uint32_t my_ldr = (ldr_ >> 24) & 0xFFu;
                            hits_self = (my_ldr == 0u) ? (dest_id != 0u) : ((dest_id & my_ldr) != 0u);
                        }
                    }
                    if (hits_self) {
                        irq_->TriggerMsi(0, vec);
                    }
                }
                // SMP SIPI (Start-Up IPI, delivery_mode == 6) -> wake target AP vCPU(s)!
                if (deliv_mode == 6u && on_sipi_) {
                    if (shorthand == 3u) { // All excluding self
                        on_sipi_(0xFFFFFFFFu, (uint8_t)vec);
                    } else if (dest_id > 0) {
                        on_sipi_(dest_id, (uint8_t)vec);
                    }
                }
                break;
            }
            case 0x310: icr_hi_ = v; break;
            case 0x320: lvt_timer_ = v; break;
            case 0x380: timer_init_ = v; QueryPerformanceCounter(&timer_start_); break;
            case 0x3E0: timer_div_ = v; break;
            default: break;
        }
    }
private:
    IIrqSink* irq_ = nullptr;
    std::function<void(uint32_t, uint8_t)> on_sipi_;
    LARGE_INTEGER qpf_{}, timer_start_{};
    uint32_t tpr_ = 0, ldr_ = 0, dfr_ = 0xFFFFFFFFu, svr_ = 0x1FF, icr_lo_ = 0, icr_hi_ = 0;
    uint32_t lvt_timer_ = 0x10000, timer_init_ = 0, timer_div_ = 0;
    uint32_t isr_[8]{};
    uint32_t irr_[8]{};
};

class HpetMmio final : public IIoDevice {
public:
    explicit HpetMmio(IIrqSink* irq = nullptr) : irq_(irq) {
        QueryPerformanceFrequency(&qpf_);
        QueryPerformanceCounter(&qpc0_);
        // Timer 0: 64-bit, periodic capable, routable to GSI 2 & GSI 20
        t0_cfg_ = (0x00100004ULL << 32) | (1ULL << 5) | (1ULL << 4);
    }
    const char* Name() const override { return "HPET"; }

    uint64_t MainCounterNow() const {
        if (cfg_ & 1ULL) {
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            double sec = (double)(now.QuadPart - qpc0_.QuadPart) / (double)qpf_.QuadPart;
            return counter_base_ + (uint64_t)(sec * 10000000.0);
        }
        return counter_base_;
    }

    void Tick() {
        if (!irq_ || (cfg_ & 1ULL) == 0) return;
        if ((t0_cfg_ & (1ULL << 2)) == 0) return; // Timer 0 INT_ENB not set
        uint64_t now = MainCounterNow();
        if (t0_armed_ && now >= t0_cmp_) {
            uint32_t gsi = (cfg_ & 2ULL) ? 2u : (uint32_t)((t0_cfg_ >> 9) & 0x1Fu);
            if (gsi == 0) gsi = 2u;
            isr_ |= 1ULL;
            irq_->SetIrqLine(gsi, true);
            if ((t0_cfg_ & (1ULL << 3)) && t0_period_ > 0) {
                t0_cmp_ = now + t0_period_;
            } else {
                t0_armed_ = false;
            }
        }
    }

    uint64_t Read(uint64_t offset, uint32_t size) override {
        uint64_t val = 0;
        uint64_t reg = offset & ~7ULL;
        if (reg == 0x00) {
            // Capabilities & ID: 10 MHz (100ns = 100,000,000 fs = 0x05F5E100), 64-bit counter, LEG_RT_CAP, 3 timers, VID 0x8086
            val = (0x05F5E100ULL << 32) | 0x8086A201ULL;
        } else if (reg == 0x10) {
            val = cfg_;
        } else if (reg == 0x20) {
            val = isr_;
        } else if (reg == 0xF0) {
            val = MainCounterNow();
        } else if (reg == 0x100) {
            val = t0_cfg_;
        } else if (reg == 0x108) {
            val = t0_cmp_;
        }
        if (size == 4 && (offset & 4)) return (val >> 32) & 0xFFFFFFFFULL;
        return val;
    }
    void Write(uint64_t offset, uint32_t size, uint64_t value) override {
        uint64_t reg = offset & ~7ULL;
        auto merge64 = [&](uint64_t cur) -> uint64_t {
            if (size == 4) {
                if (offset & 4) return (cur & 0xFFFFFFFFULL) | (value << 32);
                return (cur & 0xFFFFFFFF00000000ULL) | (value & 0xFFFFFFFFULL);
            }
            return value;
        };
        if (reg == 0x10) {
            bool was_en = (cfg_ & 1ULL) != 0;
            bool now_en = (value & 1ULL) != 0;
            if (!was_en && now_en) QueryPerformanceCounter(&qpc0_);
            cfg_ = value;
        } else if (reg == 0x20) {
            isr_ &= ~value;
        } else if (reg == 0xF0) {
            counter_base_ = merge64(counter_base_);
            QueryPerformanceCounter(&qpc0_);
        } else if (reg == 0x100) {
            uint64_t ro_bits = (0x00100004ULL << 32) | (1ULL << 5) | (1ULL << 4);
            t0_cfg_ = (merge64(t0_cfg_) & ~ro_bits) | ro_bits;
        } else if (reg == 0x108) {
            uint64_t nv = merge64(t0_cmp_);
            if (t0_cfg_ & (1ULL << 6)) { // VAL_SET_CNF -> sets comparator & initial period!
                t0_cmp_ = nv;
                t0_period_ = nv;
                t0_armed_ = true;
                t0_cfg_ &= ~(1ULL << 6);
            } else {
                if ((t0_cfg_ & (1ULL << 3)) && t0_armed_) {
                    // Second write in periodic mode sets period
                    t0_period_ = nv;
                } else {
                    t0_cmp_ = nv;
                    t0_armed_ = true;
                }
            }
        }
    }
private:
    IIrqSink* irq_ = nullptr;
    LARGE_INTEGER qpf_{}, qpc0_{};
    uint64_t cfg_ = 0, isr_ = 0, counter_base_ = 0;
    uint64_t t0_cfg_ = 0, t0_cmp_ = 0, t0_period_ = 0;
    bool t0_armed_ = false;
};

class IoApicMmio final : public IIoDevice {
public:
    explicit IoApicMmio(InterruptController* ic = nullptr) : ic_(ic) {
        for (int i = 0; i < 24; ++i) redtbl_[i * 2] = 0x10000u; // Masked on reset per Intel 82093AA spec
    }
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
            uint32_t idx = reg_sel_ - 0x10;
            redtbl_[idx] = (uint32_t)value;
            if ((idx & 1u) == 0 && ic_) {
                ic_->SetIoApicRedir(idx / 2u, (uint32_t)value);
            }
        }
    }
private:
    InterruptController* ic_ = nullptr;
    uint32_t reg_sel_ = 0;
    uint32_t redtbl_[48]{};
};

// Factory helpers exported to vm_machine.cpp
std::shared_ptr<IPciDevice> CreateI440fxHostBridge() { return std::make_shared<I440fxHostBridge>(); }
std::shared_ptr<IPciDevice> CreatePiix3IsaBridge()   { return std::make_shared<Piix3IsaBridge>(); }
std::shared_ptr<IPciDevice> CreatePiix4PmDevice(std::function<void()> on_shutdown, IIoDevice** out_io,
                                                std::function<void()>* out_power_btn, IIrqSink* irq) {
    auto p = std::make_shared<Piix4PmDevice>(std::move(on_shutdown), irq);
    if (out_io) *out_io = p.get();
    if (out_power_btn) *out_power_btn = [p]() { p->PressPowerButton(); };
    return p;
}
std::unique_ptr<IIoDevice> CreateQemuDebugConsole(std::function<void(char)> cb) {
    return std::make_unique<QemuDebugConsole>(std::move(cb));
}
std::unique_ptr<IIoDevice> CreateFwCfgDevice(GuestMemory& mem, uint64_t ram_size, uint16_t nb_cpus) {
    return std::make_unique<FwCfgDevice>(mem, ram_size, nb_cpus);
}
std::unique_ptr<IIoDevice> CreateLocalApicMmio(IIrqSink* irq, std::function<void()>* out_tick,
                                               std::function<void(uint32_t, uint8_t)> on_sipi,
                                               InterruptController* ic) {
    auto p = std::make_unique<LocalApicMmio>(irq, std::move(on_sipi));
    LocalApicMmio* raw = p.get();
    if (out_tick) *out_tick = [raw]() { raw->Tick(); };
    if (ic) {
        ic->SetVectorCallbacks(
            [raw](uint32_t v) { raw->SetIrr(v); },
            [raw](uint32_t v) { raw->MoveIrrToIsr(v); });
    }
    return p;
}
std::unique_ptr<IIoDevice> CreateIoApicMmio(InterruptController* ic) { return std::make_unique<IoApicMmio>(ic); }
std::unique_ptr<IIoDevice> CreateHpetMmio(IIrqSink* irq, std::function<void()>* out_tick) {
    auto p = std::make_unique<HpetMmio>(irq);
    HpetMmio* raw = p.get();
    if (out_tick) *out_tick = [raw]() { raw->Tick(); };
    return p;
}
std::shared_ptr<IPciDevice> CreateBochsVgaDevice(uint8_t* vram, uint32_t vram_size, gpu::FramebufferHub& fb,
                                                 IIoDevice** out_io, std::function<void()>* out_flush,
                                                 std::function<void(uint64_t)> on_bar0_mapped) {
    auto d = std::make_shared<BochsVgaPciDevice>(vram, vram_size, fb, std::move(on_bar0_mapped));
    if (out_io) *out_io = d.get();
    if (out_flush) *out_flush = [d]() { d->FlushToFramebuffer(); };
    return d;
}

} // namespace noware::vmm
