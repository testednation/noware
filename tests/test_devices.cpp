// NoWare AHCI + NVMe + e1000 device tests — portable, no windows.h.
// Register-level: fake IRQ sink + GuestMemory DMA + temp RAW images.
// Covers command list/FIS/PRDT, admin+IO queues/PRP, RX/TX descriptor
// rings, and CoW base-image isolation through the new controllers.
#include "noware/devices.h"
#include "noware/vmm.h"
#include "noware/block.h"
#include "noware/boot_proof.h"
#include "noware/msix.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace noware::vmm;
namespace fs = std::filesystem;

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, name) do { \
    if (cond) { g_pass++; std::printf("[PASS] %s\n", name); } \
    else { g_fail++; std::printf("[FAIL] %s\n", name); } } while (0)

struct FakeIrq : IIrqSink {
    bool level[32]{};
    int msi_count = 0;
    uint64_t last_msi_addr = 0;
    uint32_t last_msi_data = 0;
    std::vector<std::pair<uint64_t, uint32_t>> msi_log;
    void SetIrqLine(uint32_t gsi, bool l) override { if (gsi < 32) level[gsi] = l; }
    void TriggerMsi(uint64_t addr, uint32_t data) override {
        msi_count++;
        last_msi_addr = addr;
        last_msi_data = data;
        msi_log.emplace_back(addr, data);
    }
};

// ------------------------------------------------------------- MSI-X helpers
// Walk the PCI capability list from the pointer at 0x34; return the
// config offset of the MSI-X capability (ID 0x11) or -1.
static int FindMsixCap(IPciDevice& dev) {
    uint32_t ptr = dev.ConfigRead(0x34, 1) & 0xFC;
    for (int hops = 0; ptr != 0 && hops < 48; ++hops) {
        uint32_t id = dev.ConfigRead((uint16_t)ptr, 1);
        if (id == 0x11) return (int)ptr;
        ptr = dev.ConfigRead((uint16_t)(ptr + 1), 1) & 0xFC;
    }
    return -1;
}
// Program one MSI-X table entry through the device BAR window.
static void ProgramMsixVector(IIoDevice& dev, uint64_t table_off, int vector,
                              uint64_t addr, uint32_t data, bool masked) {
    uint64_t entry = table_off + (uint64_t)vector * 16;
    dev.Write(entry + 0, 4, (uint32_t)addr);
    dev.Write(entry + 4, 4, (uint32_t)(addr >> 32));
    dev.Write(entry + 8, 4, data);
    dev.Write(entry + 12, 4, masked ? 1 : 0);
}
static void SetMsixControl(IPciDevice& dev, int cap, bool enable, bool fmask) {
    dev.ConfigWrite((uint16_t)(cap + 2), 2,
                    (enable ? 0x8000u : 0u) | (fmask ? 0x4000u : 0u));
}

static uint64_t HashFile(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    uint64_t h = 1469598103934665603ULL;
    char buf[8192];
    while (f) {
        f.read(buf, sizeof buf);
        for (std::streamsize i = 0; i < f.gcount(); ++i) {
            h ^= (uint8_t)buf[i]; h *= 1099511628211ULL;
        }
    }
    return h;
}
static std::wstring W(const fs::path& p) {
    std::string s = p.string();
    return std::wstring(s.begin(), s.end());
}
static void Wr16(GuestMemory& m, uint64_t a, uint16_t v) { m.Write(a, &v, 2); }
static void Wr32(GuestMemory& m, uint64_t a, uint32_t v) { m.Write(a, &v, 4); }
static void Wr64(GuestMemory& m, uint64_t a, uint64_t v) { m.Write(a, &v, 8); }
static uint32_t Rd32(GuestMemory& m, uint64_t a) { uint32_t v = 0; m.Read(a, &v, 4); return v; }
static uint16_t Rd16(GuestMemory& m, uint64_t a) { uint16_t v = 0; m.Read(a, &v, 2); return v; }
static uint8_t Rd8(GuestMemory& m, uint64_t a) { uint8_t v = 0; m.Read(a, &v, 1); return v; }

// ------------------------------------------------------------------ AHCI
static void TestAhci(const fs::path& dir) {
    std::printf("-- AHCI --\n");
    GuestMemory mem; mem.Allocate(32ull << 20);
    FakeIrq irq;
    auto img = dir / "ahci.raw";
    std::string err;
    CHECK(noware::blk::CreateDisk(W(img), noware::blk::DiskFormat::Raw, 16ull << 20, false, &err),
          "ahci: create raw image");
    auto disk = noware::blk::OpenDisk(W(img), false, noware::blk::DiskFormat::Raw, &err);
    CHECK(disk != nullptr, "ahci: open raw image");

    AhciController ahci(mem, irq, 11);
    CHECK(ahci.ConfigRead(0x00, 2) == 0x8086 && ahci.ConfigRead(0x02, 2) == 0x2922,
          "ahci: PCI 8086:2922");
    CHECK(ahci.ConfigRead(0x0B, 1) == 0x01 && ahci.ConfigRead(0x0A, 1) == 0x06 &&
          ahci.ConfigRead(0x09, 1) == 0x01, "ahci: class 010601");
    ahci.ConfigWrite(0x24, 4, 0xFFFFFFFFu); // BAR5 sizing probe
    CHECK((ahci.ConfigRead(0x24, 4) & ~0xFu) == ~(0x1000u - 1), "ahci: BAR5 4KB sizing");

    CHECK(ahci.AttachDisk(0, std::move(disk)), "ahci: attach port 0");
    CHECK((ahci.Read(0x00, 4) & 0x1F) == (uint64_t)(AhciController::kPorts - 1), "ahci: CAP.NP");
    CHECK(ahci.Read(0x0C, 4) == (uint64_t)((1 << AhciController::kPorts) - 1), "ahci: PI mask");
    CHECK(ahci.Read(0x10, 4) == 0x00010301, "ahci: VS 1.3.1");
    const uint64_t P0 = 0x100;
    CHECK(ahci.Read(P0 + 0x24, 4) == 0x00000101, "ahci: ATA SIG");
    CHECK(ahci.Read(P0 + 0x28, 4) == 0x133, "ahci: SSTS link up 6Gbps");
    CHECK(ahci.Read(0x100 + 0x80 + 0x24, 4) == 0xFFFFFFFFull, "ahci: empty port SIG");

    const uint64_t CLB = 0x100000, FB = 0x101000, CT = 0x102000;
    const uint64_t DATA = 0x110000, DATA2 = 0x120000;
    ahci.Write(0x04, 4, (1u << 31) | 2); // GHC AE|IE
    ahci.Write(P0 + 0x00, 4, (uint32_t)CLB);
    ahci.Write(P0 + 0x08, 4, (uint32_t)FB);
    ahci.Write(P0 + 0x14, 4, 0xFFFFFFFFu); // IE all
    ahci.Write(P0 + 0x18, 4, 0x11);        // CMD ST|FRE
    CHECK((ahci.Read(P0 + 0x18, 4) & 0xC000) == 0xC000, "ahci: CMD CR|FR reflect ST|FRE");

    auto run_cmd = [&](int slot, uint8_t cmd, uint64_t lba, uint16_t count,
                       const std::vector<std::pair<uint64_t, uint32_t>>& prdt,
                       bool write_dir, uint8_t features = 0, uint8_t features_exp = 0,
                       const uint8_t* acmd = nullptr) {
        // command table
        uint8_t cfis[64]{};
        cfis[0] = 0x27; cfis[1] = 0x80; cfis[2] = cmd; cfis[3] = features;
        cfis[4] = lba & 0xFF; cfis[5] = (lba >> 8) & 0xFF; cfis[6] = (lba >> 16) & 0xFF;
        cfis[7] = 0x40;
        cfis[8] = (lba >> 24) & 0xFF; cfis[9] = (lba >> 32) & 0xFF; cfis[10] = (lba >> 40) & 0xFF;
        cfis[11] = features_exp;
        cfis[12] = count & 0xFF; cfis[13] = (count >> 8) & 0xFF;
        mem.Write(CT, cfis, 64);
        if (acmd) mem.Write(CT + 0x40, acmd, 16);
        for (size_t i = 0; i < prdt.size(); ++i) {
            Wr64(mem, CT + 0x80 + i * 16, prdt[i].first);
            Wr32(mem, CT + 0x80 + i * 16 + 8, 0);
            Wr32(mem, CT + 0x80 + i * 16 + 12, (prdt[i].second - 1) | (1u << 31));
        }
        uint32_t dw0 = 5 /*CFL*/ | (acmd ? (1u << 5) : 0) | (write_dir ? (1u << 6) : 0) |
                       ((uint32_t)prdt.size() << 16);
        Wr32(mem, CLB + slot * 32 + 0, dw0);
        Wr32(mem, CLB + slot * 32 + 4, 0);
        Wr32(mem, CLB + slot * 32 + 8, (uint32_t)CT);
        Wr32(mem, CLB + slot * 32 + 12, 0);
        ahci.Write(P0 + 0x38, 4, 1u << slot); // CI
    };

    // IDENTIFY DEVICE
    run_cmd(0, 0xEC, 0, 0, {{DATA, 512}}, false);
    CHECK(ahci.Read(P0 + 0x38, 4) == 0, "ahci: CI cleared after identify");
    CHECK(Rd32(mem, CLB + 4) == 512, "ahci: PRDBC=512 identify");
    {
        char model[41]{};
        for (int i = 0; i < 20; ++i) {
            uint16_t w = Rd16(mem, DATA + 27 * 2 + i * 2);
            model[i * 2] = (char)(w >> 8); model[i * 2 + 1] = (char)(w & 0xFF);
        }
        CHECK(std::strstr(model, "NoWare AHCI") != nullptr, "ahci: identify model string");
        uint64_t secs = Rd16(mem, DATA + 200) | ((uint64_t)Rd16(mem, DATA + 202) << 16);
        CHECK(secs == (16ull << 20) / 512, "ahci: identify LBA48 sector count");
    }
    CHECK((ahci.Read(P0 + 0x10, 4) & 3) != 0, "ahci: IS PSS/DHRS after identify (PIO)");
    CHECK(irq.level[11], "ahci: IRQ asserted");
    ahci.Write(P0 + 0x10, 4, 0xFFFFFFFFu);
    ahci.Write(0x08, 4, 0xFFFFFFFFu);
    CHECK(!irq.level[11], "ahci: IRQ cleared after IS W1C");

    // WRITE DMA EXT 4 sectors, PRDT split 1024+1024; READ DMA EXT back
    std::vector<uint8_t> pat(2048);
    for (size_t i = 0; i < pat.size(); ++i) pat[i] = (uint8_t)(i * 7 + 3);
    mem.Write(DATA, pat.data(), 1024);
    mem.Write(DATA2, pat.data() + 1024, 1024);
    run_cmd(1, 0x35, 200, 4, {{DATA, 1024}, {DATA2, 1024}}, true);
    CHECK(Rd32(mem, CLB + 32 + 4) == 2048, "ahci: write PRDBC 2048");
    std::vector<uint8_t> zero(2048, 0);
    mem.Write(DATA, zero.data(), 2048);
    run_cmd(1, 0x25, 200, 4, {{DATA, 2048}}, false);
    std::vector<uint8_t> back(2048);
    mem.Read(DATA, back.data(), 2048);
    CHECK(back == pat, "ahci: DMA EXT write/read round-trip via PRDT");

    // READ SECTORS EXT (PIO) -> PSS
    ahci.Write(P0 + 0x10, 4, 0xFFFFFFFFu); ahci.Write(0x08, 4, 0xFFFFFFFFu);
    run_cmd(2, 0x24, 200, 1, {{DATA, 512}}, false);
    CHECK((ahci.Read(P0 + 0x10, 4) & 2) != 0, "ahci: PIO read sets IS.PSS");
    CHECK(Rd8(mem, FB + 0x20) == 0x5F, "ahci: PIO Setup FIS in received FIS area");

    // FLUSH + SET FEATURES
    run_cmd(0, 0xEA, 0, 0, {}, false);
    run_cmd(0, 0xEF, 0, 0, {}, false, 0x03);
    CHECK((ahci.Read(P0 + 0x20, 4) & 0xFF) == 0x40, "ahci: flush/set-features DRDY");

    // NCQ READ FPDMA QUEUED tag 3, 2 sectors
    ahci.Write(P0 + 0x34, 4, 1u << 3); // SACT tag 3
    mem.Write(DATA, zero.data(), 1024);
    run_cmd(3, 0x60, 200, (uint16_t)(3 << 3), {{DATA, 1024}}, false, 2, 0);
    CHECK(ahci.Read(P0 + 0x34, 4) == 0, "ahci: NCQ SACT tag cleared");
    CHECK(Rd8(mem, FB + 0x58) == 0xA1, "ahci: NCQ SDB FIS");
    mem.Read(DATA, back.data(), 1024);
    CHECK(std::memcmp(back.data(), pat.data(), 1024) == 0, "ahci: NCQ read data");

    // Out-of-range read -> TFES + ERR
    ahci.Write(P0 + 0x10, 4, 0xFFFFFFFFu); ahci.Write(0x08, 4, 0xFFFFFFFFu);
    run_cmd(0, 0x25, 0xFFFFFF, 1, {{DATA, 512}}, false);
    CHECK((ahci.Read(P0 + 0x10, 4) & (1u << 30)) != 0, "ahci: out-of-range TFES");
    CHECK((ahci.Read(P0 + 0x20, 4) & 0xFF) == 0x41, "ahci: out-of-range TFD ERR|DRDY");

    // ATAPI on port 1 (ISO)
    auto iso = dir / "ahci.iso";
    {
        std::ofstream f(iso, std::ios::binary);
        std::vector<uint8_t> sec(2048, 0x5A);
        for (int i = 0; i < 16; ++i) f.write((char*)sec.data(), 2048);
    }
    auto isodisk = noware::blk::OpenDisk(W(iso), true, noware::blk::DiskFormat::Iso, &err);
    CHECK(isodisk && ahci.AttachDisk(1, std::move(isodisk)), "ahci: attach ATAPI ISO port 1");
    const uint64_t P1 = 0x100 + 0x80;
    CHECK(ahci.Read(P1 + 0x24, 4) == 0xEB140101, "ahci: ATAPI SIG");
    ahci.Write(P1 + 0x00, 4, (uint32_t)CLB);
    ahci.Write(P1 + 0x08, 4, (uint32_t)FB);
    ahci.Write(P1 + 0x14, 4, 0xFFFFFFFFu);
    ahci.Write(P1 + 0x18, 4, 0x11);
    // PACKET INQUIRY via slot 0 but port 1 CI — run_cmd writes P0 CI, so do manually:
    {
        uint8_t cfis[64]{}; cfis[0] = 0x27; cfis[1] = 0x80; cfis[2] = 0xA0;
        mem.Write(CT, cfis, 64);
        uint8_t cdb[16]{}; cdb[0] = 0x12; cdb[4] = 36;
        mem.Write(CT + 0x40, cdb, 16);
        Wr64(mem, CT + 0x80, DATA); Wr32(mem, CT + 0x88, 0);
        Wr32(mem, CT + 0x8C, (512 - 1) | (1u << 31));
        Wr32(mem, CLB + 0, 5 | (1u << 5) | (1u << 16));
        Wr32(mem, CLB + 4, 0); Wr32(mem, CLB + 8, (uint32_t)CT); Wr32(mem, CLB + 12, 0);
        ahci.Write(P1 + 0x38, 4, 1);
        CHECK(Rd8(mem, DATA) == 0x05, "ahci: ATAPI INQUIRY peripheral type CD-ROM");
        CHECK(std::memcmp([&]{ static char b[9]; mem.Read(DATA + 8, b, 8); b[8]=0; return b; }(),
                          "NOWARE  ", 8) == 0, "ahci: ATAPI INQUIRY vendor");
    }

    // COMRESET
    ahci.Write(P0 + 0x2C, 4, 1);
    ahci.Write(P0 + 0x2C, 4, 0);
    CHECK(ahci.Read(P0 + 0x28, 4) == 0x133 && ahci.Read(P0 + 0x10, 4) == 0,
          "ahci: COMRESET restores link, clears IS");
    CHECK(ahci.CommandsExecuted() >= 8, "ahci: command counter");
}

// ------------------------------------------------------------------ NVMe
struct NvmeHarness {
    GuestMemory& mem;
    NvmeController& nv;
    uint64_t asq, acq, iosq, iocq;
    int a_tail = 0, a_cq = 0, io_tail = 0, io_cq = 0;
    static constexpr int kAdminSize = 16, kIoSize = 16;
    // submit, return CQE dwords
    void Submit(uint64_t sq, int& tail, int size, uint32_t doorbell,
                const uint32_t sqe[16]) {
        for (int i = 0; i < 16; ++i) Wr32(mem, sq + (uint64_t)tail * 64 + i * 4, sqe[i]);
        tail = (tail + 1) % size;
        nv.Write(doorbell, 4, (uint32_t)tail);
    }
    void Cqe(uint64_t cq, int& idx, int size, uint32_t out[4]) {
        for (int i = 0; i < 4; ++i) out[i] = Rd32(mem, cq + (uint64_t)idx * 16 + i * 4);
        idx = (idx + 1) % size;
    }
    void Admin(const uint32_t sqe[16], uint32_t cqe[4]) {
        Submit(asq, a_tail, kAdminSize, 0x1000, sqe);
        Cqe(acq, a_cq, kAdminSize, cqe);
        nv.Write(0x1004, 4, (uint32_t)a_cq);
    }
    void Io(const uint32_t sqe[16], uint32_t cqe[4]) {
        Submit(iosq, io_tail, kIoSize, 0x1000 + 2 * 4, sqe);
        Cqe(iocq, io_cq, kIoSize, cqe);
        nv.Write(0x1000 + 3 * 4, 4, (uint32_t)io_cq);
    }
};
static uint16_t CqeSc(const uint32_t cqe[4]) { return (uint16_t)((cqe[3] >> 17) & 0xFF); }
static void Sqe(uint32_t s[16], uint8_t op, uint16_t cid, uint32_t nsid,
                uint64_t prp1, uint64_t prp2, uint32_t dw10 = 0, uint32_t dw11 = 0,
                uint32_t dw12 = 0, uint32_t dw13 = 0) {
    std::memset(s, 0, 64);
    s[0] = op | ((uint32_t)cid << 16);
    s[1] = nsid;
    s[6] = (uint32_t)prp1; s[7] = (uint32_t)(prp1 >> 32);
    s[8] = (uint32_t)prp2; s[9] = (uint32_t)(prp2 >> 32);
    s[10] = dw10; s[11] = dw11; s[12] = dw12; s[13] = dw13;
}

static void TestNvme(const fs::path& dir) {
    std::printf("-- NVMe --\n");
    GuestMemory mem; mem.Allocate(32ull << 20);
    FakeIrq irq;
    auto img = dir / "nvme.raw";
    std::string err;
    noware::blk::CreateDisk(W(img), noware::blk::DiskFormat::Raw, 32ull << 20, false, &err);
    auto disk = noware::blk::OpenDisk(W(img), false, noware::blk::DiskFormat::Raw, &err);
    NvmeController nv(mem, irq, 11, std::move(disk));
    CHECK(nv.ConfigRead(0x00, 2) == 0x1B36 && nv.ConfigRead(0x02, 2) == 0x0010,
          "nvme: PCI 1B36:0010");
    CHECK(nv.ConfigRead(0x0B, 1) == 0x01 && nv.ConfigRead(0x0A, 1) == 0x08 &&
          nv.ConfigRead(0x09, 1) == 0x02, "nvme: class 010802");
    CHECK((nv.Read(0x00, 4) & 0xFFFF) == 1023, "nvme: CAP.MQES");
    CHECK(nv.Read(0x08, 4) == 0x00010400, "nvme: VS 1.4");

    const uint64_t ASQ = 0x200000, ACQ = 0x201000, IOSQ = 0x202000, IOCQ = 0x203000;
    const uint64_t DATA = 0x210000, LIST = 0x220000, IDBUF = 0x230000;
    nv.Write(0x24, 4, (15u << 16) | 15u); // AQA 16/16
    nv.Write(0x28, 4, (uint32_t)ASQ); nv.Write(0x2C, 4, 0);
    nv.Write(0x30, 4, (uint32_t)ACQ); nv.Write(0x34, 4, 0);
    nv.Write(0x14, 4, (6u << 16) | (4u << 20) | 1u); // CC IOSQES/IOCQES/EN
    CHECK((nv.Read(0x1C, 4) & 1) == 1, "nvme: CSTS.RDY after EN");

    NvmeHarness h{mem, nv, ASQ, ACQ, IOSQ, IOCQ};
    uint32_t s[16], c[4];

    Sqe(s, 0x06, 1, 0, IDBUF, 0, 1); h.Admin(s, c); // Identify Controller
    CHECK(CqeSc(c) == 0 && (c[3] & 0xFFFF) == 1, "nvme: identify controller CID/status");
    {
        char mn[41]{}; mem.Read(IDBUF + 24, mn, 40);
        CHECK(std::strstr(mn, "NoWare NVMe") != nullptr, "nvme: identify MN");
        CHECK(Rd32(mem, IDBUF + 516) == 1, "nvme: identify NN=1");
        CHECK(Rd8(mem, IDBUF + 512) == 0x66 && Rd8(mem, IDBUF + 513) == 0x44,
              "nvme: identify SQES/CQES");
    }
    Sqe(s, 0x06, 2, 1, IDBUF, 0, 0); h.Admin(s, c); // Identify Namespace
    uint64_t nsze = Rd32(mem, IDBUF) | ((uint64_t)Rd32(mem, IDBUF + 4) << 32);
    CHECK(CqeSc(c) == 0 && nsze == (32ull << 20) / 512, "nvme: identify NSZE");
    CHECK(((Rd32(mem, IDBUF + 128) >> 16) & 0xFF) == 9, "nvme: LBAF LBADS=9 (512B)");

    Sqe(s, 0x09, 3, 0, 0, 0, 7, (3u << 16) | 3u); h.Admin(s, c); // Set Features num queues
    CHECK(CqeSc(c) == 0 && c[0] == 0x00030003, "nvme: set features number of queues");
    Sqe(s, 0x0A, 4, 0, 0, 0, 7); h.Admin(s, c);
    CHECK(c[0] == 0x00030003, "nvme: get features number of queues");

    Sqe(s, 0x7F, 5, 0, 0, 0); h.Admin(s, c); // invalid opcode
    CHECK(CqeSc(c) == 1, "nvme: invalid admin opcode SC=1");

    // Create IO CQ 1 (size16, PC|IEN), IO SQ 1 -> CQ1
    Sqe(s, 0x05, 6, 0, IOCQ, 0, 1 | (15u << 16), 1 | 2); h.Admin(s, c);
    CHECK(CqeSc(c) == 0, "nvme: create IO CQ");
    Sqe(s, 0x01, 7, 0, IOSQ, 0, 1 | (15u << 16), 1 | (1u << 16)); h.Admin(s, c);
    CHECK(CqeSc(c) == 0, "nvme: create IO SQ");

    // Write 8 sectors LBA 300 (PRP1 page), read back
    std::vector<uint8_t> pat(4096);
    for (size_t i = 0; i < pat.size(); ++i) pat[i] = (uint8_t)(i * 13 + 1);
    mem.Write(DATA, pat.data(), 4096);
    Sqe(s, 0x01, 10, 1, DATA, 0, 300, 0, 7); h.Io(s, c);
    CHECK(CqeSc(c) == 0, "nvme: IO write status");
    std::vector<uint8_t> zero(4096, 0);
    mem.Write(DATA, zero.data(), 4096);
    Sqe(s, 0x02, 11, 1, DATA, 0, 300, 0, 7); h.Io(s, c);
    std::vector<uint8_t> back(4096);
    mem.Read(DATA, back.data(), 4096);
    CHECK(CqeSc(c) == 0 && back == pat, "nvme: IO write/read round-trip PRP1");

    // Large read 32 sectors (16KB) via PRP list: write first with list too
    std::vector<uint8_t> big(16384);
    for (size_t i = 0; i < big.size(); ++i) big[i] = (uint8_t)(i >> 4);
    const uint64_t P1 = 0x240000, P2 = 0x241000, P3 = 0x242000, P4 = 0x243000;
    mem.Write(P1, big.data(), 4096); mem.Write(P2, big.data() + 4096, 4096);
    mem.Write(P3, big.data() + 8192, 4096); mem.Write(P4, big.data() + 12288, 4096);
    Wr64(mem, LIST, P2); Wr64(mem, LIST + 8, P3); Wr64(mem, LIST + 16, P4);
    Sqe(s, 0x01, 12, 1, P1, LIST, 1000, 0, 31); h.Io(s, c);
    CHECK(CqeSc(c) == 0, "nvme: IO write 16KB PRP list");
    mem.Write(P1, zero.data(), 4096); mem.Write(P2, zero.data(), 4096);
    mem.Write(P3, zero.data(), 4096); mem.Write(P4, zero.data(), 4096);
    Sqe(s, 0x02, 13, 1, P1, LIST, 1000, 0, 31); h.Io(s, c);
    std::vector<uint8_t> bigback(16384);
    mem.Read(P1, bigback.data(), 4096); mem.Read(P2, bigback.data() + 4096, 4096);
    mem.Read(P3, bigback.data() + 8192, 4096); mem.Read(P4, bigback.data() + 12288, 4096);
    CHECK(CqeSc(c) == 0 && bigback == big, "nvme: IO read 16KB PRP list data");

    Sqe(s, 0x00, 14, 1, 0, 0); h.Io(s, c); // Flush
    CHECK(CqeSc(c) == 0, "nvme: flush");
    Sqe(s, 0x08, 15, 1, 0, 0, 300, 0, 7); h.Io(s, c); // Write Zeroes
    Sqe(s, 0x02, 16, 1, DATA, 0, 300, 0, 7); h.Io(s, c);
    mem.Read(DATA, back.data(), 4096);
    CHECK(back == zero, "nvme: write zeroes then read zeros");

    // Dataset Management deallocate
    Wr32(mem, DATA, 0); Wr32(mem, DATA + 4, 8); Wr64(mem, DATA + 8, 1000);
    Sqe(s, 0x09, 17, 1, DATA, 0, 0, 1u << 2); h.Io(s, c);
    CHECK(CqeSc(c) == 0, "nvme: dataset management deallocate");

    Sqe(s, 0x02, 18, 1, DATA, 0, 0xFFFFFF, 0, 0); h.Io(s, c); // out of range
    CHECK(CqeSc(c) == 0x80, "nvme: LBA out of range SC=0x80");
    Sqe(s, 0x02, 19, 9, DATA, 0, 0, 0, 0); h.Io(s, c); // bad NSID
    CHECK(CqeSc(c) != 0, "nvme: invalid NSID rejected");

    // IRQ: submit without consuming CQ head
    {
        uint32_t s2[16];
        Sqe(s2, 0x00, 20, 1, 0, 0);
        h.Submit(h.iosq, h.io_tail, NvmeHarness::kIoSize, 0x1000 + 2 * 4, s2);
        CHECK(irq.level[11], "nvme: IRQ asserted on IO completion");
        uint32_t c2[4]; h.Cqe(h.iocq, h.io_cq, NvmeHarness::kIoSize, c2);
        nv.Write(0x1000 + 3 * 4, 4, (uint32_t)h.io_cq);
        CHECK(!irq.level[11], "nvme: IRQ cleared after CQ head doorbell");
    }

    Sqe(s, 0x00, 21, 0, 0, 0, 1); h.Admin(s, c); // Delete IO SQ
    CHECK(CqeSc(c) == 0, "nvme: delete IO SQ");
    Sqe(s, 0x04, 22, 0, 0, 0, 1); h.Admin(s, c); // Delete IO CQ
    CHECK(CqeSc(c) == 0, "nvme: delete IO CQ");
    CHECK(nv.CommandsExecuted() >= 15, "nvme: command counter");

    // CoW isolation through NVMe: base hash must not change
    auto base = dir / "nvme-cow.raw";
    noware::blk::CreateDisk(W(base), noware::blk::DiskFormat::Raw, 8ull << 20, false, &err);
    uint64_t before = HashFile(base);
    auto basedisk = noware::blk::OpenDisk(W(base), true, noware::blk::DiskFormat::Raw, &err);
    auto cow = noware::blk::OpenCowOverlay(std::move(basedisk), L"", 65536, &err);
    NvmeController nv2(mem, irq, 11, std::move(cow));
    nv2.Write(0x24, 4, (15u << 16) | 15u);
    nv2.Write(0x28, 4, (uint32_t)ASQ); nv2.Write(0x30, 4, (uint32_t)ACQ);
    nv2.Write(0x14, 4, (6u << 16) | (4u << 20) | 1u);
    NvmeHarness h2{mem, nv2, ASQ, ACQ, IOSQ, IOCQ};
    Sqe(s, 0x05, 1, 0, IOCQ, 0, 1 | (15u << 16), 3); h2.Admin(s, c);
    Sqe(s, 0x01, 2, 0, IOSQ, 0, 1 | (15u << 16), 1 | (1u << 16)); h2.Admin(s, c);
    mem.Write(DATA, pat.data(), 4096);
    Sqe(s, 0x01, 3, 1, DATA, 0, 10, 0, 7); h2.Io(s, c);
    CHECK(CqeSc(c) == 0, "nvme: CoW write succeeds");
    CHECK(HashFile(base) == before, "nvme: CoW base image hash unchanged");
}

// ------------------------------------------------------------------ e1000
static void TestE1000() {
    std::printf("-- e1000 --\n");
    GuestMemory mem; mem.Allocate(32ull << 20);
    FakeIrq irq;
    std::array<uint8_t, 6> mac = {0x52, 0x54, 0x00, 0x4E, 0x57, 0x02};
    std::vector<uint8_t> captured;
    E1000Nic nic(mem, irq, 13, mac,
        [&](const uint8_t* f, size_t len, std::vector<uint8_t>& reply) {
            captured.assign(f, f + len);
            // Reply: unicast back to guest MAC
            reply.assign(60, 0);
            std::memcpy(reply.data(), mac.data(), 6);
            uint8_t gw[6] = {0x52, 0x55, 0x0A, 0x00, 0x02, 0x02};
            std::memcpy(reply.data() + 6, gw, 6);
            reply[12] = 0x08; reply[13] = 0x06;
            return true;
        });
    CHECK(nic.ConfigRead(0x00, 2) == 0x8086 && nic.ConfigRead(0x02, 2) == 0x100E,
          "e1000: PCI 8086:100E");
    CHECK(nic.ConfigRead(0x0B, 1) == 0x02, "e1000: class 020000");
    CHECK((nic.Read(0x08, 4) & 2) != 0, "e1000: STATUS link up");
    CHECK(nic.Read(0x5400, 4) == 0x4E005452u, "e1000: RAL0 = MAC low");
    CHECK((nic.Read(0x5404, 4) & 0x8000FFFFu) == (0x80000000u | 0x0257u),
          "e1000: RAH0 = MAC high + AV");

    // EEPROM MAC + checksum
    nic.Write(0x14, 4, 1 | (0 << 8));
    uint32_t eerd = (uint32_t)nic.Read(0x14, 4);
    CHECK((eerd & 0x10) && ((eerd >> 16) & 0xFFFF) == 0x5452, "e1000: EERD MAC word0 done");
    uint32_t sum = 0;
    for (int a = 0; a <= 0x0D; ++a) {
        nic.Write(0x14, 4, 1 | ((uint32_t)a << 8));
        sum += (uint32_t)(nic.Read(0x14, 4) >> 16) & 0xFFFF;
    }
    CHECK((sum & 0xFFFF) == 0xBABA, "e1000: EEPROM checksum 0xBABA");

    // MDIC PHY BMSR link
    nic.Write(0x20, 4, (2u << 26) | (1u << 21) | (1u << 16));
    uint32_t mdic = (uint32_t)nic.Read(0x20, 4);
    CHECK((mdic & (1u << 28)) && (mdic & 4), "e1000: MDIC BMSR ready+link");

    // RX ring: 8 descriptors, buffers 2048
    const uint64_t RXR = 0x300000, RXB = 0x301000, TXR = 0x310000, TXB = 0x311000;
    for (int i = 0; i < 8; ++i) Wr64(mem, RXR + i * 16, RXB + i * 2048);
    nic.Write(0x2800, 4, (uint32_t)RXR); nic.Write(0x2804, 4, 0);
    nic.Write(0x2808, 4, 8 * 16);
    nic.Write(0x2810, 4, 0); nic.Write(0x2818, 4, 7);
    nic.Write(0xD0, 4, 0xFFFFFFFFu); // IMS all
    nic.Write(0x100, 4, (1u << 1) | (1u << 15)); // RCTL EN|BAM

    std::vector<uint8_t> frame(60, 0xAB);
    std::memcpy(frame.data(), mac.data(), 6);
    CHECK(nic.InjectRx(frame.data(), frame.size()), "e1000: RX unicast accepted");
    CHECK(Rd16(mem, RXR + 8) == 60 && (Rd8(mem, RXR + 12) & 3) == 3,
          "e1000: RX desc len + DD|EOP");
    CHECK(Rd8(mem, RXB + 20) == 0xAB, "e1000: RX payload in guest buffer");
    CHECK(nic.Read(0x2810, 4) == 1, "e1000: RDH advanced");
    CHECK(irq.level[13], "e1000: IRQ on RX (IMS set)");
    uint32_t icr = (uint32_t)nic.Read(0xC0, 4);
    CHECK((icr & (1u << 7)) != 0, "e1000: ICR RXT0");
    CHECK(!irq.level[13], "e1000: ICR read clears IRQ");

    std::vector<uint8_t> foreign(60, 0);
    uint8_t other[6] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55};
    std::memcpy(foreign.data(), other, 6);
    CHECK(!nic.InjectRx(foreign.data(), foreign.size()), "e1000: foreign unicast filtered");
    std::vector<uint8_t> bcast(60, 0);
    std::memset(bcast.data(), 0xFF, 6);
    CHECK(nic.InjectRx(bcast.data(), bcast.size()), "e1000: broadcast accepted with BAM");
    nic.Read(0xC0, 4);

    // TX one frame; backend reply lands in RX ring
    std::vector<uint8_t> tx(64, 0xCD);
    std::memset(tx.data(), 0xFF, 6);
    std::memcpy(tx.data() + 6, mac.data(), 6);
    mem.Write(TXB, tx.data(), tx.size());
    Wr64(mem, TXR, TXB);
    Wr32(mem, TXR + 8, (uint32_t)tx.size() | ((1u | 2u | 8u) << 24)); // len + cmd EOP|IFCS|RS
    Wr32(mem, TXR + 12, 0);
    nic.Write(0x3800, 4, (uint32_t)TXR); nic.Write(0x3804, 4, 0);
    nic.Write(0x3808, 4, 8 * 16);
    nic.Write(0x3810, 4, 0);
    nic.Write(0x400, 4, (1u << 1) | (1u << 3)); // TCTL EN|PSP
    uint32_t rdh_before = (uint32_t)nic.Read(0x2810, 4);
    nic.Write(0x3818, 4, 1); // TDT
    CHECK(captured == tx, "e1000: TX frame reached backend intact");
    CHECK(nic.Read(0x3810, 4) == 1, "e1000: TDH advanced");
    CHECK((Rd8(mem, TXR + 12) & 1) != 0, "e1000: TX desc DD writeback");
    CHECK(nic.Read(0x2810, 4) == rdh_before + 1, "e1000: backend reply delivered to RX");
    icr = (uint32_t)nic.Read(0xC0, 4);
    CHECK((icr & 1) != 0, "e1000: ICR TXDW");

    // No backend: dropped + counted, not faked
    E1000Nic nic2(mem, irq, 13, mac, nullptr);
    Wr64(mem, TXR, TXB);
    Wr32(mem, TXR + 8, 60 | ((1u | 8u) << 24));
    Wr32(mem, TXR + 12, 0);
    nic2.Write(0x3800, 4, (uint32_t)TXR); nic2.Write(0x3808, 4, 8 * 16);
    nic2.Write(0x400, 4, 2);
    nic2.Write(0x3818, 4, 1);
    CHECK(nic2.TxDroppedNoBackend() == 1, "e1000: no-backend TX dropped+counted");

    // Reset retains MAC, clears RCTL, link stays up
    nic.Write(0x00, 4, 1u << 26);
    CHECK(nic.Read(0x100, 4) == 0 && (nic.Read(0x08, 4) & 2) != 0 &&
          nic.Read(0x5400, 4) == 0x4E005452u, "e1000: reset clears RCTL, keeps MAC/link");
}

// ------------------------------------------------------------------ MSI-X
static void TestMsixNvme(const fs::path& dir) {
    std::printf("-- NVMe MSI-X --\n");
    GuestMemory mem; mem.Allocate(32ull << 20);
    FakeIrq irq;
    auto img = dir / "nvme-msix.raw";
    std::string err;
    noware::blk::CreateDisk(W(img), noware::blk::DiskFormat::Raw, 16ull << 20, false, &err);
    auto disk = noware::blk::OpenDisk(W(img), false, noware::blk::DiskFormat::Raw, &err);
    NvmeController nv(mem, irq, 11, std::move(disk));

    int cap = FindMsixCap(nv);
    CHECK(cap >= 0x40, "nvme-msix: capability walk finds MSI-X (0x11)");
    CHECK((nv.ConfigRead((uint16_t)(cap + 2), 2) & 0x7FF) == 4,
          "nvme-msix: table size field = 5 vectors - 1");
    CHECK(nv.ConfigRead((uint16_t)(cap + 4), 4) == 0x2000,
          "nvme-msix: table offset 0x2000 BIR 0");
    CHECK(nv.ConfigRead((uint16_t)(cap + 8), 4) == 0x2100,
          "nvme-msix: PBA offset 0x2100 BIR 0");

    const uint64_t ASQ = 0x200000, ACQ = 0x201000, IOSQ = 0x202000, IOCQ = 0x203000;
    nv.Write(0x24, 4, (15u << 16) | 15u);
    nv.Write(0x28, 4, (uint32_t)ASQ); nv.Write(0x30, 4, (uint32_t)ACQ);
    nv.Write(0x14, 4, (6u << 16) | (4u << 20) | 1u);
    NvmeHarness h{mem, nv, ASQ, ACQ, IOSQ, IOCQ};
    uint32_t s[16], c[4];
    Sqe(s, 0x05, 1, 0, IOCQ, 0, 1 | (15u << 16), 1 | 2 | (1u << 16)); h.Admin(s, c);
    Sqe(s, 0x01, 2, 0, IOSQ, 0, 1 | (15u << 16), 1 | (1u << 16)); h.Admin(s, c);

    // INTx fallback while MSI-X disabled: admin completion asserts line.
    Sqe(s, 0x06, 3, 0, 0x210000, 0, 1);
    h.Submit(h.asq, h.a_tail, NvmeHarness::kAdminSize, 0x1000, s);
    CHECK(irq.level[11] && irq.msi_count == 0,
          "nvme-msix: INTx fallback when MSI-X disabled");
    h.Cqe(h.acq, h.a_cq, NvmeHarness::kAdminSize, c);
    nv.Write(0x1004, 4, (uint32_t)h.a_cq);
    CHECK(!irq.level[11], "nvme-msix: INTx cleared after CQ head doorbell");

    // Program admin vector 0 and IO vector 1, then enable MSI-X.
    ProgramMsixVector(nv, 0x2000, 0, 0xFEE00000ull, 0x40, false);
    ProgramMsixVector(nv, 0x2000, 1, 0xFEE00000ull, 0x41, false);
    CHECK(nv.Read(0x2000 + 16 + 8, 4) == 0x41, "nvme-msix: table entry readback");
    SetMsixControl(nv, cap, true, false);
    CHECK((nv.ConfigRead((uint16_t)(cap + 2), 2) & 0x8000) != 0,
          "nvme-msix: enable bit readback");
    CHECK(!irq.level[11], "nvme-msix: INTx deasserted in MSI-X mode");

    // Admin completion -> vector 0; IO completion -> vector 1 (IV).
    Sqe(s, 0x06, 4, 0, 0x210000, 0, 1); h.Admin(s, c);
    CHECK(irq.msi_count == 1 && irq.last_msi_addr == 0xFEE00000ull &&
          irq.last_msi_data == 0x40, "nvme-msix: admin completion raises vector 0");
    Sqe(s, 0x00, 5, 1, 0, 0); h.Io(s, c); // IO flush
    CHECK(irq.msi_count == 2 && irq.last_msi_addr == 0xFEE00000ull &&
          irq.last_msi_data == 0x41, "nvme-msix: IO completion raises IV vector 1");
    CHECK(!irq.level[11], "nvme-msix: no INTx alongside MSI-X");

    // Masked vector: completion sets PBA pending, unmask delivers.
    ProgramMsixVector(nv, 0x2000, 1, 0xFEE00000ull, 0x41, true);
    Sqe(s, 0x00, 6, 1, 0, 0); h.Io(s, c);
    CHECK(irq.msi_count == 2 && (nv.Read(0x2100, 4) & 2) != 0,
          "nvme-msix: masked vector sets PBA pending bit");
    nv.Write(0x2000 + 16 + 12, 4, 0); // unmask vector 1
    CHECK(irq.msi_count == 3 && irq.last_msi_data == 0x41 &&
          (nv.Read(0x2100, 4) & 2) == 0,
          "nvme-msix: unmask delivers pending, PBA cleared");

    // Function mask: same pending/deliver cycle at function level.
    SetMsixControl(nv, cap, true, true);
    Sqe(s, 0x00, 7, 1, 0, 0); h.Io(s, c);
    CHECK(irq.msi_count == 3 && (nv.Read(0x2100, 4) & 2) != 0,
          "nvme-msix: function mask sets PBA pending bit");
    SetMsixControl(nv, cap, true, false);
    CHECK(irq.msi_count == 4 && irq.last_msi_data == 0x41,
          "nvme-msix: function unmask delivers pending");

    // Disable: back to INTx fallback.
    SetMsixControl(nv, cap, false, false);
    Sqe(s, 0x00, 8, 1, 0, 0);
    h.Submit(h.iosq, h.io_tail, NvmeHarness::kIoSize, 0x1000 + 2 * 4, s);
    CHECK(irq.level[11] && irq.msi_count == 4,
          "nvme-msix: INTx fallback after MSI-X disabled");
    h.Cqe(h.iocq, h.io_cq, NvmeHarness::kIoSize, c);
    nv.Write(0x1000 + 3 * 4, 4, (uint32_t)h.io_cq);
    CHECK(!irq.level[11], "nvme-msix: INTx cleared after drain");
}

static void TestMsixAhci(const fs::path& dir) {
    std::printf("-- AHCI MSI-X --\n");
    GuestMemory mem; mem.Allocate(32ull << 20);
    FakeIrq irq;
    auto img = dir / "ahci-msix.raw";
    std::string err;
    noware::blk::CreateDisk(W(img), noware::blk::DiskFormat::Raw, 16ull << 20, false, &err);
    auto disk = noware::blk::OpenDisk(W(img), false, noware::blk::DiskFormat::Raw, &err);
    AhciController ahci(mem, irq, 11);
    ahci.AttachDisk(0, std::move(disk));

    int cap = FindMsixCap(ahci);
    CHECK(cap >= 0x40, "ahci-msix: capability walk finds MSI-X (0x11)");
    CHECK((ahci.ConfigRead((uint16_t)(cap + 2), 2) & 0x7FF) == 6,
          "ahci-msix: table size field = 7 vectors - 1");
    CHECK(ahci.ConfigRead((uint16_t)(cap + 4), 4) == (0x800 | 5),
          "ahci-msix: table offset 0x800 BIR 5");
    CHECK(ahci.ConfigRead((uint16_t)(cap + 8), 4) == (0x900 | 5),
          "ahci-msix: PBA offset 0x900 BIR 5");

    const uint64_t CLB = 0x100000, FB = 0x101000, CT = 0x102000, DATA = 0x110000;
    const uint64_t P0 = 0x100;
    ahci.Write(0x04, 4, (1u << 31) | 2);
    ahci.Write(P0 + 0x00, 4, (uint32_t)CLB);
    ahci.Write(P0 + 0x08, 4, (uint32_t)FB);
    ahci.Write(P0 + 0x14, 4, 0xFFFFFFFFu);
    ahci.Write(P0 + 0x18, 4, 0x11);
    auto identify = [&]() {
        uint8_t cfis[64]{}; cfis[0] = 0x27; cfis[1] = 0x80; cfis[2] = 0xEC;
        mem.Write(CT, cfis, 64);
        Wr64(mem, CT + 0x80, DATA); Wr32(mem, CT + 0x88, 0);
        Wr32(mem, CT + 0x8C, (512 - 1) | (1u << 31));
        Wr32(mem, CLB + 0, 5 | (1u << 16)); Wr32(mem, CLB + 4, 0);
        Wr32(mem, CLB + 8, (uint32_t)CT); Wr32(mem, CLB + 12, 0);
        ahci.Write(P0 + 0x38, 4, 1); // CI slot 0
    };
    auto clear_is = [&]() {
        ahci.Write(P0 + 0x10, 4, 0xFFFFFFFFu);
        ahci.Write(0x08, 4, 0xFFFFFFFFu);
    };

    identify();
    CHECK(irq.level[11] && irq.msi_count == 0,
          "ahci-msix: INTx fallback when MSI-X disabled");
    clear_is();
    CHECK(!irq.level[11], "ahci-msix: INTx cleared after IS W1C");

    // Port 0 completes on vector 1 (0 = global, 1..6 = ports).
    ProgramMsixVector(ahci, 0x800, 1, 0xFEE01000ull, 0x51, false);
    SetMsixControl(ahci, cap, true, false);
    identify();
    CHECK(irq.msi_count == 1 && irq.last_msi_addr == 0xFEE01000ull &&
          irq.last_msi_data == 0x51 && !irq.level[11],
          "ahci-msix: port 0 completion raises vector 1, no INTx");
    clear_is();

    ProgramMsixVector(ahci, 0x800, 1, 0xFEE01000ull, 0x51, true);
    identify();
    CHECK(irq.msi_count == 1 && (ahci.Read(0x900, 4) & 2) != 0,
          "ahci-msix: masked vector sets PBA pending bit");
    clear_is(); // pending bit survives IS clear, as on hardware
    ahci.Write(0x800 + 16 + 12, 4, 0); // unmask
    CHECK(irq.msi_count == 2 && irq.last_msi_data == 0x51 &&
          (ahci.Read(0x900, 4) & 2) == 0,
          "ahci-msix: unmask delivers pending, PBA cleared");

    SetMsixControl(ahci, cap, false, false);
    identify();
    CHECK(irq.level[11] && irq.msi_count == 2,
          "ahci-msix: INTx fallback after MSI-X disabled");
    clear_is();
}

static void TestMsixE1000() {
    std::printf("-- e1000 MSI-X --\n");
    GuestMemory mem; mem.Allocate(32ull << 20);
    FakeIrq irq;
    std::array<uint8_t, 6> mac = {0x52, 0x54, 0x00, 0x4E, 0x57, 0x02};
    E1000Nic nic(mem, irq, 13, mac, nullptr);

    int cap = FindMsixCap(nic);
    CHECK(cap >= 0x40, "e1000-msix: capability walk finds MSI-X (0x11)");
    CHECK((nic.ConfigRead((uint16_t)(cap + 2), 2) & 0x7FF) == 2,
          "e1000-msix: table size field = 3 vectors - 1");
    CHECK(nic.ConfigRead((uint16_t)(cap + 4), 4) == 0x10000,
          "e1000-msix: table offset 0x10000 BIR 0");
    CHECK(nic.ConfigRead((uint16_t)(cap + 8), 4) == 0x10100,
          "e1000-msix: PBA offset 0x10100 BIR 0");

    const uint64_t RXR = 0x300000, RXB = 0x301000, TXR = 0x310000, TXB = 0x311000;
    for (int i = 0; i < 16; ++i) Wr64(mem, RXR + i * 16, RXB + i * 2048);
    nic.Write(0x2800, 4, (uint32_t)RXR); nic.Write(0x2808, 4, 16 * 16);
    nic.Write(0x2810, 4, 0); nic.Write(0x2818, 4, 15);
    nic.Write(0xD0, 4, 0xFFFFFFFFu); // IMS all
    nic.Write(0x100, 4, (1u << 1) | (1u << 15)); // RCTL EN|BAM
    std::vector<uint8_t> frame(60, 0xAB);
    std::memcpy(frame.data(), mac.data(), 6);

    CHECK(nic.InjectRx(frame.data(), frame.size()) && irq.level[13] &&
          irq.msi_count == 0, "e1000-msix: INTx fallback when MSI-X disabled");
    nic.Read(0xC0, 4); // clear ICR
    CHECK(!irq.level[13], "e1000-msix: ICR read clears INTx");

    ProgramMsixVector(nic, 0x10000, 0, 0xFEE02000ull, 0x61, false); // RX
    ProgramMsixVector(nic, 0x10000, 1, 0xFEE02000ull, 0x62, false); // TX
    SetMsixControl(nic, cap, true, false);
    CHECK(nic.InjectRx(frame.data(), frame.size()) && irq.msi_count == 1 &&
          irq.last_msi_addr == 0xFEE02000ull && irq.last_msi_data == 0x61 &&
          !irq.level[13], "e1000-msix: RX cause raises vector 0, no INTx");
    nic.Read(0xC0, 4);

    std::vector<uint8_t> tx(64, 0xCD);
    std::memset(tx.data(), 0xFF, 6);
    std::memcpy(tx.data() + 6, mac.data(), 6);
    mem.Write(TXB, tx.data(), tx.size());
    Wr64(mem, TXR, TXB);
    Wr32(mem, TXR + 8, (uint32_t)tx.size() | ((1u | 8u) << 24));
    Wr32(mem, TXR + 12, 0);
    nic.Write(0x3800, 4, (uint32_t)TXR); nic.Write(0x3808, 4, 16 * 16);
    nic.Write(0x3810, 4, 0);
    nic.Write(0x400, 4, (1u << 1) | (1u << 3)); // TCTL EN|PSP
    nic.Write(0x3818, 4, 1); // TDT
    CHECK(irq.msi_count == 2 && irq.last_msi_data == 0x62,
          "e1000-msix: TX cause raises vector 1");
    nic.Read(0xC0, 4);

    ProgramMsixVector(nic, 0x10000, 0, 0xFEE02000ull, 0x61, true);
    CHECK(nic.InjectRx(frame.data(), frame.size()) && irq.msi_count == 2 &&
          (nic.Read(0x10100, 4) & 1) != 0,
          "e1000-msix: masked RX vector sets PBA pending bit");
    nic.Read(0xC0, 4);
    nic.Write(0x10000 + 12, 4, 0); // unmask vector 0
    CHECK(irq.msi_count == 3 && irq.last_msi_data == 0x61 &&
          (nic.Read(0x10100, 4) & 1) == 0,
          "e1000-msix: unmask delivers pending, PBA cleared");

    SetMsixControl(nic, cap, false, false);
    CHECK(nic.InjectRx(frame.data(), frame.size()) && irq.level[13] &&
          irq.msi_count == 3, "e1000-msix: INTx fallback after MSI-X disabled");
    nic.Read(0xC0, 4);
}

// ------------------------------------------------------------------ BAR64
static void TestNvmeBar64() {
    std::printf("-- NVMe BAR64 --\n");
    GuestMemory mem; mem.Allocate(16ull << 20);
    FakeIrq irq;
    NvmeController nv(mem, irq, 11);

    int callbacks = 0;
    int last_bar = -1;
    uint64_t last_addr = 0, last_size = 0;
    AddressSpace as;
    uint64_t registered = 0;
    nv.SetBarMapCallback([&](int bar, uint64_t addr, uint64_t size, bool is_io) {
        callbacks++;
        last_bar = bar; last_addr = addr; last_size = size;
        if (registered) as.Unregister(registered);
        if (!is_io && as.Register(addr, size, &nv)) registered = addr;
    });

    nv.ConfigWrite(0x10, 4, 0xFFFFFFFFu); // BAR0 sizing probe
    CHECK(nv.ConfigRead(0x10, 4) == 0xFFFFC004u,
          "nvme-bar64: BAR0 probe mask = 16KB mask | 64-bit type bits");
    nv.ConfigWrite(0x14, 4, 0xFFFFFFFFu); // BAR1 (upper) sizing probe
    CHECK(nv.ConfigRead(0x14, 4) == 0xFFFFFFFFu,
          "nvme-bar64: BAR1 probe mask all-ones (16KB BAR)");
    CHECK(callbacks == 0, "nvme-bar64: sizing probes do not map the BAR");

    // Place BAR0 above 4 GiB: upper dword first, then low.
    nv.ConfigWrite(0x14, 4, 0x00000002u);
    nv.ConfigWrite(0x10, 4, 0xE0000000u);
    CHECK(last_bar == 0 && last_addr == 0x2E0000000ull && last_size == 0x4000,
          "nvme-bar64: OnBarMapped gets full 64-bit address >4GB");
    CHECK(nv.ConfigRead(0x10, 4) == 0xE0000004u &&
          nv.ConfigRead(0x14, 4) == 0x00000002u,
          "nvme-bar64: config readback low|type and upper");

    uint64_t val = 0;
    CHECK(as.Read(0x2E0000000ull + 0x08, 4, val) && val == 0x00010400,
          "nvme-bar64: VS read decodes at >4GB BAR address");
    CHECK(as.Read(0x2E0000000ull + 0x00, 4, val) && (val & 0xFFFF) == 1023,
          "nvme-bar64: CAP read decodes at >4GB BAR address");
    CHECK(as.Write(0x2E0000000ull + 0x1000, 4, 0),
          "nvme-bar64: doorbell write decodes at BAR+0x1000");

    // Rewriting the low dword preserves the high half.
    nv.ConfigWrite(0x10, 4, 0xD0000000u);
    CHECK(last_addr == 0x2D0000000ull,
          "nvme-bar64: low rewrite preserves upper dword");
    CHECK(as.Read(0x2D0000000ull + 0x08, 4, val) && val == 0x00010400,
          "nvme-bar64: decode follows relocated BAR");
    CHECK(!as.Read(0x2E0000000ull + 0x08, 4, val),
          "nvme-bar64: old BAR address no longer decodes");
}

// -------------------------------------------------------------- boot proof
static void TestBootProof() {
    std::printf("-- boot proof --\n");
    BootProofResult r = RunBootProof();
    std::printf("%s\n", r.json.c_str());
    CHECK(r.bios_boot_sector_executed, "boot: BIOS boot sector executed on soft-x86");
    CHECK(r.bios_int10_marker, "boot: BIOS INT10h marker on VGA text");
    CHECK(r.bios_int13_sector_read, "boot: BIOS INT13h marker sector read+verified");
    CHECK(r.uefi_pe_valid, "boot: UEFI PE32+ EFI app structure valid");
    CHECK(r.uefi_entry_marker_simulated, "boot: UEFI entry serial marker (simulated)");
    CHECK(r.ahci_disk_read, "boot: AHCI marker sector read");
    CHECK(r.nvme_disk_read, "boot: NVMe marker sector read");
    CHECK(r.e1000_link_up, "boot: e1000 link up");
    CHECK(r.e1000_loopback, "boot: e1000 TX/RX loopback frame");
    CHECK(r.all_passed, "boot: all checks passed");
    CHECK(r.json.find("synthetic guest only") != std::string::npos &&
          r.json.find("not Windows/Linux") != std::string::npos,
          "boot: JSON states synthetic guest only, not Windows/Linux");
    CHECK(r.json.find("NOWARE BIOS BOOT") != std::string::npos &&
          r.json.find("NOWARE UEFI BOOT") != std::string::npos &&
          r.json.find("\"all_passed\": true") != std::string::npos,
          "boot: JSON carries markers and verdict");
    CHECK(r.json.find("simulated") != std::string::npos &&
          r.json.find("executed on soft-x86") != std::string::npos,
          "boot: JSON distinguishes executed vs simulated");
}

static void TestStabilityFixes(const fs::path& dir) {
    std::printf("-- stability regressions --\n");
    // 1. AddressSpace::Clear() removes all registered devices (VM Reset UAF guard)
    {
        GuestMemory mem; mem.Allocate(1ull << 20);
        FakeIrq irq;
        NvmeController nv(mem, irq, 11, nullptr);
        AddressSpace as;
        as.Register(0xFE000000ull, 0x4000, &nv);
        uint64_t val = 0;
        CHECK(as.Read(0xFE000008ull, 4, val) && val == 0x00010400,
              "stability: AddressSpace reads registered device");
        as.Clear();
        CHECK(!as.Read(0xFE000008ull, 4, val),
              "stability: AddressSpace::Clear removes all regions");
    }

    // 2. CoW Write() uint64 overflow rejection
    {
        auto base_img = dir / "cow-base.raw";
        std::string err;
        noware::blk::CreateDisk(W(base_img), noware::blk::DiskFormat::Raw, 1ull << 20, false, &err);
        auto base = noware::blk::OpenDisk(W(base_img), true, noware::blk::DiskFormat::Raw, &err);
        auto cow = noware::blk::OpenCowOverlay(std::move(base), L"", 65536, &err);
        CHECK(cow != nullptr, "stability: ephemeral CoW opens");
        uint8_t buf[64]{};
        CHECK(cow && !cow->Write(UINT64_MAX - 16, buf, sizeof(buf), &err),
              "stability: CoW rejects uint64 offset+length overflow");
    }

    // 3. CoW corrupt persistent header rejection (cluster_size == 0 and non-power-of-two)
    {
        auto base_img = dir / "cow-base2.raw";
        std::string err;
        noware::blk::CreateDisk(W(base_img), noware::blk::DiskFormat::Raw, 1ull << 20, false, &err);

        auto write_bad_hdr = [](const fs::path& p, uint32_t bad_cluster) {
            uint8_t hdr[24]{};
            uint64_t magic = 0x31574F43574EULL; // "NWCOW1\0\0"
            uint64_t vsz = 1ull << 20;
            std::memcpy(hdr + 0, &magic, 8);
            std::memcpy(hdr + 8, &bad_cluster, 4);
            std::memcpy(hdr + 16, &vsz, 8);
            std::ofstream f(p, std::ios::binary | std::ios::trunc);
            f.write(reinterpret_cast<const char*>(hdr), sizeof(hdr));
        };

        auto bad0 = dir / "bad-cluster-0.nwdiff";
        write_bad_hdr(bad0, 0);
        auto base1 = noware::blk::OpenDisk(W(base_img), true, noware::blk::DiskFormat::Raw, &err);
        auto cow1 = noware::blk::OpenCowOverlay(std::move(base1), W(bad0), 65536, &err);
        CHECK(cow1 == nullptr, "stability: CoW rejects zero cluster_size header");

        auto bad5k = dir / "bad-cluster-5000.nwdiff";
        write_bad_hdr(bad5k, 5000);
        auto base2 = noware::blk::OpenDisk(W(base_img), true, noware::blk::DiskFormat::Raw, &err);
        auto cow2 = noware::blk::OpenCowOverlay(std::move(base2), W(bad5k), 65536, &err);
        CHECK(cow2 == nullptr, "stability: CoW rejects non-power-of-two cluster_size header");
    }
}

// ------------------------------------------------------------------ VirtIO-GPU 3D & VirGL
static void TestVirtioGpu3d() {
    std::printf("-- virtio-gpu 3D / VirGL --\n");
    GuestMemory mem;
    CHECK(mem.Allocate(4ull << 20), "vgpu: allocate guest RAM");
    FakeIrq irq;
    noware::gpu::FramebufferHub fb;

    // 1. Primary (0x00) vs UEFI secondary 3D controller (0x02) PCI subclass
    {
        VirtioGpuDevice primary_gpu(mem, fb, irq, 10, false);
        VirtioGpuDevice uefi_3d_gpu(mem, fb, irq, 10, true);
        CHECK(primary_gpu.ClassCode() == 0x03 && primary_gpu.SubClass() == 0x00,
              "vgpu: primary display uses PCI subclass 0x00 (VGA)");
        CHECK(uefi_3d_gpu.ClassCode() == 0x03 && uefi_3d_gpu.SubClass() == 0x02,
              "vgpu: UEFI 3D accelerator uses PCI subclass 0x02 (3D controller)");
    }

    VirtioGpuDevice gpu(mem, fb, irq, 10, false);

    // Configure split virtqueue 0 in guest RAM
    const uint64_t DESC  = 0x10000;
    const uint64_t AVAIL = 0x12000;
    const uint64_t USED  = 0x14000;
    const uint64_t REQ   = 0x20000;
    const uint64_t RESP  = 0x30000;
    const uint64_t BACK1 = 0x40000;
    const uint64_t BACK2 = 0x50000;

    gpu.Write(0x16, 2, 0); // queue_sel = 0
    gpu.Write(0x18, 2, 16); // queue_size = 16
    gpu.Write(0x20, 4, (uint32_t)DESC);  gpu.Write(0x24, 4, 0);
    gpu.Write(0x28, 4, (uint32_t)AVAIL); gpu.Write(0x2C, 4, 0);
    gpu.Write(0x30, 4, (uint32_t)USED);  gpu.Write(0x34, 4, 0);
    gpu.Write(0x1C, 2, 1); // queue_ready = 1

    uint16_t avail_idx = 0;
    auto submit = [&](const std::vector<uint8_t>& req_bytes, std::vector<uint8_t>& resp_bytes, size_t resp_cap = 1024) {
        mem.Write(REQ, req_bytes.data(), req_bytes.size());
        std::vector<uint8_t> zeros(resp_cap, 0);
        mem.Write(RESP, zeros.data(), resp_cap);

        // Desc 0: readable request, NEXT flag = 1
        Wr64(mem, DESC + 0, REQ);
        Wr32(mem, DESC + 8, (uint32_t)req_bytes.size());
        Wr16(mem, DESC + 12, 1); // NEXT
        Wr16(mem, DESC + 14, 1); // next = 1
        // Desc 1: writable response, WRITE flag = 2
        Wr64(mem, DESC + 16, RESP);
        Wr32(mem, DESC + 24, (uint32_t)resp_cap);
        Wr16(mem, DESC + 28, 2); // WRITE
        Wr16(mem, DESC + 30, 0);

        Wr16(mem, AVAIL + 4 + (avail_idx % 16) * 2, 0);
        avail_idx++;
        Wr16(mem, AVAIL + 2, avail_idx);
        gpu.Write(0x1000, 2, 0); // notify queue 0

        resp_bytes.resize(resp_cap);
        mem.Read(RESP, resp_bytes.data(), resp_cap);
    };

    auto push_u32 = [](std::vector<uint8_t>& b, uint32_t v) {
        size_t o = b.size(); b.resize(o + 4); std::memcpy(b.data() + o, &v, 4);
    };
    auto push_u64 = [](std::vector<uint8_t>& b, uint64_t v) {
        size_t o = b.size(); b.resize(o + 8); std::memcpy(b.data() + o, &v, 8);
    };
    auto push_hdr = [&](std::vector<uint8_t>& b, uint32_t type, uint32_t ctx_id = 0) {
        push_u32(b, type); push_u32(b, 0); push_u64(b, 42); push_u32(b, ctx_id); push_u32(b, 0);
    };

    std::vector<uint8_t> req, resp;

    // 2. GET_CAPSET returns populated VirGL v2 capabilities
    req.clear(); push_hdr(req, 0x0109 /* GET_CAPSET */); push_u32(req, 1); push_u32(req, 2);
    submit(req, resp);
    uint32_t resp_type = 0, max_ver = 0, glsl = 0, max_tex2d = 0;
    std::memcpy(&resp_type, resp.data(), 4);
    std::memcpy(&max_ver, resp.data() + 24, 4);
    std::memcpy(&glsl, resp.data() + 24 + 6 * 4, 4);
    std::memcpy(&max_tex2d, resp.data() + 24 + 17 * 4, 4);
    CHECK(resp_type == 0x1103 && max_ver == 2 && glsl >= 330 && max_tex2d >= 4096,
          "vgpu: GET_CAPSET returns populated VirGL v2 caps (GLSL 330, 4K textures)");

    // 3. CTX_CREATE (ctx 1) + RESOURCE_CREATE_3D (res 1 & res 2, 16x16)
    req.clear(); push_hdr(req, 0x0200 /* CTX_CREATE */, 1); push_u32(req, 4); push_u32(req, 0);
    req.insert(req.end(), {'t','e','s','t'});
    submit(req, resp);

    auto create_3d = [&](uint32_t rid) {
        req.clear(); push_hdr(req, 0x0204 /* RESOURCE_CREATE_3D */, 1);
        push_u32(req, rid); push_u32(req, 2); push_u32(req, 1); push_u32(req, 1);
        push_u32(req, 16); push_u32(req, 16); push_u32(req, 1);
        submit(req, resp);
    };
    create_3d(1);
    create_3d(2);

    // Attach backing to res 1 & res 2
    auto attach_backing = [&](uint32_t rid, uint64_t gpa) {
        req.clear(); push_hdr(req, 0x0106 /* ATTACH_BACKING */);
        push_u32(req, rid); push_u32(req, 1);
        push_u64(req, gpa); push_u32(req, 16 * 16 * 4); push_u32(req, 0);
        submit(req, resp);
    };
    std::vector<uint32_t> blue_pixels(16 * 16, 0xFF0000FFu);
    mem.Write(BACK2, blue_pixels.data(), blue_pixels.size() * 4);
    attach_backing(1, BACK1);
    attach_backing(2, BACK2);

    // Upload blue pixels to res 2 via TRANSFER_TO_HOST_3D
    req.clear(); push_hdr(req, 0x0205 /* TRANSFER_TO_HOST_3D */, 1);
    push_u32(req, 0); push_u32(req, 0); push_u32(req, 0); push_u32(req, 16); push_u32(req, 16); push_u32(req, 1);
    push_u64(req, 0); push_u32(req, 2); push_u32(req, 0); push_u32(req, 0); push_u32(req, 0);
    submit(req, resp);

    // 4. SUBMIT_3D: CREATE_OBJECT(surface 10 -> res 1), SET_FRAMEBUFFER_STATE, CLEAR(red), RESOURCE_COPY_REGION(1 -> 2, 8x8)
    std::vector<uint32_t> virgl;
    auto pkt = [](uint32_t len, uint32_t obj, uint32_t cmd) { return (len << 16) | (obj << 8) | cmd; };
    // CREATE_OBJECT(SURFACE): handle=10, res_id=1
    virgl.push_back(pkt(2, 7 /* VIRGL_OBJECT_SURFACE */, 1 /* CREATE_OBJECT */));
    virgl.push_back(10); virgl.push_back(1);
    // SET_FRAMEBUFFER_STATE: nr_cbufs=1, zsbuf=0, cbuf[0]=10
    virgl.push_back(pkt(3, 0, 5 /* SET_FRAMEBUFFER_STATE */));
    virgl.push_back(1); virgl.push_back(0); virgl.push_back(10);
    // CLEAR: buffers=4 (color), rgba=(1.0, 0.0, 0.0, 1.0) -> BGRA 0xFFFF0000
    virgl.push_back(pkt(8, 0, 7 /* CLEAR */));
    virgl.push_back(4);
    float f1 = 1.0f, f0 = 0.0f;
    uint32_t u1 = 0, u0 = 0; std::memcpy(&u1, &f1, 4); std::memcpy(&u0, &f0, 4);
    virgl.push_back(u1); virgl.push_back(u0); virgl.push_back(u0); virgl.push_back(u1);
    virgl.push_back(0); virgl.push_back(0); virgl.push_back(0);
    // RESOURCE_COPY_REGION: dst=2 at (0,0), src=1 at (0,0), 8x8
    virgl.push_back(pkt(13, 0, 19 /* RESOURCE_COPY_REGION */));
    virgl.push_back(2); virgl.push_back(0); virgl.push_back(0); virgl.push_back(0); virgl.push_back(0);
    virgl.push_back(1); virgl.push_back(0); virgl.push_back(0); virgl.push_back(0); virgl.push_back(0);
    virgl.push_back(8); virgl.push_back(8); virgl.push_back(1);

    req.clear(); push_hdr(req, 0x0207 /* SUBMIT_3D */, 1);
    push_u32(req, (uint32_t)(virgl.size() * 4)); push_u32(req, 0);
    for (uint32_t w : virgl) push_u32(req, w);
    submit(req, resp);
    CHECK(gpu.Commands3dProcessed() == 4, "vgpu: SUBMIT_3D executed all 4 VirGL commands");

    // 5. TRANSFER_FROM_HOST_3D on res 2 and verify copied 8x8 red region vs blue background
    req.clear(); push_hdr(req, 0x0206 /* TRANSFER_FROM_HOST_3D */, 1);
    push_u32(req, 0); push_u32(req, 0); push_u32(req, 0); push_u32(req, 16); push_u32(req, 16); push_u32(req, 1);
    push_u64(req, 0); push_u32(req, 2); push_u32(req, 0); push_u32(req, 0); push_u32(req, 0);
    submit(req, resp);
    std::vector<uint32_t> readback(16 * 16, 0);
    mem.Read(BACK2, readback.data(), readback.size() * 4);
    CHECK(readback[0] == 0xFFFF0000u && readback[7 * 16 + 7] == 0xFFFF0000u,
          "vgpu: TRANSFER_FROM_HOST_3D reflects VirGL CLEAR + RESOURCE_COPY_REGION red pixels");
    CHECK(readback[15 * 16 + 15] == 0xFF0000FFu,
          "vgpu: pixels outside copy box retain original blue background");

    // 6. SET_SCANOUT + RESOURCE_FLUSH -> verify FramebufferHub snapshot
    req.clear(); push_hdr(req, 0x0103 /* SET_SCANOUT */);
    push_u32(req, 0); push_u32(req, 0); push_u32(req, 16); push_u32(req, 16);
    push_u32(req, 0); push_u32(req, 1);
    submit(req, resp);
    req.clear(); push_hdr(req, 0x0104 /* RESOURCE_FLUSH */);
    push_u32(req, 0); push_u32(req, 0); push_u32(req, 16); push_u32(req, 16);
    push_u32(req, 1); push_u32(req, 0);
    submit(req, resp);
    noware::gpu::DisplaySurface snap{};
    CHECK(fb.Snapshot(snap, 0) && snap.width == 16 && snap.height == 16 &&
          !snap.bgra_pixels.empty() && snap.bgra_pixels[0] == 0xFFFF0000u,
          "vgpu: RESOURCE_FLUSH presents cleared 3D surface to FramebufferHub");
    CHECK(gpu.FramesPresented() == 1, "vgpu: frame presentation counter incremented");

    // 7. VIRGL SET_VERTEX_BUFFERS + DRAW_VBO renders a green triangle into res 1
    create_3d(3); // vertex buffer resource (16x16x4 = 1024 bytes)
    const uint64_t BACK3 = 0x60000;
    struct TestVtx { float x, y, z, r, g, b; };
    TestVtx tri[3] = {
        { -0.9f, -0.9f, 0.0f, 0.0f, 1.0f, 0.0f },
        {  0.9f, -0.9f, 0.0f, 0.0f, 1.0f, 0.0f },
        {  0.0f,  0.9f, 0.0f, 0.0f, 1.0f, 0.0f },
    };
    mem.Write(BACK3, tri, sizeof(tri));
    attach_backing(3, BACK3);
    req.clear(); push_hdr(req, 0x0205 /* TRANSFER_TO_HOST_3D */, 1);
    push_u32(req, 0); push_u32(req, 0); push_u32(req, 0); push_u32(req, 16); push_u32(req, 16); push_u32(req, 1);
    push_u64(req, 0); push_u32(req, 3); push_u32(req, 0); push_u32(req, 0); push_u32(req, 0);
    submit(req, resp);

    virgl.clear();
    // SET_VERTEX_BUFFERS: stride=24, offset=0, res_id=3
    virgl.push_back(pkt(3, 0, 6 /* SET_VERTEX_BUFFERS */));
    virgl.push_back(sizeof(TestVtx)); virgl.push_back(0); virgl.push_back(3);
    // DRAW_VBO: start=0, count=3, mode=4 (TRIANGLES)
    virgl.push_back(pkt(3, 0, 8 /* DRAW_VBO */));
    virgl.push_back(0); virgl.push_back(3); virgl.push_back(4);
    req.clear(); push_hdr(req, 0x0207 /* SUBMIT_3D */, 1);
    push_u32(req, (uint32_t)(virgl.size() * 4)); push_u32(req, 0);
    for (uint32_t w : virgl) push_u32(req, w);
    submit(req, resp);

    req.clear(); push_hdr(req, 0x0104 /* RESOURCE_FLUSH */);
    push_u32(req, 0); push_u32(req, 0); push_u32(req, 16); push_u32(req, 16);
    push_u32(req, 1); push_u32(req, 0);
    submit(req, resp);
    noware::gpu::DisplaySurface snap2{};
    CHECK(fb.Snapshot(snap2, snap.generation) && snap2.bgra_pixels[8 * 16 + 8] == 0xFF00FF00u,
          "vgpu: VirGL DRAW_VBO rasterizes green 3D triangle into center of framebuffer");
}

// ------------------------------------------------------------------ Nested VT-x ABI & Config
static void TestNestedVtxAbi() {
    std::printf("-- nested VT-x ABI & config --\n");
    CHECK(NW_CAP_NESTED_VTX == (1ULL << 7), "nested: NW_CAP_NESTED_VTX bit 7 defined");
    CHECK(NW_VM_FLAG_NESTED_VTX == 1u, "nested: NW_VM_FLAG_NESTED_VTX bit 0 defined");
    CHECK(sizeof(nw_vm_config) == 16, "nested: nw_vm_config ABI struct is 16 bytes");

    noware::VmConfig cfg{};
    CHECK(!cfg.enable_nested_virt && cfg.vram_mb == 128 && cfg.enable_3d,
          "nested: VmConfig defaults (nested=false, vram=128MB, 3D=true)");

    struct DummyAccel : noware::accel::IVmAccel {
        noware::accel::AccelKind Kind() const override { return noware::accel::AccelKind::Auto; }
        const char* Name() const override { return "Dummy"; }
        nw_caps_info Caps() const override { return {}; }
        bool SetMemoryRegion(uint32_t, uint64_t, uint64_t, void*, uint32_t, std::string*) override { return true; }
        std::unique_ptr<noware::accel::IVcpu> CreateVcpu(uint32_t, std::string*) override { return nullptr; }
    };
    DummyAccel dummy;
    std::string err;
    CHECK(!dummy.SetNestedVirtualization(true, &err) && !err.empty(),
          "nested: default IVmAccel cleanly reports nested VT-x unsupported");
    CHECK(dummy.SetNestedVirtualization(false, &err),
          "nested: disabling nested VT-x on default IVmAccel succeeds");
}

int main() {
    std::printf("=== NoWare AHCI/NVMe/e1000/GPU/Nested device tests ===\n");
    fs::path dir = fs::temp_directory_path() / "noware-test-devices";
    fs::create_directories(dir);
    TestAhci(dir);
    TestNvme(dir);
    TestE1000();
    TestMsixNvme(dir);
    TestMsixAhci(dir);
    TestMsixE1000();
    TestNvmeBar64();
    TestBootProof();
    TestStabilityFixes(dir);
    TestVirtioGpu3d();
    TestNestedVtxAbi();
    std::printf("=== %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
