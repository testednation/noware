// NoWare Live Hardware Boot Test core (v2.4.0) — see live_hardware.h.
// Portable classifier/profile/report logic; Windows-only physical-disk
// enumeration + read-only open at the bottom, guarded by _WIN32.
#include "noware/live_hardware.h"
#include "noware/version.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#endif

namespace noware::livehw {
namespace {

std::string Lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}
bool Contains(const std::string& hay_lower, const char* needle) {
    return hay_lower.find(needle) != std::string::npos;
}
std::string Snippet(const std::string& text, const std::string& lower, const char* needle) {
    size_t pos = lower.find(needle);
    if (pos == std::string::npos) return needle;
    size_t begin = pos > 30 ? pos - 30 : 0;
    std::string s = text.substr(begin, 110);
    for (char& c : s) if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    return s;
}
std::string JsonEscape(const std::string& s) {
    std::string out;
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); out += b; }
                else out += (char)c;
        }
    }
    return out;
}
std::string JsonStrArray(const std::vector<std::string>& v, const char* indent) {
    std::string out = "[";
    for (size_t i = 0; i < v.size(); ++i) {
        if (i) out += ",";
        out += "\n"; out += indent; out += "  \""; out += JsonEscape(v[i]); out += "\"";
    }
    if (!v.empty()) { out += "\n"; out += indent; }
    out += "]";
    return out;
}

} // namespace

// ---------------------------------------------------------------- profiles
const char* ProfileName(HardwareProfile p) {
    switch (p) {
        case HardwareProfile::MirrorThisPC: return "mirror-this-pc";
        case HardwareProfile::StrictBareMetal: return "strict-bare-metal";
        case HardwareProfile::GenericUefi: return "generic-uefi";
        case HardwareProfile::LegacyBios: return "legacy-bios";
        case HardwareProfile::Win11Ready: return "win11-ready";
        case HardwareProfile::WinPeRecovery: return "winpe-recovery";
        case HardwareProfile::Linux: return "linux";
    }
    return "unknown";
}
const char* ProfileDisplayName(HardwareProfile p) {
    switch (p) {
        case HardwareProfile::MirrorThisPC: return "Mirror This PC";
        case HardwareProfile::StrictBareMetal: return "Strict Bare Metal";
        case HardwareProfile::GenericUefi: return "Generic UEFI";
        case HardwareProfile::LegacyBios: return "Legacy BIOS";
        case HardwareProfile::Win11Ready: return "Windows 11 Ready";
        case HardwareProfile::WinPeRecovery: return "WinPE / Recovery";
        case HardwareProfile::Linux: return "Linux";
    }
    return "Unknown";
}
const char* ProfileCliName(HardwareProfile p) {
    switch (p) {
        case HardwareProfile::MirrorThisPC: return "mirror";
        case HardwareProfile::StrictBareMetal: return "strict";
        case HardwareProfile::GenericUefi: return "uefi";
        case HardwareProfile::LegacyBios: return "bios";
        case HardwareProfile::Win11Ready: return "win11";
        case HardwareProfile::WinPeRecovery: return "winpe";
        case HardwareProfile::Linux: return "linux";
    }
    return "strict";
}
bool ParseProfile(const std::string& name, HardwareProfile* out) {
    std::string n = Lower(name);
    struct Row { const char* key; HardwareProfile p; };
    static const Row rows[] = {
        {"mirror", HardwareProfile::MirrorThisPC}, {"mirror-this-pc", HardwareProfile::MirrorThisPC},
        {"strict", HardwareProfile::StrictBareMetal}, {"strict-bare-metal", HardwareProfile::StrictBareMetal},
        {"bare-metal", HardwareProfile::StrictBareMetal}, {"baremetal", HardwareProfile::StrictBareMetal},
        {"uefi", HardwareProfile::GenericUefi}, {"generic-uefi", HardwareProfile::GenericUefi},
        {"bios", HardwareProfile::LegacyBios}, {"legacy", HardwareProfile::LegacyBios},
        {"legacy-bios", HardwareProfile::LegacyBios}, {"csm", HardwareProfile::LegacyBios},
        {"win11", HardwareProfile::Win11Ready}, {"win11-ready", HardwareProfile::Win11Ready},
        {"windows11", HardwareProfile::Win11Ready},
        {"winpe", HardwareProfile::WinPeRecovery}, {"recovery", HardwareProfile::WinPeRecovery},
        {"winpe-recovery", HardwareProfile::WinPeRecovery},
        {"linux", HardwareProfile::Linux},
    };
    for (const auto& r : rows) if (n == r.key) { if (out) *out = r.p; return true; }
    return false;
}
std::vector<HardwareProfile> AllProfiles() {
    return {HardwareProfile::MirrorThisPC, HardwareProfile::StrictBareMetal,
            HardwareProfile::GenericUefi, HardwareProfile::LegacyBios,
            HardwareProfile::Win11Ready, HardwareProfile::WinPeRecovery,
            HardwareProfile::Linux};
}

ProfileSpec SpecFor(HardwareProfile p) {
    ProfileSpec s;
    s.profile = p;
    switch (p) {
        case HardwareProfile::MirrorThisPC:
            s.uefi = true; s.secure_boot = true; s.tpm2 = true;
            s.storage_bus = "nvme"; s.nic = "e1000";
            s.min_memory_mb = 4096; s.min_vcpus = 2;
            s.plain_language = "Boots the disk as if it were plugged into a PC like this one: UEFI, Secure Boot, TPM 2.0, NVMe-class storage, wired network, USB and PS/2. No virtual-machine shortcuts.";
            break;
        case HardwareProfile::StrictBareMetal:
            s.uefi = true; s.secure_boot = true; s.tpm2 = true;
            s.storage_bus = "ahci"; s.nic = "e1000";
            s.min_memory_mb = 2048; s.min_vcpus = 2;
            s.plain_language = "The strictest test: UEFI with Secure Boot and TPM 2.0, only standard PC hardware Windows already has drivers for (AHCI/NVMe-class storage, e1000-class network, USB, PS/2). No virtio, no VMware/VirtualBox backdoors, no guest agent, no shared folders — so a missing storage or network driver shows up here exactly as it would on a real PC.";
            break;
        case HardwareProfile::GenericUefi:
            s.uefi = true; s.secure_boot = false; s.tpm2 = false;
            s.storage_bus = "ahci"; s.nic = "e1000";
            s.min_memory_mb = 1024; s.min_vcpus = 1;
            s.plain_language = "A plain modern UEFI PC without Secure Boot or TPM requirements. Good first check for any UEFI-bootable disk.";
            break;
        case HardwareProfile::LegacyBios:
            s.uefi = false; s.legacy_bios = true; s.secure_boot = false; s.tpm2 = false;
            s.storage_bus = "ide"; s.nic = "e1000";
            s.min_memory_mb = 512; s.min_vcpus = 1;
            s.plain_language = "An old-style BIOS (CSM/MBR) PC. Use for pre-UEFI installs, boot-sector media and DOS-era disks.";
            break;
        case HardwareProfile::Win11Ready:
            s.uefi = true; s.secure_boot = true; s.tpm2 = true;
            s.storage_bus = "nvme"; s.nic = "e1000";
            s.min_memory_mb = 4096; s.min_vcpus = 2;
            s.plain_language = "Checks the Windows 11 hardware bar: UEFI, Secure Boot capable, TPM 2.0, at least 4 GB RAM and 2 CPUs, NVMe-class storage.";
            break;
        case HardwareProfile::WinPeRecovery:
            s.uefi = true; s.secure_boot = false; s.tpm2 = false;
            s.storage_bus = "ahci"; s.nic = "e1000";
            s.min_memory_mb = 1024; s.min_vcpus = 1;
            s.plain_language = "Like booting Windows installation/recovery media (WinPE/WinRE): UEFI, standard storage and network, no extras. Proves the recovery environment can see the disk.";
            break;
        case HardwareProfile::Linux:
            s.uefi = true; s.secure_boot = false; s.tpm2 = false;
            s.storage_bus = "ahci"; s.nic = "e1000"; s.virtio_any = false;
            s.min_memory_mb = 1024; s.min_vcpus = 1;
            s.plain_language = "A generic UEFI PC for Linux: standard AHCI storage and e1000-class network so the distro's inbox drivers are what get tested, not virtio.";
            break;
    }
    return s;
}

AppliedProfile ApplyProfile(VmConfig& cfg, HardwareProfile p, bool force_cow) {
    ProfileSpec spec = SpecFor(p);
    AppliedProfile applied;
    applied.profile = p;
    auto& gaps = applied.gaps;
    auto& actual = applied.actual_devices;

    // Firmware (v2.6.0): OVMF UEFI, or CSM-style legacy BIOS real-mode
    // boot (soft-x86 engine, INT 10/13/16/1A/19) — the bios profile no
    // longer silently falls back to UEFI.
    if (spec.legacy_bios) {
        cfg.firmware = FirmwareMode::LegacyBios;
        actual.push_back("firmware: legacy BIOS/CSM real-mode boot (MBR/boot-sector at 0000:7C00, DL=0x80, INT 10h text, INT 13h CHS+EDD, El Torito ISO)");
        gaps.push_back("legacy BIOS limits: limited 16-bit instruction set (protected-mode boot code halts with an unsupported-opcode note), VGA text only (no graphics modes), no PnP/ACPI BIOS services, El Torito hard-disk emulation reported not booted");
    } else {
        cfg.firmware = FirmwareMode::Uefi;
        actual.push_back("firmware: OVMF UEFI (EDK2)");
    }
    cfg.enable_secure_boot = spec.secure_boot;
    if (spec.secure_boot && !spec.legacy_bios) {
        // Enforced at NoWare's pre-boot gate (hash db/dbx + Windows-host
        // WinVerifyTrust) before the VM starts; see firmware_boot.h.
        if (cfg.secure_boot_mode.empty()) cfg.secure_boot_mode = "enforce";
        actual.push_back("secure-boot: ENFORCED at NoWare pre-boot gate (ESP boot images hashed vs db/dbx; refused image never executes, exit 20)");
        gaps.push_back("Secure Boot limits: hash-based db/dbx in the portable core (no X.509 chain verification, no bundled Microsoft UEFI CA preset; Windows hosts also allow WinVerifyTrust-trusted signed images); OVMF NVRAM db/dbx not wired, so a passed bootloader chain-loading a second unsigned image is not stopped");
    } else {
        if (cfg.secure_boot_mode.empty()) cfg.secure_boot_mode = "off";
        actual.push_back("secure-boot: off");
    }
    cfg.enable_tpm2 = spec.tpm2;
    actual.push_back(spec.tpm2 ? "tpm: vTPM 2.0 CRB" : "tpm: none");
    if (spec.tpm2)
        gaps.push_back("vTPM 2.0 is a fresh NoWare TPM, not the target PC's TPM: BitLocker volumes sealed to the real TPM will ask for the recovery key (that still proves winload was reached)");

    // Storage: real AHCI (ICH9, storahci/ahci) and NVMe (stornvme/nvme)
    // controller models present the disk on the class the profile asks
    // for — a missing AHCI/NVMe boot driver now fails here exactly as on
    // bare metal. INTx only (no MSI/MSI-X yet); see docs/devices.md.
    std::string actual_bus = spec.storage_bus;
    if (spec.storage_bus == "ahci")
        actual.push_back("storage: AHCI (ICH9 8086:2922, storahci class) port 0, read-only base + CoW overlay");
    else if (spec.storage_bus == "nvme")
        actual.push_back("storage: NVMe (1B36:0010, stornvme class) namespace 1, read-only base + CoW overlay");
    else
        actual.push_back("storage: IDE (PIIX) primary master, read-only base + CoW overlay");

    // NIC: e1000 (82540EM) model, inbox e1g60x64/e1000 driver class,
    // backed by the same SLIRP NAT as virtio-net.
    if (spec.nic == "e1000") {
        cfg.enable_net = true;
        cfg.net_device = "e1000";
        actual.push_back("nic: e1000 (Intel 82540EM 8086:100E) + SLIRP NAT");
    } else if (spec.nic == "none") {
        cfg.enable_net = false; cfg.net_device = "none";
        actual.push_back("nic: none");
    } else {
        cfg.enable_net = true; cfg.net_device = spec.nic;
        actual.push_back("nic: " + spec.nic);
    }

    cfg.enable_usb_xhci = spec.xhci;
    actual.push_back(spec.xhci ? "usb: xHCI" : "usb: none");
    actual.push_back("input: PS/2 keyboard+mouse (i8042, IRQ1/12)");
    actual.push_back("display: Bochs/QEMU VGA GOP framebuffer (inbox basic-display class)");

    // Hypervisor-only devices: off unless the profile explicitly allows them.
    cfg.enable_balloon = spec.balloon;
    cfg.enable_vsock = spec.vsock;
    cfg.enable_virtio_scsi = spec.virtio_any;
    cfg.enable_virtio_fs = spec.shared_folders;
    cfg.enable_vbox_guest = spec.vbox_guest;
    cfg.enable_vmware_backdoor = spec.vmware_backdoor;
    if (!spec.virtio_any) {
        actual.push_back("virtio: none (no blk/scsi/net/fs/balloon/vsock/gpu)");
        actual.push_back("backdoors: VMware 0x5658 off, VirtualBox VMMDev off");
        actual.push_back("guest-agent/shared-folders: none");
    }
    if (spec.guest_agent)
        gaps.push_back("profile allows a guest agent; live-test never installs one (it would mask bare-metal driver gaps)");

    // RAM / vCPU floors (raise only, never lower the user's choice).
    if (cfg.memory_mb < spec.min_memory_mb) cfg.memory_mb = spec.min_memory_mb;
    if (cfg.vcpus < spec.min_vcpus) cfg.vcpus = spec.min_vcpus;

    // Disks: profile bus + the safety invariant.
    for (auto& da : cfg.disks) {
        da.bus = actual_bus;
        if (force_cow) {
            da.read_only = true;       // base opened read-only, always
            da.use_cow_overlay = true; // guest writes go to the overlay
        }
    }
    cfg.headless = true;
    return applied;
}

// ---------------------------------------------------------------- verdicts
const char* StageName(BootStage s) {
    switch (s) {
        case BootStage::None: return "none";
        case BootStage::Firmware: return "firmware";
        case BootStage::Bootloader: return "bootloader";
        case BootStage::Kernel: return "kernel";
        case BootStage::LogonDesktop: return "logon-desktop";
    }
    return "none";
}
const char* VerdictName(Verdict v) {
    switch (v) {
        case Verdict::PassProgressed: return "pass-progressed";
        case Verdict::Bsod: return "bsod";
        case Verdict::WindowsRecovery: return "windows-recovery";
        case Verdict::BootloaderMissing: return "bootloader-missing";
        case Verdict::NoBootableDevice: return "no-bootable-device";
        case Verdict::KernelPanic: return "kernel-panic";
        case Verdict::HungBlack: return "hung-black";
        case Verdict::TimeoutStillLoading: return "timeout-still-loading";
        case Verdict::BitLockerRecovery: return "bitlocker-recovery";
        case Verdict::StartFailed: return "start-failed";
        case Verdict::SecureBootViolation: return "secure-boot-violation";
    }
    return "unknown";
}
const char* VerdictDisplay(Verdict v) {
    switch (v) {
        case Verdict::PassProgressed: return "PASS - boot progressed";
        case Verdict::Bsod: return "BSOD (Windows bugcheck)";
        case Verdict::WindowsRecovery: return "Windows Recovery (WinRE)";
        case Verdict::BootloaderMissing: return "Bootloader missing / BCD error";
        case Verdict::NoBootableDevice: return "No bootable device";
        case Verdict::KernelPanic: return "Kernel panic";
        case Verdict::HungBlack: return "Hung (black screen, no activity)";
        case Verdict::TimeoutStillLoading: return "Timeout (still loading)";
        case Verdict::BitLockerRecovery: return "BitLocker recovery key prompt";
        case Verdict::StartFailed: return "Test could not start";
        case Verdict::SecureBootViolation: return "Secure Boot violation (boot image refused)";
    }
    return "Unknown";
}
int VerdictExitCode(Verdict v) {
    switch (v) {
        case Verdict::PassProgressed: return 0;
        case Verdict::Bsod: return 10;
        case Verdict::WindowsRecovery: return 11;
        case Verdict::BootloaderMissing: return 12;
        case Verdict::NoBootableDevice: return 13;
        case Verdict::KernelPanic: return 14;
        case Verdict::HungBlack: return 15;
        case Verdict::TimeoutStillLoading: return 16;
        case Verdict::BitLockerRecovery: return 17;
        case Verdict::StartFailed: return 18;
        case Verdict::SecureBootViolation: return 20;
    }
    return 1;
}
bool ParseVerdictName(const std::string& name, Verdict* out) {
    std::string n = Lower(name);
    struct Row { const char* key; Verdict v; };
    static const Row rows[] = {
        {"pass", Verdict::PassProgressed}, {"pass-progressed", Verdict::PassProgressed},
        {"bsod", Verdict::Bsod}, {"bugcheck", Verdict::Bsod},
        {"recovery", Verdict::WindowsRecovery}, {"windows-recovery", Verdict::WindowsRecovery},
        {"winre", Verdict::WindowsRecovery},
        {"bootloader", Verdict::BootloaderMissing}, {"bootloader-missing", Verdict::BootloaderMissing},
        {"bcd", Verdict::BootloaderMissing},
        {"no-boot", Verdict::NoBootableDevice}, {"no-bootable-device", Verdict::NoBootableDevice},
        {"panic", Verdict::KernelPanic}, {"kernel-panic", Verdict::KernelPanic},
        {"hang", Verdict::HungBlack}, {"hung", Verdict::HungBlack}, {"hung-black", Verdict::HungBlack},
        {"timeout", Verdict::TimeoutStillLoading}, {"timeout-still-loading", Verdict::TimeoutStillLoading},
        {"bitlocker", Verdict::BitLockerRecovery}, {"bitlocker-recovery", Verdict::BitLockerRecovery},
        {"start-failed", Verdict::StartFailed},
        {"secure-boot", Verdict::SecureBootViolation},
        {"secure-boot-violation", Verdict::SecureBootViolation},
    };
    for (const auto& r : rows) if (n == r.key) { if (out) *out = r.v; return true; }
    return false;
}
bool IsDefinitiveError(Verdict v) {
    return v == Verdict::Bsod || v == Verdict::BootloaderMissing ||
           v == Verdict::NoBootableDevice || v == Verdict::KernelPanic ||
           v == Verdict::BitLockerRecovery ||
           v == Verdict::SecureBootViolation;
}

namespace {
struct SigRow {
    const char* needle; const char* code; const char* name;
    Verdict verdict; const char* recommendation;
};
const SigRow kSignatures[] = {
    {"0xc0430001", "0xc0430001", "STATUS_INVALID_IMAGE_HASH / CiPolicy (boot.stl / Code Integrity policy failure)",
     Verdict::Bsod, "0xc0430001: check ESP free space, boot.stl / CiPolicies\\Active on the EFI partition, and that the ISO/OS build matches the installed policy set; try the winpe profile and inspect the kept overlay."},
    {"acpi_bios_error", "0x000000A5", "ACPI_BIOS_ERROR", Verdict::Bsod,
     "ACPI_BIOS_ERROR (0xA5): firmware ACPI tables are being rejected; capture the screenshot + serial log and compare against the generic-uefi profile."},
    {"0x000000a5", "0x000000A5", "ACPI_BIOS_ERROR", Verdict::Bsod,
     "ACPI_BIOS_ERROR (0xA5): firmware ACPI tables are being rejected; capture the screenshot + serial log."},
    {"inaccessible_boot_device", "0x0000007B", "INACCESSIBLE_BOOT_DEVICE", Verdict::Bsod,
     "INACCESSIBLE_BOOT_DEVICE (0x7B): the boot storage driver did not load for this controller class. On real hardware this is the classic AHCI/NVMe/RAID mode or missing inbox driver failure; inject the storage driver or match the controller mode."},
    {"0x0000007b", "0x0000007B", "INACCESSIBLE_BOOT_DEVICE", Verdict::Bsod,
     "INACCESSIBLE_BOOT_DEVICE (0x7B): boot storage driver missing for this controller class; inject the AHCI/NVMe driver or change controller mode."},
    {"critical_process_died", "0x000000EF", "CRITICAL_PROCESS_DIED", Verdict::Bsod,
     "CRITICAL_PROCESS_DIED (0xEF): system files/registry damage likely; run SFC/DISM offline from WinPE against the kept overlay copy, never the original."},
    {"system_thread_exception_not_handled", "0x1000007E", "SYSTEM_THREAD_EXCEPTION_NOT_HANDLED", Verdict::Bsod,
     "A boot-start driver threw an unhandled exception; note the .sys named on screen and try removing/replacing it in the overlay."},
    {"your pc ran into a problem", "BSOD", "Windows bugcheck screen", Verdict::Bsod,
     "Read the stop code on the screenshot; re-run with --keep-overlay to inspect dumps/logs the guest wrote."},
    {"bootmgr is missing", "BOOTMGR", "BOOTMGR is missing", Verdict::BootloaderMissing,
     "BOOTMGR missing: the active/boot partition has no boot manager. Repair with bcdboot from WinPE (on a copy/overlay first)."},
    {"bootmgr image is corrupt", "BOOTMGR", "BOOTMGR image is corrupt", Verdict::BootloaderMissing,
     "BOOTMGR corrupt: replace boot files with bcdboot from matching Windows media."},
    {"the boot configuration data", "BCD", "Boot Configuration Data error", Verdict::BootloaderMissing,
     "BCD error: rebuild the BCD (bcdboot / rebuildbcd) on a copy; check the ESP is FAT32 and not full."},
    {"0xc000000f", "0xc000000f", "STATUS_NO_SUCH_DEVICE (BCD/boot device not found)", Verdict::BootloaderMissing,
     "0xc000000f: BCD points at a device that is not present under this profile; check disk signature/GPT GUIDs after cloning."},
    {"0xc0000225", "0xc0000225", "STATUS_NOT_FOUND (required device inaccessible)", Verdict::BootloaderMissing,
     "0xc0000225: a required boot device is inaccessible; verify ESP + Windows partition are both on the target disk."},
    {"0xc0000098", "0xc0000098", "BCD does not contain valid OS entry", Verdict::BootloaderMissing,
     "0xc0000098: BCD has no valid OS entry; rebuild with bcdboot."},
    {"winload.efi", "winload", "winload.efi referenced in an error", Verdict::BootloaderMissing,
     "winload.efi error: check the file exists on the Windows partition and Secure Boot policy allows it."},
    {"no bootable device", "NO-BOOT", "No bootable device", Verdict::NoBootableDevice,
     "Firmware found nothing to boot: check GPT ESP (FAT32, EFI\\Boot\\bootx64.efi or Microsoft\\Boot\\bootmgfw.efi) or MBR active flag for BIOS disks."},
    {"no bootable medium", "NO-BOOT", "No bootable medium", Verdict::NoBootableDevice,
     "No bootable medium: verify the target actually contains an ESP/boot sector and try the other firmware profile (uefi vs bios)."},
    {"pxe-e61", "PXE-E61", "PXE media test failure (fell through to network boot)", Verdict::NoBootableDevice,
     "Fell through to PXE: no local boot entry was usable; check ESP/boot order."},
    {"kernel panic", "PANIC", "Linux kernel panic", Verdict::KernelPanic,
     "Kernel panic: read the panic line (often VFS: Unable to mount root fs = missing storage driver/initramfs modules for this controller)."},
    {"unable to mount root fs", "VFS", "VFS: Unable to mount root fs", Verdict::KernelPanic,
     "Root filesystem not found: initramfs lacks the storage driver for this controller class, or root= UUID changed after cloning."},
    {"bitlocker recovery", "BITLOCKER", "BitLocker recovery", Verdict::BitLockerRecovery,
     "BitLocker recovery prompt means winload.efi WAS reached and the volume is sealed to a different TPM/PCR state. Enter the 48-digit recovery key to continue the test, or suspend BitLocker on the real PC first. This is not a boot failure."},
    {"enter the recovery key", "BITLOCKER", "BitLocker recovery key prompt", Verdict::BitLockerRecovery,
     "Enter the 48-digit BitLocker recovery key to continue; the boot chain itself works."},
    {"secure boot violation", "SECURE-BOOT", "Secure Boot violation", Verdict::SecureBootViolation,
     "Secure Boot refused the boot image: enroll its hash (noware-cli secure-boot enroll) or use a properly signed bootloader; check dbx revocation."},
    {"invalid signature detected", "SECURE-BOOT", "Invalid signature detected (Secure Boot)", Verdict::SecureBootViolation,
     "Firmware rejected the boot image signature: enroll the hash or install a signed shim/bootloader."},
    {"security violation", "SECURE-BOOT", "Security Violation (Secure Boot)", Verdict::SecureBootViolation,
     "Secure Boot security violation: the boot image is unsigned, unenrolled or revoked (dbx)."},
    {"automatic repair", "WINRE", "Windows Automatic Repair", Verdict::WindowsRecovery,
     "Windows fell into Automatic Repair/WinRE: the boot chain works but Windows failed to start repeatedly. Check SrtTrail.txt in the kept overlay."},
    {"startup repair", "WINRE", "Startup Repair", Verdict::WindowsRecovery,
     "Startup Repair: inspect SrtTrail.txt / setup logs in the kept overlay."},
    {"choose an option", "WINRE", "WinRE 'Choose an option'", Verdict::WindowsRecovery,
     "WinRE menu reached: boot chain OK, Windows itself is not starting cleanly."},
};
} // namespace

std::vector<ErrorSignature> ScanTextForErrors(const std::string& text) {
    std::string lower = Lower(text);
    std::vector<ErrorSignature> out;
    for (const auto& row : kSignatures) {
        if (!Contains(lower, row.needle)) continue;
        bool dup = false;
        for (const auto& e : out) if (e.code == row.code && e.name == row.name) dup = true;
        if (dup) continue;
        // winload.efi alone is normal in verbose logs; only an error context counts.
        if (std::string(row.needle) == "winload.efi" &&
            !Contains(lower, "error") && !Contains(lower, "failed") &&
            !Contains(lower, "0xc000")) continue;
        ErrorSignature sig;
        sig.code = row.code; sig.name = row.name;
        sig.evidence = Snippet(text, lower, row.needle);
        sig.verdict = row.verdict;
        sig.recommendation = row.recommendation;
        out.push_back(std::move(sig));
    }
    return out;
}

BootStage StageFromText(const std::string& text) {
    std::string l = Lower(text);
    BootStage stage = BootStage::None;
    auto bump = [&](BootStage s, std::initializer_list<const char*> needles) {
        for (const char* n : needles) if (Contains(l, n)) {
            if ((int)s > (int)stage) stage = s;
            return;
        }
    };
    bump(BootStage::Firmware, {"edk ii", "ovmf", "tianocore", "uefi firmware",
                               "bios version", "seabios", "press f2", "boot menu",
                               "bdsdxe", "dxe core", "uefi interactive shell"});
    bump(BootStage::Bootloader, {"windows boot manager", "bootmgfw", "winload",
                                 "gnu grub", "grub loading", "systemd-boot",
                                 "refind", "bootmgr", "starting windows"});
    bump(BootStage::Kernel, {"ntoskrnl", "linux version", "kernel command line",
                             "loading initial ramdisk", "systemd[1]",
                             "microsoft (r) windows", "windows is loading files"});
    bump(BootStage::LogonDesktop, {"logonui", "welcome", "sign-in", "sign in",
                                   "login:", "desktop", "explorer.exe",
                                   "press ctrl+alt+del"});
    return stage;
}

// ------------------------------------------------------------- framebuffer
FrameStats AnalyzeFramebuffer(const uint32_t* bgra, uint32_t w, uint32_t h) {
    FrameStats st;
    st.width = w; st.height = h;
    if (!bgra || w == 0 || h == 0) return st;
    st.pixels = (uint64_t)w * h;
    uint64_t hash = 1469598103934665603ULL;
    const uint64_t step = st.pixels > 262144 ? st.pixels / 262144 : 1;
    for (uint64_t i = 0; i < st.pixels; ++i) {
        uint32_t px = bgra[i];
        uint32_t b = px & 0xFF, g = (px >> 8) & 0xFF, r = (px >> 16) & 0xFF;
        if (r > 24 || g > 24 || b > 24) st.non_black++;
        // Windows BSOD/WinRE blue: strong blue, weak red/green.
        if (b > 110 && b > r + 45 && b > g + 30) st.blue_dominant++;
        if (r > 200 && g > 200 && b > 200) st.whiteish++;
        if ((i % step) == 0) { hash ^= px; hash *= 1099511628211ULL; }
    }
    st.hash = hash;
    st.non_black_ratio = st.pixels ? (double)st.non_black / (double)st.pixels : 0.0;
    st.blue_ratio = st.pixels ? (double)st.blue_dominant / (double)st.pixels : 0.0;
    st.mostly_black = st.non_black_ratio < 0.002;
    // Blue screen: most lit pixels are blue and blue covers a real area.
    st.blue_screen = st.blue_ratio > 0.35 &&
                     st.non_black > 0 &&
                     (double)st.blue_dominant / (double)st.non_black > 0.65;
    return st;
}

// --------------------------------------------------------------- classifier
void BootClassifier::NoteStage(BootStage s, double t, const std::string& note) {
    if ((int)s <= (int)stage_) return;
    stage_ = s;
    timeline_.push_back({t, s, note});
}

void BootClassifier::Observe(const Observation& obs) {
    if (first_t_ < 0) { first_t_ = obs.t_seconds; last_activity_t_ = obs.t_seconds; }
    bool activity = false;

    if (!obs.serial_chunk.empty()) {
        activity = true;
        serial_all_ += obs.serial_chunk;
        if (serial_all_.size() > 262144) serial_all_.erase(0, serial_all_.size() - 262144);
        NoteStage(StageFromText(obs.serial_chunk), obs.t_seconds, "serial/debugcon marker");
        for (auto& sig : ScanTextForErrors(obs.serial_chunk)) {
            bool dup = false;
            for (const auto& e : errors_) if (e.code == sig.code && e.name == sig.name) dup = true;
            if (dup) continue;
            errors_.push_back(sig);
            timeline_.push_back({obs.t_seconds, stage_,
                                 std::string("error signature: ") + sig.code + " " + sig.name});
            if (IsDefinitiveError(sig.verdict) && !definitive_.has) {
                definitive_.has = true; definitive_.v = sig.verdict;
            }
            // Reaching these screens proves earlier stages worked.
            if (sig.verdict == Verdict::BitLockerRecovery ||
                sig.verdict == Verdict::WindowsRecovery ||
                sig.verdict == Verdict::Bsod)
                NoteStage(BootStage::Bootloader, obs.t_seconds,
                          "bootloader reached (proven by " + sig.code + ")");
            if (sig.verdict == Verdict::Bsod || sig.verdict == Verdict::KernelPanic)
                NoteStage(BootStage::Kernel, obs.t_seconds,
                          "kernel reached (proven by " + sig.code + ")");
        }
    }

    if (obs.has_frame && obs.frame.pixels > 0) {
        const FrameStats& f = obs.frame;
        if (!have_frame_hash_ || f.hash != last_frame_hash_) {
            activity = true;
            last_frame_hash_ = f.hash; have_frame_hash_ = true;
            if (f.blue_screen) {
                if (!saw_blue_screen_) {
                    saw_blue_screen_ = true;
                    timeline_.push_back({obs.t_seconds, stage_,
                        "blue-dominant framebuffer (BSOD or WinRE blue)"});
                }
            } else if (!f.mostly_black && f.non_black_ratio > 0.01) {
                if (!saw_graphical_progress_)
                    timeline_.push_back({obs.t_seconds, stage_,
                        "graphical framebuffer activity (non-black, non-blue, changing)"});
                saw_graphical_progress_ = true;
                if (stage_ == BootStage::None)
                    NoteStage(BootStage::Firmware, obs.t_seconds, "first graphical output");
            }
        }
        if (f.mostly_black) saw_black_frame_ = true;
    }

    uint64_t disk_total = obs.disk_reads + obs.disk_writes;
    if (disk_total > last_disk_total_) { activity = true; last_disk_total_ = disk_total; }
    if (obs.vm_exits > last_exits_) {
        // Exits alone (timer/HLT churn) are weak activity: only count a
        // meaningful burst so a hung guest spinning on HLT still stalls.
        if (obs.vm_exits - last_exits_ > 5000) activity = true;
        last_exits_ = obs.vm_exits;
    }
    if (activity) last_activity_t_ = obs.t_seconds;
}

bool BootClassifier::Stalled(double now_seconds) const {
    if (first_t_ < 0) return false;
    return (now_seconds - last_activity_t_) >= stall_seconds_;
}

std::string BootClassifier::SerialTail(size_t max_chars) const {
    if (serial_all_.size() <= max_chars) return serial_all_;
    return serial_all_.substr(serial_all_.size() - max_chars);
}

Verdict BootClassifier::Finalize(bool timed_out, double now_seconds) const {
    if (definitive_.has) return definitive_.v;
    // Recovery text is not "definitive" for early-stop (user may navigate
    // WinRE), but it is the verdict if that is where boot ended.
    for (const auto& e : errors_)
        if (e.verdict == Verdict::WindowsRecovery) return Verdict::WindowsRecovery;
    if (saw_blue_screen_) {
        // Blue + kernel stage = BSOD; blue without kernel proof is most
        // often WinRE/recovery blue. Either way it did not progress.
        return (int)stage_ >= (int)BootStage::Kernel ? Verdict::Bsod
                                                     : Verdict::WindowsRecovery;
    }
    if ((int)stage_ >= (int)BootStage::Kernel) return Verdict::PassProgressed;
    if (saw_graphical_progress_ && (int)stage_ >= (int)BootStage::Bootloader)
        return Verdict::PassProgressed;
    if (Stalled(now_seconds) || (!timed_out && saw_black_frame_ && !saw_graphical_progress_))
        return Verdict::HungBlack;
    if (timed_out) {
        // Still changing at the deadline = loading; frozen black = hung.
        if (saw_graphical_progress_ || (now_seconds - last_activity_t_) < stall_seconds_)
            return Verdict::TimeoutStillLoading;
        return Verdict::HungBlack;
    }
    return saw_graphical_progress_ ? Verdict::PassProgressed
                                   : Verdict::TimeoutStillLoading;
}

// ------------------------------------------------------------------ report
std::vector<std::string> RecommendationsFor(Verdict v,
                                            const std::vector<ErrorSignature>& errors) {
    std::vector<std::string> out;
    for (const auto& e : errors)
        if (!e.recommendation.empty() &&
            std::find(out.begin(), out.end(), e.recommendation) == out.end())
            out.push_back(e.recommendation);
    switch (v) {
        case Verdict::PassProgressed:
            out.push_back("Boot progressed under bare-metal-class hardware. Re-run with --profile strict if this was a gentler profile, and keep the report/screenshot as the golden baseline.");
            break;
        case Verdict::HungBlack:
            out.push_back("Hung on a black screen: try --seconds 180 (slow first boot / driver install), the uefi vs bios profile matching the install, and check the screenshot + serial tail for the last stage reached.");
            break;
        case Verdict::TimeoutStillLoading:
            out.push_back("Still loading at the deadline: re-run with a longer --seconds; if it never settles, compare stage timestamps against a known-good disk (boot-time regression).");
            break;
        case Verdict::NoBootableDevice:
            out.push_back("Verify the ESP/boot sector exists and matches the profile firmware (UEFI needs GPT ESP + bootx64.efi/bootmgfw.efi; BIOS needs MBR + active partition).");
            break;
        case Verdict::SecureBootViolation:
            out.push_back("Secure Boot refused the boot image before it ran. Enroll its SHA-256 in db (noware-cli secure-boot enroll --store <file> --efi <image>), remove it from dbx if revoked by mistake, use a signed bootloader, or re-run with --secure-boot setup to observe without enforcing.");
            break;
        case Verdict::StartFailed:
            out.push_back("The test itself could not start (target unreadable, firmware missing, or no accelerator). Fix that first; no boot verdict was reached.");
            break;
        default: break;
    }
    return out;
}

std::string ReportToJson(const LiveTestReport& r) {
    std::string o;
    o += "{\n";
    o += "  \"tool\": \"noware live-test\",\n";
    o += "  \"noware_version\": \"" NOWARE_VERSION_STR "\",\n";
    o += "  \"target\": \"" + JsonEscape(r.target) + "\",\n";
    o += "  \"target_kind\": \"" + JsonEscape(r.target_kind) + "\",\n";
    o += "  \"target_detail\": \"" + JsonEscape(r.target_detail) + "\",\n";
    o += std::string("  \"target_is_system_disk\": ") + (r.target_is_system_disk ? "true" : "false") + ",\n";
    o += "  \"profile\": \"" + std::string(ProfileName(r.profile)) + "\",\n";
    o += "  \"profile_cli\": \"" + std::string(ProfileCliName(r.profile)) + "\",\n";
    o += "  \"actual_devices\": " + JsonStrArray(r.actual_devices, "  ") + ",\n";
    o += "  \"profile_gaps\": " + JsonStrArray(r.profile_gaps, "  ") + ",\n";
    o += "  \"verdict\": \"" + std::string(VerdictName(r.verdict)) + "\",\n";
    o += "  \"verdict_display\": \"" + JsonEscape(VerdictDisplay(r.verdict)) + "\",\n";
    o += "  \"exit_code\": " + std::to_string(VerdictExitCode(r.verdict)) + ",\n";
    o += "  \"furthest_stage\": \"" + std::string(StageName(r.furthest_stage)) + "\",\n";
    o += "  \"duration_seconds\": " + std::to_string(r.duration_seconds) + ",\n";
    o += "  \"memory_mb\": " + std::to_string(r.memory_mb) + ",\n";
    o += "  \"vcpus\": " + std::to_string(r.vcpus) + ",\n";
    o += "  \"overlay_mode\": \"" + JsonEscape(r.overlay_mode) + "\",\n";
    o += "  \"overlay_writes\": " + std::to_string(r.overlay_writes) + ",\n";
    o += "  \"overlay_write_bytes\": " + std::to_string(r.overlay_write_bytes) + ",\n";
    o += "  \"screenshots\": " + JsonStrArray(r.screenshots, "  ") + ",\n";
    o += "  \"timeline\": [";
    for (size_t i = 0; i < r.timeline.size(); ++i) {
        const auto& e = r.timeline[i];
        if (i) o += ",";
        char tb[32]; std::snprintf(tb, sizeof tb, "%.1f", e.t_seconds);
        o += "\n    {\"t_seconds\": "; o += tb;
        o += ", \"stage\": \""; o += StageName(e.stage);
        o += "\", \"note\": \""; o += JsonEscape(e.note); o += "\"}";
    }
    if (!r.timeline.empty()) o += "\n  ";
    o += "],\n";
    o += "  \"errors\": [";
    for (size_t i = 0; i < r.errors.size(); ++i) {
        const auto& e = r.errors[i];
        if (i) o += ",";
        o += "\n    {\"code\": \""; o += JsonEscape(e.code);
        o += "\", \"name\": \""; o += JsonEscape(e.name);
        o += "\", \"verdict\": \""; o += VerdictName(e.verdict);
        o += "\", \"evidence\": \""; o += JsonEscape(e.evidence); o += "\"}";
    }
    if (!r.errors.empty()) o += "\n  ";
    o += "],\n";
    if (!r.second_target.empty()) {
        o += "  \"second_target\": \"" + JsonEscape(r.second_target) + "\",\n";
        o += "  \"second_target_detail\": \"" + JsonEscape(r.second_target_detail) + "\",\n";
        o += std::string("  \"second_target_is_system_disk\": ") +
             (r.second_target_is_system_disk ? "true" : "false") + ",\n";
    }
    if (!r.fault_scenario.empty()) {
        o += "  \"fault_scenario\": \"" + JsonEscape(r.fault_scenario) + "\",\n";
        o += "  \"fault_detail\": \"" + JsonEscape(r.fault_detail) + "\",\n";
        o += "  \"fault_expected\": \"" + JsonEscape(r.fault_expected) + "\",\n";
        o += std::string("  \"fault_unsupported\": ") + (r.fault_unsupported ? "true" : "false") + ",\n";
        o += std::string("  \"fault_matches_expected\": ") + (r.fault_matches_expected ? "true" : "false") + ",\n";
    }
    if (r.golden_diff_percent >= 0) {
        o += "  \"golden_path\": \"" + JsonEscape(r.golden_path) + "\",\n";
        o += "  \"golden_diff_percent\": " + std::to_string(r.golden_diff_percent) + ",\n";
        o += "  \"golden_threshold_percent\": " + std::to_string(r.golden_threshold_percent) + ",\n";
        o += std::string("  \"golden_exceeded\": ") + (r.golden_exceeded ? "true" : "false") + ",\n";
        o += "  \"golden_diff_bmp\": \"" + JsonEscape(r.golden_diff_bmp) + "\",\n";
    }
    if (!r.baseline_path.empty()) {
        o += "  \"baseline_path\": \"" + JsonEscape(r.baseline_path) + "\",\n";
        o += std::string("  \"baseline_regression\": ") + (r.baseline_regression ? "true" : "false") + ",\n";
        o += "  \"baseline_lines\": " + JsonStrArray(r.baseline_lines, "  ") + ",\n";
    }
    if (!r.extracted_logs.empty())
        o += "  \"extracted_logs\": " + JsonStrArray(r.extracted_logs, "  ") + ",\n";
    if (!r.secure_boot_mode.empty()) {
        o += "  \"secure_boot_mode\": \"" + JsonEscape(r.secure_boot_mode) + "\",\n";
        o += "  \"secure_boot_decisions\": " + JsonStrArray(r.secure_boot_decisions, "  ") + ",\n";
    }
    if (!r.bios_detail.empty())
        o += "  \"bios_detail\": \"" + JsonEscape(r.bios_detail) + "\",\n";
    if (!r.bios_vga_text.empty())
        o += "  \"bios_vga_text\": \"" + JsonEscape(r.bios_vga_text) + "\",\n";
    o += "  \"warnings\": " + JsonStrArray(r.warnings, "  ") + ",\n";
    o += "  \"recommendations\": " + JsonStrArray(r.recommendations, "  ") + ",\n";
    o += "  \"serial_tail\": \"" + JsonEscape(r.serial_tail) + "\"\n";
    o += "}\n";
    return o;
}

std::string ReportToText(const LiveTestReport& r) {
    std::string o;
    char buf[512];
    o += "NoWare Live Hardware Boot Test report (v" NOWARE_VERSION_STR ")\n";
    o += "==============================================================\n";
    o += "Target        : " + r.target + " (" + r.target_kind + ")\n";
    if (!r.target_detail.empty()) o += "Target detail : " + r.target_detail + "\n";
    if (r.target_is_system_disk)
        o += "WARNING       : target is the RUNNING system disk. The real disk is opened\n"
             "                read-only and never written, but Windows keeps writing to it\n"
             "                during the test, so the snapshot can be inconsistent.\n"
             "                Prefer a USB/offline disk for a trustworthy verdict.\n";
    o += "Profile       : " + std::string(ProfileDisplayName(r.profile)) +
         " (--profile " + ProfileCliName(r.profile) + ")\n";
    o += "Safety        : base opened READ-ONLY; all guest writes went to the CoW overlay (" +
         r.overlay_mode + "). The real target was not written.\n";
    std::snprintf(buf, sizeof buf, "Resources     : %llu MB RAM, %u vCPU(s), ran %.1f s\n",
                  (unsigned long long)r.memory_mb, r.vcpus, r.duration_seconds);
    o += buf;
    o += "\nVerdict       : " + std::string(VerdictDisplay(r.verdict)) +
         "  [" + VerdictName(r.verdict) + ", exit code " +
         std::to_string(VerdictExitCode(r.verdict)) + "]\n";
    o += "Furthest stage: " + std::string(StageName(r.furthest_stage)) +
         "  (firmware -> bootloader -> kernel -> logon-desktop)\n";
    std::snprintf(buf, sizeof buf, "Overlay writes: %llu write(s), %llu byte(s) absorbed by overlay\n",
                  (unsigned long long)r.overlay_writes,
                  (unsigned long long)r.overlay_write_bytes);
    o += buf;

    o += "\nActual devices presented:\n";
    for (const auto& d : r.actual_devices) o += "  - " + d + "\n";
    if (!r.profile_gaps.empty()) {
        o += "\nProfile-vs-actual gaps (honest limits of this test):\n";
        for (const auto& g : r.profile_gaps) o += "  ! " + g + "\n";
    }
    o += "\nBoot timeline:\n";
    if (r.timeline.empty()) o += "  (no stage markers observed)\n";
    for (const auto& e : r.timeline) {
        std::snprintf(buf, sizeof buf, "  [%6.1f s] %-14s %s\n", e.t_seconds,
                      StageName(e.stage), e.note.c_str());
        o += buf;
    }
    if (!r.errors.empty()) {
        o += "\nError signatures found:\n";
        for (const auto& e : r.errors)
            o += "  - " + e.code + " " + e.name + "\n      evidence: " + e.evidence + "\n";
    }
    if (!r.screenshots.empty()) {
        o += "\nScreenshots:\n";
        for (const auto& s : r.screenshots) o += "  - " + s + "\n";
    }
    if (!r.second_target.empty())
        o += "Second target : " + r.second_target + " (" + r.second_target_detail + ")" +
             (r.second_target_is_system_disk ? " [RUNNING SYSTEM DISK]" : "") + "\n";
    if (!r.fault_scenario.empty()) {
        o += "\nFault injection (overlay/config only, base never written):\n";
        o += "  scenario: " + r.fault_scenario + (r.fault_unsupported ? " [UNSUPPORTED]" : "") + "\n";
        o += "  applied : " + r.fault_detail + "\n";
        o += "  expected: " + r.fault_expected + "\n";
        o += std::string("  actual verdict matches expected: ") +
             (r.fault_matches_expected ? "yes" : "NO") + "\n";
    }
    if (r.golden_diff_percent >= 0) {
        std::snprintf(buf, sizeof buf,
                      "\nGolden screenshot: %.3f%% pixels differ from %s (threshold %.3f%%)%s\n",
                      r.golden_diff_percent, r.golden_path.c_str(),
                      r.golden_threshold_percent,
                      r.golden_exceeded ? "  <-- EXCEEDED" : "");
        o += buf;
        if (!r.golden_diff_bmp.empty()) o += "  diff image: " + r.golden_diff_bmp + "\n";
    }
    if (!r.baseline_path.empty()) {
        o += "\nBoot-time baseline (" + r.baseline_path + "):\n";
        for (const auto& l : r.baseline_lines) o += "  " + l + "\n";
    }
    if (!r.extracted_logs.empty()) {
        o += "\nExtracted logs:\n";
        for (const auto& l : r.extracted_logs) o += "  - " + l + "\n";
    }
    if (!r.secure_boot_mode.empty()) {
        o += "\nSecure Boot (mode: " + r.secure_boot_mode + "):\n";
        for (const auto& d : r.secure_boot_decisions) o += "  - " + d + "\n";
        if (r.secure_boot_decisions.empty())
            o += "  - (no ESP boot images found to evaluate)\n";
    }
    if (!r.bios_detail.empty())
        o += "\nLegacy BIOS: " + r.bios_detail + "\n";
    if (!r.bios_vga_text.empty())
        o += "BIOS VGA text:\n" + r.bios_vga_text + "\n";
    if (!r.warnings.empty()) {
        o += "\nWarnings:\n";
        for (const auto& w : r.warnings) o += "  ! " + w + "\n";
    }
    if (!r.recommendations.empty()) {
        o += "\nRecommendations / next fix:\n";
        for (const auto& rec : r.recommendations) o += "  * " + rec + "\n";
    }
    if (!r.serial_tail.empty()) {
        o += "\nSerial/debugcon tail:\n";
        o += r.serial_tail;
        if (o.back() != '\n') o += "\n";
    }
    return o;
}

bool WriteReportFiles(const std::string& dir_utf8, const LiveTestReport& r, std::string* err) {
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::u8path(dir_utf8), ec);
    auto write_one = [&](const char* name, const std::string& body) {
        std::filesystem::path p = std::filesystem::u8path(dir_utf8) / name;
        std::ofstream f(p, std::ios::binary);
        if (!f) { if (err) *err = "cannot write " + p.string(); return false; }
        f << body;
        return (bool)f;
    };
    return write_one("live-test-report.json", ReportToJson(r)) &&
           write_one("live-test-report.txt", ReportToText(r));
}

std::vector<Verdict> ParseFailOn(const std::string& csv, bool* ok) {
    std::vector<Verdict> out;
    if (ok) *ok = true;
    size_t pos = 0;
    while (pos <= csv.size()) {
        size_t comma = csv.find(',', pos);
        std::string tok = csv.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        // trim
        size_t b = tok.find_first_not_of(" \t");
        size_t e = tok.find_last_not_of(" \t");
        tok = (b == std::string::npos) ? "" : tok.substr(b, e - b + 1);
        if (!tok.empty()) {
            Verdict v;
            if (ParseVerdictName(tok, &v)) out.push_back(v);
            else if (ok) *ok = false;
        }
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    return out;
}
bool ShouldFail(Verdict v, const std::vector<Verdict>& fail_on) {
    if (fail_on.empty()) return v != Verdict::PassProgressed;
    return std::find(fail_on.begin(), fail_on.end(), v) != fail_on.end();
}

// ------------------------------------------------------- physical disk I/O
int ParsePhysicalDrivePath(const std::wstring& path) {
    // Accept: \\.\PhysicalDriveN, \\?\PhysicalDriveN, PhysicalDriveN
    std::wstring p = path;
    auto lower_w = [](std::wstring s) {
        for (auto& c : s) if (c >= L'A' && c <= L'Z') c = (wchar_t)(c + 32);
        return s;
    };
    std::wstring l = lower_w(p);
    const std::wstring key = L"physicaldrive";
    size_t pos = l.find(key);
    if (pos == std::wstring::npos) return -1;
    // Prefix must be empty or a device-namespace prefix.
    std::wstring prefix = l.substr(0, pos);
    if (!prefix.empty() && prefix != L"\\\\.\\" && prefix != L"\\\\?\\") return -1;
    std::wstring rest = l.substr(pos + key.size());
    if (rest.empty() || rest.size() > 3) return -1;
    int n = 0;
    for (wchar_t c : rest) {
        if (c < L'0' || c > L'9') return -1;
        n = n * 10 + (c - L'0');
    }
    if (n > 255) return -1;
    return n;
}
bool IsPhysicalDrivePath(const std::wstring& path) {
    return ParsePhysicalDrivePath(path) >= 0;
}

#ifdef _WIN32
namespace {
std::string TrimAscii(const char* s, size_t max_len) {
    std::string out;
    for (size_t i = 0; i < max_len && s[i]; ++i) out += s[i];
    size_t b = out.find_first_not_of(" \t");
    size_t e = out.find_last_not_of(" \t");
    return b == std::string::npos ? "" : out.substr(b, e - b + 1);
}
const char* BusName(int bus) {
    switch (bus) {
        case 1: return "SCSI"; case 2: return "ATAPI"; case 3: return "ATA";
        case 7: return "USB"; case 8: return "RAID"; case 10: return "SAS";
        case 11: return "SATA"; case 12: return "SD"; case 13: return "MMC";
        case 16: return "NVMe"; case 17: return "SCM"; case 18: return "UFS";
        default: return "unknown";
    }
}
// Which physical drive hosts a volume path like "C:\"? -1 if unknown.
int DriveNumberForVolume(const std::wstring& volume_root) {
    std::wstring dev = L"\\\\.\\" + volume_root.substr(0, 2); // \\.\C:
    HANDLE h = CreateFileW(dev.c_str(), 0,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return -1;
    VOLUME_DISK_EXTENTS ext{};
    DWORD bytes = 0;
    int n = -1;
    if (DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0,
                        &ext, sizeof ext, &bytes, nullptr) &&
        ext.NumberOfDiskExtents > 0)
        n = (int)ext.Extents[0].DiskNumber;
    CloseHandle(h);
    return n;
}
} // namespace

bool ProbePhysicalDisk(int number, PhysicalDiskInfo* out, std::string* err) {
    PhysicalDiskInfo info;
    info.number = number;
    info.path = L"\\\\.\\PhysicalDrive" + std::to_wstring(number);
    // READ-ONLY probe handle. Never GENERIC_WRITE anywhere in live-test.
    HANDLE h = CreateFileW(info.path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (err) *err = "CreateFileW " + std::to_string(number) +
                        " failed (Win32 error " + std::to_string(GetLastError()) +
                        "; physical disks usually need an elevated prompt)";
        if (out) { info.error = err ? *err : "open failed"; *out = info; }
        return false;
    }
    DWORD bytes = 0;
    GET_LENGTH_INFORMATION len{};
    if (DeviceIoControl(h, IOCTL_DISK_GET_LENGTH_INFO, nullptr, 0,
                        &len, sizeof len, &bytes, nullptr))
        info.size_bytes = (uint64_t)len.Length.QuadPart;
    DISK_GEOMETRY_EX geo{};
    if (DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, nullptr, 0,
                        &geo, sizeof geo, &bytes, nullptr)) {
        info.sector_size = geo.Geometry.BytesPerSector ? geo.Geometry.BytesPerSector : 512;
        if (info.size_bytes == 0) info.size_bytes = (uint64_t)geo.DiskSize.QuadPart;
    }
    // Model / serial / bus via storage descriptor query.
    STORAGE_PROPERTY_QUERY query{};
    query.PropertyId = StorageDeviceProperty;
    query.QueryType = PropertyStandardQuery;
    std::vector<uint8_t> buf(4096);
    if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof query,
                        buf.data(), (DWORD)buf.size(), &bytes, nullptr) &&
        bytes >= sizeof(STORAGE_DEVICE_DESCRIPTOR)) {
        auto* d = reinterpret_cast<STORAGE_DEVICE_DESCRIPTOR*>(buf.data());
        info.removable = d->RemovableMedia != FALSE;
        info.bus = BusName((int)d->BusType);
        if (d->ProductIdOffset && d->ProductIdOffset < bytes)
            info.model = TrimAscii((const char*)buf.data() + d->ProductIdOffset,
                                   bytes - d->ProductIdOffset);
        if (d->SerialNumberOffset && d->SerialNumberOffset < bytes)
            info.serial = TrimAscii((const char*)buf.data() + d->SerialNumberOffset,
                                    bytes - d->SerialNumberOffset);
        if (d->VendorIdOffset && d->VendorIdOffset < bytes) {
            std::string vendor = TrimAscii((const char*)buf.data() + d->VendorIdOffset,
                                           bytes - d->VendorIdOffset);
            if (!vendor.empty() && info.model.rfind(vendor, 0) != 0)
                info.model = vendor + " " + info.model;
        }
    }
    CloseHandle(h);

    wchar_t win_dir[MAX_PATH]{};
    if (GetWindowsDirectoryW(win_dir, MAX_PATH) >= 3)
        info.is_system_disk = DriveNumberForVolume(win_dir) == number;
    wchar_t sys_dir[MAX_PATH]{};
    if (GetSystemDirectoryW(sys_dir, MAX_PATH) >= 3)
        info.is_boot_disk = DriveNumberForVolume(sys_dir) == number;
    if (out) *out = info;
    return true;
}

std::vector<PhysicalDiskInfo> EnumeratePhysicalDisks(std::string* err) {
    std::vector<PhysicalDiskInfo> out;
    for (int n = 0; n < 64; ++n) {
        PhysicalDiskInfo info;
        std::string perr;
        if (ProbePhysicalDisk(n, &info, &perr)) out.push_back(info);
    }
    if (out.empty() && err)
        *err = "no physical disks could be probed (run elevated; Win32 error " +
               std::to_string(GetLastError()) + ")";
    return out;
}

std::unique_ptr<blk::IBlockDevice> OpenPhysicalDiskReadOnly(
    const std::wstring& path, std::string* err) {
    return blk::OpenPhysicalDiskReadOnly(path, err);
}

#else // !_WIN32
bool ProbePhysicalDisk(int, PhysicalDiskInfo*, std::string* err) {
    if (err) *err = "physical-disk probing is Windows-only (\\\\.\\PhysicalDriveN)";
    return false;
}
std::vector<PhysicalDiskInfo> EnumeratePhysicalDisks(std::string* err) {
    if (err) *err = "physical-disk enumeration is Windows-only (\\\\.\\PhysicalDriveN); use --image on this OS";
    return {};
}
#endif

} // namespace noware::livehw
