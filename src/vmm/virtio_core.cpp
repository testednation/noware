#include "noware/vmm.h"
#include <cstring>

namespace noware::vmm {

namespace {

#pragma pack(push, 1)
struct VringDesc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
};
struct VringAvail {
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[1];
};
struct VringUsedElem {
    uint32_t id;
    uint32_t len;
};
struct VringUsed {
    uint16_t flags;
    uint16_t idx;
    VringUsedElem ring[1];
};
#pragma pack(pop)

constexpr uint16_t kDescFlagNext  = 1;
constexpr uint16_t kDescFlagWrite = 2;

} // namespace

VirtioPciDevice::VirtioPciDevice(uint16_t virtio_device_id, GuestMemory& mem, IIrqSink& irq, uint32_t gsi)
    : mem_(mem), irq_(irq), gsi_(gsi), virtio_dev_id_(virtio_device_id)
{
    InitStandardConfig(0x1AF4, virtio_device_id);
    // BAR0: 64KB MMIO layout:
    //   0x0000 - 0x00FF : Common Config
    //   0x1000 - 0x10FF : Notify Config
    //   0x2000 - 0x20FF : ISR Config
    //   0x3000 - 0x3FFF : Device Specific Config
    ConfigureBar(0, 0x10000, false, false);
    queues_.resize(4);

    // Populate VirtIO 1.1 PCI Capabilities linked list starting at 0x40
    cfg_[0x34] = 0x40;
    auto write_cap = [&](uint8_t off, uint8_t next, uint8_t cfg_type, uint32_t bar_off, uint32_t len) {
        cfg_[off + 0] = 0x09;     // PCI_CAP_ID_VNDR
        cfg_[off + 1] = next;
        cfg_[off + 2] = 16;       // cap_len
        cfg_[off + 3] = cfg_type; // 1=Common, 2=Notify, 3=ISR, 4=Device
        cfg_[off + 4] = 0;        // BAR 0
        std::memcpy(cfg_ + off + 8, &bar_off, 4);
        std::memcpy(cfg_ + off + 12, &len, 4);
    };
    write_cap(0x40, 0x50, 1, 0x0000, 0x0100);
    write_cap(0x50, 0x60, 2, 0x1000, 0x0100);
    write_cap(0x60, 0x70, 3, 0x2000, 0x0100);
    write_cap(0x70, 0x00, 4, 0x3000, 0x1000);
}

void VirtioPciDevice::OnBarMapped(int, uint64_t, uint64_t, bool) {}

uint64_t VirtioPciDevice::Read(uint64_t offset, uint32_t size) {
    if (offset < 0x1000) {
        // Common Config
        switch (offset) {
            case 0x00: return dev_feat_sel_;
            case 0x04: {
                uint64_t f = DeviceFeatures();
                return (dev_feat_sel_ == 0) ? (f & 0xFFFFFFFFULL) : (f >> 32);
            }
            case 0x08: return drv_feat_sel_;
            case 0x0C: return (drv_feat_sel_ == 0) ? (drv_features_ & 0xFFFFFFFFULL) : (drv_features_ >> 32);
            case 0x10: return 0xFFFF; // config_msix_vector
            case 0x12: return queues_.size();
            case 0x14: return status_;
            case 0x15: return 0; // config_generation
            case 0x16: return queue_sel_;
            case 0x18: return (queue_sel_ < queues_.size()) ? queues_[queue_sel_].size : 0;
            case 0x1C: return (queue_sel_ < queues_.size()) ? queues_[queue_sel_].ready : 0;
            case 0x1E: return queue_sel_; // queue_notify_off
            default: return 0;
        }
    }
    if (offset >= 0x2000 && offset < 0x3000) {
        uint8_t prev = isr_;
        isr_ = 0;
        irq_.SetIrqLine(gsi_, false);
        return prev;
    }
    if (offset >= 0x3000 && offset < 0x4000) {
        return ReadDeviceConfig(offset - 0x3000, size);
    }
    return 0;
}

void VirtioPciDevice::Write(uint64_t offset, uint32_t size, uint64_t value) {
    if (offset < 0x1000) {
        switch (offset) {
            case 0x00: dev_feat_sel_ = (uint32_t)value; break;
            case 0x08: drv_feat_sel_ = (uint32_t)value; break;
            case 0x0C:
                if (drv_feat_sel_ == 0) drv_features_ = (drv_features_ & ~0xFFFFFFFFULL) | (value & 0xFFFFFFFFULL);
                else drv_features_ = (drv_features_ & 0xFFFFFFFFULL) | ((value & 0xFFFFFFFFULL) << 32);
                break;
            case 0x14:
                status_ = (uint8_t)value;
                if (status_ == 0) {
                    for (auto& q : queues_) { q.ready = 0; q.last_avail_idx = 0; }
                }
                break;
            case 0x16: queue_sel_ = (uint16_t)value; break;
            case 0x18: if (queue_sel_ < queues_.size()) queues_[queue_sel_].size = (uint16_t)value; break;
            case 0x1C: if (queue_sel_ < queues_.size()) queues_[queue_sel_].ready = (uint16_t)value; break;
            case 0x20: if (queue_sel_ < queues_.size()) queues_[queue_sel_].desc_addr = (queues_[queue_sel_].desc_addr & ~0xFFFFFFFFULL) | (value & 0xFFFFFFFFULL); break;
            case 0x24: if (queue_sel_ < queues_.size()) queues_[queue_sel_].desc_addr = (queues_[queue_sel_].desc_addr & 0xFFFFFFFFULL) | (value << 32); break;
            case 0x28: if (queue_sel_ < queues_.size()) queues_[queue_sel_].avail_addr = (queues_[queue_sel_].avail_addr & ~0xFFFFFFFFULL) | (value & 0xFFFFFFFFULL); break;
            case 0x2C: if (queue_sel_ < queues_.size()) queues_[queue_sel_].avail_addr = (queues_[queue_sel_].avail_addr & 0xFFFFFFFFULL) | (value << 32); break;
            case 0x30: if (queue_sel_ < queues_.size()) queues_[queue_sel_].used_addr = (queues_[queue_sel_].used_addr & ~0xFFFFFFFFULL) | (value & 0xFFFFFFFFULL); break;
            case 0x34: if (queue_sel_ < queues_.size()) queues_[queue_sel_].used_addr = (queues_[queue_sel_].used_addr & 0xFFFFFFFFULL) | (value << 32); break;
            default: break;
        }
        return;
    }
    if (offset >= 0x1000 && offset < 0x2000) {
        OnQueueNotify((uint16_t)value);
        return;
    }
    if (offset >= 0x3000 && offset < 0x4000) {
        WriteDeviceConfig(offset - 0x3000, size, (uint32_t)value);
    }
}

bool VirtioPciDevice::PopAvailChain(uint16_t qidx, uint16_t& head_idx, std::vector<DescChainBuf>& bufs) {
    bufs.clear();
    if (qidx >= queues_.size()) return false;
    auto& q = queues_[qidx];
    if (!q.ready || q.size == 0) return false;

    uint16_t avail_idx = 0;
    if (!mem_.Read(q.avail_addr + 2, &avail_idx, 2)) return false;
    if (q.last_avail_idx == avail_idx) return false;

    uint16_t ring_slot = q.last_avail_idx % q.size;
    if (!mem_.Read(q.avail_addr + 4 + ring_slot * 2, &head_idx, 2)) return false;
    q.last_avail_idx++;

    uint16_t idx = head_idx;
    for (int guard = 0; guard < q.size; ++guard) {
        VringDesc d{};
        if (!mem_.Read(q.desc_addr + (uint64_t)idx * sizeof(VringDesc), &d, sizeof(d))) return false;
        bufs.push_back({ d.addr, d.len, (d.flags & kDescFlagWrite) != 0 });
        if ((d.flags & kDescFlagNext) == 0) break;
        idx = d.next;
    }
    return !bufs.empty();
}

void VirtioPciDevice::PushUsed(uint16_t qidx, uint16_t head_idx, uint32_t written_len) {
    if (qidx >= queues_.size()) return;
    auto& q = queues_[qidx];
    if (!q.ready || q.size == 0) return;

    uint16_t used_idx = 0;
    if (!mem_.Read(q.used_addr + 2, &used_idx, 2)) return;
    uint16_t slot = used_idx % q.size;
    VringUsedElem elem{ head_idx, written_len };
    mem_.Write(q.used_addr + 4 + (uint64_t)slot * sizeof(VringUsedElem), &elem, sizeof(elem));
    used_idx++;
    mem_.Write(q.used_addr + 2, &used_idx, 2);
}

void VirtioPciDevice::RaiseInterrupt() {
    isr_ |= 1;
    irq_.SetIrqLine(gsi_, true);
}

} // namespace noware::vmm
