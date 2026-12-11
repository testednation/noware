#include "noware/accelerator.h"

namespace noware::accel {

std::unique_ptr<IVmAccel> CreateNowareRing0Accelerator(std::string* err);
std::unique_ptr<IVmAccel> CreateWhpxAccelerator(std::string* err);

std::unique_ptr<IVmAccel> CreateAccelerator(AccelKind preferred, std::string* err) {
    if (preferred == AccelKind::NowareRing0) {
        return CreateNowareRing0Accelerator(err);
    }
    if (preferred == AccelKind::Whpx) {
        return CreateWhpxAccelerator(err);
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

} // namespace noware::accel
