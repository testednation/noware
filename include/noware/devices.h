#pragma once

// Real PC-class device models: AHCI (SATA), NVMe, Intel e1000 (82540EM).
//
// These exist so live-hardware profiles present the same controller classes
// a bare-metal PC does — Windows inbox storahci / stornvme / e1g60x64 and
// Linux ahci / nvme / e1000 drivers bind to them, and a missing boot driver
// fails here exactly as it would on real hardware (see docs/devices.md).
//
// Portable C++20: no OS headers. DMA goes through GuestMemory, interrupts
// through IIrqSink: MSI-X (capability ID 0x11, see msix.h) when the guest
// enables it, level INTx otherwise — while MSI-X is enabled the INTx line
// is held deasserted, as the PCI spec requires. Register files are
// accessed via IIoDevice::Read/Write with BAR-relative offsets, same
// pattern as VirtioPciDevice; the MSI-X table/PBA windows inside each
// BAR are intercepted by the shared MsiXCapability.

#include "block.h"
#include "bus.h"
#include "msix.h"
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

namespace noware::vmm {

// Called when the guest programs a BAR so the machine can (re)register the
// MMIO/PIO window in its AddressSpace. Without it, BAR relocation by
// firmware/OS would leave the device unreachable (pre-existing limitation
// of the virtio devices, fixed here for the new ones).
using BarMapCallback = std::function<void(int bar_index, uint64_t addr, uint64_t size, bool is_io)>;

// ---------------------------------------------------------------- AHCI
// Intel ICH9-class AHCI HBA (8086:2922, class 010601), ABAR on BAR5.
// 6 ports; each port takes an ATA disk or ATAPI (ISO) device.
// MSI-X: 7 vectors in BAR5 (table 0x800, PBA 0x900; ports occupy
// 0x100..0x400). Vector 0 is the global/HBA vector, vectors 1..6 are
// per-port (port p completes on vector 1+p). BAR5 stays a 32-bit 4 KiB
// BAR, as on ICH9 hardware.
class AhciController final : public IPciDevice, public IIoDevice {
public:
    static constexpr int kPorts = 6;
    AhciController(GuestMemory& mem, IIrqSink& irq, uint32_t gsi);
    const char* Name() const override { return "AHCI-ICH9"; }
    uint16_t VendorId() const override { return 0x8086; }
    uint16_t DeviceId() const override { return 0x2922; }
    uint8_t  ClassCode() const override { return 0x01; }
    uint8_t  SubClass() const override { return 0x06; }
    uint8_t  ProgIf() const override { return 0x01; }

    void OnBarMapped(int bar_index, uint64_t addr, uint64_t size, bool is_io) override;
    void SetBarMapCallback(BarMapCallback cb) { bar_cb_ = std::move(cb); }

    // Attach a disk to a port (0..kPorts-1). ISO format => ATAPI device.
    bool AttachDisk(int port, std::unique_ptr<blk::IBlockDevice> disk);
    bool PortHasDisk(int port) const;

    uint64_t Read(uint64_t offset, uint32_t size) override;
    void Write(uint64_t offset, uint32_t size, uint64_t value) override;

    uint64_t CommandsExecuted() const { return cmds_done_; }
    MsiXCapability& Msix() { return msix_; }

private:
    struct Port {
        std::unique_ptr<blk::IBlockDevice> disk;
        bool atapi = false;
        uint32_t clb_lo = 0, clb_hi = 0, fb_lo = 0, fb_hi = 0;
        uint32_t is = 0, ie = 0, cmd = 0, sctl = 0, serr = 0;
        uint32_t sact = 0, ci = 0;
        bool msix_signalled = false; // MSI-X raised for current IS assertion
        uint8_t tfd_status = 0x40, tfd_error = 0; // DRDY
        uint8_t sense_key = 0, sense_asc = 0, sense_ascq = 0;
    };
    GuestMemory& mem_;
    IIrqSink& irq_;
    uint32_t gsi_;
    MsiXCapability msix_;
    BarMapCallback bar_cb_;
    std::mutex mtx_;
    uint32_t ghc_ = 0;        // AE/IE/HR
    uint32_t hba_is_ = 0;
    Port ports_[kPorts];
    uint64_t cmds_done_ = 0;

    void OnMsiXChanged() override;
    uint32_t PortRead(int p, uint32_t reg);
    void PortWrite(int p, uint32_t reg, uint32_t value);
    void ResetHba();
    void ResetPort(int p);
    void UpdateIrqLocked();
    void ExecuteSlot(int p, int slot);
    void CompleteCommand(int p, int slot, bool ok, uint8_t ata_status, uint8_t ata_error,
                         const uint8_t* fis_regs, uint32_t prdbc, bool ncq, bool pio_data);
};

// ---------------------------------------------------------------- NVMe
// QEMU-class NVMe controller (1B36:0010, class 010802), BAR0 MMIO,
// admin queue + up to 4 I/O queue pairs, 1 namespace, PRP DMA.
// BAR0 is a 64-bit 16 KiB BAR (BAR1 = upper dword), so firmware/OS may
// place it above 4 GiB. MSI-X: 5 vectors in BAR0 (table 0x2000, PBA
// 0x2100; doorbells at 0x1000). Vector 0 serves the admin CQ; each I/O
// CQ completes on the interrupt vector (IV) the guest programmed in
// Create I/O CQ (expected 1..4; an out-of-range IV delivers nothing
// while MSI-X is enabled).
class NvmeController final : public IPciDevice, public IIoDevice {
public:
    static constexpr int kMaxIoQueues = 4;
    NvmeController(GuestMemory& mem, IIrqSink& irq, uint32_t gsi,
                   std::unique_ptr<blk::IBlockDevice> disk = nullptr);
    const char* Name() const override { return "NVMe"; }
    uint16_t VendorId() const override { return 0x1B36; }
    uint16_t DeviceId() const override { return 0x0010; }
    uint8_t  ClassCode() const override { return 0x01; }
    uint8_t  SubClass() const override { return 0x08; }
    uint8_t  ProgIf() const override { return 0x02; }

    void OnBarMapped(int bar_index, uint64_t addr, uint64_t size, bool is_io) override;
    void SetBarMapCallback(BarMapCallback cb) { bar_cb_ = std::move(cb); }
    void AttachDisk(std::unique_ptr<blk::IBlockDevice> disk);

    uint64_t Read(uint64_t offset, uint32_t size) override;
    void Write(uint64_t offset, uint32_t size, uint64_t value) override;

    uint64_t CommandsExecuted() const { return cmds_done_; }
    MsiXCapability& Msix() { return msix_; }

private:
    struct Queue {
        bool exists = false;
        bool is_cq = false;
        uint16_t qid = 0;
        uint16_t size = 0;        // entries
        uint64_t addr = 0;        // guest physical base
        uint16_t head = 0;        // SQ: next to fetch; CQ: guest head (doorbell)
        uint16_t tail = 0;        // SQ: guest tail (doorbell); CQ: next to post
        uint8_t phase = 1;        // CQ phase bit
        uint16_t cqid = 0;        // SQ -> its CQ
        bool irq_enabled = true;  // CQ IEN
        uint16_t irq_vector = 0;
    };
    GuestMemory& mem_;
    IIrqSink& irq_;
    uint32_t gsi_;
    MsiXCapability msix_;
    BarMapCallback bar_cb_;
    std::mutex mtx_;
    std::unique_ptr<blk::IBlockDevice> disk_;
    uint32_t cc_ = 0;
    bool ready_ = false;
    uint32_t aqa_ = 0;
    uint64_t asq_ = 0, acq_ = 0;
    uint32_t int_mask_ = 0;       // INTMS state (1 = masked)
    Queue admin_sq_, admin_cq_;
    Queue io_sq_[kMaxIoQueues + 1]; // index by qid 1..4
    Queue io_cq_[kMaxIoQueues + 1];
    uint32_t features_[256]{};
    bool feature_set_[256]{};
    uint64_t cmds_done_ = 0;

    void OnMsiXChanged() override;
    void RaiseMsixForCqLocked(const Queue& cq);
    uint32_t PageSize() const;
    void SetEnabled(bool en);
    void ProcessSq(Queue& sq);
    void PostCqe(Queue& cq, uint32_t dw0, uint16_t sq_head, uint16_t sqid,
                 uint16_t cid, uint16_t status_field);
    void UpdateIrqLocked();
    // Returns status field (SCT<<9 | SC<<1 | DNR... stored pre-shifted as
    // the 15-bit field above phase); dw0 = command-specific result.
    uint16_t ExecAdmin(const uint32_t sqe[16], uint32_t& dw0);
    uint16_t ExecIo(const uint32_t sqe[16], uint32_t& dw0);
    bool DmaReadPrp(uint64_t prp1, uint64_t prp2, uint8_t* dst, size_t len);
    bool DmaWritePrp(uint64_t prp1, uint64_t prp2, const uint8_t* src, size_t len);
    bool PrpWalk(uint64_t prp1, uint64_t prp2, size_t len,
                 const std::function<bool(uint64_t gpa, size_t chunk, size_t done)>& fn);
    void BuildIdentifyController(uint8_t out[4096]);
    void BuildIdentifyNamespace(uint8_t out[4096]);
};

// ---------------------------------------------------------------- e1000
// Intel 82540EM (8086:100E, class 020000), BAR0 MMIO + BAR2 I/O,
// legacy RX/TX descriptor rings. TX frames go to a backend callback
// (SLIRP NAT in the VM; loopback in tests); replies / injected frames
// are delivered through the RX ring. No backend => frames are dropped
// and counted, never faked as delivered.
// MSI-X: 3 vectors in BAR0 (table 0x10000, PBA 0x10100, within the
// 128 KiB BAR): vector 0 = RX causes (RXT0/RXO), vector 1 = TX causes
// (TXDW/TXQE), vector 2 = other causes (link status etc.). BAR0 stays
// a 32-bit 128 KiB BAR and BAR2 a 32-bit I/O BAR, as before.
class E1000Nic final : public IPciDevice, public IIoDevice {
public:
    // Returns true and fills reply when the backend answers the frame.
    using TxBackend = std::function<bool(const uint8_t* frame, size_t len,
                                         std::vector<uint8_t>& reply)>;
    E1000Nic(GuestMemory& mem, IIrqSink& irq, uint32_t gsi,
             std::array<uint8_t, 6> mac, TxBackend backend = nullptr);
    const char* Name() const override { return "e1000-82540EM"; }
    uint16_t VendorId() const override { return 0x8086; }
    uint16_t DeviceId() const override { return 0x100E; }
    uint8_t  ClassCode() const override { return 0x02; }
    uint8_t  SubClass() const override { return 0x00; }
    uint8_t  ProgIf() const override { return 0x00; }

    void OnBarMapped(int bar_index, uint64_t addr, uint64_t size, bool is_io) override;
    void SetBarMapCallback(BarMapCallback cb) { bar_cb_ = std::move(cb); }
    void SetBackend(TxBackend backend) { backend_ = std::move(backend); }
    std::array<uint8_t, 6> Mac() const { return mac_; }

    // Deliver an inbound Ethernet frame to the guest RX ring.
    // False when RX is disabled, filtered out, or the ring is full.
    bool InjectRx(const uint8_t* frame, size_t len);

    uint64_t Read(uint64_t offset, uint32_t size) override;
    void Write(uint64_t offset, uint32_t size, uint64_t value) override;

    MsiXCapability& Msix() { return msix_; }
    uint64_t TxFrames() const { return tx_frames_; }
    uint64_t RxFrames() const { return rx_frames_; }
    uint64_t TxDroppedNoBackend() const { return tx_dropped_; }

private:
    GuestMemory& mem_;
    IIrqSink& irq_;
    uint32_t gsi_;
    MsiXCapability msix_;
    BarMapCallback bar_cb_;
    TxBackend backend_;
    std::array<uint8_t, 6> mac_;
    std::mutex mtx_;
    uint32_t ctrl_ = 0, status_ = 0, ctrl_ext_ = 0;
    uint32_t icr_ = 0, ims_ = 0;
    uint32_t rctl_ = 0, tctl_ = 0, tipg_ = 0;
    uint64_t rdba_ = 0, tdba_ = 0;
    uint32_t rdlen_ = 0, tdlen_ = 0;
    uint32_t rdh_ = 0, rdt_ = 0, tdh_ = 0, tdt_ = 0;
    uint32_t ioaddr_ = 0;
    uint32_t ral_[16]{}, rah_[16]{};
    uint32_t mta_[128]{};
    uint32_t regs_fallback_[0x1000]{}; // unhandled regs < 0x4000, dword-indexed
    uint64_t tx_frames_ = 0, rx_frames_ = 0, tx_dropped_ = 0;

    void OnMsiXChanged() override;
    void RaiseMsixForCauseLocked(uint32_t cause);
    void ResetLocked();
    void UpdateIrqLocked();
    void RaiseCauseLocked(uint32_t bits);
    uint32_t ReadRegLocked(uint32_t reg);
    void WriteRegLocked(uint32_t reg, uint32_t value);
    void ProcessTxLocked();
    bool InjectRxLocked(const uint8_t* frame, size_t len);
    uint16_t EepromWord(int addr) const;
};

} // namespace noware::vmm
