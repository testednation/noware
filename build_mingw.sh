#!/usr/bin/env bash
# NoWare mingw-w64 cross-build (Linux -> Windows x64 + x86 portable suites).
#
# This is how the shipped v2.4.x packages are built. Honest limits vs the
# MSVC build (build.cmd / build_x86_xp.cmd on Windows):
#   - WHPX is DISABLED: mingw has no WinHvPlatform.h, so src/accel/whpx_stub.cpp
#     is linked instead of whpx_accel.cpp and reports WHPX unavailable.
#   - The ring-0 driver (noware_hv.sys) is cross-compiled separately by
#     driver/build_driver_mingw.sh (llvm-mingw) and copied into each
#     portable package under driver/ if present; unsigned, not
#     load-tested. The XP SP3 edition is build_xp_mingw.sh.
#
# Usage: ./build_mingw.sh [x64|x86|all]   (default: all)
# Output: build-mingw/pkg-x64/ and build-mingw/pkg-x86/ portable suites.
set -euo pipefail
cd "$(dirname "$0")"
# /tmp is a small tmpfs here; keep compiler temp files in the workspace.
export TMPDIR="$PWD/build-mingw/tmp"
mkdir -p "$TMPDIR"
# Fall back to the workspace mingw toolchain if not installed system-wide.
if ! command -v x86_64-w64-mingw32-g++ >/dev/null && [ -x "$HOME/workspace/toolchains/mingw/usr/bin/x86_64-w64-mingw32-g++" ]; then
  export PATH="$HOME/workspace/toolchains/mingw/usr/bin:$PATH"
fi

VERSION="$(sed -n 's/.*NOWARE_VERSION_STR[[:space:]]*"\([^"]*\)".*/\1/p' include/noware/version.h)"
echo "== NoWare v$VERSION mingw cross-build =="

BLK="src/blk/blk_raw.cpp src/blk/blk_vhd.cpp src/blk/blk_vhdx.cpp src/blk/blk_vmdk.cpp
src/blk/blk_qcow2.cpp src/blk/blk_vdi.cpp src/blk/blk_dmg.cpp src/blk/blk_cow.cpp
src/blk/blk_factory.cpp src/blk/blk_inspect.cpp src/blk/blk_fs_explorer.cpp src/blk/iso_builder.cpp"
ACCEL="src/accel/noware_hv_accel.cpp src/accel/accel_factory.cpp src/accel/soft_x86_accel.cpp src/accel/whpx_stub.cpp src/accel/arm64_accel.cpp"
VMM="src/vmm/memory_bus.cpp src/vmm/x86_decode.cpp src/vmm/legacy_pc.cpp src/vmm/uefi_platform.cpp
src/vmm/storage_ide.cpp src/vmm/devices_ahci.cpp src/vmm/devices_nvme.cpp
src/vmm/devices_e1000.cpp src/vmm/msix.cpp src/vmm/boot_proof.cpp src/vmm/tpm2.cpp src/vmm/vtpm_nvram.cpp src/vmm/wslg_bridge.cpp src/vmm/live_migration.cpp src/vmm/hyperv_enlightenments.cpp src/vmm/passthrough_mgr.cpp src/vmm/asset_downloader.cpp src/vmm/mcp_diagnostics.cpp src/vmm/virtio_core.cpp src/vmm/virtio_devices.cpp
src/vmm/virtio_fs_balloon.cpp src/vmm/audio_usb.cpp src/vmm/snapshot.cpp src/vmm/vm_importer.cpp
src/vmm/file_transfer.cpp src/vmm/docker_compose.cpp src/vmm/vm_profiles.cpp src/vmm/ova_clone.cpp
src/vmm/vmware_parity.cpp src/vmm/virtualbox_parity.cpp src/vmm/hypercore_vmpal.cpp
src/vmm/shared_bridge.cpp src/vmm/drag_drop.cpp src/vmm/firmware.cpp src/vmm/live_hardware.cpp src/vmm/live_p1.cpp src/vmm/firmware_boot.cpp src/vmm/secure_boot_x509.cpp src/vmm/beginner.cpp src/vmm/vm_machine.cpp"
GPU="src/gpu/framebuffer_hub.cpp src/gpu/svga3d.cpp src/gpu/virtio_gpu.cpp src/gpu/media_capture.cpp"
NET="src/net/slirp_nat.cpp src/net/vnc_web_server.cpp src/net/serial_tcp_update.cpp"
CORE="$BLK $ACCEL $VMM $GPU $NET"
LIBS="-lws2_32 -ld3d11 -ldxgi -lwinmm -lwininet -lsetupapi -lbcrypt -lshell32 -luser32 -lgdi32 -lcomdlg32 -ldwmapi -ld2d1 -ldwrite -lole32 -luuid -lmpr -lwintrust -ladvapi32"

build_arch() {
  local arch="$1" triple="$2"
  local cxx="${triple}-g++" windres="${triple}-windres" strip="${triple}-strip"
  local out="build-mingw/$arch" pkg="build-mingw/pkg-$arch"
  echo "-- $arch ($triple) --"
  rm -rf "$pkg"
  mkdir -p "$out/obj" "$pkg"
  local flags="-O2 -pipe -std=c++20 -Iinclude -pthread -static -static-libgcc -static-libstdc++"
  # Compile core objects once per arch (parallel; JOBS overrides).
  local objs="" stale=""
  for src in $CORE; do
    local obj="$out/obj/$(echo "$src" | tr '/' '_').o"
    objs="$objs $obj"
    if [ ! -s "$obj" ] || [ "$src" -nt "$obj" ] || [ include/noware/version.h -nt "$obj" ]; then
      stale="$stale $src"
    fi
  done
  if [ -n "$stale" ]; then
    echo "$stale" | tr ' ' '\n' | grep -v '^$' | \
      xargs -P "${JOBS:-4}" -I{} sh -c \
        '"$0" '"$flags"' -c "{}" -o "'"$out"'/obj/$(echo {} | tr / _).o"' "$cxx"
  fi
  (cd assets && "../$windres" -I. noware.rc -o "../$out/obj/noware.res.o") 2>/dev/null \
    || $windres -Iassets assets/noware.rc -o "$out/obj/noware.res.o"
  local res="$out/obj/noware.res.o"
  # Link all executables in parallel (JOBS processes share the core objs).
  local pids=""
  $cxx $flags -DUNICODE -D_UNICODE -mwindows -municode src/ui/main.cpp $objs $res -o "$out/NoWare.exe" $LIBS &
  pids="$pids $!"
  $cxx $flags src/daemon/nowared.cpp         $objs $res -o "$out/nowared.exe"         $LIBS &
  pids="$pids $!"
  $cxx $flags -municode src/daemon/noware_cli.cpp      $objs $res -o "$out/noware-cli.exe"      $LIBS &
  pids="$pids $!"
  $cxx $flags -municode src/daemon/noware_vmrun.cpp    $objs $res -o "$out/noware-vmrun.exe"    $LIBS &
  pids="$pids $!"
  $cxx $flags -municode src/daemon/noware_vboxmanage.cpp $objs $res -o "$out/noware-vboxmanage.exe" $LIBS &
  pids="$pids $!"
  $cxx $flags -municode src/daemon/noware_hyperv.cpp $objs $res -o "$out/noware-hyperv.exe" $LIBS &
  pids="$pids $!"
  $cxx $flags -municode src/daemon/noware_wsl.cpp    $objs $res -o "$out/noware-wsl.exe"    $LIBS &
  pids="$pids $!"
  $cxx $flags src/daemon/noware_mcp.cpp      $objs $res -o "$out/noware-mcp.exe"      $LIBS &
  pids="$pids $!"
  $cxx $flags src/guest/noware_guest_agent.cpp $res -o "$out/noware-guest-agent.exe" -lws2_32 -luser32 -lmpr -lshell32 &
  pids="$pids $!"
  $cxx $flags -municode src/blk/noware_img.cpp $objs $res -o "$out/noware-img.exe" $LIBS &
  pids="$pids $!"
  $cxx $flags tests/test_live_hardware.cpp $objs -o "$out/test_live_hardware.exe" $LIBS &
  pids="$pids $!"
  $cxx $flags tests/test_devices.cpp $objs -o "$out/test_devices.exe" $LIBS &
  pids="$pids $!"
  $cxx $flags tests/test_functional.cpp $objs -o "$out/test_functional.exe" $LIBS &
  pids="$pids $!"
  $cxx $flags tests/test_blk.cpp $objs -o "$out/test_blk.exe" $LIBS &
  pids="$pids $!"
  local rc=0 pid; for pid in $pids; do wait "$pid" || rc=1; done; [ "$rc" = 0 ]
  $strip "$out"/*.exe
  # Portable package
  cp "$out/NoWare.exe" "$pkg/NoWare-v$VERSION-$arch.exe"
  cp "$out/nowared.exe" "$out/noware-cli.exe" "$out/noware-vmrun.exe" \
     "$out/noware-vboxmanage.exe" "$out/noware-hyperv.exe" "$out/noware-wsl.exe" \
     "$out/noware-mcp.exe" "$out/noware-guest-agent.exe" "$out/noware-img.exe" \
     "$out/test_live_hardware.exe" "$out/test_devices.exe" "$out/test_functional.exe" "$pkg/"
  cp README.md latest.txt register_context_menu.cmd register_docker_replacement.cmd \
     register_hyperv_replacement.cmd register_wsl_replacement.cmd installer/configure_accel.cmd "$pkg/"
  cp docs/live-hardware.md docs/roadmap.md docs/devices.md "$pkg/"
  if [ -f "build-mingw/driver-$arch/noware_hv.sys" ]; then
    mkdir -p "$pkg/driver"
    cp "build-mingw/driver-$arch/noware_hv.sys" \
       "build-mingw/driver-$arch/noware_hv.inf" \
       "build-mingw/driver-$arch/install_driver.cmd" \
       "build-mingw/driver-$arch/install_autostart.cmd" \
       "build-mingw/driver-$arch/uninstall_driver.cmd" \
       "build-mingw/driver-$arch/driver_ctl.cmd" \
       "build-mingw/driver-$arch/test_sign_driver.cmd" \
       "build-mingw/driver-$arch/generate_cat.cmd" "$pkg/driver/"
    if [ -f "build-mingw/driver-$arch/noware_hv.cat.json" ]; then
      cp "build-mingw/driver-$arch/noware_hv.cat.json" "$pkg/driver/"
    fi
    if [ -f "build-mingw/driver-$arch/noware_whql_${arch}.ddf" ]; then
      cp "build-mingw/driver-$arch/noware_whql_${arch}.ddf" "$pkg/driver/"
    fi
    if [ -f "build-mingw/driver-$arch/noware_test.cer" ]; then
      cp "build-mingw/driver-$arch/noware_test.cer" "$pkg/driver/"
      echo "   driver -> $pkg/driver/noware_hv.sys (test-signed SHA-256 Authenticode + noware_test.cer)"
    else
      echo "   driver -> $pkg/driver/noware_hv.sys (unsigned)"
    fi
  else
    echo "   WARNING: no driver-$arch build; run driver/build_driver_mingw.sh first"
  fi
  echo "   packaged -> $pkg"
}

case "${1:-all}" in
  x64) build_arch x64 x86_64-w64-mingw32 ;;
  x86) build_arch x86 i686-w64-mingw32 ;;
  all) build_arch x64 x86_64-w64-mingw32; build_arch x86 i686-w64-mingw32 ;;
  *) echo "usage: $0 [x64|x86|all]" >&2; exit 2 ;;
esac
echo "== done: NoWare v$VERSION (WHPX disabled; driver test-signed if osslsigncode was available) =="
