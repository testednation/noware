#pragma once

#include "ioctl.h"
#include <cstdint>
#include <memory>
#include <string>

namespace noware::accel {

enum class AccelKind {
    Auto,
    NowareRing0, // Native Ring-0 VT-x / EPT / AMD-V driver (\\.\NoWareHV)
    Whpx,        // Windows Hypervisor Platform (WinHvPlatform.dll)
    AppleHvf,    // Apple macOS Hypervisor.framework (Intel VT-x & Apple Silicon ARM64)
};

class IVcpu {
public:
    virtual ~IVcpu() = default;
    virtual uint32_t Id() const = 0;

    virtual bool GetRegs(nw_regs& regs, std::string* err = nullptr) = 0;
    virtual bool SetRegs(const nw_regs& regs, std::string* err = nullptr) = 0;
    virtual bool GetSregs(nw_sregs& sregs, std::string* err = nullptr) = 0;
    virtual bool SetSregs(const nw_sregs& sregs, std::string* err = nullptr) = 0;

    virtual bool Run(nw_run_vcpu& run, std::string* err = nullptr) = 0;
    virtual bool InjectIrq(const nw_irq_inject& irq, std::string* err = nullptr) = 0;
    virtual void CancelRun() = 0;
};

class IVmAccel {
public:
    virtual ~IVmAccel() = default;
    virtual AccelKind Kind() const = 0;
    virtual const char* Name() const = 0;
    virtual nw_caps_info Caps() const = 0;

    virtual bool SetMemoryRegion(
        uint32_t slot,
        uint64_t guest_phys_addr,
        uint64_t size,
        void* host_ptr,
        uint32_t flags = 0,
        std::string* err = nullptr) = 0;

    virtual std::unique_ptr<IVcpu> CreateVcpu(uint32_t vcpu_id, std::string* err = nullptr) = 0;
};

// Factory: tries Ring-0 \\.\NoWareHV first (when Auto), falls back to WHPX if Hyper-V is active.
std::unique_ptr<IVmAccel> CreateAccelerator(AccelKind preferred = AccelKind::Auto, std::string* err = nullptr);

bool IsNowareDriverAvailable(nw_caps_info* out_caps = nullptr);
// Ensures the NoWareHV kernel service is registered (start=auto) and running.
// Returns true if \\.\NoWareHV is available after attempting startup.
bool EnsureNowareDriverRunning(std::string* out_status = nullptr);
bool IsWhpxAvailable();
bool IsAppleHvfAvailable();

} // namespace noware::accel
