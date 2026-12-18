// WHPX stub for toolchains without WinHvPlatform.h (e.g. mingw-w64
// cross-builds). The MSVC build (build.cmd) compiles whpx_accel.cpp instead
// and gets real Windows Hypervisor Platform support; do not link both.
#include "noware/accelerator.h"

namespace noware::accel {

bool IsWhpxAvailable() { return false; }

std::unique_ptr<IVmAccel> CreateWhpxAccelerator(std::string* err) {
    if (err) *err = "WHPX unavailable in this build (compiled without WinHvPlatform.h; use the MSVC build.cmd build for WHPX)";
    return nullptr;
}

} // namespace noware::accel
