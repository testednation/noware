@echo off
setlocal
cd /d "%~dp0"

echo ============================================================================
echo  NoWare v2.12.1 - 32-bit x86 Modern + Windows XP SP3 (5.01) Edition Builder
echo ============================================================================

set "MSVC_ROOT=C:\BuildTools\VC\Tools\MSVC\14.52.37025"
set "KIT_ROOT=C:\BuildTools\WindowsKits"
set "SDK_INC=%KIT_ROOT%\microsoft.windows.sdk.cpp\c\Include\10.0.28000.0"
set "SDK_LIB86=%KIT_ROOT%\microsoft.windows.sdk.cpp.x86\c"
set "KIT_BIN86=%KIT_ROOT%\microsoft.windows.sdk.buildtools\bin\10.0.28000.0\x86"

set "INCLUDE=%MSVC_ROOT%\include;%SDK_INC%\ucrt;%SDK_INC%\um;%SDK_INC%\shared;%SDK_INC%\winrt"
set "LIB=%MSVC_ROOT%\lib\x86;%SDK_LIB86%\ucrt\x86;%SDK_LIB86%\um\x86"
set "PATH=%MSVC_ROOT%\bin\Hostx64\x86;%KIT_BIN86%;%PATH%"

if not exist build\x86\obj\blk mkdir build\x86\obj\blk
if not exist build\x86\obj\accel mkdir build\x86\obj\accel
if not exist build\x86\obj\vmm mkdir build\x86\obj\vmm
if not exist build\x86\obj\gpu mkdir build\x86\obj\gpu
if not exist build\x86\obj\net mkdir build\x86\obj\net
if not exist build\x86\obj\daemon mkdir build\x86\obj\daemon
if not exist build\x86\obj\ui mkdir build\x86\obj\ui
if not exist build\xp\obj mkdir build\xp\obj

echo.
echo === [0/4] Compiling NoWare v2.12.1 Icon and Version Resource (x86/XP) ===
rc /nologo /fo build\x86\obj\noware_x86.res assets\noware.rc || exit /b 1

echo.
echo === [1/4] Building 32-bit x86 Universal Disk Engine (build\x86\noware-img.exe) ===
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude /c ^
   src\blk\blk_raw.cpp src\blk\blk_vhd.cpp src\blk\blk_vhdx.cpp ^
   src\blk\blk_vmdk.cpp src\blk\blk_qcow2.cpp src\blk\blk_vdi.cpp ^
   src\blk\blk_dmg.cpp src\blk\blk_cow.cpp src\blk\blk_factory.cpp src\blk\blk_inspect.cpp ^
   src\blk\blk_fs_explorer.cpp src\blk\iso_builder.cpp ^
   /Fo:build\x86\obj\blk\ || exit /b 1
lib /nologo /MACHINE:X86 /OUT:build\x86\noware_blk.lib build\x86\obj\blk\*.obj || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude src\blk\noware_img.cpp build\x86\noware_blk.lib build\x86\obj\noware_x86.res ^
   /Fe:build\x86\noware-img.exe /Fo:build\x86\obj\blk\ /link /MACHINE:X86 || exit /b 1

echo.
echo === [2/4] Building 32-bit x86 Accelerator + Soft-x86 + VMM Core + 3D GPU + SLIRP ===
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude /c ^
   src\accel\noware_hv_accel.cpp src\accel\whpx_accel.cpp src\accel\accel_factory.cpp ^
   src\accel\soft_x86_accel.cpp src\accel\arm64_accel.cpp ^
   /Fo:build\x86\obj\accel\ || exit /b 1
lib /nologo /MACHINE:X86 /OUT:build\x86\noware_accel.lib build\x86\obj\accel\*.obj || exit /b 1

cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude /c ^
   src\vmm\memory_bus.cpp src\vmm\x86_decode.cpp src\vmm\legacy_pc.cpp ^
   src\vmm\uefi_platform.cpp src\vmm\storage_ide.cpp src\vmm\devices_ahci.cpp src\vmm\devices_nvme.cpp src\vmm\devices_e1000.cpp src\vmm\msix.cpp src\vmm\boot_proof.cpp src\vmm\tpm2.cpp src\vmm\vtpm_nvram.cpp src\vmm\wslg_bridge.cpp src\vmm\live_migration.cpp src\vmm\hyperv_enlightenments.cpp src\vmm\passthrough_mgr.cpp src\vmm\asset_downloader.cpp src\vmm\mcp_diagnostics.cpp ^
   src\vmm\virtio_core.cpp src\vmm\virtio_devices.cpp src\vmm\virtio_fs_balloon.cpp ^
   src\vmm\audio_usb.cpp src\vmm\snapshot.cpp src\vmm\vm_importer.cpp ^
   src\vmm\file_transfer.cpp src\vmm\docker_compose.cpp src\vmm\vm_profiles.cpp ^
   src\vmm\ova_clone.cpp src\vmm\vmware_parity.cpp src\vmm\virtualbox_parity.cpp src\vmm\hypercore_vmpal.cpp src\vmm\shared_bridge.cpp src\vmm\firmware.cpp src\vmm\live_hardware.cpp src\vmm\live_p1.cpp src\vmm\firmware_boot.cpp src\vmm\secure_boot_x509.cpp src\vmm\beginner.cpp src\vmm\vm_machine.cpp ^
   /Fo:build\x86\obj\vmm\ || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude /c ^
   src\gpu\framebuffer_hub.cpp src\gpu\svga3d.cpp src\gpu\virtio_gpu.cpp src\gpu\media_capture.cpp ^
   /Fo:build\x86\obj\gpu\ || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude /c ^
   src\net\slirp_nat.cpp src\net\vnc_web_server.cpp src\net\serial_tcp_update.cpp ^
   /Fo:build\x86\obj\net\ || exit /b 1
lib /nologo /MACHINE:X86 /OUT:build\x86\noware_vmm.lib build\x86\obj\vmm\*.obj build\x86\obj\gpu\*.obj build\x86\obj\net\*.obj || exit /b 1

echo.
echo === [3/4] Building 32-bit x86 nowared.exe, noware-cli.exe, noware-vmrun.exe, and NoWare.exe ===
set "COMMON_LIBS86=build\x86\noware_vmm.lib build\x86\noware_accel.lib build\x86\noware_blk.lib ws2_32.lib d3d11.lib dxgi.lib winmm.lib wininet.lib setupapi.lib bcrypt.lib shell32.lib user32.lib wintrust.lib advapi32.lib"
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude src\daemon\nowared.cpp %COMMON_LIBS86% build\x86\obj\noware_x86.res ^
   /Fe:build\x86\nowared.exe /Fo:build\x86\obj\daemon\ /link /MACHINE:X86 || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude src\daemon\noware_cli.cpp %COMMON_LIBS86% build\x86\obj\noware_x86.res ^
   /Fe:build\x86\noware-cli.exe /Fo:build\x86\obj\daemon\ /link /MACHINE:X86 || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude src\daemon\noware_vmrun.cpp %COMMON_LIBS86% build\x86\obj\noware_x86.res ^
   /Fe:build\x86\noware-vmrun.exe /Fo:build\x86\obj\daemon\ /link /MACHINE:X86 || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude src\daemon\noware_vboxmanage.cpp %COMMON_LIBS86% build\x86\obj\noware_x86.res ^
   /Fe:build\x86\noware-vboxmanage.exe /Fo:build\x86\obj\daemon\ /link /MACHINE:X86 || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude src\daemon\noware_hyperv.cpp %COMMON_LIBS86% build\x86\obj\noware_x86.res ^
   /Fe:build\x86\noware-hyperv.exe /Fo:build\x86\obj\daemon\ /link /MACHINE:X86 || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude src\daemon\noware_wsl.cpp %COMMON_LIBS86% build\x86\obj\noware_x86.res ^
   /Fe:build\x86\noware-wsl.exe /Fo:build\x86\obj\daemon\ /link /MACHINE:X86 || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude src\daemon\noware_mcp.cpp %COMMON_LIBS86% build\x86\obj\noware_x86.res ^
   /Fe:build\x86\noware-mcp.exe /Fo:build\x86\obj\daemon\ /link /MACHINE:X86 || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++20 /Iinclude src\guest\noware_guest_agent.cpp ws2_32.lib user32.lib mpr.lib build\x86\obj\noware_x86.res ^
   /Fe:build\x86\noware-guest-agent.exe /Fo:build\x86\obj\daemon\ /link /MACHINE:X86 || exit /b 1
cl /nologo /utf-8 /O2 /EHsc /MT /W3 /std:c++20 /DUNICODE /D_UNICODE /Iinclude src\ui\main.cpp %COMMON_LIBS86% build\x86\obj\noware_x86.res ^
   user32.lib gdi32.lib comdlg32.lib shell32.lib dwmapi.lib d2d1.lib dwrite.lib ole32.lib ^
   /Fe:build\x86\NoWare.exe /Fo:build\x86\obj\ui\ /link /MACHINE:X86 /SUBSYSTEM:WINDOWS || exit /b 1

echo.
echo === [4/4] Building True Windows XP SP3 (5.01) x86 Edition (Zero Vista+ Imports + Icon) ===
cl /nologo /O2 /GS- /EHs-c- /Zc:threadSafeInit- /W3 /D_WIN32_WINNT=0x0501 /DWINVER=0x0501 /c ^
   src\ui\main_xp.cpp /Fo:build\xp\obj\main_xp.obj || exit /b 1
link /nologo /MACHINE:X86 /NODEFAULTLIB /ENTRY:XpWinMainEntry /SUBSYSTEM:WINDOWS,5.01 /OSVERSION:5.01 ^
   build\xp\obj\main_xp.obj build\x86\obj\noware_x86.res kernel32.lib user32.lib gdi32.lib shell32.lib comdlg32.lib advapi32.lib ole32.lib ws2_32.lib ^
   /OUT:build\xp\NoWare-XP.exe || exit /b 1

cl /nologo /O2 /GS- /EHs-c- /Zc:threadSafeInit- /W3 /D_WIN32_WINNT=0x0501 /DWINVER=0x0501 /c ^
   src\blk\noware_img_xp.cpp /Fo:build\xp\obj\noware_img_xp.obj || exit /b 1
link /nologo /MACHINE:X86 /NODEFAULTLIB /ENTRY:XpCliEntry /SUBSYSTEM:CONSOLE,5.01 /OSVERSION:5.01 ^
   build\xp\obj\noware_img_xp.obj build\x86\obj\noware_x86.res kernel32.lib user32.lib shell32.lib ^
   /OUT:build\xp\noware-img-xp.exe || exit /b 1

echo.
echo === ALL NOWARE v2.12.1 32-BIT X86 AND WINDOWS XP SP3 (5.01) TARGETS BUILT ===
