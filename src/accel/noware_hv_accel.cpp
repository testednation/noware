#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "noware/accelerator.h"
#include <cstring>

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
    if (!vm->Init(err)) return nullptr;
    return vm;
}

} // namespace noware::accel
