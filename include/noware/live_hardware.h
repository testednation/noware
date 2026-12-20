#pragma once
// NoWare Live Hardware Boot Test (v2.4.0)
//
// Boots a target disk/image exactly as bare-metal hardware would — no virtio,
// no VMware/VBox backdoors, no guest agent, no shared folders in the strict
// profile — while the real target is opened READ-ONLY and every guest write
// lands in a copy-on-write overlay. A watchdog watches the framebuffer and
// serial/debugcon stream, classifies how far the boot got, and writes a
// report (JSON + human .txt) with a CI-friendly process exit code.
//
// Everything in this header is OS-independent and unit-testable except the
// physical-disk enumeration/open helpers at the bottom (Windows-only bodies,
// portable declarations). AHCI, NVMe and e1000 are real device models
// (include/noware/devices.h, v2.6.0); Secure Boot is enforced at NoWare's
// pre-boot hash db/dbx gate and legacy BIOS is a CSM-style real-mode boot
// path (include/noware/firmware_boot.h) — remaining limits of both are
// recorded as profile-vs-actual gaps instead of being faked.

#include "vm_config.h"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace noware::livehw {

// ---------------------------------------------------------------- profiles
enum class HardwareProfile {
    MirrorThisPC,    // as close to the host PC class as NoWare can get
    StrictBareMetal, // UEFI + Secure Boot + vTPM2, inbox-driver devices only
    GenericUefi,
    LegacyBios,
    Win11Ready,
    WinPeRecovery,
    Linux,
};

const char* ProfileName(HardwareProfile p);        // "strict-bare-metal"
const char* ProfileDisplayName(HardwareProfile p); // "Strict Bare Metal"
const char* ProfileCliName(HardwareProfile p);     // "strict"
bool ParseProfile(const std::string& name, HardwareProfile* out);
std::vector<HardwareProfile> AllProfiles();

struct ProfileSpec {
    HardwareProfile profile = HardwareProfile::StrictBareMetal;
    bool uefi = true;
    bool legacy_bios = false;
    bool secure_boot = false;
    bool tpm2 = false;
    std::string storage_bus;   // wanted: "ahci" | "nvme" | "ide" | "virtio-blk"
    std::string nic;           // wanted: "e1000" | "virtio-net" | "none"
    bool xhci = true;
    bool ps2 = true;
    bool virtio_any = false;   // any virtio device at all
    bool vmware_backdoor = false;
    bool vbox_guest = false;
    bool guest_agent = false;
    bool shared_folders = false;
    bool balloon = false;
    bool vsock = false;
    uint64_t min_memory_mb = 0;
    uint32_t min_vcpus = 0;
    std::string plain_language; // beginner explanation for GUI/CLI
};

ProfileSpec SpecFor(HardwareProfile p);

// What NoWare will *actually* present after applying a profile, plus the
// honest list of places where actual != wanted.
struct AppliedProfile {
    HardwareProfile profile = HardwareProfile::StrictBareMetal;
    std::vector<std::string> actual_devices;
    std::vector<std::string> gaps; // "profile wants X; NoWare presents Y"
};

// Mutates cfg toward the profile (firmware, tpm2, xhci, balloon, vsock,
// net, virtio-fs, vbox guest, vmware backdoor, disk bus, RAM/vCPU floors).
// Never touches cfg.disks[i].path. Forces every disk read-only + CoW overlay
// when force_cow is true (the live-test safety invariant).
AppliedProfile ApplyProfile(VmConfig& cfg, HardwareProfile p, bool force_cow = true);

// ---------------------------------------------------------------- verdicts
enum class BootStage {
    None = 0,
    Firmware,    // UEFI/BIOS banner, BDS, boot menu
    Bootloader,  // bootmgfw/winload, GRUB, systemd-boot, BOOTMGR
    Kernel,      // ntoskrnl / Linux kernel running
    LogonDesktop // logon UI / desktop / getty / shell prompt
};
const char* StageName(BootStage s);

enum class Verdict {
    PassProgressed = 0,   // reached kernel/logon or clearly progressing GUI
    Bsod,                 // Windows bugcheck screen / stop code
    WindowsRecovery,      // WinRE / Automatic Repair / recovery options
    BootloaderMissing,    // BOOTMGR missing, BCD error, no winload
    NoBootableDevice,     // firmware found nothing to boot
    KernelPanic,          // Linux panic / triple fault style halt
    HungBlack,            // black frame, no activity, stalled
    TimeoutStillLoading,  // ran out of time but still changing/loading
    BitLockerRecovery,    // BitLocker recovery key prompt (winload reached!)
    StartFailed,          // VM/firmware/target could not even start
    SecureBootViolation,  // Secure Boot gate refused the boot image (v2.6.0)
};
const char* VerdictName(Verdict v);      // "bsod"
const char* VerdictDisplay(Verdict v);   // "BSOD (Windows bugcheck)"
int VerdictExitCode(Verdict v);          // distinct, CI-friendly
bool ParseVerdictName(const std::string& name, Verdict* out); // incl. aliases
bool IsDefinitiveError(Verdict v);       // stop the watchdog early

struct ErrorSignature {
    std::string code;        // "0x0000007B" / "0xc0430001" / "BOOTMGR"
    std::string name;        // "INACCESSIBLE_BOOT_DEVICE"
    std::string evidence;    // matched text snippet
    Verdict verdict = Verdict::Bsod;
    std::string recommendation;
};

// Scan serial/debugcon/boot-log text for known boot-error signatures and
// stage markers. Case-insensitive. Returns signatures in first-seen order.
std::vector<ErrorSignature> ScanTextForErrors(const std::string& text);
BootStage StageFromText(const std::string& text);

// ------------------------------------------------------------- framebuffer
struct FrameStats {
    uint32_t width = 0, height = 0;
    uint64_t pixels = 0;
    uint64_t non_black = 0;
    uint64_t blue_dominant = 0;  // B high, R/G low (BSOD / WinRE blue)
    uint64_t whiteish = 0;
    double non_black_ratio = 0.0;
    double blue_ratio = 0.0;
    uint64_t hash = 0;           // FNV-1a over sampled pixels (change detect)
    bool mostly_black = false;
    bool blue_screen = false;    // blue-dominant majority of lit pixels
};

// bgra: BGRA8888 pixels (noware::gpu::DisplaySurface layout).
FrameStats AnalyzeFramebuffer(const uint32_t* bgra, uint32_t w, uint32_t h);

// --------------------------------------------------------------- timeline
struct TimelineEvent {
    double t_seconds = 0.0;
    BootStage stage = BootStage::None;
    std::string note;
};

struct Observation {
    double t_seconds = 0.0;
    std::string serial_chunk;      // new serial/debugcon text since last obs
    bool has_frame = false;
    FrameStats frame{};
    uint64_t disk_reads = 0;       // cumulative counters (0 = unknown)
    uint64_t disk_writes = 0;
    uint64_t vm_exits = 0;
};

// Stateful boot classifier + watchdog. Feed observations; it tracks the
// furthest stage, error signatures, frame/serial/disk activity and stall.
class BootClassifier {
public:
    explicit BootClassifier(double stall_seconds = 20.0) : stall_seconds_(stall_seconds) {}

    void Observe(const Observation& obs);
    // Definitive error seen (BSOD text, panic, BitLocker, ...) — stop now.
    bool DefinitiveErrorSeen() const { return definitive_.has_value(); }
    // No frame change, no serial, no disk/exit activity for stall_seconds.
    bool Stalled(double now_seconds) const;
    BootStage FurthestStage() const { return stage_; }
    const std::vector<TimelineEvent>& Timeline() const { return timeline_; }
    const std::vector<ErrorSignature>& Errors() const { return errors_; }
    std::string SerialTail(size_t max_chars = 4096) const;

    // Final verdict at end of run. timed_out=true when --seconds elapsed.
    Verdict Finalize(bool timed_out, double now_seconds) const;

private:
    double stall_seconds_;
    BootStage stage_ = BootStage::None;
    std::string serial_all_;
    std::vector<TimelineEvent> timeline_;
    std::vector<ErrorSignature> errors_;
    struct Definitive { Verdict verdict; };
    // std::optional without <optional> in every TU: use flag + value.
    struct OptVerdict {
        bool has = false; Verdict v = Verdict::PassProgressed;
        bool has_value() const { return has; }
        Verdict value() const { return v; }
    } definitive_;
    bool saw_blue_screen_ = false;
    bool saw_graphical_progress_ = false; // non-black, non-blue, changing
    bool saw_black_frame_ = false;
    uint64_t last_frame_hash_ = 0;
    bool have_frame_hash_ = false;
    double last_activity_t_ = 0.0;
    double first_t_ = -1.0;
    uint64_t last_disk_total_ = 0;
    uint64_t last_exits_ = 0;
    void NoteStage(BootStage s, double t, const std::string& note);
};

// ------------------------------------------------------------------ report
struct LiveTestReport {
    std::string target;            // path or \\.\PhysicalDriveN
    std::string target_kind;       // "physical-disk" | "image"
    std::string target_detail;     // model/serial/bus/size or format/size
    bool target_is_system_disk = false;
    HardwareProfile profile = HardwareProfile::StrictBareMetal;
    std::vector<std::string> actual_devices;
    std::vector<std::string> profile_gaps;
    std::vector<TimelineEvent> timeline;
    Verdict verdict = Verdict::TimeoutStillLoading;
    BootStage furthest_stage = BootStage::None;
    std::vector<ErrorSignature> errors;
    std::vector<std::string> screenshots;
    uint64_t overlay_writes = 0;   // guest writes absorbed by CoW overlay
    uint64_t overlay_write_bytes = 0;
    std::string overlay_mode;      // "ephemeral-ram" | "kept-file:<path>"
    double duration_seconds = 0.0;
    uint64_t memory_mb = 0;
    uint32_t vcpus = 0;
    std::vector<std::string> warnings;
    std::vector<std::string> recommendations;
    std::string serial_tail;
    // ---- v2.5.0 P1 fields (empty/zero when the feature was not used) ----
    std::string second_target;        // --disk2/--image2 (multi-disk target)
    std::string second_target_detail;
    bool second_target_is_system_disk = false;
    std::string fault_scenario;       // --fault name, "" = none
    std::string fault_detail;         // what was changed in the overlay/config
    std::string fault_expected;       // expected verdict text for the scenario
    bool fault_unsupported = false;
    bool fault_matches_expected = false;
    std::string golden_path;          // --golden BMP compared against
    double golden_diff_percent = -1;  // -1 = not compared
    double golden_threshold_percent = 1.0;
    bool golden_exceeded = false;
    std::string golden_diff_bmp;
    std::string baseline_path;        // --baseline report.json
    bool baseline_regression = false;
    std::vector<std::string> baseline_lines;
    std::vector<std::string> extracted_logs; // "guest -> host (bytes)" / notes
    // ---- v2.6.0 firmware fields ----
    std::string secure_boot_mode;     // enforce/off/setup/not-applicable
    std::vector<std::string> secure_boot_decisions; // per ESP boot image
    std::string bios_detail;          // legacy BIOS boot path outcome
    std::string bios_vga_text;        // captured 80x25 text (bios profile)
};

std::vector<std::string> RecommendationsFor(Verdict v,
                                            const std::vector<ErrorSignature>& errors);
std::string ReportToJson(const LiveTestReport& r);
std::string ReportToText(const LiveTestReport& r);
// Writes <dir>/live-test-report.json + .txt (dir created if needed).
bool WriteReportFiles(const std::string& dir_utf8, const LiveTestReport& r,
                      std::string* err = nullptr);

// --fail-on bsod,recovery,hang,...  -> set of verdicts that fail CI.
// Empty list = fail on any non-PASS verdict.
std::vector<Verdict> ParseFailOn(const std::string& csv, bool* ok = nullptr);
bool ShouldFail(Verdict v, const std::vector<Verdict>& fail_on);

// ------------------------------------------------------- physical disk I/O
// Parse "\\.\PhysicalDrive12" (also "PhysicalDrive12", "\\?\PhysicalDrive3").
// Returns drive number or -1. Rejects volumes (\\.\C:), partitions, junk.
int ParsePhysicalDrivePath(const std::wstring& path);
bool IsPhysicalDrivePath(const std::wstring& path);

struct PhysicalDiskInfo {
    int number = -1;
    std::wstring path;        // \\.\PhysicalDriveN
    std::string model;
    std::string serial;
    std::string bus;          // "NVMe" | "SATA" | "USB" | "SCSI" | ...
    bool removable = false;
    uint64_t size_bytes = 0;
    uint32_t sector_size = 512;
    bool is_system_disk = false; // hosts the running Windows directory
    bool is_boot_disk = false;   // hosts the EFI system / boot partition
    std::string error;           // why this entry could not be probed
};

// Windows: enumerate \\.\PhysicalDrive0..63 via IOCTLs (read-only probes).
// Other OSes: returns empty with *err explaining. Never writes to a disk.
std::vector<PhysicalDiskInfo> EnumeratePhysicalDisks(std::string* err = nullptr);
bool ProbePhysicalDisk(int number, PhysicalDiskInfo* out, std::string* err = nullptr);

// Open a physical disk strictly READ-ONLY as a block device (Windows).
// The caller MUST wrap it in OpenCowOverlay before giving it to a guest;
// live-test does. Returns nullptr off-Windows / on error.
std::unique_ptr<blk::IBlockDevice> OpenPhysicalDiskReadOnly(
    const std::wstring& path, std::string* err = nullptr);

} // namespace noware::livehw
