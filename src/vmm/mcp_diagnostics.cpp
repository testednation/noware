// NoWare Live AI / MCP Guest Crash & BSOD Diagnostics Engine (src/vmm/mcp_diagnostics.cpp)
// Analyzes guest serial/console logs for Windows BSOD stop codes, UEFI Secure Boot
// failures, and Linux kernel panics to provide structured root-cause JSON for MCP agents.

#include "noware/v212_features.h"
#include <algorithm>
#include <cctype>
#include <sstream>

namespace noware::mcp_diag {

namespace {
std::string ToLower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}
std::string JsonEsc(const std::string& s) {
    std::string o;
    o.reserve(s.size() + 16);
    for (unsigned char c : s) {
        if (c == '"') o += "\\\"";
        else if (c == '\\') o += "\\\\";
        else if (c == '\n') o += "\\n";
        else if (c == '\r') o += "\\r";
        else o.push_back((char)c);
    }
    return o;
}
} // namespace

CrashDiagnosis DiagnoseSerialLog(const std::string& serial_log) {
    CrashDiagnosis d{};
    std::string low = ToLower(serial_log);

    if (low.find("inaccessible_boot_device") != std::string::npos ||
        low.find("0x0000007b") != std::string::npos ||
        low.find("stop: 0x0000007b") != std::string::npos) {
        d.crash_detected = true;
        d.os_kind = "Windows";
        d.stop_code = "0x0000007B (INACCESSIBLE_BOOT_DEVICE)";
        d.summary = "Windows storage boot controller driver missing or mismatched (AHCI vs NVMe vs RAID).";
        d.recommendation = "Re-test with matching storage bus (--profile strict for AHCI or --profile win11 for NVMe) or inject inbox storahci/stornvme boot-start driver.";
        return d;
    }
    if (low.find("0xc0430001") != std::string::npos ||
        low.find("secure boot violation") != std::string::npos ||
        low.find("code integrity") != std::string::npos) {
        d.crash_detected = true;
        d.os_kind = "UEFI / Windows";
        d.stop_code = "0xC0430001 (CODE_INTEGRITY / SECURE_BOOT_VIOLATION)";
        d.summary = "UEFI Secure Boot or Windows Code Integrity rejected an unsigned/revoked boot binary or CI policy.";
        d.recommendation = "Enroll the signer CA with 'noware-cli secure-boot enroll' or inspect dbx/CiPolicies\\Active.";
        return d;
    }
    if (low.find("0xc000000f") != std::string::npos ||
        low.find("0xc0000034") != std::string::npos ||
        low.find("boot configuration data") != std::string::npos) {
        d.crash_detected = true;
        d.os_kind = "Windows";
        d.stop_code = "0xC000000F / 0xC0000034 (BCD_BOOT_FAILURE)";
        d.summary = "Windows Boot Configuration Data (BCD) is corrupt or references a missing partition GUID.";
        d.recommendation = "Verify ESP partition GUID and rebuild BCD via 'bcdboot C:\\Windows /s S: /f UEFI'.";
        return d;
    }
    if (low.find("kernel panic") != std::string::npos ||
        low.find("not syncing") != std::string::npos) {
        d.crash_detected = true;
        d.os_kind = "Linux";
        d.stop_code = "LINUX_KERNEL_PANIC";
        d.summary = "Linux guest hit a fatal kernel panic (likely missing initramfs/root block driver or VFS mount failure).";
        d.recommendation = "Verify root= kernel parameter, VirtIO/AHCI/NVMe initrd modules, and check serial stack trace.";
        return d;
    }
    if (low.find("out of memory: killed process") != std::string::npos ||
        low.find("oom-killer") != std::string::npos) {
        d.crash_detected = true;
        d.os_kind = "Linux";
        d.stop_code = "LINUX_OOM_KILLER";
        d.summary = "Guest exhausted RAM and invoked the Linux OOM killer.";
        d.recommendation = "Increase VM memory allocation (e.g. 'noware-hyperv set-vmmemory <vm> 4096').";
        return d;
    }
    if (low.find("critical_process_died") != std::string::npos ||
        low.find("0x000000ef") != std::string::npos) {
        d.crash_detected = true;
        d.os_kind = "Windows";
        d.stop_code = "0x000000EF (CRITICAL_PROCESS_DIED)";
        d.summary = "Critical Windows user-mode process terminated unexpectedly during boot.";
        d.recommendation = "Extract SrtTrail.txt and minidumps from the CoW overlay via --extract-logs.";
        return d;
    }

    d.crash_detected = false;
    d.os_kind = (low.find("linux") != std::string::npos) ? "Linux"
              : (low.find("windows") != std::string::npos || low.find("uefi") != std::string::npos) ? "Windows/UEFI"
              : "Unknown";
    d.stop_code = "NONE";
    d.summary = "No BSOD, kernel panic, or Secure Boot failure signature detected in serial log.";
    d.recommendation = "Guest appears healthy; inspect framebuffer screenshot if UI appears stalled.";
    return d;
}

std::string FormatDiagnosisJson(const CrashDiagnosis& d) {
    std::ostringstream os;
    os << "{\"crash_detected\":" << (d.crash_detected ? "true" : "false")
       << ",\"os_kind\":\"" << JsonEsc(d.os_kind)
       << "\",\"stop_code\":\"" << JsonEsc(d.stop_code)
       << "\",\"summary\":\"" << JsonEsc(d.summary)
       << "\",\"recommendation\":\"" << JsonEsc(d.recommendation) << "\"}";
    return os.str();
}

} // namespace noware::mcp_diag
