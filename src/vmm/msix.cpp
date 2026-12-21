// PCI MSI-X capability implementation. See include/noware/msix.h.

#include "noware/msix.h"
#include "noware/bus.h" // IIrqSink

#include <algorithm>
#include <cstring>

namespace noware::vmm {

MsiXCapability::MsiXCapability(uint32_t vectors, uint8_t bar_index,
                               uint32_t table_offset, uint32_t pba_offset)
    : vectors_(std::clamp<uint32_t>(vectors, 1, 2048)),
      bar_index_(bar_index & 0x7),
      table_offset_(table_offset & ~7u),
      pba_offset_(pba_offset & ~7u),
      entries_(vectors_),
      pending_((vectors_ + 63) / 64, 0) {}

void MsiXCapability::Reset() {
    std::lock_guard<std::mutex> lk(mtx_);
    enabled_ = false;
    function_mask_ = false;
    for (auto& e : entries_) e = Entry{};
    std::fill(pending_.begin(), pending_.end(), 0);
}

bool MsiXCapability::Enabled() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return enabled_;
}

bool MsiXCapability::FunctionMasked() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return function_mask_;
}

bool MsiXCapability::Pending(uint32_t vector) const {
    if (vector >= vectors_) return false;
    std::lock_guard<std::mutex> lk(mtx_);
    return (pending_[vector / 64] >> (vector % 64)) & 1u;
}

uint16_t MsiXCapability::MessageControl() const {
    std::lock_guard<std::mutex> lk(mtx_);
    uint16_t v = static_cast<uint16_t>(vectors_ - 1); // bits 10:0
    if (function_mask_) v |= 1u << 14;
    if (enabled_) v |= 1u << 15;
    return v;
}

void MsiXCapability::WriteConfigBytes(uint8_t* cfg) const {
    if (!cfg) return;
    cfg[0x34] = static_cast<uint8_t>(kConfigOffset); // capability pointer
    uint8_t* cap = cfg + kConfigOffset;
    cap[0] = kCapId;
    cap[1] = 0; // next capability: end of list (only capability present)
    uint16_t control = MessageControl();
    std::memcpy(cap + 2, &control, 2);
    // Table Offset/Table BIR and PBA Offset/PBA BIR dwords: BAR-relative
    // offset in bits 31:3, BAR index in bits 2:0.
    uint32_t table_dword = table_offset_ | bar_index_;
    uint32_t pba_dword = pba_offset_ | bar_index_;
    std::memcpy(cap + 4, &table_dword, 4);
    std::memcpy(cap + 8, &pba_dword, 4);
}

void MsiXCapability::CollectDeliverableLocked(std::vector<Delivery>& out) {
    if (!enabled_ || function_mask_) return;
    for (uint32_t v = 0; v < vectors_; ++v) {
        uint64_t& word = pending_[v / 64];
        uint64_t bit = 1ull << (v % 64);
        if ((word & bit) && !entries_[v].masked) {
            word &= ~bit;
            const Entry& e = entries_[v];
            out.push_back({(static_cast<uint64_t>(e.addr_hi) << 32) | e.addr_lo,
                           e.data});
        }
    }
}

void MsiXCapability::Deliver(const std::vector<Delivery>& deliveries) const {
    if (!sink_) return;
    for (const auto& d : deliveries) sink_->TriggerMsi(d.addr, d.data);
}

void MsiXCapability::WriteMessageControl(uint16_t value) {
    std::vector<Delivery> deliveries;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        function_mask_ = (value & (1u << 14)) != 0;
        enabled_ = (value & (1u << 15)) != 0;
        // Setting Enable or clearing Function Mask can make pending
        // vectors deliverable.
        CollectDeliverableLocked(deliveries);
    }
    Deliver(deliveries);
}

bool MsiXCapability::Raise(uint32_t vector, IIrqSink& sink) {
    if (vector >= vectors_) return false;
    Delivery delivery{};
    {
        std::lock_guard<std::mutex> lk(mtx_);
        const Entry& e = entries_[vector];
        if (!enabled_ || function_mask_ || e.masked) {
            pending_[vector / 64] |= 1ull << (vector % 64);
            return false;
        }
        delivery = {(static_cast<uint64_t>(e.addr_hi) << 32) | e.addr_lo,
                    e.data};
    }
    sink.TriggerMsi(delivery.addr, delivery.data);
    return true;
}

bool MsiXCapability::MmioRead(uint64_t bar_offset, uint32_t size,
                              uint64_t& out) const {
    const uint64_t table_end = static_cast<uint64_t>(table_offset_) + TableBytes();
    const uint64_t pba_end = static_cast<uint64_t>(pba_offset_) + PbaBytes();
    const bool in_table = bar_offset >= table_offset_ && bar_offset < table_end;
    const bool in_pba = bar_offset >= pba_offset_ && bar_offset < pba_end;
    if (!in_table && !in_pba) return false;
    if (size == 0 || size > 8) { out = 0; return true; }

    std::lock_guard<std::mutex> lk(mtx_);
    uint64_t value = 0;
    for (uint32_t i = 0; i < size; ++i) {
        uint64_t at = bar_offset + i;
        uint8_t byte = 0;
        if (at >= table_offset_ && at < table_end) {
            uint64_t rel = at - table_offset_;
            const Entry& e = entries_[static_cast<size_t>(rel / 16)];
            switch (rel % 16) {
                case 0: case 1: case 2: case 3:
                    byte = static_cast<uint8_t>(e.addr_lo >> (8 * (rel % 4)));
                    break;
                case 4: case 5: case 6: case 7:
                    byte = static_cast<uint8_t>(e.addr_hi >> (8 * (rel % 4)));
                    break;
                case 8: case 9: case 10: case 11:
                    byte = static_cast<uint8_t>(e.data >> (8 * (rel % 4)));
                    break;
                case 12: // vector control: bit 0 = mask, rest reserved 0
                    byte = e.masked ? 1 : 0;
                    break;
                default:
                    byte = 0;
                    break;
            }
        } else if (at >= pba_offset_ && at < pba_end) {
            uint64_t rel = at - pba_offset_;
            byte = static_cast<uint8_t>(pending_[static_cast<size_t>(rel / 8)] >>
                                        (8 * (rel % 8)));
        }
        value |= static_cast<uint64_t>(byte) << (8 * i);
    }
    out = value;
    return true;
}

bool MsiXCapability::MmioWrite(uint64_t bar_offset, uint32_t size,
                               uint64_t value) {
    const uint64_t table_end = static_cast<uint64_t>(table_offset_) + TableBytes();
    const uint64_t pba_end = static_cast<uint64_t>(pba_offset_) + PbaBytes();
    const bool in_table = bar_offset >= table_offset_ && bar_offset < table_end;
    const bool in_pba = bar_offset >= pba_offset_ && bar_offset < pba_end;
    if (!in_table && !in_pba) return false;
    if (size == 0 || size > 8) return true;

    std::vector<Delivery> deliveries;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        for (uint32_t i = 0; i < size; ++i) {
            uint64_t at = bar_offset + i;
            // PBA is read-only; bytes outside the table are dropped.
            if (at < table_offset_ || at >= table_end) continue;
            uint8_t byte = static_cast<uint8_t>(value >> (8 * i));
            uint64_t rel = at - table_offset_;
            Entry& e = entries_[static_cast<size_t>(rel / 16)];
            auto put_byte = [](uint32_t& field, uint32_t lane, uint8_t b) {
                field &= ~(0xFFu << (8 * lane));
                field |= static_cast<uint32_t>(b) << (8 * lane);
            };
            switch (rel % 16) {
                case 0: case 1: case 2: case 3:
                    put_byte(e.addr_lo, static_cast<uint32_t>(rel % 4), byte);
                    break;
                case 4: case 5: case 6: case 7:
                    put_byte(e.addr_hi, static_cast<uint32_t>(rel % 4), byte);
                    break;
                case 8: case 9: case 10: case 11:
                    put_byte(e.data, static_cast<uint32_t>(rel % 4), byte);
                    break;
                case 12: // vector control mask bit
                    e.masked = (byte & 1u) != 0;
                    break;
                default:
                    break; // reserved bytes ignored
            }
        }
        // Unmasking a vector with a pending bit delivers it now.
        CollectDeliverableLocked(deliveries);
    }
    Deliver(deliveries);
    return true;
}

} // namespace noware::vmm
