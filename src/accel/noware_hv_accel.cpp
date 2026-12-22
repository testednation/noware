#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "noware/accelerator.h"
#include <cstring>
#include <vector>

namespace noware::accel {

namespace {

class NowareRing0Vcpu final : public IVcpu {
public:
    NowareRing0Vcpu(HANDLE hdev, uint32_t vm_id, uint32_t vcpu_id)
        : hdev_(hdev), vm_id_(vm_id), vcpu_id_(vcpu_id) {}

    uint32_t Id() const override { return vcpu_id_; }

    bool GetRegs(nw_regs& regs, std::string* err) override {
        regs.vm_id = vm_id_;
        regs.vcpu_id = vcpu_id_;
        DWORD ret = 0;
        if (!DeviceIoControl(hdev_, IOCTL_NW_GET_REGS, &regs, sizeof(regs), &regs, sizeof(regs), &ret, nullptr)) {
            if (err) *err = "IOCTL_NW_GET_REGS failed (" + std::to_string(GetLastError()) + ")";
            return false;
        }
        return true;
    }

    bool SetRegs(const nw_regs& regs, std::string* err) override {
        nw_regs req = regs;
        req.vm_id = vm_id_;
        req.vcpu_id = vcpu_id_;
        DWORD ret = 0;
        if (!DeviceIoControl(hdev_, IOCTL_NW_SET_REGS, &req, sizeof(req), nullptr, 0, &ret, nullptr)) {
            if (err) *err = "IOCTL_NW_SET_REGS failed (" + std::to_string(GetLastError()) + ")";
            return false;
        }
        return true;
    }

    bool GetSregs(nw_sregs& sregs, std::string* err) override {
        sregs.vm_id = vm_id_;
        sregs.vcpu_id = vcpu_id_;
        DWORD ret = 0;
        if (!DeviceIoControl(hdev_, IOCTL_NW_GET_SREGS, &sregs, sizeof(sregs), &sregs, sizeof(sregs), &ret, nullptr)) {
            if (err) *err = "IOCTL_NW_GET_SREGS failed (" + std::to_string(GetLastError()) + ")";
            return false;
        }
        return true;
    }

    bool SetSregs(const nw_sregs& sregs, std::string* err) override {
        nw_sregs req = sregs;
        req.vm_id = vm_id_;
        req.vcpu_id = vcpu_id_;
        DWORD ret = 0;
        if (!DeviceIoControl(hdev_, IOCTL_NW_SET_SREGS, &req, sizeof(req), nullptr, 0, &ret, nullptr)) {
            if (err) *err = "IOCTL_NW_SET_SREGS failed (" + std::to_string(GetLastError()) + ")";
            return false;
        }
        return true;
    }

    bool Run(nw_run_vcpu& run, std::string* err) override {
        run.vm_id = vm_id_;
        run.vcpu_id = vcpu_id_;
        DWORD ret = 0;
        if (!DeviceIoControl(hdev_, IOCTL_NW_RUN_VCPU, &run, sizeof(run), &run, sizeof(run), &ret, nullptr)) {
            if (err) *err = "IOCTL_NW_RUN_VCPU failed (" + std::to_string(GetLastError()) + ")";
            return false;
        }
        return true;
    }

    bool InjectIrq(const nw_irq_inject& irq, std::string* err) override {
        nw_irq_inject req = irq;
        req.vm_id = vm_id_;
        req.vcpu_id = vcpu_id_;
        DWORD ret = 0;
        if (!DeviceIoControl(hdev_, IOCTL_NW_INJECT_IRQ, &req, sizeof(req), nullptr, 0, &ret, nullptr)) {
            if (err) *err = "IOCTL_NW_INJECT_IRQ failed (" + std::to_string(GetLastError()) + ")";
            return false;
        }
        return true;
    }

    void CancelRun() override {
        CancelIoEx(hdev_, nullptr);
    }

private:
    HANDLE hdev_ = INVALID_HANDLE_VALUE;
    uint32_t vm_id_ = 0;
    uint32_t vcpu_id_ = 0;
};

class NowareRing0Vm final : public IVmAccel {
public:
    ~NowareRing0Vm() override {
        if (hdev_ != INVALID_HANDLE_VALUE) {
            if (vm_id_ != 0) {
                DWORD ret = 0;
                DeviceIoControl(hdev_, IOCTL_NW_DESTROY_VM, &vm_id_, sizeof(vm_id_), nullptr, 0, &ret, nullptr);
            }
            CloseHandle(hdev_);
        }
    }

    bool Init(std::string* err) {
        hdev_ = CreateFileW(NOWARE_HV_USER_PATH, GENERIC_READ | GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hdev_ == INVALID_HANDLE_VALUE) {
            if (err) *err = "Cannot open \\\\.\\NoWareHV (" + std::to_string(GetLastError()) + ")";
            return false;
        }
        DWORD ret = 0;
        if (!DeviceIoControl(hdev_, IOCTL_NW_CHECK_CAPS, nullptr, 0, &caps_, sizeof(caps_), &ret, nullptr)) {
            if (err) *err = "IOCTL_NW_CHECK_CAPS failed";
            return false;
        }
        nw_create_vm_out vm_out{};
        if (!DeviceIoControl(hdev_, IOCTL_NW_CREATE_VM, nullptr, 0, &vm_out, sizeof(vm_out), &ret, nullptr)) {
            if (err) *err = "IOCTL_NW_CREATE_VM failed (" + std::to_string(GetLastError()) + ")";
            return false;
        }
        vm_id_ = vm_out.vm_id;
        return true;
    }

    AccelKind Kind() const override { return AccelKind::NowareRing0; }
    const char* Name() const override { return "NoWare Ring-0 VT-x/EPT (noware_hv.sys)"; }
    nw_caps_info Caps() const override { return caps_; }

    bool SetMemoryRegion(uint32_t slot, uint64_t gpa, uint64_t size, void* host_ptr, uint32_t flags, std::string* err) override {
        nw_memory_region req{};
        req.vm_id = vm_id_;
        req.slot = slot;
        req.flags = flags;
        req.guest_phys_addr = gpa;
        req.memory_size = size;
        req.userspace_addr = reinterpret_cast<uint64_t>(host_ptr);
        DWORD ret = 0;
        if (!DeviceIoControl(hdev_, IOCTL_NW_SET_MEMORY_REGION, &req, sizeof(req), nullptr, 0, &ret, nullptr)) {
            if (err) *err = "IOCTL_NW_SET_MEMORY_REGION failed (" + std::to_string(GetLastError()) + ")";
            return false;
        }
        return true;
    }

    std::unique_ptr<IVcpu> CreateVcpu(uint32_t vcpu_id, std::string* err) override {
        nw_create_vcpu_in req{};
        req.vm_id = vm_id_;
        req.vcpu_id = vcpu_id;
        DWORD ret = 0;
        if (!DeviceIoControl(hdev_, IOCTL_NW_CREATE_VCPU, &req, sizeof(req), nullptr, 0, &ret, nullptr)) {
            if (err) *err = "IOCTL_NW_CREATE_VCPU failed (" + std::to_string(GetLastError()) + ")";
            return nullptr;
        }
        return std::make_unique<NowareRing0Vcpu>(hdev_, vm_id_, vcpu_id);
    }

private:
    HANDLE hdev_ = INVALID_HANDLE_VALUE;
    uint32_t vm_id_ = 0;
    nw_caps_info caps_{};
};

} // namespace

static std::wstring FindBundledDriverSys() {
    wchar_t exe_buf[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, exe_buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return {};
    std::wstring exe_dir(exe_buf);
    size_t sl = exe_dir.find_last_of(L"\\/");
    exe_dir = (sl != std::wstring::npos) ? exe_dir.substr(0, sl) : L".";

    std::wstring parent_dir = exe_dir;
    size_t psl = parent_dir.find_last_of(L"\\/");
    if (psl != std::wstring::npos) parent_dir = parent_dir.substr(0, psl);

    const std::wstring candidates[] = {
        exe_dir + L"\\driver\\noware_hv.sys",
        exe_dir + L"\\noware_hv.sys",
        parent_dir + L"\\driver\\noware_hv.sys",
        exe_dir + L"\\build\\driver\\noware_hv.sys",
        parent_dir + L"\\build\\driver\\noware_hv.sys",
    };
    for (const auto& c : candidates) {
        DWORD attr = GetFileAttributesW(c.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
            wchar_t full[MAX_PATH]{};
            DWORD fn = GetFullPathNameW(c.c_str(), MAX_PATH, full, nullptr);
            if (fn > 0 && fn < MAX_PATH) return std::wstring(full);
            return c;
        }
    }
    return {};
}

static std::wstring StripNtPrefix(const std::wstring& p) {
    if (p.rfind(L"\\??\\", 0) == 0) return p.substr(4);
    if (p.rfind(L"\\\\?\\", 0) == 0) return p.substr(4);
    return p;
}

bool EnsureNowareDriverRunning(std::string* out_status) {
    if (IsNowareDriverAvailable(nullptr)) {
        // Also silently upgrade start type to AUTO_START if we have SCM permissions.
        if (SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)) {
            if (SC_HANDLE svc = OpenServiceW(scm, L"NoWareHV", SERVICE_QUERY_CONFIG | SERVICE_CHANGE_CONFIG)) {
                DWORD needed = 0;
                QueryServiceConfigW(svc, nullptr, 0, &needed);
                if (needed > 0) {
                    std::vector<uint8_t> buf(needed);
                    auto* cfg = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(buf.data());
                    if (QueryServiceConfigW(svc, cfg, needed, &needed) && cfg->dwStartType != SERVICE_AUTO_START) {
                        ChangeServiceConfigW(svc, SERVICE_KERNEL_DRIVER, SERVICE_AUTO_START,
                                             SERVICE_ERROR_NORMAL, nullptr, nullptr, nullptr,
                                             nullptr, nullptr, nullptr, nullptr);
                    }
                }
                CloseServiceHandle(svc);
            }
            CloseServiceHandle(scm);
        }
        if (out_status) *out_status = "NoWareHV Ring-0 driver is running";
        return true;
    }

    std::wstring sys_path = FindBundledDriverSys();
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ALL_ACCESS);
    bool full_scm = (scm != nullptr);
    if (!scm) {
        scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    }
    if (!scm) {
        DWORD err = GetLastError();
        if (out_status) {
            if (err == ERROR_ACCESS_DENIED) {
                *out_status = "Administrator privileges required to start NoWareHV driver (error 5)";
            } else {
                *out_status = "Cannot open Service Control Manager (error " + std::to_string(err) + ")";
            }
        }
        return false;
    }

    SC_HANDLE svc = OpenServiceW(scm, L"NoWareHV",
                                 full_scm ? SERVICE_ALL_ACCESS : (SERVICE_START | SERVICE_QUERY_STATUS));
    if (!svc) {
        DWORD err = GetLastError();
        if (err == ERROR_SERVICE_DOES_NOT_EXIST && full_scm) {
            if (sys_path.empty()) {
                CloseServiceHandle(scm);
                if (out_status) *out_status = "NoWareHV service not installed and driver\\noware_hv.sys not found";
                return false;
            }
            svc = CreateServiceW(
                scm,
                L"NoWareHV",
                L"NoWareHV Ring-0 Hypervisor Driver",
                SERVICE_ALL_ACCESS,
                SERVICE_KERNEL_DRIVER,
                SERVICE_AUTO_START,
                SERVICE_ERROR_NORMAL,
                sys_path.c_str(),
                nullptr, nullptr, nullptr, nullptr, nullptr);
            if (!svc) {
                DWORD cerr = GetLastError();
                CloseServiceHandle(scm);
                if (out_status) *out_status = "Failed to register NoWareHV service (error " + std::to_string(cerr) + ")";
                return false;
            }
        } else {
            CloseServiceHandle(scm);
            if (out_status) {
                if (err == ERROR_ACCESS_DENIED) {
                    *out_status = "Administrator privileges required to manage NoWareHV driver (error 5)";
                } else if (err == ERROR_SERVICE_DOES_NOT_EXIST) {
                    *out_status = "NoWareHV service is not installed — run NoWare as Administrator to register it";
                } else {
                    *out_status = "Cannot open NoWareHV service (error " + std::to_string(err) + ")";
                }
            }
            return false;
        }
    } else if (full_scm) {
        // Ensure existing service uses SERVICE_AUTO_START and points to an existing noware_hv.sys.
        DWORD needed = 0;
        QueryServiceConfigW(svc, nullptr, 0, &needed);
        if (needed > 0) {
            std::vector<uint8_t> buf(needed);
            auto* cfg = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(buf.data());
            if (QueryServiceConfigW(svc, cfg, needed, &needed)) {
                std::wstring cur_bin = cfg->lpBinaryPathName ? StripNtPrefix(cfg->lpBinaryPathName) : L"";
                DWORD cur_attr = cur_bin.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(cur_bin.c_str());
                bool cur_missing = (cur_attr == INVALID_FILE_ATTRIBUTES || (cur_attr & FILE_ATTRIBUTE_DIRECTORY));
                bool path_update = !sys_path.empty() && (cur_missing || _wcsicmp(cur_bin.c_str(), sys_path.c_str()) != 0);
                if (cfg->dwStartType != SERVICE_AUTO_START || path_update) {
                    ChangeServiceConfigW(
                        svc,
                        SERVICE_KERNEL_DRIVER,
                        SERVICE_AUTO_START,
                        SERVICE_ERROR_NORMAL,
                        path_update ? sys_path.c_str() : nullptr,
                        nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
                }
            }
        }
    }

    BOOL started = StartServiceW(svc, 0, nullptr);
    DWORD start_err = started ? ERROR_SUCCESS : GetLastError();
    if (!started && start_err != ERROR_SERVICE_ALREADY_RUNNING) {
        CloseServiceHandle(svc);
        CloseServiceHandle(scm);
        // On Error 577 (unsigned driver), if install_driver.cmd sits next to noware_hv.sys
        // and we have SCM admin access, invoke it once to apply a local test-signature when
        // Windows test-signing mode is already enabled, then re-check device availability.
        if (start_err == 577 && full_scm && !sys_path.empty()) {
            size_t sl = sys_path.find_last_of(L"\\/");
            if (sl != std::wstring::npos) {
                std::wstring installer = sys_path.substr(0, sl) + L"\\install_driver.cmd";
                if (GetFileAttributesW(installer.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    std::wstring cmdline = L"cmd.exe /c \"\"" + installer + L"\"\"";
                    STARTUPINFOW si{};
                    si.cb = sizeof(si);
                    si.dwFlags = STARTF_USESHOWWINDOW;
                    si.wShowWindow = SW_HIDE;
                    PROCESS_INFORMATION pi{};
                    std::vector<wchar_t> mut(cmdline.begin(), cmdline.end());
                    mut.push_back(L'\0');
                    if (CreateProcessW(nullptr, mut.data(), nullptr, nullptr, FALSE,
                                       CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
                        WaitForSingleObject(pi.hProcess, 15000);
                        CloseHandle(pi.hThread);
                        CloseHandle(pi.hProcess);
                        if (IsNowareDriverAvailable(nullptr)) {
                            if (out_status) *out_status = "NoWareHV Ring-0 driver test-signed and started automatically";
                            return true;
                        }
                    }
                }
            }
        }
        if (out_status) {
            if (start_err == 577 /* ERROR_INVALID_IMAGE_HASH */) {
                *out_status = "NoWareHV blocked by Windows driver signature check (error 577) — run driver\\install_driver.cmd as Administrator to test-sign & start";
            } else if (start_err == ERROR_ACCESS_DENIED) {
                *out_status = "Access denied starting NoWareHV — run NoWare as Administrator (error 5)";
            } else if (start_err == ERROR_FILE_NOT_FOUND || start_err == ERROR_PATH_NOT_FOUND) {
                *out_status = "noware_hv.sys missing at registered path (error " + std::to_string(start_err) + ")";
            } else {
                *out_status = "Failed to start NoWareHV driver (Win32 error " + std::to_string(start_err) + ")";
            }
        }
        return false;
    }

    // Wait briefly for the kernel device symlink \\.\NoWareHV to appear.
    for (int i = 0; i < 40; ++i) {
        if (IsNowareDriverAvailable(nullptr)) {
            CloseServiceHandle(svc);
            CloseServiceHandle(scm);
            if (out_status) *out_status = "NoWareHV Ring-0 driver started automatically (auto-start enabled)";
            return true;
        }
        SERVICE_STATUS st{};
        if (QueryServiceStatus(svc, &st) && st.dwCurrentState == SERVICE_STOPPED) break;
        Sleep(50);
    }

    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    bool avail = IsNowareDriverAvailable(nullptr);
    if (out_status) {
        *out_status = avail
            ? "NoWareHV Ring-0 driver started automatically"
            : "NoWareHV service started but \\\\.\\NoWareHV device did not appear";
    }
    return avail;
}

bool IsNowareDriverAvailable(nw_caps_info* out_caps) {
    HANDLE h = CreateFileW(NOWARE_HV_USER_PATH, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    nw_caps_info c{};
    DWORD ret = 0;
    bool ok = DeviceIoControl(h, IOCTL_NW_CHECK_CAPS, nullptr, 0, &c, sizeof(c), &ret, nullptr) != FALSE;
    CloseHandle(h);
    if (ok && out_caps) *out_caps = c;
    return ok;
}

std::unique_ptr<IVmAccel> CreateNowareRing0Accelerator(std::string* err) {
    auto vm = std::make_unique<NowareRing0Vm>();
    if (!vm->Init(err)) {
        std::string drv_status;
        if (EnsureNowareDriverRunning(&drv_status)) {
            vm = std::make_unique<NowareRing0Vm>();
            if (vm->Init(err)) return vm;
        } else if (err && !drv_status.empty()) {
            *err += " | Auto-start: " + drv_status;
        }
        return nullptr;
    }
    return vm;
}

} // namespace noware::accel
