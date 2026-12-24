#include "noware/accelerator.h"

namespace noware::accel {

#ifdef __APPLE__
std::unique_ptr<IVmAccel> CreateAppleHvfAccelerator(std::string* err);
bool IsNowareDriverAvailable(nw_caps_info*) { return false; }
bool EnsureNowareDriverRunning(std::string* out_detail) {
    if (out_detail) *out_detail = "NoWare Ring-0 driver is Windows-only (use Apple Hypervisor.framework)";
    return false;
}
bool IsWhpxAvailable() { return false; }

std::unique_ptr<IVmAccel> CreateAccelerator(AccelKind preferred, std::string* err) {
    if (preferred == AccelKind::Auto || preferred == AccelKind::AppleHvf) {
        return CreateAppleHvfAccelerator(err);
    }
    if (err) *err = "Requested Windows accelerator is unavailable on macOS (use Apple Hypervisor.framework)";
    return nullptr;
}
#else
std::unique_ptr<IVmAccel> CreateNowareRing0Accelerator(std::string* err);
std::unique_ptr<IVmAccel> CreateWhpxAccelerator(std::string* err);
bool IsAppleHvfAvailable() { return false; }

std::unique_ptr<IVmAccel> CreateAccelerator(AccelKind preferred, std::string* err) {
    if (preferred == AccelKind::NowareRing0) {
        return CreateNowareRing0Accelerator(err);
    }
    if (preferred == AccelKind::Whpx) {
        return CreateWhpxAccelerator(err);
    }
    if (preferred == AccelKind::AppleHvf) {
        if (err) *err = "Apple Hypervisor.framework is only available on macOS";
        return nullptr;
    }

    // Auto: prefer native Ring-0 noware_hv.sys first (bare-metal VT-x/EPT, Hyper-V Off), fallback to WHPX
    std::string e1, e2;
    if (auto r0 = CreateNowareRing0Accelerator(&e1)) {
        return r0;
    }
    if (auto whpx = CreateWhpxAccelerator(&e2)) {
        return whpx;
    }
    if (err) {
        *err = "No hardware virtualization accelerator available. Ring-0: [" + e1 + "] | WHPX: [" + e2 + "]";
    }
    return nullptr;
}
#endif

} // namespace noware::accel
