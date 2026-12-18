# Live Hardware Boot Test (introduced in NoWare v2.4.0, current in v2.4.1)

> Next slices (A/B matrix, fault injection, golden-screenshot diff, CI mode, device models) are prioritized in [roadmap.md](roadmap.md); none are implemented yet.

Boot a disk or image **exactly as bare-metal hardware would**, safely, and
catch boot errors in a report — before you swap the drive into a real PC,
ship a cloned image, or blame Windows for what is really a missing driver.

## Safety model (read this first)

- The target is opened **read-only**. A physical disk is opened with
  `GENERIC_READ` only, and its block device's `Write()` always fails.
- Every guest write lands in a **copy-on-write overlay**: ephemeral RAM by
  default, or `--keep-overlay <file>` to inspect afterwards what the guest
  *would* have written (dumps, `SrtTrail.txt`, registry changes).
- There is **no flag to write the real disk** in this version, by design.
- Testing the **running system disk** is allowed but warned about in the
  CLI, GUI and report: Windows keeps writing to it during the test, so the
  snapshot can be inconsistent. Prefer a USB or offline disk.
- Physical-disk probing needs an **elevated** prompt on Windows.

## Usage

```cmd
:: See physical disks (model / serial / bus / size / system-disk flag)
noware-cli list-disks

:: Boot a physical disk as strict bare metal for up to 2 minutes
noware-cli live-test --disk \\.\PhysicalDrive1 --profile strict ^
    --seconds 120 --report C:\live-test-report

:: Same pipeline for images (ISO/VHD/VHDX/QCOW2/RAW/IMG/DMG/...)
noware-cli live-test --image D:\clones\win11.vhdx --profile win11 ^
    --seconds 180 --screenshot verdict.bmp --keep-overlay guest-writes.nwdiff

:: CI: fail only on the verdicts you care about
noware-cli live-test --image golden.vhdx --profile strict --fail-on bsod,recovery,hang
```

GUI: **Hardware tab → 🧪 Live Hardware Boot Test** (+ profile picker).
The GUI targets the selected VM's disk/ISO and writes its report to
`Documents\NoWare\live-test\`; the physical-disk picker is CLI-only for now.

## Hardware profiles

| CLI | Profile | Intent |
|---|---|---|
| `strict` | Strict Bare Metal | UEFI + Secure Boot + vTPM 2.0, AHCI/NVMe-class storage, e1000-class NIC, xHCI + PS/2, **no virtio, no VMware/VBox backdoors, no guest agent, no shared folders** |
| `mirror` | Mirror This PC | Closest PC-class match: UEFI, Secure Boot, TPM 2.0, NVMe-class, 4 GB+/2 vCPU floors |
| `uefi` | Generic UEFI | Plain modern UEFI, no Secure Boot/TPM requirement |
| `bios` | Legacy BIOS | CSM/MBR-era PC (see gaps) |
| `win11` | Windows 11 Ready | UEFI + Secure Boot + TPM 2.0 + 4 GB + 2 vCPU floors |
| `winpe` | WinPE / Recovery | Like booting install/recovery media; proves WinRE can see the disk |
| `linux` | Linux | Generic UEFI PC, inbox-driver storage/network classes |

### Profile-vs-actual gaps (honest limits)

NoWare does not yet implement an AHCI or NVMe controller, an e1000 NIC,
enforced Secure Boot (db/dbx/shim), or a legacy-BIOS machine mode. The
report lists each such item under `profile_gaps` instead of faking it:

- Storage is presented on **IDE (PIIX)** — inbox-driver class, no virtio.
  An install with *only* an NVMe/AHCI boot driver and no IDE fallback can
  fail here differently than on real hardware.
- Strict profiles run with **networking off** rather than a virtio NIC.
- Secure Boot is *requested, not enforced*: unsigned bootloaders are not
  rejected in this test yet.
- The vTPM is a fresh NoWare TPM, so BitLocker volumes sealed to the real
  PC's TPM will ask for the recovery key — which still proves winload ran.
- `bios` currently falls back to OVMF UEFI and says so in the report.

## Verdicts and exit codes

The watchdog samples the framebuffer and serial/debugcon stream every
500 ms, tracks the furthest boot stage
(**firmware → bootloader → kernel → logon/desktop**), detects stalls
(no frame/serial/disk activity), stops early on a definitive error, and
takes an auto-screenshot at the verdict.

| Verdict | Exit | Meaning |
|---|---:|---|
| `pass-progressed` | 0 | Reached kernel/logon or clearly progressing GUI |
| `bsod` | 10 | Windows bugcheck (stop code in report when seen) |
| `windows-recovery` | 11 | WinRE / Automatic Repair / recovery options |
| `bootloader-missing` | 12 | BOOTMGR missing, BCD error, no winload |
| `no-bootable-device` | 13 | Firmware found nothing to boot |
| `kernel-panic` | 14 | Linux panic / root-fs failure |
| `hung-black` | 15 | Black frame, no activity, stalled |
| `timeout-still-loading` | 16 | Out of time but still changing/loading |
| `bitlocker-recovery` | 17 | BitLocker key prompt — winload **was** reached |
| `start-failed` | 18 | Target/firmware/accelerator could not start |

Known text signatures include `0xc0430001` (CiPolicy/boot.stl),
`ACPI_BIOS_ERROR 0xA5`, `INACCESSIBLE_BOOT_DEVICE 0x7B`,
`CRITICAL_PROCESS_DIED 0xEF`, BOOTMGR/BCD errors (`0xc000000f`,
`0xc0000225`, `0xc0000098`), PXE fall-through and Linux panics.
Framebuffer heuristics: blue-dominant = BSOD/WinRE blue,
black + no change = hung, graphical change = progressed.

`--fail-on` takes comma-separated verdicts/aliases
(`bsod,recovery,hang,panic,bootloader,no-boot,bitlocker,timeout`);
without it, any non-PASS verdict exits non-zero.

## Report

`--report DIR` writes `live-test-report.json` + `live-test-report.txt`:
target + detail, system-disk flag, profile vs actual devices, gaps,
stage timeline with timestamps, verdict + exit code, error codes with
evidence snippets, screenshots, overlay write count/bytes, warnings,
recommendations/next fix, and the serial tail.

## Brainstormed roadmap

Fault injection **on the overlay copy only** (the original is never
touched), each as a one-click/CLI scenario with an expected verdict:

- Delete/corrupt `boot.stl` or a `CiPolicies\Active` policy → expect
  `0xc0430001`; fill the ESP to 100% → update/boot failure behaviour.
- Corrupt/truncate the BCD, point it at a missing device GUID → BCD verdicts.
- BitLocker volume without its TPM / with PCR changes → recovery prompt.
- Remove the storage boot driver (or flip AHCI↔RAID class) → `0x7B`.
- Secure Boot cert rotation / revoked shim (once enforcement lands).
- Low RAM (512 MB Win11), single vCPU, clock skew (RTC years off),
  missing ESP, wrong `bootx64.efi`, duplicate disk signatures after cloning.

Bigger features:

- **A/B profile matrix**: run strict/mirror/uefi/win11 back-to-back on the
  same target, one combined report — "boots on generic UEFI, BSODs strict"
  is exactly the missing-driver signal.
- **Golden-screenshot diff**: store a known-good verdict frame; flag
  pixel-diff regressions (new recovery screen, changed logon, OEM logo).
- **Boot-time regression**: stage timestamps vs a baseline report, with a
  % threshold for CI (`--baseline report.json --max-slowdown 20%`).
- **Post-boot log/dump extraction from the kept overlay**: pull
  `SrtTrail.txt`, `setupact.log`, minidumps, `ntbtlog.txt`, journald —
  without ever mounting the real disk read-write.
- **Headless CI mode**: `--json-stdout`, quiet serial, deterministic
  timeouts, JUnit XML emitter for pipelines.
- Real **AHCI + NVMe + e1000** device models and **Secure Boot
  enforcement** to close the profile gaps above; legacy BIOS machine mode.
- Physical-disk picker in the GUI (with system-disk warning inline),
  multi-disk targets (ESP on one disk, Windows on another), and
  "test this USB stick" one-click from the Disks tab.
