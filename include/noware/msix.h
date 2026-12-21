#pragma once

// PCI MSI-X capability (capability ID 0x11) shared by the AHCI, NVMe and
// e1000 device models.
//
// One instance per function. The capability structure lives in PCI config
// space at kConfigOffset, reachable through the capability pointer at
// config offset 0x34; the MSI-X table and Pending Bit Array (PBA) live in
// a BAR region chosen by the device (table/PBA offsets are BAR-relative).
// IPciDevice routes config writes to the Message Control register here and
// keeps the config-space copy in sync; the device routes BAR accesses that
// fall in the table/PBA windows to MmioRead/MmioWrite and calls Raise()
// from its completion paths.
//
// Delivery semantics (PCI Local Bus Spec, MSI-X):
//  - Raise() delivers TriggerMsi(addr, data) immediately when MSI-X is
//    enabled, the function mask is clear, and the vector is unmasked.
//    Otherwise the vector's PBA pending bit is set (this includes the
//    disabled case; devices normally use INTx while disabled and only
//    call Raise() when enabled, so no stale pending bit is created).
//  - Unmasking a vector, clearing the function mask, or setting Enable
//    delivers every pending vector that has become deliverable and
//    clears its pending bit.
//  - Table entries reset masked (vector-control bit 0 = 1), address/data
//    zero; Enable and Function Mask reset clear; PBA resets clear.
//  - The PBA is read-only to the guest; writes to it are ignored.
//
// Portable C++20, no OS headers. Thread-safe: all state is under an
// internal mutex, and the IRQ sink is invoked after that mutex is
// released (callers may hold their device mutex, exactly as they already
// do when driving the level INTx line through the same sink).

#include <cstdint>
#include <mutex>
#include <vector>

namespace noware::vmm {

class IIrqSink;

class MsiXCapability {
public:
    static constexpr uint8_t kCapId = 0x11;
    // Config-space offset of the capability structure. The standard
    // type-0 header ends at 0x40; none of the three device models use
    // config bytes at or above 0x40 for anything else.
    static constexpr uint16_t kConfigOffset = 0x40;
    static constexpr uint16_t kCapSize = 12; // ID/next/control + table + PBA dwords

    // vectors: 1..2048. bar_index: BAR hosting table+PBA. table_offset /
    // pba_offset: BAR-relative, 8-byte aligned (low 3 bits are the BIR in
    // the config dwords, so unaligned bits are masked off).
    MsiXCapability(uint32_t vectors, uint8_t bar_index,
                   uint32_t table_offset, uint32_t pba_offset);

    // Sink used for pending-bit delivery triggered by guest writes
    // (vector unmask / function unmask / enable). Raise() takes its sink
    // explicitly; this one covers the write-triggered path, where the
    // config/MMIO write route has no sink parameter. Set once at device
    // construction; must outlive the capability.
    void SetSink(IIrqSink* sink) { sink_ = sink; }

    uint32_t VectorCount() const { return vectors_; }
    uint8_t BarIndex() const { return bar_index_; }
    uint32_t TableOffset() const { return table_offset_; }
    uint32_t PbaOffset() const { return pba_offset_; }
    uint32_t TableBytes() const { return vectors_ * 16; }
    uint32_t PbaBytes() const { return ((vectors_ + 63) / 64) * 8; }

    bool Enabled() const;
    bool FunctionMasked() const;
    bool Pending(uint32_t vector) const;
    // Message Control register image: table size (vectors-1) in bits
    // 10:0, Function Mask bit 14, MSI-X Enable bit 15.
    uint16_t MessageControl() const;

    // Write the capability pointer (cfg[0x34]) and the 12 capability
    // bytes into a 4096-byte config-space image. Called by
    // IPciDevice::InstallMsiX and after every control write so the
    // config copy never diverges from the live state.
    void WriteConfigBytes(uint8_t* cfg) const;

    // Guest write to Message Control (table-size bits are read-only and
    // ignored). Delivers newly deliverable pending vectors via the sink
    // set with SetSink(), if any.
    void WriteMessageControl(uint16_t value);

    // BAR-relative MMIO access to the table/PBA windows. Returns false
    // when the access does not start inside either window (the device
    // then handles it as a normal register access). Sizes 1/2/4/8 (any
    // size up to 8 works; bytes outside the windows read as zero and
    // writes to them are dropped, as are all PBA writes).
    bool MmioRead(uint64_t bar_offset, uint32_t size, uint64_t& out) const;
    bool MmioWrite(uint64_t bar_offset, uint32_t size, uint64_t value);

    // Raise one vector from a device completion path. Returns true when
    // the message was delivered now; false when the pending bit was set
    // instead (disabled / function-masked / vector-masked) or the vector
    // is out of range.
    bool Raise(uint32_t vector, IIrqSink& sink);

    // Power-on / function-level reset state.
    void Reset();

private:
    struct Entry {
        uint32_t addr_lo = 0;
        uint32_t addr_hi = 0;
        uint32_t data = 0;
        bool masked = true; // vector-control bit 0; resets masked
    };
    struct Delivery {
        uint64_t addr;
        uint32_t data;
    };

    // Caller holds mtx_. Moves every pending vector that is currently
    // deliverable into `out`, clearing its pending bit.
    void CollectDeliverableLocked(std::vector<Delivery>& out);
    void Deliver(const std::vector<Delivery>& deliveries) const;

    uint32_t vectors_;
    uint8_t bar_index_;
    uint32_t table_offset_;
    uint32_t pba_offset_;
    IIrqSink* sink_ = nullptr;

    mutable std::mutex mtx_;
    bool enabled_ = false;
    bool function_mask_ = false;
    std::vector<Entry> entries_;
    std::vector<uint64_t> pending_; // PBA image, one bit per vector
};

} // namespace noware::vmm
