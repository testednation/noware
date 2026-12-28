cmake_minimum_required(VERSION 3.20)
project(NoWareWorkstation VERSION 2.13.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Portable Universal Disk Engine (RAW, ISO, Apple DMG, VHD, VHDX, VMDK, QCOW2, VDI, CoW)
add_library(noware_blk STATIC
    src/blk/blk_raw.cpp
    src/blk/blk_vhd.cpp
    src/blk/blk_vhdx.cpp
    src/blk/blk_vmdk.cpp
    src/blk/blk_qcow2.cpp
    src/blk/blk_vdi.cpp
    src/blk/blk_dmg.cpp
    src/blk/blk_cow.cpp
    src/blk/blk_factory.cpp
)
target_include_directories(noware_blk PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

# Live Hardware Boot Test core (portable classifier/profiles/report; v2.4.0)
add_library(noware_livehw STATIC src/vmm/live_hardware.cpp src/vmm/live_p1.cpp src/vmm/firmware_boot.cpp src/vmm/secure_boot_x509.cpp src/vmm/beginner.cpp src/accel/soft_x86_accel.cpp)
target_include_directories(noware_livehw PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(noware_livehw PUBLIC noware_blk)
if(WIN32)
    target_link_libraries(noware_livehw PUBLIC wintrust wininet)
endif()

# Real PC-class devices + v2.12.0 portable subsystems (VirtIO-GPU VirGL/Venus, WSLg, Live Migration, Hyper-V Gen2, USB-IP/VFIO, Assets, ARM64, MCP Diag, vTPM NVRAM)
add_library(noware_devices STATIC
    src/vmm/devices_ahci.cpp src/vmm/msix.cpp src/vmm/boot_proof.cpp
    src/vmm/devices_nvme.cpp
    src/vmm/devices_e1000.cpp
    src/vmm/memory_bus.cpp
    src/vmm/virtio_core.cpp
    src/vmm/wslg_bridge.cpp
    src/vmm/live_migration.cpp
    src/vmm/hyperv_enlightenments.cpp
    src/vmm/passthrough_mgr.cpp
    src/vmm/asset_downloader.cpp
    src/vmm/mcp_diagnostics.cpp
    src/vmm/vtpm_nvram.cpp
    src/vmm/drag_drop.cpp
    src/accel/arm64_accel.cpp
    src/gpu/framebuffer_hub.cpp
    src/gpu/virtio_gpu.cpp
)
target_include_directories(noware_devices PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(noware_devices PUBLIC noware_blk)
if(WIN32)
    target_link_libraries(noware_devices PUBLIC d3d11 dxgi wininet)
endif()

enable_testing()
add_executable(test_live_hardware tests/test_live_hardware.cpp)
target_link_libraries(test_live_hardware PRIVATE noware_livehw)
add_test(NAME live_hardware COMMAND test_live_hardware)

add_executable(test_devices tests/test_devices.cpp)
target_link_libraries(test_devices PRIVATE noware_devices noware_livehw)
add_test(NAME devices COMMAND test_devices)

add_executable(test_functional tests/test_functional.cpp)
target_link_libraries(test_functional PRIVATE noware_devices noware_livehw noware_blk)
add_test(NAME functional COMMAND test_functional WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

if(APPLE)
    enable_language(OBJCXX)

    add_executable(noware-img
        src/macos/noware_img_macos.cpp
        src/macos/noware_macos_bridge.cpp
    )
    target_link_libraries(noware-img PRIVATE noware_blk pthread)

    add_executable(noware-guest-agent-macos
        src/guest/noware_guest_agent_macos.cpp
    )
    target_link_libraries(noware-guest-agent-macos PRIVATE
        "-framework ApplicationServices"
        "-framework CoreFoundation"
    )

    add_executable(NoWare MACOSX_BUNDLE
        src/ui/main_macos.mm
        src/macos/noware_macos_bridge.cpp
        src/accel/accel_factory.cpp
        src/accel/hvf_accel.cpp
        src/accel/soft_x86_accel.cpp
    )
    target_compile_options(NoWare PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
    target_link_libraries(NoWare PRIVATE
        noware_blk
        pthread
        "-framework Cocoa"
        "-framework Hypervisor"
        "-framework QuartzCore"
        "-framework CoreGraphics"
    )
    set_target_properties(NoWare PROPERTIES
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/macos/Info.plist"
    )

    add_custom_command(TARGET NoWare POST_BUILD
        COMMAND codesign --force --deep --sign -
            --entitlements "${CMAKE_CURRENT_SOURCE_DIR}/macos/entitlements.plist"
            "$<TARGET_BUNDLE_DIR:NoWare>"
        COMMENT "Signing NoWare.app with com.apple.security.hypervisor entitlement"
    )
elseif(WIN32)
    # Full Windows x64/x86 + Ring-0 WDK + WinXP SP3 builds are driven by build.cmd and build_x86_xp.cmd.
    add_executable(noware-guest-agent src/guest/noware_guest_agent.cpp)
    target_include_directories(noware-guest-agent PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(noware-guest-agent PRIVATE user32 ws2_32 mpr shell32)
endif()
