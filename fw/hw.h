#pragma once
#include <stdint.h>

#ifndef CLK_HZ
#define CLK_HZ 12000000u
#endif

#define IO(off) (*(volatile uint32_t *)(0x400000u + (off)))
#define UART       IO(0x00)
#define JTAG_SIG   IO(0x10)
#define JTAG_SHIFT IO(0x14)
#define JTAG_DIV   IO(0x18)
#define LED        IO(0x1c)

#define UART_RX_VALID (1u << 8)
#define UART_TX_BUSY  (1u << 9)
#define UART_OVERRUN  (1u << 10)
#define JTAG_BUSY     (1u << 31)
