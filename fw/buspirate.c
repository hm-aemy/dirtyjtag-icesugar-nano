/* Bus Pirate "OpenOCD binary mode" (OCD1) emulation for FemtoRV32 on iCESugar-nano.
 *
 * Lets unmodified upstream OpenOCD drive the probe with
 *   adapter driver buspirate; buspirate port /dev/cu.usbmodemXXXX
 * Protocol as implemented by OpenOCD src/jtag/drivers/buspirate.c (JTAG only):
 *
 *   BBIO mode : 0x00 -> "BBIO1"   0x06 -> "OCD1" (enter OCD mode)   0x0f -> 0x01
 *   OCD mode  : 0x00            -> "BBIO1", back to BBIO mode
 *               0x01 m          port mode (HiZ/push-pull/open-drain)   no reply (ignored)
 *               0x02 f a        feature LED/VREG/TRST/SRST/PULLUP      no reply
 *               0x03            read ADCs -> 0x03 0x08 + 4x u16 (fake 3.3 V)
 *               0x05 hi lo {tdi tms}*  TAP shift, LSB first; reply 0x05 hi lo + TDO bytes
 *               0x07 s, AA 55   UART speed handshake -> 0x07 s (baud is NOT changed)
 *               0x08 x          JTAG speed, no reply (ignored)
 *
 * A stalled TAP shift (host died mid-command) times out and drops back to BBIO mode, so
 * the next OpenOCD start resynchronises with its usual 20 zero bytes.
 */
#include <stdint.h>
#include <stdbool.h>
#include "hw.h"

#define SIG_TRST (1 << 5)
#define SIG_SRST (1 << 6)

enum { FEAT_LED = 0x01, FEAT_VREG = 0x02, FEAT_TRST = 0x04, FEAT_SRST = 0x08, FEAT_PULLUP = 0x10 };

/* ~0.5 s of polling at 12 MHz */
#define RX_TIMEOUT 300000u

static uint8_t rev[256];

/* Every read of the UART register pops a received byte. TX polling happens while RX data
 * is still arriving (TAP shifts stream in and out), so all reads go through uart_rd(),
 * which parks popped bytes in a software queue. */
static uint8_t rxq[256];
static uint8_t rxq_head, rxq_tail;   /* uint8_t wraps at 256 */

static inline uint32_t uart_rd(void) {
  uint32_t v = UART;
  if (v & UART_RX_VALID) rxq[rxq_tail++] = (uint8_t)v;
  return v;
}
static uint8_t uart_getc(void) {
  while (rxq_head == rxq_tail) uart_rd();
  return rxq[rxq_head++];
}
/* returns -1 on timeout */
static int uart_getc_to(void) {
  for (uint32_t n = RX_TIMEOUT; rxq_head == rxq_tail; n--) {
    if (!n) return -1;
    uart_rd();
  }
  return rxq[rxq_head++];
}
static void uart_putc(uint8_t c) {
  while (uart_rd() & UART_TX_BUSY) ;
  UART = c;
}
static void uart_puts(const char *s) { while (*s) uart_putc((uint8_t)*s++); }

static inline void jtag_wait(void) { while (JTAG_SHIFT & JTAG_BUSY) ; }

/* One hardware shift of r (1..8) bits with constant TMS. The shifter is MSB first, so the
 * LSB-first Bus Pirate bits go through the reverse table on the way in and out. */
static inline uint32_t hw_shift(uint32_t tdi_lsb, uint32_t tms, uint32_t r) {
  jtag_wait();
  JTAG_SHIFT = (tms << 11) | ((r - 1) << 8) | rev[tdi_lsb & 0xff];
  jtag_wait();
  return rev[JTAG_SHIFT & 0xff] >> (8 - r);
}

/* k (1..8) bits, bit 0 first; returns TDO bits in the same order */
static uint32_t shift_byte(uint32_t tdi, uint32_t tms, uint32_t k) {
  uint32_t mask = (1u << k) - 1;
  tms &= mask;
  if (tms == 0) return hw_shift(tdi, 0, k);
  if (tms == mask) return hw_shift(tdi, 1, k);
  uint32_t out = 0, j = 0;
  while (j < k) {           /* split into runs of constant TMS */
    uint32_t t = (tms >> j) & 1, r = 1;
    while (j + r < k && ((tms >> (j + r)) & 1) == t) r++;
    out |= hw_shift(tdi >> j, t, r) << j;
    j += r;
  }
  return out;
}

/* returns false if the host stalled */
static bool tap_shift(void) {
  int hi = uart_getc_to(), lo;
  if (hi < 0 || (lo = uart_getc_to()) < 0) return false;
  uint32_t n = ((uint32_t)hi << 8) | (uint32_t)lo;
  uart_putc(0x05); uart_putc(hi); uart_putc(lo);
  LED = 1;
  while (n) {
    int tdi = uart_getc_to(), tms;
    if (tdi < 0 || (tms = uart_getc_to()) < 0) { LED = 0; return false; }
    uint32_t k = n > 8 ? 8 : n;
    n -= k;
    uart_putc((uint8_t)shift_byte((uint32_t)tdi, (uint32_t)tms, k));
  }
  LED = 0;
  return true;
}

static void set_pin(uint32_t sig, bool high) {
  jtag_wait();
  JTAG_SIG = (sig << 8) | (high ? sig : 0);
}

int main(void) {
  for (uint32_t i = 0; i < 256; i++) {
    uint32_t r = 0;
    for (uint32_t b = 0; b < 8; b++) if (i & (1u << b)) r |= 0x80u >> b;
    rev[i] = (uint8_t)r;
  }
  JTAG_DIV = 6; /* ~1 MHz TCK @ 12 MHz */
  set_pin(SIG_TRST | SIG_SRST, true);
  LED = 0;

  bool ocd = false;
  for (;;) {
    uint8_t c = uart_getc();
    if (!ocd) {
      if (c == 0x00) uart_puts("BBIO1");
      else if (c == 0x06) { uart_puts("OCD1"); ocd = true; }
      else if (c == 0x0f) uart_putc(0x01);   /* "reset": stay in BBIO */
      continue;
    }
    switch (c) {
    case 0x00:
      uart_puts("BBIO1");
      ocd = false;
      break;
    case 0x01:                                /* port mode: pins are fixed push-pull */
    case 0x08:                                /* JTAG speed: fixed divider */
      if (uart_getc_to() < 0) ocd = false;
      break;
    case 0x02: {
      int f = uart_getc_to(), a;
      if (f < 0 || (a = uart_getc_to()) < 0) { ocd = false; break; }
      if (f == FEAT_TRST) set_pin(SIG_TRST, a);
      else if (f == FEAT_SRST) set_pin(SIG_SRST, a);
      else if (f == FEAT_LED) LED = a & 1;
      break;
    }
    case 0x03: {
      static const uint8_t adc[10] = { 0x03, 0x08, 0, 0, 0, 0, 0x02, 0x00, 0, 0 }; /* V33 = 512/155 */
      for (int i = 0; i < 10; i++) uart_putc(adc[i]);
      break;
    }
    case 0x05:
      if (!tap_shift()) ocd = false;
      break;
    case 0x07: {
      int s = uart_getc_to();
      if (s < 0 || uart_getc_to() != 0xaa || uart_getc_to() != 0x55) { ocd = false; break; }
      uart_putc(0x07); uart_putc((uint8_t)s);
      break;
    }
    default:
      break;
    }
  }
}
