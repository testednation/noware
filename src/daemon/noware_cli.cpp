#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "noware/vmm.h"
#include "noware/ipc.h"
#include "noware/v13_features.h"
#include "noware/live_hardware.h"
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
        "  noware-cli list-disks               List physical disks (\\.\PhysicalDriveN, read-only probe)\n"
        "  noware-cli live-test (--disk \\.\PhysicalDriveN | --image PATH)\n"
        "                       [--profile strict|mirror|uefi|bios|win11|winpe|linux]\n"
        "                       [--seconds N] [--mem MB] [--vcpus N] [--report DIR]\n"
        "                       [--screenshot PATH] [--keep-overlay PATH]\n"
        "                       [--fail-on bsod,recovery,hang,panic,bootloader,no-boot,bitlocker,timeout]\n"
        "                       Boot the target as bare-metal hardware would (read-only +\n"
        "                       CoW overlay, real disk never written), catch boot errors,\n"
        "                       write JSON+txt report, exit code per verdict (0=pass).\n");
}


// ---- Live Hardware Boot Test (v2.4.0) -------------------------------------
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
    return 0;
}

static int CmdLiveTest(int argc, wchar_t** argv) {
    using namespace noware::livehw;
    std::wstring disk_path, image_path, report_dir, screenshot_path, keep_overlay;
    HardwareProfile profile = HardwareProfile::StrictBareMetal;
    int seconds = 120;
    uint64_t mem_mb = 0;   // 0 = profile floor
    uint32_t vcpus = 0;
    std::string fail_on_csv;
    for (int i = 2; i < argc; ++i) {
        std::wstring a = argv[i];
        auto next = [&]() -> std::wstring { return (i + 1 < argc) ? argv[++i] : L""; };
        if (a == L"--disk") disk_path = next();
        else if (a == L"--image") image_path = next();
        else if (a == L"--profile") {
            std::string p = WideToUtf8Cli(next());
            if (!ParseProfile(p, &profile)) {
                std::fprintf(stderr, "live-test: unknown --profile '%s' (strict|mirror|uefi|bios|win11|winpe|linux)\n", p.c_str());
                return 2;
            }
        }
        else if (a == L"--seconds") seconds = _wtoi(next().c_str());
        else if (a == L"--mem") mem_mb = (uint64_t)_wtoi(next().c_str());
        else if (a == L"--vcpus") vcpus = (uint32_t)_wtoi(next().c_str());
        else if (a == L"--report") report_dir = next();
        else if (a == L"--screenshot") screenshot_path = next();
        else if (a == L"--keep-overlay") keep_overlay = next();
        else if (a == L"--fail-on") fail_on_csv = WideToUtf8Cli(next());
        else {
            std::fprintf(stderr, "live-test: unknown option %ls\n", a.c_str());
            return 2;
        }
    }
    if (disk_path.empty() == image_path.empty()) {
        std::fprintf(stderr,
            "live-test: give exactly one of --disk \\\\.\\PhysicalDriveN or --image PATH\n"
            "  noware-cli list-disks   (see physical disks)\n");
        return 2;
    }
    if (seconds < 5) seconds = 5;
    if (seconds > 3600) seconds = 3600;
    bool fail_on_ok = true;
    auto fail_on = ParseFailOn(fail_on_csv, &fail_on_ok);
    if (!fail_on_ok) {
        std::fprintf(stderr, "live-test: unknown verdict in --fail-on '%s' (bsod,recovery,hang,panic,bootloader,no-boot,bitlocker,timeout)\n",
                     fail_on_csv.c_str());
        return 2;
    }

    LiveTestReport report;
    report.profile = profile;
    std::wstring target = disk_path.empty() ? image_path : disk_path;
    report.target = WideToUtf8Cli(target);
    report.target_kind = disk_path.empty() ? "image" : "physical-disk";

    // Probe the target read-only first: detail + system-disk warning, and a
    // clean start-failed verdict instead of a mysterious VM error.
    std::string probe_err;
    if (!disk_path.empty()) {
        int n = ParsePhysicalDrivePath(disk_path);
        if (n < 0) {
            std::fprintf(stderr, "live-test: --disk must look like \\\\.\\PhysicalDrive1 (see list-disks)\n");
            return 2;
        }
        PhysicalDiskInfo info;
        if (!ProbePhysicalDisk(n, &info, &probe_err)) {
            std::fprintf(stderr, "live-test: cannot probe %ls: %s\n", disk_path.c_str(), probe_err.c_str());
            report.verdict = Verdict::StartFailed;
            report.warnings.push_back(probe_err);
            report.recommendations = RecommendationsFor(report.verdict, report.errors);
            if (!report_dir.empty()) WriteReportFiles(WideToUtf8Cli(report_dir), report, nullptr);
            return VerdictExitCode(report.verdict);
        }
        report.target_is_system_disk = info.is_system_disk || info.is_boot_disk;
        char detail[512];
        std::snprintf(detail, sizeof detail, "%s bus=%s%s %.1f GiB sector=%u serial=%s",
                      info.model.c_str(), info.bus.c_str(),
                      info.removable ? " removable" : "",
                      info.size_bytes / 1073741824.0, info.sector_size,
                      info.serial.c_str());
        report.target_detail = detail;
        if (report.target_is_system_disk)
            report.warnings.push_back(
                "Target is the running system/boot disk: opened read-only and never written, "
                "but the host OS keeps writing during the test so the snapshot can be "
                "inconsistent; prefer a USB/offline disk for a trustworthy verdict.");
    } else {
        auto probe = noware::blk::OpenDisk(image_path, true, noware::blk::DiskFormat::Auto, &probe_err);
        if (!probe) {
            std::fprintf(stderr, "live-test: cannot open image %ls read-only: %s\n",
                         image_path.c_str(), probe_err.c_str());
            report.verdict = Verdict::StartFailed;
            report.warnings.push_back(probe_err);
            report.recommendations = RecommendationsFor(report.verdict, report.errors);
            if (!report_dir.empty()) WriteReportFiles(WideToUtf8Cli(report_dir), report, nullptr);
            return VerdictExitCode(report.verdict);
        }
        char detail[256];
        std::snprintf(detail, sizeof detail, "format=%s subtype=%s %.1f GiB sector=%u",
                      noware::blk::FormatName(probe->Info().format),
                      probe->Info().subtype.c_str(),
                      probe->SizeBytes() / 1073741824.0, probe->SectorSize());
        report.target_detail = detail;
    }

    noware::VmConfig cfg{};
    cfg.name = L"Live Hardware Boot Test";
    cfg.memory_mb = mem_mb ? mem_mb : 2048;
    cfg.vcpus = vcpus ? vcpus : 2;
    noware::DiskAttachment da{};
    da.path = target;
    da.read_only = true;
    da.use_cow_overlay = true;             // always; no dangerous-write flag exists
    da.cow_path = keep_overlay;            // empty = ephemeral RAM overlay
    cfg.disks.push_back(da);
    if (!image_path.empty()) {
        std::wstring low = image_path;
        for (auto& c : low) if (c >= L'A' && c <= L'Z') c = (wchar_t)(c + 32);
        if (low.size() > 4 && low.substr(low.size() - 4) == L".iso") {
            cfg.iso_path = image_path;     // boot ISO media as ATAPI CD
            cfg.disks.clear();
        }
    }
    AppliedProfile applied = ApplyProfile(cfg, profile, /*force_cow=*/true);
    report.actual_devices = applied.actual_devices;
    report.profile_gaps = applied.gaps;
    report.memory_mb = cfg.memory_mb;
    report.vcpus = cfg.vcpus;
    report.overlay_mode = keep_overlay.empty()
        ? "ephemeral-ram"
        : "kept-file:" + WideToUtf8Cli(keep_overlay);

    std::printf("Live Hardware Boot Test: %s\n", SpecFor(profile).plain_language.c_str());
    std::printf("Target: %s (%s)\nProfile: %s | %llu MB | %u vCPU | up to %d s\n",
                report.target.c_str(), report.target_detail.c_str(),
                ProfileDisplayName(profile),
                (unsigned long long)cfg.memory_mb, cfg.vcpus, seconds);
    std::printf("Safety: real target opened READ-ONLY; guest writes go to %s overlay. "
                "There is no option to write the real disk.\n", report.overlay_mode.c_str());
    for (const auto& w : report.warnings) std::printf("WARNING: %s\n", w.c_str());
    for (const auto& g : report.profile_gaps) std::printf("Gap: %s\n", g.c_str());
    std::fflush(stdout);

    uint64_t cow_writes_before = noware::blk::CowOverlayWriteCount();
    uint64_t cow_bytes_before = noware::blk::CowOverlayWriteBytes();

    noware::vmm::VmMachine vm(cfg);
    std::mutex serial_mtx;
    std::string serial_pending;
    vm.SetSerialOutputCallback([&](char ch) {
        std::putchar(ch); std::fflush(stdout);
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
        if (!report_dir.empty()) WriteReportFiles(WideToUtf8Cli(report_dir), report, nullptr);
        return VerdictExitCode(report.verdict);
    }

    BootClassifier classifier(/*stall_seconds=*/20.0);
    bool timed_out = false;
    double elapsed = 0.0;
    std::wstring verdict_shot = screenshot_path;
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
        if (elapsed >= seconds) { timed_out = true; break; }
    }

    // Auto-screenshot at verdict (plus the explicit --screenshot path).
    {
        noware::gpu::DisplaySurface surf{};
        if (vm.Display().Snapshot(surf, 0) && !surf.bgra_pixels.empty()) {
            if (verdict_shot.empty() && !report_dir.empty())
                verdict_shot = report_dir + L"\\live-test-verdict.bmp";
            if (!verdict_shot.empty()) {
                std::string serr;
                if (noware::v13::SaveFramebufferScreenshotBmp(
                        verdict_shot, surf.bgra_pixels.data(), surf.width, surf.height,
                        false, &serr))
                    report.screenshots.push_back(WideToUtf8Cli(verdict_shot));
                else
                    report.warnings.push_back("screenshot failed: " + serr);
            }
        } else {
            report.warnings.push_back("no framebuffer pixels captured for screenshot");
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

    std::printf("\n\n=== Live Hardware Boot Test verdict: %s [%s, exit %d] ===\n",
                VerdictDisplay(report.verdict), VerdictName(report.verdict),
                VerdictExitCode(report.verdict));
    std::printf("Furthest stage: %s | overlay absorbed %llu guest write(s)\n",
                StageName(report.furthest_stage),
                (unsigned long long)report.overlay_writes);
    for (const auto& e : report.errors)
        std::printf("Error: %s %s\n", e.code.c_str(), e.name.c_str());
    for (const auto& r : report.recommendations)
        std::printf("Next fix: %s\n", r.c_str());
    if (!report_dir.empty()) {
        std::string werr;
        if (WriteReportFiles(WideToUtf8Cli(report_dir), report, &werr))
            std::printf("Report: %ls\\live-test-report.json + .txt\n", report_dir.c_str());
        else
            std::fprintf(stderr, "live-test: report write failed: %s\n", werr.c_str());
    }
    if (ShouldFail(report.verdict, fail_on))
        return VerdictExitCode(report.verdict) == 0 ? 1 : VerdictExitCode(report.verdict);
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
