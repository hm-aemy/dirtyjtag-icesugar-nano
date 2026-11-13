CLK_HZ  ?= 12000000
BAUD    ?= 115200
CROSS   ?= riscv64-elf-
# firmware variant: dirtyjtag (patched OpenOCD, dirtyjtag_serial) or buspirate (upstream OpenOCD)
FW      ?= dirtyjtag
FW_SRC_dirtyjtag := fw/main.c
FW_SRC_buspirate := fw/buspirate.c
FW_SRC  := $(FW_SRC_$(FW))
ifeq ($(FW_SRC),)
$(error FW must be dirtyjtag or buspirate)
endif
# rebuild firmware when the variant changes
$(shell mkdir -p build; echo $(FW) | cmp -s - build/fw-variant || echo $(FW) > build/fw-variant)
CC      := $(CROSS)gcc
OBJCOPY := $(CROSS)objcopy
SIZE    := $(CROSS)size

CFLAGS  := -march=rv32i -mabi=ilp32 -Os -ffreestanding -nostdlib -fno-builtin \
           -ffunction-sections -fdata-sections -Wall -Wextra -DCLK_HZ=$(CLK_HZ)u
LDFLAGS := -T fw/link.ld -Wl,--gc-sections -nostdlib -lgcc

RTL := rtl/soc.v rtl/uart.v rtl/jtag_io.v rtl/femtorv32_quark.v
VDEFS := -DNRV_COUNTER_WIDTH=24

all: build/$(FW).bin

fw/firmware.elf: fw/start.S $(FW_SRC) fw/hw.h fw/link.ld build/fw-variant
	$(CC) $(CFLAGS) fw/start.S $(FW_SRC) -o $@ $(LDFLAGS)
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

build/$(FW).bin: build/soc.asc
	icepack $< $@

prog: build/$(FW).bin
	icesprog $<

# ---------------- simulation ----------------
sim: fw/firmware.hex
	@[ "$(FW)" = dirtyjtag ] || { echo "make sim tests the dirtyjtag firmware; use make vsim + OpenOCD for FW=$(FW)"; false; }
	mkdir -p build
	iverilog -g2012 $(VDEFS) -DSIM -DBENCH -o build/tb.vvp sim/tb.v $(RTL)
	cd . && vvp -n build/tb.vvp

clean:
	rm -rf build fw/firmware.elf fw/firmware.bin fw/firmware.hex

.PHONY: all prog sim clean

# ---------------- Verilator co-simulation (pty) ----------------
# UART rate of the co-simulation; 115200 = real iCELink rate (use for FW=buspirate)
VSIM_BAUD ?= 1000000
$(shell mkdir -p build; echo $(VSIM_BAUD) | cmp -s - build/vsim-baud || echo $(VSIM_BAUD) > build/vsim-baud)

build/vsim/Vvtop: $(RTL) sim/vtop.v sim/jtag_tap.v sim/vharness.cpp fw/firmware.hex build/vsim-baud
	verilator --cc --exe --build -O2 -j 8 -Wno-fatal -Wno-lint -Wno-style -DBENCH $(VDEFS) \
	  -DSIM_BAUD=$(VSIM_BAUD) -CFLAGS -DSIM_BAUD=$(VSIM_BAUD) \
	  --top-module vtop -Mdir build/vsim -o Vvtop sim/vtop.v sim/jtag_tap.v $(RTL) sim/vharness.cpp > build/verilator.log 2>&1 || (tail -30 build/verilator.log; false)

vsim: build/vsim/Vvtop
	build/vsim/Vvtop build/ttySIM

.PHONY: vsim
