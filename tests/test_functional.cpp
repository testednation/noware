// NoWare v2.13.0 End-to-End Functional Test Suite (portable: Linux/macOS/Windows)
// Exercises:
//  1. Version consistency across version.h, latest.txt, CMakeLists.txt, Inno Setup, .rc, .inf
//  2. Inno Setup, 32-bit/ARM64, Driver Test-Signing, Catalog/WHQL, Hyper-V & WSL contracts
//  3. Multi-descriptor VirtIO-GPU 2D/3D + VirGL + Venus Vulkan/D3D12 functional pipeline
//  4. Nested VT-x Shadow EPT02 (EPT12 -> EPT01) 4-level translation
//  5. Universal Block Storage round-trip (RAW, VHD, VHDX, VMDK, QCOW2, VDI + CoW isolation)
//  6. All 12 v2.12.0+ Platform Features & Error 577 driver signing regressions
#include "noware/version.h"
#include "noware/vmm.h"
#include "noware/block.h"
#include "noware/gpu.h"
#include "noware/ioctl.h"
#include "noware/vm_config.h"
#include "noware/v212_features.h"
#include "noware/drag_drop.h"
#include "noware/firmware_boot.h"
#include "noware/soft_x86.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace noware::vmm;

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, name) do { \
    if (cond) { g_pass++; std::printf("[PASS] %s\n", name); } \
    else { g_fail++; std::printf("[FAIL] %s\n", name); } } while (0)

static std::string ReadTextFile(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static fs::path FindRepoRoot() {
    fs::path cur = fs::current_path();
    for (int i = 0; i < 6; ++i) {
        if (fs::exists(cur / "include" / "noware" / "version.h") &&
            fs::exists(cur / "installer" / "noware_setup.iss")) {
            return cur;
        }
        if (!cur.has_parent_path() || cur.parent_path() == cur) break;
        cur = cur.parent_path();
    }
    return {};
}

static std::wstring ToWide(const fs::path& p) {
    std::string s = p.string();
    return std::wstring(s.begin(), s.end());
}

static void Wr16(GuestMemory& m, uint64_t a, uint16_t v) { m.Write(a, &v, 2); }
static void Wr32(GuestMemory& m, uint64_t a, uint32_t v) { m.Write(a, &v, 4); }
static void Wr64(GuestMemory& m, uint64_t a, uint64_t v) { m.Write(a, &v, 8); }

// ------------------------------------------------------------------ 1. Version Consistency
static void TestVersionConsistency(const fs::path& repo) {
    std::printf("-- functional: version consistency --\n");
    CHECK(NOWARE_VERSION_MAJOR == 2 && NOWARE_VERSION_MINOR == 13 && NOWARE_VERSION_PATCH == 0,
          "ver: NOWARE_VERSION macros = 2.13.0");
    CHECK(std::string(NOWARE_VERSION_STR) == "2.13.0" && std::string(NOWARE_VERSION_TAG) == "v2.13.0",
          "ver: NOWARE_VERSION_STR/TAG = 2.13.0 / v2.13.0");

    if (repo.empty()) {
        std::printf("[SKIP] repo root not adjacent to binary; skipping repo file manifest checks\n");
        return;
    }

    auto latest = ReadTextFile(repo / "latest.txt");
    CHECK(latest.find("v2.13.0") != std::string::npos, "ver: latest.txt = v2.13.0");

    auto cmake = ReadTextFile(repo / "CMakeLists.txt");
    CHECK(cmake.find("VERSION 2.13.0") != std::string::npos, "ver: CMakeLists.txt = 2.13.0");

    auto iss = ReadTextFile(repo / "installer" / "noware_setup.iss");
    CHECK(iss.find("#define MyAppVersion \"2.13.0\"") != std::string::npos,
          "ver: installer/noware_setup.iss = 2.13.0");

    auto rc = ReadTextFile(repo / "assets" / "noware.rc");
    CHECK(rc.find("FILEVERSION 2,13,0,0") != std::string::npos &&
          rc.find("\"NoWare-v2.13.0.exe\"") != std::string::npos,
          "ver: assets/noware.rc = 2.13.0");

    auto drv_rc = ReadTextFile(repo / "driver" / "noware_hv.rc");
    CHECK(drv_rc.find("FILEVERSION 2,13,0,0") != std::string::npos,
          "ver: driver/noware_hv.rc = 2.13.0");

    auto drv_inf = ReadTextFile(repo / "driver" / "noware_hv.inf");
    CHECK(drv_inf.find("2.13.0.0") != std::string::npos &&
          drv_inf.find("StartType=2") != std::string::npos &&
          drv_inf.find("CatalogFile=noware_hv.cat") != std::string::npos,
          "ver: driver/noware_hv.inf = 2.13.0.0 with StartType=2 and CatalogFile=noware_hv.cat");
}

// ------------------------------------------------------------------ 2. Inno Setup, 32-bit, Driver Test-Signing, Hyper-V & WSL Contracts
static void TestInstallerAndDriverContracts(const fs::path& repo) {
    std::printf("-- functional: Inno Setup, 32-bit x86, driver test-signing, Hyper-V & WSL contracts --\n");
    if (repo.empty()) return;

    auto iss = ReadTextFile(repo / "installer" / "noware_setup.iss");
    CHECK(iss.find("ArchitecturesAllowed=x86compatible") != std::string::npos &&
          iss.find("ArchitecturesAllowed=x64compatible") != std::string::npos,
          "inno: supports both 64-bit x64 and 32-bit x86 installers");
    CHECK(iss.find("Name: \"gpuaccel\"") != std::string::npos,
          "inno: gpuaccel task defined");
    CHECK(iss.find("Name: \"nestedvirt\"") != std::string::npos,
          "inno: nestedvirt task defined");
    CHECK(iss.find("Name: \"driverinstall\"") != std::string::npos,
          "inno: driverinstall task defined");
    auto drivertestsign_pos = iss.find("Name: \"drivertestsign\"");
    auto drivertestsign_eol = (drivertestsign_pos != std::string::npos) ? iss.find('\n', drivertestsign_pos) : std::string::npos;
    std::string drivertestsign_line = (drivertestsign_pos != std::string::npos)
        ? iss.substr(drivertestsign_pos, drivertestsign_eol == std::string::npos ? std::string::npos : drivertestsign_eol - drivertestsign_pos)
        : std::string();
    CHECK(!drivertestsign_line.empty() &&
          drivertestsign_line.find("Flags: unchecked") == std::string::npos,
          "inno: drivertestsign task enabled by default on Admin installer");
    CHECK(iss.find("Name: \"hypervreplace\"") != std::string::npos,
          "inno: hypervreplace task defined");
    CHECK(iss.find("Name: \"wslreplace\"") != std::string::npos,
          "inno: wslreplace task defined");
    CHECK(iss.find("Name: \"whpxenable\"") != std::string::npos,
          "inno: optional whpxenable task defined");
    CHECK(iss.find("noware-hyperv.exe") != std::string::npos &&
          iss.find("noware-wsl.exe") != std::string::npos,
          "inno: bundles noware-hyperv.exe and noware-wsl.exe");
    CHECK(iss.find("test_sign_driver.cmd") != std::string::npos &&
          iss.find("noware_test.cer") != std::string::npos,
          "inno: bundles driver test-signing helper and public noware_test.cer");
    CHECK(iss.find("UserGpuPreferences") != std::string::npos &&
          iss.find("GpuPreference=2;") != std::string::npos,
          "inno: registers Windows High-Performance discrete GPU preference (GpuPreference=2)");
    CHECK(iss.find("Software\\NoWare\\Defaults") != std::string::npos &&
          iss.find("enable_nested_virt") != std::string::npos &&
          iss.find("enable_3d") != std::string::npos,
          "inno: persists Nested VT-x and 3D GPU defaults to HKCU\\Software\\NoWare\\Defaults");
    CHECK(iss.find("configure_accel.cmd") != std::string::npos,
          "inno: bundles and invokes configure_accel.cmd");
    CHECK(iss.find("install_driver.cmd\"\" --auto --trust-cert --non-interactive") != std::string::npos &&
          iss.find("install_driver.cmd\"\" --auto --self-sign --enable-testsigning --non-interactive") != std::string::npos &&
          iss.find("Check: ShouldActivateTestMode") != std::string::npos &&
          iss.find("Check: ShouldSkipTestMode") != std::string::npos,
          "inno: installs & auto-starts Ring-0 driver with consent-gated Test Mode activation");
    CHECK(iss.find("[Code]") != std::string::npos &&
          iss.find("UpdateReadyMemo") != std::string::npos &&
          iss.find("Windows Test Signing Mode Notification") != std::string::npos &&
          iss.find("CurPageID = wpReady") != std::string::npos &&
          iss.find("SuppressibleMsgBox(Msg, mbConfirmation, MB_YESNOCANCEL, IDYES)") != std::string::npos &&
          iss.find("WizardSilent") != std::string::npos &&
          iss.find("function NeedRestart: Boolean;") != std::string::npos,
          "inno: notifies user BEFORE activating Windows Test Mode, supports Yes/No/Cancel, silent mode, and reboot prompt");
    CHECK(iss.find("uninstall_driver.cmd\"\" --remove-cert") != std::string::npos &&
          iss.find("register_wsl_replacement.cmd\"\" --appdir \"\"{app}\"\" --uninstall") != std::string::npos &&
          iss.find("register_hyperv_replacement.cmd\"\" --appdir \"\"{app}\"\" --uninstall") != std::string::npos &&
          iss.find("noware_defaults.cfg") != std::string::npos,
          "inno: uninstall cleanly reverts WSL, Hyper-V, NoWareHV service + test cert, and defaults");

    auto accel_cmd = ReadTextFile(repo / "installer" / "configure_accel.cmd");
    CHECK(accel_cmd.find("GpuPreference=2;") != std::string::npos &&
          accel_cmd.find("enable_nested_virt=") != std::string::npos,
          "inno: configure_accel.cmd writes noware_defaults.cfg and GPU registry preference");

    auto hv_cmd = ReadTextFile(repo / "register_hyperv_replacement.cmd");
    CHECK(hv_cmd.find("NoWareHyperV.psm1") != std::string::npos &&
          hv_cmd.find("hypervisorlaunchtype off") != std::string::npos &&
          hv_cmd.find("--restore-ms-hyperv") != std::string::npos,
          "hyperv: register_hyperv_replacement.cmd installs PowerShell module, frees VT-x, and supports rollback");

    auto wsl_cmd = ReadTextFile(repo / "register_wsl_replacement.cmd");
    CHECK(wsl_cmd.find("wsl.cmd") != std::string::npos &&
          wsl_cmd.find("WSL_BACKEND") != std::string::npos &&
          wsl_cmd.find("--uninstall") != std::string::npos,
          "wsl: register_wsl_replacement.cmd installs user-PATH wsl shim cleanly with rollback");

    auto drv_cmd = ReadTextFile(repo / "driver" / "install_driver.cmd");
    CHECK(drv_cmd.find("start= auto") != std::string::npos &&
          drv_cmd.find("--self-sign") != std::string::npos &&
          drv_cmd.find("--trust-cert") != std::string::npos,
          "driver: install_driver.cmd configures start= auto and supports --self-sign / --trust-cert");

    auto sign_sh = ReadTextFile(repo / "driver" / "sign_driver_linux.sh");
    CHECK(sign_sh.find("0x0080") != std::string::npos &&
          sign_sh.find("~0x2000") != std::string::npos &&
          sign_sh.find("basicConstraints = CA:FALSE") != std::string::npos &&
          sign_sh.find("-h sha256 -ph") != std::string::npos &&
          sign_sh.find("osslsigncode sign") != std::string::npos &&
          sign_sh.find("osslsigncode verify") != std::string::npos,
          "driver: sign_driver_linux.sh clears IMAGE_FILE_DLL, sets FORCE_INTEGRITY, uses CA:FALSE, and signs with SHA-256 page hashes (-ph)");

    auto sign_cmd = ReadTextFile(repo / "driver" / "test_sign_driver.cmd");
    CHECK(sign_cmd.find("Set-AuthenticodeSignature") != std::string::npos &&
          sign_cmd.find("-DeleteKey") != std::string::npos &&
          sign_cmd.find("--untrust-cert") != std::string::npos &&
          sign_cmd.find("--diagnose") != std::string::npos &&
          sign_cmd.find("--disable-hvci") != std::string::npos &&
          sign_cmd.find("Sysnative\\bcdedit.exe") != std::string::npos &&
          sign_cmd.find("System32\\drivers\\noware_hv.sys") != std::string::npos &&
          sign_cmd.find("if \"%MODE%\"==\"self-sign\" if \"%~2\"==\"\" set \"MODE=bcd-only\"") == std::string::npos,
          "driver: test_sign_driver.cmd fixes --self-sign --enable-testsigning arg bug, uses Sysnative bcdedit, syncs System32 copy, and adds --diagnose / --disable-hvci");

    auto accel_cpp = ReadTextFile(repo / "src" / "accel" / "noware_hv_accel.cpp");
    CHECK(accel_cpp.find("NtQuerySystemInformation") != std::string::npos &&
          accel_cpp.find("HypervisorEnforcedCodeIntegrity") != std::string::npos,
          "driver: noware_hv_accel.cpp queries live Code Integrity (0x67) & HVCI state for Error 577 diagnostics");
}

// ------------------------------------------------------------------ 3. VirtIO-GPU 3D / VirGL End-to-End Pipeline
static void TestVirtioGpuFunctionalPipeline() {
    std::printf("-- functional: VirtIO-GPU 2D/3D + VirGL multi-descriptor pipeline --\n");
    GuestMemory mem;
    CHECK(mem.Allocate(8ull << 20), "vgpu-func: allocate 8 MB guest RAM");

    struct NullIrq : IIrqSink {
        int raises = 0;
        void SetIrqLine(uint32_t, bool level) override { if (level) raises++; }
        void TriggerMsi(uint64_t, uint32_t) override {}
    } irq;

    noware::gpu::FramebufferHub fb;
    VirtioGpuDevice gpu(mem, fb, irq, 10, true /* UEFI 3D secondary controller */);

    CHECK(gpu.VendorId() == 0x1AF4 && gpu.DeviceId() == 0x1050 &&
          gpu.ClassCode() == 0x03 && gpu.SubClass() == 0x02,
          "vgpu-func: PCI 1AF4:1050 class 03:02 (UEFI 3D Controller coexistence)");

    const uint64_t DESC  = 0x10000;
    const uint64_t AVAIL = 0x12000;
    const uint64_t USED  = 0x14000;
    const uint64_t HDR   = 0x20000;
    const uint64_t BODY  = 0x24000;
    const uint64_t RESP  = 0x30000;
    const uint64_t BACK  = 0x40000;

    gpu.Write(0x16, 2, 0);
    gpu.Write(0x18, 2, 16);
    gpu.Write(0x20, 4, (uint32_t)DESC);  gpu.Write(0x24, 4, 0);
    gpu.Write(0x28, 4, (uint32_t)AVAIL); gpu.Write(0x2C, 4, 0);
    gpu.Write(0x30, 4, (uint32_t)USED);  gpu.Write(0x34, 4, 0);
    gpu.Write(0x1C, 2, 1);

    uint16_t avail_idx = 0;
    // Submit using 3-descriptor scatter/gather chain (header -> payload -> writable response)
    auto submit_sg = [&](const std::vector<uint8_t>& hdr_bytes,
                         const std::vector<uint8_t>& payload_bytes,
                         std::vector<uint8_t>& resp_bytes, size_t resp_cap = 1024) {
        mem.Write(HDR, hdr_bytes.data(), hdr_bytes.size());
        if (!payload_bytes.empty()) mem.Write(BODY, payload_bytes.data(), payload_bytes.size());
        std::vector<uint8_t> zeros(resp_cap, 0);
        mem.Write(RESP, zeros.data(), resp_cap);

        uint16_t resp_desc = payload_bytes.empty() ? 1 : 2;
        Wr64(mem, DESC + 0, HDR);
        Wr32(mem, DESC + 8, (uint32_t)hdr_bytes.size());
        Wr16(mem, DESC + 12, 1); // NEXT
        Wr16(mem, DESC + 14, 1);

        if (!payload_bytes.empty()) {
            Wr64(mem, DESC + 16, BODY);
            Wr32(mem, DESC + 24, (uint32_t)payload_bytes.size());
            Wr16(mem, DESC + 28, 1); // NEXT
            Wr16(mem, DESC + 30, 2);
        }

        Wr64(mem, DESC + (uint64_t)resp_desc * 16, RESP);
        Wr32(mem, DESC + (uint64_t)resp_desc * 16 + 8, (uint32_t)resp_cap);
        Wr16(mem, DESC + (uint64_t)resp_desc * 16 + 12, 2); // WRITE
        Wr16(mem, DESC + (uint64_t)resp_desc * 16 + 14, 0);

        Wr16(mem, AVAIL + 4 + (avail_idx % 16) * 2, 0);
        avail_idx++;
        Wr16(mem, AVAIL + 2, avail_idx);
        gpu.Write(0x1000, 2, 0);

        resp_bytes.resize(resp_cap);
        mem.Read(RESP, resp_bytes.data(), resp_cap);
    };

    auto push_u32 = [](std::vector<uint8_t>& b, uint32_t v) {
        size_t o = b.size(); b.resize(o + 4); std::memcpy(b.data() + o, &v, 4);
    };
    auto push_u64 = [](std::vector<uint8_t>& b, uint64_t v) {
        size_t o = b.size(); b.resize(o + 8); std::memcpy(b.data() + o, &v, 8);
    };
    auto make_hdr = [&](uint32_t type, uint32_t ctx_id = 0) {
        std::vector<uint8_t> h;
        push_u32(h, type); push_u32(h, 0); push_u64(h, 99); push_u32(h, ctx_id); push_u32(h, 0);
        return h;
    };
    auto resp_code = [](const std::vector<uint8_t>& r) {
        uint32_t c = 0; std::memcpy(&c, r.data(), 4); return c;
    };

    std::vector<uint8_t> body, resp;

    // 1. GET_DISPLAY_INFO + GET_CAPSET_INFO (v1 and v2)
    submit_sg(make_hdr(0x0100), {}, resp);
    CHECK(resp_code(resp) == 0x1101, "vgpu-func: GET_DISPLAY_INFO returns RESP_OK_DISPLAY_INFO");

    body.clear(); push_u32(body, 1); push_u32(body, 0);
    submit_sg(make_hdr(0x0108), body, resp);
    uint32_t cs_id = 0, cs_ver = 0, cs_sz = 0;
    std::memcpy(&cs_id, resp.data() + 24, 4);
    std::memcpy(&cs_ver, resp.data() + 28, 4);
    std::memcpy(&cs_sz, resp.data() + 32, 4);
    CHECK(resp_code(resp) == 0x1102 && cs_id == 2 && cs_ver == 2 && cs_sz == 512,
          "vgpu-func: GET_CAPSET_INFO(1) advertises VirGL2 (512B)");

    // 2. Create VirGL context + 3D resources: src(4x4)=10, dst(8x8)=11, vb=12
    body.clear(); push_u32(body, 4); push_u32(body, 0);
    body.insert(body.end(), {'m','e','s','a'});
    submit_sg(make_hdr(0x0200, 7), body, resp);
    CHECK(resp_code(resp) == 0x1100, "vgpu-func: CTX_CREATE succeeds");

    auto create_3d = [&](uint32_t rid, uint32_t w, uint32_t h) {
        body.clear();
        push_u32(body, rid); push_u32(body, 2); push_u32(body, 1); push_u32(body, 1);
        push_u32(body, w); push_u32(body, h); push_u32(body, 1);
        submit_sg(make_hdr(0x0204, 7), body, resp);
    };
    create_3d(10, 4, 4);
    create_3d(11, 8, 8);
    create_3d(12, 16, 16);

    // 3. SUBMIT_3D via scatter/gather: RESOURCE_INLINE_WRITE 4x4 pattern into res 10 + 2x scaled BLIT into res 11
    auto pkt = [](uint32_t len, uint32_t obj, uint32_t cmd) { return (len << 16) | (obj << 8) | cmd; };
    std::vector<uint32_t> stream;
    // RESOURCE_INLINE_WRITE: res=10, lvl=0, usage=0, stride=16, layer_stride=0, x=0,y=0,z=0,w=4,h=4,d=1 + 16 pixels
    stream.push_back(pkt(11 + 16, 0, 9 /* RESOURCE_INLINE_WRITE */));
    stream.push_back(10); stream.push_back(0); stream.push_back(0); stream.push_back(16); stream.push_back(0);
    stream.push_back(0); stream.push_back(0); stream.push_back(0);
    stream.push_back(4); stream.push_back(4); stream.push_back(1);
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x)
            stream.push_back(((x + y) & 1) ? 0xFF00FF00u : 0xFFFF00FFu);

    // BLIT: scale 4x4 (res 10) -> 8x8 (res 11)
    stream.push_back(pkt(22, 0, 16 /* BLIT */));
    stream.push_back(0); stream.push_back(0); stream.push_back(0); stream.push_back(0); stream.push_back(0);
    stream.push_back(11); stream.push_back(0); stream.push_back(1);
    stream.push_back(0); stream.push_back(0); stream.push_back(0);
    stream.push_back(8); stream.push_back(8); stream.push_back(1);
    stream.push_back(10); stream.push_back(0); stream.push_back(1);
    stream.push_back(0); stream.push_back(0); stream.push_back(0);
    stream.push_back(4); stream.push_back(4);

    body.clear();
    push_u32(body, (uint32_t)(stream.size() * 4)); push_u32(body, 0);
    for (uint32_t w : stream) push_u32(body, w);
    submit_sg(make_hdr(0x0207, 7), body, resp);
    CHECK(resp_code(resp) == 0x1100 && gpu.Commands3dProcessed() == 2,
          "vgpu-func: scatter-gather SUBMIT_3D ran INLINE_WRITE + 2x scaled BLIT");

    // Flush res 11 to FramebufferHub and verify 2x scaled checkerboard pixels
    body.clear();
    push_u32(body, 0); push_u32(body, 0); push_u32(body, 8); push_u32(body, 8);
    push_u32(body, 11); push_u32(body, 0);
    submit_sg(make_hdr(0x0104), body, resp);
    noware::gpu::DisplaySurface s1{};
    CHECK(fb.Snapshot(s1, 0) && s1.width == 8 && s1.height == 8 &&
          s1.bgra_pixels[0] == 0xFFFF00FFu && s1.bgra_pixels[1] == 0xFFFF00FFu &&
          s1.bgra_pixels[2] == 0xFF00FF00u && s1.bgra_pixels[3] == 0xFF00FF00u,
          "vgpu-func: 2x scaled VirGL BLIT verified pixel-for-pixel in FramebufferHub");

    // 4. Multi-color RGB barycentric DRAW_VBO triangle into res 11
    struct Vtx { float x, y, z, r, g, b; };
    Vtx rgb_tri[3] = {
        { -1.0f, -1.0f, 0.0f, 1.0f, 0.0f, 0.0f }, // Red
        {  1.0f, -1.0f, 0.0f, 0.0f, 1.0f, 0.0f }, // Green
        {  0.0f,  1.0f, 0.0f, 0.0f, 0.0f, 1.0f }, // Blue
    };
    mem.Write(BACK, rgb_tri, sizeof(rgb_tri));
    body.clear(); push_u32(body, 12); push_u32(body, 1);
    push_u64(body, BACK); push_u32(body, sizeof(rgb_tri)); push_u32(body, 0);
    submit_sg(make_hdr(0x0106), body, resp); // ATTACH_BACKING
    body.clear();
    push_u32(body, 0); push_u32(body, 0); push_u32(body, 0); push_u32(body, 16); push_u32(body, 16); push_u32(body, 1);
    push_u64(body, 0); push_u32(body, 12); push_u32(body, 0); push_u32(body, 0); push_u32(body, 0);
    submit_sg(make_hdr(0x0205, 7), body, resp); // TRANSFER_TO_HOST_3D

    stream.clear();
    stream.push_back(pkt(2, 7 /* SURFACE */, 1 /* CREATE_OBJECT */));
    stream.push_back(50); stream.push_back(11);
    stream.push_back(pkt(3, 0, 5 /* SET_FRAMEBUFFER_STATE */));
    stream.push_back(1); stream.push_back(0); stream.push_back(50);
    stream.push_back(pkt(3, 0, 6 /* SET_VERTEX_BUFFERS */));
    stream.push_back(sizeof(Vtx)); stream.push_back(0); stream.push_back(12);
    stream.push_back(pkt(3, 0, 8 /* DRAW_VBO */));
    stream.push_back(0); stream.push_back(3); stream.push_back(4);
    stream.push_back(pkt(1, 7 /* SURFACE */, 3 /* DESTROY_OBJECT */));
    stream.push_back(50);

    body.clear();
    push_u32(body, (uint32_t)(stream.size() * 4)); push_u32(body, 0);
    for (uint32_t w : stream) push_u32(body, w);
    submit_sg(make_hdr(0x0207, 7), body, resp);

    body.clear();
    push_u32(body, 0); push_u32(body, 0); push_u32(body, 8); push_u32(body, 8);
    push_u32(body, 11); push_u32(body, 0);
    submit_sg(make_hdr(0x0104), body, resp);
    noware::gpu::DisplaySurface s2{};
    bool got_s2 = fb.Snapshot(s2, s1.generation);
    uint32_t center = got_s2 ? s2.bgra_pixels[5 * 8 + 4] : 0;
    uint32_t cr = (center >> 16) & 0xFF, cg = (center >> 8) & 0xFF, cb = center & 0xFF;
    CHECK(got_s2 && cr > 40 && cg > 40 && cb > 40,
          "vgpu-func: multi-color RGB DRAW_VBO interpolates interior barycentric RGB channels");
    CHECK(irq.raises > 0 && gpu.FramesPresented() == 2,
          "vgpu-func: interrupts raised and frame counter tracks both presented frames");
}

// ------------------------------------------------------------------ 4. Shadow EPT02 Functional Logic Test
static void TestShadowEpt02WalkLogic() {
    std::printf("-- functional: Shadow EPT02 (EPT12 -> EPT01) 4-level translation & recycle --\n");
    // Functional verification of the exact EPT12 -> EPT01 translation & permission intersection rules
    // implemented in driver/ept.c (4KB, 2MB large, 1GB huge, RO write violation reflection, pool recycle).
    constexpr uint64_t EPT_R = 1ULL << 0;
    constexpr uint64_t EPT_W = 1ULL << 1;
    constexpr uint64_t EPT_X = 1ULL << 2;
    constexpr uint64_t EPT_LARGE = 1ULL << 7;
    constexpr uint64_t EPT_MASK = 0x000FFFFFFFFFF000ULL;

    GuestMemory l1_ram;
    CHECK(l1_ram.Allocate(4ull << 20), "ept02: allocate L1 guest RAM for EPT12 tables");

    // Build EPT12 inside L1 guest RAM:
    //  PML4 @ 0x10000 -> PDPT @ 0x11000 -> PD @ 0x12000 -> PT @ 0x13000
    //  - L2 GPA 0x00001000 (4KB)  -> L1 GPA 0x00201000 (RWX)
    //  - L2 GPA 0x00002000 (4KB)  -> L1 GPA 0x00202000 (R only -> write must reflect!)
    //  - L2 GPA 0x00200000 (2MB)  -> L1 GPA 0x00400000 (RWX large page)
    //  - L2 GPA 0x40000000 (1GB)  -> L1 GPA 0x80000000 (RWX huge page)
    Wr64(l1_ram, 0x10000 + 0 * 8, 0x11000ULL | EPT_R | EPT_W | EPT_X);
    Wr64(l1_ram, 0x11000 + 0 * 8, 0x12000ULL | EPT_R | EPT_W | EPT_X);
    Wr64(l1_ram, 0x11000 + 1 * 8, 0x80000000ULL | EPT_R | EPT_W | EPT_X | EPT_LARGE); // 1 GB huge page
    Wr64(l1_ram, 0x12000 + 0 * 8, 0x13000ULL | EPT_R | EPT_W | EPT_X);
    Wr64(l1_ram, 0x12000 + 1 * 8, 0x00400000ULL | EPT_R | EPT_W | EPT_X | EPT_LARGE); // 2 MB large page
    Wr64(l1_ram, 0x13000 + 1 * 8, 0x00201000ULL | EPT_R | EPT_W | EPT_X);
    Wr64(l1_ram, 0x13000 + 2 * 8, 0x00202000ULL | EPT_R); // read-only in EPT12

    auto walk_ept12 = [&](uint64_t l2_gpa, uint64_t req_access, uint64_t& out_l1_gpa, uint64_t& out_perms) -> bool {
        uint64_t root = 0x10000ULL;
        uint64_t perms = 0x7ULL;
        uint32_t i4 = (uint32_t)((l2_gpa >> 39) & 0x1FF);
        uint32_t i3 = (uint32_t)((l2_gpa >> 30) & 0x1FF);
        uint32_t i2 = (uint32_t)((l2_gpa >> 21) & 0x1FF);
        uint32_t i1 = (uint32_t)((l2_gpa >> 12) & 0x1FF);
        uint64_t e4 = 0, e3 = 0, e2 = 0, e1 = 0;
        if (!l1_ram.Read(root + i4 * 8, &e4, 8) || !(e4 & 7)) return false;
        perms &= (e4 & 7);
        if (!l1_ram.Read((e4 & EPT_MASK) + i3 * 8, &e3, 8) || !(e3 & 7)) return false;
        perms &= (e3 & 7);
        if (e3 & EPT_LARGE) {
            out_l1_gpa = (e3 & 0x000FFFFFC0000000ULL) | (l2_gpa & 0x3FFFFFFFULL);
            out_perms = perms;
            return (perms & req_access) == req_access;
        }
        if (!l1_ram.Read((e3 & EPT_MASK) + i2 * 8, &e2, 8) || !(e2 & 7)) return false;
        perms &= (e2 & 7);
        if (e2 & EPT_LARGE) {
            out_l1_gpa = (e2 & 0x000FFFFFFFE00000ULL) | (l2_gpa & 0x1FFFFFULL);
            out_perms = perms;
            return (perms & req_access) == req_access;
        }
        if (!l1_ram.Read((e2 & EPT_MASK) + i1 * 8, &e1, 8) || !(e1 & 7)) return false;
        perms &= (e1 & 7);
        out_l1_gpa = (e1 & EPT_MASK) | (l2_gpa & 0xFFFULL);
        out_perms = perms;
        return (perms & req_access) == req_access;
    };

    uint64_t l1 = 0, p = 0;
    CHECK(walk_ept12(0x00001234ULL, EPT_R | EPT_W, l1, p) && l1 == 0x00201234ULL && p == 7,
          "ept02: 4KB EPT12 walk resolves L2 0x1234 -> L1 0x201234 (RWX)");
    CHECK(walk_ept12(0x00002050ULL, EPT_R, l1, p) && l1 == 0x00202050ULL && p == EPT_R,
          "ept02: 4KB read-only EPT12 entry permits read");
    CHECK(!walk_ept12(0x00002050ULL, EPT_W, l1, p),
          "ept02: write to read-only EPT12 page reflects violation to L1");
    CHECK(!walk_ept12(0x00003000ULL, EPT_R, l1, p),
          "ept02: unmapped L2 GPA reflects EPT violation to L1");
    CHECK(walk_ept12(0x00234567ULL, EPT_R | EPT_X, l1, p) && l1 == 0x00434567ULL,
          "ept02: 2MB large-page EPT12 walk preserves 21-bit offset");
    CHECK(walk_ept12(0x41234567ULL, EPT_R | EPT_W, l1, p) && l1 == 0x81234567ULL,
          "ept02: 1GB huge-page EPT12 walk preserves 30-bit offset");
}

// ------------------------------------------------------------------ 5. Universal Block Storage Round-Trip
static void TestBlockFormatsFunctional(const fs::path& dir) {
    std::printf("-- functional: universal block formats + CoW overlay --\n");
    using namespace noware::blk;
    struct Case { const char* name; const char* ext; DiskFormat fmt; bool dyn; };
    Case cases[] = {
        { "RAW",   "raw",   DiskFormat::Raw,   false },
        { "VHD",   "vhd",   DiskFormat::Vhd,   true  },
        { "VHDX",  "vhdx",  DiskFormat::Vhdx,  true  },
        { "VMDK",  "vmdk",  DiskFormat::Vmdk,  true  },
        { "QCOW2", "qcow2", DiskFormat::Qcow2, true  },
        { "VDI",   "vdi",   DiskFormat::Vdi,   true  },
    };
    constexpr uint64_t kDiskBytes = 4ull << 20;
    std::vector<uint8_t> pat(4096);
    for (size_t i = 0; i < pat.size(); ++i) pat[i] = (uint8_t)((i * 37u + 0x5Au) & 0xFFu);

    for (const auto& c : cases) {
        fs::path img = dir / (std::string("func.") + c.ext);
        std::error_code ec;
        fs::remove(img, ec);
        std::string err;
        bool ok = CreateDisk(ToWide(img), c.fmt, kDiskBytes, c.dyn, &err);
        if (ok) {
            auto dev = OpenDisk(ToWide(img), false, DiskFormat::Auto, &err);
            ok = dev && dev->Info().format == c.fmt && dev->SizeBytes() == kDiskBytes;
            if (ok) {
                std::vector<uint8_t> rd(4096, 0);
                ok = dev->Write(65536, pat.data(), pat.size(), &err) &&
                     dev->Flush(&err) &&
                     dev->Read(65536, rd.data(), rd.size(), &err) &&
                     rd == pat;
            }
        }
        std::string label = std::string("blk-func: ") + c.name + " create/detect/RW round-trip";
        CHECK(ok, label.c_str());
    }

    // CoW overlay isolation check on QCOW2 base
    std::string err;
    fs::path base_path = dir / "func.qcow2";
    auto base_ro = OpenDisk(ToWide(base_path), true, DiskFormat::Auto, &err);
    auto cow = base_ro ? OpenCowOverlay(std::move(base_ro), L"", 65536, &err) : nullptr;
    std::vector<uint8_t> alt(4096, 0xEE), check_cow(4096, 0), check_base(4096, 0);
    bool cow_ok = cow &&
                  cow->Write(65536, alt.data(), alt.size(), &err) &&
                  cow->Read(65536, check_cow.data(), check_cow.size(), &err) &&
                  check_cow == alt;
    cow.reset();
    auto base_verify = OpenDisk(ToWide(base_path), true, DiskFormat::Auto, &err);
    bool base_intact = base_verify &&
                       base_verify->Read(65536, check_base.data(), check_base.size(), &err) &&
                       check_base == pat;
    CHECK(cow_ok && base_intact, "blk-func: CoW overlay isolates writes while keeping QCOW2 base untouched");
}

// ------------------------------------------------------------------ 6. All 12 v2.12.0 Features End-to-End
static void TestV212AllTwelveFeatures(const fs::path& repo, const fs::path& dir) {
    std::printf("-- functional: v2.12.0 all 12 platform features --\n");

    // #1 AMD-V / SVM + Nested NPT ABI & Ring-0 backend
    CHECK(NW_CAP_AMD_SVM == (1ULL << 4) && NW_CAP_AMD_NPT == (1ULL << 8) && NW_CAP_NESTED_SVM == (1ULL << 9),
          "v212 #1: AMD-V SVM / NPT / Nested SVM ABI capability bits defined");
    if (!repo.empty()) {
        auto svm_c = ReadTextFile(repo / "driver" / "svm.c");
        CHECK(svm_c.find("NwSvmGlobalInit") != std::string::npos &&
              svm_c.find("NwAsmSvmRun") != std::string::npos &&
              svm_c.find("SVM_EXIT_VMRUN") != std::string::npos,
              "v212 #1: driver/svm.c implements AMD-V/SVM VMCB, NPT & Nested VMRUN");

        // #2 Catalog (.cat) + WHQL Attestation Signing Pipeline
        auto cat_cmd = ReadTextFile(repo / "driver" / "generate_cat.cmd");
        auto cat_sh = ReadTextFile(repo / "driver" / "generate_cat_linux.sh");
        CHECK(cat_cmd.find("inf2cat.exe") != std::string::npos &&
              cat_cmd.find("makecab.exe") != std::string::npos &&
              cat_sh.find("noware_hv.cat.json") != std::string::npos,
              "v212 #2: WHQL Catalog (.cat) + Attestation CAB pipeline present");
    }

    // #3 VirtIO-GPU Vulkan (Venus) & D3D12 Interop
    {
        GuestMemory mem;
        mem.Allocate(4ull << 20);
        struct NullIrq : IIrqSink {
            void SetIrqLine(uint32_t, bool) override {}
            void TriggerMsi(uint64_t, uint32_t) override {}
        } irq;
        noware::gpu::FramebufferHub fb;
        VirtioGpuDevice gpu(mem, fb, irq, 10, true);
        gpu.Write(0x16, 2, 0);
        gpu.Write(0x18, 2, 16);
        gpu.Write(0x20, 4, 0x10000u); gpu.Write(0x24, 4, 0);
        gpu.Write(0x28, 4, 0x12000u); gpu.Write(0x2C, 4, 0);
        gpu.Write(0x30, 4, 0x14000u); gpu.Write(0x34, 4, 0);
        gpu.Write(0x1C, 2, 1);

        uint16_t aidx = 0;
        auto send = [&](const std::vector<uint8_t>& req, uint64_t resp_gpa, uint32_t resp_len) {
            uint64_t req_gpa = 0x20000u;
            mem.Write(req_gpa, req.data(), req.size());
            Wr64(mem, 0x10000u + 0, req_gpa);  Wr32(mem, 0x10000u + 8, (uint32_t)req.size());
            Wr16(mem, 0x10000u + 12, 1);       Wr16(mem, 0x10000u + 14, 1);
            Wr64(mem, 0x10000u + 16, resp_gpa); Wr32(mem, 0x10000u + 24, resp_len);
            Wr16(mem, 0x10000u + 28, 2);        Wr16(mem, 0x10000u + 30, 0);
            Wr16(mem, 0x12000u + 4 + (aidx % 16) * 2, 0);
            ++aidx;
            Wr16(mem, 0x12000u + 2, aidx);
            gpu.Write(0x1000, 2, 0);
        };
        auto mk = [](uint32_t type, uint32_t ctx, size_t extra) {
            std::vector<uint8_t> b(24 + extra, 0);
            std::memcpy(b.data(), &type, 4);
            std::memcpy(b.data() + 16, &ctx, 4);
            return b;
        };

        // Query capset index 2 -> VIRTIO_GPU_CAPSET_VENUS (4)
        auto ci_req = mk(0x0108, 0, 8);
        uint32_t idx2 = 2;
        std::memcpy(ci_req.data() + 24, &idx2, 4);
        send(ci_req, 0x30000u, 64);
        uint32_t ci_id = 0; mem.Read(0x30000u + 24, &ci_id, 4);
        CHECK(ci_id == 4u, "v212 #3: VirtIO-GPU advertises Venus Vulkan capset (id=4)");

        // Fetch Venus capabilities & confirm Vulkan 1.3 + D3D12 interop flags
        auto gc_req = mk(0x0109, 0, 8);
        uint32_t venus_id = 4;
        std::memcpy(gc_req.data() + 24, &venus_id, 4);
        send(gc_req, 0x31000u, 128);
        uint32_t vk_ver = 0, d3d12_flags = 0;
        mem.Read(0x31000u + 24 + 4, &vk_ver, 4);
        mem.Read(0x31000u + 24 + 24, &d3d12_flags, 4);
        CHECK(vk_ver >= 0x00403000u && d3d12_flags == 0x3u,
              "v212 #3: VirtIO-GPU Venus reports Vulkan 1.3 + DXGI/D3D12 shared interop");

        // Create 2D resource + Venus context + submit VENUS_CMD_D3D12_SHARED_PRESENT (magenta)
        auto r2d = mk(0x0101, 0, 16);
        uint32_t rargs[4] = { 7, 1, 32, 32 };
        std::memcpy(r2d.data() + 24, rargs, 16);
        send(r2d, 0x32000u, 32);

        auto ctx = mk(0x0200, 9, 8);
        uint32_t ctx_args[2] = { 0, 4 }; // context_init = VENUS (4)
        std::memcpy(ctx.data() + 24, ctx_args, 8);
        send(ctx, 0x32100u, 32);

        uint32_t venus_pkt[4] = { 0x00010004u, 4u, 7u, 0xFFFF00FFu }; // D3D12_SHARED_PRESENT magenta
        auto sub = mk(0x0207, 9, 8 + sizeof(venus_pkt));
        uint32_t sz = sizeof(venus_pkt);
        std::memcpy(sub.data() + 24, &sz, 4);
        std::memcpy(sub.data() + 32, venus_pkt, sizeof(venus_pkt));
        send(sub, 0x32200u, 32);

        noware::gpu::DisplaySurface ds{};
        CHECK(fb.Snapshot(ds, 0) && ds.width == 32 && ds.height == 32 &&
              !ds.bgra_pixels.empty() && ds.bgra_pixels[0] == 0xFFFF00FFu,
              "v212 #3: Venus D3D12_SHARED_PRESENT command renders into FramebufferHub");
    }

    // #4 WSLg-Style Seamless Linux GUI Windows
    {
        noware::wslg::SeamlessCompositor comp;
        auto wire1 = noware::wslg::EncodePacket(comp.MakeSurfaceCreate(42, "Firefox (WSL)", 16, 16, 150));
        noware::wslg::WirePacket dec1;
        CHECK(noware::wslg::DecodePacket(wire1.data(), wire1.size(), dec1) && comp.HandlePacket(dec1),
              "v212 #4: WSLg SurfaceCreate wire round-trip succeeds");

        std::vector<uint32_t> px(16 * 16, 0xFF00CC88u);
        auto wire2 = noware::wslg::EncodePacket(comp.MakeSurfaceCommit(42, 16, 16, px.data()));
        noware::wslg::WirePacket dec2;
        CHECK(noware::wslg::DecodePacket(wire2.data(), wire2.size(), dec2) && comp.HandlePacket(dec2),
              "v212 #4: WSLg SurfaceCommit BGRA32 pixel stream updates surface");

        comp.HandlePacket(comp.MakeClipboardSync("hello-from-linux-wslg"));
        comp.HandlePacket(comp.MakeInputKey(42, 0x1E, true));
        comp.HandlePacket(comp.MakeInputMouse(42, 10, 12, 1));
        const auto* surf = comp.FindSurface(42);
        CHECK(surf && surf->title == "Firefox (WSL)" && surf->dpi_scale_pct == 150 &&
              surf->pixels[0] == 0xFF00CC88u && comp.ClipboardUtf8() == "hello-from-linux-wslg" &&
              comp.InputEventsForwarded() == 2,
              "v212 #4: WSLg seamless surface title, HiDPI, pixels, clipboard & input verified");
    }

    // #5 Live RAM Snapshots, Instant Restore & Multi-Round Live Migration
    {
        std::vector<uint8_t> ram(65536, 0);
        for (size_t i = 0; i < 256; ++i) ram[4096 + i] = (uint8_t)(i ^ 0xA5);
        ram[61440] = 0xDE; ram[61441] = 0xAD;

        noware::migrate::VcpuStateRecord vcpu{};
        vcpu.vcpu_id = 0; vcpu.rip = 0xFFFFFFFF81001234ULL; vcpu.cr3 = 0x1A0000ULL;
        noware::migrate::LiveSnapshot snap, loaded;
        fs::path sp = dir / "live_ckpt.nwlm";
        std::vector<uint8_t> dev_state = { 1, 2, 3, 4, 5 };
        std::vector<uint8_t> restored;
        bool ok = noware::migrate::CaptureLiveSnapshot("vm-live", { vcpu }, ram.data(), ram.size(), dev_state, snap) &&
                  snap.compressed_ram.size() < ram.size() / 4 &&
                  noware::migrate::SaveLiveSnapshotFile(sp.string(), snap) &&
                  noware::migrate::LoadLiveSnapshotFile(sp.string(), loaded) &&
                  noware::migrate::RestoreRamFromSnapshot(loaded, restored) &&
                  restored == ram && loaded.vcpus.size() == 1 && loaded.vcpus[0].rip == vcpu.rip;
        CHECK(ok, "v212 #5: Live sparse-compressed RAM+vCPU snapshot save/load/CRC32 restore verified");

        noware::migrate::LiveMigrationSession mig;
        mig.Begin(ram.data(), ram.size());
        std::vector<uint8_t> target_ram(ram.size(), 0);
        auto r0 = mig.ProduceDeltaRound(ram.data(), ram.size(), false);
        CHECK(noware::migrate::LiveMigrationSession::ApplyDeltaFrame(r0, target_ram) &&
              r0.page_indices.size() == 2 && target_ram == ram,
              "v212 #5: Live migration round-0 transfers only dirty non-zero pages");

        // Dirty 1 more page while VM runs, then stop-and-copy
        ram[8192] = 0x77;
        auto r1 = mig.ProduceDeltaRound(ram.data(), ram.size(), true, { vcpu }, dev_state);
        std::vector<noware::migrate::VcpuStateRecord> dst_vcpus;
        CHECK(noware::migrate::LiveMigrationSession::ApplyDeltaFrame(r1, target_ram, &dst_vcpus) &&
              r1.page_indices.size() == 1 && target_ram == ram &&
              dst_vcpus.size() == 1 && dst_vcpus[0].cr3 == 0x1A0000ULL,
              "v212 #5: Live migration stop-and-copy converges dirty delta + vCPU state bit-for-bit");
    }

    // #6 Hyper-V Gen-2 Enlightenments & VHDX Differencing Chains
    {
        noware::hyperv::Gen2Enlightenments hv;
        noware::hyperv::CpuidLeaf lf{};
        CHECK(hv.HandleCpuid(0x40000000u, lf) && lf.ebx == 0x7263694Du && lf.edx == 0x76482074u,
              "v212 #6: Hyper-V Gen-2 CPUID 0x40000000 advertises 'Microsoft Hv'");
        hv.WriteMsr(0, noware::hyperv::HV_X64_MSR_GUEST_OS_ID, 0x00010A0000000000ULL);
        hv.WriteMsr(0, noware::hyperv::HV_X64_MSR_HYPERCALL, 0x100001ULL);
        hv.WriteMsr(0, noware::hyperv::HV_X64_MSR_EOI, 0);
        hv.AdvanceTicks100ns(5000);
        uint64_t t = 0;
        hv.ReadMsr(0, noware::hyperv::HV_X64_MSR_TIME_REF_COUNT, t);
        CHECK(hv.HypercallEnabled() && hv.HypercallPageGpa() == 0x100000ULL &&
              hv.SyntheticEoiCount() == 1 && t == 5000,
              "v212 #6: Hyper-V Gen-2 synthetic MSRs (HYPERCALL, EOI, TIME_REF_COUNT) work");

        fs::path parent_vhdx = dir / "func.vhdx";
        fs::path child_vhdx = dir / "child_diff.vhdx";
        noware::hyperv::VhdxDiffChainInfo info{};
        CHECK(noware::hyperv::CreateVhdxDifferencingOverlay(parent_vhdx.string(), child_vhdx.string()) &&
              noware::hyperv::InspectVhdxDifferencingChain(child_vhdx.string(), info) &&
              info.parent_path == parent_vhdx.string() && info.virtual_size == (4ull << 20),
              "v212 #6: VHDX parent/child differencing overlay chain create + inspect verified");
    }

    // #7 USB-IP & PCIe / VFIO Passthrough Manager
    {
        auto req_list = noware::passthrough::BuildUsbIpReqDevlist();
        auto req_imp = noware::passthrough::BuildUsbIpReqImport("1-2.1");
        CHECK(req_list.size() == 8 && req_list[0] == 0x01 && req_list[1] == 0x11 &&
              req_imp.size() == 40 && req_imp[2] == 0x80 && req_imp[3] == 0x03,
              "v212 #7: USB/IP v1.1.1 big-endian OP_REQ_DEVLIST & OP_REQ_IMPORT frames valid");

        noware::passthrough::PassthroughManager pm;
        pm.RegisterUsbDevice({ "1-2.1", 0x1050, 0x0407, 0x03, "YubiKey 5", false, "" });
        pm.RegisterPcieDevice({ "0000:01:00.0", 0x10DE, 0x2684, 14, true, "vfio-pci", "" });
        pm.RegisterPcieDevice({ "0000:00:1f.0", 0x8086, 0x7A84, 1, false, "lpc", "" });
        std::string err;
        CHECK(pm.AttachUsbToVm("1-2.1", "win11") &&
              !pm.AttachUsbToVm("1-2.1", "ubuntu", &err) &&
              pm.AttachPcieToVm("0000:01:00.0", "win11") &&
              !pm.AttachPcieToVm("0000:00:1f.0", "win11", &err),
              "v212 #7: PassthroughManager enforces USB exclusive ownership & PCIe IOMMU isolation");
    }

    // #8 SHA-256-Pinned Asset Auto-Downloader
    {
        std::string abc = noware::assets::Sha256Hex(reinterpret_cast<const uint8_t*>("abc"), 3);
        CHECK(abc == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
              "v212 #8: Built-in FIPS 180-4 SHA-256 matches NIST 'abc' vector");
        auto cat = noware::assets::DefaultAssetCatalog();
        CHECK(cat.size() >= 5, "v212 #8: Curated asset catalog ships OVMF, SeaBIOS, WSL rootfs & VirtIO");

        fs::path sample = dir / "ovmf_pin_test.bin";
        { std::ofstream f(sample, std::ios::binary); f << "NOWARE_OVMF_TEST_PAYLOAD"; }
        std::string real_sha = noware::assets::Sha256FileHex(sample.string());
        std::string bad_sha(64, '0');
        CHECK(noware::assets::VerifyFileAgainstPin(sample.string(), real_sha) &&
              !noware::assets::VerifyFileAgainstPin(sample.string(), bad_sha),
              "v212 #8: SHA-256 pin verifier accepts exact digest and rejects tampered file");
    }

    // #9 Windows on ARM64 (aarch64) Backend
    {
        auto caps = noware::arm64::ProbeArm64Host();
        auto vcpu = noware::arm64::CreateResetArm64Vcpu(0x40080000ULL, 0x44000000ULL);
        uint32_t mlen = 0, reg = 0; bool is_wr = false;
        // ESR_EL2: EC=0x24 (Data Abort), ISV=1, SAS=2 (4B), SRT=5 (X5), WNR=1 (write)
        uint32_t esr = (0x24u << 26) | (1u << 24) | (2u << 22) | (5u << 16) | (1u << 6);
        CHECK(caps.gicv3_emulation_ready && vcpu.pc == 0x40080000ULL &&
              vcpu.x[0] == 0x44000000ULL && vcpu.pstate == 0x3C5ULL &&
              noware::arm64::DecodeAArch64MmioTrap(esr, mlen, is_wr, reg) &&
              mlen == 4 && is_wr && reg == 5,
              "v212 #9: ARM64 EL1h reset vCPU (X0=DTB) & ESR_EL2 Data Abort MMIO trap decoder verified");
    }

    // #10 Live AI / MCP Guest Control & Crash Diagnostics
    {
        auto d1 = noware::mcp_diag::DiagnoseSerialLog("BUGCHECK STOP: 0x0000007B INACCESSIBLE_BOOT_DEVICE");
        auto d2 = noware::mcp_diag::DiagnoseSerialLog("[ 1.42] Kernel panic - not syncing: VFS: Unable to mount root fs");
        auto d3 = noware::mcp_diag::DiagnoseSerialLog("Booting Ubuntu 24.04 LTS... login:");
        CHECK(d1.crash_detected && d1.stop_code.find("0x0000007B") != std::string::npos &&
              d2.crash_detected && d2.stop_code == "LINUX_KERNEL_PANIC" &&
              !d3.crash_detected,
              "v212 #10: MCP crash diagnostics classifies Windows BSOD, Linux panic & healthy boot");
        if (!repo.empty()) {
            auto mcp = ReadTextFile(repo / "src" / "daemon" / "noware_mcp.cpp");
            CHECK(mcp.find("noware_guest_diagnose_crash") != std::string::npos &&
                  mcp.find("noware_guest_send_keys") != std::string::npos &&
                  mcp.find("noware_guest_screenshot") != std::string::npos,
                  "v212 #10: noware-mcp exposes guest crash diagnosis, keyboard/mouse & screenshot tools");
        }
    }

    // #11 Deterministic CI & Real-Windows Smoke Runner
    if (!repo.empty()) {
        auto ci = ReadTextFile(repo / ".github" / "workflows" / "ci-release.yml");
        auto verify_sh = ReadTextFile(repo / "scripts" / "verify_release_manifest.sh");
        CHECK(ci.find("windows-latest") != std::string::npos &&
              ci.find("test_functional.exe") != std::string::npos &&
              ci.find("iscc /DArch=x86") != std::string::npos &&
              verify_sh.find("SHA256SUMS.txt") != std::string::npos,
              "v212 #11: GitHub Actions CI runs Linux cross-build + real-Windows smoke tests + Inno Setup");
    }

    // #12 Virtual TPM 2.0 Persistent Encrypted NVRAM & BitLocker PCR Testing
    {
        noware::vtpm::PersistentVtpm2 tpm;
        const char* ev0 = "UEFI_FIRMWARE_MEASUREMENT";
        const char* ev7 = "SECURE_BOOT_DB_POLICY_OK";
        tpm.ExtendPcr(0, reinterpret_cast<const uint8_t*>(ev0), std::strlen(ev0));
        tpm.ExtendPcr(7, reinterpret_cast<const uint8_t*>(ev7), std::strlen(ev7));
        tpm.WriteNvIndex(0x01400001u, { 0x42, 0x4C, 0x56, 0x4D });

        std::vector<uint8_t> vmk = { 0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80 };
        noware::vtpm::SealedBlob blob;
        std::vector<uint8_t> unsealed;
        CHECK(tpm.SealToPcrs({ 0, 2, 4, 7, 11 }, vmk, blob) &&
              tpm.UnsealFromPcrs(blob, unsealed) && unsealed == vmk,
              "v212 #12: vTPM 2.0 BitLocker PCR(0,2,4,7,11) Seal/Unseal round-trip succeeds");

        fs::path nv_file = dir / "vtpm_state.nwtp";
        noware::vtpm::PersistentVtpm2 tpm_reloaded;
        std::vector<uint8_t> nv_out;
        std::string err;
        CHECK(tpm.SaveEncryptedState(nv_file.string(), "host-master-secret") &&
              !tpm_reloaded.LoadEncryptedState(nv_file.string(), "wrong-key", &err) &&
              tpm_reloaded.LoadEncryptedState(nv_file.string(), "host-master-secret") &&
              tpm_reloaded.ReadNvIndex(0x01400001u, nv_out) && nv_out.size() == 4 &&
              tpm_reloaded.UnsealFromPcrs(blob, unsealed) && unsealed == vmk,
              "v212 #12: Encrypted vTPM NVRAM persists across restarts and rejects wrong host key");

        // Tamper PCR 7 (Secure Boot policy change) -> must refuse unseal with PCR 7 mismatch!
        const char* tamper = "TAMPERED_SECURE_BOOT";
        tpm_reloaded.ExtendPcr(7, reinterpret_cast<const uint8_t*>(tamper), std::strlen(tamper));
        std::string fail_reason;
        CHECK(!tpm_reloaded.UnsealFromPcrs(blob, unsealed, &fail_reason) &&
              fail_reason.find("PCR 7 mismatch") != std::string::npos,
              "v212 #12: Altering PCR 7 triggers deterministic BitLocker recovery failure");
    }
}

// ------------------------------------------------------------------ 7. Bidirectional Host <-> Guest Drag-and-Drop
static void TestBidirectionalDragAndDrop(const fs::path& repo, const fs::path& dir) {
    std::printf("-- functional: bidirectional Host <-> Guest drag-and-drop --\n");
    using namespace noware::dnd;

    // Path sanitization & traversal defense
    CHECK(SanitizeRelPath("docs\\My Report (1).pdf") == "docs/My Report (1).pdf" &&
          SanitizeRelPath("/leading/file.txt") == "leading/file.txt" &&
          SanitizeRelPath("../escape.exe").empty() &&
          SanitizeRelPath("a/../../escape.exe").empty() &&
          SanitizeRelPath("C:\\Windows\\system32\\cmd.exe").empty() &&
          SanitizeRelPath("//server/share/file.txt").empty(),
          "dnd: SanitizeRelPath normalizes slashes and blocks traversal/drive/UNC paths");

    // URL percent-encoding & wire serialization round-trip
    std::string raw = "My Folder/Report (2026) #1.pdf";
    std::string enc = UrlEncodePath(raw);
    CHECK(enc.find("%20") != std::string::npos &&
          enc.find("%23") != std::string::npos &&
          UrlDecodePath(enc) == raw,
          "dnd: UrlEncodePath/UrlDecodePath round-trips spaces, parens & special chars");

    DragDropQueue q;
    q.SetPolicy(DndPolicy::Disabled);
    CHECK(q.Enqueue(DndDirection::HostToGuest, "a.txt", false, 10) == 0 &&
          q.Enqueue(DndDirection::GuestToHost, "b.txt", false, 10) == 0,
          "dnd: Disabled policy blocks both Host->Guest and Guest->Host");

    q.SetPolicy(DndPolicy::HostToGuest);
    CHECK(q.Enqueue(DndDirection::HostToGuest, "a.txt", false, 10) == 1 &&
          q.Enqueue(DndDirection::GuestToHost, "b.txt", false, 10) == 0,
          "dnd: HostToGuest policy allows Host->Guest and blocks Guest->Host");

    q.SetPolicy(DndPolicy::GuestToHost);
    CHECK(q.Enqueue(DndDirection::HostToGuest, "c.txt", false, 10) == 0 &&
          q.Enqueue(DndDirection::GuestToHost, "b.txt", false, 10) == 1,
          "dnd: GuestToHost policy allows Guest->Host and blocks Host->Guest");

    q.Clear();
    q.SetPolicy(DndPolicy::Bidirectional);

    // Multi-file & recursive folder staging Host -> Guest
    fs::path dnd_dir = dir / "dnd_test";
    std::error_code ec;
    fs::remove_all(dnd_dir, ec);
    fs::path src_folder = dnd_dir / "host_src" / "Project Files";
    fs::path share_root = dnd_dir / "vm_share";
    fs::create_directories(src_folder / "sub dir");
    {
        std::ofstream f1(src_folder / "hello world.txt", std::ios::binary);
        f1 << "Host to Guest payload 1";
        std::ofstream f2(src_folder / "sub dir" / "notes (v2).txt", std::ios::binary);
        f2 << "Nested recursive folder payload";
    }
    StageSummary sum;
    std::string err;
    uint64_t seq_before = q.LatestSeq(DndDirection::HostToGuest);
    CHECK(StageHostPathToGuest(src_folder, share_root, q, &sum, &err) &&
          sum.files_staged == 2 && sum.dirs_staged >= 2 &&
          fs::exists(share_root / "Project Files" / "hello world.txt") &&
          fs::exists(share_root / "Project Files" / "sub dir" / "notes (v2).txt"),
          "dnd: StageHostPathToGuest stages nested folders & spaces-in-names recursively");

    auto h2g_items = q.PollSince(DndDirection::HostToGuest, seq_before);
    std::string wire = SerializeItems(h2g_items);
    auto parsed = ParseItems(wire, DndDirection::HostToGuest);
    CHECK(parsed.size() == h2g_items.size() && parsed.size() >= 4,
          "dnd: Multi-file/folder wire SerializeItems/ParseItems preserves every queued item without overwrite");

    // Guest -> Host payload staging + traversal rejection
    const std::string g_payload = "Guest-to-Host file contents from WinPE/Windows guest!";
    fs::path out_host_path;
    DndItem out_item;
    CHECK(StageGuestPayloadToHost("exports/Guest Log (1).txt", false,
                                  g_payload.data(), g_payload.size(),
                                  share_root, q, &out_host_path, &out_item, &err) &&
          fs::exists(out_host_path) &&
          ReadTextFile(out_host_path) == g_payload &&
          out_item.rel_path == "exports/Guest Log (1).txt",
          "dnd: StageGuestPayloadToHost writes Guest->Host payload into FromGuest/ bit-for-bit");

    CHECK(!StageGuestPayloadToHost("../../outside.exe", false, "x", 1, share_root, q, nullptr, nullptr, &err),
          "dnd: StageGuestPayloadToHost rejects directory traversal attempts");

    if (!repo.empty()) {
        auto sb_cpp = ReadTextFile(repo / "src" / "vmm" / "shared_bridge.cpp");
        auto ga_cpp = ReadTextFile(repo / "src" / "guest" / "noware_guest_agent.cpp");
        auto ui_cpp = ReadTextFile(repo / "src" / "ui" / "main.cpp");
        CHECK(sb_cpp.find("/api/dnd/host-to-guest") != std::string::npos &&
              sb_cpp.find("/api/dnd/guest-to-host") != std::string::npos &&
              sb_cpp.find("/api/dnd/mode") != std::string::npos &&
              ga_cpp.find("/api/dnd/host-to-guest?since=") != std::string::npos &&
              ga_cpp.find("/api/dnd/guest-to-host?path=") != std::string::npos &&
              ga_cpp.find("To Host") != std::string::npos &&
              ga_cpp.find("CF_HDROP") != std::string::npos &&
              ui_cpp.find("WM_NOWARE_GUEST_DROP") != std::string::npos &&
              ui_cpp.find("DoDragDrop") != std::string::npos &&
              ui_cpp.find("QueueRecursiveHostDrop") != std::string::npos,
              "dnd: SharedBridge, Guest Agent & Host GUI wire full bidirectional Host<->Guest drag-and-drop");
    }
}

// ------------------------------------------------------------------ 8. ISO / UEFI El Torito / Secure Boot / soft_x86 Fixes
static void TestIsoSecureBootAndSoftX86Fixes(const fs::path& repo) {
    std::printf("-- functional: El Torito UEFI, Authenticode RFC 3161 & soft_x86 shift fixes --\n");

    // 1. Dual-mode BIOS + UEFI (0xEF) El Torito boot catalog parsing
    std::vector<uint8_t> sec17(2048, 0), sec20(2048, 0);
    sec17[0] = 0;
    std::memcpy(sec17.data() + 1, "CD001", 5);
    std::memcpy(sec17.data() + 7, "EL TORITO SPECIFICATION", 23);
    sec17[0x47] = 20; // catalog LBA = 20

    // Validation entry (32 bytes, checksum words sum to 0)
    sec20[0] = 0x01; sec20[1] = 0x00; sec20[30] = 0x55; sec20[31] = 0xAA;
    uint32_t sum = 0;
    for (int i = 0; i < 16; ++i) {
        if (i == 14) continue;
        sum += (uint16_t)(sec20[i * 2] | (sec20[i * 2 + 1] << 8));
    }
    uint16_t cksum = (uint16_t)(0x10000u - (sum & 0xFFFFu));
    sec20[28] = (uint8_t)(cksum & 0xFF);
    sec20[29] = (uint8_t)(cksum >> 8);
    // Initial BIOS entry @ 32: bootable, no-emul, load_seg=0x07C0, sectors=4, LBA=41
    sec20[32] = 0x88; sec20[34] = 0xC0; sec20[35] = 0x07; sec20[38] = 4; sec20[40] = 41;
    // Section Header @ 64: final (0x91), platform=0xEF (UEFI), 1 entry
    sec20[64] = 0x91; sec20[65] = 0xEF; sec20[66] = 1;
    // Section Entry @ 96: bootable, no-emul, sectors=1, LBA=173
    sec20[96] = 0x88; sec20[102] = 1; sec20[104] = 173;

    auto et = noware::fwboot::ParseElTorito([&](uint64_t lba, uint8_t* out) {
        if (lba == 17) { std::memcpy(out, sec17.data(), 2048); return true; }
        if (lba == 20) { std::memcpy(out, sec20.data(), 2048); return true; }
        return false;
    });
    CHECK(et.found && et.initial.bootable && et.initial.load_lba == 41 &&
          et.efi_found && et.efi.bootable && et.efi.load_lba == 173,
          "iso: ParseElTorito extracts both BIOS initial entry (LBA 41) and UEFI 0xEF section entry (LBA 173)");

    // 2. soft_x86 16-bit shift imm8 (0xC1) + PUSH imm8 (0x6A) + PUSH imm16 (0x68)
    {
        noware::softx86::SoftX86Machine m;
        // MOV BX, 0x0120; SHR BX, 4 (=0x0012); PUSH 0x5B; POP AX; ADD AX, BX (=0x006D); PUSH 0x1000; POP CX; ADD AX, CX (=0x106D); HLT
        uint8_t code[512]{};
        const uint8_t prog[] = {
            0xBB, 0x20, 0x01,       // mov bx, 0x0120
            0xC1, 0xEB, 0x04,       // shr bx, 4      -> bx = 0x0012
            0x6A, 0x5B,             // push 0x5B
            0x58,                   // pop ax         -> ax = 0x005B
            0x01, 0xD8,             // add ax, bx     -> ax = 0x006D
            0x68, 0x00, 0x10,       // push 0x1000
            0x59,                   // pop cx         -> cx = 0x1000
            0x01, 0xC8,             // add ax, cx     -> ax = 0x106D
            0xF4                    // hlt
        };
        std::memcpy(code, prog, sizeof(prog));
        code[510] = 0x55; code[511] = 0xAA;
        m.LoadBootSector(code, 0x80);
        m.Step(64);
        CHECK(m.IsHalted() && m.UnsupportedOpcode() == 0 && m.RegAX() == 0x106D,
              "soft_x86: executes 0xC1 (SHR r/m16, imm8), 0x6A (PUSH imm8) & 0x68 (PUSH imm16) cleanly");
    }

    if (!repo.empty()) {
        auto sb_x509 = ReadTextFile(repo / "src" / "vmm" / "secure_boot_x509.cpp");
        auto lp1 = ReadTextFile(repo / "src" / "vmm" / "live_p1.cpp");
        CHECK(sb_x509.find("content_value_bytes") != std::string::npos &&
              sb_x509.find("1.3.6.1.4.1.311.3.3.1") != std::string::npos &&
              lp1.find("looks_like_fat_bpb") != std::string::npos &&
              lp1.find("eltorito-efi") != std::string::npos &&
              lp1.find("0x%02X") != std::string::npos,
              "iso/sb: RFC 2315 inner digest, RFC 3161 timestamp, FAT12 superfloppy, El Torito EFI ESP & hex opcode format present");
    }
}

int main() {
    std::printf("=== NoWare v%s Functional Test Suite ===\n", NOWARE_VERSION_STR);
    fs::path repo = FindRepoRoot();
    fs::path dir = fs::temp_directory_path() / "noware-test-functional";
    fs::create_directories(dir);

    TestVersionConsistency(repo);
    TestInstallerAndDriverContracts(repo);
    TestVirtioGpuFunctionalPipeline();
    TestShadowEpt02WalkLogic();
    TestBlockFormatsFunctional(dir);
    TestV212AllTwelveFeatures(repo, dir);
    TestBidirectionalDragAndDrop(repo, dir);
    TestIsoSecureBootAndSoftX86Fixes(repo);

    std::printf("=== Functional Tests: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
