#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include "noware/vmm.h"
#include "noware/block.h"
#include "noware/features.h"
#include "noware/shared_bridge.h"
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, msg) do { \
    if (cond) { std::printf("[PASS] %s\n", msg); g_pass++; } \
    else { std::printf("[FAIL] %s\n", msg); g_fail++; } \
} while (0)

static std::string HttpCall(uint16_t port, const char* req_str) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return {};
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0) { closesocket(s); return {}; }
    send(s, req_str, (int)std::strlen(req_str), 0);
    std::string out;
    char buf[4096];
    int n = 0;
    while ((n = recv(s, buf, sizeof(buf), 0)) > 0) out.append(buf, n);
    closesocket(s);
    return out;
}

int main() {
    std::printf("=== NoWare Seamless Input, Driverless FAT32/WebDAV Shared Folders & UI Scale Suite ===\n\n");
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);

    // 1. PS/2 IntelliMouse Scroll Wheel (0xF3 200,100,80 -> ID=3, 4-byte wheel packet + IRQ 12 byte-drain)
    noware::vmm::InterruptController ic;
    ic.SetIoApicRedir(12, 0x4C); // Route GSI 12 -> vector 0x4C
    noware::vmm::PitCmosPs2 ps2(&ic, 256ULL * 1024 * 1024);

    auto send_aux = [&](uint8_t b) {
        ps2.Write(0x64, 1, 0xD4);
        ps2.Write(0x60, 1, b);
    };
    send_aux(0xF3); send_aux(200);
    send_aux(0xF3); send_aux(100);
    send_aux(0xF3); send_aux(80);
    // Drain ACKs
    while (ps2.Read(0x64, 1) & 1) ps2.Read(0x60, 1);
    send_aux(0xF2); // Get Mouse ID
    uint8_t ack = (uint8_t)ps2.Read(0x60, 1);
    uint8_t mid = (uint8_t)ps2.Read(0x60, 1);
    CHECK(ack == 0xFA && mid == 0x03, "PS/2 IntelliMouse wheel negotiation (0xF3 200/100/80 -> ID=0x03)");

    send_aux(0xF4); // Enable reporting
    while (ps2.Read(0x64, 1) & 1) ps2.Read(0x60, 1);
    uint32_t tmpv = 0;
    while (ic.PopPendingVector(tmpv)) {}

    ps2.PushMouseEvent(12, -8, 0x01, 2); // Left click + move + wheel +2
    uint8_t pkt[4]{};
    int irq_retriggers = 0;
    for (int i = 0; i < 4; ++i) {
        CHECK((ps2.Read(0x64, 1) & 0x21) == 0x21, "PS/2 0x64 reports OBF|AUXB for 4-byte IntelliMouse packet");
        pkt[i] = (uint8_t)ps2.Read(0x60, 1);
        if (ic.HasPending()) { irq_retriggers++; ic.PopPendingVector(tmpv); }
    }
    CHECK((pkt[0] & 0x09) == 0x09 && pkt[1] == 12 && pkt[2] == 8 && (int8_t)pkt[3] == -2,
          "PS/2 4-byte IntelliMouse packet encodes buttons, dx, dy, and scroll wheel");
    CHECK(irq_retriggers >= 3, "PS/2 byte-drain re-asserts IRQ 12 cleanly for every remaining byte");

    // 2. ACPI DSDT PNP0303 (KBD) + PNP0F13 (MOU) presence in fw_cfg etc/acpi/tables
    noware::vmm::GuestMemory mem;
    mem.Allocate(64ULL * 1024 * 1024);
    auto fw = noware::vmm::CreateFwCfgDevice(mem, 64ULL * 1024 * 1024, 1);
    // Read file directory (selector 0x19) to locate etc/acpi/tables
    fw->Write(0, 2, 0x0019);
    auto rd_be32 = [&]() {
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v = (v << 8) | (uint8_t)fw->Read(1, 1);
        return v;
    };
    uint32_t fcnt = rd_be32();
    uint16_t acpi_sel = 0;
    uint32_t acpi_sz = 0;
    for (uint32_t i = 0; i < fcnt; ++i) {
        uint32_t sz = rd_be32();
        uint16_t sel = (uint16_t)(((uint8_t)fw->Read(1, 1) << 8) | (uint8_t)fw->Read(1, 1));
        fw->Read(1, 1); fw->Read(1, 1); // reserved
        char name[56]{};
        for (int k = 0; k < 56; ++k) name[k] = (char)fw->Read(1, 1);
        if (std::strcmp(name, "etc/acpi/tables") == 0) { acpi_sel = sel; acpi_sz = sz; }
    }
    std::vector<uint8_t> acpi_blob(acpi_sz);
    fw->Write(0, 2, acpi_sel);
    for (uint32_t i = 0; i < acpi_sz; ++i) acpi_blob[i] = (uint8_t)fw->Read(1, 1);
    auto has_seq = [&](const uint8_t* pat, size_t len) {
        for (size_t i = 0; i + len <= acpi_blob.size(); ++i)
            if (std::memcmp(acpi_blob.data() + i, pat, len) == 0) return true;
        return false;
    };
    const uint8_t pnp_kbd[4] = { 0x41, 0xD0, 0x03, 0x03 }; // PNP0303
    const uint8_t pnp_mou[4] = { 0x41, 0xD0, 0x0F, 0x13 }; // PNP0F13
    CHECK(has_seq(pnp_kbd, 4) && has_seq(pnp_mou, 4),
          "ACPI DSDT exposes ISA KBD_ (PNP0303 IRQ 1) and MOU_ (PNP0F13 IRQ 12) for Windows i8042prt.sys");

    // 3. Driverless FAT32 Virtual Share Drive Builder + Inspector verification
    std::wstring tmp_root = noware::features::GetNoWareDataRoot() + L"\\test_share_tmp";
    std::wstring tmp_link = noware::features::GetNoWareDataRoot() + L"\\test_link_tmp";
    CreateDirectoryW(tmp_root.c_str(), nullptr);
    CreateDirectoryW(tmp_link.c_str(), nullptr);
    {
        std::ofstream f1{std::filesystem::path(tmp_root + L"\\hello_from_host.txt")};
        f1 << "Hello from NoWare Host Share!";
        std::ofstream f2{std::filesystem::path(tmp_link + L"\\linked_doc.txt")};
        f2 << "Linked Host Folder File!";
    }
    std::wstring out_img = tmp_root + L"\\test_fat32_share.img";
    std::vector<noware::share::LinkedFolder> lfs = { { "WorkDocs", tmp_link, false, true } };
    uint32_t packed = 0;
    std::string err;
    bool built = noware::share::BuildFat32ShareImage(out_img, tmp_root, lfs, L"", 36, &packed, &err);
    CHECK(built && packed >= 3, "Built valid driverless 36 MB FAT32 virtual share disk with linked folder");

    noware::features::DiskInspection ins{};
    bool inspected = noware::features::InspectDisk(out_img, ins, &err);
    CHECK(inspected && !ins.partitions.empty() && ins.partitions[0].fs_magic.find("FAT32") != std::string::npos,
          "Disk Inspector confirms valid MBR + FAT32 partition on driverless share drive");

    // 3b. Native Apple macOS UDIF (.dmg koly + mish) Shared Drive Builder + Round-Trip Verification
    std::wstring out_dmg = tmp_root + L"\\test_macos_share.dmg";
    uint32_t dmg_files = 0;
    bool dmg_ok = noware::share::BuildMacOsDmgShareImage(out_dmg, tmp_root, lfs, L"", 36, &dmg_files, &err);
    CHECK(dmg_ok && dmg_files >= 5, "Built native Apple macOS UDIF (.dmg koly+mish) with Win/macOS/Linux auto-map scripts");
    noware::features::DiskInspection dmg_ins{};
    bool dmg_insp = noware::features::InspectDisk(out_dmg, dmg_ins, &err);
    CHECK(dmg_insp && dmg_ins.disk_info.format == noware::blk::DiskFormat::Dmg &&
          dmg_ins.disk_info.subtype.find("Apple UDIF") != std::string::npos &&
          !dmg_ins.partitions.empty() && dmg_ins.partitions[0].fs_magic.find("FAT32") != std::string::npos,
          "Round-trip InspectDisk verifies Apple UDIF .dmg (koly+mish) containing valid FAT32 volume");

    // 4. Built-in HTTP/WebDAV + Guest-Agent Bridge Server (port 18088)
    noware::share::SharedBridgeServer srv;
    CHECK(srv.Start(18088), "Started SharedBridgeServer (HTTP + WebDAV + Guest Agent API on :18088)");
    srv.SetActiveVmShare(tmp_root, lfs);
    srv.PushMouse(32000, 16000, 1, 3);
    srv.SetHostClipboard("NoWare Clipboard Sync OK");
    srv.NotifyFileDropped("hello_from_host.txt");

    std::string r_ping = HttpCall(18088, "GET /api/ping HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
    CHECK(r_ping.find("NoWare-Bridge-OK") != std::string::npos, "Guest Agent /api/ping responds OK");

    std::string r_mouse = HttpCall(18088, "GET /api/mouse HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
    CHECK(r_mouse.find("32000 16000 1 3") != std::string::npos, "Guest Agent /api/mouse streams exact abs coords + buttons + wheel");

    std::string r_clip = HttpCall(18088, "GET /api/clipboard HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
    CHECK(r_clip.find("NoWare Clipboard Sync OK") != std::string::npos, "Guest Agent /api/clipboard syncs host clipboard");

    std::string r_dav = HttpCall(18088, "PROPFIND / HTTP/1.1\r\nHost: 127.0.0.1\r\nDepth: 1\r\n\r\n");
    CHECK(r_dav.find("207 Multi-Status") != std::string::npos && r_dav.find("WorkDocs") != std::string::npos,
          "WebDAV PROPFIND returns RFC 4918 207 Multi-Status with linked Shared Folder 'WorkDocs'");

    std::string r_file = HttpCall(18088, "GET /files/WorkDocs/linked_doc.txt HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
    CHECK(r_file.find("Linked Host Folder File!") != std::string::npos,
          "WebDAV GET serves files directly from linked host folder without copying");

    std::string put_req = "PUT /files/guest_created.txt HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 14\r\n\r\nFrom Guest OS!";
    std::string r_put = HttpCall(18088, put_req.c_str());
    CHECK(r_put.find("201 Created") != std::string::npos, "WebDAV PUT writes guest-created file cleanly to host share");
    srv.Stop();

    // 5. Persistent UI Scale, Splitter & Light/Dark Theme Settings
    auto orig_ui = noware::share::LoadUiSettings();
    noware::share::UiSettings test_ui{ 1.40f, 320.0f, 340.0f, true, true };
    CHECK(noware::share::SaveUiSettings(test_ui), "Saved UI scale (140%), splitter widths & Light Theme to ui_settings.ini");
    auto loaded_ui = noware::share::LoadUiSettings();
    CHECK(loaded_ui.ui_scale > 1.39f && loaded_ui.ui_scale < 1.41f && loaded_ui.sidebar_width == 320.0f &&
          loaded_ui.inspector_width == 340.0f && loaded_ui.light_theme == true,
          "Reloaded UI scale, draggable splitter widths & Light Theme accurately");
    test_ui.light_theme = false;
    noware::share::SaveUiSettings(test_ui);
    auto loaded_dark = noware::share::LoadUiSettings();
    CHECK(loaded_dark.light_theme == false, "Reloaded Dark Theme preference accurately");
    noware::share::SaveUiSettings(orig_ui); // Restore user's settings

    // Clean temp files
    DeleteFileW((tmp_root + L"\\hello_from_host.txt").c_str());
    DeleteFileW((tmp_root + L"\\guest_created.txt").c_str());
    DeleteFileW(out_img.c_str());
    DeleteFileW(out_dmg.c_str());
    DeleteFileW((tmp_link + L"\\linked_doc.txt").c_str());
    RemoveDirectoryW(tmp_root.c_str());
    RemoveDirectoryW(tmp_link.c_str());

    WSACleanup();
    std::printf("\n=== Summary: %d PASSED, %d FAILED ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
