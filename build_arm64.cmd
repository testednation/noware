@echo off
setlocal
cd /d "%~dp0"

echo ============================================================================
echo  NoWare v2.13.0 - Native Windows on ARM64 (aarch64) Edition Builder
echo ============================================================================

if exist "C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat" (
    call "C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat" arm64 || exit /b 1
) else if exist "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvarsall.bat" (
    call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvarsall.bat" arm64 || exit /b 1
) else (
    echo [NoWare] Run inside VS 2022 ARM64 Native/Cross Tools Command Prompt.
)

if not exist build\arm64\obj mkdir build\arm64\obj

rc /nologo /fo build\arm64\obj\noware_arm64.res assets\noware.rc || exit /b 1

set "CORE_SRCS=src\blk\blk_raw.cpp src\blk\blk_vhd.cpp src\blk\blk_vhdx.cpp src\blk\blk_vmdk.cpp src\blk\blk_qcow2.cpp src\blk\blk_vdi.cpp src\blk\blk_dmg.cpp src\blk\blk_cow.cpp src\blk\blk_factory.cpp src\blk\blk_inspect.cpp src\blk\blk_fs_explorer.cpp src\blk\iso_builder.cpp src\accel\arm64_accel.cpp src\accel\accel_factory.cpp src\accel\soft_x86_accel.cpp src\accel\whpx_stub.cpp src\accel\noware_hv_accel.cpp src\vmm\memory_bus.cpp src\vmm\x86_decode.cpp src\vmm\legacy_pc.cpp src\vmm\uefi_platform.cpp src\vmm\storage_ide.cpp src\vmm\devices_ahci.cpp src\vmm\devices_nvme.cpp src\vmm\devices_e1000.cpp src\vmm\msix.cpp src\vmm\boot_proof.cpp src\vmm\tpm2.cpp src\vmm\vtpm_nvram.cpp src\vmm\wslg_bridge.cpp src\vmm\live_migration.cpp src\vmm\hyperv_enlightenments.cpp src\vmm\passthrough_mgr.cpp src\vmm\asset_downloader.cpp src\vmm\mcp_diagnostics.cpp src\vmm\virtio_core.cpp src\vmm\virtio_devices.cpp src\vmm\virtio_fs_balloon.cpp src\vmm\audio_usb.cpp src\vmm\snapshot.cpp src\vmm\vm_importer.cpp src\vmm\file_transfer.cpp src\vmm\docker_compose.cpp src\vmm\vm_profiles.cpp src\vmm\ova_clone.cpp src\vmm\vmware_parity.cpp src\vmm\virtualbox_parity.cpp src\vmm\hypercore_vmpal.cpp src\vmm\shared_bridge.cpp src\vmm\drag_drop.cpp src\vmm\firmware.cpp src\vmm\live_hardware.cpp src\vmm\live_p1.cpp src\vmm\firmware_boot.cpp src\vmm\secure_boot_x509.cpp src\vmm\beginner.cpp src\vmm\vm_machine.cpp src\gpu\framebuffer_hub.cpp src\gpu\svga3d.cpp src\gpu\virtio_gpu.cpp src\gpu\media_capture.cpp src\net\slirp_nat.cpp src\net\vnc_web_server.cpp src\net\serial_tcp_update.cpp"
set "WIN_LIBS=ws2_32.lib d3d11.lib dxgi.lib winmm.lib wininet.lib setupapi.lib bcrypt.lib shell32.lib user32.lib gdi32.lib comdlg32.lib dwmapi.lib d2d1.lib dwrite.lib ole32.lib uuid.lib mpr.lib wintrust.lib advapi32.lib"

cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude /c %CORE_SRCS% /Fobuild\arm64\obj\ || exit /b 1
lib /nologo /OUT:build\arm64\noware_core_arm64.lib build\arm64\obj\*.obj || exit /b 1

cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /DUNICODE /D_UNICODE /Iinclude src\ui\main.cpp build\arm64\noware_core_arm64.lib build\arm64\obj\noware_arm64.res %WIN_LIBS% /Fe:build\arm64\NoWare-v2.13.0-arm64.exe /link /SUBSYSTEM:WINDOWS || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude src\daemon\nowared.cpp build\arm64\noware_core_arm64.lib %WIN_LIBS% /Fe:build\arm64\nowared.exe || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude src\daemon\noware_cli.cpp build\arm64\noware_core_arm64.lib %WIN_LIBS% /Fe:build\arm64\noware-cli.exe || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude src\daemon\noware_hyperv.cpp build\arm64\noware_core_arm64.lib %WIN_LIBS% /Fe:build\arm64\noware-hyperv.exe || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude src\daemon\noware_wsl.cpp build\arm64\noware_core_arm64.lib %WIN_LIBS% /Fe:build\arm64\noware-wsl.exe || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude src\daemon\noware_mcp.cpp build\arm64\noware_core_arm64.lib %WIN_LIBS% /Fe:build\arm64\noware-mcp.exe || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude tests\test_functional.cpp build\arm64\noware_core_arm64.lib %WIN_LIBS% /Fe:build\arm64\test_functional.exe || exit /b 1

echo === ALL NOWARE v2.13.0 ARM64 (AARCH64) TARGETS BUILT SUCCESSFULLY ===
