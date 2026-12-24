#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "noware/vmm.h"
#include "noware/devices.h"
#include "noware/features.h"
#include "noware/ipc.h"
#include "noware/virtualbox_parity.h"
#include "noware/live_p1.h"
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace noware::net {
bool ProcessGuestEthernetFrame(const uint8_t* frame, size_t len, std::vector<uint8_t>& reply);
}

namespace noware::vmm {

namespace {

// Translate guest virtual address -> guest physical address for String I/O (REP INS/OUTS)
bool TranslateGva(const GuestMemory& mem, const nw_sregs& sr, uint64_t gva, uint64_t& out_gpa) {
    if ((sr.cr0 & (1ULL << 31)) == 0) {
        out_gpa = gva;
        return true;
    }
    if (sr.efer & (1ULL << 10)) { // 64-bit 4-level paging
        uint64_t pml4e = 0, pdpte = 0, pde = 0, pte = 0;
        if (!mem.Read((sr.cr3 & 0x000FFFFFFFFFF000ULL) + (((gva >> 39) & 0x1FF) * 8), &pml4e, 8) || !(pml4e & 1)) return false;
        if (!mem.Read((pml4e & 0x000FFFFFFFFFF000ULL) + (((gva >> 30) & 0x1FF) * 8), &pdpte, 8) || !(pdpte & 1)) return false;
        if (pdpte & 0x80) { out_gpa = (pdpte & 0x000FFFFFC0000000ULL) | (gva & 0x3FFFFFFFULL); return true; }
        if (!mem.Read((pdpte & 0x000FFFFFFFFFF000ULL) + (((gva >> 21) & 0x1FF) * 8), &pde, 8) || !(pde & 1)) return false;
        if (pde & 0x80) { out_gpa = (pde & 0x000FFFFFFFE00000ULL) | (gva & 0x1FFFFFULL); return true; }
        if (!mem.Read((pde & 0x000FFFFFFFFFF000ULL) + (((gva >> 12) & 0x1FF) * 8), &pte, 8) || !(pte & 1)) return false;
        out_gpa = (pte & 0x000FFFFFFFFFF000ULL) | (gva & 0xFFFULL);
        return true;
    }
    if (sr.cr4 & (1ULL << 5)) { // 32-bit PAE
        uint64_t pdpte = 0, pde = 0, pte = 0;
        if (!mem.Read((sr.cr3 & 0xFFFFFFE0ULL) + (((gva >> 30) & 3) * 8), &pdpte, 8) || !(pdpte & 1)) return false;
        if (!mem.Read((pdpte & 0x000FFFFFFFFFF000ULL) + (((gva >> 21) & 0x1FF) * 8), &pde, 8) || !(pde & 1)) return false;
        if (pde & 0x80) { out_gpa = (pde & 0x000FFFFFFFE00000ULL) | (gva & 0x1FFFFFULL); return true; }
        if (!mem.Read((pde & 0x000FFFFFFFFFF000ULL) + (((gva >> 12) & 0x1FF) * 8), &pte, 8) || !(pte & 1)) return false;
        out_gpa = (pte & 0x000FFFFFFFFFF000ULL) | (gva & 0xFFFULL);
        return true;
    }
    uint32_t pde = 0, pte = 0;
    if (!mem.Read((sr.cr3 & 0xFFFFF000u) + (((gva >> 22) & 0x3FF) * 4), &pde, 4) || !(pde & 1)) return false;
    if ((sr.cr4 & 0x10) && (pde & 0x80)) { out_gpa = (pde & 0xFFC00000u) | (gva & 0x3FFFFFu); return true; }
    if (!mem.Read((pde & 0xFFFFF000u) + (((gva >> 12) & 0x3FF) * 4), &pte, 4) || !(pte & 1)) return false;
    out_gpa = (pte & 0xFFFFF000u) | (gva & 0xFFFu);
    return true;
}

} // namespace

VmMachine::VmMachine(const VmConfig& cfg) : cfg_(cfg) {}

VmMachine::~VmMachine() { Stop(); }

void VmMachine::SetSerialOutputCallback(Uart16550::TxCallback cb) {
    serial_cb_ = std::move(cb);
    if (uart_) uart_->SetTxCallback(serial_cb_);
}

bool VmMachine::Start(std::string* err) {
    if (running_.load()) return true;
    CleanupResources();

    struct StartRollback {
        VmMachine* self;
        bool armed = true;
        ~StartRollback() { if (armed) self->CleanupResources(); }
    } rollback{ this, true };

    accel_ = accel::CreateAccelerator(cfg_.accelerator, err);
    if (!accel_) return false;

    nested_virt_active_ = false;
    if (cfg_.enable_nested_virt) {
        std::string nest_err;
        if (accel_->SetNestedVirtualization(true, &nest_err)) {
            nested_virt_active_ = true;
        } else if (serial_cb_) {
            std::string note = "[NoWare VMM] Nested VT-x requested but unavailable: " + nest_err + "\r\n";
            for (char c : note) serial_cb_(c);
        }
    }

    uint64_t ram_bytes = cfg_.memory_mb * 1024ULL * 1024ULL;
    if (ram_bytes < 64ULL * 1024 * 1024) ram_bytes = 64ULL * 1024 * 1024;
    if (ram_bytes > 0xB0000000ULL) ram_bytes = 0xB0000000ULL; // Keep below 3GB PCI MMIO hole
    if (!mem_.Allocate(ram_bytes, err)) return false;

    // Map guest RAM in 512MB-max EPT slots so Ring-0 MDL limits are always respected
    uint64_t mapped = 0;
    uint32_t slot = 0;
    while (mapped < ram_bytes) {
        uint64_t chunk = std::min<uint64_t>(ram_bytes - mapped, 512ULL * 1024 * 1024);
        if (!accel_->SetMemoryRegion(slot++, mapped, chunk, mem_.Base() + mapped, 0, err)) return false;
        mapped += chunk;
    }

    // Allocate & EPT-map 16 MB Linear Framebuffer VRAM at 0xE0000000 (for UEFI GOP / Bochs VBE!)
    vram_size_ = 16 * 1024 * 1024;
    vram_alloc_ = VirtualAlloc(nullptr, vram_size_, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (vram_alloc_) {
        std::memset(vram_alloc_, 0, vram_size_);
        accel_->SetMemoryRegion(18, 0xE0000000ULL, vram_size_, vram_alloc_, 0, nullptr);
    }

    // Initialize platform chipset & buses
    irq_ = std::make_unique<InterruptController>();
    pci_ = std::make_unique<PciBus>(pio_, mmio_);
    uart_ = std::make_unique<Uart16550>(irq_.get(), 4);
    if (serial_cb_) uart_->SetTxCallback(serial_cb_);
    legacy_ = std::make_unique<PitCmosPs2>(irq_.get(), ram_bytes, cfg_.rtc_offset_years);
    dbgcon_ = CreateQemuDebugConsole([this](char c) {
        if (serial_cb_) serial_cb_(c);
    });
    // Wire Local APIC timer ticks + SMP INIT-SIPI-SIPI AP vCPU startup
    uint32_t ncpus_cfg = (cfg_.vcpus > 0 && cfg_.vcpus <= 16) ? cfg_.vcpus : 1;
    fw_cfg_ = CreateFwCfgDevice(mem_, ram_bytes, 1); // Keep OVMF PEI single-BSP fast; SMP APs wake dynamically via SIPI!
    lapic_  = CreateLocalApicMmio(irq_.get(), &lapic_tick_, [this](uint32_t ap_id, uint8_t vec) {
        StartApVcpu(ap_id, vec);
    }, irq_.get());
    ioapic_ = CreateIoApicMmio(irq_.get());
    hpet_   = CreateHpetMmio(irq_.get(), &hpet_tick_);
    (void)ncpus_cfg;

    // Register legacy PC + UEFI platform I/O ports (preserving absolute port numbers for multi-range devices!)
    auto reg_alias = [&](uint64_t base, uint64_t size, IIoDevice* target) {
        auto a = std::make_unique<PortAliasDevice>(target, base);
        pio_.Register(base, size, a.get());
        port_aliases_.push_back(std::move(a));
    };
    reg_alias(0x020, 0x02, irq_.get());
    reg_alias(0x0A0, 0x02, irq_.get());
    reg_alias(0x040, 0x04, legacy_.get());
    reg_alias(0x060, 0x05, legacy_.get());
    reg_alias(0x070, 0x02, legacy_.get());
    reg_alias(0x092, 0x01, legacy_.get());
    pio_.Register(0x3F8, 0x08, uart_.get());
    pio_.Register(0x402, 0x01, dbgcon_.get());
    pio_.Register(0x510, 0x0C, fw_cfg_.get());
    pio_.Register(0xCF8, 0x08, pci_.get());

    // Register APIC, HPET & vTPM 2.0 CRB MMIO
    mmio_.Register(0xFEC00000ULL, 0x1000, ioapic_.get());
    mmio_.Register(0xFED00000ULL, 0x0400, hpet_.get());
    mmio_.Register(0xFEE00000ULL, 0x1000, lapic_.get());
    if (cfg_.enable_tpm2) {
        vtpm2_ = CreateVtpm2CrbDevice();
        mmio_.Register(0xFED40000ULL, 0x5000, vtpm2_.get());
    }

    // Attach i440FX Host Bridge (0:0.0), PIIX3 ISA (0:1.0), PIIX3 IDE (0:1.1), PIIX4 ACPI PM (0:1.3)
    pci_->AttachDeviceFn(0, 0, CreateI440fxHostBridge(), false);
    pci_->AttachDeviceFn(1, 0, CreatePiix3IsaBridge(), false);
    pci_->AttachDeviceFn(1, 1, CreatePiix3IdePci(), false);
    IIoDevice* pm_io = nullptr;
    pci_->AttachDeviceFn(1, 3, CreatePiix4PmDevice([this]() { running_.store(false); }, &pm_io, &acpi_pwr_btn_, irq_.get()), false);
    if (pm_io) pio_.Register(0x0600, 0x40, pm_io);

    // Attach Bochs/QEMU UEFI GOP VGA at PCI 0:2.0 (so OVMF QemuVideoDxe lights up 1280x800/1024x768 GOP graphics!)
    // Dynamically remap EPT VRAM slot 18 whenever OVMF PCI Bus Driver relocates BAR0!
    IIoDevice* bochs_vbe_io = nullptr;
    auto bochs_vga = CreateBochsVgaDevice(
        static_cast<uint8_t*>(vram_alloc_), vram_size_, fb_, &bochs_vbe_io, &bochs_vga_flush_,
        [this](uint64_t new_bar0) {
            if (accel_ && vram_alloc_ && (new_bar0 & 0xFFFULL) == 0) {
                std::string e;
                accel_->SetMemoryRegion(18, new_bar0, vram_size_, vram_alloc_, 0, &e);
            }
        });
    pci_->AttachDeviceFn(2, 0, bochs_vga, false);
    if (bochs_vbe_io) pio_.Register(0x01CE, 0x03, bochs_vbe_io);

    // Attach 3D GPU (SVGA3D-DX11 or VirtIO-GPU 2D/3D) at PCI 0:3.0.
    // In UEFI mode with 3D enabled, attach as PCI subclass 0x02 (3D Controller) so OVMF
    // QemuVideoDxe and Windows GOP cleanly drive the single 16 MB Bochs linear framebuffer
    // at 00:02.0 while the guest OS loads hardware 3D acceleration on 00:03.0.
    uint8_t next_pci_dev = 3;
    bool attach_3d_gpu = (cfg_.firmware != FirmwareMode::Uefi) || cfg_.enable_3d;
    bool secondary_3d = (cfg_.firmware == FirmwareMode::Uefi);
    if (attach_3d_gpu) {
        if (cfg_.gpu_mode == gpu::GpuMode::Svga3d) {
            svga3d_ = std::make_shared<Svga3dPciDevice>(mem_, fb_, *irq_, 10, secondary_3d, cfg_.vram_mb);
            if (cfg_.enable_3d) svga3d_->InitHostD3D11();
            auto last_fifo_bar = std::make_shared<uint64_t>(0xE8000000ULL);
            mmio_.Register(*last_fifo_bar, 0x00200000ULL, svga3d_->FifoMmioDevice());
            svga3d_->SetBarMapCallback([this, last_fifo_bar](int bar_idx, uint64_t addr, uint64_t size, bool is_io) {
                if (is_io || bar_idx != 2 || addr == 0 || !svga3d_) return;
                if (*last_fifo_bar && *last_fifo_bar != addr) mmio_.Unregister(*last_fifo_bar);
                mmio_.Register(addr, size, svga3d_->FifoMmioDevice());
                *last_fifo_bar = addr;
            });
            pci_->AttachDevice(next_pci_dev, svga3d_);
            mmio_.Register(0xC0000000ULL + (uint64_t)next_pci_dev * 0x100000ULL, 0x10000, svga3d_.get());
            pio_.Register(0x1070, 0x08, svga3d_.get());
            next_pci_dev++;
        } else {
            vgpu_ = std::make_shared<VirtioGpuDevice>(mem_, fb_, *irq_, 10, secondary_3d);
            if (cfg_.enable_3d) vgpu_->InitHostD3D11();
            pci_->AttachDevice(next_pci_dev, vgpu_);
            mmio_.Register(0xC0000000ULL + (uint64_t)next_pci_dev * 0x100000ULL, 0x10000, vgpu_.get());
            next_pci_dev++;
        }
    }

    // Attach VirtIO-SCSI controller (live hotplug for WSLReloaded/Docker!).
    // Strict bare-metal profiles disable it; an explicit virtio-scsi disk
    // still gets its controller.
    bool need_scsi = cfg_.enable_virtio_scsi;
    for (const auto& da : cfg_.disks) if (da.bus == "virtio-scsi") need_scsi = true;
    if (need_scsi) {
        scsi_ = std::make_shared<VirtioScsiDevice>(mem_, *irq_, 11);
        pci_->AttachDevice(next_pci_dev, scsi_);
        mmio_.Register(0xC0000000ULL + (uint64_t)next_pci_dev * 0x100000ULL, 0x10000, scsi_.get());
        next_pci_dev++;
    }

    // Real PC-class controllers (AHCI/NVMe/e1000): BAR relocation by
    // firmware/OS re-registers the MMIO window via the bar callback.
    auto attach_mmio_pci = [&](std::shared_ptr<IPciDevice> dev, IIoDevice* io,
                               int bar_index, uint64_t bar_size) {
        auto last = std::make_shared<uint64_t>(0);
        auto set_cb = [&](auto* concrete) {
            concrete->SetBarMapCallback([this, io, last](int, uint64_t addr, uint64_t size, bool is_io) {
                if (is_io || addr == 0) return;
                if (*last && *last != addr) mmio_.Unregister(*last);
                mmio_.Register(addr, size, io);
                *last = addr;
            });
        };
        if (auto* p = dynamic_cast<AhciController*>(dev.get())) set_cb(p);
        else if (auto* p = dynamic_cast<NvmeController*>(dev.get())) set_cb(p);
        else if (auto* p = dynamic_cast<E1000Nic*>(dev.get())) set_cb(p);
        uint32_t preset = 0xC0000000u + (uint32_t)next_pci_dev * 0x100000u;
        pci_->AttachDevice(next_pci_dev, dev); // presets BAR0 to `preset`
        if (bar_index != 0) dev->ConfigWrite((uint16_t)(0x10 + bar_index * 4), 4, preset);
        (void)bar_size;
        extra_pci_devs_.push_back(dev);
        next_pci_dev++;
    };

    // Attach disks: AHCI/NVMe buses go to the real controllers (v2.6.1);
    // IDE slots [0..3] keep OVMF booting images/ISO and carry live-test
    // multi-disk (disk1/disk2) when bus=ide — never a virtio fallback in a
    // bare-metal profile.
    std::unique_ptr<blk::IBlockDevice> ide_slots[4];
    std::vector<std::unique_ptr<blk::IBlockDevice>> ahci_disks;
    std::vector<std::unique_ptr<blk::IBlockDevice>> nvme_disks;
    bool want_ahci = false;
    for (const auto& da : cfg_.disks)
        if (da.bus == "ahci" || da.bus == "sata") want_ahci = true;

    if (!cfg_.iso_path.empty()) {
        auto iso = blk::OpenDisk(cfg_.iso_path, true, blk::DiskFormat::Iso, err);
        if (!iso) return false;
        if (want_ahci) ahci_disks.push_back(std::move(iso)); // ATAPI on AHCI
        else ide_slots[2] = std::move(iso);
    }

    bool live_fault_applied = false;
    for (const auto& da : cfg_.disks) {
        auto disk = blk::OpenDisk(da.path, da.read_only || da.use_cow_overlay, da.format, err);
        if (!disk) return false;
        if (da.use_cow_overlay) {
            disk = blk::OpenCowOverlay(std::move(disk), da.cow_path, 65536, err);
            if (!disk) return false;
        }
        // Overlay-only fault injection (v2.5.0): applied to the first disk's
        // CoW overlay device only. The base was opened read-only above and
        // is never written. Unsupported/unappliable faults fail the start
        // honestly instead of booting unfaulted and faking the scenario.
        if (!cfg_.live_fault.empty() && !live_fault_applied) {
            if (!da.use_cow_overlay) {
                if (err) *err = "live-test fault requires a CoW overlay; "
                                "refusing to write the base disk";
                return false;
            }
            livehw::FaultScenario fault;
            if (!livehw::ParseFault(cfg_.live_fault, &fault)) {
                if (err) *err = "unknown live-test fault scenario: " + cfg_.live_fault;
                return false;
            }
            auto fr = livehw::ApplyFaultToOverlay(*disk, fault);
            if (fr.unsupported || (!fr.applied && !fr.detail.empty())) {
                if (err) *err = "live-test fault '" + cfg_.live_fault +
                                "' could not be applied: " + fr.detail;
                return false;
            }
            live_fault_applied = true;
        }
        if (da.bus == "ahci" || da.bus == "sata") {
            if (ahci_disks.size() >= (size_t)AhciController::kPorts) {
                if (err) *err = "more AHCI disks than controller ports (6)";
                return false;
            }
            ahci_disks.push_back(std::move(disk));
            continue;
        }
        if (da.bus == "nvme") {
            nvme_disks.push_back(std::move(disk));
            continue;
        }
        bool want_ide = da.bus == "ide" ||
            (!ide_slots[0] && cfg_.firmware == FirmwareMode::Uefi &&
             da.bus != "virtio-scsi");
        if (want_ide) {
            bool placed = false;
            for (auto& slot : ide_slots) {
                if (!slot) { slot = std::move(disk); placed = true; break; }
            }
            if (placed) continue;
            if (err) *err = "more than 4 IDE disks (live-test supports disk + disk2)";
            return false;
        }
        if (da.bus == "virtio-scsi" && scsi_) {
            scsi_->HotAttachLun(da.lun, std::move(disk));
        } else {
            auto blk_dev = std::make_shared<VirtioBlkDevice>(mem_, *irq_, 11, std::move(disk));
            pci_->AttachDevice(next_pci_dev, blk_dev);
            mmio_.Register(0xC0000000ULL + (uint64_t)next_pci_dev * 0x100000ULL, 0x10000, blk_dev.get());
            blk_devs_.push_back(blk_dev);
            next_pci_dev++;
        }
    }

    if (!ahci_disks.empty()) {
        auto ahci = std::make_shared<AhciController>(mem_, *irq_, 11);
        for (size_t i = 0; i < ahci_disks.size() && i < (size_t)AhciController::kPorts; ++i)
            ahci->AttachDisk((int)i, std::move(ahci_disks[i]));
        attach_mmio_pci(ahci, ahci.get(), 5, 0x1000);
    }
    for (auto& d : nvme_disks) {
        auto nvme = std::make_shared<NvmeController>(mem_, *irq_, 11, std::move(d));
        attach_mmio_pci(nvme, nvme.get(), 0, 0x4000);
    }

    ide0_ = CreateIdeChannel(*irq_, 14, std::move(ide_slots[0]), std::move(ide_slots[1]));
    ide1_ = CreateIdeChannel(*irq_, 15, std::move(ide_slots[2]), std::move(ide_slots[3]));
    pio_.Register(0x01F0, 0x08, ide0_.get());
    pio_.Register(0x0170, 0x08, ide1_.get());
    // IDE Alternate Status / Device Control ports (0x3F6 primary, 0x376 secondary) map to offset 7 (status)
    reg_alias(0x03F6, 0x01, ide0_.get());
    reg_alias(0x0376, 0x01, ide1_.get());

    // Attach VirtIO-VSOCK (for WSLReloaded AF_HYPERV -> AF_VSOCK bridge!)
    if (cfg_.enable_vsock) {
        vsock_ = std::make_shared<VirtioVsockDevice>(mem_, *irq_, 12, cfg_.vsock_cid);
        pci_->AttachDevice(next_pci_dev, vsock_);
        mmio_.Register(0xC0000000ULL + (uint64_t)next_pci_dev * 0x100000ULL, 0x10000, vsock_.get());
        vsock_->StartHostListener(ipc::kDefaultVsockTcpPort);
        next_pci_dev++;
    }

    // Attach NIC: e1000 (82540EM, inbox-driver class) or VirtIO-Net,
    // both backed by Zero-Config User-Mode SLIRP NAT/DHCP/ARP/ICMP!
    if (cfg_.enable_net && cfg_.net_device == "e1000") {
        std::array<uint8_t, 6> mac = {0x52, 0x54, 0x00, 0x4E, 0x57, 0x02};
        if (cfg_.mac_address.size() == 17) { // "52:54:00:12:34:56"
            for (int i = 0; i < 6; ++i) {
                unsigned v = 0;
                if (std::sscanf(cfg_.mac_address.c_str() + i * 3, "%2x", &v) == 1)
                    mac[i] = (uint8_t)v;
            }
        }
        auto nic = std::make_shared<E1000Nic>(mem_, *irq_, 13, mac,
            [](const uint8_t* frame, size_t len, std::vector<uint8_t>& reply) {
                return net::ProcessGuestEthernetFrame(frame, len, reply);
            });
        attach_mmio_pci(nic, nic.get(), 0, 0x20000);
    } else if (cfg_.enable_net && cfg_.net_device != "none") {
        auto net_dev = std::make_shared<VirtioNetDevice>(mem_, *irq_, 13);
        pci_->AttachDevice(next_pci_dev, net_dev);
        mmio_.Register(0xC0000000ULL + (uint64_t)next_pci_dev * 0x100000ULL, 0x10000, net_dev.get());
        extra_pci_devs_.push_back(net_dev);
        next_pci_dev++;
    }

    // Attach VirtIO-FS Shared Folder, VirtIO-Balloon, VirtIO-SND Audio, USB 3.0 xHCI
    if (cfg_.enable_virtio_fs) {
        std::wstring share_dir = cfg_.shared_folder_path;
        if (share_dir.empty()) {
            share_dir = noware::features::GetNoWareDataRoot() + L"\\share";
        }
        auto fs_dev = CreateVirtioFsDevice(mem_, *irq_, 11, "noware", share_dir);
        pci_->AttachDevice(next_pci_dev, fs_dev);
        extra_pci_devs_.push_back(fs_dev);
        next_pci_dev++;
    }
    if (cfg_.enable_balloon) {
        auto bal = CreateVirtioBalloonDevice(mem_, *irq_, 11);
        pci_->AttachDevice(next_pci_dev, bal);
        extra_pci_devs_.push_back(bal);
        next_pci_dev++;
    }
    if (cfg_.enable_audio) {
        auto snd = CreateVirtioSndDevice(mem_, *irq_, 10);
        pci_->AttachDevice(next_pci_dev, snd);
        extra_pci_devs_.push_back(snd);
        next_pci_dev++;
    }
    if (cfg_.enable_usb_xhci) {
        IIoDevice* xhci_io = nullptr;
        auto xhci = CreateXhciUsbController(&xhci_io);
        pci_->AttachDevice(next_pci_dev, xhci);
        if (xhci_io) mmio_.Register(0xC0000000ULL + (uint64_t)next_pci_dev * 0x100000ULL, 0x4000, xhci_io);
        extra_pci_devs_.push_back(xhci);
        next_pci_dev++;
    }
    // VirtualBox Guest Additions PCI Device (0x80EE:0xCAFE + VMMDev Channel on I/O 0xD000)
    if (cfg_.enable_vbox_guest) {
        IIoDevice* vbox_io = nullptr;
        auto vbox_dev = vbox::CreateVBoxGuestPciDevice(mem_, *irq_, 11, &vbox_io, &vbox_set_mouse_, &vbox_set_display_);
        pci_->AttachDevice(next_pci_dev, vbox_dev);
        if (vbox_io) pio_.Register(0xD000, 0x20, vbox_io);
        extra_pci_devs_.push_back(vbox_dev);
        next_pci_dev++;
    }

    // Create vCPUs
    uint32_t ncpus = (cfg_.vcpus > 0 && cfg_.vcpus <= 16) ? cfg_.vcpus : 1;
    for (uint32_t i = 0; i < ncpus; ++i) {
        auto vc = accel_->CreateVcpu(i, err);
        if (!vc) return false;
        vcpus_.push_back(std::move(vc));
    }

    // Boot selected firmware / kernel!
    if (cfg_.firmware == FirmwareMode::DirectLinux && !cfg_.kernel_path.empty()) {
        if (!LoadLinuxBzImage(mem_, *vcpus_[0], cfg_.kernel_path, cfg_.initrd_path, cfg_.kernel_cmdline, err)) {
            return false;
        }
    } else if (cfg_.firmware == FirmwareMode::Uefi &&
               GetFileAttributesW(cfg_.ovmf_code_path.c_str()) != INVALID_FILE_ATTRIBUTES)
    {
        if (!LoadUefiFirmware(*accel_, mem_, *vcpus_[0], cfg_.ovmf_code_path, cfg_.ovmf_vars_path,
                              &rom_alloc_, &rom_size_, err)) {
            return false;
        }
    } else {
        if (!LoadBuiltInBootMonitor(mem_, *vcpus_[0], cfg_, err)) {
            return false;
        }
    }

    running_.store(true);
    paused_.store(false);
    std::memset(ap_started_, 0, sizeof(ap_started_));
    ap_started_[0] = true;
    active_vcpus_.store(1);
    {
        std::lock_guard<std::mutex> lk(smp_mtx_);
        vcpu_threads_.emplace_back(&VmMachine::VcpuThreadMain, this, 0);
    }
    rollback.armed = false;
    return true;
}

void VmMachine::StartApVcpu(uint32_t ap_id, uint8_t sipi_vector) {
    std::lock_guard<std::mutex> lk(smp_mtx_);
    if (!running_.load()) return;
    auto launch_one = [&](uint32_t id) {
        if (id == 0 || id >= vcpus_.size() || id >= 16 || ap_started_[id]) return;
        auto* ap = vcpus_[id].get();
        if (!ap) return;
        nw_sregs sr{};
        ap->GetSregs(sr);
        sr.cs.selector = (uint16_t)((uint32_t)sipi_vector << 8);
        sr.cs.base = (uint64_t)sipi_vector << 12;
        sr.cs.limit = 0xFFFF;
        sr.cs.type = 0xB; sr.cs.s = 1; sr.cs.present = 1; sr.cs.unusable = 0;
        sr.cr0 = 0x00000030ULL; sr.cr3 = 0; sr.cr4 = 0; sr.efer = 0;
        sr.apic_base = 0xFEE00800ULL; // AP (non-BSP)
        ap->SetSregs(sr);
        nw_regs r{};
        r.rip = 0; r.rflags = 0x2ULL;
        ap->SetRegs(r);
        ap_started_[id] = true;
        active_vcpus_.fetch_add(1);
        vcpu_threads_.emplace_back(&VmMachine::VcpuThreadMain, this, id);
    };
    if (ap_id == 0xFFFFFFFFu) {
        for (uint32_t i = 1; i < (uint32_t)vcpus_.size(); ++i) launch_one(i);
    } else {
        launch_one(ap_id);
    }
}

void VmMachine::CleanupResources() {
    pio_.Clear();
    mmio_.Clear();
    nested_virt_active_ = false;
    bochs_vga_flush_ = nullptr;
    lapic_tick_ = nullptr;
    hpet_tick_ = nullptr;
    acpi_pwr_btn_ = nullptr;
    vbox_set_mouse_ = nullptr;
    vbox_set_display_ = nullptr;
    if (vsock_) vsock_->StopHostListener();
    vcpus_.clear();
    blk_devs_.clear();
    svga3d_.reset();
    vgpu_.reset();
    scsi_.reset();
    vsock_.reset();
    ide0_.reset();
    ide1_.reset();
    vtpm2_.reset();
    extra_pci_devs_.clear();
    port_aliases_.clear();
    pci_.reset();
    lapic_.reset();
    ioapic_.reset();
    hpet_.reset();
    fw_cfg_.reset();
    dbgcon_.reset();
    legacy_.reset();
    uart_.reset();
    irq_.reset();
    accel_.reset();
    if (rom_alloc_) { VirtualFree(rom_alloc_, 0, MEM_RELEASE); rom_alloc_ = nullptr; rom_size_ = 0; }
    if (vram_alloc_) { VirtualFree(vram_alloc_, 0, MEM_RELEASE); vram_alloc_ = nullptr; vram_size_ = 0; }
    mem_.Free();
    active_vcpus_.store(0);
}

void VmMachine::Stop() {
    bool was_running = running_.exchange(false);
    if (was_running) {
        for (auto& vc : vcpus_) {
            if (vc) vc->CancelRun();
        }
    }
    std::vector<std::thread> threads;
    {
        std::lock_guard<std::mutex> lk(smp_mtx_);
        threads.swap(vcpu_threads_);
    }
    for (auto& t : threads) {
        if (t.joinable()) t.join();
    }
    CleanupResources();
}

void VmMachine::Pause(bool pause) { paused_.store(pause); }

bool VmMachine::HotAttachDisk(int lun, const std::wstring& path, bool read_only, std::string* err) {
    if (!scsi_) {
        if (err) *err = "VirtIO-SCSI controller not active";
        return false;
    }
    auto d = blk::OpenDisk(path, read_only, blk::DiskFormat::Auto, err);
    if (!d) return false;
    return scsi_->HotAttachLun(lun, std::move(d));
}

bool VmMachine::HotDetachDisk(int lun) {
    return scsi_ ? scsi_->HotDetachLun(lun) : false;
}

bool VmMachine::SaveSnapshot(const std::wstring& path, uint64_t* out_bytes, std::string* err) {
    if (!running_.load() || vcpus_.empty()) {
        if (err) *err = "VM must be running to capture a live snapshot";
        return false;
    }
    bool was_paused = paused_.exchange(true);
    Sleep(40); // Let vCPU thread settle cleanly at pause gate
    bool ok = SaveVmSnapshotFile(path, mem_, *vcpus_[0], (uint32_t)vcpus_.size(), out_bytes, err);
    paused_.store(was_paused);
    return ok;
}

bool VmMachine::RestoreSnapshot(const std::wstring& path, std::string* err) {
    if (!running_.load() || vcpus_.empty()) {
        if (err) *err = "VM must be running to restore a live snapshot";
        return false;
    }
    bool was_paused = paused_.exchange(true);
    Sleep(40);
    bool ok = RestoreVmSnapshotFile(path, mem_, *vcpus_[0], err);
    paused_.store(was_paused);
    return ok;
}

void VmMachine::SendKey(uint8_t scancode) {
    if (legacy_) legacy_->PushScancode(scancode);
}

void VmMachine::SendExtendedKey(uint8_t scancode, bool is_extended) {
    if (!legacy_) return;
    if (is_extended) legacy_->PushScancode(0xE0);
    legacy_->PushScancode(scancode);
}

void VmMachine::SendCtrlAltDel() {
    if (!legacy_) return;
    // Left Ctrl + Left Alt + Delete make & break
    const uint8_t seq[] = { 0x1D, 0x38, 0x53, 0xD3, 0xB8, 0x9D };
    for (uint8_t sc : seq) legacy_->PushScancode(sc);
}

void VmMachine::SendMouse(int dx, int dy, uint16_t abs_x, uint16_t abs_y, uint8_t buttons, int wheel) {
    {
        std::lock_guard<std::mutex> lk(bdoor_mtx_);
        vmmouse_x_ = abs_x;
        vmmouse_y_ = abs_y;
        vmmouse_buttons_ = buttons;
        vmmouse_wheel_ += wheel;
        vmmouse_dirty_ = true;
    }
    if (vbox_set_mouse_) vbox_set_mouse_(abs_x, abs_y);
    if (legacy_) legacy_->PushMouseEvent(dx, dy, buttons, wheel);
}

void VmMachine::SendAcpiPowerButton() {
    if (acpi_pwr_btn_) acpi_pwr_btn_();
}

bool VmMachine::SuspendToDisk(const std::wstring& path, uint64_t* out_bytes, std::string* err) {
    if (!SaveSnapshot(path, out_bytes, err)) return false;
    Stop();
    return true;
}

bool VmMachine::Reset(std::string* err) {
    Stop();
    return Start(err);
}

void VmMachine::SetGuestClipboardText(const std::string& text) {
    std::lock_guard<std::mutex> lk(bdoor_mtx_);
    bdoor_clip_ = text;
    bdoor_clip_pos_ = 0;
}

// Native VMware Workstation Backdoor Protocol (Port 0x5658 "VMXh")
// Enables real VMware Tools detection, VMMouse absolute pointer, host time sync & clipboard!
bool VmMachine::HandleVmwareBackdoor(nw_regs& regs) {
    if ((regs.rax & 0xFFFFFFFFULL) != 0x564D5868ULL) return false; // "VMXh"
    uint32_t cmd = (uint32_t)(regs.rcx & 0xFFFFu);
    switch (cmd) {
        case 0x0A: // BDOOR_CMD_GETVERSION
            regs.rax = 6;              // VMware Workstation Pro version 6 protocol
            regs.rbx = 0x564D5868ULL;  // "VMXh" signature
            regs.rcx = 1;              // Product type: VMware Workstation
            return true;
        case 0x14: // BDOOR_CMD_GETMEMSIZE
            regs.rax = cfg_.memory_mb;
            return true;
        case 0x2D: // BDOOR_CMD_GETHZ
            regs.rax = 3000000000ULL;  // 3.0 GHz virtual TSC
            regs.rbx = 0;
            regs.rcx = 100000000ULL;   // 100 MHz APIC bus
            return true;
        case 0x17: { // BDOOR_CMD_GETTIME (UTC seconds + usec)
            FILETIME ft{};
            GetSystemTimeAsFileTime(&ft);
            uint64_t t100ns = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
            uint64_t unix_us = (t100ns > 116444736000000000ULL) ? ((t100ns - 116444736000000000ULL) / 10ULL) : 0ULL;
            regs.rax = unix_us / 1000000ULL;
            regs.rbx = unix_us % 1000000ULL;
            regs.rcx = 0;
            regs.rdx = 0;
            return true;
        }
        case 0x06: { // BDOOR_CMD_GETCLIPBOARD_LEN
            std::lock_guard<std::mutex> lk(bdoor_mtx_);
            bdoor_clip_pos_ = 0;
            regs.rax = (uint32_t)bdoor_clip_.size();
            return true;
        }
        case 0x07: { // BDOOR_CMD_GETCLIPBOARD_DATA (4 bytes per call)
            std::lock_guard<std::mutex> lk(bdoor_mtx_);
            uint32_t chunk = 0;
            for (int i = 0; i < 4 && bdoor_clip_pos_ < bdoor_clip_.size(); ++i) {
                chunk |= ((uint32_t)(uint8_t)bdoor_clip_[bdoor_clip_pos_++] << (i * 8));
            }
            regs.rax = chunk;
            return true;
        }
        case 0x28: { // BDOOR_CMD_ABSPOINTER_STATUS
            std::lock_guard<std::mutex> lk(bdoor_mtx_);
            if (vmmouse_id_pending_) { regs.rax = 1; return true; }
            regs.rax = (vmmouse_abs_enabled_ && vmmouse_dirty_) ? 4u : 0u;
            return true;
        }
        case 0x27: { // BDOOR_CMD_ABSPOINTER_DATA
            std::lock_guard<std::mutex> lk(bdoor_mtx_);
            if (vmmouse_id_pending_) {
                regs.rax = vmmouse_id_pending_;
                vmmouse_id_pending_ = 0;
                return true;
            }
            uint32_t st = 0;
            if (vmmouse_buttons_ & 1) st |= 0x20u; // Left
            if (vmmouse_buttons_ & 2) st |= 0x10u; // Right
            if (vmmouse_buttons_ & 4) st |= 0x08u; // Middle
            regs.rax = st;
            regs.rbx = vmmouse_x_;
            regs.rcx = vmmouse_y_;
            regs.rdx = (uint32_t)(int32_t)vmmouse_wheel_;
            vmmouse_wheel_ = 0;
            vmmouse_dirty_ = false;
            return true;
        }
        case 0x29: { // BDOOR_CMD_ABSPOINTER_COMMAND
            std::lock_guard<std::mutex> lk(bdoor_mtx_);
            uint32_t sub = (uint32_t)(regs.rbx & 0xFFFFFFFFULL);
            if (sub == 0x45414552u) { // READ_ID
                vmmouse_id_pending_ = 0x3442554Au; // VMMOUSE_VERSION_ID
            } else if (sub == 0x53424152u) { // REQUEST_ABSOLUTE
                vmmouse_abs_enabled_ = true;
            } else if (sub == 0x4C455252u) { // REQUEST_RELATIVE
                vmmouse_abs_enabled_ = false;
            }
            return true;
        }
        default:
            regs.rax = 0xFFFFFFFFULL;
            return true;
    }
}

void VmMachine::SendSerialInput(const std::string& text) {
    if (!uart_) return;
    for (char c : text) uart_->PushRxByte((uint8_t)c);
}

void VmMachine::VcpuThreadMain(uint32_t idx) {
    auto* vc = vcpus_[idx].get();
    auto t0 = std::chrono::steady_clock::now();
    auto last_fb_flush = t0;
    int fail_log_cnt = 0;

    while (running_.load()) {
        if (paused_.load()) {
            Sleep(20);
            continue;
        }

        // Periodically flush UEFI GOP / Bochs VBE linear framebuffer to UI (~30 FPS)
        auto now = std::chrono::steady_clock::now();
        if (bochs_vga_flush_ && std::chrono::duration_cast<std::chrono::milliseconds>(now - last_fb_flush).count() >= 33) {
            bochs_vga_flush_();
            last_fb_flush = now;
        }

        // Tick Local APIC & HPET timers so Windows ntoskrnl.exe receives periodic clock interrupts!
        if (lapic_tick_) lapic_tick_();
        if (hpet_tick_)  hpet_tick_();

        // Inject pending interrupt only when guest RFLAGS.IF == 1 AND (vec >> 4) > PPR_class
        // where PPR_class = max(CR8[3:0], LAPIC.TPR[7:4], HighestISR[7:4]) per Intel SDM Vol. 3A §10.8.3.1!
        if (irq_->HasPending()) {
            nw_regs r{};
            nw_sregs sr{};
            if (vc->GetRegs(r) && ((r.rflags & 0x200ULL) != 0) && vc->GetSregs(sr)) {
                uint32_t ppr_cls = (uint32_t)(sr.cr8 & 0xFu);
                if (lapic_) {
                    uint32_t lapic_ppr_cls = ((uint32_t)lapic_->Read(0x0A0, 4) >> 4) & 0xFu;
                    if (lapic_ppr_cls > ppr_cls) ppr_cls = lapic_ppr_cls;
                }
                uint32_t vec = 0;
                if (irq_->PopPendingVector(vec, ppr_cls)) {
                    nw_irq_inject inj{};
                    inj.vector = vec;
                    inj.type = 0;
                    vc->InjectIrq(inj);
                }
            }
        }

        nw_run_vcpu run{};
        if (!vc->Run(run)) {
            Sleep(10);
            continue;
        }
        exits_++;
        last_rip_.store(run.rip);

        switch (run.exit_reason) {
            case NW_EXIT_IO: {
                io_exits_++;
                last_io_port_.store(run.u.io.port);
                if (run.u.io.is_string) {
                    // Full REP INS / REP OUTS string I/O handler (vital for OVMF fw_cfg & IDE!)
                    nw_regs regs{};
                    nw_sregs sregs{};
                    vc->GetRegs(regs);
                    vc->GetSregs(sregs);
                    bool df = (regs.rflags & 0x400ULL) != 0;
                    uint32_t sz = run.u.io.size ? run.u.io.size : 1;
                    uint64_t count = run.u.io.is_rep ? regs.rcx : 1;
                    bool is_64 = (sregs.efer & (1ULL << 10)) != 0;
                    int64_t step = df ? -(int64_t)sz : (int64_t)sz;

                    for (uint64_t i = 0; i < count; ++i) {
                        uint64_t gva = (run.u.io.direction == 0)
                            ? (is_64 ? regs.rdi : (sregs.es.base + (regs.rdi & 0xFFFFFFFFULL)))
                            : (is_64 ? regs.rsi : (sregs.ds.base + (regs.rsi & 0xFFFFFFFFULL)));
                        uint64_t gpa = 0;
                        if (TranslateGva(mem_, sregs, gva, gpa)) {
                            if (run.u.io.direction == 0) { // INS: port -> memory
                                uint64_t val = 0;
                                pio_.Read(run.u.io.port, sz, val);
                                mem_.Write(gpa, &val, sz);
                            } else { // OUTS: memory -> port
                                uint64_t val = 0;
                                mem_.Read(gpa, &val, sz);
                                pio_.Write(run.u.io.port, sz, val);
                            }
                        }
                        if (run.u.io.direction == 0) regs.rdi = (uint64_t)((int64_t)regs.rdi + step);
                        else regs.rsi = (uint64_t)((int64_t)regs.rsi + step);
                    }
                    if (run.u.io.is_rep) regs.rcx = 0;
                    vc->SetRegs(regs);
                } else if (run.u.io.direction == 1) { // OUT
                    pio_.Write(run.u.io.port, run.u.io.size, run.u.io.data);
                } else { // IN
                    nw_regs regs{};
                    vc->GetRegs(regs);
                    if (cfg_.enable_vmware_backdoor && (run.u.io.port == 0x5658 || run.u.io.port == 0x5659) && HandleVmwareBackdoor(regs)) {
                        vc->SetRegs(regs);
                    } else {
                        uint64_t val = 0;
                        pio_.Read(run.u.io.port, run.u.io.size, val);
                        if (run.u.io.size == 1) regs.rax = (regs.rax & ~0xFFULL) | (val & 0xFFULL);
                        else if (run.u.io.size == 2) regs.rax = (regs.rax & ~0xFFFFULL) | (val & 0xFFFFULL);
                        else regs.rax = val & 0xFFFFFFFFULL;
                        vc->SetRegs(regs);
                    }
                }
                break;
            }

            case NW_EXIT_MMIO:
                mmio_exits_++;
                last_mmio_gpa_.store(run.u.mmio.phys_addr);
                last_mmio_rip_.store(run.rip);
                EmulateMmioInstruction(*vc, run, mmio_);
                break;

            case NW_EXIT_HLT: {
                hlt_exits_++;
                if (bochs_vga_flush_) bochs_vga_flush_();
                if (cfg_.firmware != FirmwareMode::Uefi && svga3d_ && svga3d_->Is3dActive()) {
                    float elapsed = std::chrono::duration<float>(std::chrono::steady_clock::now() - t0).count();
                    svga3d_->RenderDemo3DFrame(elapsed);
                }
                Sleep(1);
                break;
            }

            case NW_EXIT_CANCELLED:
                SwitchToThread();
                break;

            case NW_EXIT_FAIL_ENTRY:
            case NW_EXIT_UNKNOWN: {
                if (fail_log_cnt++ < 8 && serial_cb_) {
                    char msg[160]{};
                    std::snprintf(msg, sizeof(msg),
                        "\r\n[NoWare VMM] Exit=%u hw_reason=0x%X qual=0x%llX rip=0x%llX\r\n",
                        run.exit_reason, run.hw_exit_reason,
                        (unsigned long long)run.hw_exit_qualification,
                        (unsigned long long)run.rip);
                    for (const char* p = msg; *p; ++p) serial_cb_(*p);
                }
                Sleep(1);
                break;
            }

            case NW_EXIT_SHUTDOWN:
                running_.store(false);
                break;

            default:
                break;
        }
    }
}

VmTelemetry VmMachine::GetTelemetry() const {
    VmTelemetry t{};
    t.vm_exits_total = exits_.load();
    t.io_exits = io_exits_.load();
    t.mmio_exits = mmio_exits_.load();
    t.hlt_exits = hlt_exits_.load();
    t.last_mmio_gpa = last_mmio_gpa_.load();
    t.last_mmio_rip = last_mmio_rip_.load();
    t.last_io_port = last_io_port_.load();
    t.last_rip = last_rip_.load();
    for (const auto& b : blk_devs_) {
        t.disk_reads += b->ReadOps();
        t.disk_writes += b->WriteOps();
    }
    if (vsock_) {
        t.vsock_rx_bytes = vsock_->RxBytes();
        t.vsock_tx_bytes = vsock_->TxBytes();
    }
    t.running = running_.load();
    t.paused = paused_.load();
    t.nested_virt_active = nested_virt_active_;
    t.accel_name = accel_ ? accel_->Name() : "Stopped";
    if (nested_virt_active_) t.accel_name += " [Nested VT-x]";

    if (svga3d_) {
        t.gpu_3d_active = svga3d_->Is3dActive();
        t.gpu_hardware = svga3d_->IsHardwareGpu();
        t.gpu_3d_cmds = svga3d_->Commands3dProcessed();
        t.gpu_frames_presented = svga3d_->FramesPresented();
        t.gpu_adapter = svga3d_->AdapterName();
        std::string mode = t.gpu_3d_active
            ? (t.gpu_hardware ? "SVGA3D (D3D11 Hardware)" : "SVGA3D (D3D11 WARP)")
            : "SVGA-II (2D)";
        t.gpu_name = (cfg_.firmware == FirmwareMode::Uefi) ? ("UEFI GOP + " + mode) : mode;
    } else if (vgpu_) {
        t.gpu_3d_active = vgpu_->Is3dActive();
        t.gpu_hardware = vgpu_->IsHardwareGpu();
        t.gpu_3d_cmds = vgpu_->Commands3dProcessed();
        t.gpu_frames_presented = vgpu_->FramesPresented();
        t.gpu_adapter = vgpu_->AdapterName();
        std::string mode = t.gpu_3d_active
            ? (t.gpu_hardware ? "VirtIO-GPU VirGL (D3D11 Hardware)" : "VirtIO-GPU VirGL (WARP)")
            : "VirtIO-GPU (VirGL Software)";
        t.gpu_name = (cfg_.firmware == FirmwareMode::Uefi) ? ("UEFI GOP + " + mode) : mode;
    } else {
        t.gpu_name = (cfg_.firmware == FirmwareMode::Uefi) ? "UEFI GOP (Bochs VBE)" : "Standard VGA";
    }
    return t;
}

std::string VmMachine::DebugSnapshot() const {
    if (vcpus_.empty() || !vcpus_[0]) return "no-vcpu";
    nw_regs r{};
    nw_sregs sr{};
    vcpus_[0]->GetRegs(r);
    vcpus_[0]->GetSregs(sr);
    uint64_t gpa = 0;
    uint8_t code[16]{};
    bool ok_code = TranslateGva(mem_, sr, r.rip, gpa) && mem_.Read(gpa, code, 16);
    char buf[512]{};
    int n = std::snprintf(buf, sizeof(buf),
        "RIP=0x%llX RFLAGS=0x%llX(IF=%d) CR8=%llu RAX=0x%llX RBX=0x%llX RDI=0x%llX RSI=0x%llX RSP=0x%llX CR3=0x%llX pend=%d ",
        (unsigned long long)r.rip, (unsigned long long)r.rflags, (int)((r.rflags & 0x200) != 0),
        (unsigned long long)sr.cr8,
        (unsigned long long)r.rax, (unsigned long long)r.rbx, (unsigned long long)r.rdi,
        (unsigned long long)r.rsi, (unsigned long long)r.rsp, (unsigned long long)sr.cr3,
        (int)(irq_ && irq_->HasPending()));
    if (ok_code) {
        n += std::snprintf(buf + n, sizeof(buf) - n, "CODE=");
        for (int i = 0; i < 16 && n + 4 < (int)sizeof(buf); ++i)
            n += std::snprintf(buf + n, sizeof(buf) - n, "%02X", code[i]);
    }
    if (lapic_) {
        uint32_t lvt = (uint32_t)lapic_->Read(0x320, 4);
        uint32_t init = (uint32_t)lapic_->Read(0x380, 4);
        uint32_t cur = (uint32_t)lapic_->Read(0x390, 4);
        uint32_t tpr = (uint32_t)lapic_->Read(0x080, 4);
        uint32_t isr_any = 0, irr_any = 0;
        for (uint32_t i = 0; i < 8; ++i) {
            if (lapic_->Read(0x100 + i * 16, 4)) isr_any |= (1u << i);
            if (lapic_->Read(0x200 + i * 16, 4)) irr_any |= (1u << i);
        }
        n += std::snprintf(buf + n, sizeof(buf) - n, " LAPIC(lvt=0x%X init=%u cur=%u tpr=0x%X isrM=0x%X irrM=0x%X)",
            lvt, init, cur, tpr, isr_any, irr_any);
    }
    if (hpet_) {
        uint64_t hcfg = hpet_->Read(0x10, 8);
        uint64_t ht0 = hpet_->Read(0x100, 8);
        uint64_t hcmp = hpet_->Read(0x108, 8);
        n += std::snprintf(buf + n, sizeof(buf) - n, " HPET(cfg=0x%llX t0=0x%llX cmp=0x%llX)",
            (unsigned long long)hcfg, (unsigned long long)ht0, (unsigned long long)hcmp);
    }
    return buf;
}

} // namespace noware::vmm
