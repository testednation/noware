// NoWare Live Hardware Boot Test tests (v2.4.0; P1+Bare Metal v2.5.0) — portable, no windows.h.
// Classifier verdicts + error codes, profile mapping/gaps, report JSON/txt,
// PhysicalDrive path parsing, CoW isolation (base hash unchanged), exit codes.
#include "noware/live_hardware.h"
#include "noware/live_p1.h"
#include "noware/block.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace noware::livehw;
namespace fs = std::filesystem;

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, name) do { \
    if (cond) { g_pass++; std::printf("[PASS] %s\n", name); } \
    else { g_fail++; std::printf("[FAIL] %s\n", name); } } while (0)

static uint64_t HashFile(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    uint64_t h = 1469598103934665603ULL;
    char buf[8192];
    while (f) {
        f.read(buf, sizeof buf);
        for (std::streamsize i = 0; i < f.gcount(); ++i) {
            h ^= (uint8_t)buf[i]; h *= 1099511628211ULL;
        }
    }
    return h;
}
static std::wstring W(const fs::path& p) {
    std::string s = p.string();
    return std::wstring(s.begin(), s.end());
}
static FrameStats SolidFrame(uint32_t bgra, uint32_t w = 64, uint32_t h = 48) {
    std::vector<uint32_t> px((size_t)w * h, bgra);
    return AnalyzeFramebuffer(px.data(), w, h);
}
static Verdict ClassifyText(const std::string& text, bool timed_out = false) {
    BootClassifier c(20.0);
    Observation o; o.t_seconds = 1.0; o.serial_chunk = text;
    c.Observe(o);
    return c.Finalize(timed_out, 30.0);
}

int main() {
    std::printf("=== NoWare Live Hardware Boot Test tests ===\n");

    // ---- error signatures + verdicts from text ----
    CHECK(ClassifyText("STOP: 0xc0430001 CiPolicy failure") == Verdict::Bsod,
          "0xc0430001 -> bsod");
    {
        auto sigs = ScanTextForErrors("*** STOP: 0xc0430001");
        CHECK(!sigs.empty() && sigs[0].code == "0xc0430001", "0xc0430001 signature code");
    }
    CHECK(ClassifyText("ACPI_BIOS_ERROR") == Verdict::Bsod, "ACPI_BIOS_ERROR 0xA5 -> bsod");
    CHECK(ClassifyText("INACCESSIBLE_BOOT_DEVICE") == Verdict::Bsod, "0x7B -> bsod");
    CHECK(ClassifyText("Your PC ran into a problem and needs to restart") == Verdict::Bsod,
          "bugcheck screen text -> bsod");
    CHECK(ClassifyText("BOOTMGR is missing Press Ctrl+Alt+Del") == Verdict::BootloaderMissing,
          "BOOTMGR missing -> bootloader-missing");
    CHECK(ClassifyText("The Boot Configuration Data file doesn't contain valid information 0xc0000098")
              == Verdict::BootloaderMissing, "BCD error -> bootloader-missing");
    CHECK(ClassifyText("No bootable device -- insert boot disk") == Verdict::NoBootableDevice,
          "no bootable device verdict");
    CHECK(ClassifyText("Kernel panic - not syncing: VFS: Unable to mount root fs")
              == Verdict::KernelPanic, "kernel panic verdict");
    CHECK(ClassifyText("BitLocker recovery Enter the recovery key for this drive")
              == Verdict::BitLockerRecovery, "bitlocker recovery verdict");
    CHECK(ClassifyText("Automatic Repair couldn't repair your PC") == Verdict::WindowsRecovery,
          "winre automatic repair verdict");
    CHECK(ClassifyText("EDK II UEFI firmware\nWindows Boot Manager\nntoskrnl loaded\nlogonui")
              == Verdict::PassProgressed, "full boot text -> pass-progressed");

    // ---- stages ----
    CHECK(StageFromText("TianoCore EDK II") == BootStage::Firmware, "stage firmware");
    CHECK(StageFromText("GNU GRUB loading") == BootStage::Bootloader, "stage bootloader");
    CHECK(StageFromText("Linux version 6.8 kernel command line") == BootStage::Kernel,
          "stage kernel");
    {
        BootClassifier c;
        Observation o; o.t_seconds = 2; o.serial_chunk = "BitLocker recovery";
        c.Observe(o);
        CHECK(c.FurthestStage() == BootStage::Bootloader,
              "bitlocker proves bootloader stage");
        CHECK(c.DefinitiveErrorSeen(), "bitlocker is definitive (watchdog stops)");
    }

    // ---- framebuffer analysis ----
    {
        FrameStats blue = SolidFrame(0xFF0078D7); // Win10 BSOD-ish blue (BGRA)
        CHECK(blue.blue_screen, "blue-dominant frame = blue screen");
        FrameStats black = SolidFrame(0xFF000000);
        CHECK(black.mostly_black && !black.blue_screen, "black frame = mostly black");
        FrameStats white = SolidFrame(0xFFFFFFFF);
        CHECK(!white.blue_screen && !white.mostly_black, "white frame = graphical");
        CHECK(blue.hash != black.hash, "frame hash distinguishes content");
    }
    {
        // Blue frame after kernel stage -> BSOD; blue alone -> recovery.
        BootClassifier c;
        Observation o1; o1.t_seconds = 1; o1.serial_chunk = "ntoskrnl";
        c.Observe(o1);
        Observation o2; o2.t_seconds = 5; o2.has_frame = true;
        o2.frame = SolidFrame(0xFF0078D7);
        c.Observe(o2);
        CHECK(c.Finalize(false, 10) == Verdict::Bsod, "blue frame + kernel = bsod");
        BootClassifier c2;
        Observation o3; o3.t_seconds = 5; o3.has_frame = true;
        o3.frame = SolidFrame(0xFF0078D7);
        c2.Observe(o3);
        CHECK(c2.Finalize(false, 10) == Verdict::WindowsRecovery,
              "blue frame alone = windows-recovery");
    }
    {
        // Hung black: black frames, no activity past stall window.
        BootClassifier c(20.0);
        for (int t = 0; t <= 30; t += 5) {
            Observation o; o.t_seconds = t; o.has_frame = true;
            o.frame = SolidFrame(0xFF000000);
            c.Observe(o);
        }
        CHECK(c.Stalled(30.0), "black + silent = stalled");
        CHECK(c.Finalize(true, 30.0) == Verdict::HungBlack, "hung-black verdict");
    }
    {
        // Still loading: changing graphical frames at deadline.
        BootClassifier c(20.0);
        Observation o1; o1.t_seconds = 1; o1.serial_chunk = "Windows Boot Manager";
        c.Observe(o1);
        for (int t = 2; t <= 30; t += 4) {
            Observation o; o.t_seconds = t; o.has_frame = true;
            o.frame = SolidFrame(0xFF202020u + (uint32_t)t * 0x00010101u);
            c.Observe(o);
        }
        Verdict v = c.Finalize(true, 30.0);
        CHECK(v == Verdict::TimeoutStillLoading || v == Verdict::PassProgressed,
              "changing frames at deadline != hung");
        CHECK(v != Verdict::HungBlack, "changing frames not hung-black");
    }

    // ---- profiles ----
    for (auto p : AllProfiles()) {
        HardwareProfile parsed;
        CHECK(ParseProfile(ProfileCliName(p), &parsed) && parsed == p,
              (std::string("profile roundtrip ") + ProfileCliName(p)).c_str());
    }
    {
        HardwareProfile p;
        CHECK(!ParseProfile("quantum", &p), "unknown profile rejected");
    }
    {
        noware::VmConfig cfg{};
        cfg.memory_mb = 512; cfg.vcpus = 1;
        noware::DiskAttachment da{}; da.path = L"\\\\.\\PhysicalDrive1";
        da.bus = "virtio-blk"; da.read_only = false; da.use_cow_overlay = false;
        cfg.disks.push_back(da);
        AppliedProfile a = ApplyProfile(cfg, HardwareProfile::StrictBareMetal);
        CHECK(cfg.firmware == noware::FirmwareMode::Uefi, "strict: UEFI");
        CHECK(cfg.enable_tpm2 && cfg.enable_secure_boot, "strict: TPM2 + Secure Boot requested");
        CHECK(!cfg.enable_balloon && !cfg.enable_vsock && !cfg.enable_virtio_fs &&
              !cfg.enable_vbox_guest && !cfg.enable_vmware_backdoor,
              "strict: no virtio/backdoors/shared folders");
        CHECK(!cfg.enable_net, "strict: no virtio-net (e1000 gap, net off)");
        CHECK(cfg.disks[0].bus == "ide", "strict: storage on IDE, not virtio");
        CHECK(cfg.disks[0].read_only && cfg.disks[0].use_cow_overlay,
              "strict: disk forced read-only + CoW");
        CHECK(cfg.memory_mb >= 2048 && cfg.vcpus >= 2, "strict: RAM/vCPU floors raised");
        bool gap_sb = false, gap_nic = false, gap_storage = false;
        for (auto& g : a.gaps) {
            if (g.find("Secure Boot") != std::string::npos) gap_sb = true;
            if (g.find("e1000") != std::string::npos) gap_nic = true;
            if (g.find("ahci") != std::string::npos) gap_storage = true;
        }
        CHECK(gap_sb && gap_nic && gap_storage,
              "strict: secure-boot/e1000/ahci gaps recorded, not faked");
        CHECK(!a.actual_devices.empty(), "strict: actual devices listed");
    }
    {
        noware::VmConfig cfg{};
        AppliedProfile a = ApplyProfile(cfg, HardwareProfile::LegacyBios);
        bool gap = false;
        for (auto& g : a.gaps) if (g.find("legacy BIOS") != std::string::npos) gap = true;
        CHECK(gap, "bios profile: missing BIOS mode is a recorded gap");
    }
    {
        noware::VmConfig cfg{}; cfg.memory_mb = 1024;
        ApplyProfile(cfg, HardwareProfile::Win11Ready);
        CHECK(cfg.memory_mb >= 4096 && cfg.enable_tpm2, "win11: 4GB + TPM2 floor");
    }

    // ---- PhysicalDrive path parsing ----
    CHECK(ParsePhysicalDrivePath(L"\\\\.\\PhysicalDrive0") == 0, "parse PhysicalDrive0");
    CHECK(ParsePhysicalDrivePath(L"\\\\.\\PhysicalDrive12") == 12, "parse PhysicalDrive12");
    CHECK(ParsePhysicalDrivePath(L"PhysicalDrive3") == 3, "parse bare PhysicalDrive3");
    CHECK(ParsePhysicalDrivePath(L"\\\\?\\PhysicalDrive2") == 2, "parse \\\\?\\ form");
    CHECK(ParsePhysicalDrivePath(L"\\\\.\\C:") == -1, "reject volume path");
    CHECK(ParsePhysicalDrivePath(L"\\\\.\\PhysicalDrive") == -1, "reject missing number");
    CHECK(ParsePhysicalDrivePath(L"\\\\.\\PhysicalDrive1\\Partition1") == -1,
          "reject partition path");
    CHECK(ParsePhysicalDrivePath(L"C:\\disk.vhdx") == -1, "reject image path as physical");
    CHECK(ParsePhysicalDrivePath(L"\\\\.\\PhysicalDrive9999") == -1, "reject absurd number");
    CHECK(noware::blk::IsPhysicalDrivePath(L"\\\\.\\PhysicalDrive1"),
          "blk layer agrees on physical path");
    CHECK(!noware::blk::IsPhysicalDrivePath(L"C:\\disk.raw"),
          "blk layer rejects image path");

    // ---- exit codes + fail-on ----
    CHECK(VerdictExitCode(Verdict::PassProgressed) == 0, "exit pass = 0");
    {
        std::vector<int> codes;
        for (auto v : {Verdict::Bsod, Verdict::WindowsRecovery, Verdict::BootloaderMissing,
                       Verdict::NoBootableDevice, Verdict::KernelPanic, Verdict::HungBlack,
                       Verdict::TimeoutStillLoading, Verdict::BitLockerRecovery,
                       Verdict::StartFailed})
            codes.push_back(VerdictExitCode(v));
        bool distinct = true;
        for (size_t i = 0; i < codes.size(); ++i)
            for (size_t j = i + 1; j < codes.size(); ++j)
                if (codes[i] == codes[j] || codes[i] == 0) distinct = false;
        CHECK(distinct, "verdict exit codes distinct and non-zero");
    }
    {
        bool ok = false;
        auto fo = ParseFailOn("bsod,recovery,hang", &ok);
        CHECK(ok && fo.size() == 3, "parse --fail-on list");
        CHECK(ShouldFail(Verdict::Bsod, fo), "fail-on bsod fails");
        CHECK(!ShouldFail(Verdict::BitLockerRecovery, fo),
              "fail-on list does not fail unlisted verdict");
        CHECK(ShouldFail(Verdict::Bsod, {}), "empty fail-on fails any non-pass");
        CHECK(!ShouldFail(Verdict::PassProgressed, {}), "empty fail-on passes pass");
        ParseFailOn("bogus", &ok);
        CHECK(!ok, "unknown fail-on verdict flagged");
    }

    // ---- report JSON/txt ----
    {
        LiveTestReport r;
        r.target = "\\\\.\\PhysicalDrive1";
        r.target_kind = "physical-disk";
        r.target_detail = "Test NVMe bus=NVMe 512.0 GiB";
        r.target_is_system_disk = true;
        r.profile = HardwareProfile::StrictBareMetal;
        r.actual_devices = {"firmware: OVMF UEFI (EDK2)", "storage: IDE (PIIX)"};
        r.profile_gaps = {"profile wants e1000-class NIC; networking is OFF"};
        r.timeline = {{0.5, BootStage::Firmware, "first graphical output"},
                      {3.0, BootStage::Bootloader, "serial/debugcon marker"}};
        r.verdict = Verdict::Bsod;
        r.furthest_stage = BootStage::Kernel;
        r.errors = ScanTextForErrors("INACCESSIBLE_BOOT_DEVICE 0x0000007B");
        r.screenshots = {"report/live-test-verdict.bmp"};
        r.overlay_writes = 42; r.overlay_write_bytes = 123456;
        r.overlay_mode = "ephemeral-ram";
        r.duration_seconds = 31.5; r.memory_mb = 4096; r.vcpus = 2;
        r.warnings = {"system disk warning"};
        r.recommendations = RecommendationsFor(r.verdict, r.errors);
        r.serial_tail = "boot log tail";
        std::string json = ReportToJson(r);
        CHECK(json.find("\"verdict\": \"bsod\"") != std::string::npos, "json verdict");
        CHECK(json.find("\"exit_code\": 10") != std::string::npos, "json exit code");
        CHECK(json.find("0x0000007B") != std::string::npos, "json error code");
        CHECK(json.find("profile_gaps") != std::string::npos, "json gaps");
        CHECK(json.find("\"overlay_writes\": 42") != std::string::npos, "json overlay writes");
        std::string txt = ReportToText(r);
        CHECK(txt.find("BSOD") != std::string::npos, "txt verdict");
        CHECK(txt.find("RUNNING system disk") != std::string::npos, "txt system-disk warning");
        CHECK(txt.find("never written") != std::string::npos, "txt safety model");
        CHECK(txt.find("Boot timeline") != std::string::npos, "txt timeline");
        CHECK(txt.find("INACCESSIBLE_BOOT_DEVICE") != std::string::npos, "txt error name");

        fs::path dir = fs::temp_directory_path() / "noware_live_test_report";
        std::error_code ec; fs::remove_all(dir, ec);
        std::string err;
        CHECK(WriteReportFiles(dir.string(), r, &err), "write report files");
        CHECK(fs::exists(dir / "live-test-report.json"), "report json exists");
        CHECK(fs::exists(dir / "live-test-report.txt"), "report txt exists");
    }

    // ---- CoW isolation proof: base image hash unchanged ----
    {
        fs::path img = fs::temp_directory_path() / "noware_live_test_base.raw";
        std::string err;
        CHECK(noware::blk::CreateDisk(W(img), noware::blk::DiskFormat::Raw,
                                      8ull * 1024 * 1024, false, &err),
              "create base raw image");
        {
            auto d = noware::blk::OpenDisk(W(img), false, noware::blk::DiskFormat::Auto, &err);
            const char* p = "ORIGINAL-BOOT-SECTOR";
            CHECK(d && d->Write(0, p, std::strlen(p), &err) && d->Flush(&err),
                  "seed base image");
        }
        uint64_t before = HashFile(img);
        uint64_t writes_before = noware::blk::CowOverlayWriteCount();
        {
            auto base = noware::blk::OpenDisk(W(img), true, noware::blk::DiskFormat::Auto, &err);
            CHECK(base != nullptr, "open base read-only (live-test way)");
            auto cow = noware::blk::OpenCowOverlay(std::move(base), L"", 65536, &err);
            CHECK(cow != nullptr, "wrap in ephemeral RAM CoW overlay");
            // Simulate a guest boot: scribble over boot sector + registry hive area.
            std::vector<uint8_t> junk(200000, 0xAB);
            CHECK(cow->Write(0, junk.data(), junk.size(), &err), "guest writes via overlay");
            CHECK(cow->Write(4 * 1024 * 1024, junk.data(), 65536, &err),
                  "guest writes second region");
            char b[8]{};
            cow->Read(0, b, 8, &err);
            CHECK((uint8_t)b[0] == 0xAB, "guest reads its own overlay writes");
        }
        uint64_t after = HashFile(img);
        CHECK(before == after, "BASE IMAGE HASH UNCHANGED after live-test writes");
        CHECK(noware::blk::CowOverlayWriteCount() > writes_before,
              "overlay write counter advanced");
        // Kept-overlay variant also leaves base alone.
        fs::path overlay = fs::temp_directory_path() / "noware_live_test_kept.nwdiff";
        std::error_code ec2; fs::remove(overlay, ec2);
        {
            auto base = noware::blk::OpenDisk(W(img), true, noware::blk::DiskFormat::Auto, &err);
            auto cow = noware::blk::OpenCowOverlay(std::move(base), W(overlay), 65536, &err);
            const char* p = "KEPT-OVERLAY-WRITE";
            CHECK(cow && cow->Write(512, p, std::strlen(p), &err) && cow->Flush(&err),
                  "kept overlay write");
        }
        CHECK(HashFile(img) == before, "base unchanged with kept overlay too");
        CHECK(fs::exists(overlay) && fs::file_size(overlay) > 0,
              "kept overlay file exists for inspection");
    }


    // =====================================================================
    // v2.5.0 P1 slices + Bare Metal Boot
    // =====================================================================
    std::printf("--- v2.5.0 P1 slices ---\n");

    // ---- bare-metal alias + plain-language verdicts ----
    {
        HardwareProfile p;
        CHECK(ParseProfile("bare-metal", &p) && p == HardwareProfile::StrictBareMetal,
              "profile alias bare-metal == strict");
        CHECK(ParseProfile("baremetal", &p) && p == HardwareProfile::StrictBareMetal,
              "profile alias baremetal == strict");
        const struct { Verdict v; const char* needle; } cases[] = {
            {Verdict::PassProgressed, "Booted like bare metal"},
            {Verdict::Bsod, "Would fail on bare metal"},
            {Verdict::WindowsRecovery, "recovery"},
            {Verdict::BootloaderMissing, "bootloader is missing"},
            {Verdict::NoBootableDevice, "nothing to boot"},
            {Verdict::BitLockerRecovery, "BitLocker recovery key"},
            {Verdict::KernelPanic, "panicked"},
            {Verdict::HungBlack, "Would hang on bare metal"},
            {Verdict::TimeoutStillLoading, "Inconclusive"},
            {Verdict::StartFailed, "Inconclusive"},
        };
        for (auto& c : cases) {
            LiveTestReport r; r.verdict = c.v; r.furthest_stage = BootStage::Kernel;
            std::string t = BareMetalVerdictText(r);
            CHECK(t.find(c.needle) != std::string::npos,
                  (std::string("bare-metal verdict text: ") + VerdictName(c.v)).c_str());
        }
    }

    // ---- A/B profile matrix ----
    {
        std::vector<HardwareProfile> profs; std::string bad;
        CHECK(ParseProfilesCsv("strict,mirror,uefi,win11,strict", &profs, &bad) &&
              profs.size() == 4 && profs[0] == HardwareProfile::StrictBareMetal,
              "profiles csv parse+dedupe+order");
        CHECK(!ParseProfilesCsv("strict,bogus", &profs, &bad) && bad == "bogus",
              "profiles csv rejects bad token");
        CHECK(ParseProfilesCsv("bare-metal,uefi", &profs, &bad) && profs.size() == 2,
              "profiles csv accepts bare-metal alias");

        auto mk = [](HardwareProfile p, Verdict v) {
            LiveTestReport r; r.profile = p; r.verdict = v;
            r.furthest_stage = BootStage::Kernel; r.duration_seconds = 10;
            return r;
        };
        std::vector<LiveTestReport> allpass = {
            mk(HardwareProfile::StrictBareMetal, Verdict::PassProgressed),
            mk(HardwareProfile::GenericUefi, Verdict::PassProgressed)};
        CHECK(MatrixSummary(allpass).find("every profile") != std::string::npos,
              "matrix summary all pass");
        std::vector<LiveTestReport> mixed = {
            mk(HardwareProfile::StrictBareMetal, Verdict::Bsod),
            mk(HardwareProfile::GenericUefi, Verdict::PassProgressed)};
        std::string ms = MatrixSummary(mixed);
        CHECK(ms.find("missing") != std::string::npos ||
              ms.find("driver") != std::string::npos,
              "matrix summary pass+BSOD = missing-driver signal");
        std::vector<LiveTestReport> none = {
            mk(HardwareProfile::StrictBareMetal, Verdict::Bsod),
            mk(HardwareProfile::GenericUefi, Verdict::NoBootableDevice)};
        CHECK(!MatrixSummary(none).empty(), "matrix summary none pass");
        std::string mj = MatrixReportToJson(mixed);
        CHECK(mj.find("\"summary\"") != std::string::npos &&
              mj.find("\"runs\"") != std::string::npos, "matrix json summary+runs");
        CHECK(MatrixReportToText(mixed).find("strict") != std::string::npos,
              "matrix txt lists profiles");
    }

    // ---- fault metadata + config faults ----
    {
        FaultScenario f;
        CHECK(ParseFault("delete-boot-stl", &f) && f == FaultScenario::DeleteBootStl,
              "parse fault delete-boot-stl");
        CHECK(ParseFault("storage-driver-removal", &f) &&
              !FindFault(f)->supported && FindFault(f)->unsupported_reason[0],
              "unsupported fault listed with reason");
        CHECK(!ParseFault("nonsense", &f), "parse fault rejects unknown");
        std::string help = FaultHelpText();
        CHECK(help.find("bitlocker-pcr") != std::string::npos &&
              help.find("UNSUPPORTED") != std::string::npos,
              "fault help lists unsupported scenarios");
        CHECK(FaultVerdictMatches(FaultScenario::DeleteBcd, Verdict::BootloaderMissing),
              "fault expected-verdict match");
        CHECK(!FaultVerdictMatches(FaultScenario::DeleteBcd, Verdict::PassProgressed),
              "fault expected-verdict mismatch");

        noware::VmConfig cfg; cfg.memory_mb = 4096; cfg.vcpus = 4;
        auto r1 = ApplyFaultToConfig(cfg, FaultScenario::LowRam);
        CHECK(r1.applied && cfg.memory_mb == 512, "config fault low-ram 512MB");
        auto r2 = ApplyFaultToConfig(cfg, FaultScenario::SingleVcpu);
        CHECK(r2.applied && cfg.vcpus == 1, "config fault single-vcpu");
        auto r3 = ApplyFaultToConfig(cfg, FaultScenario::RtcSkew);
        CHECK(r3.applied && cfg.rtc_offset_years == -10, "config fault rtc-skew -10y");
        auto r4 = ApplyFaultToConfig(cfg, FaultScenario::DeleteBcd);
        CHECK(!r4.applied, "block fault is no-op in config applier");
    }

    // ---- synthetic MBR+FAT16 ESP image: block faults + extraction ----
    {
        const uint32_t kPartLba = 2048, kPartSecs = 28672;
        const uint64_t kPartOff = (uint64_t)kPartLba * 512;
        std::vector<uint8_t> img((size_t)(kPartLba + kPartSecs) * 512, 0);
        auto W16 = [&](uint64_t o, uint16_t v) { img[o] = v & 0xFF; img[o + 1] = v >> 8; };
        auto W32 = [&](uint64_t o, uint32_t v) {
            for (int i = 0; i < 4; ++i) img[o + i] = (v >> (8 * i)) & 0xFF;
        };
        // MBR with ESP-type partition
        W32(440, 0x11223344);
        img[446 + 4] = 0xEF; W32(446 + 8, kPartLba); W32(446 + 12, kPartSecs);
        img[510] = 0x55; img[511] = 0xAA;
        // FAT16 BPB: bps512 spc4 rsvd1 nfats2 root512 fatsz32
        uint64_t b = kPartOff;
        img[b] = 0xEB; img[b + 1] = 0x3C; img[b + 2] = 0x90;
        std::memcpy(&img[b + 3], "NOWARE  ", 8);
        W16(b + 11, 512); img[b + 13] = 4; W16(b + 14, 1); img[b + 16] = 2;
        W16(b + 17, 512); W16(b + 19, (uint16_t)kPartSecs); img[b + 21] = 0xF8;
        W16(b + 22, 32); W16(b + 24, 63); W16(b + 26, 255); W32(b + 28, kPartLba);
        img[b + 36] = 0x80; img[b + 38] = 0x29; W32(b + 39, 0x4E4F5752);
        std::memcpy(&img[b + 43], "ESP        ", 11);
        std::memcpy(&img[b + 54], "FAT16   ", 8);
        img[b + 510] = 0x55; img[b + 511] = 0xAA;
        const uint64_t fat_off = kPartOff + 512;
        const uint64_t root_off = kPartOff + 65ull * 512;
        const uint64_t data_off = kPartOff + 97ull * 512;
        const uint32_t clus_bytes = 2048;
        uint32_t next_clus = 2;
        auto fat_set = [&](uint32_t c, uint16_t v) {
            for (int f = 0; f < 2; ++f) W16(fat_off + (uint64_t)f * 32 * 512 + c * 2, v);
        };
        fat_set(0, 0xFFF8); fat_set(1, 0xFFFF);
        auto alloc = [&]() { uint32_t c = next_clus++; fat_set(c, 0xFFFF); return c; };
        auto clus_off = [&](uint32_t c) { return data_off + (uint64_t)(c - 2) * clus_bytes; };
        auto entry = [&](uint64_t dir_off, int idx, const char* name11,
                         uint8_t attr, uint32_t clus, uint32_t size) {
            uint64_t o = dir_off + (uint64_t)idx * 32;
            std::memset(&img[o], ' ', 11);
            std::memcpy(&img[o], name11, std::strlen(name11));
            img[o + 11] = attr;
            W16(o + 26, (uint16_t)clus); W32(o + 28, size);
        };
        auto put_file = [&](const std::string& content) {
            uint32_t c = alloc();
            std::memcpy(&img[clus_off(c)], content.data(), content.size());
            return c;
        };
        uint32_t c_efi = alloc(), c_boot = alloc(), c_ms = alloc(), c_msboot = alloc();
        uint32_t c_win = alloc(), c_dump = alloc();
        uint32_t c_bootx64 = put_file(std::string(4096, 'E'));
        uint32_t c_stl = put_file(std::string(2048, 'S'));
        uint32_t c_bcd = put_file(std::string(2048, 'B'));
        uint32_t c_srt = put_file("SrtTrail planted log line\n");
        uint32_t c_setup = put_file("setupact planted\n");
        uint32_t c_ntbt = put_file("ntbtlog planted\n");
        uint32_t c_dmp = put_file(std::string(1024, 'D'));
        entry(root_off, 0, "EFI", 0x10, c_efi, 0);
        entry(root_off, 1, "WINDOWS", 0x10, c_win, 0);
        entry(root_off, 2, "SRTTRAILTXT", 0x20, c_srt, 26);
        entry(root_off, 3, "SETUPACTLOG", 0x20, c_setup, 16);
        entry(root_off, 4, "NTBTLOG TXT", 0x20, c_ntbt, 15);
        entry(clus_off(c_efi), 0, "BOOT", 0x10, c_boot, 0);
        {   // LFN "Microsoft" (9 chars does not fit 8.3) + MICROS~1 short entry
            uint64_t o = clus_off(c_efi) + 32;
            img[o] = 0x41; img[o + 11] = 0x0F; img[o + 12] = 0; img[o + 13] = 0;
            const char* nm = "Microsoft";
            int pos[13] = {1,3,5,7,9,14,16,18,20,22,24,28,30};
            for (int i = 0; i < 13; ++i) {
                uint16_t ch = i < 9 ? (uint16_t)nm[i] : (i == 9 ? 0 : 0xFFFF);
                img[o + pos[i]] = ch & 0xFF; img[o + pos[i] + 1] = ch >> 8;
            }
        }
        entry(clus_off(c_efi), 2, "MICROS~1", 0x10, c_ms, 0);
        entry(clus_off(c_boot), 0, "BOOTX64 EFI", 0x20, c_bootx64, 4096);
        entry(clus_off(c_ms), 0, "BOOT", 0x10, c_msboot, 0);
        entry(clus_off(c_msboot), 0, "BOOT    STL", 0x20, c_stl, 2048);
        entry(clus_off(c_msboot), 1, "BCD", 0x20, c_bcd, 2048);
        entry(clus_off(c_win), 0, "MINIDUMP", 0x10, c_dump, 0);
        entry(clus_off(c_dump), 0, "TEST    DMP", 0x20, c_dmp, 1024);

        fs::path esp = fs::temp_directory_path() / "noware_p1_esp.raw";
        { std::ofstream o(esp, std::ios::binary);
          o.write((const char*)img.data(), (std::streamsize)img.size()); }
        uint64_t base_hash = HashFile(esp);
        std::string err;

        auto with_overlay = [&](FaultScenario s) {
            auto base = noware::blk::OpenDisk(W(esp), true,
                                              noware::blk::DiskFormat::Auto, &err);
            auto cow = noware::blk::OpenCowOverlay(std::move(base), L"", 65536, &err);
            FaultResult fr = cow ? ApplyFaultToOverlay(*cow, s)
                                 : FaultResult{false, false, "no overlay"};
            return fr;
        };
        const struct { FaultScenario s; const char* name; } block_faults[] = {
            {FaultScenario::DuplicateSignature, "duplicate-signature"},
            {FaultScenario::MissingEsp, "missing-esp"},
            {FaultScenario::CorruptEsp, "corrupt-esp"},
            {FaultScenario::DeleteBootStl, "delete-boot-stl"},
            {FaultScenario::CorruptBootStl, "corrupt-boot-stl"},
            {FaultScenario::DeleteBcd, "delete-bcd"},
            {FaultScenario::CorruptBcd, "corrupt-bcd"},
            {FaultScenario::MissingBootx64, "missing-bootx64"},
            {FaultScenario::CorruptBootx64, "corrupt-bootx64"},
            {FaultScenario::FillEsp, "fill-esp"},
        };
        for (auto& bf : block_faults) {
            FaultResult fr = with_overlay(bf.s);
            CHECK(fr.applied, (std::string("overlay fault applied: ") + bf.name +
                               " (" + fr.detail + ")").c_str());
            CHECK(HashFile(esp) == base_hash,
                  (std::string("BASE HASH UNCHANGED after fault ") + bf.name).c_str());
        }
        // Overlay view really changed: delete twice -> second is not-found.
        {
            auto base = noware::blk::OpenDisk(W(esp), true,
                                              noware::blk::DiskFormat::Auto, &err);
            auto cow = noware::blk::OpenCowOverlay(std::move(base), L"", 65536, &err);
            CHECK(cow && ApplyFaultToOverlay(*cow, FaultScenario::DeleteBootStl).applied,
                  "delete boot.stl in overlay (1st)");
            CHECK(cow && !ApplyFaultToOverlay(*cow, FaultScenario::DeleteBootStl).applied,
                  "boot.stl gone in overlay view (2nd delete not-found)");
            CHECK(HashFile(esp) == base_hash, "base unchanged after double delete");
        }
        // Unsupported fault through overlay API reports unsupported, no fake.
        {
            FaultResult fr = with_overlay(FaultScenario::BitLockerPcr);
            CHECK(!fr.applied && fr.unsupported, "bitlocker-pcr unsupported via overlay API");
        }
        // Extraction from base (read-only) finds planted logs + dump.
        {
            fs::path out = fs::temp_directory_path() / "noware_p1_extract";
            std::error_code ec; fs::remove_all(out, ec);
            auto base = noware::blk::OpenDisk(W(esp), true,
                                              noware::blk::DiskFormat::Auto, &err);
            ExtractResult xr = ExtractLogs(*base, out.string());
            CHECK(xr.found >= 4, "extract-logs finds planted FAT logs/dump");
            bool srt = false, dmp = false, notfound = false;
            for (auto& e : xr.entries) {
                if (e.extracted && e.guest_path.find("SRTTRAIL") != std::string::npos) srt = true;
                if (e.extracted && e.guest_path.find("DMP") != std::string::npos) dmp = true;
                if (!e.extracted) notfound = true;
            }
            CHECK(srt, "extracted SrtTrail.txt");
            CHECK(dmp, "extracted Minidump/*.dmp");
            CHECK(notfound, "extract reports not-found entries honestly");
            CHECK(HashFile(esp) == base_hash, "base unchanged after extraction");
        }
    }

    // ---- golden screenshot diff ----
    {
        fs::path dir = fs::temp_directory_path() / "noware_p1_golden";
        std::error_code ec; fs::create_directories(dir, ec);
        std::vector<uint32_t> frame(64 * 48, 0xFF102030u);
        std::string err;
        fs::path golden = dir / "golden.bmp";
        CHECK(SaveBmp24(golden.string(), frame.data(), 64, 48, &err), "save golden bmp");
        BmpImage g;
        CHECK(LoadBmp(golden.string(), &g, &err) && g.width == 64 && g.height == 48,
              "load golden bmp");
        GoldenResult same = CompareGolden(frame.data(), 64, 48, g, "");
        CHECK(same.compared && same.diff_percent == 0.0, "golden identical = 0% diff");
        std::vector<uint32_t> changed = frame;
        for (int i = 0; i < 64 * 12; ++i) changed[i] = 0xFFFF0000u; // top quarter
        fs::path diff = dir / "diff.bmp";
        GoldenResult ch = CompareGolden(changed.data(), 64, 48, g, diff.string());
        CHECK(ch.compared && ch.diff_percent > 20.0 && ch.diff_percent < 30.0,
              "golden changed region ~25% diff");
        BmpImage dimg;
        CHECK(fs::exists(diff) && LoadBmp(diff.string(), &dimg, &err),
              "golden diff bmp written + loadable");
        GoldenResult mm = CompareGolden(frame.data(), 32, 48, g, "");
        CHECK(mm.size_mismatch && mm.diff_percent > 0, "golden size mismatch flagged");
    }

    // ---- boot-time regression vs baseline ----
    {
        std::string json = "{\"verdict\":\"pass\",\"duration_seconds\":30.0,"
            "\"timeline\":[{\"t_seconds\":2.0,\"stage\":\"firmware\"},"
            "{\"t_seconds\":8.0,\"stage\":\"bootloader\"},"
            "{\"t_seconds\":20.0,\"stage\":\"kernel\"}]}";
        BaselineReport base; std::string err;
        CHECK(ParseBaselineJson(json, &base, &err) && base.stages.size() == 3,
              "parse baseline report json");
        CHECK(!ParseBaselineJson("{\"nope\":1}", &base, &err),
              "reject non-report baseline json");
        ParseBaselineJson(json, &base, &err);
        auto cur = [](double kernel_t, double dur) {
            LiveTestReport r; r.duration_seconds = dur;
            r.timeline = {{2.0, BootStage::Firmware, ""},
                          {8.0, BootStage::Bootloader, ""},
                          {kernel_t, BootStage::Kernel, ""}};
            return r;
        };
        CHECK(!CompareBaseline(cur(21.0, 31.0), base, 20.0).regression,
              "baseline within threshold = no regression");
        CHECK(CompareBaseline(cur(30.0, 45.0), base, 20.0).regression,
              "baseline stage slowdown >20%+1s = regression");
        LiveTestReport missing; missing.duration_seconds = 10;
        missing.timeline = {{2.0, BootStage::Firmware, ""}};
        CHECK(CompareBaseline(missing, base, 20.0).regression,
              "baseline stage not reached = regression");
    }

    // ---- headless CI: JUnit + report P1 fields ----
    {
        LiveTestReport ok; ok.profile = HardwareProfile::StrictBareMetal;
        ok.verdict = Verdict::PassProgressed; ok.target = "a<b>&\"c\"";
        LiveTestReport bad = ok; bad.verdict = Verdict::Bsod;
        bad.profile = HardwareProfile::GenericUefi;
        LiveTestReport gold = ok; gold.golden_exceeded = true;
        std::string xml = ReportsToJUnit({ok, bad, gold}, {});
        CHECK(xml.find("<?xml") == 0, "junit xml declaration");
        CHECK(xml.find("tests=\"3\"") != std::string::npos, "junit tests=3");
        CHECK(xml.find("failures=\"2\"") != std::string::npos,
              "junit failures=2 (bsod + golden)");
        CHECK(xml.find("a&lt;b&gt;") != std::string::npos, "junit xml escaping");
        LiveTestReport r = ok;
        r.second_target = "\\\\.\\PhysicalDrive2";
        r.fault_scenario = "delete-bcd"; r.fault_expected = "bootloader-missing";
        r.golden_diff_percent = 3.5; r.baseline_path = "base.json";
        r.baseline_regression = true;
        r.extracted_logs = {"SrtTrail.txt -> out (26 bytes)"};
        std::string rj = ReportToJson(r);
        CHECK(rj.find("\"second_target\"") != std::string::npos &&
              rj.find("\"fault_scenario\"") != std::string::npos &&
              rj.find("\"golden_diff_percent\"") != std::string::npos &&
              rj.find("\"baseline_regression\"") != std::string::npos &&
              rj.find("\"extracted_logs\"") != std::string::npos,
              "report json carries P1 fields");
        CHECK(ReportToText(r).find("delete-bcd") != std::string::npos,
              "report txt carries fault line");
    }

    std::printf("=== live_hardware: %d pass, %d fail ===\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
