#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <cstdlib>
#endif
#include "noware/bus.h"
#include <algorithm>
#include <cstring>

namespace noware::vmm {

bool AddressSpace::Register(uint64_t base, uint64_t size, IIoDevice* dev) {
    if (!dev || size == 0) return false;
    std::lock_guard<std::mutex> lk(mtx_);
    regions_.push_back({ base, size, dev });
    return true;
}

void AddressSpace::Unregister(uint64_t base) {
    std::lock_guard<std::mutex> lk(mtx_);
    regions_.erase(std::remove_if(regions_.begin(), regions_.end(),
        [base](const BusRegion& r) { return r.base == base; }), regions_.end());
}

void AddressSpace::Clear() {
    std::lock_guard<std::mutex> lk(mtx_);
    regions_.clear();
}

bool AddressSpace::Read(uint64_t addr, uint32_t size, uint64_t& out_val) const {
    std::lock_guard<std::mutex> lk(mtx_);
    for (const auto& r : regions_) {
        if (addr >= r.base && addr < r.base + r.size) {
            out_val = r.device->Read(addr - r.base, size);
            return true;
        }
    }
    out_val = ~0ULL;
    return false;
}

bool AddressSpace::Write(uint64_t addr, uint32_t size, uint64_t value) const {
    std::lock_guard<std::mutex> lk(mtx_);
    for (const auto& r : regions_) {
        if (addr >= r.base && addr < r.base + r.size) {
            r.device->Write(addr - r.base, size, value);
            return true;
        }
    }
    return false;
}

GuestMemory::~GuestMemory() { Free(); }

bool GuestMemory::Allocate(uint64_t size_bytes, std::string* err) {
    Free();
    size_bytes = (size_bytes + 0xFFFULL) & ~0xFFFULL;
#ifdef _WIN32
    void* p = VirtualAlloc(nullptr, (SIZE_T)size_bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
#else
    void* p = std::calloc(1, (size_t)size_bytes); // portable tests (Linux/macOS)
#endif
    if (!p) {
        if (err) *err = "GuestMemory allocate(" + std::to_string(size_bytes) + ") failed";
        return false;
    }
    base_ = static_cast<uint8_t*>(p);
    size_ = size_bytes;
    return true;
}

void GuestMemory::Free() {
    if (base_) {
#ifdef _WIN32
        VirtualFree(base_, 0, MEM_RELEASE);
#else
        std::free(base_);
#endif
        base_ = nullptr;
        size_ = 0;
    }
}

uint8_t* GuestMemory::HostPtr(uint64_t gpa, size_t len) const {
    if (!base_ || gpa >= size_ || len > size_ - gpa) return nullptr;
    return base_ + gpa;
}

bool GuestMemory::Read(uint64_t gpa, void* dst, size_t len) const {
    uint8_t* p = HostPtr(gpa, len);
    if (!p) return false;
    std::memcpy(dst, p, len);
    return true;
}

bool GuestMemory::Write(uint64_t gpa, const void* src, size_t len) const {
    uint8_t* p = HostPtr(gpa, len);
    if (!p) return false;
    std::memcpy(p, src, len);
    return true;
}

void IPciDevice::InitStandardConfig(uint16_t subsys_vendor, uint16_t subsys_id) {
    std::memset(cfg_, 0, sizeof(cfg_));
    uint16_t vid = VendorId(), did = DeviceId();
    std::memcpy(cfg_ + 0x00, &vid, 2);
    std::memcpy(cfg_ + 0x02, &did, 2);
    uint16_t cmd = 0x0007; // IO + MEM + BusMaster
    uint16_t status = 0x0010; // Capabilities list
    std::memcpy(cfg_ + 0x04, &cmd, 2);
    std::memcpy(cfg_ + 0x06, &status, 2);
    cfg_[0x09] = ProgIf();
    cfg_[0x0A] = SubClass();
    cfg_[0x0B] = ClassCode();
    std::memcpy(cfg_ + 0x2C, &subsys_vendor, 2);
    std::memcpy(cfg_ + 0x2E, &subsys_id, 2);
    cfg_[0x3D] = IrqPin();
}

void IPciDevice::ConfigureBar(int bar_index, uint64_t size, bool is_io, bool is_64bit) {
    if (bar_index < 0 || bar_index >= 6) return;
    // A 64-bit BAR needs a following slot for its upper dword and is
    // only defined for memory BARs; degrade to 32-bit otherwise.
    if (is_io || bar_index >= 5) is_64bit = false;
    bar_sizes_[bar_index] = size;
    bar_is_io_[bar_index] = is_io;
    bar_is_64_[bar_index] = is_64bit;
    bar_is_upper_[bar_index] = false;
    uint32_t val = is_io ? 1u : (is_64bit ? 4u : 0u);
    std::memcpy(cfg_ + 0x10 + bar_index * 4, &val, 4);
    if (is_64bit) {
        // Reserve the next slot as this BAR's upper dword.
        bar_sizes_[bar_index + 1] = 0;
        bar_is_io_[bar_index + 1] = false;
        bar_is_64_[bar_index + 1] = false;
        bar_is_upper_[bar_index + 1] = true;
        bar_addrs_[bar_index + 1] = 0;
        uint32_t zero = 0;
        std::memcpy(cfg_ + 0x10 + (bar_index + 1) * 4, &zero, 4);
    }
}

void IPciDevice::InstallMsiX(MsiXCapability* msix) {
    msix_ = msix;
    if (msix_) msix_->WriteConfigBytes(cfg_);
}

uint32_t IPciDevice::ConfigRead(uint16_t offset, uint32_t size) {
    if (offset + size > sizeof(cfg_)) return ~0u;
    uint32_t val = 0;
    std::memcpy(&val, cfg_ + offset, size);
    return val;
}

void IPciDevice::ConfigWrite(uint16_t offset, uint32_t size, uint32_t value) {
    if (offset + size > sizeof(cfg_)) return;

    // MSI-X capability: only the Message Control register (cap+2..3,
    // Enable / Function Mask bits) is writable; the capability ID, next
    // pointer, table-size field and table/PBA dwords are read-only.
    // Writes overlapping the capability are consumed here.
    if (msix_ && offset < MsiXCapability::kConfigOffset + MsiXCapability::kCapSize &&
        offset + size > MsiXCapability::kConfigOffset) {
        const uint16_t ctrl_off = MsiXCapability::kConfigOffset + 2;
        if (offset < ctrl_off + 2 && offset + size > ctrl_off) {
            uint16_t control = msix_->MessageControl();
            for (uint32_t i = 0; i < size; ++i) {
                uint16_t at = static_cast<uint16_t>(offset + i);
                if (at < ctrl_off || at >= ctrl_off + 2) continue;
                uint32_t lane = at - ctrl_off;
                control = static_cast<uint16_t>(
                    (control & ~(0xFFu << (8 * lane))) |
                    (((value >> (8 * i)) & 0xFFu) << (8 * lane)));
            }
            msix_->WriteMessageControl(control); // may deliver pending vectors
            msix_->WriteConfigBytes(cfg_);       // sync config-space copy
            OnMsiXChanged();                     // device drops INTx etc.
        }
        return;
    }

    // PCI BAR writes, including the 0xFFFFFFFF sizing probe. A 64-bit
    // BAR is a dword pair: the low BAR carries the type bits (10b) and
    // the low address half, the upper BAR the high half. Writing either
    // half preserves the other and reports the full 64-bit address
    // through OnBarMapped, so firmware/OS can place the BAR above 4 GiB
    // by writing the halves in either order.
    if (offset >= 0x10 && offset < 0x28 && size == 4) {
        int idx = (offset - 0x10) / 4;
        if (bar_is_upper_[idx]) {
            int low = idx - 1;
            if (value == 0xFFFFFFFFu) {
                // Upper sizing mask: for a BAR of <= 4 GiB this is all
                // ones; larger BARs clear the low bits of the mask.
                uint32_t mask = static_cast<uint32_t>(
                    ~((bar_sizes_[low] - 1) >> 32));
                std::memcpy(cfg_ + offset, &mask, 4);
                return;
            }
            bar_addrs_[low] = (bar_addrs_[low] & 0xFFFFFFFFull) |
                              (static_cast<uint64_t>(value) << 32);
            std::memcpy(cfg_ + offset, &value, 4);
            OnBarMapped(low, bar_addrs_[low], bar_sizes_[low], false);
            return;
        }
        if (bar_sizes_[idx] != 0) {
            if (value == 0xFFFFFFFFu) {
                uint32_t mask = (uint32_t)(~(bar_sizes_[idx] - 1));
                if (bar_is_io_[idx]) mask = (mask & ~3u) | 1u;
                else if (bar_is_64_[idx]) mask = (mask & ~0xFu) | 4u;
                else mask &= ~0xFu;
                std::memcpy(cfg_ + offset, &mask, 4);
                return;
            }
            uint32_t base = bar_is_io_[idx] ? (value & ~3u) : (value & ~0xFu);
            if (bar_is_64_[idx]) {
                // Preserve the high half already programmed via BAR+1.
                bar_addrs_[idx] = (bar_addrs_[idx] & ~0xFFFFFFFFull) | base;
            } else {
                bar_addrs_[idx] = base;
            }
            uint32_t stored = base | (bar_is_io_[idx] ? 1u : (bar_is_64_[idx] ? 4u : 0u));
            std::memcpy(cfg_ + offset, &stored, 4);
            OnBarMapped(idx, bar_addrs_[idx], bar_sizes_[idx], bar_is_io_[idx]);
            return;
        }
    }
    std::memcpy(cfg_ + offset, &value, size);
    // The capability pointer and capability structure are read-only;
    // restore them if a generic write touched them.
    if (msix_) msix_->WriteConfigBytes(cfg_);
}

PciBus::PciBus(AddressSpace& pio, AddressSpace& mmio) : pio_(pio), mmio_(mmio) {}

int PciBus::AttachDevice(uint8_t dev_num, std::shared_ptr<IPciDevice> dev) {
    return AttachDeviceFn(dev_num, 0, std::move(dev), true);
}

int PciBus::AttachDeviceFn(uint8_t dev_num, uint8_t fn_num, std::shared_ptr<IPciDevice> dev, bool auto_bar) {
    slots_.push_back({ dev_num, fn_num, dev });
    if (auto_bar) {
        uint32_t default_mmio = 0xC0000000u + (uint32_t)dev_num * 0x100000u;
        dev->ConfigWrite(0x10, 4, default_mmio);
    }
    return dev_num;
}

IPciDevice* PciBus::FindDevice(uint8_t bus, uint8_t dev, uint8_t fn) const {
    if (bus != 0) return nullptr;
    for (const auto& s : slots_) {
        if (s.dev_num == dev && s.fn_num == fn) return s.device.get();
    }
    return nullptr;
}

uint64_t PciBus::Read(uint64_t offset, uint32_t size) {
    if (offset == 0) return config_addr_;
    if (offset >= 4 && offset < 8) {
        if ((config_addr_ & 0x80000000u) == 0) return ~0ULL;
        uint8_t bus = (config_addr_ >> 16) & 0xFF;
        uint8_t dev = (config_addr_ >> 11) & 0x1F;
        uint8_t fn  = (config_addr_ >> 8) & 0x07;
        uint16_t reg = (uint16_t)((config_addr_ & 0xFC) + (offset - 4));
        if (auto* d = FindDevice(bus, dev, fn)) {
            return d->ConfigRead(reg, size);
        }
        return ~0ULL;
    }
    return ~0ULL;
}

void PciBus::Write(uint64_t offset, uint32_t size, uint64_t value) {
    if (offset == 0 && size == 4) {
        config_addr_ = (uint32_t)value;
        return;
    }
    if (offset >= 4 && offset < 8 && (config_addr_ & 0x80000000u)) {
        uint8_t bus = (config_addr_ >> 16) & 0xFF;
        uint8_t dev = (config_addr_ >> 11) & 0x1F;
        uint8_t fn  = (config_addr_ >> 8) & 0x07;
        uint16_t reg = (uint16_t)((config_addr_ & 0xFC) + (offset - 4));
        if (auto* d = FindDevice(bus, dev, fn)) {
            d->ConfigWrite(reg, size, (uint32_t)value);
        }
    }
}

uint64_t PciBus::EcamRead(uint64_t offset, uint32_t size) {
    uint8_t bus = (uint8_t)((offset >> 20) & 0xFF);
    uint8_t dev = (uint8_t)((offset >> 15) & 0x1F);
    uint8_t fn  = (uint8_t)((offset >> 12) & 0x07);
    uint16_t reg = (uint16_t)(offset & 0xFFF);
    if (auto* d = FindDevice(bus, dev, fn)) return d->ConfigRead(reg, size);
    return ~0ULL;
}

void PciBus::EcamWrite(uint64_t offset, uint32_t size, uint64_t value) {
    uint8_t bus = (uint8_t)((offset >> 20) & 0xFF);
    uint8_t dev = (uint8_t)((offset >> 15) & 0x1F);
    uint8_t fn  = (uint8_t)((offset >> 12) & 0x07);
    uint16_t reg = (uint16_t)(offset & 0xFFF);
    if (auto* d = FindDevice(bus, dev, fn)) d->ConfigWrite(reg, size, (uint32_t)value);
}

} // namespace noware::vmm
