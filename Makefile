CLK_HZ  ?= 12000000
BAUD    ?= 115200
CROSS   ?= riscv64-elf-
CC      := $(CROSS)gcc
OBJCOPY := $(CROSS)objcopy
SIZE    := $(CROSS)size

CFLAGS  := -march=rv32i -mabi=ilp32 -Os -ffreestanding -nostdlib -fno-builtin \
           -ffunction-sections -fdata-sections -Wall -Wextra -DCLK_HZ=$(CLK_HZ)u
LDFLAGS := -T fw/link.ld -Wl,--gc-sections -nostdlib -lgcc

RTL := rtl/soc.v rtl/uart.v rtl/jtag_io.v rtl/femtorv32_quark.v
VDEFS := -DNRV_COUNTER_WIDTH=24

all: build/dirtyjtag.bin

fw/firmware.elf: fw/start.S fw/main.c fw/hw.h fw/link.ld
	$(CC) $(CFLAGS) fw/start.S fw/main.c -o $@ $(LDFLAGS)
	$(SIZE) $@

fw/firmware.hex: fw/firmware.elf fw/bin2hex.py
	$(OBJCOPY) -O binary $< fw/firmware.bin
	python3 fw/bin2hex.py fw/firmware.bin $@ 4096

build/soc.json: $(RTL) fw/firmware.hex
	mkdir -p build
	yosys -q -l build/yosys.log -p "read_verilog $(VDEFS) $(RTL); \
	  chparam -set CLK_HZ $(CLK_HZ) -set BAUD $(BAUD) soc; \
	  synth_ice40 -top soc -json $@"

build/soc.asc: build/soc.json boards/icesugar_nano.pcf
	nextpnr-ice40 -q -l build/nextpnr.log --lp1k --package cm36 --freq $(shell echo $$(( $(CLK_HZ)/1000000 ))) \
	  --json $< --pcf boards/icesugar_nano.pcf --asc $@
	grep -A12 "Device utilisation" build/nextpnr.log | head -14
	grep "Max frequency" build/nextpnr.log | tail -1

build/dirtyjtag.bin: build/soc.asc
	icepack $< $@

prog: build/dirtyjtag.bin
	icesprog $<

# ---------------- simulation ----------------
sim: fw/firmware.hex
	mkdir -p build
	iverilog -g2012 $(VDEFS) -DSIM -DBENCH -o build/tb.vvp sim/tb.v $(RTL)
	cd . && vvp -n build/tb.vvp

clean:
	rm -rf build fw/firmware.elf fw/firmware.bin fw/firmware.hex

.PHONY: all prog sim clean

# ---------------- Verilator co-simulation (pty) ----------------
build/vsim/Vvtop: $(RTL) sim/vtop.v sim/jtag_tap.v sim/vharness.cpp fw/firmware.hex
	verilator --cc --exe --build -O2 -j 8 -Wno-fatal -Wno-lint -Wno-style -DBENCH $(VDEFS) \
	  --top-module vtop -Mdir build/vsim -o Vvtop sim/vtop.v sim/jtag_tap.v $(RTL) sim/vharness.cpp > build/verilator.log 2>&1 || (tail -30 build/verilator.log; false)

vsim: build/vsim/Vvtop
	build/vsim/Vvtop build/ttySIM

.PHONY: vsim
