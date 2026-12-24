#pragma once

#include "accelerator.h"
#include "block.h"
#include "bus.h"
#include "gpu.h"
#include "vm_config.h"
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace noware::vmm {

struct VmTelemetry {
    uint64_t vm_exits_total = 0;
    uint64_t io_exits = 0;
    uint64_t mmio_exits = 0;
    uint64_t hlt_exits = 0;
    uint64_t last_mmio_gpa = 0;
    uint64_t last_mmio_rip = 0;
    uint16_t last_io_port = 0;
    uint64_t last_rip = 0;
    uint64_t disk_reads = 0;
    uint64_t disk_writes = 0;
    uint64_t vsock_rx_bytes = 0;
    uint64_t vsock_tx_bytes = 0;
    uint32_t gpu_fps = 0;
    bool gpu_3d_active = false;
    bool gpu_hardware = false;
    bool nested_virt_active = false;
    uint64_t gpu_3d_cmds = 0;
    uint64_t gpu_frames_presented = 0;
    bool running = false;
    bool paused = false;
    std::string accel_name;
    std::string gpu_name;
    std::string gpu_adapter;
};

// x86-64 MMIO instruction emulator (handles EPT violation exits from Ring-0 & WHPX)
bool EmulateMmioInstruction(
    accel::IVcpu& vcpu,
    const nw_run_vcpu& run,
    const AddressSpace& mmio);

// Legacy PC devices
class Uart16550 : public IIoDevice {
public:
    using TxCallback = std::function<void(char)>;
    explicit Uart16550(IIrqSink* irq, uint32_t gsi = 4);
    const char* Name() const override { return "UART-16550A"; }
    uint64_t Read(uint64_t offset, uint32_t size) override;
    void Write(uint64_t offset, uint32_t size, uint64_t value) override;
    void SetTxCallback(TxCallback cb) { tx_cb_ = std::move(cb); }
    void PushRxByte(uint8_t b);

private:
    IIrqSink* irq_ = nullptr;
    uint32_t gsi_ = 4;
    TxCallback tx_cb_;
    std::mutex mtx_;
    std::vector<uint8_t> rx_fifo_;
    uint8_t ier_ = 0, lcr_ = 0, mcr_ = 0, scr_ = 0, dll_ = 1, dlm_ = 0;
};

class InterruptController : public IIrqSink, public IIoDevice {
public:
    const char* Name() const override { return "PIC+IOAPIC+LAPIC"; }
    uint64_t Read(uint64_t offset, uint32_t size) override;
    void Write(uint64_t offset, uint32_t size, uint64_t value) override;
    void SetIrqLine(uint32_t gsi, bool level) override;
    void TriggerMsi(uint64_t addr, uint32_t data) override;
    bool HasPending();
    bool PopPendingVector(uint32_t& out_vector, uint32_t min_priority_class = 0);
    void SetIoApicRedir(uint32_t gsi, uint32_t lo);
    void SetVectorCallbacks(std::function<void(uint32_t)> on_queued, std::function<void(uint32_t)> on_delivered) {
        on_queued_ = std::move(on_queued);
        on_delivered_ = std::move(on_delivered);
    }

private:
    std::mutex mtx_;
    uint32_t irq_bitmap_ = 0;
    uint8_t pic_master_offset_ = 0x20;
    uint8_t pic_slave_offset_ = 0x28;
    uint8_t pic_master_mask_ = 0;
    uint8_t pic_slave_mask_ = 0;
    uint8_t pic_icw_step_[2] = { 0, 0 };
    uint32_t ioapic_redir_lo_[24] = {
        0x10000,0x10000,0x10000,0x10000,0x10000,0x10000,0x10000,0x10000,
        0x10000,0x10000,0x10000,0x10000,0x10000,0x10000,0x10000,0x10000,
        0x10000,0x10000,0x10000,0x10000,0x10000,0x10000,0x10000,0x10000
    };
    std::vector<uint32_t> msi_queue_;
    std::function<void(uint32_t)> on_queued_;
    std::function<void(uint32_t)> on_delivered_;
};

class PitCmosPs2 : public IIoDevice {
public:
    PitCmosPs2(IIrqSink* irq, uint64_t ram_bytes, int rtc_offset_years = 0);
    const char* Name() const override { return "PIT+CMOS+PS2"; }
    uint64_t Read(uint64_t offset, uint32_t size) override;
    void Write(uint64_t offset, uint32_t size, uint64_t value) override;
    void PushScancode(uint8_t sc);
    void PushMouseEvent(int dx, int dy, uint8_t buttons, int wheel = 0);

private:
    IIrqSink* irq_ = nullptr;
    uint64_t ram_bytes_ = 0;
    int rtc_offset_years_ = 0; // live-test rtc-skew fault (v2.5.0)
    std::mutex mtx_;
    uint8_t cmos_index_ = 0;
    uint8_t cmos_reg_a_ = 0x26;
    uint8_t cmos_reg_b_ = 0x02;
    uint8_t port61_ = 0;
    uint8_t a20_ = 0x02;
    uint8_t ps2_cmd_ = 0;
    uint8_t ps2_cfg_ = 0x45;
    bool mouse_reporting_ = true;
    bool mouse_expect_param_ = false;
    uint8_t mouse_param_cmd_ = 0;
    uint8_t mouse_id_ = 0; // 0 = standard 3-byte PS/2, 3 = IntelliMouse 4-byte wheel
    uint8_t mouse_rate_hist_[3] = { 0, 0, 0 };
    std::vector<uint8_t> kbd_fifo_;
    std::vector<uint8_t> mouse_fifo_;
    uint32_t pit_counter_ = 0xFFFF;
};

// VirtIO 1.1 Modern PCI Base + Split Virtqueue
class VirtioPciDevice : public IPciDevice, public IIoDevice {
public:
    VirtioPciDevice(uint16_t virtio_device_id, GuestMemory& mem, IIrqSink& irq, uint32_t gsi);
    uint16_t VendorId() const override { return 0x1AF4; }
    uint16_t DeviceId() const override { return (uint16_t)(0x1040 + virtio_dev_id_); }
    uint8_t  ClassCode() const override { return 0x01; }
    uint8_t  SubClass() const override { return 0x00; }

    void OnBarMapped(int bar_index, uint64_t addr, uint64_t size, bool is_io) override;
    uint64_t Read(uint64_t offset, uint32_t size) override;
    void Write(uint64_t offset, uint32_t size, uint64_t value) override;

protected:
    struct Queue {
        uint16_t size = 128;
        uint16_t ready = 0;
        uint16_t last_avail_idx = 0;
        uint64_t desc_addr = 0;
        uint64_t avail_addr = 0;
        uint64_t used_addr = 0;
    };

    struct DescChainBuf {
        uint64_t addr = 0;
        uint32_t len = 0;
        bool writable = false;
    };

    virtual uint64_t DeviceFeatures() const { return (1ULL << 32); /* VIRTIO_F_VERSION_1 */ }
    virtual uint32_t ReadDeviceConfig(uint64_t offset, uint32_t size) { (void)offset; (void)size; return 0; }
    virtual void     WriteDeviceConfig(uint64_t offset, uint32_t size, uint32_t val) { (void)offset; (void)size; (void)val; }
    virtual void     OnQueueNotify(uint16_t qidx) = 0;

    bool PopAvailChain(uint16_t qidx, uint16_t& head_idx, std::vector<DescChainBuf>& bufs);
    void PushUsed(uint16_t qidx, uint16_t head_idx, uint32_t written_len);
    void RaiseInterrupt();

    GuestMemory& mem_;
    IIrqSink& irq_;
    uint32_t gsi_ = 11;
    uint16_t virtio_dev_id_ = 0;
    uint32_t dev_feat_sel_ = 0;
    uint32_t drv_feat_sel_ = 0;
    uint64_t drv_features_ = 0;
    uint8_t  status_ = 0;
    uint8_t  isr_ = 0;
    uint16_t queue_sel_ = 0;
    std::vector<Queue> queues_;
};

// Concrete VirtIO Devices
class VirtioBlkDevice : public VirtioPciDevice {
public:
    VirtioBlkDevice(GuestMemory& mem, IIrqSink& irq, uint32_t gsi, std::unique_ptr<blk::IBlockDevice> disk);
    const char* Name() const override { return "virtio-blk"; }
    uint64_t ReadOps() const { return read_ops_.load(); }
    uint64_t WriteOps() const { return write_ops_.load(); }

protected:
    uint32_t ReadDeviceConfig(uint64_t offset, uint32_t size) override;
    void OnQueueNotify(uint16_t qidx) override;

private:
    std::unique_ptr<blk::IBlockDevice> disk_;
    std::atomic<uint64_t> read_ops_{0};
    std::atomic<uint64_t> write_ops_{0};
};

class VirtioScsiDevice : public VirtioPciDevice {
public:
    VirtioScsiDevice(GuestMemory& mem, IIrqSink& irq, uint32_t gsi);
    const char* Name() const override { return "virtio-scsi"; }
    bool HotAttachLun(int lun, std::unique_ptr<blk::IBlockDevice> disk);
    bool HotDetachLun(int lun);

protected:
    uint32_t ReadDeviceConfig(uint64_t offset, uint32_t size) override;
    void OnQueueNotify(uint16_t qidx) override;

private:
    std::mutex lun_mtx_;
    std::vector<std::unique_ptr<blk::IBlockDevice>> luns_;
};

class VirtioVsockDevice : public VirtioPciDevice {
public:
    VirtioVsockDevice(GuestMemory& mem, IIrqSink& irq, uint32_t gsi, uint32_t guest_cid);
    ~VirtioVsockDevice() override;
    const char* Name() const override { return "virtio-vsock"; }
    uint8_t ClassCode() const override { return 0x02; }
    uint32_t GuestCid() const { return guest_cid_; }

    // Host bridge API (used by nowared / WSLReloaded AF_HYPERV hook!)
    bool StartHostListener(uint16_t tcp_port);
    void StopHostListener();
    uint64_t RxBytes() const { return rx_bytes_.load(); }
    uint64_t TxBytes() const { return tx_bytes_.load(); }

protected:
    uint32_t ReadDeviceConfig(uint64_t offset, uint32_t size) override;
    void OnQueueNotify(uint16_t qidx) override;

private:
    uint32_t guest_cid_ = 3;
    std::atomic<bool> stop_listener_{false};
    std::thread listener_thread_;
    std::atomic<uint64_t> rx_bytes_{0};
    std::atomic<uint64_t> tx_bytes_{0};
    std::mutex pkt_mtx_;
    std::vector<std::vector<uint8_t>> host_to_guest_queue_;
};

class VirtioNetDevice : public VirtioPciDevice {
public:
    VirtioNetDevice(GuestMemory& mem, IIrqSink& irq, uint32_t gsi);
    const char* Name() const override { return "virtio-net"; }
    uint8_t ClassCode() const override { return 0x02; }

protected:
    uint64_t DeviceFeatures() const override { return (1ULL << 32) | (1ULL << 5); /* VERSION_1 | MAC */ }
    uint32_t ReadDeviceConfig(uint64_t offset, uint32_t size) override;
    void OnQueueNotify(uint16_t qidx) override;

private:
    uint8_t mac_[6] = { 0x52, 0x54, 0x00, 0x4E, 0x57, 0x01 };
};

// GPU Devices (declared here, implemented in src/gpu/)
class Svga3dPciDevice : public IPciDevice, public IIoDevice {
public:
    using BarMapCallback = std::function<void(int bar_index, uint64_t addr, uint64_t size, bool is_io)>;

    Svga3dPciDevice(GuestMemory& mem, gpu::FramebufferHub& fb, IIrqSink& irq, uint32_t gsi,
                    bool secondary_3d = false, uint32_t vram_mb = 128);
    ~Svga3dPciDevice() override;
    const char* Name() const override { return "NoWare-SVGA3D-DX11"; }
    uint16_t VendorId() const override { return 0x15AD; } // VMware SVGA-II PCI VID
    uint16_t DeviceId() const override { return 0x0405; } // SVGA-II PCI DID
    uint8_t  ClassCode() const override { return 0x03; }  // Display controller
    uint8_t  SubClass() const override { return secondary_3d_ ? 0x02 : 0x00; } // 0x02=3D controller (UEFI coexistence)

    void OnBarMapped(int bar_index, uint64_t addr, uint64_t size, bool is_io) override;
    void SetBarMapCallback(BarMapCallback cb) { bar_map_cb_ = std::move(cb); }
    IIoDevice* FifoMmioDevice();

    uint64_t Read(uint64_t offset, uint32_t size) override;
    void Write(uint64_t offset, uint32_t size, uint64_t value) override;

    bool InitHostD3D11();
    bool Is3dActive() const { return d3d11_ready_; }
    bool IsHardwareGpu() const;
    std::string AdapterName() const;
    uint64_t Commands3dProcessed() const;
    uint64_t FramesPresented() const;
    void RenderDemo3DFrame(float time_sec); // Renders real D3D11 hardware 3D frame into shared surface

private:
    struct Impl;
    GuestMemory& mem_;
    gpu::FramebufferHub& fb_;
    IIrqSink& irq_;
    uint32_t gsi_ = 10;
    bool secondary_3d_ = false;
    uint32_t vram_mb_ = 128;
    uint32_t index_reg_ = 0;
    uint32_t regs_[64]{};
    bool d3d11_ready_ = false;
    BarMapCallback bar_map_cb_;
    std::unique_ptr<Impl> impl_;
};

class VirtioGpuDevice : public VirtioPciDevice {
public:
    VirtioGpuDevice(GuestMemory& mem, gpu::FramebufferHub& fb, IIrqSink& irq, uint32_t gsi,
                    bool secondary_3d = false);
    ~VirtioGpuDevice() override;
    const char* Name() const override { return "virtio-gpu-2d3d"; }
    uint8_t ClassCode() const override { return 0x03; }
    uint8_t SubClass() const override { return secondary_3d_ ? 0x02 : 0x00; }

    bool InitHostD3D11();
    bool Is3dActive() const;
    bool IsHardwareGpu() const;
    std::string AdapterName() const;
    uint64_t Commands3dProcessed() const;
    uint64_t FramesPresented() const;

protected:
    uint64_t DeviceFeatures() const override { return (1ULL << 32) | (1ULL << 0); /* VERSION_1 | VIRGL */ }
    uint32_t ReadDeviceConfig(uint64_t offset, uint32_t size) override;
    void OnQueueNotify(uint16_t qidx) override;

private:
    struct Impl;
    gpu::FramebufferHub& fb_;
    bool secondary_3d_ = false;
    uint32_t width_ = 1024;
    uint32_t height_ = 768;
    std::unique_ptr<Impl> impl_;
};

// UEFI / Platform Factory Helpers (implemented in uefi_platform.cpp & storage_ide.cpp)
std::shared_ptr<IPciDevice> CreateI440fxHostBridge();
std::shared_ptr<IPciDevice> CreatePiix3IsaBridge();
std::shared_ptr<IPciDevice> CreatePiix4PmDevice(std::function<void()> on_shutdown, IIoDevice** out_io,
                                                std::function<void()>* out_power_btn = nullptr,
                                                IIrqSink* irq = nullptr);
std::unique_ptr<IIoDevice>  CreateQemuDebugConsole(std::function<void(char)> cb);
std::unique_ptr<IIoDevice>  CreateFwCfgDevice(GuestMemory& mem, uint64_t ram_size, uint16_t nb_cpus);
std::unique_ptr<IIoDevice>  CreateLocalApicMmio(IIrqSink* irq = nullptr, std::function<void()>* out_tick = nullptr,
                                                std::function<void(uint32_t, uint8_t)> on_sipi = {},
                                                InterruptController* ic = nullptr);
std::unique_ptr<IIoDevice>  CreateIoApicMmio(InterruptController* ic = nullptr);
std::unique_ptr<IIoDevice>  CreateHpetMmio(IIrqSink* irq = nullptr, std::function<void()>* out_tick = nullptr);
std::shared_ptr<IPciDevice> CreateBochsVgaDevice(uint8_t* vram, uint32_t vram_size, gpu::FramebufferHub& fb,
                                                 IIoDevice** out_io, std::function<void()>* out_flush,
                                                 std::function<void(uint64_t)> on_bar0_mapped = {});
std::unique_ptr<IIoDevice>  CreateIdeChannel(IIrqSink& irq, uint32_t gsi,
                                             std::unique_ptr<blk::IBlockDevice> master,
                                             std::unique_ptr<blk::IBlockDevice> slave);
std::shared_ptr<IPciDevice> CreatePiix3IdePci();
std::unique_ptr<IIoDevice>  CreateVtpm2CrbDevice();
std::shared_ptr<IPciDevice> CreateVirtioFsDevice(GuestMemory& mem, IIrqSink& irq, uint32_t gsi,
                                                 const std::string& tag, const std::wstring& host_dir);
std::shared_ptr<IPciDevice> CreateVirtioBalloonDevice(GuestMemory& mem, IIrqSink& irq, uint32_t gsi);
std::shared_ptr<IPciDevice> CreateVirtioSndDevice(GuestMemory& mem, IIrqSink& irq, uint32_t gsi);
std::shared_ptr<IPciDevice> CreateXhciUsbController(IIoDevice** out_io);

bool SaveVmSnapshotFile(const std::wstring& path, const GuestMemory& mem, accel::IVcpu& bsp,
                        uint32_t vcpu_count, uint64_t* out_file_bytes, std::string* err = nullptr);
bool RestoreVmSnapshotFile(const std::wstring& path, GuestMemory& mem, accel::IVcpu& bsp, std::string* err = nullptr);

// Firmware / Kernel Loaders
bool LoadUefiFirmware(
    accel::IVmAccel& accel,
    GuestMemory& mem,
    accel::IVcpu& bsp,
    const std::wstring& code_path,
    const std::wstring& vars_path,
    void** out_rom_alloc,
    uint64_t* out_rom_size,
    std::string* err = nullptr);

bool LoadLinuxBzImage(
    GuestMemory& mem,
    accel::IVcpu& bsp,
    const std::wstring& kernel_path,
    const std::wstring& initrd_path,
    const std::string& cmdline,
    std::string* err = nullptr);

bool LoadBuiltInBootMonitor(
    GuestMemory& mem,
    accel::IVcpu& bsp,
    const VmConfig& cfg,
    std::string* err = nullptr);

class PortAliasDevice : public IIoDevice {
public:
    PortAliasDevice(IIoDevice* target, uint64_t base_port) : target_(target), base_(base_port) {}
    const char* Name() const override { return target_->Name(); }
    uint64_t Read(uint64_t offset, uint32_t size) override { return target_->Read(base_ + offset, size); }
    void Write(uint64_t offset, uint32_t size, uint64_t value) override { target_->Write(base_ + offset, size, value); }
private:
    IIoDevice* target_;
    uint64_t base_;
};

// Master VM Machine Orchestrator
class VmMachine {
public:
    explicit VmMachine(const VmConfig& cfg);
    ~VmMachine();

    bool Start(std::string* err = nullptr);
    void Stop();
    void Pause(bool pause);

    bool HotAttachDisk(int lun, const std::wstring& path, bool read_only, std::string* err = nullptr);
    bool HotDetachDisk(int lun);

    bool SaveSnapshot(const std::wstring& path, uint64_t* out_bytes = nullptr, std::string* err = nullptr);
    bool RestoreSnapshot(const std::wstring& path, std::string* err = nullptr);
    bool SuspendToDisk(const std::wstring& path, uint64_t* out_bytes = nullptr, std::string* err = nullptr);
    bool Reset(std::string* err = nullptr);
    void SendAcpiPowerButton();

    void SendKey(uint8_t scancode);
    void SendExtendedKey(uint8_t scancode, bool is_extended);
    void SendCtrlAltDel();
    void SendMouse(int dx, int dy, uint16_t abs_x, uint16_t abs_y, uint8_t buttons, int wheel = 0);
    void SendSerialInput(const std::string& text);
    void SetSerialOutputCallback(Uart16550::TxCallback cb);
    void SetGuestClipboardText(const std::string& text);
    bool HandleVmwareBackdoor(nw_regs& regs);
    uint32_t ActiveVcpuCount() const { return active_vcpus_.load(); }

    gpu::FramebufferHub& Display() { return fb_; }
    VmTelemetry GetTelemetry() const;
    std::string DebugSnapshot() const;
    const VmConfig& Config() const { return cfg_; }

private:
    void VcpuThreadMain(uint32_t idx);
    void StartApVcpu(uint32_t ap_id, uint8_t sipi_vector);
    void CleanupResources();

    VmConfig cfg_;
    std::unique_ptr<accel::IVmAccel> accel_;
    GuestMemory mem_;
    AddressSpace pio_;
    AddressSpace mmio_;
    std::unique_ptr<InterruptController> irq_;
    std::unique_ptr<PciBus> pci_;
    std::unique_ptr<Uart16550> uart_;
    std::unique_ptr<PitCmosPs2> legacy_;
    std::unique_ptr<IIoDevice> dbgcon_;
    std::unique_ptr<IIoDevice> fw_cfg_;
    std::unique_ptr<IIoDevice> lapic_;
    std::unique_ptr<IIoDevice> ioapic_;
    std::unique_ptr<IIoDevice> hpet_;
    std::unique_ptr<IIoDevice> ide0_;
    std::unique_ptr<IIoDevice> ide1_;
    std::unique_ptr<IIoDevice> vtpm2_;
    std::vector<std::shared_ptr<IPciDevice>> extra_pci_devs_;
    std::vector<std::unique_ptr<IIoDevice>> port_aliases_;
    std::function<void()> bochs_vga_flush_;
    std::function<void()> lapic_tick_;
    std::function<void()> hpet_tick_;
    std::function<void()> acpi_pwr_btn_;
    std::function<void(uint32_t, uint32_t)> vbox_set_mouse_;
    std::function<void(uint32_t, uint32_t)> vbox_set_display_;
    std::mutex smp_mtx_;
    std::atomic<uint32_t> active_vcpus_{0};
    bool ap_started_[16]{};

    // VMware Tools 0x5658 Backdoor + VMMouse absolute pointer state
    std::mutex bdoor_mtx_;
    uint16_t vmmouse_x_ = 32768;
    uint16_t vmmouse_y_ = 32768;
    uint8_t  vmmouse_buttons_ = 0;
    int      vmmouse_wheel_ = 0;
    bool     vmmouse_dirty_ = false;
    bool     vmmouse_abs_enabled_ = false;
    uint32_t vmmouse_id_pending_ = 0;
    std::string bdoor_clip_;
    size_t   bdoor_clip_pos_ = 0;
    void* rom_alloc_ = nullptr;
    uint64_t rom_size_ = 0;
    void* vram_alloc_ = nullptr;
    uint32_t vram_size_ = 0;
    std::shared_ptr<VirtioScsiDevice> scsi_;
    std::shared_ptr<VirtioVsockDevice> vsock_;
    std::shared_ptr<Svga3dPciDevice> svga3d_;
    std::shared_ptr<VirtioGpuDevice> vgpu_;
    std::vector<std::shared_ptr<VirtioBlkDevice>> blk_devs_;
    std::vector<std::unique_ptr<accel::IVcpu>> vcpus_;
    std::vector<std::thread> vcpu_threads_;

    gpu::FramebufferHub fb_;
    Uart16550::TxCallback serial_cb_;
    bool nested_virt_active_ = false;
    std::atomic<bool> running_{false};
    std::atomic<bool> paused_{false};
    std::atomic<uint64_t> exits_{0};
    std::atomic<uint64_t> io_exits_{0};
    std::atomic<uint64_t> mmio_exits_{0};
    std::atomic<uint64_t> hlt_exits_{0};
    std::atomic<uint64_t> last_mmio_gpa_{0};
    std::atomic<uint64_t> last_mmio_rip_{0};
    std::atomic<uint16_t> last_io_port_{0};
    std::atomic<uint64_t> last_rip_{0};
};

} // namespace noware::vmm
