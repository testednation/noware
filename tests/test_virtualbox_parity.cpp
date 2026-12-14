#include "noware/vmm.h"
#include "noware/block.h"
#include "noware/features.h"
#include "noware/vmware_parity.h"
#include "noware/virtualbox_parity.h"
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <windows.h>

static int g_pass = 0;
static int g_fail = 0;

static void Check(bool cond, const char* msg) {
    if (cond) {
        std::printf("[PASS] %s\n", msg);
        ++g_pass;
    } else {
        std::printf("[FAIL] %s\n", msg);
        ++g_fail;
    }
}

int main() {
    std::printf("=== NoWare v2.1.0 — 1:1 Oracle VirtualBox Parity & Functional Test Suite ===\n\n");

    wchar_t tmp_dir[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tmp_dir);
    std::wstring base = std::wstring(tmp_dir) + L"noware_vbox_test";
    CreateDirectoryW(base.c_str(), nullptr);

    // -------------------------------------------------------------------------
    // 1. VirtualBox Guest Additions PCI Device (0x80EE:0xCAFE) + VMMDev DMA
    // -------------------------------------------------------------------------
    {
        noware::vmm::GuestMemory mem;
        std::string err;
        Check(mem.Allocate(4ULL * 1024 * 1024, &err), "Allocated 4 MB GuestMemory for VBoxGuest VMMDev functional test");

        noware::vmm::InterruptController ic;
        noware::vmm::IIoDevice* vbox_io = nullptr;
        std::function<void(uint32_t, uint32_t)> set_mouse;
        std::function<void(uint32_t, uint32_t)> set_disp;
        std::function<noware::vbox::VBoxGuestStats()> get_stats;

        auto pci = noware::vbox::CreateVBoxGuestPciDevice(mem, ic, 11, &vbox_io, &set_mouse, &set_disp, &get_stats);
        Check(pci && pci->VendorId() == 0x80EE && pci->DeviceId() == 0xCAFE && vbox_io != nullptr,
              "VBoxGuest PCI device advertises exact VirtualBox IDs (VID=0x80EE, DID=0xCAFE)");

        // ReportGuestInfo (req=50)
        struct GuestInfoReq {
            noware::vbox::VMMDevRequestHeader hdr;
            uint32_t iface_ver;
            uint32_t os_type;
        } gi{};
        gi.hdr.size = sizeof(gi);
        gi.hdr.version = 0x00010001u;
        gi.hdr.requestType = noware::vbox::VMMDevReq_ReportGuestInfo;
        gi.hdr.rc = -1;
        gi.iface_ver = 0x00010004u;
        gi.os_type = 0x00033000u; // Windows 11 64-bit
        mem.Write(0x10000, &gi, sizeof(gi));
        vbox_io->Write(0x00, 4, 0x10000);
        mem.Read(0x10000, &gi, sizeof(gi));
        auto st = get_stats();
        Check(gi.hdr.rc == 0 && st.guest_additions_ver == 0x00010004u && st.guest_os_type == 0x00033000u,
              "VMMDev ReportGuestInfo succeeds (rc=0) & records Guest Additions version/OS");

        // GetHostTime (req=10)
        struct HostTimeReq {
            noware::vbox::VMMDevRequestHeader hdr;
            uint64_t time_ms;
        } ht{};
        ht.hdr.size = sizeof(ht);
        ht.hdr.version = 0x00010001u;
        ht.hdr.requestType = noware::vbox::VMMDevReq_GetHostTime;
        ht.hdr.rc = -1;
        mem.Write(0x11000, &ht, sizeof(ht));
        vbox_io->Write(0x00, 4, 0x11000);
        mem.Read(0x11000, &ht, sizeof(ht));
        Check(ht.hdr.rc == 0 && ht.time_ms > 1700000000000ULL,
              "VMMDev GetHostTime returns live UTC Unix timestamp in milliseconds");

        // Seamless Mouse Integration (SetMouseStatus + GetMouseStatus)
        set_mouse(22222, 44444);
        struct MouseReq {
            noware::vbox::VMMDevRequestHeader hdr;
            uint32_t features;
            uint32_t x;
            uint32_t y;
        } mr{};
        mr.hdr.size = sizeof(mr);
        mr.hdr.version = 0x00010001u;
        mr.hdr.requestType = noware::vbox::VMMDevReq_GetMouseStatus;
        mr.hdr.rc = -1;
        mem.Write(0x12000, &mr, sizeof(mr));
        vbox_io->Write(0x00, 4, 0x12000);
        mem.Read(0x12000, &mr, sizeof(mr));
        Check(mr.hdr.rc == 0 && (mr.features & 0x11u) == 0x11u && mr.x == 22222u && mr.y == 44444u,
              "VMMDev GetMouseStatus delivers seamless absolute pointer coords (22222, 44444)");

        // Dynamic Display Resize Hint (GetDisplayChangeRequest2)
        set_disp(1920, 1080);
        struct DispReq {
            noware::vbox::VMMDevRequestHeader hdr;
            uint32_t w, h, bpp, ack;
        } dr{};
        dr.hdr.size = sizeof(dr);
        dr.hdr.version = 0x00010001u;
        dr.hdr.requestType = noware::vbox::VMMDevReq_GetDisplayChangeRequest2;
        dr.hdr.rc = -1;
        mem.Write(0x13000, &dr, sizeof(dr));
        vbox_io->Write(0x00, 4, 0x13000);
        mem.Read(0x13000, &dr, sizeof(dr));
        Check(dr.hdr.rc == 0 && dr.w == 1920 && dr.h == 1080 && dr.bpp == 32,
              "VMMDev GetDisplayChangeRequest2 returns live auto-resize hint (1920x1080x32)");

        // Session ID + IRQ check
        struct SessReq {
            noware::vbox::VMMDevRequestHeader hdr;
            uint64_t sid;
        } sr{};
        sr.hdr.size = sizeof(sr);
        sr.hdr.version = 0x00010001u;
        sr.hdr.requestType = noware::vbox::VMMDevReq_GetSessionId;
        sr.hdr.rc = -1;
        mem.Write(0x14000, &sr, sizeof(sr));
        vbox_io->Write(0x00, 4, 0x14000);
        mem.Read(0x14000, &sr, sizeof(sr));
        uint32_t irq_vec = 0;
        bool irq_fired = ic.PopPendingVector(irq_vec) && (irq_vec == 0x28 + 3); // IRQ 11
        Check(sr.hdr.rc == 0 && sr.sid != 0 && irq_fired,
              "VMMDev GetSessionId returns unique 64-bit session ID & raises PCI IRQ 11");
    }

    // -------------------------------------------------------------------------
    // 2. Native Dynamic VDI Create -> Write -> Expand (4 MB -> 16 MB) -> Verify!
    // -------------------------------------------------------------------------
    {
        std::wstring vdi_path = base + L"\\expand_test.vdi";
        DeleteFileW(vdi_path.c_str());
        std::string err;
        Check(noware::blk::CreateDisk(vdi_path, noware::blk::DiskFormat::Vdi, 4ULL * 1024 * 1024, true, &err),
              "Created 4 MB Dynamic Oracle VirtualBox .vdi image");

        // Write sentinel payload into block 0 & block 2 before expanding!
        const char sentinel[] = "NOWARE-VDI-EXPANSION-INTEGRITY-MARKER-2026!";
        {
            auto d = noware::blk::OpenDisk(vdi_path, false, noware::blk::DiskFormat::Auto, &err);
            Check(d != nullptr && d->Write(4096, sentinel, sizeof(sentinel), &err) &&
                  d->Write(2ULL * 1024 * 1024 + 512, sentinel, sizeof(sentinel), &err),
                  "Wrote integrity sentinel across multiple VDI blocks before resize");
        }

        // Expand 4 MB -> 16 MB via unified ExpandVirtualDisk (which routes .vdi to ExpandVdiDisk!)
        Check(noware::parity::ExpandVirtualDisk(vdi_path, 16, &err),
              "ExpandVirtualDisk dynamically grew .vdi from 4 MB -> 16 MB in-place");

        // Re-open, verify virtual size = 16 MB, verify old blocks preserved, AND write+read at 14 MB offset!
        {
            auto d = noware::blk::OpenDisk(vdi_path, false, noware::blk::DiskFormat::Auto, &err);
            char r1[64]{}, r2[64]{}, r3[64]{};
            const char hi_marker[] = "EXPANDED-REGION-14MB-OK!";
            bool ok = d && d->Info().format == noware::blk::DiskFormat::Vdi &&
                      d->Info().virtual_size == 16ULL * 1024 * 1024 &&
                      d->Read(4096, r1, sizeof(sentinel), &err) &&
                      d->Read(2ULL * 1024 * 1024 + 512, r2, sizeof(sentinel), &err) &&
                      std::memcmp(r1, sentinel, sizeof(sentinel)) == 0 &&
                      std::memcmp(r2, sentinel, sizeof(sentinel)) == 0 &&
                      d->Write(14ULL * 1024 * 1024 + 1024, hi_marker, sizeof(hi_marker), &err) &&
                      d->Read(14ULL * 1024 * 1024 + 1024, r3, sizeof(hi_marker), &err) &&
                      std::memcmp(r3, hi_marker, sizeof(hi_marker)) == 0;
            Check(ok, "Expanded 16 MB .vdi preserves existing data byte-for-byte & writes/reads cleanly at 14 MB");
        }
    }

    // -------------------------------------------------------------------------
    // 3. VirtualBox Shared Folders + Guest Properties + ShareMode
    // -------------------------------------------------------------------------
    {
        std::wstring vmid = L"vbox-parity-vm";
        noware::vbox::RemoveSharedFolder(vmid, "WorkShare");
        noware::vbox::SharedFolderEntry sf{ "WorkShare", base, true, false };
        Check(noware::vbox::AddSharedFolder(vmid, sf), "AddSharedFolder registers named VirtualBox shared folder");
        auto list = noware::vbox::LoadSharedFolders(vmid);
        bool found = false;
        for (const auto& e : list) if (e.name == "WorkShare" && e.auto_mount && !e.read_only) found = true;
        Check(found, "LoadSharedFolders persists WorkShare (autoMount=true, readOnly=false)");

        Check(noware::vbox::SetGuestProperty(vmid, "/VirtualBox/GuestAdd/Version", "7.1.6_NoWare"),
              "SetGuestProperty writes VirtualBox Guest Property");
        std::string gval;
        Check(noware::vbox::GetGuestProperty(vmid, "/VirtualBox/GuestAdd/Version", gval) && gval == "7.1.6_NoWare",
              "GetGuestProperty retrieves exact Guest Property value");
        Check(noware::vbox::ParseShareMode("hosttoguest") == noware::vbox::ShareMode::HostToGuest &&
              std::string(noware::vbox::ShareModeName(noware::vbox::ShareMode::Bidirectional)) == "Bidirectional",
              "Clipboard / Drag-and-Drop ShareMode enum parsing & formatting works");
    }

    // -------------------------------------------------------------------------
    // 4. Round-Trip VirtualBox 7.x (.vbox XML v1.19) Exporter -> ImportVboxFile
    // -------------------------------------------------------------------------
    {
        noware::VmConfig cfg{};
        cfg.id = L"vbox-parity-vm";
        cfg.name = L"VirtualBox 7 Roundtrip Box";
        cfg.vcpus = 4;
        cfg.memory_mb = 2048;
        cfg.firmware = noware::FirmwareMode::Uefi;
        cfg.enable_tpm2 = true;
        cfg.enable_3d = true;
        noware::DiskAttachment da{};
        da.path = base + L"\\expand_test.vdi";
        da.bus = "virtio-scsi";
        da.lun = 0;
        da.use_cow_overlay = true;
        cfg.disks.push_back(da);

        std::wstring vbox_file = base + L"\\roundtrip.vbox";
        std::string err;
        Check(noware::vbox::ExportVmToVbox(cfg, vbox_file, noware::vbox::ShareMode::Bidirectional, noware::vbox::ShareMode::HostToGuest, &err),
              "ExportVmToVbox generates VirtualBox 7.x XML (.vbox v1.19)");

        noware::VmConfig imp{};
        Check(noware::features::ImportVboxFile(vbox_file, imp, &err) &&
              imp.name == L"VirtualBox 7 Roundtrip Box" &&
              imp.vcpus == 4 && imp.memory_mb == 2048 &&
              imp.firmware == noware::FirmwareMode::Uefi &&
              imp.enable_tpm2 && imp.enable_3d && !imp.disks.empty(),
              "ImportVboxFile round-trips exported .vbox (name, 4 vCPUs, 2048 MB, EFI, TPM 2.0, 3D, .vdi disk)");

        // Cleanup test shared folder
        noware::vbox::RemoveSharedFolder(L"vbox-parity-vm", "WorkShare");
    }

    std::printf("\n=== Summary: %d PASSED, %d FAILED ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
