# NoWare Roadmap — brainstormed features & fixes (updated for v2.11.0)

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
| Overlay-only fault injection | M | High | **Done v2.5.0 + v2.7.0** (`--fault`): config, block, FAT ESP and NTFS rename scenarios implemented (`storage-driver-removal` + `cipolicy-active` landed v2.7.0 as overlay NTFS renames; `secure-boot-revoked-shim` v2.6.0); only `bitlocker-pcr` remains unsupported (TPM-sealed), never faked. Scenarios applied to the CoW overlay copy only (original never touched), each with an expected verdict: delete/corrupt `boot.stl` or a `CiPolicies\Active` policy → expect `0xc0430001`; corrupt/truncate the BCD or point it at a missing device GUID → BCD verdict; fill the ESP to 100%; remove the storage boot driver / flip AHCI↔RAID class → `0x7B`; BitLocker volume without its TPM / PCR changes → recovery prompt; duplicate disk signatures after cloning; missing ESP; wrong `bootx64.efi`; low RAM (512 MB Win11); single vCPU; RTC clock skew years off. |
| Golden-screenshot diff | S–M | Med | **Done v2.5.0** (`--golden`, `--golden-threshold`, diff BMP). Store a known-good verdict frame per target; flag pixel-diff regressions (new recovery screen, changed logon, OEM logo change) with a diff image in the report. |
| Boot-time regression vs baseline | S | Med | **Done v2.5.0** (exit 19 on regression). Stage timestamps vs a baseline report, `%` threshold for CI: `--baseline report.json --max-slowdown 20%`. |
| Log/minidump extraction from kept overlay | M | High | **Done v2.5.0 FAT + v2.7.0 NTFS** (`--extract-logs`, read-only MFT parser); exFAT/ext/APFS reported unsupported. Pull `SrtTrail.txt`, `setupact.log`, minidumps, `ntbtlog.txt`, journald out of the `--keep-overlay` file without ever mounting the real disk read-write. Turns a verdict into a diagnosis. |
| Headless CI mode | S–M | Med | **Done v2.5.0**: `--json-stdout`, quiet serial, deterministic timeouts, JUnit XML emitter so pipelines can gate on live-test verdicts. |
| GUI physical-disk picker + multi-disk targets | M | Med | **Done v2.5.0** (compile-verified only; not run on real Windows yet): Hardware-tab picker with inline system-disk warning, "Test this USB", CLI `--disk2`/`--image2`. Was: disk picker CLI-only. Add it to the Hardware tab with the system-disk warning inline, ESP-on-one-disk/Windows-on-another targets, and a one-click "test this USB stick" from the Disks tab. |

## P2 — Close the profile-vs-actual gaps (device models) — **shipped in v2.6.0**

| Item | Effort | Impact | Notes |
|---|:---:|:---:|---|
| Real AHCI controller model | L | High | **Done v2.6.0** — ICH9 model merged, `docs/devices.md`; INTx-only, guest-boot verification pending. |
| Real NVMe controller model | L | High | **Done v2.6.0** — admin+4 IO queues, PRP, DSM; BAR0 32-bit, guest-boot verification pending. |
| e1000-class NIC model | M–L | Med | **Done v2.6.0** — 82540EM + SLIRP backend; strict mode now tests the network stack too. |
| Enforced Secure Boot (db/dbx/shim) | L | High | **Done v2.6.0 hash gate + v2.8.0 X.509** — pre-boot db/dbx gate with portable-core Authenticode chain verification (RSA/ECDSA), Microsoft preset fingerprint anchors, OVMF vars export (EFI_SIGNATURE_LIST db/dbx + pflash args), revoked-shim fault, exit 20. Remaining: bundled OVMF in-firmware enforcement, CRL/OCSP (dbx is the UEFI mechanism). |
| Legacy BIOS machine mode | L | Med | **Done v2.6.0, CSM scope** — MBR/boot-sector + El Torito (no-emul/floppy) real-mode boot, INT 10/13/16/1A/19, overlay-only writes. Remaining: wider 16-bit ISA, VGA graphics modes, PnP/ACPI BIOS, El Torito HDD emulation. |

## P3 — Beginner-friendliness & everyday polish

| Item | Effort | Impact | Notes |
|---|:---:|:---:|---|
| First-run wizard | M | Med | **Done v2.7.0** — 5-step plain-language wizard (welcome, Bare Metal Boot, driver status/optional install with unsigned warning, per-user context menus, update opt-in), once only, skip never re-nags; `noware-cli wizard --status|--reset`. |
| One-click "test this drive before I swap it in" | S | Med | **Done v2.5.0 as 🖥 Bare Metal Boot** (CLI `bare-metal`, GUI button, "Boot as Bare Metal with NoWare" context menu). Beginner wording over the existing live-test: pick drive → strict profile → plain-language verdict + report. |
| Update checker polish | S | Low | **Done v2.7.0** — GUI button + `noware-cli update-check [--json]`, GitLab latest release + `latest.txt` fallback, semver verdict + link, never auto-downloads; background check only with wizard opt-in. |
| Installer: per-user option + silent-install docs | S | Low | **Done v2.7.0** — `Setup-x64-PerUser`/`Setup-x86-PerUser` (`%LocalAppData%`, no admin, driver files bundled, service install explains+skips). Silent-install docs still open. |

## Explicitly not planned / by design

- **Writing to the real disk in live-test**: no flag exists by design; the
  target is read-only and every guest write lands in the CoW overlay. Any
  future "apply overlay back" feature would need its own safety design and
  explicit opt-in, and is not on this roadmap.
- Faking device models in reports: profile gaps and remaining limits
  (device-model scope, Secure Boot scope, BIOS ISA limits) are
  reported, not hidden.

## v2.6.1 — driver compiled + 32-bit/XP shipped

Ring-0 `noware_hv.sys` cross-compiled x64 (Win7+, VT-x/EPT) and x86
(XP SP3+ imports, runtime-gated unsupported) via
`driver/build_driver_mingw.sh`, shipped unsigned in both portable ZIPs
and installers (unchecked task). XP SP3 portable edition ships
(subsystem 5.01, zero Vista+ imports, portable-only). Remaining driver
work: real-Windows load test, attestation signing, x86 VM-entry or
explicit removal, WHPX in cross-build.

## v2.7.0 — beginner polish + NTFS logs/faults; driver always bundled

First-run wizard, update checker (opt-in background), per-user
installers, NTFS read-only log extraction, and the
`storage-driver-removal` / `cipolicy-active` overlay NTFS rename
faults shipped. Standing rule: **every release bundles the compiled
driver** (x64+x86 `.sys` + INF/scripts in all portables and installers,
unchecked task, unsigned warnings). Remaining: real-Windows smoke/load
tests, driver attestation signing, WHPX in cross-build, registry-hive
faults, `bitlocker-pcr` (TPM-sealed, by design unsupported).

## v2.8.0 — Secure Boot X.509/preset/OVMF + MSI-X/BAR64/boot-proof

Portable-core Authenticode chain verification to enrolled db
certificates and Microsoft-preset fingerprint anchors, OVMF vars
export, MSI-X on AHCI/NVMe/e1000 with INTx fallback, NVMe 64-bit BAR,
and a synthetic guest-boot proof harness (`noware-cli boot-proof`;
synthetic guest only — not a Windows/Linux boot claim). Driver bundled
everywhere per standing rule.

## v2.9.0 — Ring-0 auto-start, stability, Nested VT-x + Shadow EPT02, D3D11 3D GPU & Inno auto-config

`NoWareHV` installs with `start= auto` and SCM auto-start
(`EnsureNowareDriverRunning()`). Added Ring-0 nested VMX
(`driver/nested_vmx.c`) + 4-level Shadow EPT02 (`EPT12 -> EPT01`,
128-page pool), DXGI discrete GPU enumeration + D3D11 SVGA3D HLSL
textured stretch-blit / guest VB `DRAW_PRIMITIVES` + VirtIO-GPU VirGL
`DRAW_VBO`, Inno Setup auto-configuration (`configure_accel.cmd`,
`GpuPreference=2`), and `tests/test_functional.cpp`.

## v2.10.0 — Full 32-bit x86 suite + Drop-in Hyper-V & WSL2 replacements

Verified full 32-bit x86 cross-build (`NoWare-v2.10.0-x86.exe`, all 14
tools, 32-bit `noware_hv.sys` Subsystem 5.1, XP SP3 portable build, and
Inno Setup `/DArch=x86`). Added drop-in Hyper-V replacement
(`noware-hyperv.exe`, `NoWareHyperV.psm1`, optional `bcdedit /set
hypervisorlaunchtype off` + rollback) and drop-in WSL2 replacement
(`noware-wsl.exe`, user-PATH `shims\wsl.cmd`, zero Hyper-V required).

## v2.11.0 — Authenticode Ring-0 Driver Test-Signing (Linux cross-build + Windows on-device)

Added SHA-256 Authenticode test-signing for BOTH x64 and 32-bit x86
`noware_hv.sys` drivers:
- Cross-build signing (`driver/sign_driver_linux.sh` via `osslsigncode`
  + `IMAGE_DLLCHARACTERISTICS_FORCE_INTEGRITY` / `/INTEGRITYCHECK`) with
  cryptographic signature verification and public-only `noware_test.cer`
  packaging (private keys never leave `build-mingw/driver-cert/` or enter
  git).
- Windows on-device test-signing (`driver/test_sign_driver.cmd`):
  zero-SDK PowerShell `--self-sign` generates a one-time machine-local
  RSA-2048/SHA-256 cert, signs `noware_hv.sys`, trusts `noware_test.cer`
  in `LocalMachine\Root` & `TrustedPublisher`, and deletes the private
  key immediately; supports `--trust-cert`, `--untrust-cert`,
  `--enable-testsigning`, `--disable-testsigning`, and `--verify`.
- Integrated into `driver/install_driver.cmd`, `driver/uninstall_driver.cmd`,
  `driver/driver_ctl.cmd`, `installer/noware_setup.iss` (`drivertestsign`
  task + clean cert removal on uninstall), and `tests/test_functional.cpp`.

---

## P4 — Feature Brainstorm (v2.12+ Candidates)

Prioritized next slices aligned with NoWare's Ring-0 hypervisor, 3D GPU,
Hyper-V/WSL2 replacement, and bare-metal testing mission:

| Priority | Feature | Effort | Impact | Why it matters |
|:---:|---|:---:|:---:|---|
| **1** | **AMD-V / SVM + Nested NPT Ring-0 Backend (`driver/svm.c`)** | L | Very High | Today `noware_hv.sys` implements Intel VT-x/EPT + Shadow EPT02; adding AMD SVM (`VMRUN`, VMCB, Nested Page Tables) unlocks native Ring-0 bare-metal speed on Ryzen / EPYC hosts without falling back to WHPX or Soft-x86. |
| **2** | **Catalog (`.cat`) Generation + WHQL Attestation Signing Pipeline** | M | Very High | Generates `noware_hv.cat` (`Inf2Cat` / `osslsigncode`), wires GitHub Actions CI + EV/Azure Trusted Signing + Microsoft Hardware Dev Center attestation submission so `noware_hv.sys` loads with Secure Boot & HVCI ON (zero `testsigning` required). |
| **3** | **VirtIO-GPU Vulkan / Venus & Direct3D 12 Passthrough** | L | High | Upgrades the current D3D11 SVGA3D/VirGL path to VirtIO-GPU Venus (Vulkan command streaming) and D3D12 interop, enabling modern Linux/Windows 3D apps, DXVK, and GPU-accelerated WSL2 workloads. |
| **4** | **WSLg-Style Seamless Linux GUI Windows (`noware-wsl --gui`)** | M–L | High | Streams individual Wayland/X11 Linux app windows over VirtIO-VSOCK into native borderless Win32 windows with shared clipboard, HiDPI scaling, and audio — full drop-in parity with Microsoft WSLg without Hyper-V. |
| **5** | **Live RAM Snapshots, Instant Restore & Live VM Migration** | M–L | High | Extends disk snapshots to full vCPU + RAM + device state serialization (`zstd` compressed), enabling sub-second checkpoint/rollback for malware analysis, bare-metal boot debugging, and LAN live migration between `nowared` nodes. |
| **6** | **Hyper-V Generation-2 Enlightenments & VHDX Differencing Chains** | M | High | Adds Hyper-V synthetic timers/APIC enlightenments (`HV_X64_MSR_*`), VMBus fast-path, and native VHDX parent/child differencing chains so existing Hyper-V VMs boot at full speed directly inside `noware-hyperv`. |
| **7** | **USB-IP & PCIe / GPU VFIO Passthrough Manager** | M–L | High | Exposes host USB devices (webcams, serial debuggers, hardware security keys, Android ADB) and IOMMU-isolated PCIe devices directly to guests with hot-plug UI in `NoWare.exe`. |
| **8** | **Built-In OVMF / SeaBIOS / WSL Rootfs Auto-Downloader (SHA-256 Pinned)** | S–M | High | One-click verified download & caching of OVMF UEFI firmware, Ubuntu/Alpine/Debian WSL rootfs tarballs, and VirtIO guest drivers with strict SHA-256 verification and offline mirror support. |
| **9** | **Windows on ARM64 (`aarch64`) Native Suite + Hypervisor Backend** | L | Med–High | Adds ARM64 native binaries + WHPX/ARM64 EL2 backend for Snapdragon X / Apple Silicon (Parallels/VMware) Windows hosts, plus cross-arch x64-on-ARM64 translation integration. |
| **10** | **Live AI / MCP Guest Control & Automated OS Diagnostics (`noware-mcp`)** | S–M | Med–High | Expands `noware-mcp.exe` with live screenshot-to-OCR/vision inspection, automated keyboard/mouse injection, serial console streaming, and one-command BSOD / kernel panic root-cause reports for AI agents and CI. |
| **11** | **Deterministic CI Release Manifest & Real-Windows Smoke Runner** | S | High | Adds a GitHub Actions `windows-latest` + `ubuntu-latest` pipeline that compiles MSVC/WDK + MinGW x64/x86/XP + Inno Setup installers, runs `test_functional.exe` on Windows, verifies PE imports & Authenticode signatures, and publishes signed `SHA256SUMS.txt`. |
| **12** | **Virtual TPM 2.0 Persistent NVRAM & BitLocker PCR Testing** | M | Med | Adds encrypted host-side vTPM 2.0 state storage with deterministic PCR simulation so Windows 11 BitLocker + Secure Boot + Measured Boot scenarios can be tested end-to-end safely. |

