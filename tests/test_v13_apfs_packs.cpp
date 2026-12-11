// Comprehensive automated test for NoWare v1.3.0:
// Packs 1-6 + Full Apple APFS (NXSB -> OMAP -> APSB -> FS B-Tree File List & Extract)!

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "noware/block.h"
#include "noware/features.h"
#include "noware/v13_features.h"

#include <cassert>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

void W16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)(v & 0xFF); p[1] = (uint8_t)(v >> 8); }
void W32(uint8_t* p, uint32_t v) { W16(p, (uint16_t)v); W16(p + 2, (uint16_t)(v >> 16)); }
void W64(uint8_t* p, uint64_t v) { W32(p, (uint32_t)v); W32(p + 4, (uint32_t)(v >> 32)); }

// Build a genuine 8-block (32 KB) Apple APFS Container image:
//   Block 0: NXSB Container Superblock (nx_omap_oid=1, nx_fs_oid[0]=100)
//   Block 1: Container OMAP (om_tree_oid=2)
//   Block 2: Container OMAP B-tree leaf (OID 100 -> Block 3)
//   Block 3: APSB Volume Superblock ("Macintosh HD", apfs_omap_oid=4, apfs_root_tree_oid=200)
//   Block 4: Volume OMAP (om_tree_oid=5)
//   Block 5: Volume OMAP B-tree leaf (OID 200 -> Block 6)
//   Block 6: FS Root B-tree leaf (DIR_REC "README_APFS.txt" -> inode 42; FILE_EXTENT inode 42 -> Block 7)
//   Block 7: File Data ("Hello from Apple APFS on NoWare v1.3.0!")
void BuildSyntheticApfsImage(const fs::path& path, const std::string& payload) {
    constexpr uint32_t B = 4096;
    std::vector<uint8_t> img(8 * B, 0);
    auto blk = [&](uint32_t n) -> uint8_t* { return img.data() + n * B; };

    // Block 0: NXSB
    uint8_t* nx = blk(0);
    std::memcpy(nx + 32, "NXSB", 4);
    W32(nx + 36, B);
    W64(nx + 40, 8);
    W64(nx + 160, 1);   // nx_omap_oid = block 1
    W64(nx + 184, 100); // nx_fs_oid[0] = virtual OID 100

    // Block 1: Container OMAP
    W64(blk(1) + 48, 2); // om_tree_oid = block 2

    // Block 2: Container OMAP B-tree leaf (BTNODE_ROOT | BTNODE_LEAF | BTNODE_FIXED_KV_SIZE = 0x0007)
    {
        uint8_t* bt = blk(2);
        W16(bt + 32, 0x0007); W16(bt + 34, 0); W32(bt + 36, 1);
        W16(bt + 40, 0); W16(bt + 42, 4); // toc: 1 entry (4 bytes)
        W16(bt + 56, 0);  // key offset 0
        W16(bt + 58, 16); // val offset 16 from valAreaEnd (B - 40)
        uint32_t keyBase = 56 + 4;
        uint32_t valEnd  = B - 40;
        W64(bt + keyBase, 100); // ok_oid = 100
        W64(bt + keyBase + 8, 1);
        W64(bt + valEnd - 16 + 8, 3); // ov_paddr = block 3
    }

    // Block 3: APSB Volume Superblock
    {
        uint8_t* ap = blk(3);
        std::memcpy(ap + 32, "APSB", 4);
        W64(ap + 128, 4);   // apfs_omap_oid = block 4
        W64(ap + 136, 200); // apfs_root_tree_oid = virtual OID 200
        W64(ap + 616, 1);   // num_files
        W64(ap + 624, 1);   // num_dirs
        std::strncpy(reinterpret_cast<char*>(ap + 704), "Macintosh HD", 255);
    }

    // Block 4: Volume OMAP
    W64(blk(4) + 48, 5); // om_tree_oid = block 5

    // Block 5: Volume OMAP B-tree leaf (OID 200 -> Block 6)
    {
        uint8_t* bt = blk(5);
        W16(bt + 32, 0x0007); W16(bt + 34, 0); W32(bt + 36, 1);
        W16(bt + 40, 0); W16(bt + 42, 4);
        W16(bt + 56, 0); W16(bt + 58, 16);
        uint32_t keyBase = 56 + 4;
        uint32_t valEnd  = B - 40;
        W64(bt + keyBase, 200);
        W64(bt + valEnd - 16 + 8, 6); // ov_paddr = block 6
    }

    // Block 6: FS Root B-tree leaf (variable KV: BTNODE_ROOT | BTNODE_LEAF = 0x0003)
    {
        uint8_t* bt = blk(6);
        W16(bt + 32, 0x0003); W16(bt + 34, 0); W32(bt + 36, 2);
        W16(bt + 40, 0); W16(bt + 42, 16); // 2 kvloc_t entries (16 bytes)
        uint32_t keyBase = 56 + 16;
        uint32_t valEnd  = B - 40;

        // Entry 0: APFS_TYPE_DIR_REC (type=9, parent=2, name="README_APFS.txt") -> file_id=42
        std::string fname = "README_APFS.txt";
        uint16_t k0Len = (uint16_t)(12 + fname.size() + 1);
        uint16_t v0Len = 18;
        W16(bt + 56 + 0, 0);     W16(bt + 56 + 2, k0Len);
        W16(bt + 56 + 4, v0Len); W16(bt + 56 + 6, v0Len);
        W64(bt + keyBase, (9ULL << 60) | 2ULL);
        W32(bt + keyBase + 8, (uint32_t)(fname.size() + 1));
        std::memcpy(bt + keyBase + 12, fname.c_str(), fname.size() + 1);
        W64(bt + valEnd - v0Len + 0, 42); // file_id = 42
        W16(bt + valEnd - v0Len + 16, 8); // DT_REG

        // Entry 1: APFS_TYPE_FILE_EXTENT (type=8, inode=42, logical=0) -> length=payload.size(), pblk=7
        uint16_t k1Off = k0Len;
        uint16_t k1Len = 16;
        uint16_t v1Off = v0Len + 16;
        uint16_t v1Len = 16;
        W16(bt + 56 + 8,  k1Off); W16(bt + 56 + 10, k1Len);
        W16(bt + 56 + 12, v1Off); W16(bt + 56 + 14, v1Len);
        W64(bt + keyBase + k1Off + 0, (8ULL << 60) | 42ULL);
        W64(bt + keyBase + k1Off + 8, 0); // logical 0
        W64(bt + valEnd - v1Off + 0, payload.size());
        W64(bt + valEnd - v1Off + 8, 7);  // phys block 7
    }

    // Block 7: File Data
    std::memcpy(blk(7), payload.data(), payload.size());

    std::ofstream f{path, std::ios::binary};
    f.write(reinterpret_cast<const char*>(img.data()), img.size());
}

} // namespace

int main() {
    std::cout << "=== NoWare v1.3.0 Full Packs 1-6 + Apple APFS Verification Suite ===\n";
    fs::path tmp = fs::temp_directory_path() / "noware_v13_test";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);
    std::string err;

    // ---- Pack 1: Screenshot BMP + Native RIFF-AVI Recorder ----
    {
        std::vector<uint32_t> px(64 * 48, 0xFF38BDF8u);
        fs::path bmpPath = tmp / "shot.bmp";
        assert(noware::v13::SaveFramebufferScreenshotBmp(bmpPath.wstring(), px.data(), 64, 48, false, &err));
        assert(fs::file_size(bmpPath) > 54);

        fs::path aviPath = tmp / "rec.avi";
        noware::v13::AviRecorder rec;
        assert(rec.Start(aviPath.wstring(), 64, 48, 15, &err));
        assert(rec.WriteFrameBgra(px.data(), 64, 48));
        assert(rec.WriteFrameBgra(px.data(), 64, 48));
        assert(rec.Stop());
        assert(rec.FrameCount() == 2);
        std::ifstream af{aviPath, std::ios::binary};
        char hdr[12]{}; af.read(hdr, 12);
        assert(std::memcmp(hdr, "RIFF", 4) == 0 && std::memcmp(hdr + 8, "AVI ", 4) == 0);
        std::cout << "[PASS] Pack 1: Screenshot BMP + Native RIFF-AVI Recorder (2 frames, " << fs::file_size(aviPath) << " bytes)\n";
    }

    // ---- Pack 2: Built-In VNC (RFB 3.8) + Web Console HTTP Server ----
    {
        noware::v13::RemoteDisplayServer srv;
        assert(srv.Start(nullptr, 15900, 16080));
        Sleep(150);

        WSADATA wsa{}; WSAStartup(MAKEWORD(2, 2), &wsa);
        SOCKET sv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); a.sin_port = htons(15900);
        assert(connect(sv, (sockaddr*)&a, sizeof(a)) == 0);
        char rfb[16]{}; int n = recv(sv, rfb, 12, 0);
        assert(n == 12 && std::strncmp(rfb, "RFB 003.008\n", 12) == 0);
        closesocket(sv);

        SOCKET sw = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        a.sin_port = htons(16080);
        assert(connect(sw, (sockaddr*)&a, sizeof(a)) == 0);
        const char* req = "GET /status HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
        send(sw, req, (int)std::strlen(req), 0);
        char wbuf[512]{}; int wn = recv(sw, wbuf, sizeof(wbuf) - 1, 0);
        assert(wn > 0 && std::strstr(wbuf, "NoWare Web Console") != nullptr);
        closesocket(sw);

        srv.Stop();
        std::cout << "[PASS] Pack 2: Native RFB 3.8 VNC Server (:15900) & Web Console (:16080) verified live!\n";
    }

    // ---- Pack 3: Instant Linked Clones + OVA/OVF Export & Import ----
    {
        fs::path baseRaw = tmp / "base.raw";
        assert(noware::blk::CreateDisk(baseRaw.wstring(), noware::blk::DiskFormat::Raw, 1024 * 1024, false, &err));
        noware::VmConfig baseCfg{};
        baseCfg.id = L"demo-base"; baseCfg.name = L"Demo Base VM"; baseCfg.vcpus = 2; baseCfg.memory_mb = 512;
        noware::DiskAttachment da{};
        da.path = baseRaw.wstring(); da.bus = "virtio-scsi"; da.lun = 0; da.use_cow_overlay = true;
        baseCfg.disks.push_back(da);

        noware::VmConfig cloneCfg{};
        assert(noware::v13::CreateLinkedCloneVm(baseCfg, L"Demo Linked Clone", (tmp / "clones").wstring(), cloneCfg, &err));
        assert(fs::exists(tmp / "clones" / "demo-base-clone_disk0.nwdiff"));
        assert(fs::exists(tmp / "clones" / "demo-base-clone.nwvm"));

        fs::path ovaPath = tmp / "demo.ova";
        assert(noware::v13::ExportVmToOva(baseCfg, ovaPath.wstring(), &err));
        noware::VmConfig impCfg{};
        assert(noware::v13::ImportOvaOrOvfFile(ovaPath.wstring(), (tmp / "ova_imp").wstring(), impCfg, &err));
        assert(impCfg.vcpus == 2 && impCfg.memory_mb == 512 && impCfg.disks.size() == 1);
        std::cout << "[PASS] Pack 3: Zero-Space Linked Clone (.nwdiff/.nwvm) + .ova Export/Import verified!\n";
    }

    // ---- Pack 4 + Apple APFS: APFS Container/Volume/B-Tree File Listing & Extraction + Real ISO/ext4 ----
    {
        fs::path apfsImg = tmp / "mac_apfs_test.dmg";
        const std::string apfsPayload = "Hello from Apple APFS on NoWare v1.3.0!";
        BuildSyntheticApfsImage(apfsImg, apfsPayload);

        std::string fsType;
        std::vector<noware::v13::FsEntry> entries;
        assert(noware::v13::ListImageFiles(apfsImg.wstring(), fsType, entries, &err));
        assert(fsType.find("Apple APFS") != std::string::npos);
        assert(fsType.find("Macintosh HD") != std::string::npos);
        assert(entries.size() == 1 && entries[0].name == "README_APFS.txt");

        fs::path apfsOut = tmp / "extracted_apfs.txt";
        assert(noware::v13::ExtractImageFile(apfsImg.wstring(), "README_APFS.txt", apfsOut.wstring(), &err));
        std::ifstream ef{apfsOut};
        std::string got((std::istreambuf_iterator<char>(ef)), std::istreambuf_iterator<char>());
        assert(got == apfsPayload);
        std::cout << "[PASS] Pack 4 (Apple APFS): Listed '" << fsType << "' & extracted README_APFS.txt byte-for-byte!\n";

        // Test real alpine.iso (ISO-9660) & distro.vhd (ext4) if present!
        if (fs::exists(L"C:\\Program Files\\VMware-WSL\\alpine.iso")) {
            assert(noware::v13::ListImageFiles(L"C:\\Program Files\\VMware-WSL\\alpine.iso", fsType, entries, &err));
            assert(fsType == "ISO-9660" && !entries.empty());
            std::cout << "[PASS] Pack 4 (ISO-9660): Listed " << entries.size() << " entries inside real alpine.iso!\n";
        }
        if (fs::exists(L"C:\\Program Files\\VMware-WSL\\distro.vhd")) {
            assert(noware::v13::ListImageFiles(L"C:\\Program Files\\VMware-WSL\\distro.vhd", fsType, entries, &err));
            assert(fsType == "Linux ext4" && !entries.empty());
            std::cout << "[PASS] Pack 4 (Linux ext4): Listed " << entries.size() << " root entries inside real distro.vhd!\n";
        }
    }

    // ---- Pack 5: ISO-9660 Builder + cloud-init + Windows autounattend.xml ----
    {
        fs::path ciIso = tmp / "cidata.iso";
        fs::path uaIso = tmp / "autounattend.iso";
        assert(noware::v13::BuildCloudInitSeedIso(ciIso.wstring(), "noware-box", "noware", "secret", "", &err));
        assert(noware::v13::BuildWindowsUnattendIso(uaIso.wstring(), "NOWARE-WIN11", "Admin", "secret", true, &err));

        std::string fsType; std::vector<noware::v13::FsEntry> entries;
        assert(noware::v13::ListImageFiles(uaIso.wstring(), fsType, entries, &err));
        assert(fsType == "ISO-9660" && entries.size() == 1);
        fs::path uaOut = tmp / "got_unattend.xml";
        assert(noware::v13::ExtractImageFile(uaIso.wstring(), "autounattend.xml", uaOut.wstring(), &err));
        std::ifstream uf{uaOut};
        std::string xml((std::istreambuf_iterator<char>(uf)), std::istreambuf_iterator<char>());
        assert(xml.find("BypassTPMCheck") != std::string::npos);
        std::cout << "[PASS] Pack 5: Built cloud-init CIDATA & Windows autounattend.xml ISOs and verified extraction!\n";
    }

    // ---- Pack 6: COM1-over-TCP Bridge + Host USB Inventory ----
    {
        noware::v13::SerialTcpBridge ser;
        std::string rxGot;
        assert(ser.Start(19444, [&](const std::string& s) { rxGot += s; }));
        Sleep(150);
        SOCKET sc = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); a.sin_port = htons(19444);
        assert(connect(sc, (sockaddr*)&a, sizeof(a)) == 0);
        std::string bnr; char chunk[128]{};
        for (int tries = 0; tries < 10 && bnr.find("Connected]") == std::string::npos; ++tries) {
            int bn = recv(sc, chunk, sizeof(chunk) - 1, 0);
            if (bn <= 0) break;
            bnr.append(chunk, bn);
        }
        assert(bnr.find("NoWare COM1-over-TCP") != std::string::npos);
        send(sc, "ls\n", 3, 0);
        Sleep(100);
        assert(rxGot.find("ls") != std::string::npos);
        closesocket(sc);
        ser.Stop();

        auto usbs = noware::v13::EnumerateHostUsbDevices();
        std::cout << "[PASS] Pack 6: COM1-over-TCP (:19444) verified live + SetupAPI found " << usbs.size() << " host USB devices!\n";
    }

    fs::remove_all(tmp, ec);
    std::cout << "=== ALL NOWARE v1.3.0 PACKS 1-6 + APPLE APFS TESTS PASSED ===\n";
    return 0;
}
