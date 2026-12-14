#include "noware/vmm.h"
#include "noware/block.h"
#include "noware/features.h"
#include "noware/vmware_parity.h"
#include <cstdio>
#include <cstring>
#include <fstream>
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
    std::printf("=== NoWare v2.0.0 — 1:1 VMware Workstation Pro Parity Test Suite ===\n\n");

    wchar_t tmp_dir[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tmp_dir);
    std::wstring base = std::wstring(tmp_dir) + L"noware_parity_test";
    CreateDirectoryW(base.c_str(), nullptr);

    // -------------------------------------------------------------------------
    // 1. VMware Tools 0x5658 ("VMXh") Backdoor + VMMouse + Clipboard
    // -------------------------------------------------------------------------
    {
        noware::VmConfig cfg{};
        cfg.id = L"parity-vm";
        cfg.name = L"Parity Test VM";
        cfg.memory_mb = 1024;
        cfg.vcpus = 2;
        noware::vmm::VmMachine vm(cfg);

        // GETVERSION (cmd=0x0A)
        nw_regs r{};
        r.rax = 0x564D5868u;
        r.rcx = 0x0Au;
        r.rdx = 0x5658u;
        Check(vm.HandleVmwareBackdoor(r) && (uint32_t)r.rbx == 0x564D5868u && (uint32_t)r.rax == 6u,
              "VMware Backdoor 0x5658 CMD_GETVERSION returns VMXh magic & Workstation type=6");

        // GETMEMSIZE (cmd=0x14)
        r = {};
        r.rax = 0x564D5868u; r.rcx = 0x14u; r.rdx = 0x5658u;
        Check(vm.HandleVmwareBackdoor(r) && (uint32_t)r.rax == 1024u,
              "VMware Backdoor CMD_GETMEMSIZE reports exact 1024 MB RAM");

        // GETHZ (cmd=0x2D)
        r = {};
        r.rax = 0x564D5868u; r.rcx = 0x2Du; r.rdx = 0x5658u;
        Check(vm.HandleVmwareBackdoor(r) && r.rax > 0 && r.rcx > 0,
              "VMware Backdoor CMD_GETHZ returns host TSC & APIC frequencies");

        // GETTIME (cmd=0x17)
        r = {};
        r.rax = 0x564D5868u; r.rcx = 0x17u; r.rdx = 0x5658u;
        Check(vm.HandleVmwareBackdoor(r) && r.rax > 1700000000ULL,
              "VMware Backdoor CMD_GETTIME returns live UTC Unix timestamp");

        // Host -> Guest Clipboard (CMD_GETCLIPBOARD_LEN 0x06 + DATA 0x07)
        vm.SetGuestClipboardText("NoWare2!");
        r = {}; r.rax = 0x564D5868u; r.rcx = 0x06u; r.rdx = 0x5658u;
        vm.HandleVmwareBackdoor(r);
        uint32_t clen = (uint32_t)r.rax;
        r = {}; r.rax = 0x564D5868u; r.rcx = 0x07u; r.rdx = 0x5658u;
        vm.HandleVmwareBackdoor(r);
        char c4[5]{};
        std::memcpy(c4, &r.rax, 4);
        Check(clen == 8 && std::string(c4) == "NoWa",
              "VMware Backdoor Clipboard sharing streams exact host text chunks");

        // VMMouse Absolute Pointer Handshake & Coordinates (Official VMware spec: 0x27=DATA, 0x28=STATUS, 0x29=CMD)
        r = {}; r.rax = 0x564D5868u; r.rbx = 0x45414552u; r.rcx = 0x29u; r.rdx = 0x5658u; // READ_ID
        vm.HandleVmwareBackdoor(r);
        r = {}; r.rax = 0x564D5868u; r.rcx = 0x27u; r.rdx = 0x5658u; // DATA(1) -> version ID
        vm.HandleVmwareBackdoor(r);
        uint32_t vmm_id = (uint32_t)r.rax;
        r = {}; r.rax = 0x564D5868u; r.rbx = 0x53424152u; r.rcx = 0x29u; r.rdx = 0x5658u; // REQUEST_ABSOLUTE
        vm.HandleVmwareBackdoor(r);
        vm.SendMouse(4, -2, 12345, 54321, 0x01, 1);
        r = {}; r.rax = 0x564D5868u; r.rcx = 0x28u; r.rdx = 0x5658u; // STATUS
        vm.HandleVmwareBackdoor(r);
        uint32_t words = (uint32_t)r.rax & 0xFFFFu;
        r = {}; r.rax = 0x564D5868u; r.rbx = 4u; r.rcx = 0x27u; r.rdx = 0x5658u; // DATA(4)
        vm.HandleVmwareBackdoor(r);
        Check(vmm_id == 0x3442554Au && words == 4 && (uint32_t)r.rbx == 12345u && (uint32_t)r.rcx == 54321u,
              "VMware Tools VMMouse returns magic ID & exact absolute pointer coords (12345, 54321)");
    }

    // -------------------------------------------------------------------------
    // 2. PS/2 Auxiliary Mouse (8042 IRQ 12) + ACPI Power Button + LAPIC SIPI
    // -------------------------------------------------------------------------
    {
        noware::vmm::InterruptController ic;
        noware::vmm::PitCmosPs2 ps2(&ic, 256ULL * 1024 * 1024);
        ps2.Write(0x64, 1, 0xA8); // Enable Aux Mouse
        ps2.PushMouseEvent(12, -8, 0x01, 0);
        uint8_t st = (uint8_t)ps2.Read(0x64, 1);
        uint8_t b0 = (uint8_t)ps2.Read(0x60, 1);
        uint8_t b1 = (uint8_t)ps2.Read(0x60, 1);
        uint8_t b2 = (uint8_t)ps2.Read(0x60, 1);
        uint32_t vec = 0;
        bool got_irq12 = ic.PopPendingVector(vec) && (vec == 0x28 + 4); // Slave PIC IRQ 12 = 0x2C
        Check((st & 0x21) == 0x21 && (b0 & 0x09) == 0x09 && b1 == 12 && b2 == 8 && got_irq12,
              "8042 PS/2 Auxiliary Mouse sets AUXB(0x20), emits valid 3-byte packet & raises IRQ 12");

        // PIIX4 ACPI Power Button -> PM1_STS PWRBTN_STS + SCI IRQ 9
        noware::vmm::IIoDevice* pm_io = nullptr;
        std::function<void()> pwr_btn;
        auto pm_pci = noware::vmm::CreatePiix4PmDevice([]{}, &pm_io, &pwr_btn, &ic);
        Check(pm_io != nullptr && (bool)pwr_btn, "PIIX4 ACPI PM device exposes Power Button trigger");
        if (pm_io && pwr_btn) {
            pwr_btn();
            uint16_t pm1_sts = (uint16_t)pm_io->Read(0x00, 2);
            uint32_t sci_vec = 0;
            bool got_irq9 = ic.PopPendingVector(sci_vec) && (sci_vec == 0x28 + 1); // IRQ 9 = 0x29
            Check((pm1_sts & 0x0100u) != 0 && got_irq9,
                  "ACPI Power Button latches PM1_STS.PWRBTN_STS (0x0100) and asserts SCI IRQ 9");
        }

        // Local APIC SIPI AP Startup Callback
        uint32_t sipi_ap = 0;
        uint8_t sipi_vec = 0;
        auto lapic = noware::vmm::CreateLocalApicMmio(&ic, nullptr, [&](uint32_t ap, uint8_t v) {
            sipi_ap = ap;
            sipi_vec = v;
        });
        lapic->Write(0x310, 4, (2u << 24));          // Destination APIC ID = 2
        lapic->Write(0x300, 4, 0x00004608u);         // Delivery mode 6 (SIPI), vector 0x08
        Check(sipi_ap == 2 && sipi_vec == 0x08,
              "Local APIC ICR SIPI wakes SMP AP vCPU #2 at real-mode vector 0x08 (CS:0x0800)");
    }

    // -------------------------------------------------------------------------
    // 3. Hierarchical Snapshot Tree Manager + AutoProtect Persistence
    // -------------------------------------------------------------------------
    {
        noware::parity::SnapshotTree tree;
        tree.vm_id = L"parity-snap-test";
        tree.auto_protect.enabled = true;
        tree.auto_protect.interval_minutes = 15;
        tree.auto_protect.max_snapshots = 4;

        std::string s1 = noware::parity::AddSnapshotNode(tree, "Clean Install", "Root", base + L"\\s1.nwsnap", 512ULL << 20, 4ULL << 20);
        std::string s2 = noware::parity::AddSnapshotNode(tree, "Dev Tools", "Child 1", base + L"\\s2.nwsnap", 512ULL << 20, 6ULL << 20);
        std::string s3 = noware::parity::AddSnapshotNode(tree, "Experiment A", "Grandchild", base + L"\\s3.nwsnap", 512ULL << 20, 7ULL << 20);
        noware::parity::SetCurrentSnapshotNode(tree, s1);
        std::string s4 = noware::parity::AddSnapshotNode(tree, "Branch B", "Child 2", base + L"\\s4.nwsnap", 512ULL << 20, 5ULL << 20);

        bool depths_ok = (noware::parity::GetSnapshotDepth(tree, s1) == 0 &&
                          noware::parity::GetSnapshotDepth(tree, s2) == 1 &&
                          noware::parity::GetSnapshotDepth(tree, s3) == 2 &&
                          noware::parity::GetSnapshotDepth(tree, s4) == 1);
        Check(depths_ok, "Snapshot Tree tracks branching parent->child depths (0, 1, 2, 1)");

        // Delete middle node s2 -> s3 must re-parent to s1 (depth becomes 1)!
        noware::parity::DeleteSnapshotNode(tree, s2, false);
        Check(noware::parity::GetSnapshotDepth(tree, s3) == 1 && tree.nodes.size() == 3,
              "Deleting middle snapshot consolidates & re-parents child nodes cleanly");

        Check(noware::parity::SaveSnapshotTree(tree), "SaveSnapshotTree persists tree & AutoProtect policy");
        noware::parity::SnapshotTree reloaded;
        Check(noware::parity::LoadSnapshotTree(L"parity-snap-test", reloaded) &&
              reloaded.nodes.size() == 3 && reloaded.auto_protect.enabled &&
              reloaded.auto_protect.interval_minutes == 15,
              "LoadSnapshotTree restores full branching hierarchy & AutoProtect settings");
    }

    // -------------------------------------------------------------------------
    // 4. Virtual Network Editor (VMnet0 / VMnet1 / VMnet8 / LAN-1) & Shaper
    // -------------------------------------------------------------------------
    {
        auto vnets = noware::parity::LoadVirtualNetworks();
        Check(vnets.size() >= 4 && vnets[0].name == "VMnet0" && vnets[2].name == "VMnet8",
              "Virtual Network Editor initializes VMnet0 (Bridged), VMnet1 (Host-Only), VMnet8 (NAT), LAN-1");
        vnets[2].shaper = noware::parity::GetTrafficShaperPreset(2); // 4G LTE
        Check(noware::parity::SaveVirtualNetworks(vnets), "SaveVirtualNetworks persists custom VMnet config");
        auto vnets2 = noware::parity::LoadVirtualNetworks();
        Check(vnets2.size() >= 3 && vnets2[2].shaper.latency_ms == 40 && vnets2[2].shaper.rx_kbps == 25000,
              "Reloaded VMnet8 preserves 4G LTE Traffic Shaper (25 Mbps, 40 ms latency)");
        // Reset back to Unlimited default cleanly
        vnets2[2].shaper = noware::parity::GetTrafficShaperPreset(0);
        noware::parity::SaveVirtualNetworks(vnets2);
    }

    // -------------------------------------------------------------------------
    // 5. Round-Trip VMware .vmx Exporter -> Importer & Independent Full Clone
    // -------------------------------------------------------------------------
    {
        std::wstring src_disk = base + L"\\src_disk.raw";
        std::string err;
        Check(noware::blk::CreateDisk(src_disk, noware::blk::DiskFormat::Raw, 2ULL * 1024 * 1024, false, &err),
              "Created 2 MB source RAW disk for .vmx Export & Full Clone");

        noware::VmConfig cfg{};
        cfg.id = L"export-demo";
        cfg.name = L"Workstation Pro Roundtrip";
        cfg.vcpus = 4;
        cfg.memory_mb = 2048;
        cfg.firmware = noware::FirmwareMode::Uefi;
        cfg.enable_tpm2 = true;
        noware::DiskAttachment da{};
        da.path = src_disk;
        da.bus = "virtio-scsi";
        da.lun = 0;
        da.read_only = false;
        da.use_cow_overlay = true;
        cfg.disks.push_back(da);

        std::wstring vmx_path = base + L"\\roundtrip.vmx";
        Check(noware::parity::ExportVmToVmx(cfg, vmx_path, &err),
              "ExportVmToVmx writes VMware Workstation 17.x (.vmx) file");

        noware::VmConfig imported{};
        Check(noware::features::ImportVmxFile(vmx_path, imported, &err) &&
              imported.name == L"Workstation Pro Roundtrip" &&
              imported.vcpus == 4 && imported.memory_mb == 2048 &&
              imported.firmware == noware::FirmwareMode::Uefi &&
              !imported.disks.empty(),
              "ImportVmxFile round-trips exported .vmx (name, 4 vCPUs, 2048 MB, UEFI, disk)");

        noware::VmConfig cloned{};
        std::wstring clone_dir = base + L"\\full_clone";
        Check(noware::parity::CreateFullCloneVm(cfg, L"Workstation Clone", clone_dir, cloned, &err) &&
              !cloned.disks.empty() && cloned.disks[0].path != src_disk &&
              GetFileAttributesW(cloned.disks[0].path.c_str()) != INVALID_FILE_ATTRIBUTES,
              "CreateFullCloneVm produces standalone deep-copied VM & independent disk file");
    }

    // -------------------------------------------------------------------------
    // 6. Authenticated AES-256-GCM + PBKDF2-SHA256 Encryption (Windows CNG)
    // -------------------------------------------------------------------------
    {
        std::wstring plain = base + L"\\secret.nwvm";
        std::wstring enc   = base + L"\\secret.nwenc";
        std::wstring dec   = base + L"\\secret_dec.nwvm";
        std::string payload = "NoWare v2.0.0 Top-Secret VM Config & Key Material #1234567890!";
        {
            std::ofstream f(plain.c_str(), std::ios::binary);
            f.write(payload.data(), (std::streamsize)payload.size());
        }
        std::string err;
        Check(noware::parity::EncryptFileAes256Gcm(plain, enc, "SuperSecretPass!", &err) &&
              noware::parity::IsEncryptedNowareFile(enc),
              "EncryptFileAes256Gcm produces authenticated NWENC200 ciphertext via Windows CNG");

        Check(!noware::parity::DecryptFileAes256Gcm(enc, dec, "WrongPassword!", &err),
              "AES-256-GCM authentication tag rejects wrong password");

        Check(noware::parity::DecryptFileAes256Gcm(enc, dec, "SuperSecretPass!", &err),
              "DecryptFileAes256Gcm succeeds with correct password");

        std::ifstream df(dec.c_str(), std::ios::binary);
        std::string recovered((std::istreambuf_iterator<char>(df)), std::istreambuf_iterator<char>());
        Check(recovered == payload,
              "Decrypted VM file matches original plaintext byte-for-byte");
    }

    // -------------------------------------------------------------------------
    // 7. Virtual Disk Capacity Expander (Fixed VHD + Connectix Checksum)
    // -------------------------------------------------------------------------
    {
        std::wstring vhd = base + L"\\expand_me.vhd";
        std::string err;
        Check(noware::blk::CreateDisk(vhd, noware::blk::DiskFormat::Vhd, 4ULL * 1024 * 1024, false, &err),
              "Created 4 MB Fixed VHD for capacity expansion test");
        Check(noware::parity::ExpandVirtualDisk(vhd, 16, &err),
              "ExpandVirtualDisk grew Fixed VHD from 4 MB -> 16 MB with footer relocation & checksum update");
        auto dev = noware::blk::OpenDisk(vhd, true, noware::blk::DiskFormat::Auto, &err);
        Check(dev && dev->Info().format == noware::blk::DiskFormat::Vhd &&
              dev->Info().virtual_size == 16ULL * 1024 * 1024,
              "Expanded Fixed VHD opens cleanly at exact 16 MB capacity");
    }

    // -------------------------------------------------------------------------
    // 8. GuestInfo Key/Value Store (vmrun writeVariable / readVariable)
    // -------------------------------------------------------------------------
    {
        Check(noware::parity::WriteVmVariable(L"parity-vm", "guestinfo.ip", "192.168.100.142"),
              "WriteVmVariable stores VMware-compatible guestinfo key/value");
        std::string val;
        Check(noware::parity::ReadVmVariable(L"parity-vm", "guestinfo.ip", val) && val == "192.168.100.142",
              "ReadVmVariable retrieves exact guestinfo value");
    }

    std::printf("\n=== Summary: %d PASSED, %d FAILED ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
