# Live Hardware Boot Test + Bare Metal Boot (v2.4.0; P1 slices + Bare Metal Boot in v2.5.0)

> The P1 slices (A/B matrix, fault injection, golden diff, regression, extraction, CI, GUI picker, multi-disk) shipped in v2.5.0. Device models (AHCI/NVMe/e1000, Secure Boot enforcement, legacy BIOS) remain P2 in [roadmap.md](roadmap.md).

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

## 🖥 Bare Metal Boot (one click, v2.5.0)

*"Boot this image/ISO/disk as if it was booting on bare metal, but from
the VM."* Bare Metal Boot is the beginner front-end over the strict
live-test profile: strict preselected, same read-only + CoW-overlay safety
model, same report and exit codes, but a plain-language verdict —
**"Booted like bare metal ✓"** or **"Would fail on bare metal: \<reason> +
next fix"**.

```cmd
noware-cli bare-metal --image D:\clones\win11.vhdx
noware-cli bare-metal --disk \\.\PhysicalDrive1 --seconds 120 --report C:\bm-report
:: --profile/--profiles/--fault/--keep-overlay etc. all pass through;
:: --profile bare-metal is an alias for strict in live-test too.
```

GUI: Hardware tab → **🖥 Bare Metal Boot** (uses the picked physical disk,
or the selected VM's disk/ISO), **🔌 Test this USB** (first removable/USB
disk), and the **💽 physical-disk picker** (click to enumerate/cycle;
⚠ SYSTEM DISK shown inline). Explorer: right-click a disk/ISO →
**"Boot as Bare Metal with NoWare"**.

**Bare-metal-like ≠ identical.** The virtual PC still differs from your
real one: storage is IDE, not AHCI/NVMe; there is no e1000 NIC (strict runs
networking off); Secure Boot is requested, not enforced; the vTPM is fresh
(BitLocker may ask for its recovery key); the `bios` profile falls back to
UEFI. Every difference is listed as a profile gap in the report. Use
**strict / Bare Metal Boot** to catch missing inbox drivers and boot-file
problems before swapping a drive; use **mirror** to approximate *this* PC's
class, and **win11** to check Windows 11 hardware requirements (TPM 2.0,
Secure Boot, RAM/vCPU floors). If it boots mirror/win11 but BSODs strict,
that is the classic missing-storage-driver signal.

## Usage (full live-test)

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

:: A/B profile matrix (combined JSON+txt, summary signal)
noware-cli live-test --disk \\.\PhysicalDrive1 --profiles strict,mirror,uefi,win11

:: Overlay-only fault injection (expected vs actual verdict in report)
noware-cli live-test --image clone.vhdx --fault delete-boot-stl
noware-cli live-test --help   :: lists every scenario + unsupported ones

:: Golden screenshot + boot-time regression (exit 19 if either trips)
noware-cli live-test --image golden.vhdx --golden verdict.bmp --golden-threshold 1 ^
    --baseline last-good\live-test-report.json --max-slowdown 20%

:: Extract boot logs/minidumps from the overlay-applied copy (FAT volumes)
noware-cli live-test --image clone.vhdx --extract-logs C:\extracted

:: Headless CI: JSON only on stdout, JUnit XML for the pipeline
noware-cli live-test --image golden.vhdx --json-stdout --quiet-serial --junit results.xml

:: Multi-disk: ESP on one disk, Windows on another (both read-only + CoW)
noware-cli live-test --disk \\.\PhysicalDrive1 --disk2 \\.\PhysicalDrive2
```

GUI: **Hardware tab → 🧪 Live Hardware Boot Test** (+ profile picker),
**🖥 Bare Metal Boot**, **💽 disk picker**, **🔌 Test this USB**. Reports go
to `Documents\NoWare\live-test\`. (GUI picker/buttons are compile-verified
only so far — not yet run on real Windows.)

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
| *(golden/regression)* | 19 | Verdict passed `--fail-on`, but golden diff exceeded threshold or boot-time regression vs baseline |
| *(usage)* | 2 | Bad flags / unknown profile or fault / unusable golden or baseline input |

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

## P1 slices (shipped in v2.5.0)

### A/B profile matrix — `--profiles strict,mirror,uefi,win11`
Runs each profile back-to-back on the same target (per-profile report
subdirectories), then writes one combined matrix JSON+txt with per-profile
verdict/stage/exit and a summary signal. Single `--profile` is unchanged.

### Overlay-only fault injection — `--fault <scenario>`
Applied **only** through the CoW overlay (or to the VM config); the
base/physical disk is never written — unit tests prove the base hash is
unchanged after every scenario. Each scenario declares expected verdicts;
the report compares actual vs expected. Block faults are prechecked on a
throwaway overlay and fail before boot if they cannot be applied honestly.

| Scenario | What it does | Expected |
|---|---|---|
| `low-ram` | 512 MB, overriding profile floors | BSOD / recovery / timeout / hang |
| `single-vcpu` | 1 vCPU | pass or timeout |
| `rtc-skew` | CMOS RTC −10 years | usually pass |
| `duplicate-signature` | fixed MBR signature / GPT disk GUID in overlay | pass alone |
| `missing-esp` | ESP partition type cleared (GPT/MBR, CRCs fixed) | no-bootable / bootloader-missing |
| `corrupt-esp` | ESP FAT boot sector zeroed/marked | no-bootable / bootloader-missing |
| `delete-boot-stl` / `corrupt-boot-stl` | `EFI\Microsoft\Boot\boot.stl` on FAT ESP | BSOD (`0xc0430001` class) |
| `delete-bcd` / `corrupt-bcd` | `EFI\Microsoft\Boot\BCD` | bootloader-missing / recovery |
| `missing-bootx64` / `corrupt-bootx64` | `EFI\Boot\bootx64.efi` | no-bootable / bootloader-missing, or pass via `bootmgfw.efi` fallback |
| `fill-esp` | allocate every free ESP cluster to a filler file | boot usually passes; ESP servicing may fail |

**Unsupported, on purpose** (listed in `live-test --help` and the report,
never faked): `storage-driver-removal` and `cipolicy-active` need NTFS
registry-hive/volume writes NoWare does not have; `bitlocker-pcr` needs
TPM-sealed PCR state (a fresh vTPM already triggers recovery on sealed
volumes); `secure-boot-revoked-shim` needs Secure Boot enforcement (P2).

### Golden-screenshot diff — `--golden <bmp> [--golden-threshold <%>]`
Compares the verdict frame with a known-good BMP (24/32 bpp), reports
pixel-diff % (per-channel tolerance 16), writes a diff BMP (red = changed).
Exceeding the threshold exits 19 (when the verdict itself passes).

### Boot-time regression — `--baseline <report.json> --max-slowdown 20%`
Parses the baseline report's stage timestamps + duration. A stage/duration
regresses when it is more than the threshold slower **and** at least 1.0 s
slower (noise floor); a baseline stage no longer reached also regresses.
Exit 19 on regression (when the verdict itself passes).

### Log/minidump extraction — `--extract-logs <dir>`
Walks FAT12/16/32 volumes on the overlay-applied copy (auto-keeps the
overlay if `--keep-overlay` was not given) and copies `SrtTrail.txt`,
`setupact.log`, `setuperr.log`, `ntbtlog.txt`, `Minidump/*.dmp`, journal
and Panther logs, preserving guest paths. Found / not-found / unsupported
filesystem (NTFS, exFAT, ext, APFS — no reader yet) are all reported
honestly. The real disk is never mounted read-write.

### Headless CI — `--json-stdout`, `--junit <file>`, `--quiet-serial`
`--json-stdout` keeps stdout machine-JSON-only (human text goes to stderr);
`--junit` writes JUnit XML (one testcase per run; failure on `--fail-on`
verdict, golden, or regression).

### GUI picker + multi-disk
Hardware-tab physical-disk picker with inline ⚠ SYSTEM DISK warning,
**🔌 Test this USB**, and CLI `--disk2`/`--image2` for ESP-on-one-disk /
Windows-on-another targets (both read-only + CoW; second target + its
system-disk flag in the report). IDE slot assignment was fixed so a second
disk no longer falls through to virtio-blk under strict profiles.

## Still brainstormed (P2+)

- Real **AHCI + NVMe + e1000** device models and **Secure Boot
  enforcement** to close the profile gaps above; legacy BIOS machine mode.
- NTFS read support for extraction (Windows-volume logs/dumps) and, much
  later, registry-hive fault injection.
