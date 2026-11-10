#!/bin/sh
# Add the dirtyjtag_serial adapter to an OpenOCD source tree.
# usage: host/openocd/apply.sh /path/to/openocd
set -e
O=${1:?openocd source dir}
H=$(cd "$(dirname "$0")" && pwd)
cp "$H/dirtyjtag_serial.c" "$O/src/jtag/drivers/"
grep -q DIRTYJTAG_SERIAL "$O/configure.ac" || \
  perl -0pi -e 's/(m4_define\(\[SERIAL_PORT_ADAPTERS\],\n\t\[\[\[buspirate\], \[Bus Pirate\], \[BUS_PIRATE\]\])/$1,\n\t[[dirtyjtag_serial], [DirtyJTAG over serial port], [DIRTYJTAG_SERIAL]]/' "$O/configure.ac"
grep -q DIRTYJTAG_SERIAL "$O/configure.ac" || { echo "configure.ac patch failed"; exit 1; }
grep -q dirtyjtag_serial.c "$O/src/jtag/drivers/Makefile.am" || \
  printf 'if DIRTYJTAG_SERIAL\nDRIVERFILES += %%D%%/dirtyjtag_serial.c\nendif\n' >> "$O/src/jtag/drivers/Makefile.am"
grep -q dirtyjtag_serial "$O/src/jtag/interface.h" || \
  perl -pi -e 's/^(extern struct adapter_driver buspirate_adapter_driver;)/$1\nextern struct adapter_driver dirtyjtag_serial_adapter_driver;/' "$O/src/jtag/interface.h"
grep -q dirtyjtag_serial "$O/src/jtag/interfaces.c" || \
  perl -0pi -e 's/(#if BUILD_BUS_PIRATE == 1\n\t\t&buspirate_adapter_driver,\n#endif)/$1\n#if BUILD_DIRTYJTAG_SERIAL == 1\n\t\t&dirtyjtag_serial_adapter_driver,\n#endif/' "$O/src/jtag/interfaces.c"
grep -c dirtyjtag_serial "$O/src/jtag/interfaces.c" "$O/src/jtag/interface.h" "$O/src/jtag/drivers/Makefile.am"
echo "patched $O"
