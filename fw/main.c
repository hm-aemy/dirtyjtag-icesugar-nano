/* DirtyJTAG for FemtoRV32 on iCESugar-nano.
 *
 * Command handling ported from DirtyJTAG (src/cmd.c, MIT license,
 * Copyright (c) 2017-2022 The DirtyJTAG authors). USB is replaced by a
 * length-framed UART transport (iCELink CDC):
 *
 *   host -> dev : LEN (0..64), LEN bytes of DirtyJTAG commands
 *   dev  -> host: LEN (0..64), LEN bytes of response   (always sent)
 *
 * A LEN of 0 is a ping (answered with a 0 byte); sending >=65 zero bytes
 * resynchronises the framing.
 */
#include <stdint.h>
#include <stdbool.h>
#include "hw.h"

enum CommandIdentifier {
  CMD_STOP = 0x00, CMD_INFO = 0x01, CMD_FREQ = 0x02, CMD_XFER = 0x03,
  CMD_SETSIG = 0x04, CMD_GETSIG = 0x05, CMD_CLK = 0x06
};
enum CommandModifier { NO_READ = 0x80, EXTEND_LENGTH = 0x40, READOUT = 0x80 };
enum SignalIdentifier {
  SIG_TCK = 1 << 1, SIG_TDI = 1 << 2, SIG_TDO = 1 << 3,
  SIG_TMS = 1 << 4, SIG_TRST = 1 << 5, SIG_SRST = 1 << 6
};

#define FRAME_MAX 64

/* ---------------- UART ---------------- */
static uint8_t uart_getc(void) {
  uint32_t v;
  do { v = UART; } while (!(v & UART_RX_VALID));
  return (uint8_t)v;
}
static void uart_putc(uint8_t c) {
  while (UART & UART_TX_BUSY) ;
  UART = c;
}

/* ---------------- JTAG ---------------- */
static inline void jtag_wait(void) { while (JTAG_SHIFT & JTAG_BUSY) ; }

static void jtag_set_frequency(uint32_t khz) {
  if (khz == 0) khz = 1;
  uint32_t div = CLK_HZ / (2 * khz * 1000);
  if (div == 0) div = 1;
  if (div > 0xff) div = 0xff;
  jtag_wait();
  JTAG_DIV = div;
}

/* MSB-first, TMS low. out may be NULL (no read). */
static void jtag_transfer(uint32_t nbits, const uint8_t *in, uint8_t *out) {
  uint32_t i = 0;
  for (; nbits >= 8; nbits -= 8, i++) {
    jtag_wait();
    JTAG_SHIFT = (7u << 8) | in[i];
    if (out) { jtag_wait(); out[i] = (uint8_t)JTAG_SHIFT; }
  }
  if (nbits) {
    jtag_wait();
    JTAG_SHIFT = ((nbits - 1) << 8) | in[i];
    jtag_wait();
    if (out) out[i] = (uint8_t)(JTAG_SHIFT << (8 - nbits));
  }
  jtag_wait();
}

/* pulses with constant TMS/TDI, returns TDO sampled on the last pulse */
static bool jtag_strobe(uint32_t pulses, bool tms, bool tdi) {
  uint32_t base = (tms ? (1u << 11) : 0) | (tdi ? 0xffu : 0);
  jtag_wait();
  if (!pulses) {
    JTAG_SIG = ((SIG_TMS | SIG_TDI) << 8) | (tms ? SIG_TMS : 0) | (tdi ? SIG_TDI : 0);
    return (JTAG_SIG & SIG_TDO) != 0;
  }
  while (pulses) {
    uint32_t n = pulses > 8 ? 8 : pulses;
    JTAG_SHIFT = base | ((n - 1) << 8);
    pulses -= n;
    jtag_wait();
  }
  return JTAG_SHIFT & 1;
}

/* ---------------- DirtyJTAG commands ---------------- */
static uint8_t rx_buf[FRAME_MAX];
static uint8_t tx_buf[FRAME_MAX + 64];

static uint32_t handle_frame(uint32_t count) {
  const uint8_t *c = rx_buf, *end = rx_buf + count;
  uint8_t *o = tx_buf;

  while (c < end && *c != CMD_STOP && o <= tx_buf + FRAME_MAX) {
    switch (*c & 0x0f) {
    case CMD_INFO: {
      static const char info[10] = "DJTAG2\n";
      for (int i = 0; i < 10; i++) *o++ = info[i];
      break;
    }
    case CMD_FREQ:
      jtag_set_frequency((c[1] << 8) | c[2]);
      c += 2;
      break;
    case CMD_XFER: {
      bool no_read = *c & NO_READ;
      uint32_t bits = c[1] + ((*c & EXTEND_LENGTH) ? 256 : 0);
      if (bits > 62 * 8) bits = 62 * 8;
      uint32_t bytes = (bits + 7) / 8;
      jtag_transfer(bits, c + 2, no_read ? 0 : o);
      if (!no_read) o += bytes;
      c += 1 + bytes;
      break;
    }
    case CMD_SETSIG:
      jtag_wait();
      /* mask in [15:8], values in [7:0]; mask 0 means "all" in HW, so guard */
      if (c[1]) JTAG_SIG = ((uint32_t)c[1] << 8) | c[2];
      c += 2;
      break;
    case CMD_GETSIG:
      jtag_wait();
      *o++ = (JTAG_SIG & SIG_TDO) ? SIG_TDO : 0;
      break;
    case CMD_CLK: {
      bool v = jtag_strobe(c[2], c[1] & SIG_TMS, c[1] & SIG_TDI);
      if (*c & READOUT) *o++ = v ? 0xff : 0x00;
      c += 2;
      break;
    }
    default:
      goto done; /* unsupported: stop processing this frame */
    }
    c++;
  }
done:
  {
    uint32_t n = o - tx_buf;
    return n > FRAME_MAX ? FRAME_MAX : n;
  }
}

int main(void) {
  uint32_t frames = 0;
  JTAG_DIV = 6; /* ~1 MHz TCK @ 12 MHz */
  JTAG_SIG = (0xff << 8) | SIG_TRST | SIG_SRST;
  for (;;) {
    uint32_t len = uart_getc();
    if (len > FRAME_MAX) { uart_putc(0); continue; }  /* garbage: resync */
    for (uint32_t i = 0; i < len; i++) rx_buf[i] = uart_getc();
    uint32_t n = len ? handle_frame(len) : 0;
    uart_putc(n);
    for (uint32_t i = 0; i < n; i++) uart_putc(tx_buf[i]);
    LED = (++frames >> 4) & 1;
  }
}
