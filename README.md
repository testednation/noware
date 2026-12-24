<p align="center">
  <img src="assets/noware_icon.png" alt="NoWare Workstation Icon" width="128" height="128" />
</p>

<h1 align="center">NoWare Workstation v2.11.0</h1>

<p align="center">
  <strong>Native C/C++20 KVM-Class Hypervisor, 3D GPU Workstation, Hyper-V / WSL2 &amp; Docker Engine Replacement</strong><br/>
  Built from scratch for <strong>Windows 11/10/7 (x64 &amp; 32-bit x86)</strong>, genuine <strong>Windows XP SP3 (5.01)</strong>, and <strong>macOS (Apple Silicon arm64 &amp; Intel x86_64)</strong>
</p>

---

## Highlights & Feature Matrix

| Feature | Modern x64 (`NoWare-v2.11.0-x64.exe`) | 32-bit x86 (`NoWare-v2.11.0-x86.exe`) | Windows XP SP3 (`NoWare-v2.11.0-XP.exe`, portable) |
|---|:---:|:---:|:---:|
| **Hypervisor Engine** | Ring-0 Intel VT-x/EPT + **Nested VT-x / Shadow EPT02** (`driver/noware_hv.sys`, SHA-256 test-signed, auto-start) + WHPX Nested + Soft-x86 BIOS | Full 32-bit suite + 32-bit `driver/noware_hv.sys` (SHA-256 test-signed, XP SP3+ subsystem 5.1, runtime-gated) + Soft-x86 BIOS | Built-in 16-bit Real-Mode Soft-x86 CPU + BIOS (`INT 10h/13h/16h/1Ah`) + `\\.\NoWareHV` probe |
| **Native UI Engine** | Pure Win32 + Direct3D 11 + Direct2D 1.1 Fluent UI | Pure Win32 + Direct3D 11 + Direct2D 1.1 Fluent UI | Pure Win32 GDI Dark UI (`Subsystem 5.01`, **zero Vista+ imports**) |
| **3D GPU Acceleration** | **Hardware Direct3D 11** SVGA3D (HLSL stretch-blit + guest VB) + VirtIO-GPU (VirGL D3D11 + UEFI 3D coexistence) | SVGA3D (Direct3D 11) + VirtIO-GPU (VirGL) | Live `80×25` VGA Text Display + GDI Telemetry Sparklines |
| **Drop-In Replacements** | **Hyper-V** (`noware-hyperv` + PowerShell `NoWareHyperV`), **WSL2** (`noware-wsl` + `wsl` shim), **Docker Engine**, VMware (`vmrun`), VirtualBox (`vboxmanage`) | **Hyper-V**, **WSL2**, **Docker Engine**, VMware, VirtualBox (full 32-bit suite) | Built-in `\\.\pipe\docker_engine` + `:2375` + Compose Service Cards |
| **UEFI / OS Boot** | Full 64-bit EDK2 OVMF UEFI + Verified Alpine Linux 6.18.60 | Full OVMF UEFI + Alpine Linux + Soft-x86 | Bootable Floppy / MBR / Boot Sector (`.img`/`.vhd`/`.raw`) |
| **Universal Disk Engine** | RAW, ISO, **Apple DMG (UDIF/UDZO/ADC/HFS+/APFS)**, VHD, VHDX, VMDK, QCOW2, VDI + CoW + Creator & Converter | RAW, ISO, **DMG**, VHD, VHDX, VMDK, QCOW2, VDI + CoW | RAW/ISO/**DMG**/VHD/VHDX/VMDK/QCOW2/VDI Inspector + Fixed VHD Creator |
| **Explorer Right-Click** | **"Boot with NoWare"** (`--boot "%1"`) + **"Boot as Bare Metal with NoWare"** (`--bare-metal "%1"`) on all 15 formats + Docker YAML/Folders | **"Boot with NoWare"** on all 15 formats | **"Boot with NoWare"** on all 13 formats (native HKCU) |
| **File/Folder Drag & Drop** | `WM_DROPFILES` + R/W VirtIO-FS + Live Auto-Sync + Export | `WM_DROPFILES` + R/W VirtIO-FS + Live Auto-Sync | `WM_DROPFILES` + Recursive Share + Live Auto-Sync + Export |
| **Live Hardware Boot Test** | **🧪 Boot any disk/image as bare-metal hardware** (strict: UEFI+Secure Boot **enforced**+vTPM2, **AHCI** storage, **e1000** NIC, xHCI+PS/2, NO virtio/backdoors/agent/shared folders; mirror/win11: **NVMe**+e1000; bios: legacy MBR/El Torito), read-only + CoW overlay, watchdog verdict + JSON/txt report + exit codes; `noware-cli list-disks` / `live-test --disk \\.\PhysicalDriveN` / `secure-boot enroll` | Same CLI + GUI Bare Metal Boot/disk picker/USB test | — |
| **Snapshots & Portability** | Live sparse `.nwsnap` RAM/vCPU + `.nwvm` Library + Tray + USB Mode | Live sparse `.nwsnap` + `.nwvm` + Tray + USB Mode | `.nwsnap` RAM/CPU Save/Restore + Tray + Portable USB (`portable.flag`) |

---

## What's New in `v2.11.0` — Authenticode Driver Test-Signing, 32-Bit x86 Suite, Drop-In Hyper-V & WSL2 Replacements, Nested VT-x + Shadow EPT02 & D3D11 3D GPU

- **🔐 Authenticode Ring-0 Driver Test-Signing (`driver/sign_driver_linux.sh` + `driver/test_sign_driver.cmd`)**: Both x64 and 32-bit x86 `noware_hv.sys` drivers now set `IMAGE_DLLCHARACTERISTICS_FORCE_INTEGRITY` (`/INTEGRITYCHECK`) and carry cryptographically verified **SHA-256 Authenticode test signatures** (public `noware_test.cer` bundled; private keys are never committed or distributed). On Windows, `driver\test_sign_driver.cmd --self-sign --enable-testsigning` (and the Inno Setup `drivertestsign` task) can also generate a **one-time machine-local certificate**, sign `noware_hv.sys` via PowerShell with zero WDK/SDK required, trust the public cert, and immediately delete the private key (with clean `--untrust-cert` removal on uninstall).
- **🖥️ Full 32-Bit x86 Edition (`NoWare-v2.11.0-x86.exe` + 32-bit `noware_hv.sys` + `Setup-x86`)**: Complete 32-bit x86 cross-build and Inno Setup installer (`ISCC /DArch=x86 installer\noware_setup.iss` and `PerUser`) shipping all 14 tools, 32-bit Ring-0 driver (Subsystem 5.1), and Windows XP SP3 portable build (`NoWare-XP.exe`).
- **🔁 Drop-In Hyper-V Replacement (`noware-hyperv.exe` + `register_hyperv_replacement.cmd`)**: Replaces Microsoft Hyper-V with NoWare's bare-metal Ring-0 VT-x/EPT + Nested VT-x engine — installs the `NoWareHyperV` PowerShell module (`Get-VM`, `New-VM`, `Start-VM`, `Stop-VM`, `Set-VMProcessor`, `Set-VMMemory`, `Checkpoint-VM`, `Get-VMSnapshot`, `Get-VMSwitch`, `Import-HyperVVhdx`, `Remove-VM`), `hyperv` CLI shim, and optionally disables Microsoft Hyper-V launch (`bcdedit /set hypervisorlaunchtype off`) during Admin install so bare-metal VT-x is free (with full `--uninstall --restore-ms-hyperv` rollback).
- **🐧 Drop-In WSL2 Replacement (`noware-wsl.exe` + `register_wsl_replacement.cmd`)**: Native `wsl` CLI replacement (`--status`, `--version`, `-l -v`, `--install`, `--import`, `--export`, `-s`, `--unregister`, `--shutdown`, `-d <distro>`) running Linux distros on NoWare Ring-0 VT-x/EPT + dynamic VHDX + VirtIO-VSOCK + VirtIO-FS + VirtIO-GPU VirGL + Docker Engine — zero Microsoft Hyper-V required!
- **🧬 Nested Virtualization (Intel VT-x/EPT + Shadow EPT02 + WHPX)**: Ring-0 `driver/nested_vmx.c` exposes virtual VMX MSRs, software `VMCS12`, full L1 VMX instruction emulation (`VMXON`/`VMXOFF`/`VMCLEAR`/`VMPTRLD`/`VMPTRST`/`VMREAD`/`VMWRITE`/`VMLAUNCH`/`VMRESUME`/`INVEPT`/`INVVPID`), hardware `VMCS02` execution, L2→L1 exit reflection, and a pre-allocated 128-page Shadow EPT02 (`EPT12 → EPT01`) demand walker supporting 1 GB / 2 MB / 4 KB pages.
- **🎮 Hardware 3D GPU Acceleration (Direct3D 11 SVGA3D & VirtIO-GPU VirGL)**: Enumerates host DXGI adapters (discrete GPU preferred, WARP fallback), wires SVGA3D BAR2 FIFO MMIO, dynamic resolution resize, HLSL bilinear textured stretch-blit shader, and guest VB `DRAW_PRIMITIVES`. VirtIO-GPU adds D3D11 hardware acceleration + portable CPU VirGL `SUBMIT_3D` execution (`CLEAR`, `RESOURCE_COPY_REGION`, `BLIT`, `RESOURCE_INLINE_WRITE`, `SET_VERTEX_BUFFERS`, `DRAW_VBO`) and UEFI 3D coexistence via PCI subclass `0x02`.
- **📦 Inno Setup Full Auto-Configuration (`installer/noware_setup.iss` + `configure_accel.cmd`)**: Installs and auto-starts `NoWareHV` on boot (with optional local on-device test-signing), registers Hyper-V & WSL2 replacements, sets Windows High-Performance Discrete GPU preference (`GpuPreference=2;`), persists default 3D GPU (256 MB VRAM) & Nested VT-x settings, and cleans up everything on uninstall.

### Earlier: What's New in `v2.8.0` — Secure Boot X.509 + Microsoft Preset + OVMF Vars, MSI-X + NVMe BAR64 + Boot-Proof

- **🔐 Real X.509/Authenticode chain verification**: the Secure Boot pre-boot gate now verifies PE Authenticode signatures itself in the portable core — clean-room ASN.1/DER + PKCS#7 SignedData parser, SpcIndirectData digest vs the Authenticode PE hash, RSA PKCS#1 v1.5 and ECDSA P-256/P-384 signature checks, chain building to enrolled db certificates, signer validity at signing time, and dbx certificate revocation (exit 20 on refusal). Enroll a CA with `noware-cli secure-boot enroll --store FILE --cert ca.der` (DER or PEM); hash db/dbx entries keep working exactly as before.
- **🪟 Microsoft preset**: `noware-cli secure-boot preset microsoft --store FILE` enrolls fingerprint-only anchors for the Microsoft Corporation UEFI CA 2011, Microsoft Windows Production PCA 2011, Microsoft UEFI CA 2023, Windows UEFI CA 2023 and Microsoft Option ROM UEFI CA 2023 (published SHA-1 thumbprints — certificate bytes are **not** redistributed). A chain is trusted only when the anchor certificate is present in the image's PKCS#7 and its thumbprint matches; name-only trust never happens. `secure-boot show` lists preset state.
- **💾 OVMF NVRAM export**: `noware-cli secure-boot nvram --store FILE --out vars.bin [--ovmf-code OVMF_CODE.fd]` writes a vars sidecar (SecureBoot/SetupMode variables, db/dbx as genuine `EFI_SIGNATURE_LIST` blobs) and prints QEMU/OVMF pflash launch args. Enroll/revoke/clear/mode update the store the export is generated from, and the sidecar round-trips back into a store. No OVMF binary is bundled — in-firmware enforcement needs user-supplied OVMF, and preset anchors remain fingerprint records OVMF cannot enforce without the real certificates.
- **⚡ MSI-X interrupts**: AHCI (7 vectors), NVMe (5) and e1000 (3) now expose a real PCI MSI-X capability (table/PBA in BAR space, per-vector masking, pending-bit delivery on unmask) with **INTx fallback** retained when MSI-X is disabled. Completions raise their programmed vector (AHCI per-port, NVMe per-queue, e1000 by cause).
- **💽 NVMe 64-bit BAR**: BAR0/BAR1 form a 64-bit MMIO pair — firmware/OS can place the controller above 4 GB, doorbells included (register-tested with a >4 GB BAR). AHCI/e1000 BARs are unchanged and documented as-is.
- **🧪 Synthetic guest-boot proof**: `noware-cli boot-proof [--json]` **executes** a hand-assembled 16-bit boot sector on the soft-x86 BIOS engine (INT 10h marker, INT 13h marker-sector read verified in guest code), validates a hand-built PE32+ EFI application and **simulates** its serial-marker entry sequence (the engine is 16-bit only — no 64-bit UEFI execution claimed), reads planted markers via AHCI and NVMe register programming, checks e1000 link + frame loopback, and prints a JSON verdict. **Synthetic guest only** — this is not a Windows/Linux guest-boot claim.
- **🧩 Driver always bundled (standing rule)**: every portable ZIP (x64/x86/XP) and every installer (admin + per-user) ships the compiled `driver/noware_hv.sys` (x64 + x86, version 2.8.0) + INF + install/uninstall scripts. Driver task remains **unchecked by default**, unsigned warnings everywhere, installer never changes signing settings.
- **Honest limits**: no CRL/OCSP (dbx revocation, as in UEFI), no RSASSA-PSS/Ed25519 chain verification, timestamp countersignatures not verified (signingTime used for leaf validity); mingw cross-build — **WHPX disabled**, installers + driver unsigned/not load-tested, devices register-tested + synthetic-guest proof only, **not yet run on real Windows or a physical disk**.

### Earlier: What's New in `v2.7.0` — Beginner Wizard, Update Checker, Per-User Installers + NTFS Logs/Faults

- **🧭 First-run wizard**: on first GUI launch, a plain-language 5-step setup (what NoWare is, Bare Metal Boot explainer, ring-0 driver status + optional install with the unsigned warning, per-user Explorer context menus, update-check opt-in). Skip or finish — it **never re-nags**; reopen any time with the **🧭 First-run wizard** button on the Hardware tab, or inspect/reset with `noware-cli wizard --status|--reset|--complete`.
- **🔄 Update checker**: **🔄 Check for updates** button (Hardware tab) and `noware-cli update-check [--json]` (exit 0 = up to date, 3 = update available, 1 = offline/error) query the GitLab latest release for `ibay770/noware` with a `latest.txt` fallback, compare versions, and show a plain verdict + download link. It **never downloads or installs** anything; background checks at startup happen only if you opted in during the wizard.
- **👤 Per-user installers**: `NoWare-v2.7.0-Setup-x64-PerUser.exe` / `-Setup-x86-PerUser.exe` install to `%LocalAppData%\Programs\NoWare` with **no admin** (`PrivilegesRequired=lowest`), same payload including the driver files; context menus are per-user (HKCU). Installing the driver *service* still needs Administrator, so the per-user driver task explains and skips gracefully — run `driver\install_driver.cmd` as admin later if you want it.
- **🧩 Driver always bundled (standing rule)**: every portable ZIP (x64/x86/XP) and every installer (admin + per-user) ships the compiled `driver/noware_hv.sys` (x64 + x86, version 2.7.0) + INF + install/uninstall scripts. Driver task remains **unchecked by default**, unsigned warnings everywhere, installer never changes signing settings.
- **📋 NTFS log extraction**: `--extract-logs` now reads **NTFS** Windows volumes too (read-only MFT parser: boot sector, fragmented $MFT, resident + non-resident data runs, sparse holes, attribute lists, directory indexes incl. INDX blocks) — `SrtTrail.txt`, `setupact.log`, `ntbtlog.txt`, `Minidump/*.dmp`, Panther logs straight from the Windows volume on the overlay view. NTFS-compressed/encrypted/reparse files are reported per file; exFAT/ext/APFS remain honestly unsupported.
- **💥 Remaining faults implemented**: `storage-driver-removal` renames the storage boot driver (`storahci.sys`/`stornvme.sys`/`iaStor*`/…) and `cipolicy-active` renames a `CiPolicies\Active` `.cip` policy — both same-length renames **only in the CoW overlay** NTFS volume (directory index + `$FILE_NAME`), base-hash proven unchanged in tests, expecting `0x7B` / `0xc0430001` classes. Only `bitlocker-pcr` remains unsupported (TPM-sealed state; a fresh vTPM already produces the recovery prompt).
- **Honest limits**: mingw cross-build — **WHPX disabled**, installers + driver unsigned/not load-tested, GUI wizard compile-verified only, devices register-tested only, **not yet run on real Windows or a physical disk**.

### Earlier: What's New in `v2.6.1` — Ring-0 Driver Compiled + 32-bit/XP Editions

- **🧩 Ring-0 driver now compiled and shipped**: `noware_hv.sys` (Intel VT-x/EPT, `\\.\NoWareHV`, KVM-style IOCTLs) is cross-compiled with llvm-mingw (`driver/build_driver_mingw.sh`; WDK route `driver/build_driver.cmd` kept) and included under `driver/` in both portable ZIPs and both installers, with `noware_hv.inf` + `install_driver.cmd` / `uninstall_driver.cmd` / `driver_ctl.cmd`. Installer driver task is **unchecked by default** and the installer **never** enables test-signing or changes code-signing settings.
- **⚠️ Unsigned + not load-tested — read before installing the driver**: the `.sys` has no signature and has never been load-tested on real Windows. On **64-bit Windows with Secure Boot / HVCI**, Windows will refuse to start it (error 577) unless *you* enable test-signing mode yourself (`bcdedit /set testsigning on`, reboot — lowers boot security machine-wide, test PC only) or the driver gets attestation-signed. **32-bit Windows** (XP/Vista/7) does not enforce kernel signing the same way, so the x86 driver can load unsigned there. If the CPU has no VT-x/EPT, the driver still loads and reports capabilities = 0; VM creation is refused cleanly (`STATUS_NOT_SUPPORTED`), no bugcheck-by-design.
- **32-bit driver is runtime-gated**: the guest GPR frame / VM-entry path is 64-bit, so the x86 `.sys` never executes VMXON on a 32-bit host — it loads, creates the device, answers version/caps IOCTLs, and refuses VM creation. Real VT-x acceleration needs the x64 driver on 64-bit Windows 7+.
- **🪟 Windows XP SP3 edition now ships**: `NoWare-v2.6.1-XP-Portable.zip` + `NoWare-v2.6.1-XP.exe` — pure-Win32 GDI GUI (`NoWare-XP.exe`) + `noware-img-xp.exe`, subsystem **5.01**, `_WIN32_WINNT=0x0501`, no CRT, import-audited **zero Vista+ APIs**, plus the x86 driver (XP-targeted imports) under `driver/`. XP is **portable-only**: there is no XP Setup installer (Inno 7 needs MinVersion 6.1; XP would need Inno 5.6.1).
- **Honest limits**: mingw cross-build — **WHPX disabled** (MSVC `build.cmd` has it), installers unsigned/not install-tested, driver unsigned/not load-tested, GUI compile-verified only, devices register-tested only, **not yet run on real Windows or a physical disk**.

### Earlier: What's New in `v2.6.0` — Real AHCI/NVMe/e1000 Devices + Secure Boot Enforcement + Legacy BIOS

- **💽 Real PC-class device models** (merged device slice, [docs/devices.md](docs/devices.md)): **AHCI** ICH9 `8086:2922` (6 ports ATA/ATAPI, PRDT DMA, NCQ), **NVMe** `1B36:0010` (admin + 4 IO queues, PRP, DSM, write-zeroes), **e1000** 82540EM `8086:100E` (legacy rings, EEPROM/PHY, SLIRP NAT). Profiles now present them for real: `strict`/`uefi`/`winpe`/`linux` = **AHCI + e1000**, `mirror`/`win11` = **NVMe + e1000**, `bios` = IDE + e1000 — multi-disk (`--disk2`) lands on the same controller class, never a virtio fallback. A missing AHCI/NVMe boot driver now fails here exactly as on bare metal. Limits: **INTx only** (no MSI/MSI-X yet), NVMe BAR0 32-bit, register/unit-tested only — **no guest-boot proof yet**.
- **🔐 Secure Boot enforcement**: strict/mirror/win11 now **enforce** at NoWare's pre-boot gate — ESP boot images are SHA-256 hashed and checked against an enrolled **db/dbx** store *before* the VM starts; a refused primary image never executes and the run ends `secure-boot-violation` (**exit 20**). Manage the store beginner-style: `noware-cli secure-boot show|enroll|revoke|clear|mode --store FILE [--efi PATH|--hash SHA256]`; per-run: `--secure-boot enforce|off|setup --sb-store FILE [--sb-enroll-efi PATH] [--sb-enroll-target]` (trust-on-first-use). On a Windows host, Authenticode signatures trusted by the host (`WinVerifyTrust`) are also allowed. Honest limits: portable core is **hash-based db/dbx only** (no X.509 chain verification, no bundled Microsoft UEFI CA preset), OVMF NVRAM db/dbx is not wired, so a passed bootloader chain-loading a second unsigned image is not stopped. The `secure-boot-revoked-shim` fault is now **supported** (boot image hash added to dbx at the gate; base/overlay untouched).
- **🖥 Legacy BIOS machine mode**: `--profile bios` no longer falls back to UEFI. CSM-style real-mode boot (soft-x86 engine): MBR/boot-sector chainload at `0000:7C00` with `DL`=boot drive, INT 10h VGA text, INT 13h CHS + EDD LBA (writes go to the CoW overlay only), INT 16h/1Ah/12h/19h, and **El Torito** no-emulation + floppy-emulation ISO boot. VGA text + COM1 output land in the report. Limits: limited 16-bit instruction set (protected-mode boot code halts with an unsupported-opcode note), VGA text only, no PnP/ACPI BIOS services, El Torito hard-disk emulation reported not booted.
- **Safety invariants unchanged**: target opened read-only, CoW overlay for every guest/fault/BIOS write, no write-to-real-disk flag, system-disk warning preserved.
- **Honest limits**: mingw cross-build — **WHPX disabled**, **no ring-0 driver, no XP edition** in the package, installers unsigned/not install-tested, GUI compile-verified only, devices register-tested only, and **not yet run on real Windows or a physical disk**.

### Earlier: What's New in `v2.5.0` — 🖥 Bare Metal Boot + Live-Test P1 Slices

- **🖥 Bare Metal Boot (one click)**: boot an image/ISO/physical disk **as if it was booting on bare metal, but from the VM** — strict profile preselected, plain-language verdict (*"Booted like bare metal ✓"* / *"Would fail on bare metal: <reason> + next fix"*). CLI: `noware-cli bare-metal (--image PATH | --disk \\.\PhysicalDriveN) [--seconds N] [--report DIR] [--keep-overlay PATH] [--fault …] [--profiles …]` (also `--profile bare-metal` alias in `live-test`). GUI: prominent **🖥 Bare Metal Boot** button in the Hardware tab + **🔌 Test this USB** + physical-disk picker with inline ⚠ SYSTEM DISK warning. Explorer: **"Boot as Bare Metal with NoWare"** context menu next to "Boot with NoWare" (15 formats). Bare-metal-*like*, not identical (as of v2.5.0; AHCI/NVMe/e1000, Secure Boot enforcement and legacy BIOS landed in v2.6.0 above): IDE storage (not AHCI/NVMe), no e1000 NIC (strict = networking off), Secure Boot requested-not-enforced, fresh vTPM (BitLocker volumes may ask for the recovery key), BIOS profile falls back to UEFI — every gap is listed in the report, never faked.
- **🔀 A/B profile matrix**: `live-test --profiles strict,mirror,uefi,win11` runs each profile back-to-back on the same target, one combined JSON+txt report with per-profile verdict/stage/exit and a summary signal (e.g. *boots uefi, BSOD strict = missing-inbox-driver signal*).
- **💥 Overlay-only fault injection**: `--fault <scenario>` — config faults (`low-ram` 512 MB, `single-vcpu`, `rtc-skew` −10 years), block faults (`duplicate-signature`, `missing-esp`, `corrupt-esp`), FAT ESP file faults (`delete-boot-stl`/`corrupt-boot-stl` for the `0xc0430001` class, `delete-bcd`/`corrupt-bcd`, `missing-bootx64`/`corrupt-bootx64`, `fill-esp`). Applied **only through the CoW overlay** — the base/physical disk is never written (proven by base-hash tests). Each scenario declares its expected verdict; the report compares actual vs expected. Honestly **unsupported** (listed with reasons in `live-test --help`): `storage-driver-removal` and `cipolicy-active` (need NTFS registry-hive/volume writes), `bitlocker-pcr` (TPM-sealed state), `secure-boot-revoked-shim` (needs Secure Boot enforcement, P2).
- **🖼 Golden-screenshot diff**: `--golden <bmp> [--golden-threshold <%>]` reports pixel-diff % and writes a diff BMP (red = changed).
- **⏱ Boot-time regression**: `--baseline <report.json> --max-slowdown 20%` compares stage timestamps + duration (regression = >threshold slower *and* ≥1 s slower, or a baseline stage no longer reached). Exit **19** when the verdict passes but golden/regression fails.
- **📋 Log/minidump extraction**: `--extract-logs <dir>` pulls `SrtTrail.txt`, `setupact.log`, `ntbtlog.txt`, `Minidump/*.dmp`, journal/Panther logs from FAT volumes on the overlay-applied copy (never mounts the real disk RW); NTFS/ext/APFS volumes are reported as unsupported, not silently skipped.
- **🤖 Headless CI**: `--json-stdout` (machine JSON only on stdout), `--junit <file>` (JUnit XML), `--quiet-serial`.
- **💽 Multi-disk targets**: `--disk2`/`--image2` second disk (ESP on one disk, Windows on another), both read-only + CoW, wired through config and report. IDE slots fixed so a second disk no longer falls through to virtio-blk in strict mode.
- **Safety invariants unchanged**: target opened read-only, no write-to-real-disk flag exists, fault injection only via overlay, system-disk warning preserved.
- **Honest limits**: mingw cross-build — **WHPX disabled**, **no ring-0 driver, no XP edition** in the package, installers unsigned/not install-tested, GUI picker/Bare Metal button compile-verified only, and **not yet run on real Windows or a physical disk**.

### Earlier: What's New in `v2.4.1` — Inno Installers + Release Consistency Fix

- **📦 Inno Setup installers**: `NoWare-v2.4.1-Setup-x64.exe` and `NoWare-v2.4.1-Setup-x86.exe` install the full portable suite (GUI, `nowared`, `noware-cli`, `noware-vmrun`, `noware-vboxmanage`, `noware-mcp`, `noware-guest-agent`, `noware-img`, icon, docs) to Program Files, with optional Desktop shortcut, "Boot with NoWare" context menu (15 formats) and Docker Engine registration tasks. The old installer script expected MSVC/WDK build outputs that the shipped package never contained; it now packages the real payload.
- **🧾 README/release truth-fix**: the Quick Start previously promised a unified Setup and an XP SP3 portable that were not in the v2.4.0 package. It now lists exactly what ships (see below), and the register scripts locate the installed exe next to themselves instead of a stale hardcoded path.
- **🗺 Roadmap**: [docs/roadmap.md](docs/roadmap.md) — prioritized brainstorm (release consistency, A/B profile matrix, overlay-only fault injection, golden-screenshot diff, boot-time regression, log/minidump extraction, headless CI, GUI disk picker, AHCI/NVMe/e1000, Secure Boot enforcement, legacy BIOS). The P1 slices were implemented in v2.5.0 (above); P2+ remains brainstorm.
- **Honest limits of this package** (unchanged from v2.4.0): cross-built with mingw-w64, so **WHPX is disabled** (the MSVC `build.cmd` build has real WHPX), the **ring-0 driver (`noware_hv.sys`) and the Windows XP SP3 edition are not included**, and the binaries are compile/link- and unit-test-verified only — **not yet run on real Windows or a physical disk**.

### Earlier: What's New in `v2.4.0` — Live Hardware Boot Test (boot it like a real PC, catch the errors)

- **🧪 Live Hardware Boot Test**: boots a target disk or image **exactly as bare-metal hardware would** and catches/reports boot errors — before you swap the drive into a real PC.
  - **Safety model**: the real target is opened **read-only** and *always* wrapped in a copy-on-write overlay (ephemeral RAM by default, `--keep-overlay <file>` to inspect guest writes afterwards). There is deliberately **no option to write the real disk**. Testing the running system disk is allowed but warned about (host writes make the snapshot inconsistent; prefer USB/offline).
  - **Hardware profiles**: `strict` (UEFI + Secure Boot + vTPM 2.0, AHCI/NVMe-class storage intent, e1000-class NIC intent, xHCI + PS/2, **no virtio, no VMware/VBox backdoors, no guest agent, no shared folders** — missing inbox drivers surface), `mirror` (Mirror This PC), `uefi`, `bios`, `win11`, `winpe`, `linux`. Where NoWare doesn't implement a requested device yet (in v2.4.0: AHCI/NVMe controller, e1000 NIC, enforced Secure Boot, legacy BIOS machine — all landed by v2.6.0), the report records it as a **profile-vs-actual gap** instead of faking it — strict mode ran with networking off rather than a virtio NIC.
  - **Watchdog + verdict classifier**: framebuffer-change + serial/debugcon capture, stall detection, auto-screenshot at verdict, boot-stage timeline (firmware → bootloader → kernel → logon/desktop) and verdicts `pass-progressed`, `bsod`, `windows-recovery`, `bootloader-missing`, `no-bootable-device`, `kernel-panic`, `hung-black`, `timeout-still-loading`, `bitlocker-recovery` (proves winload was reached), `start-failed` — each with a distinct CI exit code. Known signatures include `0xc0430001`, `ACPI_BIOS_ERROR 0xA5`, `INACCESSIBLE_BOOT_DEVICE 0x7B`, BOOTMGR/BCD errors and kernel panic; blue-dominant framebuffer = BSOD/WinRE, black + no change = hung.
  - **CLI**: `noware-cli list-disks` (model/serial/bus/size/system-disk flag) and `noware-cli live-test (--disk \\.\PhysicalDriveN | --image PATH) [--profile …] [--seconds N] [--mem MB] [--vcpus N] [--report DIR] [--screenshot PATH] [--keep-overlay PATH] [--fail-on bsod,recovery,hang,…]`. Report = `live-test-report.json` + `.txt` (target, profile vs actual devices, timeline, verdict, error codes, screenshots, overlay writes, recommendations).
  - **GUI**: **🧪 Live Hardware Boot Test** button + profile picker in the Hardware tab, plain-language explanation, verdict toast, report in `Documents\NoWare\live-test\`. (Physical-disk picker is CLI-only for now; GUI targets the selected VM disk/ISO.)
  - Full guide + brainstormed roadmap (fault injection on the overlay copy, A/B profile matrix, golden-screenshot diff, boot-time regression, dump/log extraction, headless CI): [docs/live-hardware.md](docs/live-hardware.md).

### Earlier Highlights (`v2.3.0` — Seamless Click-Inside-VM, Auto-Mapped Shared Drives, macOS & `.dmg` Support + Resizable UI Text)

- **Seamless Click-Inside-VM & Full Guest Input (No Cursor Trapping)**:
  - Clicking inside the live VM Display focuses VM input (glowing blue border + `⌨ VM Input Active • Right-Ctrl` status) without ever clipping or hiding the host cursor — supporting left/right/middle clicks, double-clicks, drag-selection, IntelliMouse scroll wheel, and full `0xE0` extended keys (arrows, Win, Home/End/PgUp/PgDn/Delete).
  - **ACPI PS/2 Hardware (`PNP0303` IRQ 1 + `PNP0F13` IRQ 12)**: Added `ISA_.KBD_` and `ISA_.MOU_` to DSDT plus IntelliMouse wheel (`ID=0x03`, 4-byte packets) and IRQ 1/12 byte-drain re-assertion so Windows UEFI (`i8042prt.sys`) works out of the box.
  - **Zero-Signing Guest Agent (`noware-guest-agent.exe`)**: Pure Win32 userspace agent (no kernel driver signing required!) delivering exact absolute mouse sync, bidirectional clipboard, live Desktop drag-and-drop, and **automatic `Z:` network drive mapping**.
- **Auto-Mapped Shared Drives, Drag-and-Drop & macOS / `.dmg` Support**:
  - **Auto-Mapped Driverless FAT32 Share Drive + Built-in WebDAV (`http://10.0.2.2:8088`)**: Automatically built & attached on VM Power On with `noware-guest-agent.exe` and auto-mount scripts for Windows (`NoWare_Mount_Share.cmd`), macOS (`noware-mount-macos.command`), and Linux (`noware-mount-linux.sh`).
  - **macOS Workstation (DMG) & Native Apple UDIF `.dmg` Builder**: Pre-configured `macOS Workstation (DMG)` VM profile, `🍎 Pack DMG` button (`BuildMacOsDmgShareImage` generating authentic Apple UDIF `koly` + `mish` `.dmg` drives), and full UEFI + xHCI + CoW + APFS/HFS+ inspection/browsing when mounting or dropping `.dmg` files.
  - **Shared Folders Manager**: Link host folders in-place (`📁 + Folder`, zero copy) or copy on drop (`🔗 Link` / `📋 Copy`), with per-folder `R/W` / `RO` toggle and `✕` unlink.
- **Resizable UI Text & Draggable Panel Splitters (x64, x86 & Windows XP SP3 `5.01`)**:
  - Live proportional text & UI scaling (`75%–175%`) via `A-` / `100%` / `A+` toolbar buttons, `Ctrl++` / `Ctrl+-` / `Ctrl+0`, and `Ctrl+MouseWheel`, plus draggable left/right splitters saved to `ui_settings.ini` — plus `A-` / `A+` & keyboard zoom on Windows XP SP3 (`5.01`, zero Vista+ imports).

### Earlier Highlights (`v2.2.1` — Windows Server 2025 / Win11 Ring-0 UEFI Win32k GUI Boot Support)

- **Full Windows Server 2025 / Win11 Kernel & Win32k GUI Boot on Bare-Metal Ring-0 VT-x/EPT**:
  - **IOAPIC GSI Routing & HPET Timer 0**: Wired real 24-entry IOAPIC redirection routing into `InterruptController` and implemented HPET Timer 0 comparator/periodic/one-shot IRQ delivery so Windows `ntoskrnl.exe` receives clock and device interrupts after masking the legacy 8259 PIC.
  - **Local APIC `IRR`/`ISR`/`PPR`/`EOI` + Logical Destination Mode (`LDR`/`DFR`)**: Full `0x100..0x270` ISR/IRR bitmaps, `PPR (0x0A0)` calculation, `EOI (0x0B0)`, `IF`-gated injection, and Flat Logical Destination Mode Fixed IPI routing.
  - **x86-64 `CR8` / `TPR` / `ISR` APIC Priority Masking**: Strict Intel SDM Vol. 3A §10.8.3.1 interrupt prioritization (`(vec >> 4) > max(CR8, TPR>>4, HighestISR>>4)`) with highest-vector-first delivery, preventing single-vCPU spinlock self-deadlocks inside `ntoskrnl.exe`.
  - **ACPI `SCI_EN=1` & `DSDT` `PCI0._BBN` / `_CRS`**: PIIX4 ACPI PM initializes in hardware-ACPI mode (`SCI_EN=1`) with 32-bit `PM1a_EVT_BLK` access, and `DSDT` exposes full `PCI0` Bus/IO/MMIO resource templates so Windows `acpi.sys` boots cleanly without `ACPI_BIOS_ERROR (0xA5)`.
  - **CLI Boot Diagnostics (`noware-cli.exe run --trace`)**: Optional periodic live telemetry (`RIP`, `RFLAGS`, `CR8`, `LAPIC`, `HPET`, framebuffer pixel counts) for OS kernel bring-up.

### Earlier Highlights (`v2.2.0` — Full `[MS-VHDX]` / ReFS 3.x + VMPal AI Agent MCP + Scale Computing HyperCore)

- **True `[MS-VHDX]` v1 Support (Hyper-V / Windows Server / ReFS 3.14 / WinRE)**:
  - Fixed `[MS-VHDX]` Section 2.2.2 header layout (`LogVersion=0` at `+64`, `Version=1` at `+66`) so real Windows / Hyper-V / Server 29706 Dynamic & Fixed `.vhdx` images (e.g. `QuibbleKibble-Server29706-WinRE-ReFS.vhdx`) open, inspect, browse, and expand seamlessly!
  - Added **Microsoft ReFS (`3.x`)** filesystem detection (`"ReFS"` + version parsing), **Microsoft Reserved (MSR)** & **Windows Recovery (WinRE)** GPT type GUID recognition, **4Kn GPT** support, and **in-place Dynamic VHDX Capacity Expansion** (with automatic BAT relocation & CRC-32C region table update).
- **VMPal-Inspired AI Agent MCP Server (`noware-mcp.exe`) & Process Isolation**:
  - Built-in JSON-RPC 2.0 stdio **Model Context Protocol (MCP) server** (`noware-mcp.exe` for x64 & x86) so AI coding agents (Claude Code, Gemini CLI, Codex, Antigravity) can inspect disks, query cluster telemetry, take rollback checkpoints, and control VMs directly.
  - **Per-VM Agent Access Policy** (`🤖 Agent MCP: OFF/ON` in Hardware tab): disabled by default for safety, audited per action, with 1-click instant revoke.
  - **Per-VM Process Isolation (`🪟 Isolate VM` / `--isolated <vm_id>`)**: run any VM in its own standalone OS process.
- **Scale Computing `SC//HyperCore` Features**:
  - **SCRIBE / HEAT Auto-Tiering (`🔥 HEAT: P0–P11`)**: configurable `0–11` SSD Priority per VM with live I/O heat scoring and Tier 0 (NVMe/Flash) / Tier 1 (Balanced) / Tier 2 (Archive) placement.
  - **Self-Healing HA Watchdog (`🛡 HA Heal`)**: monitors Ring-0 VT-x status, host RAM, and `≥ 30 GB` free-space guard with composite `0–100%` Cluster Health scoring.
  - **Built-In Async DR Replication (`🔁 DR Replicate`)**: replicates VM config (`.nwvm` + `.vmx` + `.vbox`) and snapshots to a DR target with a **SHA-256 verification manifest** (`replica_manifest.sha256`) and tamper detection.
  - **Single-Pane-of-Glass HTML5 Web HUD (`http://127.0.0.1:6080/hud` + `/api/hud`)**: real-time browser cluster HUD with zero external management servers.

### Earlier Highlights (v2.1.0 — 1:1 Oracle VirtualBox Feature Parity)

- **Native VirtualBox Guest Additions PCI Device (`0x80EE:0xCAFE` + VMMDev Channel)**: Real VirtualBox `VMMDev` PCI peripheral on I/O `0xD000` handling `ReportGuestInfo`, `GetHostTime`, `GetMouseStatus`/`SetMouseStatus` seamless absolute pointer, `GetDisplayChangeRequest2` auto-resize hints, `GetSessionId`, and HGCM requests alongside VMware's `0x5658` `"VMXh"` backdoor.
- **1:1 `VBoxManage`-Compatible CLI (`noware-vboxmanage.exe`)**: Full VirtualBox automation CLI for x64 & 32-bit x86 (`list vms|runningvms|hostinfo|hostonlyifs|natnetworks|usbhost`, `createvm`, `modifyvm`, `showvminfo`, `createmedium`, `modifymedium --resize|--compact`, `clonemedium`, `sharedfolder add|remove|list`, `guestproperty set|get|enumerate`, `snapshot list|take|restore|delete`, `export`, `import`, `startvm`).
- **Round-Trip VirtualBox 7.x `.vbox` XML (v1.19) Exporter & Upgraded Importer**: Export VMs to `.vbox` XML with full `<Hardware>` (EFI/BIOS, TPM 2.0, VBoxSVGA/VMSVGA 3D, Clipboard/DnD mode), `<StorageControllers>`, `<SharedFolders>`, and `<GuestProperties>`, and import them cleanly back.
- **Native Dynamic/Fixed `.vdi` Capacity Expander**: In-place Oracle VirtualBox `.vdi` growth (`VBoxManage modifymedium disk <file.vdi> --resize <MB>` & UI **`↔ Expand`**) with safe BAM relocation & data-block shifting.
- **VirtualBox Shared Folders & Multi-Mode Clipboard/DnD**: Per-VM named Shared Folders (`autoMount`, `readOnly`), Guest Properties, and 1-click `Bidirectional / HostToGuest / GuestToHost / Disabled` Clipboard & Drag-and-Drop toggle in the UI.

### Earlier Highlights (v2.0.0 — 1:1 VMware Workstation Pro Feature Parity)

- **True Multi-vCPU SMP (`INIT-SIPI-SIPI`)**: Local APIC ICR (`0x300`/`0x310`) dispatches Startup IPIs to dynamically boot secondary AP vCPUs (`1–16` cores) at real-mode CS:IP (`vector << 8`), with live `Active/Total vCPUs` telemetry.
- **Native PS/2 Mouse (8042 IRQ 12) + VMware Tools `0x5658` `"VMXh"` Backdoor & VMMouse**: Seamless host↔guest mouse movement, buttons, and wheel directly inside the Display viewport, plus native `0x5658`/`0x5659` VMware Tools protocol (`GETVERSION`, `GETMEMSIZE`, `GETHZ`, `GETTIME`, host→guest Clipboard sync, and `VMMouse` absolute coordinates).
- **Full Guest Power & Input Controls**: One-click **Graceful ACPI Shutdown** (PIIX4 `PWRBTN_STS` + SCI IRQ 9), **Cold Reset**, **Suspend-to-Disk (`.nwmem`)**, and **Hardware `Ctrl+Alt+Del`**.
- **Hierarchical Branching Snapshot Tree Manager & AutoProtect**: Parent→child snapshot trees with visual indentation, `★ CURRENT` indicator, **Revert**, **Delete & Consolidate** (re-parenting child branches cleanly), and rolling **AutoProtect** policies.
- **Virtual Network Editor & Traffic Shaper**: Interactive **`VMnet0` (Bridged)**, **`VMnet1` (Host-Only)**, **`VMnet8` (NAT)**, and private **LAN Segments** (`LAN-1`) with DHCP pools and bandwidth/latency/loss presets (`Unlimited`, `100 Mbps`, `4G LTE`, `3G Lossy`).
- **Authenticated VM Encryption (AES-256-GCM + PBKDF2-SHA256)**: Encrypt & unlock `.nwvm`, `.nwsnap`, or disk files natively via Windows CNG (`bcrypt.dll`, 100,000 PBKDF2 iterations + 128-bit GCM authentication tag).
- **Round-Trip VMware Workstation 17.x `.vmx` Exporter, Full Clone & Disk Expander**: Export VMs directly to `.vmx` (`virtualHW.version = "21"`), create independent **Full Clones**, and grow RAW / Fixed VHD disks in-place with automatic Connectix footer relocation & checksum recomputation.
- **1:1 `vmrun`-Compatible Automation CLI (`noware-vmrun.exe`)**: Script VMs with familiar VMware commands (`list`, `start`, `listSnapshots`, `snapshot`, `revertToSnapshot`, `deleteSnapshot`, `clone`, `exportVmx`, `encrypt`, `decrypt`, `expandDisk`, `vnet`, `copyFileFromHostToGuest`, `writeVariable`, `readVariable`).

### Earlier Highlights (v1.3.2)

- **GUI Boot as Default (`🖥 Display` Tab)**: Full 64-bit UEFI GOP graphical boot (`🖥 GUI Boot`) is now the clean default landing view with an unobstructed framebuffer viewport and a subtle top-right live resolution badge (`GUI Boot • WxH GOP`).
- **Dedicated `>_ Console` Tab**: Moved UEFI firmware (`0x402`) and COM1 (`0x3F8`) serial output into its own full-height interactive terminal tab with **`📋 Paste`**, **`↵ Enter`**, **`Ctrl+C`**, **`🔌 COM1 TCP (:4444)`**, **`🗑 Clear`**, and an optional mini-overlay toggle.
- **Interactive Memory (RAM) Slider & Custom MB Input**: Drag the live RAM slider (`128 MB – 2816 MB`, 64 MB steps) directly in the right panel or click the MB box / **`✎ Custom MB`** to type any exact custom RAM size in MB.

### Earlier Highlights (v1.3.1)

- **Full UEFI GOP Display & Windows Server 2025 / WinPE Boot Fixes**:
  - **Dynamic VRAM `BAR0` EPT Remapping**: `BochsVgaPciDevice` (`00:02.0`) dynamically remaps EPT slot 18 whenever OVMF relocates `BAR0`, dropping UEFI graphics MMIO exits from 2,097,329 → 58 and enabling crisp 1280×800×32 UEFI GOP / Windows Boot Manager display.
  - **Full ACPI 2.0 `fw_cfg` Table Builder + HPET & Local APIC Timers**: Serves `DSDT`, `FACS`, `FADT`, `MADT`, `HPET`, `RSDT`, `XSDT`, `RSDP` via QEMU `etc/table-loader` plus QPC-backed HPET (`0xFED00000`) and rate-limited Local APIC timer ticks (`0xFEE00000`).
  - **OVMF PCI IRQ Pin & ATAPI Multi-Chunk PIO Fixes**: Fixed `SetPciIntLine` assert on `00:00.0`, added ATA `0xEF` (`SET FEATURES`), multi-chunk ATAPI PIO transfers (>64 KB) for 400+ MB `boot.wim` images, 8259 PIC ICW/IMR masking, and 8042 PS/2 keyboard controller commands.
- **Ring-0 Intel VT-x/EPT Driver (`noware_hv.sys`) Hardening**:
  - Full non-VMCS host state isolation (`CR2`, `IA32_KERNEL_GS_BASE`/`SWAPGS`, `STAR`/`LSTAR`/`CSTAR`/`FMASK`, `FXSAVE64`/`FXRSTOR64`) under `_disable()`/`_enable()`.
  - Virtualized `CR8` (`CPU_BASED_CR8_LOAD_EXITING | CPU_BASED_CR8_STORE_EXITING`) and `VMX_EXIT_CR_ACCESS` (`CR4`/`CR8`), plus immediate `DISPATCH_LEVEL` yield on `VMX_EXIT_EXTERNAL_INTERRUPT` to eliminate `0x133 DPC_WATCHDOG_VIOLATION`.
- **NoWare Desktop GUI Improvements**:
  - Fixed Direct2D 96-DPI scaling / swapchain sizing so the full toolbar, sidebars, and telemetry panel fit cleanly on scaled displays; added aspect-ratio-preserving guest display, `WM_KEYUP` break scancodes, automatic 2 GB RAM sizing for Windows/WinPE ISOs, and `noware-cli run --screenshot <bmp>`.

### Earlier Highlights (v1.3.0)

- **Full Apple APFS Support (`src/blk/blk_fs_explorer.cpp`)**: Parses **APFS Container Superblocks (`NXSB`)**, **Object Maps (`OMAP`)**, **APFS Volume Superblocks (`APSB`)**, and **FS Root B-Trees** (`DIR_REC` + `FILE_EXTENT`) to browse & extract files directly from APFS volumes (inside `.dmg`, `.vhd`, `.vhdx`, `.qcow2`, `.raw`) without booting — plus APFS detection in Windows XP SP3 (`5.01`).
- **Fullscreen (`F11`), Screenshot (`F12`) & Zero-Dependency `.avi` Video Recorder (`src/gpu/media_capture.cpp`)**: Save screenshots to BMP + Clipboard and record live VM displays to standard RIFF-AVI videos with zero FFmpeg required.
- **Built-In VNC (`RFB 3.8`, `:5900`) & Live Web Browser Console (`http://127.0.0.1:6080`) (`src/net/vnc_web_server.cpp`)**: Stream & control running VMs from any VNC client or web browser (also on Windows XP SP3!).
- **Instant Zero-Space Linked Clones & `.ova`/`.ovf` Appliance Importer/Exporter (`src/vmm/ova_clone.cpp`)**: Clone VMs via `.nwdiff` overlays using ~0 MB extra space, import/export `.ova`/`.ovf`, and launch all **15 formats** from Windows Explorer **"Boot with NoWare"**.
- **Built-In Disk File Explorer (`noware-img ls` / `extract`)**: Browse & extract files without booting from **APFS**, **ISO-9660**, **Linux ext4**, and **FAT16/FAT32**.
- **Folder-to-ISO Maker & Unattended OS Auto-Install (`src/blk/iso_builder.cpp`)**: Build ISO-9660 images, `cloud-init` (`CIDATA`), and Windows `autounattend.xml` ISOs in 1 click.
- **COM1-over-TCP (`:4444`), Host USB Inventory (`SetupAPI`) & Live GitLab Update Checker (`src/net/serial_tcp_update.cpp`)**.

### Earlier Highlights (v1.2.0)

- **Native Apple macOS `.dmg` Support (`src/blk/blk_dmg.cpp`)**: Built-in zero-dependency Apple UDIF `koly` trailer, XML plist `blkx`/`mish` chunk tables, **Zlib/UDZO (`0x80000005`)**, **Apple ADC (`0x80000004`)**, and Raw/UDRW `.dmg` reader + converter, plus **Apple Partition Map (APM)**, **HFS+**, and **APFS** inspection across x64, 32-bit x86, and Windows XP SP3 (`5.01`).
- **"Boot with NoWare" Explorer Context Menu (`register_context_menu.cmd`)**: One-click Windows right-click **"Boot with NoWare"** (with custom NoWare icon and instant `--boot "%1"` auto-boot) across all 13 supported formats (`.iso`, `.dmg`, `.vhd`, `.vhdx`, `.vmdk`, `.qcow2`, `.vdi`, `.raw`, `.img`, `.flp`, `.vmx`, `.vbox`, `.nwvm`) plus Docker `.yml`/`.yaml`/Folders.

### Core Platform Features (v1.2.0+)

1. **Live Interactive Console & Clipboard Sync**: Type directly into booted Linux/UEFI/BIOS guest consoles (`COM1` / `INT 16h` / PS/2) or click **Paste** to stream host clipboard text straight into the guest.
2. **Bootable Soft-x86 CPU + BIOS Interrupt Engine**: Real-mode x86 CPU emulator with `INT 10h` VGA `80×25`, `INT 13h` disk/floppy reads, `INT 16h` keyboard, `INT 1Ah` clock, and `COM1` — boots real boot sectors on Windows XP SP3 with **zero VT-x hardware** and acts as a software fallback on modern PCs.
3. **Full Docker Engine Replacement & Compose Project Launcher**:
   - Hosts live Docker HTTP/1.1 API on **`\\.\pipe\docker_engine`** and **`tcp://127.0.0.1:2375`** (`/_ping`, `/version`, `/info`, `/containers/create`, `/start`, `/stop`, `/logs`, `/remove`, `/containers/json`, `/images/create`, `/images/json`).
   - Drop or right-click any `docker-compose.yml` or `Dockerfile` to parse services into live **Service Cards**, auto-map `ports:` into SLIRP NAT, and stage project files into the guest share.
4. **Visual Disk Creator, Format Converter & Snapshot Time-Machine**: Create new VHD/VHDX/QCOW2/RAW disks, convert between formats, inspect MBR/GPT partitions (`noware-img inspect`), compact sparse disks, and capture/restore `.nwsnap` snapshots.
5. **Multi-VM Library (`.nwvm`), Beginner Wizard, System Tray & Portable USB Mode**: Click **+ New VM** for 1-click OS presets, minimize to the Windows notification tray (`Shell_NotifyIconW`) with our custom multi-resolution **NoWare** icon, or drop `portable.flag` next to the EXE for self-contained USB operation.
6. **Host-Proxied SLIRP NAT (ARP/DHCP/ICMP/DNS) + Live Two-Way Folder Auto-Sync**: Built-in user-mode networking forwards guest DNS queries (`UDP 53`) via Winsock2 with zero TAP drivers, and `FindFirstChangeNotificationW` auto-refreshes `NoWareShare` in real time.
7. **Native `WSLReloaded` Integration**: `nowared.exe` bridges `\\.\pipe\noware-vmm-ctl` and VirtIO-VSOCK (`127.0.0.1:51900`) directly into `WSLReloaded`'s `computecore.dll`.

---

## Quick Start

### 1. Run Prebuilt `v2.11.0` Releases
Download from the **GitLab Releases** page (mirrored on GitHub `testednation/noware`). These are all the assets that ship — if a file isn't listed here, it isn't in the release:
- **`NoWare-v2.11.0-Setup-x64.exe`** / **`NoWare-v2.11.0-Setup-x86.exe`** — Inno Setup installers (Program Files, admin; auto-installs & starts `NoWareHV` Ring-0 driver on boot with optional on-device test-signing, registers Hyper-V & WSL2 replacements, configures High-Performance discrete GPU preference, enables 3D GPU Accel + Nested VT-x defaults, optional WHPX coexistence, Desktop shortcut, context menus, and Docker registration).
- **`NoWare-v2.11.0-Setup-x64-PerUser.exe`** / **`NoWare-v2.11.0-Setup-x86-PerUser.exe`** — per-user installers (`%LocalAppData%\Programs\NoWare`, **no admin**), configures GPU acceleration & Nested VT-x defaults; driver service install explains + skips (needs admin).
- **`NoWare-v2.11.0-x64-Portable.zip`** / **`NoWare-v2.11.0-x64.exe`** — 64-bit Windows 10/11 portable suite incl. test-signed `driver/` (`noware_hv.sys`, `noware_test.cer`, `test_sign_driver.cmd`) and `configure_accel.cmd`.
- **`NoWare-v2.11.0-x86-Portable.zip`** / **`NoWare-v2.11.0-x86.exe`** — Native 32-bit x86 portable suite incl. test-signed x86 `driver/`.
- **`NoWare-v2.11.0-XP-Portable.zip`** / **`NoWare-v2.11.0-XP.exe`** — Windows XP SP3 edition (subsystem 5.01, zero Vista+ imports): GUI + `noware-img-xp.exe` + test-signed x86 driver. Portable only, no XP Setup.
- **`NoWare-v2.11.0-source.zip`** + **`RELEASE-NOTES-v2.11.0.md`** + **`SHA256SUMS.txt`** — full source at the v2.11.0 tag, release notes, and hashes of every asset.

**Driver signing note:** `noware_hv.sys` (both x64 and 32-bit x86) is **SHA-256 Authenticode test-signed** with `IMAGE_DLLCHARACTERISTICS_FORCE_INTEGRITY` (not Microsoft WHQL attestation-signed). On 64-bit Windows with Secure Boot / HVCI enabled, Windows will refuse test-signed drivers until Secure Boot is disabled and Windows Test Signing is enabled (`driver\test_sign_driver.cmd --trust-cert --enable-testsigning`, or `--self-sign --enable-testsigning` to re-sign with a one-time machine-local certificate and delete the private key), followed by a reboot. On 32-bit Windows XP/Vista/7, the driver loads without DSE (runtime-gated where VT-x is unavailable). Cross-built MinGW packages disable WHPX (MSVC builds include it).

### 2. Register as Your System Docker Engine Replacement
```cmd
register_docker_replacement.cmd
```
This configures `DOCKER_HOST=npipe:////./pipe/docker_engine`, creates Docker context `noware` in `~/.docker/config.json`, sets `NOWARE_BACKEND=1`, and adds **"Launch Docker Project with NoWare"** to the Windows Explorer right-click menu on `.yml`/`.yaml` files and folders.

### 3. Build from Source (MSVC + Windows SDK/WDK)
```cmd
:: Build 64-bit x64 suite (Ring-0 driver, disk engine, VMM, daemon, CLI, D3D11/D2D UI, tests)
build.cmd

:: Build native 32-bit x86 AND true Windows XP SP3 (5.01) editions
build_x86_xp.cmd

:: Run full automated verification suite (disk formats, VT-x/EPT, UEFI OVMF, Pillars, WSLReloaded)
pwsh -NoProfile -ExecutionPolicy Bypass -File run_tests.ps1
```

### 4. Build & Run Native macOS Edition (Apple Silicon `arm64` & Intel `x86_64`)
NoWare Workstation includes a full native macOS Cocoa/AppKit workstation app (`NoWare.app`), Apple `Hypervisor.framework` accelerator (both Apple Silicon `arm64` & Intel VT-x/EPT), portable Universal Disk Engine (`noware-img`), and native macOS Guest Agent (`noware-guest-agent-macos`):
```bash
# Build native host-architecture NoWare.app, sign Hypervisor entitlement, self-test, and package .dmg:
chmod +x build_macos.sh
./build_macos.sh

# Or build a Universal2 (Apple Silicon + Intel) .app and .dmg:
./build_macos.sh --universal

# Launch NoWare Workstation on macOS:
open build/macos/NoWare.app
```
Or build via CMake (`cmake -B build/cmake && cmake --build build/cmake`).
Inside any **macOS Guest VM**, double-click **`noware-mount-macos.command`** on the auto-attached `NoWare Share` drive (or run `noware-guest-agent-macos`) to automatically mount `/Volumes/NoWareShare`, sync clipboard (`pbcopy`/`pbpaste`), receive drag-and-drop files in `~/Desktop/NoWare Shared`, and enable seamless absolute mouse clicks.

### 5. Boot-Test Alpine Linux Directly on Ring-0 Intel VT-x/EPT
```cmd
build\noware-cli.exe run --mem 512 --seconds 5 ^
  --kernel firmware\alpine\boot\vmlinuz-virt ^
  --initrd firmware\alpine\boot\initramfs-virt ^
  --disk "C:\Program Files\VMware-WSL\distro.vhd"
```
