#pragma once
// NoWare Live Hardware Boot Test P1 slices (v2.5.0): A/B profile matrix,
// overlay-only fault injection, golden-screenshot diff, boot-time regression
// vs baseline, log/minidump extraction, headless CI emitters.
//
// Safety invariant (unchanged from v2.4.0): the live-test target is opened
// READ-ONLY and every write — guest writes AND fault injection — lands only
// in the CoW overlay device handed to these functions. Nothing here ever
// opens a target read-write. Scenarios that cannot be done honestly through
// the overlay/config (registry-hive edits, TPM-sealed BitLocker PCR state,
// Secure Boot revocation without enforcement) are listed as unsupported with
// the reason, never faked.
#include "live_hardware.h"
#include "firmware_boot.h"
#include <functional>
#include <cstdint>
#include <string>
#include <vector>

namespace noware::livehw {

// ------------------------------------------------------------ A/B matrix
// Parse "strict,mirror,uefi,win11" (dedupe, order preserved).
bool ParseProfilesCsv(const std::string& csv, std::vector<HardwareProfile>* out,
                      std::string* bad_token = nullptr);
// One-line human signal, e.g. "boots on uefi, BSOD on strict — classic
// missing-inbox-driver signal".
std::string MatrixSummary(const std::vector<LiveTestReport>& reports);
std::string MatrixReportToJson(const std::vector<LiveTestReport>& reports);
std::string MatrixReportToText(const std::vector<LiveTestReport>& reports);
bool WriteMatrixReportFiles(const std::string& dir_utf8,
                            const std::vector<LiveTestReport>& reports,
                            std::string* err = nullptr);

// ------------------------------------------------------- fault injection
enum class FaultScenario {
    None = 0,
    // Config faults (applied to VmConfig after profile floors).
    LowRam,          // 512 MB regardless of profile floor
    SingleVcpu,      // 1 vCPU regardless of profile floor
    RtcSkew,         // CMOS RTC offset by -10 years
    // Block-level faults (written through the CoW overlay only).
    DuplicateSignature, // fixed MBR disk signature / GPT disk GUID
    MissingEsp,         // ESP partition type cleared in overlay GPT/MBR
    CorruptEsp,         // ESP FAT boot-sector jump/OEM/BPB signature zeroed
    DeleteBootStl,      // EFI/Microsoft/Boot/boot.stl deleted on ESP (FAT)
    CorruptBootStl,
    DeleteBcd,          // EFI/Microsoft/Boot/BCD deleted on ESP (FAT)
    CorruptBcd,
    MissingBootx64,     // EFI/Boot/bootx64.efi deleted on ESP (FAT)
    CorruptBootx64,
    FillEsp,            // allocate every free ESP cluster to a filler file
    StorageDriverRemoval, // rename storage .sys on overlay NTFS (v2.7.0)
    // Unsupported on purpose (reported, never faked).
    BitLockerPcr,         // needs TPM-sealed PCR state
    SecureBootRevokedShim,// boot image hash added to dbx at the SB gate (v2.6.1)
    CiPolicyActive,       // rename CiPolicies\Active .cip on overlay NTFS (v2.7.0)
};

struct FaultInfo {
    FaultScenario scenario = FaultScenario::None;
    const char* cli_name = "none";
    const char* description = "";
    bool supported = true;
    const char* unsupported_reason = ""; // when supported == false
    // Verdicts that count as "behaved as expected" for this scenario.
    std::vector<Verdict> expected;
    std::string expected_text; // human form, goes in the report
};

const std::vector<FaultInfo>& AllFaultScenarios();
const FaultInfo* FindFault(FaultScenario s);
bool ParseFault(const std::string& name, FaultScenario* out);
std::string FaultHelpText(); // for CLI --help, incl. unsupported + reasons

struct FaultResult {
    bool applied = false;
    bool unsupported = false;
    std::string detail; // what was actually changed (overlay only) / why not
};

// Config faults: mutate cfg (RAM/vCPU/RTC offset). Returns detail text.
// No-op (applied=false, detail="") for block-level scenarios.
FaultResult ApplyFaultToConfig(VmConfig& cfg, FaultScenario s);
// Block faults: write ONLY through `overlay` (a CoW overlay device wrapping
// a read-only base). The base is never written by construction — the caller
// must pass the overlay, and live-test/vm_machine do. Config scenarios are
// a no-op here. Unsupported scenarios return unsupported=true.
FaultResult ApplyFaultToOverlay(blk::IBlockDevice& overlay, FaultScenario s);
// Actual-vs-expected comparison line for the report.
bool FaultVerdictMatches(FaultScenario s, Verdict actual);

// ---------------------------------------------------- golden screenshot
struct BmpImage {
    uint32_t width = 0, height = 0;
    std::vector<uint32_t> bgra; // top-down BGRA8888
};
bool LoadBmp(const std::string& path_utf8, BmpImage* out, std::string* err = nullptr);
bool SaveBmp24(const std::string& path_utf8, const uint32_t* bgra,
               uint32_t w, uint32_t h, std::string* err = nullptr);

struct GoldenResult {
    bool compared = false;
    double diff_percent = 0.0;      // pixels differing beyond channel tolerance
    uint64_t diff_pixels = 0;
    uint64_t total_pixels = 0;
    bool size_mismatch = false;
    std::string detail;
};
// Compare a verdict frame (BGRA) against a golden BMP. If diff_bmp_path is
// non-empty, writes a diff image (red = changed, black = same).
GoldenResult CompareGolden(const uint32_t* bgra, uint32_t w, uint32_t h,
                           const BmpImage& golden,
                           const std::string& diff_bmp_path_utf8 = "");

// ------------------------------------------------- boot-time regression
struct BaselineStage { std::string stage; double t_seconds = 0.0; };
struct BaselineReport {
    std::vector<BaselineStage> stages;
    double duration_seconds = 0.0;
    std::string verdict;
};
// Minimal parser for our own live-test-report.json (timeline + duration).
bool ParseBaselineJson(const std::string& json, BaselineReport* out,
                       std::string* err = nullptr);
bool LoadBaselineFile(const std::string& path_utf8, BaselineReport* out,
                      std::string* err = nullptr);

struct RegressionResult {
    bool compared = false;
    bool regression = false;
    double max_slowdown_percent = 20.0;
    std::vector<std::string> lines; // per-stage comparison
    std::string detail;
};
// A stage regresses when it is >max_slowdown_percent slower than baseline
// AND at least 1.0 s slower in absolute terms (noise floor).
RegressionResult CompareBaseline(const LiveTestReport& current,
                                 const BaselineReport& baseline,
                                 double max_slowdown_percent);

// ------------------------------------------------------ log extraction
struct ExtractedLog {
    std::string guest_path; // path inside the disk (FAT volume)
    std::string host_path;  // where it was written (empty if not extracted)
    uint64_t size_bytes = 0;
    bool extracted = false;
    std::string note;       // found / not found / unsupported FS reason
};
struct ExtractResult {
    std::vector<ExtractedLog> entries;
    std::vector<std::string> notes; // per-volume FS notes (NTFS unsupported…)
    int found = 0;
};
// Walk FAT12/16/32 and NTFS volumes (GPT/MBR partitions or superfloppy)
// on `dev` (base+overlay view; read-only use) and copy known boot
// logs/dumps to out_dir_utf8: SrtTrail.txt, setupact.log, setuperr.log,
// ntbtlog.txt, BCD-Template.log, *.dmp under Minidump/, journal files,
// Panther logs. NTFS: read-only MFT parser (resident/non-resident data,
// directory indexes, attribute lists; compressed/encrypted/reparse
// reported per file). exFAT/ext4/APFS reported unsupported, not skipped.
ExtractResult ExtractLogs(blk::IBlockDevice& dev, const std::string& out_dir_utf8);

// ------------------------------------------------- Bare Metal Boot verdict
// One beginner sentence per verdict class + the next fix to try. Used by
// `noware-cli bare-metal` and the GUI Bare Metal Boot button/toast.
std::string BareMetalVerdictText(const LiveTestReport& r);

// ------------------------------------------- Secure Boot gate (v2.6.1)
// Scan the target ESP (FAT) for boot images (EFI/Boot/boot*.efi,
// EFI/Microsoft/Boot/bootmgfw.efi, shim/grub/systemd-boot style paths,
// then any *.efi under EFI/). Read-only on `dev` (base+overlay view).
struct EspBootImage {
    std::string path; // "EFI/Boot/bootx64.efi"
    std::vector<uint8_t> bytes;
    bool primary = false; // fallback/Microsoft/shim entry firmware tries first
};
std::vector<EspBootImage> ScanEspBootImages(blk::IBlockDevice& dev);

struct SecureBootGateResult {
    bool evaluated = false;   // ESP found + at least one boot image
    bool refused = false;     // primary image refused in Enforce mode
    std::vector<fwboot::SbDecision> decisions;
    std::string detail;
};
// Evaluate every ESP boot image; refused=true when a primary image is
// refused. host_trust(name,bytes) may verify Authenticode on Windows.
SecureBootGateResult EvaluateEspSecureBoot(
    blk::IBlockDevice& dev, const fwboot::SecureBootStore& store,
    const std::function<bool(const std::string&, const std::vector<uint8_t>&)>& host_trust);

// ------------------------------------------- legacy BIOS boot (v2.6.1)
struct BiosBootResult {
    bool started = false;     // boot sector/image loaded + executed
    bool halted = false;
    bool reboot_loop = false; // INT 19h more than the bounded retries
    uint8_t unsupported_opcode = 0;
    uint64_t instructions = 0;
    uint64_t disk_reads = 0, disk_writes = 0;
    std::string detail;       // capability/outcome, honest limits
    std::string vga_text;     // captured 80x25 text
    std::string serial;       // COM1 output
};
// Boot `dev` (base+overlay view; INT 13h writes go to the overlay via
// dev.Write) as legacy BIOS: MBR boot sector, or El Torito image when
// is_iso. Bounded by max_instructions and INT 19h retries.
BiosBootResult RunLegacyBiosBoot(blk::IBlockDevice& dev, bool is_iso,
                                 uint64_t max_instructions = 20000000);

// ---------------------------------------------------------- headless CI
// JUnit XML: one testcase per report; failure when ShouldFail(verdict) or
// the report carries a golden/baseline regression flag.
std::string ReportsToJUnit(const std::vector<LiveTestReport>& reports,
                           const std::vector<Verdict>& fail_on);
bool WriteTextFile(const std::string& path_utf8, const std::string& body,
                   std::string* err = nullptr);

} // namespace noware::livehw
