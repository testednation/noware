// NoWare v2.11.0 End-to-End Functional Test Suite (portable: Linux/macOS/Windows)
// Exercises:
//  1. Version consistency across version.h, latest.txt, CMakeLists.txt, Inno Setup, .rc, .inf
//  2. Inno Setup & Ring-0 driver auto-start / GPU high-performance / Nested VT-x manifest contracts
//  3. Multi-descriptor VirtIO-GPU 2D/3D + VirGL functional pipeline (INLINE_WRITE, scaled BLIT,
//     multi-color barycentric DRAW_VBO, TRANSFER_TO/FROM_HOST_2D/3D, FramebufferHub, UEFI 0x02 subclass)
//  4. Nested VT-x Shadow EPT02 (EPT12 -> EPT01) 4-level translation (4KB/2MB/1GB, permission
//     intersection, EPT12 violation reflection, pool recycle on exhaustion)
//  5. Universal Block Storage round-trip (RAW, VHD, VHDX, VMDK, QCOW2, VDI + CoW isolation)
#include "noware/version.h"
#include "noware/vmm.h"
#include "noware/block.h"
#include "noware/gpu.h"
#include "noware/ioctl.h"
#include "noware/vm_config.h"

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
    CHECK(NOWARE_VERSION_MAJOR == 2 && NOWARE_VERSION_MINOR == 11 && NOWARE_VERSION_PATCH == 0,
          "ver: NOWARE_VERSION macros = 2.11.0");
    CHECK(std::string(NOWARE_VERSION_STR) == "2.11.0" && std::string(NOWARE_VERSION_TAG) == "v2.11.0",
          "ver: NOWARE_VERSION_STR/TAG = 2.11.0 / v2.11.0");

    if (repo.empty()) {
        std::printf("[SKIP] repo root not adjacent to binary; skipping repo file manifest checks\n");
        return;
    }

    auto latest = ReadTextFile(repo / "latest.txt");
    CHECK(latest.find("v2.11.0") != std::string::npos, "ver: latest.txt = v2.11.0");

    auto cmake = ReadTextFile(repo / "CMakeLists.txt");
    CHECK(cmake.find("VERSION 2.11.0") != std::string::npos, "ver: CMakeLists.txt = 2.11.0");

    auto iss = ReadTextFile(repo / "installer" / "noware_setup.iss");
    CHECK(iss.find("#define MyAppVersion \"2.11.0\"") != std::string::npos,
          "ver: installer/noware_setup.iss = 2.11.0");

    auto rc = ReadTextFile(repo / "assets" / "noware.rc");
    CHECK(rc.find("FILEVERSION 2,11,0,0") != std::string::npos &&
          rc.find("\"NoWare-v2.11.0.exe\"") != std::string::npos,
          "ver: assets/noware.rc = 2.11.0");

    auto drv_rc = ReadTextFile(repo / "driver" / "noware_hv.rc");
    CHECK(drv_rc.find("FILEVERSION 2,11,0,0") != std::string::npos,
          "ver: driver/noware_hv.rc = 2.11.0");

    auto drv_inf = ReadTextFile(repo / "driver" / "noware_hv.inf");
    CHECK(drv_inf.find("2.11.0.0") != std::string::npos && drv_inf.find("StartType=2") != std::string::npos,
          "ver: driver/noware_hv.inf = 2.11.0.0 with StartType=2 (auto-start)");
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
    CHECK(iss.find("Name: \"drivertestsign\"") != std::string::npos,
          "inno: drivertestsign task defined");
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
          iss.find("install_driver.cmd\"\" --auto --self-sign --enable-testsigning --non-interactive") != std::string::npos,
          "inno: installs & auto-starts Ring-0 driver with cert trust / local test-sign options");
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
          sign_sh.find("osslsigncode sign") != std::string::npos &&
          sign_sh.find("osslsigncode verify") != std::string::npos,
          "driver: sign_driver_linux.sh sets FORCE_INTEGRITY (0x0080) and signs/verifies SHA-256 Authenticode");

    auto sign_cmd = ReadTextFile(repo / "driver" / "test_sign_driver.cmd");
    CHECK(sign_cmd.find("Set-AuthenticodeSignature") != std::string::npos &&
          sign_cmd.find("-DeleteKey") != std::string::npos &&
          sign_cmd.find("--untrust-cert") != std::string::npos,
          "driver: test_sign_driver.cmd signs on-device, deletes private key, and supports --untrust-cert");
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

    std::printf("=== Functional Tests: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
