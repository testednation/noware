// NoWare Live Hardware Boot Test tests (v2.4.0) — portable, no windows.h.
// Classifier verdicts + error codes, profile mapping/gaps, report JSON/txt,
// PhysicalDrive path parsing, CoW isolation (base hash unchanged), exit codes.
#include "noware/live_hardware.h"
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

    std::printf("=== live_hardware: %d pass, %d fail ===\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
