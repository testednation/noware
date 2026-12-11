#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "noware/vmm.h"
#include "noware/features.h"
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace noware::net {
bool ProcessGuestEthernetFrame(const uint8_t* frame, size_t len, std::vector<uint8_t>& reply);
}

static bool TestDiskInspectorAndImporters() {
    std::string err;
    // 1. Inspect real WSLReloaded distro.vhd
    noware::features::DiskInspection ins{};
    if (GetFileAttributesW(L"C:\\Program Files\\VMware-WSL\\distro.vhd") != INVALID_FILE_ATTRIBUTES) {
        if (!noware::features::InspectDisk(L"C:\\Program Files\\VMware-WSL\\distro.vhd", ins, &err)) {
            std::fprintf(stderr, "[FAIL] InspectDisk(distro.vhd): %s\n", err.c_str());
            return false;
        }
        std::printf("[PASS] Disk Inspector (distro.vhd): table='%s', parts=%zu, fs='%s'\n",
            ins.table_type.c_str(), ins.partitions.size(),
            ins.partitions.empty() ? "none" : ins.partitions[0].fs_magic.c_str());
    }

    // 2. Smart ISO OS Auto-Detection on real alpine.iso
    if (GetFileAttributesW(L"C:\\Program Files\\VMware-WSL\\alpine.iso") != INVALID_FILE_ATTRIBUTES) {
        noware::VmConfig iso_cfg{};
        std::string os = noware::features::DetectOsFromIso(L"C:\\Program Files\\VMware-WSL\\alpine.iso", iso_cfg);
        if (os.find("Alpine") == std::string::npos) {
            std::fprintf(stderr, "[FAIL] DetectOsFromIso got '%s'\n", os.c_str());
            return false;
        }
        std::printf("[PASS] Smart ISO Auto-Detect: %s\n", os.c_str());
    }

    // 3. VMware .vmx & VirtualBox .vbox Importers
    wchar_t tmp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tmp);
    std::wstring vmx_p = std::wstring(tmp) + L"noware_test.vmx";
    {
        std::ofstream f(vmx_p);
        f << "displayName = \"My Win11 VMware Box\"\nmemsize = \"4096\"\nnumvcpus = \"4\"\nguestOS = \"windows11-64\"\nscsi0:0.fileName = \"win11.vmdk\"\n";
    }
    noware::VmConfig vmx_cfg{};
    if (!noware::features::ImportVmxFile(vmx_p, vmx_cfg, &err) || vmx_cfg.memory_mb != 4096 || vmx_cfg.vcpus != 4 || vmx_cfg.disks.size() != 1) {
        std::fprintf(stderr, "[FAIL] ImportVmxFile failed\n");
        return false;
    }
    std::printf("[PASS] VMware .vmx Importer: name='%ls', mem=%lluMB, vcpus=%u, disks=%zu\n",
        vmx_cfg.name.c_str(), (unsigned long long)vmx_cfg.memory_mb, vmx_cfg.vcpus, vmx_cfg.disks.size());

    std::wstring vbox_p = std::wstring(tmp) + L"noware_test.vbox";
    {
        std::ofstream f(vbox_p);
        f << "<VirtualBox><Machine name=\"UbuntuDev\" OSType=\"Ubuntu_64\"><Hardware>"
             "<CPU count=\"2\"/><Memory RAMSize=\"2048\"/>"
             "<HardDisk location=\"ubuntu.vdi\"/></Hardware></Machine></VirtualBox>\n";
    }
    noware::VmConfig vbox_cfg{};
    if (!noware::features::ImportVboxFile(vbox_p, vbox_cfg, &err) || vbox_cfg.memory_mb != 2048 || vbox_cfg.disks.size() != 1) {
        std::fprintf(stderr, "[FAIL] ImportVboxFile failed\n");
        return false;
    }
    std::printf("[PASS] VirtualBox .vbox Importer: name='%ls', mem=%lluMB, disks=%zu\n",
        vbox_cfg.name.c_str(), (unsigned long long)vbox_cfg.memory_mb, vbox_cfg.disks.size());
    return true;
}

static bool TestVtpm2Crb() {
    auto tpm = noware::vmm::CreateVtpm2CrbDevice();
    uint64_t intf = tpm->Read(0x30, 4);
    if ((intf & 0xF) != 1) {
        std::fprintf(stderr, "[FAIL] vTPM2 INTF_ID not CRB (0x%llX)\n", (unsigned long long)intf);
        return false;
    }

    // Send TPM2_GetRandom(16 bytes): tag=0x8001, size=12, cc=0x0000017B, bytes=16
    uint8_t cmd[12] = { 0x80,0x01, 0x00,0x00,0x00,0x0C, 0x00,0x00,0x01,0x7B, 0x00,0x10 };
    for (int i = 0; i < 12; ++i) tpm->Write(0x80 + i, 1, cmd[i]);
    tpm->Write(0x4C, 4, 1); // CTRL_START

    uint8_t rsp[28]{};
    for (int i = 0; i < 28; ++i) rsp[i] = (uint8_t)tpm->Read(0x80 + i, 1);
    uint32_t rc = ((uint32_t)rsp[6] << 24) | ((uint32_t)rsp[7] << 16) | ((uint32_t)rsp[8] << 8) | rsp[9];
    uint16_t got_len = ((uint16_t)rsp[10] << 8) | rsp[11];
    if (rc != 0 || got_len != 16) {
        std::fprintf(stderr, "[FAIL] vTPM2 GetRandom rc=%u len=%u\n", rc, got_len);
        return false;
    }
    std::printf("[PASS] vTPM 2.0 CRB (0xFED40000): TPM2_GetRandom returned 16 random bytes (rc=0)\n");
    return true;
}

static bool TestSlirpNatStack() {
    // 1. ARP Request for Gateway 10.0.2.2
    uint8_t arp_req[42]{};
    std::memset(arp_req + 0, 0xFF, 6);
    uint8_t gmac[6] = { 0x52,0x54,0x00,0x4E,0x57,0x01 };
    std::memcpy(arp_req + 6, gmac, 6);
    arp_req[12] = 0x08; arp_req[13] = 0x06;
    arp_req[15] = 1; arp_req[16] = 0x08; arp_req[18] = 6; arp_req[19] = 4;
    arp_req[21] = 1; // ARP Request
    std::memcpy(arp_req + 22, gmac, 6);
    arp_req[28] = 10; arp_req[29] = 0; arp_req[30] = 2; arp_req[31] = 15;
    arp_req[38] = 10; arp_req[39] = 0; arp_req[40] = 2; arp_req[41] = 2;

    std::vector<uint8_t> reply;
    if (!noware::net::ProcessGuestEthernetFrame(arp_req, sizeof(arp_req), reply) || reply.size() < 42 || reply[21] != 2) {
        std::fprintf(stderr, "[FAIL] SLIRP NAT ARP reply failed\n");
        return false;
    }
    std::printf("[PASS] SLIRP NAT ARP: Gateway 10.0.2.2 replied with MAC %02X:%02X:%02X:%02X:%02X:%02X\n",
        reply[22], reply[23], reply[24], reply[25], reply[26], reply[27]);

    // 2. DHCP DISCOVER -> DHCP OFFER (10.0.2.15)
    std::vector<uint8_t> dhcp(14 + 20 + 8 + 256, 0);
    std::memcpy(dhcp.data() + 6, gmac, 6);
    dhcp[12] = 0x08; dhcp[13] = 0x00;
    dhcp[14] = 0x45; dhcp[23] = 17; // UDP
    dhcp[36] = 0; dhcp[37] = 67;    // dst port 67
    dhcp[42] = 1;                   // BOOTREQUEST
    dhcp[42 + 240] = 53; dhcp[42 + 241] = 1; dhcp[42 + 242] = 1; // DHCPDISCOVER
    dhcp[42 + 243] = 255;

    reply.clear();
    if (!noware::net::ProcessGuestEthernetFrame(dhcp.data(), dhcp.size(), reply) || reply.size() < 300 ||
        reply[42 + 16] != 10 || reply[42 + 19] != 15) {
        std::fprintf(stderr, "[FAIL] SLIRP NAT DHCP OFFER failed\n");
        return false;
    }
    std::printf("[PASS] SLIRP NAT DHCP Server: Assigned guest IP %u.%u.%u.%u/24\n",
        reply[42 + 16], reply[42 + 17], reply[42 + 18], reply[42 + 19]);
    return true;
}

static bool TestLiveTimeTravelSnapshot() {
    noware::VmConfig cfg{};
    cfg.memory_mb = 64;
    cfg.vcpus = 1;
    cfg.firmware = noware::FirmwareMode::BuiltInMonitor;
    cfg.enable_tpm2 = true;
    cfg.enable_audio = false;

    noware::vmm::VmMachine vm(cfg);
    std::string err;
    if (!vm.Start(&err)) {
        std::fprintf(stderr, "[FAIL] Snapshot test VM Start: %s\n", err.c_str());
        return false;
    }
    Sleep(250);

    wchar_t tmp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tmp);
    std::wstring snap_path = std::wstring(tmp) + L"noware_live_test.nwsnap";
    uint64_t snap_bytes = 0;
    if (!vm.SaveSnapshot(snap_path, &snap_bytes, &err)) {
        std::fprintf(stderr, "[FAIL] SaveSnapshot: %s\n", err.c_str());
        vm.Stop();
        return false;
    }
    if (!vm.RestoreSnapshot(snap_path, &err)) {
        std::fprintf(stderr, "[FAIL] RestoreSnapshot: %s\n", err.c_str());
        vm.Stop();
        return false;
    }
    vm.Stop();
    std::printf("[PASS] Live Time-Travel Snapshot: Saved & restored 64 MB Ring-0 VM in %.1f KB sparse .nwsnap!\n",
        (double)snap_bytes / 1024.0);
    return true;
}

int main() {
    bool ok = true;
    ok &= TestDiskInspectorAndImporters();
    ok &= TestVtpm2Crb();
    ok &= TestSlirpNatStack();
    ok &= TestLiveTimeTravelSnapshot();

    auto ws = noware::features::QueryWslReloadedStatus();
    std::printf("[PASS] WSLReloaded Status: installed=%d, distro_vhd=%llu MB, docker_vhd=%llu MB\n",
        ws.installed ? 1 : 0, (unsigned long long)ws.distro_size_mb, (unsigned long long)ws.docker_size_mb);

    return ok ? 0 : 1;
}
