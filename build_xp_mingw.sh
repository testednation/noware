#!/usr/bin/env bash
# NoWare Windows XP SP3 (5.01) x86 edition cross-build (Linux -> XP).
#
# Builds the pure-Win32 XP sources (src/ui/main_xp.cpp GUI +
# src/blk/noware_img_xp.cpp CLI) with mingw-w64 targeting subsystem
# 5.01, _WIN32_WINNT=0x0501, no CRT (custom entry points, static).
# The MSVC route remains build_x86_xp.cmd. There is no XP Inno Setup
# installer (Inno 7 needs MinVersion 6.1; XP needs Inno 5.6.1) - the
# XP edition ships portable-only.
#
# Output: build-mingw/pkg-xp/ (NoWare-XP.exe, noware-img-xp.exe,
#         driver/ x86 noware_hv.sys + INF + scripts, README, docs)
set -euo pipefail
cd "$(dirname "$0")"
export TMPDIR="$PWD/build-mingw/tmp"
mkdir -p "$TMPDIR"
if ! command -v i686-w64-mingw32-g++ >/dev/null && [ -x "$HOME/workspace/toolchains/mingw/usr/bin/i686-w64-mingw32-g++" ]; then
  export PATH="$HOME/workspace/toolchains/mingw/usr/bin:$PATH"
fi
VERSION="$(sed -n 's/.*NOWARE_VERSION_STR[[:space:]]*"\([^"]*\)".*/\1/p' include/noware/version.h)"
echo "== NoWare v$VERSION XP SP3 cross-build =="
out="build-mingw/xp"; pkg="build-mingw/pkg-xp"
rm -rf "$pkg"; mkdir -p "$out" "$pkg/driver"
flags="-O2 -pipe -fno-builtin -fno-stack-protector -D_WIN32_WINNT=0x0501 -DWINVER=0x0501 -Iinclude"
ver="-Wl,--major-subsystem-version,5,--minor-subsystem-version,1,--major-os-version,5,--minor-os-version,1"
i686-w64-mingw32-windres -Iassets assets/noware.rc -o "$out/noware.res.o"
i686-w64-mingw32-g++ $flags -nostdlib -mwindows \
  -Wl,--entry,_XpWinMainEntry $ver \
  src/ui/main_xp.cpp "$out/noware.res.o" \
  -o "$out/NoWare-XP.exe" -lkernel32 -luser32 -lgdi32 -lshell32 \
  -lcomdlg32 -ladvapi32 -lole32 -lws2_32 -lgcc
i686-w64-mingw32-g++ $flags -nostdlib \
  -Wl,--entry,_XpCliEntry $ver \
  src/blk/noware_img_xp.cpp "$out/noware.res.o" \
  -o "$out/noware-img-xp.exe" -lkernel32 -luser32 -lshell32 -lgcc
i686-w64-mingw32-strip "$out/NoWare-XP.exe" "$out/noware-img-xp.exe"
cp "$out/NoWare-XP.exe" "$out/noware-img-xp.exe" "$pkg/"
# x86 driver (XP-targeted, runtime-gated) rides along if built.
if [ -f build-mingw/driver-x86/noware_hv.sys ]; then
  cp build-mingw/driver-x86/noware_hv.sys build-mingw/driver-x86/noware_hv.inf \
     build-mingw/driver-x86/install_driver.cmd \
     build-mingw/driver-x86/install_autostart.cmd \
     build-mingw/driver-x86/uninstall_driver.cmd \
     build-mingw/driver-x86/driver_ctl.cmd \
     build-mingw/driver-x86/test_sign_driver.cmd \
     build-mingw/driver-x86/generate_cat.cmd "$pkg/driver/"
  if [ -f build-mingw/driver-x86/noware_hv.cat.json ]; then
    cp build-mingw/driver-x86/noware_hv.cat.json "$pkg/driver/"
  fi
  if [ -f build-mingw/driver-x86/noware_test.cer ]; then
    cp build-mingw/driver-x86/noware_test.cer "$pkg/driver/"
  fi
fi
cp README.md latest.txt "$pkg/"
cp docs/live-hardware.md docs/roadmap.md docs/devices.md "$pkg/"
echo "   packaged -> $pkg"
echo "== XP done (portable only, no XP Setup installer) =="
