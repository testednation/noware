#pragma once

#include "msix.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace noware::vmm {

class IIoDevice {
public:
    virtual ~IIoDevice() = default;
    virtual const char* Name() const = 0;
    virtual uint64_t Read(uint64_t offset, uint32_t size) = 0;
    virtual void Write(uint64_t offset, uint32_t size, uint64_t value) = 0;
};

struct BusRegion {
    uint64_t base = 0;
    uint64_t size = 0;
    IIoDevice* device = nullptr;
};

class AddressSpace {
public:
    bool Register(uint64_t base, uint64_t size, IIoDevice* dev);
    void Unregister(uint64_t base);
    void Clear();

    bool Read(uint64_t addr, uint32_t size, uint64_t& out_val) const;
    bool Write(uint64_t addr, uint32_t size, uint64_t value) const;

private:
    mutable std::mutex mtx_;
    std::vector<BusRegion> regions_;
};

// Guest RAM mapper helper
class GuestMemory {
public:
    ~GuestMemory();
    bool Allocate(uint64_t size_bytes, std::string* err = nullptr);
    void Free();

    uint8_t* HostPtr(uint64_t gpa, size_t len = 1) const;
    bool Read(uint64_t gpa, void* dst, size_t len) const;
    bool Write(uint64_t gpa, const void* src, size_t len) const;

    uint8_t* Base() const { return base_; }
    uint64_t Size() const { return size_; }

private:
    uint8_t* base_ = nullptr;
    uint64_t size_ = 0;
};

// IRQ Sink callback interface (PIC/IOAPIC/LAPIC/MSI)
class IIrqSink {
public:
    virtual ~IIrqSink() = default;
    virtual void SetIrqLine(uint32_t gsi, bool level) = 0;
    virtual void TriggerMsi(uint64_t addr, uint32_t data) = 0;
};

// PCI Configuration Space & Device base
class IPciDevice {
public:
    virtual ~IPciDevice() = default;
    virtual const char* Name() const = 0;
    virtual uint16_t VendorId() const = 0;
    virtual uint16_t DeviceId() const = 0;
    virtual uint8_t  ClassCode() const = 0;
    virtual uint8_t  SubClass() const = 0;
    virtual uint8_t  ProgIf() const { return 0; }
    virtual uint8_t  IrqPin() const { return 1; } // INTA#

    virtual uint32_t ConfigRead(uint16_t offset, uint32_t size);
    virtual void     ConfigWrite(uint16_t offset, uint32_t size, uint32_t value);

    virtual void OnBarMapped(int bar_index, uint64_t addr, uint64_t size, bool is_io) {
        (void)bar_index; (void)addr; (void)size; (void)is_io;
    }

    void InitStandardConfig(uint16_t subsys_vendor = 0x1AF4, uint16_t subsys_id = 0x1100);
    // Declare a BAR. A 64-bit memory BAR occupies bar_index (low dword,
    // type bits 10b) and bar_index+1 (upper dword); sizing probes,
    // address writes and OnBarMapped (full 64-bit address) handle the
    // pair. Call after InitStandardConfig, before InstallMsiX.
    void ConfigureBar(int bar_index, uint64_t size, bool is_io, bool is_64bit = false);

    // Attach an MSI-X capability (owned by the device; must outlive it).
    // Writes the capability pointer at 0x34 and the capability structure
    // into config space. ConfigWrite then routes Message Control writes
    // to the capability, keeps the read-only capability bytes intact
    // against guest writes, and calls OnMsiXChanged() afterwards.
    void InstallMsiX(MsiXCapability* msix);
    MsiXCapability* MsiX() const { return msix_; }

protected:
    // Called after a guest Message Control write (enable / function
    // mask). Devices override to deassert INTx and raise vectors for
    // completions that were already pending when MSI-X was enabled.
    virtual void OnMsiXChanged() {}

    uint8_t cfg_[4096]{};
    uint64_t bar_sizes_[6]{};
    bool bar_is_io_[6]{};
    bool bar_is_64_[6]{};    // this BAR is the low dword of a 64-bit pair
    bool bar_is_upper_[6]{}; // this BAR is the upper dword of bar_index-1
    uint64_t bar_addrs_[6]{}; // full address (low BAR of a pair holds both halves)
    MsiXCapability* msix_ = nullptr;
};

class PciBus : public IIoDevice {
public:
    explicit PciBus(AddressSpace& pio, AddressSpace& mmio);
    const char* Name() const override { return "PCIe/Q35-HostBridge"; }

    // PCI Config Mechanism #1 (0xCF8 / 0xCFC)
    uint64_t Read(uint64_t offset, uint32_t size) override;
    void Write(uint64_t offset, uint32_t size, uint64_t value) override;

    // ECAM MMIO Read/Write (0xB0000000)
    uint64_t EcamRead(uint64_t offset, uint32_t size);
    void EcamWrite(uint64_t offset, uint32_t size, uint64_t value);

    int AttachDevice(uint8_t dev_num, std::shared_ptr<IPciDevice> dev);
    int AttachDeviceFn(uint8_t dev_num, uint8_t fn_num, std::shared_ptr<IPciDevice> dev, bool auto_bar = true);
    IPciDevice* FindDevice(uint8_t bus, uint8_t dev, uint8_t fn) const;

private:
    AddressSpace& pio_;
    AddressSpace& mmio_;
    uint32_t config_addr_ = 0;
    struct Slot {
        uint8_t dev_num = 0;
        uint8_t fn_num = 0;
        std::shared_ptr<IPciDevice> device;
    };
    std::vector<Slot> slots_;
};

} // namespace noware::vmm
