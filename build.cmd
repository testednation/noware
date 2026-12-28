@echo off
setlocal
cd /d "%~dp0"

echo ================================================================
echo  NoWare v2.13.0 - Native C/C++ KVM-Class Hypervisor and 3D Build
echo ================================================================

if not exist build\driver\noware_hv.sys (
    call driver\build_driver.cmd || exit /b 1
) else if /I "%~1"=="--driver" (
    sc stop NoWareHV >nul 2>&1
    call driver\build_driver.cmd || exit /b 1
    sc start NoWareHV >nul 2>&1
)

call env.cmd

if not exist build\obj\blk mkdir build\obj\blk
if not exist build\obj\accel mkdir build\obj\accel
if not exist build\obj\vmm mkdir build\obj\vmm
if not exist build\obj\gpu mkdir build\obj\gpu
if not exist build\obj\net mkdir build\obj\net
if not exist build\obj\daemon mkdir build\obj\daemon
if not exist build\obj\ui mkdir build\obj\ui

echo.
echo === [0/5] Compiling NoWare v2.13.0 Icon and Version Resource ===
rc /nologo /fo build\obj\noware_x64.res assets\noware.rc || exit /b 1

echo.
echo === [1/5] Building Universal Disk Engine and Inspector (noware_blk.lib + noware-img.exe) ===
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude /c ^
   src\blk\blk_raw.cpp src\blk\blk_vhd.cpp src\blk\blk_vhdx.cpp ^
   src\blk\blk_vmdk.cpp src\blk\blk_qcow2.cpp src\blk\blk_vdi.cpp ^
   src\blk\blk_dmg.cpp src\blk\blk_cow.cpp src\blk\blk_factory.cpp src\blk\blk_inspect.cpp ^
   src\blk\blk_fs_explorer.cpp src\blk\iso_builder.cpp ^
   /Fo:build\obj\blk\ || exit /b 1
lib /nologo /OUT:build\noware_blk.lib build\obj\blk\*.obj || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude src\blk\noware_img.cpp build\noware_blk.lib build\obj\noware_x64.res /Fe:build\noware-img.exe /Fo:build\obj\blk\ || exit /b 1

echo.
echo === [2/5] Building Accelerator HAL + Soft-x86 BIOS Engine (noware_accel.lib) ===
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude /c ^
   src\accel\noware_hv_accel.cpp src\accel\whpx_accel.cpp src\accel\accel_factory.cpp ^
   src\accel\soft_x86_accel.cpp src\accel\arm64_accel.cpp ^
   /Fo:build\obj\accel\ || exit /b 1
lib /nologo /OUT:build\noware_accel.lib build\obj\accel\*.obj || exit /b 1

echo.
echo === [3/5] Building VMM Core, UEFI, vTPM2, Docker Compose, Profiles, SLIRP and 3D GPU ===
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude /c ^
   src\vmm\memory_bus.cpp src\vmm\x86_decode.cpp src\vmm\legacy_pc.cpp ^
   src\vmm\uefi_platform.cpp src\vmm\storage_ide.cpp src\vmm\devices_ahci.cpp src\vmm\devices_nvme.cpp src\vmm\devices_e1000.cpp src\vmm\msix.cpp src\vmm\boot_proof.cpp src\vmm\tpm2.cpp src\vmm\vtpm_nvram.cpp src\vmm\wslg_bridge.cpp src\vmm\live_migration.cpp src\vmm\hyperv_enlightenments.cpp src\vmm\passthrough_mgr.cpp src\vmm\asset_downloader.cpp src\vmm\mcp_diagnostics.cpp ^
   src\vmm\virtio_core.cpp src\vmm\virtio_devices.cpp src\vmm\virtio_fs_balloon.cpp ^
   src\vmm\audio_usb.cpp src\vmm\snapshot.cpp src\vmm\vm_importer.cpp ^
   src\vmm\file_transfer.cpp src\vmm\docker_compose.cpp src\vmm\vm_profiles.cpp ^
   src\vmm\ova_clone.cpp src\vmm\vmware_parity.cpp src\vmm\virtualbox_parity.cpp src\vmm\hypercore_vmpal.cpp src\vmm\shared_bridge.cpp src\vmm\drag_drop.cpp src\vmm\firmware.cpp src\vmm\live_hardware.cpp src\vmm\live_p1.cpp src\vmm\firmware_boot.cpp src\vmm\secure_boot_x509.cpp src\vmm\beginner.cpp src\vmm\vm_machine.cpp ^
   /Fo:build\obj\vmm\ || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude /c ^
   src\gpu\framebuffer_hub.cpp src\gpu\svga3d.cpp src\gpu\virtio_gpu.cpp src\gpu\media_capture.cpp ^
   /Fo:build\obj\gpu\ || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude /c ^
   src\net\slirp_nat.cpp src\net\vnc_web_server.cpp src\net\serial_tcp_update.cpp ^
   /Fo:build\obj\net\ || exit /b 1
lib /nologo /OUT:build\noware_vmm.lib build\obj\vmm\*.obj build\obj\gpu\*.obj build\obj\net\*.obj || exit /b 1

echo.
echo === [4/5] Building nowared.exe, noware-cli.exe, noware-vmrun.exe, and NoWare.exe ===
set "COMMON_LIBS=build\noware_vmm.lib build\noware_accel.lib build\noware_blk.lib ws2_32.lib d3d11.lib dxgi.lib winmm.lib wininet.lib setupapi.lib bcrypt.lib shell32.lib user32.lib wintrust.lib advapi32.lib"
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude src\daemon\nowared.cpp %COMMON_LIBS% build\obj\noware_x64.res /Fe:build\nowared.exe /Fo:build\obj\daemon\ || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude src\daemon\noware_cli.cpp %COMMON_LIBS% build\obj\noware_x64.res /Fe:build\noware-cli.exe /Fo:build\obj\daemon\ || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude src\daemon\noware_vmrun.cpp %COMMON_LIBS% build\obj\noware_x64.res /Fe:build\noware-vmrun.exe /Fo:build\obj\daemon\ || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude src\daemon\noware_vboxmanage.cpp %COMMON_LIBS% build\obj\noware_x64.res /Fe:build\noware-vboxmanage.exe /Fo:build\obj\daemon\ || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude src\daemon\noware_hyperv.cpp %COMMON_LIBS% build\obj\noware_x64.res /Fe:build\noware-hyperv.exe /Fo:build\obj\daemon\ || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude src\daemon\noware_wsl.cpp %COMMON_LIBS% build\obj\noware_x64.res /Fe:build\noware-wsl.exe /Fo:build\obj\daemon\ || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude src\daemon\noware_mcp.cpp %COMMON_LIBS% build\obj\noware_x64.res /Fe:build\noware-mcp.exe /Fo:build\obj\daemon\ || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude src\guest\noware_guest_agent.cpp ws2_32.lib user32.lib mpr.lib shell32.lib build\obj\noware_x64.res /Fe:build\noware-guest-agent.exe /Fo:build\obj\daemon\ || exit /b 1
cl /nologo /utf-8 /O2 /EHsc /MT /W3 /std:c++20 /DUNICODE /D_UNICODE /Iinclude src\ui\main.cpp %COMMON_LIBS% build\obj\noware_x64.res ^
   user32.lib gdi32.lib comdlg32.lib shell32.lib dwmapi.lib d2d1.lib dwrite.lib ole32.lib uuid.lib ^
   /Fe:build\NoWare.exe /Fo:build\obj\ui\ /link /SUBSYSTEM:WINDOWS || exit /b 1

echo.
echo === [5/5] Building Automated Tests ===
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude tests\test_blk.cpp build\noware_blk.lib /Fe:build\test_blk.exe /Fo:build\obj\ || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude tests\test_vmm.cpp build\noware_accel.lib advapi32.lib /Fe:build\test_vmm.exe /Fo:build\obj\ || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude tests\test_pillars.cpp %COMMON_LIBS% /Fe:build\test_pillars.exe /Fo:build\obj\ || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude tests\test_file_transfer_docker.cpp %COMMON_LIBS% /Fe:build\test_file_transfer_docker.exe /Fo:build\obj\ || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude tests\test_dmg.cpp build\noware_blk.lib /Fe:build\test_dmg.exe /Fo:build\obj\ || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude tests\test_v13_apfs_packs.cpp %COMMON_LIBS% /Fe:build\test_v13_apfs_packs.exe /Fo:build\obj\ || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude tests\test_vmware_parity.cpp %COMMON_LIBS% /Fe:build\test_vmware_parity.exe /Fo:build\obj\ || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude tests\test_virtualbox_parity.cpp %COMMON_LIBS% /Fe:build\test_virtualbox_parity.exe /Fo:build\obj\ || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude tests\test_vhdx_vmpal_hypercore.cpp %COMMON_LIBS% /Fe:build\test_vhdx_vmpal_hypercore.exe /Fo:build\obj\ || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude tests\test_input_share_ui.cpp %COMMON_LIBS% /Fe:build\test_input_share_ui.exe /Fo:build\obj\ || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude tests\test_live_hardware.cpp %COMMON_LIBS% /Fe:build\test_live_hardware.exe /Fo:build\obj\ || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude tests\test_devices.cpp %COMMON_LIBS% /Fe:build\test_devices.exe /Fo:build\obj\ || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude tests\test_functional.cpp %COMMON_LIBS% /Fe:build\test_functional.exe /Fo:build\obj\ || exit /b 1

echo.
echo === ALL NOWARE v2.13.0 X64 TARGETS BUILT SUCCESSFULLY ===
