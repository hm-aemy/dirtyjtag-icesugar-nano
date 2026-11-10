#!/bin/sh
# Fetch OpenOCD master, add the dirtyjtag_serial driver, build (macOS/Homebrew or Linux).
# usage: host/openocd/build.sh [workdir]   -> <workdir>/openocd-master/src/openocd
set -e
H=$(cd "$(dirname "$0")" && pwd)
W=${1:-$H/../../ext}
mkdir -p "$W" && cd "$W"
[ -d openocd-master ] || curl -sSfL https://codeload.github.com/openocd-org/openocd/tar.gz/refs/heads/master | tar xz
"$H/apply.sh" openocd-master
cd openocd-master
if command -v brew >/dev/null; then
  for p in jimtcl libusb libftdi capstone openssl@3 readline sqlite zlib; do
    d=$(brew --prefix $p 2>/dev/null)/lib/pkgconfig; [ -d "$d" ] && PKG_CONFIG_PATH=$d:$PKG_CONFIG_PATH
  done
  export PKG_CONFIG_PATH
fi
[ -f configure ] || ./bootstrap nosubmodule
MAKEINFO=true sh ./configure --enable-dirtyjtag-serial --disable-doxygen-html
make -j"$(getconf _NPROCESSORS_ONLN)"
echo "built: $(pwd)/src/openocd"
