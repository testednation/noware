#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "noware/vmm.h"
#include "noware/ipc.h"
#include "noware/v13_features.h"
#include "noware/live_hardware.h"
#include "noware/live_p1.h"
#include "noware/block.h"
#include <chrono>
#include <mutex>
#include <cstdio>
#include <string>

static void PrintUsage() {
    std::printf(
        "noware-cli — NoWare KVM-Class Hypervisor CLI\n"
        "Usage:\n"
        "  noware-cli status                   Show Ring-0 VT-x/EPT & WHPX status\n"
        "  noware-cli run [--mem MB] [--vcpus N] [--disk PATH] [--kernel BZIMAGE] [--initrd PATH] [--seconds N]\n"
        "  noware-cli ping                     Ping running nowared daemon\n"
        "  noware-cli list-disks               List physical disks (\\\\.\\PhysicalDriveN, read-only probe)\n"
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
        "                       [--junit FILE]\n"
        "                       Boot the target as bare-metal hardware would (read-only +\n"
        "                       CoW overlay, real disk never written), catch boot errors,\n"
        "                       write JSON+txt report, exit code per verdict (0=pass,\n"
        "                       19=golden/regression, 2=usage).\n");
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
    AppliedProfile applied = ApplyProfile(cfg, profile, /*force_cow=*/true);
    if (fault != FaultScenario::None) {
        FaultResult fr = ApplyFaultToConfig(cfg, fault);
        if (fr.applied) report.fault_detail = fr.detail;
        cfg.live_fault = fault_info->cli_name;
    }
    report.actual_devices = applied.actual_devices;
    if (!target2.empty())
        report.actual_devices.push_back(
            "storage2: IDE secondary slot, read-only base + CoW overlay (multi-disk target)");
    report.profile_gaps = applied.gaps;
    report.memory_mb = cfg.memory_mb;
    report.vcpus = cfg.vcpus;
    report.overlay_mode = keep_overlay.empty()
        ? "ephemeral-ram"
        : "kept-file:" + WideToUtf8Cli(keep_overlay);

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

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) { PrintUsage(); return 1; }
    std::wstring cmd = argv[1];

    if (cmd == L"status") {
        nw_caps_info c{};
        bool r0 = noware::accel::IsNowareDriverAvailable(&c);
        bool wh = noware::accel::IsWhpxAvailable();
        std::printf("NoWare Ring-0 Driver (\\\\.\\NoWareHV) : %s", r0 ? "ACTIVE" : "Not loaded");
        if (r0) {
            std::printf(" (API v%u, caps=0x%llX: %s%s%s%s, max_vcpus=%u)",
                c.api_version, (unsigned long long)c.capabilities,
                (c.capabilities & NW_CAP_VTX) ? "VT-x " : "",
                (c.capabilities & NW_CAP_EPT) ? "EPT " : "",
                (c.capabilities & NW_CAP_UNRESTRICTED_GUEST) ? "UG " : "",
                (c.capabilities & NW_CAP_VPID) ? "VPID" : "",
                c.max_vcpus);
        }
        std::printf("\nWindows Hypervisor Platform (WHPX)  : %s\n", wh ? "AVAILABLE" : "Unavailable (Hyper-V Off)");
        return 0;
    }

    if (cmd == L"list-disks") return CmdListDisks();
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
