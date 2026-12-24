#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "noware/accelerator.h"
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace noware::accel {

namespace {

bool ProbeNowareDevice(nw_caps_info* out_caps, bool* out_device_open = nullptr) {
    if (out_device_open) *out_device_open = false;
    HANDLE h = CreateFileW(NOWARE_HV_USER_PATH, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    if (out_device_open) *out_device_open = true;
    nw_caps_info c{};
    DWORD ret = 0;
    bool ok = DeviceIoControl(h, IOCTL_NW_CHECK_CAPS, nullptr, 0, &c, sizeof(c), &ret, nullptr) != FALSE;
    CloseHandle(h);
    if (ok && out_caps) *out_caps = c;
    return ok && c.api_version == NOWARE_HV_API_VERSION && (c.capabilities & NW_CAP_EPT) != 0;
}

std::wstring FindBundledDriverPath() {
    wchar_t exe[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return L"";
    std::wstring dir(exe, n);
    size_t sl = dir.find_last_of(L"\\/");
    if (sl != std::wstring::npos) dir.resize(sl);

    const std::wstring candidates[] = {
        dir + L"\\driver\\noware_hv.sys",
        dir + L"\\noware_hv.sys",
        dir + L"\\..\\driver\\noware_hv.sys"
    };
    for (const auto& p : candidates) {
        DWORD attr = GetFileAttributesW(p.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            return p;
        }
    }
    return L"";
}

bool WaitForServiceState(SC_HANDLE svc, DWORD desired_state, DWORD timeout_ms) {
    SERVICE_STATUS st{};
    DWORD waited = 0;
    while (waited < timeout_ms) {
        if (!QueryServiceStatus(svc, &st)) return false;
        if (st.dwCurrentState == desired_state) return true;
        if (desired_state == SERVICE_RUNNING && st.dwCurrentState == SERVICE_STOPPED) return false;
        Sleep(100);
        waited += 100;
    }
    return QueryServiceStatus(svc, &st) && st.dwCurrentState == desired_state;
}

std::string DescribeDriverStartError(DWORD gle) {
    if (gle == ERROR_INVALID_IMAGE_HASH || gle == 577) {
        bool hvci_enabled = false;
        DWORD hvci_val = 0, hvci_sz = sizeof(hvci_val);
        if (RegGetValueW(HKEY_LOCAL_MACHINE,
                         L"SYSTEM\\CurrentControlSet\\Control\\DeviceGuard\\Scenarios\\HypervisorEnforcedCodeIntegrity",
                         L"Enabled", RRF_RT_REG_DWORD, nullptr, &hvci_val, &hvci_sz) == ERROR_SUCCESS) {
            hvci_enabled = (hvci_val != 0);
        }
        bool testsign_active = false;
        if (HMODULE ntdll = GetModuleHandleW(L"ntdll.dll")) {
            struct CiInfo { ULONG Length; ULONG Options; } ci{ sizeof(CiInfo), 0 };
            using NtQsiFn = LONG(NTAPI*)(ULONG, PVOID, ULONG, PULONG);
            auto pNtQsi = reinterpret_cast<NtQsiFn>(GetProcAddress(ntdll, "NtQuerySystemInformation"));
            ULONG ret_len = 0;
            if (pNtQsi && pNtQsi(0x67 /* SystemCodeIntegrityInformation */, &ci, sizeof(ci), &ret_len) == 0) {
                testsign_active = (ci.Options & 0x02u /* CODEINTEGRITY_OPTION_TESTSIGN */) != 0;
            }
        }
        if (hvci_enabled) {
            return "Error 577: Memory Integrity (HVCI) is ON and blocks test-signed Ring-0 drivers. Run driver\\test_sign_driver.cmd --disable-hvci --self-sign --enable-testsigning as Admin and reboot.";
        }
        if (!testsign_active) {
            return "Error 577: Windows Test Signing is NOT active in the current boot (Secure Boot ON or reboot pending). Disable Secure Boot in BIOS, run driver\\test_sign_driver.cmd --self-sign --enable-testsigning as Admin, and REBOOT.";
        }
        return "Error 577: Test Signing IS active, but noware_hv.sys signature/cert was rejected (stale System32 copy or untrusted cert). Run driver\\test_sign_driver.cmd --self-sign (or --diagnose) as Admin.";
    }
    if (gle == ERROR_ACCESS_DENIED) {
        return "Administrator privileges required to install or start NoWareHV service (error 5)";
    }
    if (gle == ERROR_FILE_NOT_FOUND || gle == ERROR_PATH_NOT_FOUND) {
        return "Driver binary noware_hv.sys not found at registered service path (error " + std::to_string(gle) + ")";
    }
    if (gle == ERROR_SERVICE_MARKED_FOR_DELETE) {
        return "NoWareHV service is pending deletion; retry shortly or reboot (error 1072)";
    }
    return "StartService(NoWareHV) failed (error " + std::to_string(gle) + ")";
}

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
            // Automatically try starting the NoWareHV service once per process if it isn't running yet
            static std::once_flag s_auto_start_once;
            std::string auto_detail;
            std::call_once(s_auto_start_once, [&]() {
                EnsureNowareDriverRunning(&auto_detail);
            });
            hdev_ = CreateFileW(NOWARE_HV_USER_PATH, GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
            if (hdev_ == INVALID_HANDLE_VALUE) {
                if (err) {
                    *err = "Cannot open \\\\.\\NoWareHV (" + std::to_string(GetLastError()) + ")";
                    if (!auto_detail.empty()) *err += " - " + auto_detail;
                }
                return false;
            }
        }
        DWORD ret = 0;
        if (!DeviceIoControl(hdev_, IOCTL_NW_CHECK_CAPS, nullptr, 0, &caps_, sizeof(caps_), &ret, nullptr)) {
            if (err) *err = "IOCTL_NW_CHECK_CAPS failed";
            return false;
        }
        if ((caps_.capabilities & NW_CAP_EPT) == 0) {
            if (err) *err = "NoWareHV loaded in passive mode (VT-x/EPT unavailable or Hyper-V active)";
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

    bool SetNestedVirtualization(bool enabled, std::string* err) override {
        nw_vm_config cfg{};
        cfg.vm_id = vm_id_;
        cfg.flags = enabled ? NW_VM_FLAG_NESTED_VTX : 0u;
        DWORD ret = 0;
        if (!DeviceIoControl(hdev_, IOCTL_NW_SET_VM_CONFIG, &cfg, sizeof(cfg), nullptr, 0, &ret, nullptr)) {
            if (err) *err = "IOCTL_NW_SET_VM_CONFIG(nested VT-x) failed (" + std::to_string(GetLastError()) + ")";
            return false;
        }
        return true;
    }

private:
    HANDLE hdev_ = INVALID_HANDLE_VALUE;
    uint32_t vm_id_ = 0;
    nw_caps_info caps_{};
};

} // namespace

bool IsNowareDriverAvailable(nw_caps_info* out_caps) {
    return ProbeNowareDevice(out_caps, nullptr);
}

bool EnsureNowareDriverRunning(std::string* out_detail) {
    nw_caps_info caps{};
    bool dev_open = false;
    if (ProbeNowareDevice(&caps, &dev_open)) {
        if (out_detail) *out_detail = "NoWareHV Ring-0 VT-x/EPT driver is running.";
        return true;
    }
    if (dev_open) {
        if (out_detail) {
            *out_detail = "NoWareHV driver is loaded in passive mode (VT-x/EPT unavailable or Hyper-V active).";
        }
        return false;
    }

    // Try SCM with full admin rights first (allows creating/upgrading service to SERVICE_AUTO_START);
    // fall back to SC_MANAGER_CONNECT if running non-elevated.
    bool can_create = true;
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE);
    if (!scm) {
        can_create = false;
        scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    }
    if (!scm) {
        if (out_detail) *out_detail = DescribeDriverStartError(GetLastError());
        return false;
    }

    SC_HANDLE svc = OpenServiceW(scm, L"NoWareHV",
                                 SERVICE_START | SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG | SERVICE_CHANGE_CONFIG);
    if (!svc) {
        svc = OpenServiceW(scm, L"NoWareHV", SERVICE_START | SERVICE_QUERY_STATUS);
    }

    if (svc) {
        // Upgrade existing service from DEMAND_START to AUTO_START whenever permitted
        DWORD needed = 0;
        QueryServiceConfigW(svc, nullptr, 0, &needed);
        if (needed > 0) {
            std::vector<BYTE> cfg_buf(needed);
            auto* cfg = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(cfg_buf.data());
            if (QueryServiceConfigW(svc, cfg, needed, &needed) && cfg->dwStartType == SERVICE_DEMAND_START) {
                ChangeServiceConfigW(svc, SERVICE_NO_CHANGE, SERVICE_AUTO_START, SERVICE_NO_CHANGE,
                                     nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
            }
        }
    } else if (GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST) {
        std::wstring bundled = FindBundledDriverPath();
        if (bundled.empty()) {
            CloseServiceHandle(scm);
            if (out_detail) *out_detail = "NoWareHV service not installed and driver\\noware_hv.sys was not found.";
            return false;
        }
        if (!can_create) {
            CloseServiceHandle(scm);
            if (out_detail) *out_detail = "Administrator privileges required to install NoWareHV service.";
            return false;
        }

        // Copy to %SystemRoot%\System32\drivers\noware_hv.sys so boot auto-start works independently of app folder
        std::wstring bin_path = bundled;
        wchar_t win_dir[MAX_PATH]{};
        UINT wlen = GetWindowsDirectoryW(win_dir, MAX_PATH);
        if (wlen > 0 && wlen < MAX_PATH - 32) {
            std::wstring target = std::wstring(win_dir, wlen) + L"\\System32\\drivers\\noware_hv.sys";
            if (CopyFileW(bundled.c_str(), target.c_str(), FALSE)) {
                bin_path = target;
            }
        }

        svc = CreateServiceW(
            scm,
            L"NoWareHV",
            L"NoWareHV Ring-0 Hypervisor Driver",
            SERVICE_START | SERVICE_QUERY_STATUS | SERVICE_CHANGE_CONFIG,
            SERVICE_KERNEL_DRIVER,
            SERVICE_AUTO_START,
            SERVICE_ERROR_NORMAL,
            bin_path.c_str(),
            nullptr, nullptr, nullptr, nullptr, nullptr);
        if (!svc) {
            DWORD gle = GetLastError();
            CloseServiceHandle(scm);
            if (out_detail) *out_detail = "CreateService(NoWareHV) failed (error " + std::to_string(gle) + ")";
            return false;
        }
    } else {
        DWORD gle = GetLastError();
        CloseServiceHandle(scm);
        if (out_detail) *out_detail = DescribeDriverStartError(gle);
        return false;
    }

    SERVICE_STATUS st{};
    if (QueryServiceStatus(svc, &st) && st.dwCurrentState == SERVICE_STOP_PENDING) {
        WaitForServiceState(svc, SERVICE_STOPPED, 2000);
    }

    bool started = true;
    DWORD start_err = 0;
    if (!QueryServiceStatus(svc, &st) || st.dwCurrentState != SERVICE_RUNNING) {
        if (!StartServiceW(svc, 0, nullptr)) {
            start_err = GetLastError();
            if (start_err != ERROR_SERVICE_ALREADY_RUNNING) {
                started = false;
            }
        } else {
            WaitForServiceState(svc, SERVICE_RUNNING, 3000);
        }
    }

    CloseServiceHandle(svc);
    CloseServiceHandle(scm);

    if (!started) {
        if (out_detail) *out_detail = DescribeDriverStartError(start_err);
        return false;
    }

    if (ProbeNowareDevice(&caps, &dev_open)) {
        if (out_detail) *out_detail = "NoWareHV Ring-0 VT-x/EPT driver started automatically.";
        return true;
    }
    if (dev_open) {
        if (out_detail) {
            *out_detail = "NoWareHV started in passive mode (VT-x/EPT unavailable or Hyper-V active).";
        }
        return false;
    }
    if (out_detail) *out_detail = "NoWareHV service started but \\\\.\\NoWareHV device did not respond.";
    return false;
}

std::unique_ptr<IVmAccel> CreateNowareRing0Accelerator(std::string* err) {
    auto vm = std::make_unique<NowareRing0Vm>();
    if (!vm->Init(err)) return nullptr;
    return vm;
}

} // namespace noware::accel
