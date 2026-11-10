# DirtyJTAG on a softcore — iCESugar-nano

A JTAG adapter that speaks the [DirtyJTAG](https://github.com/jeanthom/DirtyJTAG) protocol. It runs as firmware on a
FemtoRV32 Quark (RV32I) inside the iCE40LP1K of an iCESugar-nano. The host connects over the iCELink USB CDC serial
port; OpenOCD uses the new `dirtyjtag_serial` adapter driver.

```
OpenOCD (dirtyjtag_serial) ──USB CDC──> iCELink ──UART──> FemtoRV32 + DirtyJTAG fw ──> JTAG shifter ──> PMOD
```

There is no USB on the FPGA: on this board the USB-C port is wired to the iCELink chip only, and the LP1K-CM36 has no
PLL. That is why the DirtyJTAG command stream travels over the CDC UART.

## Status

| Part | Verified |
|---|---|
| Gateware: synthesis, place and route | ✅ 1173/1280 LC (91 %), 13/16 EBR, Fmax 38 MHz (needs 12) |
| Firmware | ✅ 1.3 KB of 4 KB RAM |
| RTL sim (iverilog, `make sim`) | ✅ INFO, ping, IDCODE scan, NO_READ |
| Co-sim: real OpenOCD ↔ pty ↔ Verilator SoC ↔ TAP model (`make vsim`) | ✅ IDCODE detected, BYPASS, 600-bit scan, 1200-scan stress test with 0 errors |
| Real hardware | ⏳ not yet tested |

## Layout

- `rtl/soc.v`: SoC with Quark, 4 KB BRAM (firmware loaded via `$readmemh`), UART, JTAG block and LED
- `rtl/uart.v`: 8N1 UART with a 256-byte RX FIFO in one EBR; binary-safe
- `rtl/jtag_io.v`: pin register plus 1–8-bit hardware shifter (MSB first) with a TCK divider
- `rtl/femtorv32_quark.v`: copied unmodified from [learn-fpga](https://github.com/BrunoLevy/learn-fpga) (BSD-3)
- `fw/`: DirtyJTAG command handler, ported from `src/cmd.c` (MIT) to bare-metal RV32I
- `host/openocd/`: `dirtyjtag_serial.c` driver, the `apply.sh` and `build.sh` scripts, and configs
- `sim/`: iverilog testbench, TAP model, and the Verilator pty harness

## Transport

Every frame has the same shape in both directions: `LEN` (0..64) followed by `LEN` bytes. The payload is exactly the
content of a DirtyJTAG USB bulk packet (protocol version `DJTAG2`: XFER with NO_READ and EXTEND_LENGTH, CLK with
READOUT).

The device answers every frame, with `LEN` = 0 when it has nothing to return. A frame with `LEN` = 0 is a ping. When the
driver starts, it sends 80 zero bytes to resynchronise the framing.

## Pinout (PMOD3, the 2×6 connector, top row)

| PMOD pin | FPGA | Signal |
|---|---|---|
| 1 | B4 | TCK |
| 2 | C6 | TDI (to target) |
| 3 | B5 | TDO (from target) |
| 4 | E3 | TMS |
| 5 | E1 | TRST (push-pull) |
| 6 | C2 | SRST (open drain; needs a pull-up on the target) |
| GND/3V3 | | 3.3 V only |

The UART uses A3/B3 (iCELink CDC) and the LED is on B6. The LED toggles every 16 frames.

## Build & flash

```sh
make                 # firmware + bitstream -> build/dirtyjtag.bin
make prog            # icesprog, or drag build/dirtyjtag.bin onto the iCELink drive
make sim             # iverilog testbench
make BAUD=1000000    # other UART rate (driver: dirtyjtag_serial baud 1000000)
```

You need the RISC-V toolchain (`riscv64-elf-gcc`, set via `CROSS=`), yosys, nextpnr-ice40, icestorm and iverilog.
The firmware is baked into the bitstream as BRAM init.

## OpenOCD

Upstream OpenOCD has no DirtyJTAG driver (USB support exists only in the `phdussud/openocd-devkits` fork). This repo
adds `dirtyjtag_serial`:

```sh
host/openocd/build.sh                 # fetches OpenOCD master, applies the driver, builds
openocd -c 'set DJ_PORT /dev/cu.usbmodemXXXX' -f host/openocd/icesugar-nano-dirtyjtag.cfg -f target/....cfg
```

To test without hardware:

```sh
make vsim &      # Verilator model of the SoC, exposed as the pty build/ttySIM
openocd -s ext/openocd-master/tcl -s . -f host/openocd/test-sim.cfg
```

## Limits / next steps

- **Throughput is limited by the UART.** At 115200 baud a 496-bit scan takes about 11 ms (roughly 45 kbit/s). Check
  which rates the iCELink CDC accepts (`BAUD=1000000` or more). The sim runs at 1 Mbaud and the CPU keeps up.
- TCK can go up to about 6 MHz at 12 MHz clk. The gateware closes timing at 38 MHz, so the 36 MHz iCELink clock
  (`icesprog -c 3`, then `make CLK_HZ=36000000`) is an option. Note that the clock setting resets on power cycle.
- Only `-Os` RV32I is used and there are no interrupts. Pins are 3.3 V LVCMOS with no level shifting.
