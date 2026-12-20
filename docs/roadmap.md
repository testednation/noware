# NoWare Roadmap — brainstormed features & fixes (updated for v2.6.1)

Status key: items marked **Done** shipped in the named release; everything
else is not implemented yet. Effort/impact are honest rough guesses (S/M/L), meant
for picking the next slice, not promises. The Live Hardware Boot Test items
expand the brainstorm already in [live-hardware.md](live-hardware.md).

## P0 — Release consistency & trust (do first)

| Item | Effort | Impact | Notes |
|---|:---:|:---:|---|
| ~~Repair v2.3.1 release assets (404, orphaned GitLab uploads)~~ **Done Dec 19, 2026** | S | High | Re-upload with the download links kept in the saved release notes, Repaired Dec 19, 2026: six assets re-uploaded with canonical links kept in the notes, downloads hash-verified. Same check for every older release published by the same route. |
| ~~GitHub mirror of the repo + releases~~ **Done Dec 19, 2026** | S–M | High | `testednation/noware` created Dec 19, 2026 by importing the GitLab repo, v2.4.1 release mirrored with all 9 assets (download hash-verified). Previously: GitLab is the only full release host, GitFlic is a code-only mirror, Drive holds binaries only. Mirror source + release assets so no single host is the only copy. |
| Release asset manifest + verify script | S | Med | One checked-in list of expected assets per release (names, arch, sha256) and a script that fails if a published release is missing one or a download 404s. Prevents the README-promises-Setup-that-isn't-there class of bug fixed in v2.4.1. |
| Real-Windows smoke test checklist | S | High | v2.4.x binaries are mingw cross-built and compile/link-verified only. A short checklist (GUI launch, list-disks elevated, live-test on a USB stick, context menu, Docker pipe) run on a real Windows 10/11 box, results recorded in the release notes. |
| XP edition + ring-0 driver + WHPX in the package | M–L | High | Needs MSVC/WDK (driver, XP subsystem 5.01, `WinHvPlatform.h`) — a Windows build machine or hosted Windows runner. Until then the package must keep saying plainly that they are absent (as v2.4.1 does). |
| Code signing (even self-signed opt-in) | M | Med | Unsigned exes/installers trip SmartScreen. An opt-in self-sign step with the cert created on the target PC (private key removed after) is a beginner-friendlier middle ground than shipping a shared cert. |

## P1 — Live Hardware Boot Test slices — **shipped in v2.5.0** (Dec 19, 2026)

| Item | Effort | Impact | Status / Notes |
|---|:---:|:---:|---|
| A/B profile matrix | M | High | **Done v2.5.0** (`--profiles`). Run strict/mirror/uefi/win11 back-to-back on the same target, one combined report. "Boots on generic UEFI, BSODs strict" is exactly the missing-inbox-driver signal. Reuses the existing watchdog/classifier per run. |
| Overlay-only fault injection | M | High | **Done v2.5.0, partial by design** (`--fault`): 13 scenarios implemented (config, block, FAT ESP file); `storage-driver-removal`, `cipolicy-active`, `bitlocker-pcr`, `secure-boot-revoked-shim` listed unsupported with reasons, never faked. Scenarios applied to the CoW overlay copy only (original never touched), each with an expected verdict: delete/corrupt `boot.stl` or a `CiPolicies\Active` policy → expect `0xc0430001`; corrupt/truncate the BCD or point it at a missing device GUID → BCD verdict; fill the ESP to 100%; remove the storage boot driver / flip AHCI↔RAID class → `0x7B`; BitLocker volume without its TPM / PCR changes → recovery prompt; duplicate disk signatures after cloning; missing ESP; wrong `bootx64.efi`; low RAM (512 MB Win11); single vCPU; RTC clock skew years off. |
| Golden-screenshot diff | S–M | Med | **Done v2.5.0** (`--golden`, `--golden-threshold`, diff BMP). Store a known-good verdict frame per target; flag pixel-diff regressions (new recovery screen, changed logon, OEM logo change) with a diff image in the report. |
| Boot-time regression vs baseline | S | Med | **Done v2.5.0** (exit 19 on regression). Stage timestamps vs a baseline report, `%` threshold for CI: `--baseline report.json --max-slowdown 20%`. |
| Log/minidump extraction from kept overlay | M | High | **Done v2.5.0, FAT volumes only** (`--extract-logs`); NTFS/ext/APFS reported unsupported. Pull `SrtTrail.txt`, `setupact.log`, minidumps, `ntbtlog.txt`, journald out of the `--keep-overlay` file without ever mounting the real disk read-write. Turns a verdict into a diagnosis. |
| Headless CI mode | S–M | Med | **Done v2.5.0**: `--json-stdout`, quiet serial, deterministic timeouts, JUnit XML emitter so pipelines can gate on live-test verdicts. |
| GUI physical-disk picker + multi-disk targets | M | Med | **Done v2.5.0** (compile-verified only; not run on real Windows yet): Hardware-tab picker with inline system-disk warning, "Test this USB", CLI `--disk2`/`--image2`. Was: disk picker CLI-only. Add it to the Hardware tab with the system-disk warning inline, ESP-on-one-disk/Windows-on-another targets, and a one-click "test this USB stick" from the Disks tab. |

## P2 — Close the profile-vs-actual gaps (device models) — **shipped in v2.6.0**

| Item | Effort | Impact | Notes |
|---|:---:|:---:|---|
| Real AHCI controller model | L | High | **Done v2.6.0** — ICH9 model merged, `docs/devices.md`; INTx-only, guest-boot verification pending. |
| Real NVMe controller model | L | High | **Done v2.6.0** — admin+4 IO queues, PRP, DSM; BAR0 32-bit, guest-boot verification pending. |
| e1000-class NIC model | M–L | Med | **Done v2.6.0** — 82540EM + SLIRP backend; strict mode now tests the network stack too. |
| Enforced Secure Boot (db/dbx/shim) | L | High | **Done v2.6.0, hash-gate scope** — pre-boot db/dbx SHA-256 gate + Windows-host WinVerifyTrust, `secure-boot` store commands, revoked-shim fault supported, exit 20. Remaining: X.509 chain verification in portable core, Microsoft CA preset, OVMF NVRAM db/dbx (in-firmware, stops chain-loaded images). |
| Legacy BIOS machine mode | L | Med | **Done v2.6.0, CSM scope** — MBR/boot-sector + El Torito (no-emul/floppy) real-mode boot, INT 10/13/16/1A/19, overlay-only writes. Remaining: wider 16-bit ISA, VGA graphics modes, PnP/ACPI BIOS, El Torito HDD emulation. |

## P3 — Beginner-friendliness & everyday polish

| Item | Effort | Impact | Notes |
|---|:---:|:---:|---|
| First-run wizard | M | Med | Detect accelerator (ring-0/WHPX/none), explain in plain language what works without a driver, offer the context-menu/Docker registrations the installer already has as tasks. |
| One-click "test this drive before I swap it in" | S | Med | **Done v2.5.0 as 🖥 Bare Metal Boot** (CLI `bare-metal`, GUI button, "Boot as Bare Metal with NoWare" context menu). Beginner wording over the existing live-test: pick drive → strict profile → plain-language verdict + report. |
| Update checker polish | S | Low | `latest.txt` exists; make the in-app check compare against the release manifest (P0) so it can also warn about missing/broken assets. |
| Installer: per-user option + silent-install docs | S | Low | v2.4.1 Setup installs to Program Files (admin). A per-user mode and documented `/VERYSILENT` switches help scripted setups. |

## Explicitly not planned / by design

- **Writing to the real disk in live-test**: no flag exists by design; the
  target is read-only and every guest write lands in the CoW overlay. Any
  future "apply overlay back" feature would need its own safety design and
  explicit opt-in, and is not on this roadmap.
- Faking device models in reports: profile gaps and remaining limits
  (INTx-only devices, hash-only Secure Boot core, BIOS ISA limits) are
  reported, not hidden.

## v2.6.1 — driver compiled + 32-bit/XP shipped

Ring-0 `noware_hv.sys` cross-compiled x64 (Win7+, VT-x/EPT) and x86
(XP SP3+ imports, runtime-gated unsupported) via
`driver/build_driver_mingw.sh`, shipped unsigned in both portable ZIPs
and installers (unchecked task). XP SP3 portable edition ships
(subsystem 5.01, zero Vista+ imports, portable-only). Remaining driver
work: real-Windows load test, attestation signing, x86 VM-entry or
explicit removal, WHPX in cross-build.
