// NoWare Live Hardware Boot Test tests (v2.4.0; P1+Bare Metal v2.5.0) — portable, no windows.h.
// Classifier verdicts + error codes, profile mapping/gaps, report JSON/txt,
// PhysicalDrive path parsing, CoW isolation (base hash unchanged), exit codes.
#include "noware/live_hardware.h"
#include "noware/live_p1.h"
#include "noware/firmware_boot.h"
#include "noware/beginner.h"
#include "noware/block.h"
#include "secure_boot_fixtures.h"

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
              !cfg.enable_virtio_scsi &&
              !cfg.enable_vbox_guest && !cfg.enable_vmware_backdoor,
              "strict: no virtio/backdoors/shared folders");
        CHECK(cfg.enable_net && cfg.net_device == "e1000",
              "strict: real e1000 NIC, never virtio-net");
        CHECK(cfg.disks[0].bus == "ahci", "strict: storage on real AHCI, not virtio/IDE");
        CHECK(cfg.disks[0].read_only && cfg.disks[0].use_cow_overlay,
              "strict: disk forced read-only + CoW");
        CHECK(cfg.memory_mb >= 2048 && cfg.vcpus >= 2, "strict: RAM/vCPU floors raised");
        bool gap_sb = false, gap_nic = false, gap_storage = false;
        for (auto& g : a.gaps) {
            if (g.find("Secure Boot") != std::string::npos) gap_sb = true;
            if (g.find("e1000") != std::string::npos) gap_nic = true;
            if (g.find("ahci") != std::string::npos) gap_storage = true;
        }
        CHECK(gap_sb && !gap_nic && !gap_storage,
              "strict: AHCI/e1000 implemented (no gap); Secure Boot limits recorded");
        CHECK(cfg.secure_boot_mode == "enforce",
              "strict: Secure Boot enforcement ON by default");
        bool sb_actual = false;
        for (auto& d : a.actual_devices)
            if (d.find("ENFORCED") != std::string::npos) sb_actual = true;
        CHECK(sb_actual, "strict: actual devices say Secure Boot ENFORCED");
        CHECK(!a.actual_devices.empty(), "strict: actual devices listed");
    }
    {
        noware::VmConfig cfg{};
        AppliedProfile a = ApplyProfile(cfg, HardwareProfile::LegacyBios);
        bool gap = false;
        for (auto& g : a.gaps) if (g.find("legacy BIOS") != std::string::npos) gap = true;
        CHECK(gap, "bios profile: BIOS limits are a recorded gap");
        CHECK(cfg.firmware == noware::FirmwareMode::LegacyBios,
              "bios profile: real legacy BIOS mode, no silent UEFI fallback");
    }
    {
        noware::VmConfig cfg{}; cfg.memory_mb = 1024;
        noware::DiskAttachment da{}; da.bus = "virtio-blk"; cfg.disks.push_back(da);
        ApplyProfile(cfg, HardwareProfile::Win11Ready);
        CHECK(cfg.memory_mb >= 4096 && cfg.enable_tpm2, "win11: 4GB + TPM2 floor");
        CHECK(cfg.disks[0].bus == "nvme" && cfg.net_device == "e1000" && cfg.enable_net,
              "win11: real NVMe + e1000 presented");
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
            {Verdict::SecureBootViolation, "Secure Boot on"},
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
        CHECK(ParseFault("bitlocker-pcr", &f) &&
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


    // =====================================================================
    // v2.6.1: devices per profile, Secure Boot gate, legacy BIOS
    // =====================================================================
    std::printf("--- v2.6.1 devices + Secure Boot + BIOS ---\n");
    {
        // Per-profile device presentation (multi-disk included).
        const struct { HardwareProfile p; const char* bus; const char* nic;
                       bool sb; } rows[] = {
            {HardwareProfile::StrictBareMetal, "ahci", "e1000", true},
            {HardwareProfile::MirrorThisPC, "nvme", "e1000", true},
            {HardwareProfile::GenericUefi, "ahci", "e1000", false},
            {HardwareProfile::Win11Ready, "nvme", "e1000", true},
            {HardwareProfile::WinPeRecovery, "ahci", "e1000", false},
            {HardwareProfile::Linux, "ahci", "e1000", false},
            {HardwareProfile::LegacyBios, "ide", "e1000", false},
        };
        for (auto& row : rows) {
            noware::VmConfig cfg{};
            noware::DiskAttachment d1{}; d1.bus = "virtio-blk";
            noware::DiskAttachment d2{}; d2.bus = "virtio-blk";
            cfg.disks = {d1, d2};
            ApplyProfile(cfg, row.p);
            CHECK(cfg.disks[0].bus == row.bus && cfg.disks[1].bus == row.bus,
                  (std::string("profile ") + ProfileCliName(row.p) +
                   ": both disks on " + row.bus + " (multi-disk)").c_str());
            CHECK(cfg.net_device == row.nic && cfg.enable_net,
                  (std::string("profile ") + ProfileCliName(row.p) +
                   ": NIC " + row.nic).c_str());
            CHECK(cfg.enable_secure_boot == row.sb,
                  (std::string("profile ") + ProfileCliName(row.p) +
                   ": secure-boot flag").c_str());
            CHECK(cfg.disks[0].read_only && cfg.disks[0].use_cow_overlay &&
                  cfg.disks[1].read_only && cfg.disks[1].use_cow_overlay,
                  (std::string("profile ") + ProfileCliName(row.p) +
                   ": safety invariant both disks").c_str());
        }
    }
    {
        using namespace noware::fwboot;
        // SHA-256 known vector.
        CHECK(Sha256Hex((const uint8_t*)"abc", 3) ==
              "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
              "sha256(abc) known vector");
        CHECK(Sha256Hex(nullptr, 0) ==
              "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
              "sha256(empty) known vector");
        std::vector<uint8_t> img(2048, 'E'); // synthetic unsigned bootx64.efi
        SecureBootStore store; // enforce, empty db/dbx
        auto d1 = EvaluateSecureBoot(store, "EFI/Boot/bootx64.efi", img, false);
        CHECK(!d1.allowed && d1.kind == SbDecisionKind::RefusedUnenrolled,
              "secure boot: unsigned unenrolled image REFUSED");
        CHECK(store.EnrollImage(img), "secure boot: enroll image hash in db");
        auto d2 = EvaluateSecureBoot(store, "EFI/Boot/bootx64.efi", img, false);
        CHECK(d2.allowed && d2.kind == SbDecisionKind::AllowedDbHash,
              "secure boot: enrolled hash allowed");
        CHECK(store.EnrollImage(img, true), "secure boot: revoke hash in dbx");
        auto d3 = EvaluateSecureBoot(store, "EFI/Boot/bootx64.efi", img, false);
        CHECK(!d3.allowed && d3.kind == SbDecisionKind::RefusedRevoked,
              "secure boot: dbx wins over db (revoked refused)");
        store.mode = SecureBootMode::SetupMode;
        auto d4 = EvaluateSecureBoot(store, "EFI/Boot/bootx64.efi", img, false);
        CHECK(d4.allowed, "secure boot: Setup Mode observes, allows");
        store.mode = SecureBootMode::Off;
        auto d5 = EvaluateSecureBoot(store, "EFI/Boot/bootx64.efi", img, false);
        CHECK(d5.allowed && d5.kind == SbDecisionKind::AllowedOff,
              "secure boot: off allows");
        store.Clear(); store.mode = SecureBootMode::Enforce;
        auto d6 = EvaluateSecureBoot(store, "EFI/Boot/bootx64.efi", img, true);
        CHECK(d6.allowed && d6.kind == SbDecisionKind::AllowedHostTrusted,
              "secure boot: host-trusted signed image allowed");
        auto d7 = EvaluateSecureBoot(store, "x.efi", {}, false);
        CHECK(!d7.allowed, "secure boot: empty image refused");
        // Store serialize/deserialize roundtrip + file.
        store.EnrollImage(img);
        std::string text = store.Serialize();
        SecureBootStore back;
        std::string serr;
        CHECK(back.Deserialize(text, &serr) && back.InDb(Sha256Hex(img)) &&
              back.mode == SecureBootMode::Enforce,
              "secure boot: store serialize/deserialize roundtrip");
        CHECK(!back.Deserialize("junk", &serr),
              "secure boot: bad store text rejected");
        fs::path store_file = fs::temp_directory_path() / "noware_sb_store.txt";
        CHECK(store.SaveToFile(store_file.string(), &serr),
              "secure boot: store save to file");
        SecureBootStore loaded;
        CHECK(loaded.LoadFromFile(store_file.string(), &serr) &&
              loaded.InDb(Sha256Hex(img)),
              "secure boot: store load from file");
        CHECK(!PeHasAuthenticode(img), "pe: synthetic image has no Authenticode");
        // Verdict plumbing.
        CHECK(VerdictExitCode(Verdict::SecureBootViolation) == 20,
              "secure-boot-violation exit code 20");
        Verdict v;
        CHECK(ParseVerdictName("secure-boot", &v) &&
              v == Verdict::SecureBootViolation, "parse verdict secure-boot");
        CHECK(ClassifyText("Secure Boot Violation: invalid signature detected") ==
              Verdict::SecureBootViolation,
              "firmware refusal text -> secure-boot-violation");
        // Fault scenario now supported.
        FaultScenario f;
        CHECK(ParseFault("secure-boot-revoked-shim", &f) &&
              FindFault(f)->supported,
              "fault secure-boot-revoked-shim supported in v2.6.1");
        CHECK(FaultVerdictMatches(f, Verdict::SecureBootViolation),
              "revoked-shim expected verdict = secure-boot-violation");
    }
    {
        // ---- v2.8.0 X.509/Authenticode chain verification ----
        using namespace noware::fwboot;
        auto ca = sbtest::kTestCaDer();
        auto ca_info = ParseX509(ca);
        CHECK(ca_info.parsed && ca_info.is_ca &&
              ca_info.subject_cn == "NoWare Test Root CA" &&
              ca_info.key_alg.rfind("RSA-", 0) == 0,
              "x509: test CA parses (CN/CA/RSA)");
        CHECK(Sha1Hex((const uint8_t*)"abc", 3) ==
              "a9993e364706816aba3e25717850c26c9cd0d89d",
              "sha1(abc) known vector");
        auto leaf_info = ParseX509(sbtest::kTestLeafDer());
        std::string why;
        CHECK(VerifyCertSignature(leaf_info, ca_info, &why),
              "x509: leaf signature verifies under CA");
        SecureBootStore store;
        CHECK(store.EnrollCert(ca), "x509: enroll CA cert in db");
        CHECK(store.EnrollCert(sbtest::kTestEcCaDer()),
              "x509: enroll EC CA cert in db");
        auto signed_img = sbtest::kSignedBootEfi();
        CHECK(PeHasAuthenticode(signed_img) && PeIsEfiApplication(signed_img.data(), signed_img.size()),
              "authenticode: signed fixture is EFI app with cert table");
        auto d = EvaluateSecureBoot(store, "bootx64.efi", signed_img, false);
        CHECK(d.allowed && d.kind == SbDecisionKind::AllowedDbCert &&
              d.signer_cn == "NoWare Test Boot Signer",
              "authenticode: valid RSA chain to db cert ALLOWED");
        auto d_ec = EvaluateSecureBoot(store, "bootx64.efi",
                                       sbtest::kEcSignedBootEfi(), false);
        CHECK(d_ec.allowed && d_ec.kind == SbDecisionKind::AllowedDbCert,
              "authenticode: valid ECDSA P-256 chain ALLOWED");
        auto d_wrong = EvaluateSecureBoot(store, "bootx64.efi",
                                          sbtest::kWrongCaBootEfi(), false);
        CHECK(!d_wrong.allowed &&
              d_wrong.kind == SbDecisionKind::RefusedCertChain,
              "authenticode: wrong-CA chain REFUSED");
        auto d_exp = EvaluateSecureBoot(store, "bootx64.efi",
                                        sbtest::kExpiredBootEfi(), false);
        CHECK(!d_exp.allowed &&
              d_exp.kind == SbDecisionKind::RefusedCertChain,
              "authenticode: expired signer REFUSED");
        auto tampered = signed_img;
        tampered[0x210] ^= 0xFF; // inside .text, covered by signed digest
        auto d_tam = EvaluateSecureBoot(store, "bootx64.efi", tampered, false);
        CHECK(!d_tam.allowed &&
              d_tam.kind == SbDecisionKind::RefusedCertChain,
              "authenticode: tampered image REFUSED (digest mismatch)");
        SecureBootStore rev;
        rev.EnrollCert(ca);
        rev.EnrollCert(sbtest::kTestLeafDer(), true);
        auto d_rev = EvaluateSecureBoot(rev, "bootx64.efi", signed_img, false);
        CHECK(!d_rev.allowed && d_rev.kind == SbDecisionKind::RefusedRevoked,
              "authenticode: dbx-revoked signer cert REFUSED");
        // Microsoft preset: fingerprint-only anchors.
        SecureBootStore ms;
        int added = ms.ApplyMicrosoftPreset();
        CHECK(added == 5 && ms.HasMicrosoftPreset() &&
              ms.ApplyMicrosoftPreset() == 0,
              "preset: microsoft anchors applied idempotently (5)");
        auto d_ms = EvaluateSecureBoot(ms, "bootx64.efi", signed_img, false);
        CHECK(!d_ms.allowed,
              "preset: non-Microsoft chain not trusted by preset alone");
        SecureBootStore anchor_store;
        anchor_store.preset_anchors.push_back(
            {"Test Fingerprint Anchor", ca_info.sha1, "db"});
        auto d_anchor = EvaluateSecureBoot(anchor_store, "bootx64.efi",
                                           signed_img, false);
        CHECK(d_anchor.allowed &&
              d_anchor.anchor_name == "Test Fingerprint Anchor",
              "preset: fingerprint anchor in PKCS#7 trusts chain");
        // Store round-trip with certs + preset + dbxcert.
        store.ApplyMicrosoftPreset();
        store.RevokeCertFingerprint(Sha256Hex(sbtest::kTestLeafDer()));
        SecureBootStore back;
        std::string serr;
        CHECK(back.Deserialize(store.Serialize(), &serr) &&
              back.db_certs.size() == 2 &&
              back.preset_anchors.size() == 5 &&
              back.dbx_cert_sha256.size() == 1,
              "x509: store round-trip certs/preset/dbxcert");
        // OVMF vars export/parse round-trip.
        auto vars = BuildOvmfVars(store);
        SecureBootStore vback;
        CHECK(ParseOvmfVars(vars, &vback, &serr) &&
              vback.mode == SecureBootMode::Enforce &&
              vback.db_certs.size() == 2 &&
              vback.preset_anchors.size() == 5 &&
              vback.dbx_cert_sha256.size() == 1,
              "ovmf: vars sidecar round-trip (mode/certs/preset/dbxcert)");
        std::string args = OvmfLaunchArgs("OVMF_CODE.fd", "vars.bin", true);
        CHECK(args.find("if=pflash") != std::string::npos &&
              args.find("secure,value=on") != std::string::npos,
              "ovmf: pflash launch args with secure property");
        CHECK(!ParseOvmfVars({1, 2, 3}, &vback, &serr),
              "ovmf: bad vars blob rejected");
    }
    {
        // ESP gate over the synthetic ESP image built above: bootx64.efi
        // is 4096 'E' bytes, unsigned.
        fs::path esp = fs::temp_directory_path() / "noware_p1_esp.raw";
        std::string err;
        uint64_t base_hash = HashFile(esp);
        auto open_view = [&]() {
            auto base = noware::blk::OpenDisk(W(esp), true,
                                              noware::blk::DiskFormat::Auto, &err);
            return noware::blk::OpenCowOverlay(std::move(base), L"", 65536, &err);
        };
        {
            auto view = open_view();
            auto images = ScanEspBootImages(*view);
            CHECK(!images.empty() && images[0].primary,
                  "sb gate: ESP scan finds primary bootx64.efi");
            noware::fwboot::SecureBootStore store; // enforce, empty
            auto gate = EvaluateEspSecureBoot(*view, store, nullptr);
            CHECK(gate.evaluated && gate.refused,
                  "sb gate: unsigned bootx64 REFUSED (enforce, empty db)");
            store.EnrollImage(images[0].bytes);
            auto gate2 = EvaluateEspSecureBoot(*view, store, nullptr);
            CHECK(gate2.evaluated && !gate2.refused,
                  "sb gate: enrolled bootx64 allowed");
            store.EnrollImage(images[0].bytes, true);
            auto gate3 = EvaluateEspSecureBoot(*view, store, nullptr);
            CHECK(gate3.refused, "sb gate: revoked (dbx) bootx64 refused");
            store.mode = noware::fwboot::SecureBootMode::SetupMode;
            auto gate4 = EvaluateEspSecureBoot(*view, store, nullptr);
            CHECK(!gate4.refused, "sb gate: Setup Mode allows revoked (observe)");
        }
        CHECK(HashFile(esp) == base_hash, "BASE HASH UNCHANGED after SB gate");
    }
    {
        // Legacy BIOS: synthetic MBR that prints via INT 10h + COM1, reads
        // sector 2 via INT 13h EDD, checks signature, halts.
        // Boot code (hand-assembled):
        //   xor ax,ax; mov ds,ax; mov es,ax; mov ss,ax; mov sp,0x7C00
        //   mov si,msg; loop: lodsb; or al,al; jz read; mov ah,0x0E;
        //   int 0x10; jmp loop
        //   read: mov ah,0x42; mov dl,0x80; mov si,packet; int 0x13; jc fail
        //   cmp byte [0x8000],'N'; jne fail; mov si,okmsg; print; hlt
        //   fail: mov si,failmsg; print; hlt
        std::vector<uint8_t> img(64 * 512, 0);
        auto put = [&](size_t o, std::initializer_list<uint8_t> bs) {
            for (uint8_t b : bs) img[o++] = b;
            return o;
        };
        size_t o = 0;
        o = put(o, {0x31,0xC0, 0x8E,0xD8, 0x8E,0xC0, 0x8E,0xD0,
                    0xBC,0x00,0x7C});                    // setup, sp=7C00
        size_t mov_si_msg = o; o = put(o, {0xBE,0,0});   // mov si,msg (patch)
        size_t print_loop = o;
        o = put(o, {0xAC, 0x08,0xC0, 0x74,0x06, 0xB4,0x0E, 0xCD,0x10,
                    0xEB,0xF5});                         // lodsb/or/jz+6/teletype/jmp
        // read sector 2 (LBA1) to 0000:8000 via EDD
        o = put(o, {0xB4,0x42, 0xB2,0x80});              // mov ah,42; mov dl,80
        size_t mov_si_pkt = o; o = put(o, {0xBE,0,0});   // mov si,packet
        o = put(o, {0xCD,0x13, 0x72,0x0C});              // int13; jc fail
        o = put(o, {0x80,0x3E,0x00,0x80,'N', 0x75,0x05});// cmp byte[8000],'N'; jne fail
        size_t mov_si_ok = o; o = put(o, {0xBE,0,0});    // mov si,okmsg
        o = put(o, {0xEB,0x00});                         // jmp print2 (patch)
        size_t jmp_print2 = o - 1;
        size_t fail_at = o;
        size_t mov_si_fail = o; o = put(o, {0xBE,0,0});  // mov si,failmsg
        size_t print2 = o;
        o = put(o, {0xAC, 0x08,0xC0, 0x74,0x06, 0xB4,0x0E, 0xCD,0x10,
                    0xEB,0xF5, 0xF4});                   // print loop + hlt
        size_t msg_at = o;
        const char* msg = "BIOS-MBR-OK ";
        std::memcpy(&img[o], msg, std::strlen(msg) + 1); o += std::strlen(msg) + 1;
        size_t ok_at = o;
        const char* okmsg = "EDD-READ-OK";
        std::memcpy(&img[o], okmsg, std::strlen(okmsg) + 1); o += std::strlen(okmsg) + 1;
        size_t failmsg_at = o;
        const char* failmsg = "BIOS-FAIL";
        std::memcpy(&img[o], failmsg, std::strlen(failmsg) + 1); o += std::strlen(failmsg) + 1;
        size_t pkt_at = o;
        img[o] = 16; img[o + 2] = 1;                    // packet size, count=1
        img[o + 4] = 0x00; img[o + 5] = 0x80;           // buffer 0000:8000
        img[o + 8] = 1;                                 // LBA 1
        o += 16;
        auto patch16 = [&](size_t at, uint16_t v) {
            img[at + 1] = v & 0xFF; img[at + 2] = v >> 8;
        };
        patch16(mov_si_msg, (uint16_t)(0x7C00 + msg_at));
        patch16(mov_si_pkt, (uint16_t)(0x7C00 + pkt_at));
        patch16(mov_si_ok, (uint16_t)(0x7C00 + ok_at));
        patch16(mov_si_fail, (uint16_t)(0x7C00 + failmsg_at));
        img[jmp_print2] = (uint8_t)(print2 - (jmp_print2 + 1));
        (void)print_loop; (void)fail_at;
        img[446] = 0x80; img[446 + 4] = 0x83;           // active Linux partition
        img[510] = 0x55; img[511] = 0xAA;
        std::memcpy(&img[512], "NOWARE-SECTOR2", 14);
        fs::path bios_img = fs::temp_directory_path() / "noware_bios_mbr.raw";
        { std::ofstream f(bios_img, std::ios::binary);
          f.write((const char*)img.data(), (std::streamsize)img.size()); }
        uint64_t base_hash = HashFile(bios_img);
        std::string err;
        auto base = noware::blk::OpenDisk(W(bios_img), true,
                                          noware::blk::DiskFormat::Auto, &err);
        auto cow = noware::blk::OpenCowOverlay(std::move(base), L"", 65536, &err);
        BiosBootResult br = RunLegacyBiosBoot(*cow, false);
        CHECK(br.started, "bios: MBR boot sector started");
        CHECK(br.vga_text.find("BIOS-MBR-OK") != std::string::npos,
              "bios: INT 10h teletype text captured");
        CHECK(br.vga_text.find("EDD-READ-OK") != std::string::npos,
              "bios: INT 13h EDD read of sector 2 verified by guest");
        CHECK(br.disk_reads >= 1, "bios: INT 13h reads counted");
        CHECK(HashFile(bios_img) == base_hash,
              "BASE HASH UNCHANGED after BIOS boot");
        // Non-bootable disk: honest no-signature result.
        std::vector<uint8_t> blank(16 * 512, 0);
        fs::path blank_img = fs::temp_directory_path() / "noware_bios_blank.raw";
        { std::ofstream f(blank_img, std::ios::binary);
          f.write((const char*)blank.data(), (std::streamsize)blank.size()); }
        auto b2 = noware::blk::OpenDisk(W(blank_img), true,
                                        noware::blk::DiskFormat::Auto, &err);
        auto c2 = noware::blk::OpenCowOverlay(std::move(b2), L"", 65536, &err);
        BiosBootResult br2 = RunLegacyBiosBoot(*c2, false);
        CHECK(!br2.started &&
              br2.detail.find("55 AA") != std::string::npos,
              "bios: no boot signature reported honestly");
    }
    {
        // El Torito parse + BIOS ISO boot (no-emulation).
        std::vector<uint8_t> iso(32 * 2048, 0);
        auto cd = [&](int lba) { return &iso[(size_t)lba * 2048]; };
        uint8_t* brvd = cd(17);
        brvd[0] = 0; std::memcpy(brvd + 1, "CD001", 5); brvd[6] = 1;
        std::memcpy(brvd + 7, "EL TORITO SPECIFICATION", 23);
        brvd[0x47] = 20; // catalog LBA 20
        uint8_t* cat = cd(20);
        cat[0] = 1; cat[1] = 0; // validation, x86
        cat[30] = 0x55; cat[31] = 0xAA;
        uint32_t sum = 0;
        for (int i = 0; i < 16; ++i) sum += cat[i*2] | (cat[i*2+1] << 8);
        uint16_t fix = (uint16_t)(0 - (sum & 0xFFFF));
        cat[28] = fix & 0xFF; cat[29] = fix >> 8;
        uint8_t* e = cat + 32;
        e[0] = 0x88; e[1] = 0; // bootable, no-emulation
        e[6] = 4;              // 4 virtual sectors
        e[8] = 21;             // load LBA 21
        // Boot image at LBA21: print "ISO-BIOS-OK" via INT10, hlt.
        uint8_t* boot = cd(21);
        const uint8_t code[] = {0x31,0xC0,0x8E,0xD8,0xBE,0x18,0x7C,
                                0xAC,0x08,0xC0,0x74,0x06,0xB4,0x0E,0xCD,0x10,
                                0xEB,0xF5,0xF4,0x90,0x90,0x90,0x90,0x90};
        std::memcpy(boot, code, sizeof(code));
        std::memcpy(boot + 0x18, "ISO-BIOS-OK", 12);
        boot[510] = 0x55; boot[511] = 0xAA;
        fs::path iso_path = fs::temp_directory_path() / "noware_bios.iso";
        { std::ofstream f(iso_path, std::ios::binary);
          f.write((const char*)iso.data(), (std::streamsize)iso.size()); }
        std::string err;
        auto base = noware::blk::OpenDisk(W(iso_path), true,
                                          noware::blk::DiskFormat::Auto, &err);
        auto cow = noware::blk::OpenCowOverlay(std::move(base), L"", 65536, &err);
        BiosBootResult br = RunLegacyBiosBoot(*cow, true);
        CHECK(br.started, "bios iso: El Torito boot image started");
        CHECK(br.vga_text.find("ISO-BIOS-OK") != std::string::npos,
              "bios iso: El Torito no-emulation text captured");
        CHECK(br.detail.find("El Torito") != std::string::npos,
              "bios iso: detail names El Torito path");
    }

    // ---- beginner polish: wizard state + update checker (v2.7.0) ----
    {
        using namespace noware::beginner;
        fs::path dir = fs::temp_directory_path() / "noware_beginner_test";
        std::error_code ec; fs::remove_all(dir, ec);
        std::string state = (dir / "wizard.ini").string();
        CHECK(WizardShouldRun(state), "wizard runs on first launch (no state)");
        WizardState st;
        st.completed = true; st.skipped = true; st.update_opt_in = true;
        st.completed_version = "2.7.0";
        std::string err;
        CHECK(SaveWizardState(state, st, &err), "wizard state saved");
        WizardState back;
        CHECK(LoadWizardState(state, &back) && back.completed &&
              back.skipped && back.update_opt_in &&
              back.completed_version == "2.7.0",
              "wizard state round-trips");
        CHECK(!WizardShouldRun(state), "wizard never re-nags after skip");
        CHECK(ResetWizardState(state, &err) && WizardShouldRun(state),
              "wizard reset makes it show again");
        CHECK(WizardSteps().size() == 5, "wizard has 5 plain-language steps");
        CHECK(DriverStatusText(false).find("unsigned") != std::string::npos,
              "driver status carries unsigned warning");
        CHECK(DriverStatusText(true).find("RUNNING") != std::string::npos,
              "driver status reports running driver");

        CHECK(ParseSemVer("v2.7.0").valid && ParseSemVer("2.7").valid &&
              !ParseSemVer("banana").valid, "semver parsing");
        CHECK(CompareSemVer(ParseSemVer("2.7.0"), ParseSemVer("2.6.1")) > 0 &&
              CompareSemVer(ParseSemVer("2.7.0"), ParseSemVer("v2.7.0")) == 0 &&
              CompareSemVer(ParseSemVer("2.6.9"), ParseSemVer("2.7.0")) < 0,
              "semver comparison");
        CHECK(ParseGitLabReleaseTag(
                  "{\"tag_name\":\"v2.8.0\",\"name\":\"NoWare v2.8.0\"}") ==
                  "v2.8.0",
              "parse GitLab release JSON tag");
        CHECK(ParseGitLabReleaseTag("{\"nope\":1}").empty(),
              "reject GitLab JSON without tag");
        CHECK(ParseLatestTxt("v2.8.1\n") == "v2.8.1" &&
              ParseLatestTxt("hello\n").empty(),
              "parse latest.txt");
        auto up = EvaluateUpdate("2.7.0", "v2.8.0");
        CHECK(up.ok && up.update_available &&
              up.download_url.find("v2.8.0") != std::string::npos,
              "update available verdict + download link");
        auto cur = EvaluateUpdate("2.7.0", "v2.7.0");
        CHECK(cur.ok && !cur.update_available, "up-to-date verdict");
        auto bad = EvaluateUpdate("2.7.0", "banana");
        CHECK(!bad.ok, "bad latest version reported, not faked");
    }

    // ---- synthetic NTFS Windows volume: extraction + NTFS faults ----
    {
        const uint32_t kPartLba = 2048, kPartSecs = 65536;
        const uint64_t kPartOff = (uint64_t)kPartLba * 512;
        const uint64_t kClus = 4096;
        const uint64_t kMftOff = kPartOff + 4 * kClus;
        std::vector<uint8_t> img((size_t)(kPartLba + kPartSecs) * 512, 0);
        auto W16 = [&](uint64_t o, uint16_t v) {
            img[o] = v & 0xFF; img[o + 1] = (v >> 8) & 0xFF;
        };
        auto W32 = [&](uint64_t o, uint32_t v) {
            for (int i = 0; i < 4; ++i) img[o + i] = (v >> (8 * i)) & 0xFF;
        };
        auto W64 = [&](uint64_t o, uint64_t v) {
            for (int i = 0; i < 8; ++i) img[o + i] = (v >> (8 * i)) & 0xFF;
        };
        // MBR + NTFS partition
        img[446 + 4] = 0x07; W32(446 + 8, kPartLba); W32(446 + 12, kPartSecs);
        img[510] = 0x55; img[511] = 0xAA;
        uint64_t b = kPartOff;
        img[b] = 0xEB; img[b + 1] = 0x52; img[b + 2] = 0x90;
        std::memcpy(&img[b + 3], "NTFS    ", 8);
        W16(b + 11, 512); img[b + 13] = 8; img[b + 21] = 0xF8;
        W32(b + 28, kPartLba); W64(b + 40, kPartSecs - 1);
        W64(b + 48, 4);            // $MFT LCN
        W64(b + 56, 100);          // $MFTMirr LCN
        img[b + 64] = (uint8_t)-10; // 1024-byte MFT records
        img[b + 68] = (uint8_t)-12; // 4096-byte index records
        img[b + 510] = 0x55; img[b + 511] = 0xAA;

        auto align8 = [](size_t n) { return (n + 7) & ~size_t(7); };
        auto put16 = [](std::vector<uint8_t>& v, size_t o, uint16_t x) {
            v[o] = x & 0xFF; v[o + 1] = (x >> 8) & 0xFF;
        };
        auto put32 = [](std::vector<uint8_t>& v, size_t o, uint32_t x) {
            for (int i = 0; i < 4; ++i) v[o + i] = (x >> (8 * i)) & 0xFF;
        };
        auto put64 = [](std::vector<uint8_t>& v, size_t o, uint64_t x) {
            for (int i = 0; i < 8; ++i) v[o + i] = (x >> (8 * i)) & 0xFF;
        };
        auto utf16 = [](const std::string& s) {
            std::vector<uint8_t> v(s.size() * 2);
            for (size_t i = 0; i < s.size(); ++i) v[i * 2] = (uint8_t)s[i];
            return v;
        };
        auto resident_attr = [&](uint32_t type, const std::string& name,
                                 const std::vector<uint8_t>& value) {
            auto nm = utf16(name);
            size_t hdr = 24 + nm.size();
            size_t voff = align8(hdr);
            std::vector<uint8_t> a(align8(voff + value.size()), 0);
            put32(a, 0, type); put32(a, 4, (uint32_t)a.size());
            a[9] = (uint8_t)name.size(); put16(a, 10, 24);
            if (!nm.empty()) std::memcpy(a.data() + 24, nm.data(), nm.size());
            put32(a, 16, (uint32_t)value.size());
            put16(a, 20, (uint16_t)voff);
            if (!value.empty())
                std::memcpy(a.data() + voff, value.data(), value.size());
            return a;
        };
        auto encode_runs = [](std::vector<std::pair<int64_t, uint64_t>> runs) {
            std::vector<uint8_t> out;
            int64_t cur = 0;
            for (auto& [lcn, len] : runs) {
                int64_t delta = lcn - cur; cur = lcn;
                int len_sz = 1;
                while (len_sz < 8 && (len >> (8 * len_sz))) len_sz++;
                int off_sz = 1;
                while (off_sz < 8 &&
                       (delta >= (int64_t(1) << (8 * off_sz - 1)) ||
                        delta < -(int64_t(1) << (8 * off_sz - 1))))
                    off_sz++;
                out.push_back((uint8_t)((off_sz << 4) | len_sz));
                for (int i = 0; i < len_sz; ++i)
                    out.push_back((uint8_t)(len >> (8 * i)));
                for (int i = 0; i < off_sz; ++i)
                    out.push_back((uint8_t)(delta >> (8 * i)));
            }
            out.push_back(0);
            return out;
        };
        auto nonresident_attr = [&](uint32_t type, const std::string& name,
                                    std::vector<std::pair<int64_t, uint64_t>> runs,
                                    uint64_t real) {
            auto nm = utf16(name);
            auto rl = encode_runs(runs);
            size_t hdr = 64 + nm.size();
            size_t roff = align8(hdr);
            std::vector<uint8_t> a(align8(roff + rl.size()), 0);
            put32(a, 0, type); put32(a, 4, (uint32_t)a.size());
            a[8] = 1; a[9] = (uint8_t)name.size(); put16(a, 10, 64);
            if (!nm.empty()) std::memcpy(a.data() + 64, nm.data(), nm.size());
            uint64_t clus = 0;
            for (auto& r : runs) clus += r.second;
            put64(a, 16, 0); put64(a, 24, clus ? clus - 1 : 0);
            put16(a, 32, (uint16_t)roff);
            put64(a, 40, clus * kClus); put64(a, 48, real);
            put64(a, 56, real);
            std::memcpy(a.data() + roff, rl.data(), rl.size());
            return a;
        };
        auto filename_value = [&](uint64_t parent, const std::string& name,
                                  bool is_dir, uint64_t real) {
            auto nm = utf16(name);
            std::vector<uint8_t> v(66 + nm.size(), 0);
            put64(v, 0, parent);
            put64(v, 40, real); put64(v, 48, real);
            put32(v, 56, is_dir ? 0x10000000u : 0x20u);
            v[64] = (uint8_t)name.size(); v[65] = 1; // Win32 namespace
            std::memcpy(v.data() + 66, nm.data(), nm.size());
            return v;
        };
        struct Child { uint64_t rec; std::string name; bool is_dir;
                       uint64_t real; };
        auto index_entries = [&](uint64_t parent,
                                 const std::vector<Child>& kids) {
            std::vector<uint8_t> out;
            for (auto& k : kids) {
                auto fn = filename_value(parent, k.name, k.is_dir, k.real);
                size_t elen = align8(16 + fn.size());
                size_t base = out.size();
                out.resize(base + elen, 0);
                put64(out, base, k.rec);
                put16(out, base + 8, (uint16_t)elen);
                put16(out, base + 10, (uint16_t)fn.size());
                std::memcpy(out.data() + base + 16, fn.data(), fn.size());
            }
            // last entry marker
            size_t base = out.size();
            out.resize(base + 16, 0);
            put16(out, base + 8, 16);
            put16(out, base + 12, 2);
            return out;
        };
        auto index_root_attr = [&](const std::vector<uint8_t>& entries,
                                   bool large) {
            std::vector<uint8_t> val(32 + entries.size(), 0);
            put32(val, 0, 0x30); put32(val, 4, 1);
            put32(val, 8, 4096); val[12] = 1;
            put32(val, 16, 16);
            put32(val, 20, (uint32_t)(16 + entries.size()));
            put32(val, 24, (uint32_t)(16 + entries.size()));
            put32(val, 28, large ? 1 : 0);
            std::memcpy(val.data() + 32, entries.data(), entries.size());
            return resident_attr(0x90, "$I30", val);
        };
        auto make_record = [&](uint64_t num, bool is_dir,
                               std::vector<std::vector<uint8_t>> attrs) {
            std::vector<uint8_t> rec(1024, 0);
            std::memcpy(rec.data(), "FILE", 4);
            put16(rec, 4, 0x30); put16(rec, 6, 3); // USA off/count
            put16(rec, 16, 1); put16(rec, 18, 1);
            put16(rec, 20, 0x38);
            put16(rec, 22, (uint16_t)(1 | (is_dir ? 2 : 0)));
            size_t off = 0x38;
            for (auto& a : attrs) {
                std::memcpy(rec.data() + off, a.data(), a.size());
                off += a.size();
            }
            put32(rec, off, 0xFFFFFFFF);
            put32(rec, 24, (uint32_t)(off + 8));
            put32(rec, 28, 1024);
            // fixup: USN 0x1234 at sector trailers, originals in USA
            put16(rec, 0x30, 0x1234);
            put16(rec, 0x32, (uint16_t)(rec[510] | (rec[511] << 8)));
            put16(rec, 0x34, (uint16_t)(rec[1022] | (rec[1023] << 8)));
            put16(rec, 510, 0x1234); put16(rec, 1022, 0x1234);
            std::memcpy(&img[kMftOff + num * 1024], rec.data(), 1024);
        };
        auto dir_record = [&](uint64_t num, uint64_t parent,
                              const std::string& name,
                              const std::vector<Child>& kids) {
            make_record(num, true,
                        {resident_attr(0x30, "",
                                       filename_value(parent, name, true, 0)),
                         index_root_attr(index_entries(num, kids), false)});
        };
        auto resident_file = [&](uint64_t num, uint64_t parent,
                                 const std::string& name,
                                 const std::string& content) {
            std::vector<uint8_t> data(content.begin(), content.end());
            make_record(num, false,
                        {resident_attr(0x30, "",
                                       filename_value(parent, name, false,
                                                      content.size())),
                         resident_attr(0x80, "", data)});
        };
        auto nonresident_file = [&](uint64_t num, uint64_t parent,
                                    const std::string& name,
                                    std::vector<std::pair<int64_t, uint64_t>> runs,
                                    uint64_t real, uint8_t fill) {
            for (auto& [lcn, len] : runs)
                std::memset(&img[kPartOff + (uint64_t)lcn * kClus], fill,
                            (size_t)len * kClus);
            make_record(num, false,
                        {resident_attr(0x30, "",
                                       filename_value(parent, name, false,
                                                      real)),
                         nonresident_attr(0x80, "", runs, real)});
        };

        // $MFT (record 0): data runs cover 64 records = 16 clusters @LCN4
        make_record(0, false,
                    {resident_attr(0x30, "",
                                   filename_value(5, "$MFT", false, 65536)),
                     nonresident_attr(0x80, "", {{4, 16}}, 65536)});
        // Root (5): index root holds only a last-entry with subnode VCN 0;
        // the Windows entry lives in an INDX block at cluster 64.
        {
            std::vector<uint8_t> entries(24, 0);
            put16(entries, 8, 24);
            put16(entries, 12, 3); // subnode + last
            put64(entries, 16, 0); // subnode VCN
            make_record(5, true,
                        {resident_attr(0x30, "",
                                       filename_value(5, ".", true, 0)),
                         index_root_attr(entries, true),
                         nonresident_attr(0xA0, "$I30", {{64, 1}}, 4096)});
            uint64_t indx = kPartOff + 64 * kClus;
            std::memcpy(&img[indx], "INDX", 4);
            W16(indx + 4, 0x28); W16(indx + 6, 9); // USA for 4096/512+1
            W64(indx + 16, 0);                     // VCN
            auto kids = index_entries(5, {{16, "Windows", true, 0}});
            // Entries start at +64: USA array occupies +0x28..+0x3A.
            W32(indx + 24, 40);
            W32(indx + 28, (uint32_t)(40 + kids.size()));
            W32(indx + 32, (uint32_t)(40 + kids.size()));
            std::memcpy(&img[indx + 64], kids.data(), kids.size());
            W16(indx + 0x28, 0x1234);
            for (int i = 1; i <= 8; ++i) {
                W16(indx + 0x28 + i * 2, 0);
                W16(indx + i * 512 - 2, 0x1234);
            }
        }
        dir_record(16, 5, "Windows",
                   {{17, "System32", true, 0}, {27, "Panther", true, 0},
                    {29, "ntbtlog.txt", false, 15},
                    {30, "Minidump", true, 0}});
        dir_record(17, 16, "System32",
                   {{18, "drivers", true, 0},
                    {20, "CodeIntegrity", true, 0},
                    {24, "LogFiles", true, 0}});
        dir_record(18, 17, "drivers", {{19, "storahci.sys", false, 6000}});
        nonresident_file(19, 18, "storahci.sys", {{40, 1}, {44, 1}}, 6000,
                         'S');
        dir_record(20, 17, "CodeIntegrity", {{21, "CiPolicies", true, 0}});
        dir_record(21, 20, "CiPolicies", {{22, "Active", true, 0}});
        dir_record(22, 21, "Active",
                   {{23, "{11111111-2222-3333-4444-555555555555}.cip",
                     false, 3000}});
        nonresident_file(23, 22,
                         "{11111111-2222-3333-4444-555555555555}.cip",
                         {{48, 1}}, 3000, 'C');
        dir_record(24, 17, "LogFiles", {{25, "Srt", true, 0}});
        dir_record(25, 24, "Srt", {{26, "SrtTrail.txt", false, 26}});
        resident_file(26, 25, "SrtTrail.txt", "SrtTrail NTFS planted log\n");
        dir_record(27, 16, "Panther",
                   {{28, "setupact.log", false, 16},
                    {33, "setuperr.log", false, 16}});
        resident_file(28, 27, "setupact.log", "setupact NTFS ok\n");
        resident_file(33, 27, "setuperr.log", "setuperr NTFS ok\n");
        resident_file(29, 16, "ntbtlog.txt", "ntbtlog NTFS ok\n");
        dir_record(30, 16, "Minidump", {{31, "test.dmp", false, 10000}});
        nonresident_file(31, 30, "test.dmp", {{52, 2}, {58, 1}}, 10000,
                         'D');

        fs::path ntfs = fs::temp_directory_path() / "noware_p1_ntfs.raw";
        { std::ofstream o(ntfs, std::ios::binary);
          o.write((const char*)img.data(), (std::streamsize)img.size()); }
        uint64_t base_hash = HashFile(ntfs);
        std::string err;
        auto open_base = [&]() {
            return noware::blk::OpenDisk(W(ntfs), true,
                                         noware::blk::DiskFormat::Auto, &err);
        };
        // Extraction: resident + non-resident (fragmented) NTFS logs/dump.
        {
            fs::path out = fs::temp_directory_path() / "noware_ntfs_extract";
            std::error_code ec; fs::remove_all(out, ec);
            auto base = open_base();
            ExtractResult xr = ExtractLogs(*base, out.string());
            CHECK(xr.found >= 5, "extract-logs finds planted NTFS logs/dump");
            bool srt = false, setup = false, ntbt = false, dmp = false;
            for (auto& e : xr.entries) {
                if (!e.extracted) continue;
                std::string lp = e.guest_path;
                for (auto& c : lp) c = (char)std::tolower((unsigned char)c);
                if (lp.find("srttrail") != std::string::npos) srt = true;
                if (lp.find("setupact") != std::string::npos) setup = true;
                if (lp.find("ntbtlog") != std::string::npos) ntbt = true;
                if (lp.find("test.dmp") != std::string::npos &&
                    e.size_bytes == 10000) dmp = true;
            }
            CHECK(srt && setup && ntbt,
                  "extracted NTFS SrtTrail/setupact/ntbtlog (resident)");
            CHECK(dmp, "extracted NTFS Minidump (non-resident fragmented)");
            fs::path srt_host =
                out / "Windows/System32/LogFiles/Srt/SrtTrail.txt";
            std::ifstream sf(srt_host);
            std::string content((std::istreambuf_iterator<char>(sf)),
                                std::istreambuf_iterator<char>());
            CHECK(content.find("SrtTrail NTFS planted") != std::string::npos,
                  "NTFS SrtTrail content byte-exact");
            bool ntfs_unsupported = false;
            for (auto& n : xr.notes)
                if (n.find("NTFS") != std::string::npos &&
                    n.find("NOT read") != std::string::npos)
                    ntfs_unsupported = true;
            CHECK(!ntfs_unsupported, "NTFS volume not reported unsupported");
            CHECK(HashFile(ntfs) == base_hash,
                  "base unchanged after NTFS extraction");
        }
        // NTFS overlay faults: rename driver + CiPolicy, base untouched.
        auto with_overlay = [&](FaultScenario s, bool twice = false) {
            auto cow = noware::blk::OpenCowOverlay(open_base(), L"", 65536,
                                                   &err);
            FaultResult fr = cow ? ApplyFaultToOverlay(*cow, s)
                                 : FaultResult{false, false, "no overlay"};
            if (twice && cow) {
                FaultResult fr2 = ApplyFaultToOverlay(*cow, s);
                CHECK(fr.applied && !fr2.applied,
                      "NTFS rename fault: second apply not-found (renamed)");
            }
            return fr;
        };
        {
            FaultResult fr = with_overlay(FaultScenario::StorageDriverRemoval,
                                          true);
            CHECK(fr.applied &&
                  fr.detail.find("storahci.sy_") != std::string::npos,
                  "storage-driver-removal renames storahci.sys in overlay");
            CHECK(HashFile(ntfs) == base_hash,
                  "BASE HASH UNCHANGED after storage-driver-removal");
        }
        {
            FaultResult fr = with_overlay(FaultScenario::CiPolicyActive, true);
            CHECK(fr.applied &&
                  fr.detail.find(".ci_") != std::string::npos,
                  "cipolicy-active renames Active .cip in overlay");
            CHECK(HashFile(ntfs) == base_hash,
                  "BASE HASH UNCHANGED after cipolicy-active");
        }
        CHECK(FindFault(FaultScenario::StorageDriverRemoval)->supported &&
              FindFault(FaultScenario::CiPolicyActive)->supported &&
              !FindFault(FaultScenario::BitLockerPcr)->supported,
              "fault table: NTFS faults supported, bitlocker-pcr still not");
    }

    std::printf("=== live_hardware: %d pass, %d fail ===\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
