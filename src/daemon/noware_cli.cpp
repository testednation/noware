#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "noware/vmm.h"
#include "noware/ipc.h"
#include "noware/v13_features.h"
#include "noware/live_hardware.h"
#include "noware/live_p1.h"
#include "noware/firmware_boot.h"
#include "noware/beginner.h"
#include "noware/boot_proof.h"
#include "noware/version.h"
#include <fstream>
#include "noware/block.h"
#include <chrono>
#include <mutex>
#include <cstdio>
#include <string>

static void PrintUsage() {
    std::printf(
        "noware-cli — NoWare KVM-Class Hypervisor CLI\n"
        "Usage:\n"
        "  noware-cli status                   Show Ring-0 VT-x/EPT, Nested VT-x, WHPX & Host GPU status\n"
        "  noware-cli run [--mem MB] [--vcpus N] [--nested] [--gpu svga3d|virtio] [--no-3d] [--disk PATH] [--kernel BZIMAGE] [--initrd PATH] [--seconds N]\n"
        "  noware-cli ping                     Ping running nowared daemon\n"
        "  noware-cli list-disks               List physical disks (\\\\.\\PhysicalDriveN, read-only probe)\n"
        "  noware-cli wizard --status|--reset|--complete [--state FILE]\n"
        "                       First-run wizard state (GUI shows it once;\n"
        "                       --reset makes it show again next launch).\n"
        "  noware-cli update-check [--json]    Check GitLab for a newer release\n"
        "                       (explicit only; never downloads/installs).\n"
        "                       Exit 0=up to date, 3=update available, 1=offline/error.\n"
        "  noware-cli secure-boot show|enroll|revoke|clear|mode|preset|nvram\n"
        "                       --store FILE [--efi PATH | --hash SHA256 |\n"
        "                       --cert CA.der] [--mode enforce|off|setup]\n"
        "                       [preset microsoft] [nvram --out vars.bin\n"
        "                       [--ovmf-code OVMF_CODE.fd]]\n"
        "                       Manage the Secure Boot db/dbx store: hashes,\n"
        "                       X.509 certs, Microsoft preset anchors, OVMF vars.\n"
        "  noware-cli boot-proof [--json]   Synthetic guest-boot proof harness\n"
        "                       (BIOS+UEFI markers, AHCI/NVMe read, e1000 link;\n"
        "                       synthetic guest only, not Windows/Linux).\n"
        "  noware-cli bare-metal (--image PATH | --disk \\\\.\\PhysicalDriveN)\n"
        "                       One-click: boot like a real PC (strict profile), plain verdict.\n"
        "  noware-cli live-test (--disk \\\\.\\PhysicalDriveN | --image PATH)\n"
        "                       [--disk2 \\\\.\\PhysicalDriveN | --image2 PATH]\n"
        "                       [--profile strict|mirror|uefi|bios|win11|winpe|linux]\n"
        "                       [--profiles strict,mirror,uefi,win11]  (A/B matrix)\n"
        "                       [--seconds N] [--mem MB] [--vcpus N] [--report DIR]\n"
        "                       [--screenshot PATH] [--keep-overlay PATH]\n"
        "                       [--fail-on bsod,recovery,hang,panic,bootloader,no-boot,bitlocker,timeout]\n"
        "                       [--fault NAME]  overlay/config-only fault injection\n"
        "                                       (live-test --help lists scenarios)\n"
        "                       [--golden BMP] [--golden-threshold PCT]\n"
        "                       [--baseline report.json] [--max-slowdown 20%]\n"
        "                       [--extract-logs DIR] [--json-stdout] [--quiet-serial]\n"
        "                       [--junit FILE] [--secure-boot enforce|off|setup]\n"
        "                       [--sb-store FILE] [--sb-enroll-efi PATH]\n"
        "                       [--sb-enroll-target]  (trust-on-first-use enroll)\n"
        "                       Boot the target as bare-metal hardware would (read-only +\n"
        "                       CoW overlay, real disk never written), catch boot errors,\n"
        "                       write JSON+txt report, exit code per verdict (0=pass,\n"
        "                       19=golden/regression, 20=secure-boot-violation, 2=usage).\n"
        "                       Strict/mirror/win11 enforce Secure Boot at the pre-boot\n"
        "                       gate; --profile bios boots MBR/El Torito via legacy BIOS.\n"
        "  driver [status|start] Check or auto-start/register the NoWareHV Ring-0 driver.\n");
}


// ---- Live Hardware Boot Test (v2.4.0; P1 slices v2.5.0) ------------------
// Safety invariant: targets are opened READ-ONLY, guest writes and fault
// injection go only to the CoW overlay, and there is no flag to write the
// real disk. Exit codes: verdict codes 0/10-18, 19 = golden-diff exceeded
// or boot-time regression vs baseline (verdict itself passed), 2 = usage.
static std::string WideToUtf8Cli(const std::wstring& s) {
    if (s.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), out.data(), n, nullptr, nullptr);
    return out;
}
static std::wstring Utf8ToWideCli(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring out(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), out.data(), n);
    return out;
}

static int CmdListDisks() {
    std::string err;
    auto disks = noware::livehw::EnumeratePhysicalDisks(&err);
    if (disks.empty()) {
        std::fprintf(stderr, "list-disks: %s\n", err.c_str());
        return 1;
    }
    std::printf("Physical disks (read-only probe; live-test never writes the real disk):\n");
    for (const auto& d : disks) {
        std::printf("  \\\\.\\PhysicalDrive%d  %s  bus=%s%s  %.1f GiB  sector=%u%s%s\n",
                    d.number,
                    d.model.empty() ? "(unknown model)" : d.model.c_str(),
                    d.bus.empty() ? "?" : d.bus.c_str(),
                    d.removable ? " removable" : "",
                    d.size_bytes / 1073741824.0, d.sector_size,
                    d.is_system_disk ? "  [RUNNING SYSTEM DISK]" : "",
                    d.is_boot_disk ? "  [BOOT DISK]" : "");
        if (!d.serial.empty()) std::printf("      serial: %s\n", d.serial.c_str());
        if (d.is_system_disk)
            std::printf("      WARNING: testing the running system disk is allowed (read-only + CoW)\n"
                        "               but Windows keeps writing to it, so the snapshot can be\n"
                        "               inconsistent. Prefer a USB/offline disk.\n");
    }
    std::printf("\nExample: noware-cli live-test --disk \\\\.\\PhysicalDrive1 --profile strict --seconds 120\n");
    std::printf("Matrix : noware-cli live-test --disk \\\\.\\PhysicalDrive1 --profiles strict,mirror,uefi,win11\n");
    return 0;
}

struct LiveTestOptions {
    std::wstring disk_path, image_path;
    std::wstring disk2_path, image2_path;
    std::wstring report_dir, screenshot_path, keep_overlay;
    std::wstring golden_path, baseline_path, extract_dir, junit_path;
    int seconds = 120;
    uint64_t mem_mb = 0;
    uint32_t vcpus = 0;
    std::string fail_on_csv;
    std::string fault_name;
    double golden_threshold = 1.0;
    double max_slowdown = 20.0;
    bool json_stdout = false;
    bool bare_metal = false;  // plain-language front-end (bare-metal cmd)
    bool quiet_serial = false;
    std::string secure_boot_mode;   // "" = profile default
    std::wstring sb_store_path;
    std::wstring sb_enroll_efi;
    bool sb_enroll_target = false;  // TOFU: enroll target boot image hash
};

static bool ProbeTarget(const std::wstring& disk_path, const std::wstring& image_path,
                        std::string* detail, bool* is_system, std::string* err) {
    *is_system = false;
    if (!disk_path.empty()) {
        int n = noware::livehw::ParsePhysicalDrivePath(disk_path);
        if (n < 0) { *err = "--disk must look like \\\\.\\PhysicalDrive1 (see list-disks)"; return false; }
        noware::livehw::PhysicalDiskInfo info;
        if (!noware::livehw::ProbePhysicalDisk(n, &info, err)) return false;
        *is_system = info.is_system_disk || info.is_boot_disk;
        char buf[512];
        std::snprintf(buf, sizeof buf, "%s bus=%s%s %.1f GiB sector=%u serial=%s",
                      info.model.c_str(), info.bus.c_str(),
                      info.removable ? " removable" : "",
                      info.size_bytes / 1073741824.0, info.sector_size,
                      info.serial.c_str());
        *detail = buf;
        return true;
    }
    auto probe = noware::blk::OpenDisk(image_path, true, noware::blk::DiskFormat::Auto, err);
    if (!probe) return false;
    char buf[256];
    std::snprintf(buf, sizeof buf, "format=%s subtype=%s %.1f GiB sector=%u",
                  noware::blk::FormatName(probe->Info().format),
                  probe->Info().subtype.c_str(),
                  probe->SizeBytes() / 1073741824.0, probe->SectorSize());
    *detail = buf;
    return true;
}

static bool IsIsoPath(const std::wstring& p) {
    std::wstring low = p;
    for (auto& c : low) if (c >= L'A' && c <= L'Z') c = (wchar_t)(c + 32);
    return low.size() > 4 && low.substr(low.size() - 4) == L".iso";
}

static bool RunOneLiveTest(const LiveTestOptions& o,
                           noware::livehw::HardwareProfile profile,
                           noware::livehw::LiveTestReport* report_out,
                           FILE* out) {
    using namespace noware::livehw;
    LiveTestReport& report = *report_out;
    report = LiveTestReport{};
    report.profile = profile;
    std::wstring target = o.disk_path.empty() ? o.image_path : o.disk_path;
    std::wstring target2 = o.disk2_path.empty() ? o.image2_path : o.disk2_path;
    report.target = WideToUtf8Cli(target);
    report.target_kind = o.disk_path.empty() ? "image" : "physical-disk";
    if (!target2.empty()) report.second_target = WideToUtf8Cli(target2);

    std::string probe_err;
    if (!ProbeTarget(o.disk_path, o.image_path, &report.target_detail,
                     &report.target_is_system_disk, &probe_err)) {
        std::fprintf(stderr, "live-test: cannot probe target: %s\n", probe_err.c_str());
        report.verdict = Verdict::StartFailed;
        report.warnings.push_back(probe_err);
        report.recommendations = RecommendationsFor(report.verdict, report.errors);
        return false;
    }
    if (report.target_is_system_disk)
        report.warnings.push_back(
            "Target is the running system/boot disk: opened read-only and never written, "
            "but the host OS keeps writing during the test so the snapshot can be "
            "inconsistent; prefer a USB/offline disk for a trustworthy verdict.");
    if (!target2.empty()) {
        if (!ProbeTarget(o.disk2_path, o.image2_path, &report.second_target_detail,
                         &report.second_target_is_system_disk, &probe_err)) {
            std::fprintf(stderr, "live-test: cannot probe second target: %s\n", probe_err.c_str());
            report.verdict = Verdict::StartFailed;
            report.warnings.push_back("second target: " + probe_err);
            report.recommendations = RecommendationsFor(report.verdict, report.errors);
            return false;
        }
        if (report.second_target_is_system_disk)
            report.warnings.push_back(
                "Second target is the running system/boot disk (read-only + CoW, "
                "snapshot may be inconsistent).");
    }

    FaultScenario fault = FaultScenario::None;
    const FaultInfo* fault_info = nullptr;
    if (!o.fault_name.empty()) {
        if (!ParseFault(o.fault_name, &fault) || fault == FaultScenario::None) {
            std::fprintf(stderr, "live-test: unknown --fault '%s'\n%s",
                         o.fault_name.c_str(), FaultHelpText().c_str());
            report.verdict = Verdict::StartFailed;
            return false;
        }
        fault_info = FindFault(fault);
        report.fault_scenario = fault_info->cli_name;
        report.fault_expected = fault_info->expected_text;
        report.fault_unsupported = !fault_info->supported;
        if (!fault_info->supported) {
            report.fault_detail = std::string("unsupported: ") + fault_info->unsupported_reason;
            std::fprintf(stderr, "live-test: --fault %s is unsupported: %s\n",
                         fault_info->cli_name, fault_info->unsupported_reason);
            report.verdict = Verdict::StartFailed;
            report.warnings.push_back(report.fault_detail);
            report.recommendations = RecommendationsFor(report.verdict, report.errors);
            return false;
        }
        bool is_config_fault = fault == FaultScenario::LowRam ||
                               fault == FaultScenario::SingleVcpu ||
                               fault == FaultScenario::RtcSkew;
        if (!is_config_fault) {
            if (IsIsoPath(target)) {
                report.fault_detail = "block fault needs a disk/image target, not ISO boot media";
                std::fprintf(stderr, "live-test: %s\n", report.fault_detail.c_str());
                report.verdict = Verdict::StartFailed;
                return false;
            }
            std::string ferr;
            auto base = noware::blk::OpenDisk(target, true, noware::blk::DiskFormat::Auto, &ferr);
            auto overlay = base ? noware::blk::OpenCowOverlay(std::move(base), L"", 65536, &ferr)
                                : nullptr;
            if (!overlay) {
                report.fault_detail = "fault pre-check could not open target read-only: " + ferr;
                std::fprintf(stderr, "live-test: %s\n", report.fault_detail.c_str());
                report.verdict = Verdict::StartFailed;
                return false;
            }
            FaultResult fr = ApplyFaultToOverlay(*overlay, fault);
            report.fault_detail = fr.detail;
            if (!fr.applied) {
                std::fprintf(stderr, "live-test: --fault %s could not be applied: %s\n",
                             fault_info->cli_name, fr.detail.c_str());
                report.verdict = Verdict::StartFailed;
                report.warnings.push_back(fr.detail);
                report.recommendations = RecommendationsFor(report.verdict, report.errors);
                return false;
            }
        }
    }

    BmpImage golden;
    bool have_golden = false;
    if (!o.golden_path.empty()) {
        std::string gerr;
        if (!LoadBmp(WideToUtf8Cli(o.golden_path), &golden, &gerr)) {
            std::fprintf(stderr, "live-test: --golden: %s\n", gerr.c_str());
            report.verdict = Verdict::StartFailed;
            return false;
        }
        have_golden = true;
        report.golden_path = WideToUtf8Cli(o.golden_path);
        report.golden_threshold_percent = o.golden_threshold;
    }
    BaselineReport baseline;
    bool have_baseline = false;
    if (!o.baseline_path.empty()) {
        std::string berr;
        if (!LoadBaselineFile(WideToUtf8Cli(o.baseline_path), &baseline, &berr)) {
            std::fprintf(stderr, "live-test: --baseline: %s\n", berr.c_str());
            report.verdict = Verdict::StartFailed;
            return false;
        }
        have_baseline = true;
        report.baseline_path = WideToUtf8Cli(o.baseline_path);
    }

    std::wstring keep_overlay = o.keep_overlay;
    if (!o.extract_dir.empty() && keep_overlay.empty() && !IsIsoPath(target)) {
        keep_overlay = o.extract_dir + L"\\live-test-overlay.nwdiff";
        report.warnings.push_back(
            "--extract-logs without --keep-overlay: overlay auto-kept at " +
            WideToUtf8Cli(keep_overlay) + " so guest-written logs can be read");
    }

    noware::VmConfig cfg{};
    cfg.name = L"Live Hardware Boot Test";
    cfg.memory_mb = o.mem_mb ? o.mem_mb : 2048;
    cfg.vcpus = o.vcpus ? o.vcpus : 2;
    auto add_disk = [&](const std::wstring& path, const std::wstring& cow) {
        noware::DiskAttachment da{};
        da.path = path;
        da.read_only = true;
        da.use_cow_overlay = true;
        da.cow_path = cow;
        cfg.disks.push_back(da);
    };
    if (IsIsoPath(target) && o.disk_path.empty()) {
        cfg.iso_path = target;
    } else {
        add_disk(target, keep_overlay);
    }
    if (!target2.empty()) {
        std::wstring cow2 = keep_overlay.empty() ? L"" : keep_overlay + L".disk2";
        add_disk(target2, cow2);
    }
    cfg.secure_boot_mode = o.secure_boot_mode;
    cfg.secure_boot_store_path = o.sb_store_path;
    AppliedProfile applied = ApplyProfile(cfg, profile, /*force_cow=*/true);
    if (fault != FaultScenario::None) {
        FaultResult fr = ApplyFaultToConfig(cfg, fault);
        if (fr.applied) report.fault_detail = fr.detail;
        cfg.live_fault = fault_info->cli_name;
    }
    report.actual_devices = applied.actual_devices;
    if (!target2.empty()) {
        std::string bus2 = cfg.disks.size() > 1 ? cfg.disks[1].bus : "ide";
        report.actual_devices.push_back(
            "storage2: " + bus2 + " (second " +
            (bus2 == "ahci" ? std::string("AHCI port") :
             bus2 == "nvme" ? std::string("NVMe controller") :
             std::string("IDE slot")) +
            "), read-only base + CoW overlay (multi-disk target)");
    }
    report.profile_gaps = applied.gaps;
    report.memory_mb = cfg.memory_mb;
    report.vcpus = cfg.vcpus;
    report.overlay_mode = keep_overlay.empty()
        ? "ephemeral-ram"
        : "kept-file:" + WideToUtf8Cli(keep_overlay);


    // ---- v2.6.1 firmware paths: Secure Boot gate / legacy BIOS ----
    {
        using namespace noware::fwboot;
        bool is_bios = profile == HardwareProfile::LegacyBios;
        SecureBootMode sb_mode = SecureBootMode::Off;
        ParseSecureBootMode(cfg.secure_boot_mode.empty() ? "off"
                                                         : cfg.secure_boot_mode,
                            &sb_mode);
        report.secure_boot_mode = is_bios ? "not-applicable (legacy BIOS)"
                                          : SecureBootModeName(sb_mode);

        auto open_overlay_view = [&]() {
            std::string xerr;
            auto base = noware::blk::OpenDisk(target, true,
                                              noware::blk::DiskFormat::Auto, &xerr);
            if (!base) return std::unique_ptr<noware::blk::IBlockDevice>();
            auto view = noware::blk::OpenCowOverlay(std::move(base),
                                                    keep_overlay, 65536, &xerr);
            return view;
        };
        auto finish_early = [&](Verdict v) {
            report.verdict = v;
            report.recommendations = RecommendationsFor(v, report.errors);
            if (fault_info)
                report.fault_matches_expected = FaultVerdictMatches(fault, v);
            std::fprintf(out, "\n=== Live Hardware Boot Test verdict: %s [%s, exit %d] ===\n",
                         VerdictDisplay(v), VerdictName(v), VerdictExitCode(v));
            if (o.bare_metal)
                std::fprintf(out, "%s\n", BareMetalVerdictText(report).c_str());
            for (const auto& e : report.errors)
                std::fprintf(out, "Error: %s %s\n", e.code.c_str(), e.name.c_str());
            for (const auto& rec : report.recommendations)
                std::fprintf(out, "Next fix: %s\n", rec.c_str());
            std::fflush(out);
            return true;
        };

        if (is_bios) {
            auto view = open_overlay_view();
            if (!view) {
                report.warnings.push_back("legacy BIOS: cannot open target read-only + overlay");
                return finish_early(Verdict::StartFailed);
            }
            uint64_t writes_before = noware::blk::CowOverlayWriteCount();
            uint64_t bytes_before = noware::blk::CowOverlayWriteBytes();
            auto t0 = std::chrono::steady_clock::now();
            BiosBootResult br = RunLegacyBiosBoot(*view, IsIsoPath(target));
            report.duration_seconds = std::chrono::duration<double>(
                std::chrono::steady_clock::now() - t0).count();
            report.bios_detail = br.detail;
            report.bios_vga_text = br.vga_text;
            report.serial_tail = br.serial;
            report.overlay_writes =
                noware::blk::CowOverlayWriteCount() - writes_before;
            report.overlay_write_bytes =
                noware::blk::CowOverlayWriteBytes() - bytes_before;
            report.furthest_stage = br.started ? BootStage::Bootloader
                                               : BootStage::Firmware;
            report.timeline.push_back({0.0, BootStage::Firmware,
                                       "legacy BIOS/CSM boot (soft-x86 real-mode)"});
            if (br.started)
                report.timeline.push_back({report.duration_seconds,
                                           BootStage::Bootloader, br.detail});
            std::fprintf(out, "Legacy BIOS boot: %s\n", br.detail.c_str());
            if (!br.vga_text.empty())
                std::fprintf(out, "BIOS VGA text:\n%s\n", br.vga_text.c_str());
            if (!br.serial.empty())
                std::fprintf(out, "BIOS COM1 output:\n%s\n", br.serial.c_str());
            // Classify any text the boot code printed.
            std::string all_text = br.vga_text + "\n" + br.serial;
            report.errors = ScanTextForErrors(all_text);
            if (!br.started) return finish_early(Verdict::NoBootableDevice);
            for (auto& e : report.errors)
                if (IsDefinitiveError(e.verdict)) return finish_early(e.verdict);
            if (br.unsupported_opcode || br.reboot_loop)
                return finish_early(Verdict::HungBlack);
            if (!br.vga_text.empty() || !br.serial.empty() || br.disk_reads > 0)
                return finish_early(Verdict::PassProgressed);
            return finish_early(Verdict::HungBlack);
        }

        if (sb_mode != SecureBootMode::Off) {
            SecureBootStore store;
            store.mode = sb_mode;
            if (!o.sb_store_path.empty()) {
                std::string serr;
                if (!store.LoadFromFile(WideToUtf8Cli(o.sb_store_path), &serr)) {
                    // Missing store = empty store (enforce refuses
                    // unenrolled); say so instead of failing the run.
                    report.warnings.push_back(
                        "Secure Boot store not loaded (" + serr +
                        "); using empty db/dbx");
                } else {
                    store.mode = sb_mode; // CLI flag wins over store file
                }
            }
            if (!o.sb_enroll_efi.empty()) {
                std::ifstream f(o.sb_enroll_efi.c_str(), std::ios::binary);
                std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)),
                                           std::istreambuf_iterator<char>());
                if (bytes.empty() || !store.EnrollImage(bytes)) {
                    report.warnings.push_back(
                        "--sb-enroll-efi: cannot read/enroll " +
                        WideToUtf8Cli(o.sb_enroll_efi));
                } else {
                    report.warnings.push_back(
                        "--sb-enroll-efi enrolled sha256 " + Sha256Hex(bytes));
                }
            }
            auto view = open_overlay_view();
            if (!view) {
                report.warnings.push_back(
                    "Secure Boot gate: cannot open target read-only; gate skipped");
            } else {
                if (o.sb_enroll_target ||
                    fault == FaultScenario::SecureBootRevokedShim) {
                    for (auto& img : ScanEspBootImages(*view)) {
                        if (!img.primary) continue;
                        if (o.sb_enroll_target) {
                            store.EnrollImage(img.bytes);
                            report.warnings.push_back(
                                "--sb-enroll-target (trust-on-first-use): enrolled " +
                                img.path + " sha256 " + Sha256Hex(img.bytes));
                        }
                        if (fault == FaultScenario::SecureBootRevokedShim) {
                            store.EnrollImage(img.bytes, /*revoked=*/true);
                            report.fault_detail =
                                "secure-boot-revoked-shim: " + img.path +
                                " sha256 " + Sha256Hex(img.bytes) +
                                " added to dbx at the gate (base/overlay untouched)";
                        }
                    }
                }
                if (!o.sb_store_path.empty() &&
                    (o.sb_enroll_target || !o.sb_enroll_efi.empty())) {
                    std::string serr;
                    if (!store.SaveToFile(WideToUtf8Cli(o.sb_store_path), &serr))
                        report.warnings.push_back("Secure Boot store save failed: " + serr);
                }
                auto gate = EvaluateEspSecureBoot(
                    *view, store,
                    [](const std::string& name, const std::vector<uint8_t>& img) {
                        return HostTrustVerifyImageBytes(name, img);
                    });
                for (auto& d : gate.decisions)
                    report.secure_boot_decisions.push_back(
                        std::string(d.allowed ? "ALLOW " : "REFUSE ") + d.reason);
                if (!gate.evaluated)
                    report.secure_boot_decisions.push_back(gate.detail);
                std::fprintf(out, "Secure Boot gate (%s): %s\n",
                             SecureBootModeName(sb_mode), gate.detail.c_str());
                for (auto& line : report.secure_boot_decisions)
                    std::fprintf(out, "  %s\n", line.c_str());
                if (gate.refused) {
                    report.furthest_stage = BootStage::Firmware;
                    report.timeline.push_back(
                        {0.0, BootStage::Firmware,
                         "Secure Boot gate refused the primary boot image"});
                    ErrorSignature sig;
                    sig.code = "SECURE-BOOT";
                    sig.name = "Secure Boot violation";
                    sig.evidence = gate.detail;
                    sig.verdict = Verdict::SecureBootViolation;
                    sig.recommendation =
                        "Enroll the boot image hash (noware-cli secure-boot "
                        "enroll), use a signed bootloader, or re-run with "
                        "--secure-boot setup/off.";
                    report.errors.push_back(sig);
                    return finish_early(Verdict::SecureBootViolation);
                }
            }
        }
    }

    std::fprintf(out, "Live Hardware Boot Test: %s\n", SpecFor(profile).plain_language.c_str());
    std::fprintf(out, "Target: %s (%s)\n", report.target.c_str(), report.target_detail.c_str());
    if (!target2.empty())
        std::fprintf(out, "Second target: %s (%s)\n", report.second_target.c_str(),
                     report.second_target_detail.c_str());
    std::fprintf(out, "Profile: %s | %llu MB | %u vCPU | up to %d s\n",
                 ProfileDisplayName(profile),
                 (unsigned long long)cfg.memory_mb, cfg.vcpus, o.seconds);
    if (fault_info)
        std::fprintf(out, "Fault: %s — %s (expected: %s)\n", fault_info->cli_name,
                     report.fault_detail.c_str(), report.fault_expected.c_str());
    std::fprintf(out, "Safety: real target(s) opened READ-ONLY; guest writes and any fault "
                      "go to %s overlay. There is no option to write the real disk.\n",
                 report.overlay_mode.c_str());
    for (const auto& w : report.warnings) std::fprintf(out, "WARNING: %s\n", w.c_str());
    for (const auto& g : report.profile_gaps) std::fprintf(out, "Gap: %s\n", g.c_str());
    std::fflush(out);

    uint64_t cow_writes_before = noware::blk::CowOverlayWriteCount();
    uint64_t cow_bytes_before = noware::blk::CowOverlayWriteBytes();

    noware::vmm::VmMachine vm(cfg);
    std::mutex serial_mtx;
    std::string serial_pending;
    bool echo_serial = !o.quiet_serial && !o.json_stdout;
    vm.SetSerialOutputCallback([&](char ch) {
        if (echo_serial) { std::putchar(ch); std::fflush(stdout); }
        std::lock_guard<std::mutex> lk(serial_mtx);
        serial_pending.push_back(ch);
    });
    std::string err;
    auto t0 = std::chrono::steady_clock::now();
    if (!vm.Start(&err)) {
        std::fprintf(stderr, "\nlive-test: VM start failed: %s\n", err.c_str());
        report.verdict = Verdict::StartFailed;
        report.warnings.push_back("VM start failed: " + err);
        report.recommendations = RecommendationsFor(report.verdict, report.errors);
        if (fault_info) report.fault_matches_expected =
            FaultVerdictMatches(fault, report.verdict);
        return true;
    }

    BootClassifier classifier(/*stall_seconds=*/20.0);
    bool timed_out = false;
    double elapsed = 0.0;
    while (true) {
        Sleep(500);
        elapsed = std::chrono::duration<double>(
                      std::chrono::steady_clock::now() - t0).count();
        Observation obs;
        obs.t_seconds = elapsed;
        {
            std::lock_guard<std::mutex> lk(serial_mtx);
            obs.serial_chunk = serial_pending;
            serial_pending.clear();
        }
        noware::gpu::DisplaySurface surf{};
        if (vm.Display().Snapshot(surf, 0) && !surf.bgra_pixels.empty()) {
            obs.has_frame = true;
            obs.frame = AnalyzeFramebuffer(surf.bgra_pixels.data(), surf.width, surf.height);
        }
        auto tel = vm.GetTelemetry();
        obs.disk_reads = tel.disk_reads;
        obs.disk_writes = tel.disk_writes;
        obs.vm_exits = tel.vm_exits_total;
        classifier.Observe(obs);
        if (classifier.DefinitiveErrorSeen()) break;
        if (classifier.Stalled(elapsed) && elapsed > 25.0) break;
        if (elapsed >= o.seconds) { timed_out = true; break; }
    }

    {
        noware::gpu::DisplaySurface surf{};
        if (vm.Display().Snapshot(surf, 0) && !surf.bgra_pixels.empty()) {
            std::wstring verdict_shot = o.screenshot_path;
            if (verdict_shot.empty() && !o.report_dir.empty())
                verdict_shot = o.report_dir + L"\\live-test-verdict.bmp";
            if (!verdict_shot.empty()) {
                std::string serr;
                if (noware::v13::SaveFramebufferScreenshotBmp(
                        verdict_shot, surf.bgra_pixels.data(), surf.width, surf.height,
                        false, &serr))
                    report.screenshots.push_back(WideToUtf8Cli(verdict_shot));
                else
                    report.warnings.push_back("screenshot failed: " + serr);
            }
            if (have_golden) {
                std::wstring diff_path = o.report_dir.empty()
                    ? (o.screenshot_path.empty() ? std::wstring(L"live-test-golden-diff.bmp")
                                                 : o.screenshot_path + L".diff.bmp")
                    : o.report_dir + L"\\live-test-golden-diff.bmp";
                GoldenResult gr = CompareGolden(surf.bgra_pixels.data(), surf.width,
                                                surf.height, golden,
                                                WideToUtf8Cli(diff_path));
                report.golden_diff_percent = gr.diff_percent;
                report.golden_exceeded = gr.compared &&
                    gr.diff_percent > o.golden_threshold;
                report.golden_diff_bmp = WideToUtf8Cli(diff_path);
                report.warnings.push_back("golden screenshot: " + gr.detail);
            }
        } else {
            report.warnings.push_back("no framebuffer pixels captured for screenshot/golden diff");
            if (have_golden) { report.golden_diff_percent = 100.0; report.golden_exceeded = true; }
        }
    }
    vm.Stop();

    report.duration_seconds = elapsed;
    report.timeline = classifier.Timeline();
    report.errors = classifier.Errors();
    report.furthest_stage = classifier.FurthestStage();
    report.serial_tail = classifier.SerialTail();
    report.verdict = classifier.Finalize(timed_out, elapsed);
    report.overlay_writes = noware::blk::CowOverlayWriteCount() - cow_writes_before;
    report.overlay_write_bytes = noware::blk::CowOverlayWriteBytes() - cow_bytes_before;
    report.recommendations = RecommendationsFor(report.verdict, report.errors);
    if (fault_info)
        report.fault_matches_expected = FaultVerdictMatches(fault, report.verdict);

    if (have_baseline) {
        RegressionResult rr = CompareBaseline(report, baseline, o.max_slowdown);
        report.baseline_regression = rr.regression;
        report.baseline_lines = rr.lines;
        report.baseline_lines.push_back(rr.detail);
    }

    if (!o.extract_dir.empty()) {
        std::string xerr;
        auto base = noware::blk::OpenDisk(target, true, noware::blk::DiskFormat::Auto, &xerr);
        std::unique_ptr<noware::blk::IBlockDevice> view;
        if (base && !keep_overlay.empty())
            view = noware::blk::OpenCowOverlay(std::move(base), keep_overlay, 65536, &xerr);
        else
            view = std::move(base);
        if (!view) {
            report.extracted_logs.push_back("extraction could not reopen target read-only: " + xerr);
        } else {
            ExtractResult xr = ExtractLogs(*view, WideToUtf8Cli(o.extract_dir));
            for (auto& e : xr.entries) {
                if (e.extracted)
                    report.extracted_logs.push_back(
                        e.guest_path + " -> " + e.host_path + " (" +
                        std::to_string(e.size_bytes) + " bytes)");
                else
                    report.extracted_logs.push_back(e.guest_path + ": " + e.note);
            }
            for (auto& n : xr.notes) report.extracted_logs.push_back("note: " + n);
        }
    }

    std::fprintf(out, "\n\n=== Live Hardware Boot Test verdict: %s [%s, exit %d] ===\n",
                 VerdictDisplay(report.verdict), VerdictName(report.verdict),
                 VerdictExitCode(report.verdict));
    std::fprintf(out, "Furthest stage: %s | overlay absorbed %llu guest write(s)\n",
                 StageName(report.furthest_stage),
                 (unsigned long long)report.overlay_writes);
    if (o.bare_metal)
        std::fprintf(out, "%s\n", noware::livehw::BareMetalVerdictText(report).c_str());
    if (fault_info)
        std::fprintf(out, "Fault %s: expected %s — actual %s (%s)\n",
                     fault_info->cli_name, report.fault_expected.c_str(),
                     VerdictName(report.verdict),
                     report.fault_matches_expected ? "matches" : "DOES NOT MATCH");
    if (report.golden_diff_percent >= 0)
        std::fprintf(out, "Golden diff: %.3f%% (threshold %.3f%%)%s\n",
                     report.golden_diff_percent, o.golden_threshold,
                     report.golden_exceeded ? " EXCEEDED" : "");
    if (have_baseline)
        std::fprintf(out, "Baseline: %s\n",
                     report.baseline_regression ? "REGRESSION" : "within threshold");
    for (const auto& e : report.errors)
        std::fprintf(out, "Error: %s %s\n", e.code.c_str(), e.name.c_str());
    for (const auto& r : report.recommendations)
        std::fprintf(out, "Next fix: %s\n", r.c_str());
    std::fflush(out);
    return true;
}

static int CmdLiveTest(int argc, wchar_t** argv, bool bare_metal = false) {
    using namespace noware::livehw;
    LiveTestOptions o;
    o.bare_metal = bare_metal;
    HardwareProfile profile = HardwareProfile::StrictBareMetal;
    std::string profiles_csv;
    for (int i = 2; i < argc; ++i) {
        std::wstring a = argv[i];
        auto next = [&]() -> std::wstring { return (i + 1 < argc) ? argv[++i] : L""; };
        if (a == L"--disk") o.disk_path = next();
        else if (a == L"--image") o.image_path = next();
        else if (a == L"--disk2") o.disk2_path = next();
        else if (a == L"--image2") o.image2_path = next();
        else if (a == L"--profile") {
            std::string p = WideToUtf8Cli(next());
            if (!ParseProfile(p, &profile)) {
                std::fprintf(stderr, "live-test: unknown --profile '%s' (strict|mirror|uefi|bios|win11|winpe|linux)\n", p.c_str());
                return 2;
            }
        }
        else if (a == L"--profiles") profiles_csv = WideToUtf8Cli(next());
        else if (a == L"--seconds") o.seconds = _wtoi(next().c_str());
        else if (a == L"--mem") o.mem_mb = (uint64_t)_wtoi(next().c_str());
        else if (a == L"--vcpus") o.vcpus = (uint32_t)_wtoi(next().c_str());
        else if (a == L"--report") o.report_dir = next();
        else if (a == L"--screenshot") o.screenshot_path = next();
        else if (a == L"--keep-overlay") o.keep_overlay = next();
        else if (a == L"--fail-on") o.fail_on_csv = WideToUtf8Cli(next());
        else if (a == L"--fault") o.fault_name = WideToUtf8Cli(next());
        else if (a == L"--golden") o.golden_path = next();
        else if (a == L"--golden-threshold") o.golden_threshold = _wtof(next().c_str());
        else if (a == L"--baseline") o.baseline_path = next();
        else if (a == L"--max-slowdown") {
            std::string v = WideToUtf8Cli(next());
            if (!v.empty() && v.back() == '%') v.pop_back();
            o.max_slowdown = std::atof(v.c_str());
        }
        else if (a == L"--extract-logs") o.extract_dir = next();
        else if (a == L"--json-stdout") o.json_stdout = true;
        else if (a == L"--quiet-serial") o.quiet_serial = true;
        else if (a == L"--junit") o.junit_path = next();
        else if (a == L"--secure-boot") {
            o.secure_boot_mode = WideToUtf8Cli(next());
            noware::fwboot::SecureBootMode m;
            if (!noware::fwboot::ParseSecureBootMode(o.secure_boot_mode, &m)) {
                std::fprintf(stderr, "live-test: --secure-boot must be enforce|off|setup\n");
                return 2;
            }
        }
        else if (a == L"--sb-store") o.sb_store_path = next();
        else if (a == L"--sb-enroll-efi") o.sb_enroll_efi = next();
        else if (a == L"--sb-enroll-target") o.sb_enroll_target = true;
        else if (a == L"--help" || a == L"-h") {
            std::printf("%s", FaultHelpText().c_str());
            return 0;
        }
        else {
            std::fprintf(stderr, "live-test: unknown option %ls\n", a.c_str());
            return 2;
        }
    }
    if (o.disk_path.empty() == o.image_path.empty()) {
        std::fprintf(stderr,
            "live-test: give exactly one of --disk \\\\.\\PhysicalDriveN or --image PATH\n"
            "  noware-cli list-disks   (see physical disks)\n");
        return 2;
    }
    if (!o.disk2_path.empty() && !o.image2_path.empty()) {
        std::fprintf(stderr, "live-test: give only one of --disk2 / --image2\n");
        return 2;
    }
    if (o.seconds < 5) o.seconds = 5;
    if (o.seconds > 3600) o.seconds = 3600;
    bool fail_on_ok = true;
    auto fail_on = ParseFailOn(o.fail_on_csv, &fail_on_ok);
    if (!fail_on_ok) {
        std::fprintf(stderr, "live-test: unknown verdict in --fail-on '%s'\n", o.fail_on_csv.c_str());
        return 2;
    }
    std::vector<HardwareProfile> profiles;
    if (!profiles_csv.empty()) {
        std::string bad;
        if (!ParseProfilesCsv(profiles_csv, &profiles, &bad)) {
            std::fprintf(stderr, "live-test: unknown profile in --profiles: '%s'\n", bad.c_str());
            return 2;
        }
    } else {
        profiles = {profile};
    }
    bool matrix = profiles.size() > 1;
    FILE* out = o.json_stdout ? stderr : stdout;

    std::vector<LiveTestReport> reports;
    for (auto prof : profiles) {
        LiveTestOptions run = o;
        if (matrix) {
            std::wstring suffix = L"-" + Utf8ToWideCli(ProfileCliName(prof));
            if (!run.report_dir.empty()) run.report_dir += L"\\" + Utf8ToWideCli(ProfileCliName(prof));
            if (!run.screenshot_path.empty()) run.screenshot_path += suffix + L".bmp";
            if (!run.keep_overlay.empty()) run.keep_overlay += suffix;
            if (!run.extract_dir.empty()) run.extract_dir += L"\\" + Utf8ToWideCli(ProfileCliName(prof));
            std::fprintf(out, "\n===== A/B matrix run: %s =====\n", ProfileDisplayName(prof));
        }
        LiveTestReport report;
        RunOneLiveTest(run, prof, &report, out);
        if (!run.report_dir.empty()) {
            std::string werr;
            if (WriteReportFiles(WideToUtf8Cli(run.report_dir), report, &werr))
                std::fprintf(out, "Report: %ls\\live-test-report.json + .txt\n",
                             run.report_dir.c_str());
            else
                std::fprintf(stderr, "live-test: report write failed: %s\n", werr.c_str());
        }
        reports.push_back(report);
    }

    if (matrix) {
        std::fprintf(out, "\n=== A/B profile matrix summary ===\n%s\n",
                     MatrixSummary(reports).c_str());
        if (!o.report_dir.empty()) {
            std::string werr;
            if (WriteMatrixReportFiles(WideToUtf8Cli(o.report_dir), reports, &werr))
                std::fprintf(out, "Matrix report: %ls\\live-test-matrix.json + .txt\n",
                             o.report_dir.c_str());
            else
                std::fprintf(stderr, "live-test: matrix report write failed: %s\n", werr.c_str());
        }
    }
    if (!o.junit_path.empty()) {
        std::string werr;
        if (!WriteTextFile(WideToUtf8Cli(o.junit_path), ReportsToJUnit(reports, fail_on), &werr))
            std::fprintf(stderr, "live-test: junit write failed: %s\n", werr.c_str());
    }
    if (o.json_stdout) {
        std::string json = matrix ? MatrixReportToJson(reports)
                                  : ReportToJson(reports[0]);
        std::fwrite(json.data(), 1, json.size(), stdout);
        std::fflush(stdout);
    }
    for (auto& r : reports) {
        if (ShouldFail(r.verdict, fail_on))
            return VerdictExitCode(r.verdict) == 0 ? 1 : VerdictExitCode(r.verdict);
    }
    for (auto& r : reports)
        if (r.golden_exceeded || r.baseline_regression) return 19;
    return 0;
}


// ---- Secure Boot store management (v2.6.1) ------------------------------
// Beginner commands over the hash db/dbx store file used by the live-test
// Secure Boot gate. Enrolling a hash is trust-on-first-use: only enroll
// boot images you trust.
static int CmdSecureBoot(int argc, wchar_t** argv) {
    using namespace noware::fwboot;
    if (argc < 3) {
        std::printf("Usage: noware-cli secure-boot show|enroll|revoke|clear|mode|"
                    "preset|nvram --store FILE [--efi PATH | --hash SHA256 | "
                    "--cert CA.der] [--mode enforce|off|setup] "
                    "[preset microsoft] [nvram --out vars.bin "
                    "[--ovmf-code OVMF_CODE.fd]]\n");
        return 2;
    }
    std::wstring action = argv[2];
    std::wstring store_path, efi_path, cert_path, out_path, ovmf_code;
    std::string hash, mode_name, preset_name;
    for (int i = 3; i < argc; ++i) {
        std::wstring a = argv[i];
        auto next = [&]() -> std::wstring { return (i + 1 < argc) ? argv[++i] : L""; };
        if (a == L"--store") store_path = next();
        else if (a == L"--efi") efi_path = next();
        else if (a == L"--hash") hash = WideToUtf8Cli(next());
        else if (a == L"--mode") mode_name = WideToUtf8Cli(next());
        else if (a == L"--cert") cert_path = next();
        else if (a == L"--out") out_path = next();
        else if (a == L"--ovmf-code") ovmf_code = next();
        else if (a == L"microsoft") preset_name = "microsoft";
        else {
            std::fprintf(stderr, "secure-boot: unknown option %ls\n", a.c_str());
            return 2;
        }
    }
    if (store_path.empty()) {
        std::fprintf(stderr, "secure-boot: --store FILE is required\n");
        return 2;
    }
    SecureBootStore store;
    std::string err;
    bool existed = store.LoadFromFile(WideToUtf8Cli(store_path), &err);
    if (!existed && action == L"show") {
        std::printf("Secure Boot store %ls: does not exist yet (empty db/dbx, "
                    "mode enforce). Enroll a boot image to create it:\n"
                    "  noware-cli secure-boot enroll --store %ls --efi bootx64.efi\n",
                    store_path.c_str(), store_path.c_str());
        return 0;
    }
    auto save = [&]() {
        std::string serr;
        if (!store.SaveToFile(WideToUtf8Cli(store_path), &serr)) {
            std::fprintf(stderr, "secure-boot: %s\n", serr.c_str());
            return false;
        }
        return true;
    };
    if (action == L"show") {
        std::printf("Secure Boot store %ls\n  mode: %s\n  db (%zu enrolled):\n",
                    store_path.c_str(), SecureBootModeName(store.mode),
                    store.db_hashes.size());
        for (auto& h : store.db_hashes) std::printf("    %s\n", h.c_str());
        std::printf("  dbx (%zu revoked):\n", store.dbx_hashes.size());
        for (auto& h : store.dbx_hashes) std::printf("    %s\n", h.c_str());
        std::printf("  db certificates (%zu enrolled):\n", store.db_certs.size());
        for (auto& c : store.db_certs) {
            auto info = ParseX509(c);
            std::printf("    %s (%s, sha256 %s)\n", info.subject_cn.c_str(),
                        info.key_alg.c_str(), info.sha256.c_str());
        }
        std::printf("  dbx certificate fingerprints (%zu revoked):\n",
                    store.dbx_cert_sha256.size());
        for (auto& h : store.dbx_cert_sha256) std::printf("    %s\n", h.c_str());
        std::printf("  preset anchors (%zu):\n", store.preset_anchors.size());
        for (auto& a : store.preset_anchors)
            std::printf("    %s (sha1 %s, %s)\n", a.name.c_str(),
                        a.sha1.c_str(), a.role.c_str());
        std::printf("X.509/Authenticode chains verify in the portable core; "
                    "preset anchors are fingerprint-only (anchor cert must "
                    "be present in the image signature). Windows hosts also "
                    "allow WinVerifyTrust-trusted images at the gate.\n");
        return 0;
    }
    if (action == L"preset") {
        if (preset_name != "microsoft") {
            std::fprintf(stderr, "secure-boot: only 'preset microsoft' is "
                                 "available\n");
            return 2;
        }
        int added = store.ApplyMicrosoftPreset();
        if (!save()) return 1;
        std::printf("Microsoft preset applied to %ls: %d anchor(s) added, "
                    "%zu total (fingerprint-only; no cert bytes bundled).\n",
                    store_path.c_str(), added, store.preset_anchors.size());
        for (auto& a : store.preset_anchors)
            std::printf("  %s (sha1 %s)\n", a.name.c_str(), a.sha1.c_str());
        return 0;
    }
    if (action == L"nvram") {
        if (out_path.empty()) {
            std::fprintf(stderr, "secure-boot nvram: --out vars.bin is "
                                 "required\n");
            return 2;
        }
        auto vars = BuildOvmfVars(store);
        std::ofstream f(out_path.c_str(), std::ios::binary);
        if (!f) {
            std::fprintf(stderr, "secure-boot nvram: cannot write %ls\n",
                         out_path.c_str());
            return 1;
        }
        f.write((const char*)vars.data(), (std::streamsize)vars.size());
        f.close();
        std::printf("OVMF vars written: %ls (%zu bytes; SecureBoot=%d, "
                    "db certs=%zu, db hashes=%zu, dbx entries=%zu)\n",
                    out_path.c_str(), vars.size(),
                    store.mode == SecureBootMode::Enforce ? 1 : 0,
                    store.db_certs.size(), store.db_hashes.size(),
                    store.dbx_hashes.size() + store.dbx_cert_sha256.size());
        std::printf("QEMU/OVMF launch args: %s\n",
                    OvmfLaunchArgs(
                        ovmf_code.empty() ? "OVMF_CODE.fd"
                                          : WideToUtf8Cli(ovmf_code),
                        WideToUtf8Cli(out_path),
                        store.mode == SecureBootMode::Enforce).c_str());
        std::printf("Note: preset anchors are fingerprint-only records in "
                    "the sidecar; OVMF itself needs the real Microsoft "
                    "certificates in db to enforce them in-firmware.\n");
        return 0;
    }
    if (action == L"enroll" || action == L"revoke") {
        bool revoked = action == L"revoke";
        if (!cert_path.empty()) {
            std::ifstream f(cert_path.c_str(), std::ios::binary);
            std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)),
                                       std::istreambuf_iterator<char>());
            std::vector<uint8_t> der;
            if (bytes.empty() || !CertBytesFromPemOrDer(bytes, &der)) {
                std::fprintf(stderr, "secure-boot: %ls is not a DER/PEM "
                                     "X.509 certificate\n", cert_path.c_str());
                return 1;
            }
            auto info = ParseX509(der);
            if (!store.EnrollCert(der, revoked)) return 1;
            if (!save()) return 1;
            std::printf("%s certificate %s (%s, CA=%s, sha256 %s) in %ls\n",
                        revoked ? "Revoked (dbx)" : "Enrolled (db)",
                        info.subject_cn.c_str(), info.key_alg.c_str(),
                        info.is_ca ? "yes" : "no", info.sha256.c_str(),
                        store_path.c_str());
            return 0;
        }
        std::string h = hash;
        if (!efi_path.empty()) {
            std::ifstream f(efi_path.c_str(), std::ios::binary);
            std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)),
                                       std::istreambuf_iterator<char>());
            if (bytes.empty()) {
                std::fprintf(stderr, "secure-boot: cannot read %ls\n", efi_path.c_str());
                return 1;
            }
            h = Sha256Hex(bytes);
            std::printf("%ls sha256 %s (Authenticode table: %s)\n",
                        efi_path.c_str(), h.c_str(),
                        PeHasAuthenticode(bytes) ? "present" : "absent/unsigned");
        }
        if (!store.EnrollHash(h, revoked)) {
            std::fprintf(stderr, "secure-boot: give --efi PATH, --cert CA.der "
                                 "or --hash <64 hex>\n");
            return 2;
        }
        if (!save()) return 1;
        std::printf("%s in %s: %s\n", revoked ? "Revoked (dbx)" : "Enrolled (db)",
                    WideToUtf8Cli(store_path).c_str(), h.c_str());
        return 0;
    }
    if (action == L"clear") {
        store.Clear();
        if (!save()) return 1;
        std::printf("Cleared db+dbx in %ls (mode kept: %s)\n",
                    store_path.c_str(), SecureBootModeName(store.mode));
        return 0;
    }
    if (action == L"mode") {
        if (!ParseSecureBootMode(mode_name, &store.mode)) {
            std::fprintf(stderr, "secure-boot: --mode must be enforce|off|setup\n");
            return 2;
        }
        if (!save()) return 1;
        std::printf("Secure Boot mode in %ls: %s\n", store_path.c_str(),
                    SecureBootModeName(store.mode));
        return 0;
    }
    std::fprintf(stderr, "secure-boot: unknown action %ls "
                         "(show|enroll|revoke|clear|mode)\n", action.c_str());
    return 2;
}


// ---- First-run wizard state + update checker (v2.7.0) -------------------
static int CmdWizard(int argc, wchar_t** argv) {
    using namespace noware::beginner;
    std::wstring action;
    std::string state_path = DefaultWizardStatePath();
    for (int i = 2; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--status" || a == L"--reset" || a == L"--complete")
            action = a;
        else if (a == L"--state" && i + 1 < argc)
            state_path = WideToUtf8Cli(argv[++i]);
        else {
            std::fprintf(stderr, "wizard: unknown option %ls\n", a.c_str());
            return 2;
        }
    }
    if (action.empty()) {
        std::printf("Usage: noware-cli wizard --status|--reset|--complete "
                    "[--state FILE]\n");
        return 2;
    }
    std::string err;
    if (action == L"--reset") {
        if (!ResetWizardState(state_path, &err)) {
            std::fprintf(stderr, "wizard: %s\n", err.c_str());
            return 1;
        }
        std::printf("Wizard reset: it will show on next GUI launch "
                    "(state %s removed).\n", state_path.c_str());
        return 0;
    }
    if (action == L"--complete") {
        WizardState st;
        LoadWizardState(state_path, &st);
        st.completed = true;
        st.completed_version = NOWARE_VERSION_STR;
        if (!SaveWizardState(state_path, st, &err)) {
            std::fprintf(stderr, "wizard: %s\n", err.c_str());
            return 1;
        }
        std::printf("Wizard marked complete (state %s).\n",
                    state_path.c_str());
        return 0;
    }
    // --status
    WizardState st;
    bool existed = LoadWizardState(state_path, &st);
    std::printf("First-run wizard state: %s%s\n", state_path.c_str(),
                existed ? "" : " (not created yet)");
    std::printf("  completed: %s%s\n", st.completed ? "yes" : "no",
                st.skipped ? " (skipped)" : "");
    if (!st.completed_version.empty())
        std::printf("  completed with version: %s\n",
                    st.completed_version.c_str());
    std::printf("  background update check opt-in: %s\n",
                st.update_opt_in ? "yes" : "no");
    std::printf("  context menus accepted in wizard: %s\n",
                st.context_menu ? "yes" : "no");
    std::printf("  will show on next GUI launch: %s\n",
                WizardShouldRun(state_path) ? "yes" : "no");
    std::printf("Steps:\n");
    int n = 1;
    for (auto& step : WizardSteps())
        std::printf("  %d. %s - %s\n", n++, step.title, step.body);
    nw_caps_info c{};
    bool r0 = noware::accel::IsNowareDriverAvailable(&c);
    std::printf("%s\n", DriverStatusText(r0).c_str());
    return 0;
}

static int CmdUpdateCheck(int argc, wchar_t** argv) {
    using namespace noware::beginner;
    bool json = false;
    for (int i = 2; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--json") json = true;
        else {
            std::fprintf(stderr, "update-check: unknown option %ls\n",
                         a.c_str());
            return 2;
        }
    }
    // Explicit user action: always allowed. Background checks happen
    // only when the wizard opt-in is on (GUI startup).
    UpdateInfo u = CheckForUpdates(NOWARE_VERSION_STR);
    if (json) {
        auto esc = [](const std::string& s) {
            std::string o;
            for (char ch : s) {
                if (ch == '"' || ch == '\\') o += '\\';
                o += ch;
            }
            return o;
        };
        std::printf("{\"ok\":%s,\"update_available\":%s,\"current\":\"%s\","
                    "\"latest\":\"%s\",\"download_url\":\"%s\","
                    "\"detail\":\"%s\"}\n",
                    u.ok ? "true" : "false",
                    u.update_available ? "true" : "false",
                    esc(u.current).c_str(), esc(u.latest).c_str(),
                    esc(u.download_url).c_str(), esc(u.detail).c_str());
    } else {
        std::printf("%s\n", u.detail.c_str());
    }
    if (!u.ok) return 1;
    return u.update_available ? 3 : 0;
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) { PrintUsage(); return 1; }
    std::wstring cmd = argv[1];

    if (cmd == L"status") {
        nw_caps_info c{};
        bool r0 = noware::accel::IsNowareDriverAvailable(&c);
        bool wh = noware::accel::IsWhpxAvailable();
        if (r0) {
            std::printf("NoWare Ring-0 Driver (\\\\.\\NoWareHV) : ACTIVE (API v%u, caps=0x%llX: %s%s%s%s%s, max_vcpus=%u)",
                c.api_version, (unsigned long long)c.capabilities,
                (c.capabilities & NW_CAP_VTX) ? "VT-x " : "",
                (c.capabilities & NW_CAP_EPT) ? "EPT " : "",
                (c.capabilities & NW_CAP_UNRESTRICTED_GUEST) ? "UG " : "",
                (c.capabilities & NW_CAP_VPID) ? "VPID " : "",
                (c.capabilities & NW_CAP_NESTED_VTX) ? "NESTED-VTX" : "",
                c.max_vcpus);
        } else if (c.api_version != 0) {
            std::printf("NoWare Ring-0 Driver (\\\\.\\NoWareHV) : LOADED (passive mode: VT-x/EPT unavailable or Hyper-V active)");
        } else {
            std::printf("NoWare Ring-0 Driver (\\\\.\\NoWareHV) : Not loaded");
        }
        std::printf("\nWindows Hypervisor Platform (WHPX)  : %s\n", wh ? "AVAILABLE" : "Unavailable (Hyper-V Off)");
        auto gpus = noware::gpu::EnumerateHostGpus();
        if (gpus.empty()) {
            std::printf("Host 3D GPU Acceleration (DXGI)     : None detected (WARP software fallback)\n");
        } else {
            for (size_t i = 0; i < gpus.size(); ++i) {
                const auto& g = gpus[i];
                std::printf("Host 3D GPU [%zu]                     : %s (%llu MB VRAM, %s, %s)\n",
                    i, g.adapter_name.c_str(), (unsigned long long)g.dedicated_vram_mb,
                    g.is_hardware ? "Hardware" : "Software/WARP", g.feature_level.c_str());
            }
        }
        return 0;
    }

    if (cmd == L"driver") {
        std::wstring sub = (argc >= 3) ? argv[2] : L"start";
        if (sub == L"status") {
            nw_caps_info c{};
            bool r0 = noware::accel::IsNowareDriverAvailable(&c);
            if (r0) {
                std::printf("NoWareHV Ring-0 driver: ACTIVE (API v%u, caps=0x%llX, max_vcpus=%u)\n",
                    c.api_version, (unsigned long long)c.capabilities, c.max_vcpus);
                return 0;
            }
            if (c.api_version != 0) {
                std::printf("NoWareHV Ring-0 driver: LOADED in passive mode (VT-x/EPT unavailable or Hyper-V active)\n");
                return 1;
            }
            std::printf("NoWareHV Ring-0 driver: NOT RUNNING\n");
            return 1;
        }
        if (sub == L"start" || sub == L"autostart") {
            std::string detail;
            bool ok = noware::accel::EnsureNowareDriverRunning(&detail);
            std::printf("%s\n", detail.c_str());
            return ok ? 0 : 1;
        }
        std::fprintf(stderr, "Usage: noware-cli driver [status|start|autostart]\n");
        return 2;
    }

    if (cmd == L"list-disks") return CmdListDisks();
    if (cmd == L"wizard") return CmdWizard(argc, argv);
    if (cmd == L"update-check") return CmdUpdateCheck(argc, argv);
    if (cmd == L"secure-boot") return CmdSecureBoot(argc, argv);
    if (cmd == L"boot-proof") {
        bool json = false;
        for (int i = 2; i < argc; ++i)
            if (std::wstring(argv[i]) == L"--json") json = true;
        auto proof = noware::vmm::RunBootProof();
        if (json) {
            std::printf("%s\n", proof.json.c_str());
        } else {
            std::printf("NoWare synthetic guest-boot proof (synthetic guest "
                        "only; not a Windows/Linux boot)\n");
            auto line = [](const char* name, bool ok) {
                std::printf("  [%s] %s\n", ok ? "PASS" : "FAIL", name);
            };
            line("BIOS boot sector executed (soft-x86)", proof.bios_boot_sector_executed);
            line("BIOS INT 10h marker", proof.bios_int10_marker);
            line("BIOS INT 13h marker sector read", proof.bios_int13_sector_read);
            line("UEFI PE32+ EFI application valid", proof.uefi_pe_valid);
            line("UEFI entry marker (simulated, not executed)",
                 proof.uefi_entry_marker_simulated);
            line("AHCI marker sector read", proof.ahci_disk_read);
            line("NVMe marker sector read", proof.nvme_disk_read);
            line("e1000 link up", proof.e1000_link_up);
            line("e1000 TX/RX loopback", proof.e1000_loopback);
            std::printf("Verdict: %s\n", proof.all_passed ? "ALL PASS" : "FAILURES");
        }
        return proof.all_passed ? 0 : 1;
    }
    if (cmd == L"live-test") return CmdLiveTest(argc, argv);
    if (cmd == L"bare-metal") {
        // Beginner front-end over live-test strict: inject --profile strict
        // unless the user picked a profile/matrix themselves.
        bool has_profile = false;
        for (int i = 2; i < argc; ++i) {
            std::wstring a = argv[i];
            if (a == L"--profile" || a == L"--profiles") has_profile = true;
        }
        std::vector<std::wstring> store;
        std::vector<wchar_t*> av;
        store.emplace_back(argv[0]);
        store.emplace_back(L"live-test");
        if (!has_profile) { store.emplace_back(L"--profile"); store.emplace_back(L"strict"); }
        for (int i = 2; i < argc; ++i) store.emplace_back(argv[i]);
        for (auto& w : store) av.push_back(w.data());
        std::printf("Bare Metal Boot: booting this target the way a real PC would "
                    "(standard hardware, read-only + overlay, real disk never written)...\n");
        return CmdLiveTest((int)av.size(), av.data(), true);
    }

    if (cmd == L"ping") {
        HANDLE h = CreateFileW(noware::ipc::kControlPipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            std::fprintf(stderr, "nowared daemon not running (err %lu)\n", GetLastError());
            return 1;
        }
        noware::ipc::MsgHeader req{ noware::ipc::kMsgMagic, noware::ipc::MSG_PING, 0, 0 };
        DWORD nw = 0, nr = 0;
        WriteFile(h, &req, sizeof(req), &nw, nullptr);
        noware::ipc::MsgHeader resp{};
        if (ReadFile(h, &resp, sizeof(resp), &nr, nullptr) && nr == sizeof(resp)) {
            std::string body(resp.payload_len, '\0');
            if (resp.payload_len > 0) ReadFile(h, body.data(), resp.payload_len, &nr, nullptr);
            std::printf("nowared response: %s\n", body.c_str());
        }
        CloseHandle(h);
        return 0;
    }

    if (cmd == L"run") {
        noware::VmConfig cfg{};
        cfg.memory_mb = 256;
        cfg.vcpus = 1;
        cfg.firmware = noware::FirmwareMode::Uefi;
        int run_sec = 3;
        std::wstring screenshot_path;
        bool press_key = false;
        bool trace = false;
        for (int i = 2; i < argc; ++i) {
            std::wstring a = argv[i];
            if (a == L"--mem" && i + 1 < argc) cfg.memory_mb = _wtoi(argv[++i]);
            else if (a == L"--vcpus" && i + 1 < argc) cfg.vcpus = _wtoi(argv[++i]);
            else if (a == L"--nested") cfg.enable_nested_virt = true;
            else if (a == L"--no-3d") cfg.enable_3d = false;
            else if (a == L"--gpu" && i + 1 < argc) {
                std::wstring g = argv[++i];
                cfg.gpu_mode = (g == L"virtio" || g == L"virgl") ? noware::gpu::GpuMode::VirtioGpu : noware::gpu::GpuMode::Svga3d;
            }
            else if (a == L"--uefi") cfg.firmware = noware::FirmwareMode::Uefi;
            else if (a == L"--monitor") cfg.firmware = noware::FirmwareMode::BuiltInMonitor;
            else if (a == L"--iso" && i + 1 < argc) cfg.iso_path = argv[++i];
            else if (a == L"--screenshot" && i + 1 < argc) screenshot_path = argv[++i];
            else if (a == L"--press-key") press_key = true;
            else if (a == L"--trace") trace = true;
            else if (a == L"--disk" && i + 1 < argc) {
                noware::DiskAttachment da{};
                da.path = argv[++i];
                da.use_cow_overlay = true;
                cfg.disks.push_back(da);
            } else if (a == L"--kernel" && i + 1 < argc) {
                cfg.kernel_path = argv[++i];
                cfg.firmware = noware::FirmwareMode::DirectLinux;
            } else if (a == L"--initrd" && i + 1 < argc) cfg.initrd_path = argv[++i];
            else if (a == L"--seconds" && i + 1 < argc) run_sec = _wtoi(argv[++i]);
        }

        noware::vmm::VmMachine vm(cfg);
        vm.SetSerialOutputCallback([](char ch) { std::putchar(ch); std::fflush(stdout); });
        std::string err;
        if (!vm.Start(&err)) {
            std::fprintf(stderr, "VM Start failed: %s\n", err.c_str());
            return 1;
        }
        for (int s = 1; s <= run_sec; ++s) {
            Sleep(1000);
            if (press_key && (s == 3 || s == 4 || s == 5)) {
                vm.SendKey(0x1C); vm.SendKey(0x9C); // Enter make+break
                vm.SendSerialInput("\r\n");
            }
            if (trace && (s % 20 == 0) && s < run_sec) {
                auto t = vm.GetTelemetry();
                uint64_t nb = 0;
                uint32_t w = 0, h = 0;
                noware::gpu::DisplaySurface sf{};
                if (vm.Display().Snapshot(sf, 0) && !sf.bgra_pixels.empty()) {
                    w = sf.width; h = sf.height;
                    for (uint32_t px : sf.bgra_pixels) if ((px & 0x00FFFFFFu) != 0) nb++;
                    if (!screenshot_path.empty()) {
                        std::wstring mid = screenshot_path + L"." + std::to_wstring(s) + L"s.bmp";
                        std::string serr;
                        noware::v13::SaveFramebufferScreenshotBmp(mid, sf.bgra_pixels.data(), w, h, false, &serr);
                    }
                }
                std::printf("\n[t=%3ds] %ux%u nb=%llu | Exits=%llu IO=%llu(0x%X) MMIO=%llu(0x%llX) HLT=%llu rip=0x%llX\n  DBG: %s\n",
                    s, w, h, (unsigned long long)nb,
                    (unsigned long long)t.vm_exits_total,
                    (unsigned long long)t.io_exits, (unsigned)t.last_io_port,
                    (unsigned long long)t.mmio_exits, (unsigned long long)t.last_mmio_gpa,
                    (unsigned long long)t.hlt_exits, (unsigned long long)t.last_rip,
                    vm.DebugSnapshot().c_str());
                std::fflush(stdout);
            }
        }
        if (!screenshot_path.empty()) {
            noware::gpu::DisplaySurface surf{};
            if (vm.Display().Snapshot(surf, 0) && !surf.bgra_pixels.empty()) {
                uint64_t non_black = 0;
                for (uint32_t px : surf.bgra_pixels) if ((px & 0x00FFFFFFu) != 0) non_black++;
                std::string serr;
                bool ok = noware::v13::SaveFramebufferScreenshotBmp(screenshot_path, surf.bgra_pixels.data(), surf.width, surf.height, false, &serr);
                std::printf("\n[Display] %ux%u | Non-black pixels: %llu / %zu | Screenshot=%s\n",
                    surf.width, surf.height, (unsigned long long)non_black, surf.bgra_pixels.size(),
                    ok ? "SAVED" : serr.c_str());
            } else {
                std::printf("\n[Display] No framebuffer pixels captured yet\n");
            }
        }
        auto t = vm.GetTelemetry();
        std::printf("\n[Telemetry] Accel=%s | GPU=%s | Exits=%llu (IO=%llu port=0x%X, MMIO=%llu gpa=0x%llX, HLT=%llu, rip=0x%llX)\n",
            t.accel_name.c_str(), t.gpu_name.c_str(),
            (unsigned long long)t.vm_exits_total,
            (unsigned long long)t.io_exits, (unsigned)t.last_io_port,
            (unsigned long long)t.mmio_exits, (unsigned long long)t.last_mmio_gpa,
            (unsigned long long)t.hlt_exits, (unsigned long long)t.last_rip);
        vm.Stop();
        return 0;
    }

    PrintUsage();
    return 1;
}
