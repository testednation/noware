# Live Hardware Boot Test + Bare Metal Boot (v2.4.0; P1 + Bare Metal v2.5.0; devices/Secure Boot/BIOS v2.6.0; NTFS logs/faults v2.7.0)

> The P1 slices (A/B matrix, fault injection, golden diff, regression, extraction, CI, GUI picker, multi-disk) shipped in v2.5.0. The P2 device/firmware slices — real AHCI/NVMe/e1000 models ([devices.md](devices.md)), Secure Boot enforcement, legacy BIOS — shipped in v2.6.0 with the honest limits below.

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

**Bare-metal-like ≠ identical.** Since v2.6.0 strict presents real AHCI
storage + e1000 NIC (mirror/win11: NVMe + e1000), Secure Boot is enforced
at the pre-boot gate, and `bios` is a real legacy-BIOS boot path — but the
devices are INTx-only and register-tested (no guest-boot proof yet), Secure
Boot is hash db/dbx + Windows-host trust (no bundled Microsoft CA preset),
and the vTPM is fresh (BitLocker may ask for its recovery key). Every
remaining difference is listed as a profile gap in the report. Use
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

AHCI, NVMe and e1000 are real device models (see `docs/devices.md`):
strict/uefi/winpe/linux present the disk on AHCI and the NIC as an
82540EM; mirror/win11 present NVMe + e1000; multi-disk targets use the
same controller class for disk 2. Secure Boot is enforced (below) and
`bios` boots via legacy BIOS (below). Remaining limits are listed under
`profile_gaps` instead of being faked:

- Storage/NIC are INTx-only (no MSI/MSI-X yet), NVMe BAR0 is 32-bit, and
  the models are register/unit-tested only — no guest-boot proof yet.
- Secure Boot: hash-based db/dbx + Windows-host `WinVerifyTrust`; no
  X.509 chain verification in the portable core, no bundled Microsoft
  UEFI CA preset, OVMF NVRAM db/dbx not wired (chain-loaded second
  images are not stopped).
- The vTPM is a fresh NoWare TPM, so BitLocker volumes sealed to the real
  PC's TPM will ask for the recovery key — which still proves winload ran.
- Legacy BIOS: limited 16-bit instruction set, VGA text only, no
  PnP/ACPI BIOS services, El Torito hard-disk emulation reported only.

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
| `secure-boot-violation` | 20 | Secure Boot gate refused the boot image (unsigned/unenrolled/revoked) |
| *(golden/regression)* | 19 | Verdict passed `--fail-on`, but golden diff exceeded threshold or boot-time regression vs baseline |
| *(usage)* | 2 | Bad flags / unknown profile or fault / unusable golden or baseline input |

Known text signatures include `0xc0430001` (CiPolicy/boot.stl),
`ACPI_BIOS_ERROR 0xA5`, `INACCESSIBLE_BOOT_DEVICE 0x7B`,
`CRITICAL_PROCESS_DIED 0xEF`, BOOTMGR/BCD errors (`0xc000000f`,
`0xc0000225`, `0xc0000098`), PXE fall-through and Linux panics.
Framebuffer heuristics: blue-dominant = BSOD/WinRE blue,
black + no change = hung, graphical change = progressed.

`--fail-on` takes comma-separated verdicts/aliases
(`bsod,recovery,hang,panic,bootloader,no-boot,bitlocker,timeout,secure-boot`);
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
| `storage-driver-removal` | rename storage boot driver `.sys` (`storahci`/`stornvme`/`iaStor*`/…) on overlay NTFS volume (v2.7.0) | BSOD (`0x7B`) if it is the boot driver |
| `cipolicy-active` | rename a `CiPolicies\Active` `.cip` policy on overlay NTFS volume (v2.7.0) | BSOD (`0xc0430001`) if enforced; pass if audit-only |

NTFS faults are same-length renames (last name character → `_`) in both
the directory index and `$FILE_NAME`, **only in the overlay**; no
registry-hive editing is done. **Unsupported, on purpose** (listed in
`live-test --help` and the report, never faked): only `bitlocker-pcr`
remains — it needs TPM-sealed PCR state (a fresh vTPM already triggers
recovery on sealed volumes). `secure-boot-revoked-shim` is **supported
since v2.6.0**: the
primary boot image's hash is added to dbx at the Secure Boot gate and
must be refused (`secure-boot-violation`, exit 20).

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
Walks FAT12/16/32 **and NTFS** volumes on the overlay-applied copy
(auto-keeps the overlay if `--keep-overlay` was not given) and copies
`SrtTrail.txt`, `setupact.log`, `setuperr.log`, `ntbtlog.txt`,
`Minidump/*.dmp`, journal and Panther logs, preserving guest paths.
NTFS uses a read-only MFT parser (v2.7.0: fragmented $MFT, resident +
non-resident data runs, sparse holes, attribute lists, directory
indexes incl. INDX blocks; NTFS-compressed/encrypted/reparse files are
reported per file, not decoded). Found / not-found / unsupported
filesystem (exFAT, ext, APFS — no reader yet) are all reported
honestly. The real disk is never mounted read-write.

### Headless CI — `--json-stdout`, `--junit <file>`, `--quiet-serial`
`--json-stdout` keeps stdout machine-JSON-only (human text goes to stderr);
`--junit` writes JUnit XML (one testcase per run; failure on `--fail-on`
verdict, golden, or regression).

### GUI picker + multi-disk
Hardware-tab physical-disk picker with inline ⚠ SYSTEM DISK warning,
**🔌 Test this USB**, and CLI `--disk2`/`--image2` for ESP-on-one-disk /
Windows-on-another targets (both read-only + CoW; second target + its
system-disk flag in the report). Second-disk placement was fixed so disk 2 never falls through to
virtio-blk under strict profiles; since v2.6.0 both disks land on the
profile controller class (AHCI ports / NVMe controllers / IDE slots).

## P2 slices (shipped in v2.6.0)

### Real AHCI + NVMe + e1000 devices
ICH9 AHCI (6 ports ATA/ATAPI, NCQ), NVMe (admin + 4 IO queues, PRP),
82540EM e1000 (SLIRP NAT) — see [devices.md](devices.md). Profiles
present them per the table above; INTx-only, register-tested, no
guest-boot proof yet.

### 🔐 Secure Boot enforcement — pre-boot gate
Strict/mirror/win11 enforce by default. Before the VM starts, every
`*.efi` under `EFI/` on the ESP is checked against the enrolled db/dbx
store — SHA-256 hash entries **and** (v2.8.0) full X.509/Authenticode
chain verification in the portable core (clean-room DER/PKCS#7 parser,
RSA PKCS#1 v1.5 + ECDSA P-256/P-384, SpcIndirectData digest vs the
Authenticode PE hash, signer validity at signing time, dbx certificate
revocation); a refused primary image
(`EFI/Boot/bootx64.efi`, `bootmgfw.efi`, shim/grub/systemd-boot paths)
never executes — verdict `secure-boot-violation`, exit **20**, decisions
listed in the report (`secure_boot_decisions`).

```cmd
:: Enroll a trusted boot image once (trust-on-first-use), inspect, revoke
noware-cli secure-boot enroll --store C:\sb-store.txt --efi D:\EFI\Boot\bootx64.efi
noware-cli secure-boot show   --store C:\sb-store.txt
noware-cli secure-boot revoke --store C:\sb-store.txt --hash <sha256>
noware-cli secure-boot mode   --store C:\sb-store.txt --mode setup
noware-cli secure-boot enroll --store C:\sb-store.txt --cert my-ca.der
noware-cli secure-boot preset microsoft --store C:\sb-store.txt
noware-cli secure-boot nvram  --store C:\sb-store.txt --out vars.bin

:: Per-run control
noware-cli live-test --image clone.vhdx --profile strict ^
    --secure-boot enforce --sb-store C:\sb-store.txt
noware-cli live-test --image clone.vhdx --sb-enroll-target   :: TOFU enroll
noware-cli live-test --image clone.vhdx --secure-boot setup :: observe only
noware-cli live-test --image clone.vhdx --secure-boot off
```

On a Windows host, images whose Authenticode chain `WinVerifyTrust`
trusts are also allowed without a db entry. The **Microsoft preset**
(`secure-boot preset microsoft`) enrolls fingerprint-only anchors for
the Microsoft Corporation UEFI CA 2011, Microsoft Windows Production
PCA 2011, Microsoft UEFI CA 2023, Windows UEFI CA 2023 and Microsoft
Option ROM UEFI CA 2023 (published SHA-1 thumbprints; certificate bytes
are not redistributed). A chain is trusted only when the anchor
certificate is present in the image's PKCS#7 and its thumbprint
matches — never by name alone. `secure-boot nvram --out vars.bin`
exports an OVMF vars sidecar (SecureBoot/SetupMode variables plus db/dbx
as genuine `EFI_SIGNATURE_LIST` blobs) and prints QEMU/OVMF pflash
launch args; no OVMF binary is bundled, so in-firmware enforcement
needs user-supplied OVMF, and preset anchors stay fingerprint records
OVMF itself cannot enforce without the real certificates. Honest
limits: no CRL/OCSP (dbx revocation, as in UEFI), no RSASSA-PSS/Ed25519,
timestamp countersignatures are not verified (PKCS#9 signingTime is
used for leaf validity). Setup Mode observes and reports without
refusing.

### 🖥 Legacy BIOS boot — `--profile bios`
CSM-style real-mode boot on the soft-x86 engine: MBR/boot-sector
chainload at `0000:7C00` (`DL`=boot drive, active-partition note),
INT 10h VGA text (teletype/mode/cursor/write-string), INT 13h CHS +
EDD LBA reads/writes (**writes to the CoW overlay only**), INT 16h
keyboard, INT 1Ah timer, INT 12h memory, INT 19h reboot (bounded), and
El Torito ISO boot (no-emulation + floppy emulation). Captured VGA text
and COM1 output land in the report (`bios_detail`, `bios_vga_text`).
Limits: limited 16-bit instruction set (protected-mode/32-bit boot code
halts with an unsupported-opcode note), VGA text only, no PnP/ACPI BIOS
services, El Torito hard-disk emulation and multi-entry catalogs are
reported, not booted. A GPT/UEFI disk under `bios` honestly reports the
missing `55 AA` boot signature instead of pretending.

## Still brainstormed (P3+)

- Guest-boot verification of the device models on real Windows,
  bundled OVMF with in-firmware db/dbx enforcement.
- Registry-hive fault injection (SYSTEM hive edits) — NTFS extraction
  and rename faults shipped in v2.7.0; hive parsing is not done.
