# iCELink-Firmware ersetzen? – Rechercheergebnisse

Quellen: Schaltplan `wuxx/icesugar-nano/schematic/ICESugar-nano-v1.2.pdf`, `firmware/flash_image.bin`, Issues #5, #12, #13, #17,
[TiNredmc/OpeniCELink](https://github.com/TiNredmc/OpeniCELink).

## Hardware (APM32F103TBU6, QFN36, 128 KB Flash, 12-MHz-Quarz, STM32F103-kompatibel)

| APM32-Pin | Netz | Ziel |
|---|---|---|
| PA9 (USART1_TX) | UART1_TX | FPGA A3 (unser RX) |
| PA10 (USART1_RX) | UART1_RX | FPGA B3 (unser TX) |
| PA8 (MCO) | MCO | über 100 Ω an FPGA D1 (ICE_CLK) |
| PA4/5/6/7 (SPI1) | SPI0_CS/SCK/MISO/MOSI | SPI-Flash und FPGA-Konfigurationspins D5/E5/E4/F5 |
| PB1 | CRESET_B | FPGA F4 |
| PA13/PA14 | D_SWDIO/D_SWCLK | nur Pads auf der Unterseite, kein Header |
| PA15 | USB_ENUM | USB-Pull-up (1K5) |
| PA2 | D_UART2_TX | nicht weiter verbunden |
| BOOT0 | 10 kΩ nach GND | kein Taster, kein Pad |

- USART1 sitzt am APB2 (72 MHz) und kann bis etwa 4,5 Mbaud.
- SPI1 ist nach der Konfiguration ein möglicher zweiter, schnellerer Link zum FPGA (bis 18 MHz). Das Flash hängt aber mit
  am Bus, deshalb muss ICE_SS high bleiben.

## Firmware

- Original: closed-source DAPLink-Derivat von MuseLab. Bootloader bei 0x08000000, Interface bei 0x0800C000, belegt den
  vollen 128-KB-Flash.
- Herstelleraussage in #17: „apm32 does not support repeated flashing, and if the internal firmware is lost, it cannot
  be recovered“. Quellcode wird nicht veröffentlicht.
- In #13 haben mehrere Leute `flash_image.bin` per ST-Link zurückgeschrieben. Danach meldete sich das Board nicht mehr
  am USB (Ursache wahrscheinlich Bindung an die Chip-UID oder Ähnliches). **Ein Backup oder Restore ist praktisch
  nicht möglich.**
- OpeniCELink (GPL-3, STM32Cube): eine offene Alternative mit Drag-and-drop-Programmierung des FPGA, aber ohne UART.
  MCO ist fest auf 48 MHz. Laut README Work in Progress.

## Konsequenz

Eine eigene Firmware ist technisch machbar: USB-Bulk↔USART1-Bridge, `1209:C0CA`, optional mit Drag-and-drop-Teil aus
OpeniCELink. Sie ist aber eine Einbahnstraße: Die Original-Firmware ist danach weg (icesprog, CMSIS-DAP, MCO-Umschaltung).
Dafür braucht es ein Opfer-Board, angelötete SWD-Drähte an PA13/PA14 auf der Unterseite und einen ST-Link oder
CMSIS-DAP-Adapter.
