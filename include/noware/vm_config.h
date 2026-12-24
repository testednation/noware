#pragma once

#include "accelerator.h"
#include "block.h"
#include "gpu.h"
#include <cstdint>
#include <string>
#include <vector>

namespace noware {

struct DiskAttachment {
    std::wstring path;
    blk::DiskFormat format = blk::DiskFormat::Auto;
    std::string bus = "virtio-blk"; // "virtio-blk", "virtio-scsi", "ide", "ahci" (alias "sata"), "nvme"
    int lun = 0;
    bool read_only = false;
    bool use_cow_overlay = false;
    std::wstring cow_path;
};

enum class FirmwareMode {
    Uefi,           // Full EDK2 OVMF x64 UEFI firmware (OVMF_CODE.fd + OVMF_VARS.fd)
    DirectLinux,    // Fast direct Linux bzImage + initramfs boot
    BuiltInMonitor, // Lightweight built-in VT-x boot monitor + SVGA3D test scene
    LegacyBios,     // CSM-style real-mode BIOS boot (v2.6.1, soft-x86 engine)
};

struct VmConfig {
    std::wstring id;
    std::wstring name = L"NoWare VM";
    std::wstring vm_dir;

    uint32_t vcpus = 2;
    uint64_t memory_mb = 2048;

    accel::AccelKind accelerator = accel::AccelKind::Auto;
    gpu::GpuMode gpu_mode = gpu::GpuMode::Svga3d;
    FirmwareMode firmware = FirmwareMode::Uefi;
    bool enable_3d = true;
    uint32_t vram_mb = 128;
    bool enable_nested_virt = false;
    bool enable_tpm2 = true;
    bool enable_audio = true;
    bool enable_usb_xhci = true;
    bool enable_balloon = true;
    bool enable_vsock = true;
    // Live Hardware Boot Test device toggles (v2.4.0). Defaults preserve the
    // pre-2.4.0 always-on behaviour; strict bare-metal profiles turn the
    // hypervisor-only devices off so missing inbox drivers surface.
    bool enable_secure_boot = false;   // profile asks for Secure Boot (v2.6.1 gate enforces)
    std::string secure_boot_mode;      // ""=profile default | "enforce" | "off" | "setup"
    std::wstring secure_boot_store_path; // hash db/dbx store file (empty = empty store)
    uint8_t bios_boot_drive = 0x80;    // DL at BIOS boot-sector entry
    bool enable_virtio_fs = true;      // VirtIO-FS shared folder device
    bool enable_vbox_guest = true;     // VirtualBox VMMDev 80EE:CAFE device
    bool enable_vmware_backdoor = true;// VMware 0x5658 "VMXh" backdoor
    bool enable_virtio_scsi = true;    // VirtIO-SCSI controller (strict profiles turn it off)
    std::string net_device = "virtio-net"; // "virtio-net" | "e1000" (82540EM) | "none"
    std::string mac_address;           // optional "52:54:00:12:34:56"; empty = default per NIC
    uint32_t vsock_cid = 3;
    std::wstring shared_folder_path = L"C:\\Users\\Administrator\\Documents\\NoWareShare";

    // Firmware / Direct Boot
    std::wstring ovmf_code_path = L"C:\\Users\\Administrator\\Documents\\NoWare\\firmware\\OVMF_CODE.fd";
    std::wstring ovmf_vars_path = L"C:\\Users\\Administrator\\Documents\\NoWare\\firmware\\OVMF_VARS.fd";
    std::wstring kernel_path;      // Direct Linux bzImage (optional, fast WSL boot)
    std::wstring initrd_path;      // Direct Linux initramfs
    std::string  kernel_cmdline = "earlyprintk=serial,0x3f8,115200 console=ttyS0,115200 nokaslr root=/dev/vda rw";
    std::wstring bios_path;        // SeaBIOS legacy image (optional)
    std::wstring iso_path;         // Bootable CD-ROM ISO

    // Storage
    std::vector<DiskAttachment> disks;

    // Network
    bool enable_net = true;
    std::string net_mode = "nat";  // "nat" (SLIRP), "bridged" (WinTun), "none"

    // Serial & Display
    std::wstring serial_log_path;
    bool headless = false;

    // Live-test P1 (v2.5.0): CMOS RTC year offset for the rtc-skew fault
    // (0 = host time), and an overlay-only fault scenario name applied by
    // vm_machine to the first disk's CoW overlay after wrapping (never to
    // the read-only base). Empty = no fault.
    int rtc_offset_years = 0;
    std::string live_fault;
};

} // namespace noware
