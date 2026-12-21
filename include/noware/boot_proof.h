#pragma once

// Synthetic guest-boot proof harness.
//
// RunBootProof() drives the device models and firmware engines with
// small hand-built guest fixtures and reports, per check, what actually
// happened. It proves the models boot a synthetic guest end to end —
// it is NOT a Windows or Linux boot, and the JSON verdict says so.
//
// What executes vs. what is modeled, honestly:
//  - BIOS path: EXECUTED. A hand-assembled 16-bit boot sector (bytes
//    built in boot_proof.cpp) runs on the existing soft-x86 real-mode
//    engine (SoftX86Machine): it prints a marker through INT 10h
//    teletype, reads a planted marker sector through INT 13h, verifies
//    the bytes in guest code, prints a second marker, and halts.
//  - UEFI path: PARSED + SIMULATED, not executed. The fixture is a
//    minimal PE32+ EFI application (hand-built headers, subsystem 10)
//    whose entry code writes a marker to serial port 0x3F8. The harness
//    validates the PE/EFI structure and entry instruction bytes, then
//    simulates that exact entry sequence to recover the serial marker.
//    The soft-x86 engine is 16-bit real-mode only, so 64-bit UEFI entry
//    code cannot execute on it; no execution is claimed.
//  - Storage/network: EXECUTED against the register-level device
//    models — a planted marker sector is read back through AHCI
//    (command list/FIS/PRDT) and through NVMe (admin + I/O queues,
//    PRP), and an e1000 frame is transmitted to a loopback backend and
//    received back through the RX ring, with link status checked.
//
// Portable C++20. Depends on devices.h models and soft_x86.h; the disks
// are in-memory, so no files are touched.

#include <cstdint>
#include <string>

namespace noware::vmm {

struct BootProofResult {
    // BIOS (executed on soft-x86)
    bool bios_boot_sector_executed = false; // ran to HLT, no unsupported opcode
    bool bios_int10_marker = false;         // INT 10h teletype marker on VGA text
    bool bios_int13_sector_read = false;    // INT 13h read + guest-verified marker
    // UEFI (PE validated, entry simulated — see header comment)
    bool uefi_pe_valid = false;             // PE32+ EFI application structure
    bool uefi_entry_marker_simulated = false; // serial marker from simulated entry
    // Device models (executed at register level)
    bool ahci_disk_read = false;
    bool nvme_disk_read = false;
    bool e1000_link_up = false;
    bool e1000_loopback = false;

    bool all_passed = false;

    // Observed evidence (for logs / CLI display).
    std::string bios_vga_text;
    std::string uefi_serial_marker;
    uint64_t bios_instructions = 0;

    // Machine-readable verdict: per-check booleans, markers, and the
    // executed-vs-modeled notes, including "synthetic guest only".
    std::string json;
};

BootProofResult RunBootProof();

} // namespace noware::vmm
