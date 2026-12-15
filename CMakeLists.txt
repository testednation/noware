cmake_minimum_required(VERSION 3.20)
project(NoWareWorkstation VERSION 2.3.0 LANGUAGES CXX)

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
