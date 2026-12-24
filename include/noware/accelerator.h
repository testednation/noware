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

    virtual bool SetNestedVirtualization(bool enabled, std::string* err = nullptr) {
        if (!enabled) return true;
        if (err) *err = "Nested virtualization is not supported by this accelerator backend";
        return false;
    }
};

// Factory: tries Ring-0 \\.\NoWareHV first (when Auto), falls back to WHPX if Hyper-V is active.
std::unique_ptr<IVmAccel> CreateAccelerator(AccelKind preferred = AccelKind::Auto, std::string* err = nullptr);

bool IsNowareDriverAvailable(nw_caps_info* out_caps = nullptr);
// Attempts to automatically start the NoWareHV kernel driver (and register it with
// SERVICE_AUTO_START if elevated and driver\noware_hv.sys is bundled next to the exe).
// Returns true if \\.\NoWareHV is up and reports usable VT-x/EPT capabilities.
bool EnsureNowareDriverRunning(std::string* out_detail = nullptr);
bool IsWhpxAvailable();
bool IsAppleHvfAvailable();

} // namespace noware::accel
