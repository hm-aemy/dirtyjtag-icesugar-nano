# DirtyJTAG on a softcore — iCESugar-nano

A JTAG adapter that speaks the [DirtyJTAG](https://github.com/jeanthom/DirtyJTAG) protocol. It runs as firmware on a
FemtoRV32 Quark (RV32I) inside the iCE40LP1K of an iCESugar-nano. The host connects over the iCELink USB CDC serial
port. Two firmware variants share the same gateware:

- `FW=dirtyjtag` (default): DirtyJTAG commands in length-prefixed frames, for the patched-in OpenOCD driver
  `dirtyjtag_serial`.
- `FW=buspirate`: emulates the Bus Pirate "OpenOCD binary mode", so **unmodified upstream OpenOCD** (e.g. Homebrew
  0.12.0) drives it with `adapter driver buspirate`.

```
OpenOCD (dirtyjtag_serial) ──USB CDC──> iCELink ──UART──> FemtoRV32 + DirtyJTAG fw ──> JTAG shifter ──> PMOD
```

There is no USB on the FPGA: on this board the USB-C port is wired to the iCELink chip only, and the LP1K-CM36 has no
PLL. That is why the DirtyJTAG command stream travels over the CDC UART.

## Status

| Part | Verified |
|---|---|
| Gateware: synthesis, place and route | ✅ 1173/1280 LC (91 %), 13/16 EBR, Fmax 38 MHz (needs 12) |
| Firmware | ✅ dirtyjtag 1.3 KB, buspirate 1.3 KB + 0.5 KB bss, of 4 KB RAM |
| RTL sim (iverilog, `make sim`) | ✅ INFO, ping, IDCODE scan, NO_READ |
| Co-sim: real OpenOCD ↔ pty ↔ Verilator SoC ↔ TAP model (`make vsim`) | ✅ IDCODE detected, BYPASS, 600-bit scan, 1200-scan stress test with 0 errors |
| Co-sim buspirate fw ↔ **upstream Homebrew OpenOCD 0.12.0** at 115200 baud | ✅ IDCODE detected, BYPASS, 8000-bit scan, DR-PAUSE, 200-scan stress test with 0 errors, recovery after `kill -9` mid-scan; CPU keeps up up to 230400 baud |
| Real hardware | ⏳ not yet tested |

## Layout

- `rtl/soc.v`: SoC with Quark, 4 KB BRAM (firmware loaded via `$readmemh`), UART, JTAG block and LED
- `rtl/uart.v`: 8N1 UART with a 256-byte RX FIFO in one EBR; binary-safe
- `rtl/jtag_io.v`: pin register plus 1–8-bit hardware shifter (MSB first) with a TCK divider
- `rtl/femtorv32_quark.v`: copied unmodified from [learn-fpga](https://github.com/BrunoLevy/learn-fpga) (BSD-3)
- `fw/main.c`: DirtyJTAG command handler, ported from `src/cmd.c` (MIT) to bare-metal RV32I
- `fw/buspirate.c`: Bus Pirate BBIO/OCD1 protocol (JTAG) for OpenOCD's `buspirate` driver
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

The UART uses A3/B3 (iCELink CDC) and the LED is on B6. With the dirtyjtag firmware the LED toggles every 16 frames;
with the buspirate firmware it is on while a TAP shift runs.

## Build & flash

```sh
make                 # firmware + bitstream -> build/dirtyjtag.bin
make FW=buspirate    # upstream-OpenOCD variant  -> build/buspirate.bin (make FW=buspirate prog)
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

### Upstream OpenOCD (buspirate firmware)

```sh
make FW=buspirate prog
openocd -c 'set BP_PORT /dev/cu.usbmodemXXXX' -f host/openocd/icesugar-nano-buspirate.cfg -f target/....cfg

# without hardware
make FW=buspirate VSIM_BAUD=115200 vsim &
openocd -s . -f host/openocd/buspirate-sim.cfg
```

Protocol (as used by `src/jtag/drivers/buspirate.c`): `0x00` → `BBIO1`, `0x06` → `OCD1`, then `0x05 hi lo {tdi tms}*`
TAP shifts (LSB first, echo header + TDO bytes), `0x02` features (TRST/SRST/LED), `0x01`/`0x08` accepted and ignored,
`0x03` returns fake ADC values, `0x07` speed handshake is acknowledged. Notes:

- JTAG only. The driver forces "fast" (1 Mbaud) for SWD, which the fixed-rate gateware UART cannot follow.
- `buspirate speed fast` is not supported (fixed baud; on macOS OpenOCD's `B1000000` fallback isn't a real rate anyway).
- No adapter speed control in the driver: TCK is fixed at ~1 MHz (`JTAG_DIV` in `fw/buspirate.c`).
- Throughput is about half of `dirtyjtag_serial`: 2 bytes (TDI+TMS) per 8 bits over the UART, ~5.7 kbyte/s of
  scan data at 115200 baud.
- A single scan may be at most 8192 bits (OpenOCD driver buffer). A host that dies mid-shift is recovered by a 0.5 s
  timeout; restart OpenOCD if it fails to see `BBIO1` right after a crash.

## Limits / next steps

- **Throughput is limited by the UART.** At 115200 baud a 496-bit scan takes about 11 ms (roughly 45 kbit/s). Check
  which rates the iCELink CDC accepts (`BAUD=1000000` or more). The sim runs at 1 Mbaud and the CPU keeps up.
- TCK can go up to about 6 MHz at 12 MHz clk. The gateware closes timing at 38 MHz, so the 36 MHz iCELink clock
  (`icesprog -c 3`, then `make CLK_HZ=36000000`) is an option. Note that the clock setting resets on power cycle.
- Only `-Os` RV32I is used and there are no interrupts. Pins are 3.3 V LVCMOS with no level shifting.
