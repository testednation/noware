// Synthetic guest-boot proof harness. See include/noware/boot_proof.h
// for exactly what executes and what is only modeled.

#include "noware/boot_proof.h"
#include "noware/devices.h"
#include "noware/soft_x86.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <utility>
#include <vector>

namespace noware::vmm {
namespace {

constexpr char kSectorMarker[] = "NOWARE-BOOT-PROOF-SECTOR";
constexpr char kBiosMarker[] = "NOWARE BIOS BOOT";
constexpr char kBiosInt13Marker[] = "INT13 OK";
constexpr char kUefiMarker[] = "NOWARE UEFI BOOT";
constexpr char kE1000Marker[] = "NOWARE-E1000-LOOPBACK";

struct ProofIrq : IIrqSink {
    void SetIrqLine(uint32_t, bool) override {}
    void TriggerMsi(uint64_t, uint32_t) override {}
};

// In-memory block device with a planted marker sector; no files touched.
class RamDisk final : public blk::IBlockDevice {
public:
    explicit RamDisk(size_t bytes) : data_(bytes, 0) {
        info_.format = blk::DiskFormat::Raw;
        info_.virtual_size = bytes;
        info_.sector_size = 512;
    }
    void PlantMarker(uint64_t lba) {
        uint8_t* p = data_.data() + lba * 512;
        std::memcpy(p, kSectorMarker, sizeof(kSectorMarker) - 1);
        for (size_t i = sizeof(kSectorMarker) - 1; i < 512; ++i)
            p[i] = static_cast<uint8_t>(i * 31 + 7);
    }
    const blk::DiskInfo& Info() const override { return info_; }
    bool Read(uint64_t offset, void* buffer, size_t length,
              std::string* = nullptr) override {
        if (offset + length > data_.size()) return false;
        std::memcpy(buffer, data_.data() + offset, length);
        return true;
    }
    bool Write(uint64_t offset, const void* buffer, size_t length,
               std::string* = nullptr) override {
        if (offset + length > data_.size()) return false;
        std::memcpy(data_.data() + offset, buffer, length);
        return true;
    }
    bool Flush(std::string* = nullptr) override { return true; }

private:
    blk::DiskInfo info_;
    std::vector<uint8_t> data_;
};

bool MarkerAt(GuestMemory& mem, uint64_t addr) {
    char buf[sizeof(kSectorMarker)]{};
    return mem.Read(addr, buf, sizeof(kSectorMarker) - 1) &&
           std::memcmp(buf, kSectorMarker, sizeof(kSectorMarker) - 1) == 0;
}

// ------------------------------------------------------------ BIOS path
// Hand-assembled 16-bit boot sector. The tiny emitter below only lays
// down the opcode bytes and patches label displacements; the guest code
// itself is the instruction sequence in the comments.
//
//   xor ax,ax / mov ds,ax / mov es,ax
//   mov si,msg1 / call print          ; INT 10h teletype marker
//   mov ax,0x0201 / mov bx,0x8000     ; INT 13h AH=02, 1 sector
//   mov cx,0x0002 / mov dh,0 / mov dl,0x80   ; CHS 0/0/2 = LBA 1
//   int 0x13 / jc fail
//   mov si,0x8000 / lodsb / cmp al,'N' / jne fail
//                 / lodsb / cmp al,'O' / jne fail
//   mov si,msg2 / call print / hlt    ; "INT13 OK"
// fail: mov si,msgfail / call print / hlt
// print: lodsb / or al,al / jz ret / mov ah,0x0E / int 0x10 / jmp print
std::array<uint8_t, 512> BuildBootSector() {
    std::vector<uint8_t> b;
    auto emit = [&](std::initializer_list<uint8_t> v) {
        b.insert(b.end(), v.begin(), v.end());
    };
    auto mov_si_placeholder = [&]() {
        emit({0xBE, 0x00, 0x00}); // mov si, imm16 (patched to 0x7C00+label)
        return b.size() - 2;
    };
    auto call_placeholder = [&]() {
        emit({0xE8, 0x00, 0x00}); // call rel16
        return b.size() - 2;
    };
    auto rel8_placeholder = [&](uint8_t op) {
        emit({op, 0x00});
        return b.size() - 1;
    };
    auto patch_si = [&](size_t at, size_t label) {
        uint16_t v = static_cast<uint16_t>(0x7C00 + label);
        b[at] = static_cast<uint8_t>(v);
        b[at + 1] = static_cast<uint8_t>(v >> 8);
    };
    auto patch_call = [&](size_t at, size_t label) {
        int16_t rel = static_cast<int16_t>(
            static_cast<int>(label) - static_cast<int>(at + 2));
        b[at] = static_cast<uint8_t>(rel);
        b[at + 1] = static_cast<uint8_t>(rel >> 8);
    };
    auto patch_rel8 = [&](size_t at, size_t label) {
        b[at] = static_cast<uint8_t>(
            static_cast<int>(label) - static_cast<int>(at + 1));
    };

    emit({0x31, 0xC0});             // xor ax, ax
    emit({0x8E, 0xD8});             // mov ds, ax
    emit({0x8E, 0xC0});             // mov es, ax
    size_t si1 = mov_si_placeholder();
    size_t call1 = call_placeholder();
    emit({0xB8, 0x01, 0x02});       // mov ax, 0x0201
    emit({0xBB, 0x00, 0x80});       // mov bx, 0x8000
    emit({0xB9, 0x02, 0x00});       // mov cx, 0x0002
    emit({0xB6, 0x00});             // mov dh, 0
    emit({0xB2, 0x80});             // mov dl, 0x80
    emit({0xCD, 0x13});             // int 0x13
    size_t jc_fail = rel8_placeholder(0x72);  // jc fail
    emit({0xBE, 0x00, 0x80});       // mov si, 0x8000
    emit({0xAC});                   // lodsb
    emit({0x3C, 'N'});              // cmp al, 'N'
    size_t jne1 = rel8_placeholder(0x75);     // jne fail
    emit({0xAC});                   // lodsb
    emit({0x3C, 'O'});              // cmp al, 'O'
    size_t jne2 = rel8_placeholder(0x75);     // jne fail
    size_t si2 = mov_si_placeholder();
    size_t call2 = call_placeholder();
    emit({0xF4});                   // hlt
    size_t fail = b.size();
    size_t si3 = mov_si_placeholder();
    size_t call3 = call_placeholder();
    emit({0xF4});                   // hlt
    size_t print = b.size();
    emit({0xAC});                   // lodsb
    emit({0x08, 0xC0});             // or al, al
    size_t jz_ret = rel8_placeholder(0x74);   // jz ret
    emit({0xB4, 0x0E});             // mov ah, 0x0E
    emit({0xCD, 0x10});             // int 0x10
    size_t jmp_print = rel8_placeholder(0xEB);
    size_t ret = b.size();
    emit({0xC3});                   // ret
    auto emit_msg = [&](const char* s) {
        size_t at = b.size();
        while (*s) b.push_back(static_cast<uint8_t>(*s++));
        emit({'\r', '\n', 0});
        return at;
    };
    size_t msg1 = emit_msg(kBiosMarker);
    size_t msg2 = emit_msg(kBiosInt13Marker);
    size_t msgfail = emit_msg("INT13 FAIL");

    patch_si(si1, msg1);
    patch_si(si2, msg2);
    patch_si(si3, msgfail);
    patch_call(call1, print);
    patch_call(call2, print);
    patch_call(call3, print);
    patch_rel8(jc_fail, fail);
    patch_rel8(jne1, fail);
    patch_rel8(jne2, fail);
    patch_rel8(jz_ret, ret);
    patch_rel8(jmp_print, print);

    std::array<uint8_t, 512> sector{};
    std::memcpy(sector.data(), b.data(), std::min(b.size(), size_t{510}));
    sector[510] = 0x55;
    sector[511] = 0xAA;
    return sector;
}

void RunBiosProof(BootProofResult& r) {
    auto boot = BuildBootSector();
    // 16-sector disk: LBA 0 = boot sector, LBA 1 = planted marker.
    std::vector<uint8_t> disk(16 * 512, 0);
    std::memcpy(disk.data(), boot.data(), 512);
    std::memcpy(disk.data() + 512, kSectorMarker, sizeof(kSectorMarker) - 1);

    softx86::SoftX86Machine machine;
    machine.AttachDisk(
        [&disk](uint64_t lba, uint32_t count, uint8_t* dst) {
            uint64_t off = lba * 512, bytes = static_cast<uint64_t>(count) * 512;
            if (off + bytes > disk.size()) return false;
            std::memcpy(dst, disk.data() + off, static_cast<size_t>(bytes));
            return true;
        },
        nullptr, disk.size(), 0x80);
    if (!machine.LoadBootSector(boot.data(), 0x80)) return;
    machine.Step(100000);

    r.bios_vga_text = machine.GetVgaText();
    r.bios_instructions = machine.InstructionsExecuted();
    r.bios_boot_sector_executed = machine.IsHalted() &&
                                  machine.UnsupportedOpcode() == 0 &&
                                  r.bios_instructions > 0;
    r.bios_int10_marker = r.bios_vga_text.find(kBiosMarker) != std::string::npos;
    r.bios_int13_sector_read =
        machine.DiskReads() >= 1 &&
        r.bios_vga_text.find(kBiosInt13Marker) != std::string::npos;
}

// ------------------------------------------------------------ UEFI path
// Minimal PE32+ EFI application, hand-built headers + entry code:
//   mov dx,0x3F8            66 BA F8 03
//   lea rsi,[rip+11]        48 8D 35 0B 00 00 00   ; -> msg
// loop: lodsb               AC
//       test al,al          84 C0
//       jz done             74 03
//       out dx,al           EE                     ; serial port 0x3F8
//       jmp loop            EB F8
// done: xor eax,eax         31 C0
//       ret                 C3
// msg: "NOWARE UEFI BOOT\r\n\0"
std::vector<uint8_t> BuildUefiApp() {
    std::vector<uint8_t> img(0x400, 0); // headers 0x200 + .text raw 0x200
    auto put16 = [&](size_t at, uint16_t v) {
        img[at] = static_cast<uint8_t>(v);
        img[at + 1] = static_cast<uint8_t>(v >> 8);
    };
    auto put32 = [&](size_t at, uint32_t v) {
        for (int i = 0; i < 4; ++i)
            img[at + i] = static_cast<uint8_t>(v >> (8 * i));
    };
    auto put64 = [&](size_t at, uint64_t v) {
        for (int i = 0; i < 8; ++i)
            img[at + i] = static_cast<uint8_t>(v >> (8 * i));
    };

    img[0] = 'M'; img[1] = 'Z';            // DOS header
    put32(0x3C, 0x80);                     // e_lfanew
    const size_t pe = 0x80;
    std::memcpy(img.data() + pe, "PE\0\0", 4);
    put16(pe + 4, 0x8664);                 // Machine: AMD64
    put16(pe + 6, 1);                      // NumberOfSections
    put16(pe + 20, 240);                   // SizeOfOptionalHeader (PE32+)
    put16(pe + 22, 0x0022);                // Characteristics: executable, large-address
    const size_t opt = pe + 24;
    put16(opt + 0, 0x20B);                 // Magic: PE32+
    put32(opt + 16, 0x1000);               // AddressOfEntryPoint (RVA)
    put64(opt + 24, 0);                    // ImageBase (relocatable EFI image)
    put32(opt + 32, 0x1000);               // SectionAlignment
    put32(opt + 36, 0x200);                // FileAlignment
    put32(opt + 56, 0x2000);               // SizeOfImage
    put32(opt + 60, 0x200);                // SizeOfHeaders
    put16(opt + 68, 10);                   // Subsystem: EFI application
    put32(opt + 108, 16);                  // NumberOfRvaAndSizes
    const size_t sec = opt + 240;
    std::memcpy(img.data() + sec, ".text\0\0\0", 8);
    put32(sec + 8, 0x200);                 // VirtualSize
    put32(sec + 12, 0x1000);               // VirtualAddress
    put32(sec + 16, 0x200);                // SizeOfRawData
    put32(sec + 20, 0x200);                // PointerToRawData
    put32(sec + 36, 0x60000020);           // code | execute | read

    const uint8_t entry[] = {
        0x66, 0xBA, 0xF8, 0x03,                   // mov dx, 0x3F8
        0x48, 0x8D, 0x35, 0x0B, 0x00, 0x00, 0x00, // lea rsi, [rip+11]
        0xAC,                                     // loop: lodsb
        0x84, 0xC0,                               // test al, al
        0x74, 0x03,                               // jz done
        0xEE,                                     // out dx, al
        0xEB, 0xF8,                               // jmp loop
        0x31, 0xC0,                               // done: xor eax, eax
        0xC3,                                     // ret
    };
    std::memcpy(img.data() + 0x200, entry, sizeof(entry));
    std::memcpy(img.data() + 0x200 + sizeof(entry), kUefiMarker,
                sizeof(kUefiMarker) - 1);
    img[0x200 + sizeof(entry) + sizeof(kUefiMarker) - 1] = '\r';
    img[0x200 + sizeof(entry) + sizeof(kUefiMarker)] = '\n';
    return img;
}

void RunUefiProof(BootProofResult& r) {
    std::vector<uint8_t> img = BuildUefiApp();
    auto get16 = [&](size_t at) -> uint16_t {
        return static_cast<uint16_t>(img[at] | (img[at + 1] << 8));
    };
    auto get32 = [&](size_t at) -> uint32_t {
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v |= static_cast<uint32_t>(img[at + i]) << (8 * i);
        return v;
    };

    // Structural validation of the PE32+ EFI application.
    bool ok = img.size() >= 0x400 && img[0] == 'M' && img[1] == 'Z';
    uint32_t pe = ok ? get32(0x3C) : 0;
    ok = ok && pe + 24 + 240 + 40 <= img.size() &&
         std::memcmp(img.data() + pe, "PE\0\0", 4) == 0 &&
         get16(pe + 4) == 0x8664 &&          // AMD64
         get16(pe + 6) >= 1 &&               // at least one section
         get16(pe + 24) == 0x20B &&          // PE32+
         get16(pe + 24 + 68) == 10;          // EFI application subsystem
    uint32_t entry_rva = ok ? get32(pe + 24 + 16) : 0;
    const size_t sec = pe + 24 + get16(pe + 20);
    uint32_t sec_va = ok ? get32(sec + 12) : 0;
    uint32_t sec_raw = ok ? get32(sec + 20) : 0;
    uint32_t sec_raw_size = ok ? get32(sec + 16) : 0;
    ok = ok && entry_rva >= sec_va &&
         entry_rva < sec_va + sec_raw_size &&
         sec_raw + (entry_rva - sec_va) + 22 <= img.size();
    if (!ok) return;
    const size_t entry_off = sec_raw + (entry_rva - sec_va);
    const uint8_t* e = img.data() + entry_off;
    // Entry instruction bytes: mov dx,0x3F8; lea rsi,[rip+disp32];
    // lodsb; test al,al; jz +3; out dx,al; jmp loop; xor eax,eax; ret.
    ok = e[0] == 0x66 && e[1] == 0xBA && e[2] == 0xF8 && e[3] == 0x03 &&
         e[4] == 0x48 && e[5] == 0x8D && e[6] == 0x35 &&
         e[11] == 0xAC && e[12] == 0x84 && e[13] == 0xC0 &&
         e[14] == 0x74 && e[15] == 0x03 && e[16] == 0xEE &&
         e[17] == 0xEB && e[18] == 0xF8 && e[19] == 0x31 &&
         e[20] == 0xC0 && e[21] == 0xC3;
    r.uefi_pe_valid = ok;
    if (!ok) return;

    // Simulate the validated entry sequence (the soft-x86 engine is
    // 16-bit real-mode only; 64-bit entry code cannot execute on it):
    // DX = 0x3F8, RSI -> msg, then lodsb/out dx,al until the NUL.
    uint16_t dx = static_cast<uint16_t>(e[2] | (e[3] << 8));
    int32_t disp = static_cast<int32_t>(get32(entry_off + 7));
    size_t msg_off = entry_off + 11 + static_cast<size_t>(disp);
    std::string serial;
    if (dx == 0x3F8 && msg_off < img.size()) {
        for (size_t i = msg_off; i < img.size() && img[i] != 0 &&
                                  serial.size() < 128; ++i)
            serial.push_back(static_cast<char>(img[i]));
    }
    r.uefi_serial_marker = serial;
    r.uefi_entry_marker_simulated =
        serial.find(kUefiMarker) != std::string::npos;
}

// ------------------------------------------------------- device checks
bool RunAhciProof() {
    GuestMemory mem;
    if (!mem.Allocate(16ull << 20)) return false;
    ProofIrq irq;
    auto disk = std::make_unique<RamDisk>(4ull << 20);
    disk->PlantMarker(5);
    AhciController ahci(mem, irq, 11);
    if (!ahci.AttachDisk(0, std::move(disk))) return false;

    const uint64_t CLB = 0x100000, FB = 0x101000, CT = 0x102000,
                   DATA = 0x110000, P0 = 0x100;
    auto wr32 = [&](uint64_t a, uint32_t v) { mem.Write(a, &v, 4); };
    auto wr64 = [&](uint64_t a, uint64_t v) { mem.Write(a, &v, 8); };
    ahci.Write(0x04, 4, (1u << 31) | 2); // GHC AE|IE
    ahci.Write(P0 + 0x00, 4, static_cast<uint32_t>(CLB));
    ahci.Write(P0 + 0x08, 4, static_cast<uint32_t>(FB));
    ahci.Write(P0 + 0x14, 4, 0xFFFFFFFFu); // PxIE all
    ahci.Write(P0 + 0x18, 4, 0x11);        // PxCMD ST|FRE

    uint8_t cfis[64]{};
    cfis[0] = 0x27; cfis[1] = 0x80; cfis[2] = 0x25; // READ DMA EXT
    cfis[4] = 5; cfis[7] = 0x40;                    // LBA 5, LBA mode
    cfis[12] = 1;                                   // count 1
    mem.Write(CT, cfis, sizeof(cfis));
    wr64(CT + 0x80, DATA);
    wr32(CT + 0x88, 0);
    wr32(CT + 0x8C, (512 - 1) | (1u << 31)); // PRDT: 512 bytes, IOC
    wr32(CLB + 0, 5 | (1u << 16));           // CFL=5, PRDTL=1
    wr32(CLB + 4, 0);
    wr32(CLB + 8, static_cast<uint32_t>(CT));
    wr32(CLB + 12, 0);
    ahci.Write(P0 + 0x38, 4, 1); // PxCI slot 0
    return ahci.Read(P0 + 0x38, 4) == 0 && MarkerAt(mem, DATA);
}

bool RunNvmeProof() {
    GuestMemory mem;
    if (!mem.Allocate(16ull << 20)) return false;
    ProofIrq irq;
    auto disk = std::make_unique<RamDisk>(4ull << 20);
    disk->PlantMarker(7);
    NvmeController nv(mem, irq, 11, std::move(disk));

    const uint64_t ASQ = 0x200000, ACQ = 0x201000, IOSQ = 0x202000,
                   IOCQ = 0x203000, DATA = 0x210000;
    auto wr32 = [&](uint64_t a, uint32_t v) { mem.Write(a, &v, 4); };
    auto rd32 = [&](uint64_t a) {
        uint32_t v = 0;
        mem.Read(a, &v, 4);
        return v;
    };
    nv.Write(0x24, 4, (15u << 16) | 15u); // AQA 16/16
    nv.Write(0x28, 4, static_cast<uint32_t>(ASQ));
    nv.Write(0x30, 4, static_cast<uint32_t>(ACQ));
    nv.Write(0x14, 4, (6u << 16) | (4u << 20) | 1u); // CC EN
    if ((nv.Read(0x1C, 4) & 1) == 0) return false;

    int a_tail = 0, a_cq = 0, io_tail = 0, io_cq = 0;
    auto submit = [&](uint64_t sq, int& tail, uint32_t doorbell,
                      uint8_t op, uint16_t cid, uint32_t nsid, uint64_t prp1,
                      uint32_t dw10, uint32_t dw11, uint32_t dw12) {
        uint32_t s[16]{};
        s[0] = op | (static_cast<uint32_t>(cid) << 16);
        s[1] = nsid;
        s[6] = static_cast<uint32_t>(prp1);
        s[7] = static_cast<uint32_t>(prp1 >> 32);
        s[10] = dw10; s[11] = dw11; s[12] = dw12;
        for (int i = 0; i < 16; ++i)
            wr32(sq + static_cast<uint64_t>(tail) * 64 + i * 4, s[i]);
        tail = (tail + 1) % 16;
        nv.Write(doorbell, 4, static_cast<uint32_t>(tail));
    };
    auto cqe_sc = [&](uint64_t cq, int& idx, uint32_t head_doorbell) {
        uint32_t dw3 = rd32(cq + static_cast<uint64_t>(idx) * 16 + 12);
        idx = (idx + 1) % 16;
        nv.Write(head_doorbell, 4, static_cast<uint32_t>(idx));
        return static_cast<uint16_t>((dw3 >> 17) & 0xFF);
    };
    // Create I/O CQ 1 (PC|IEN, IV=1), then I/O SQ 1 -> CQ 1.
    submit(ASQ, a_tail, 0x1000, 0x05, 1, 0, IOCQ, 1 | (15u << 16),
           1 | 2 | (1u << 16), 0);
    if (cqe_sc(ACQ, a_cq, 0x1004) != 0) return false;
    submit(ASQ, a_tail, 0x1000, 0x01, 2, 0, IOSQ, 1 | (15u << 16),
           1 | (1u << 16), 0);
    if (cqe_sc(ACQ, a_cq, 0x1004) != 0) return false;
    // Read LBA 7 (1 sector) into DATA via PRP1.
    submit(IOSQ, io_tail, 0x1008, 0x02, 3, 1, DATA, 7, 0, 0);
    if (cqe_sc(IOCQ, io_cq, 0x100C) != 0) return false;
    return MarkerAt(mem, DATA);
}

void RunE1000Proof(BootProofResult& r) {
    GuestMemory mem;
    if (!mem.Allocate(16ull << 20)) return;
    ProofIrq irq;
    std::array<uint8_t, 6> mac = {0x52, 0x54, 0x00, 0x4E, 0x57, 0x02};
    std::vector<uint8_t> captured;
    E1000Nic nic(mem, irq, 13, mac,
                 [&](const uint8_t* frame, size_t len,
                     std::vector<uint8_t>& reply) {
                     captured.assign(frame, frame + len);
                     reply.assign(frame, frame + len); // loopback
                     std::memcpy(reply.data(), mac.data(), 6);
                     return true;
                 });
    r.e1000_link_up = (nic.Read(0x08, 4) & 2) != 0; // STATUS.LU

    const uint64_t RXR = 0x300000, RXB = 0x301000, TXR = 0x310000,
                   TXB = 0x311000;
    auto wr32 = [&](uint64_t a, uint32_t v) { mem.Write(a, &v, 4); };
    auto wr64 = [&](uint64_t a, uint64_t v) { mem.Write(a, &v, 8); };
    for (int i = 0; i < 16; ++i) wr64(RXR + i * 16, RXB + i * 2048);
    nic.Write(0x2800, 4, static_cast<uint32_t>(RXR)); // RDBAL
    nic.Write(0x2808, 4, 16 * 16);                    // RDLEN
    nic.Write(0x2810, 4, 0);                          // RDH
    nic.Write(0x2818, 4, 15);                         // RDT
    nic.Write(0xD0, 4, 0xFFFFFFFFu);                  // IMS all
    nic.Write(0x100, 4, (1u << 1) | (1u << 15));      // RCTL EN|BAM

    std::vector<uint8_t> frame(64, 0);
    std::memset(frame.data(), 0xFF, 6);
    std::memcpy(frame.data() + 6, mac.data(), 6);
    frame[12] = 0x08; frame[13] = 0x00;
    std::memcpy(frame.data() + 14, kE1000Marker, sizeof(kE1000Marker) - 1);
    mem.Write(TXB, frame.data(), frame.size());
    wr64(TXR, TXB);
    wr32(TXR + 8, static_cast<uint32_t>(frame.size()) | ((1u | 2u | 8u) << 24));
    wr32(TXR + 12, 0);
    nic.Write(0x3800, 4, static_cast<uint32_t>(TXR)); // TDBAL
    nic.Write(0x3808, 4, 16 * 16);                    // TDLEN
    nic.Write(0x3810, 4, 0);                          // TDH
    nic.Write(0x400, 4, (1u << 1) | (1u << 3));       // TCTL EN|PSP
    nic.Write(0x3818, 4, 1);                          // TDT: transmit

    uint16_t rx_len = 0;
    uint8_t rx_status = 0;
    mem.Read(RXR + 8, &rx_len, 2);
    mem.Read(RXR + 12, &rx_status, 1);
    char payload[sizeof(kE1000Marker)]{};
    mem.Read(RXB + 14, payload, sizeof(kE1000Marker) - 1);
    r.e1000_loopback = captured == frame && rx_len == frame.size() &&
                       (rx_status & 3) == 3 && // DD|EOP
                       std::memcmp(payload, kE1000Marker,
                                   sizeof(kE1000Marker) - 1) == 0;
}

std::string JsonEscape(const std::string& s) {
    std::string out;
    for (char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) out += ' ';
                else out += c;
        }
    }
    return out;
}

const char* Bool(bool v) { return v ? "true" : "false"; }

} // namespace

BootProofResult RunBootProof() {
    BootProofResult r;
    RunBiosProof(r);
    RunUefiProof(r);
    r.ahci_disk_read = RunAhciProof();
    r.nvme_disk_read = RunNvmeProof();
    RunE1000Proof(r);
    r.all_passed = r.bios_boot_sector_executed && r.bios_int10_marker &&
                   r.bios_int13_sector_read && r.uefi_pe_valid &&
                   r.uefi_entry_marker_simulated && r.ahci_disk_read &&
                   r.nvme_disk_read && r.e1000_link_up && r.e1000_loopback;

    r.json =
        "{\n"
        "  \"proof\": \"synthetic guest only; not Windows/Linux\",\n"
        "  \"bios\": {\n"
        "    \"mode\": \"executed on soft-x86 real-mode engine\",\n"
        "    \"boot_sector_executed\": " + std::string(Bool(r.bios_boot_sector_executed)) + ",\n"
        "    \"int10_marker\": " + std::string(Bool(r.bios_int10_marker)) + ",\n"
        "    \"int13_sector_read\": " + std::string(Bool(r.bios_int13_sector_read)) + ",\n"
        "    \"instructions\": " + std::to_string(r.bios_instructions) + ",\n"
        "    \"vga_text\": \"" + JsonEscape(r.bios_vga_text) + "\"\n"
        "  },\n"
        "  \"uefi\": {\n"
        "    \"mode\": \"PE32+ EFI app validated; entry simulated (soft-x86 is 16-bit real-mode only, 64-bit entry not executed)\",\n"
        "    \"pe_valid\": " + std::string(Bool(r.uefi_pe_valid)) + ",\n"
        "    \"entry_marker_simulated\": " + std::string(Bool(r.uefi_entry_marker_simulated)) + ",\n"
        "    \"serial_marker\": \"" + JsonEscape(r.uefi_serial_marker) + "\"\n"
        "  },\n"
        "  \"devices\": {\n"
        "    \"mode\": \"executed at register level against device models\",\n"
        "    \"ahci_disk_read\": " + std::string(Bool(r.ahci_disk_read)) + ",\n"
        "    \"nvme_disk_read\": " + std::string(Bool(r.nvme_disk_read)) + ",\n"
        "    \"e1000_link_up\": " + std::string(Bool(r.e1000_link_up)) + ",\n"
        "    \"e1000_loopback\": " + std::string(Bool(r.e1000_loopback)) + "\n"
        "  },\n"
        "  \"all_passed\": " + std::string(Bool(r.all_passed)) + "\n"
        "}";
    return r;
}

} // namespace noware::vmm
