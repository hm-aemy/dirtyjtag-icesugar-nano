// Verilator harness: exposes the SoC UART as a pseudo terminal so the real
// OpenOCD dirtyjtag_serial driver can talk to the simulated hardware.
//   ./Vvtop [link-path]    (default build/ttySIM)
#include "Vvtop.h"
#include "verilated.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include <signal.h>
#include <deque>

#ifndef SIM_BAUD
#define SIM_BAUD 1000000
#endif
static const int DIV = (12000000 + SIM_BAUD / 2) / SIM_BAUD;  // clk cycles per UART bit
static volatile bool stop = false;

int main(int argc, char **argv) {
    const char *link = argc > 1 ? argv[1] : "build/ttySIM";
    signal(SIGINT, [](int) { stop = true; });
    signal(SIGTERM, [](int) { stop = true; });

    int m = posix_openpt(O_RDWR | O_NOCTTY);
    if (m < 0 || grantpt(m) || unlockpt(m)) { perror("pty"); return 1; }
    const char *sname = ptsname(m);
    // raw mode on the slave side
    int s = open(sname, O_RDWR | O_NOCTTY);
    struct termios t; tcgetattr(s, &t); cfmakeraw(&t); tcsetattr(s, TCSANOW, &t);
    unlink(link);
    if (symlink(sname, link)) { perror("symlink"); return 1; }
    fcntl(m, F_SETFL, O_NONBLOCK);
    printf("pty %s -> %s\n", link, sname);
    fflush(stdout);

    Verilated::commandArgs(argc, argv);
    Vvtop *top = new Vvtop;
    top->rx = 1;
    top->clk = 0;

    std::deque<uint8_t> txq;      // host -> device
    int tx_bit = -1, tx_cnt = 0; uint16_t tx_frame = 0;
    int rx_state = -1, rx_cnt = 0; uint8_t rx_byte = 0;
    uint64_t cyc = 0, bytes_in = 0, bytes_out = 0;

    while (!stop) {
        // poll pty every 64 cycles
        if ((cyc & 63) == 0) {
            uint8_t buf[256];
            ssize_t n = read(m, buf, sizeof buf);
            for (ssize_t i = 0; i < n; i++) txq.push_back(buf[i]);
        }
        // host -> device serializer
        if (tx_bit < 0 && !txq.empty()) {
            tx_frame = (1u << 9) | ((uint16_t)txq.front() << 1); // stop, data, start(0)
            txq.pop_front(); tx_bit = 0; tx_cnt = DIV; bytes_in++;
        }
        if (tx_bit >= 0) {
            top->rx = (tx_frame >> tx_bit) & 1;
            if (--tx_cnt == 0) { tx_cnt = DIV; if (++tx_bit == 10) { tx_bit = -1; top->rx = 1; } }
        }
        // device -> host deserializer
        if (rx_state < 0) {
            if (!top->tx) { rx_state = 0; rx_cnt = DIV + DIV / 2; rx_byte = 0; }
        } else if (--rx_cnt == 0) {
            if (rx_state < 8) { rx_byte |= (top->tx & 1) << rx_state; rx_state++; rx_cnt = DIV; }
            else { (void)!write(m, &rx_byte, 1); bytes_out++; rx_state = -1; }
        }
        top->clk = 1; top->eval();
        top->clk = 0; top->eval();
        cyc++;
    }
    fprintf(stderr, "sim: %llu cycles, %llu bytes in, %llu bytes out\n",
            (unsigned long long)cyc, (unsigned long long)bytes_in, (unsigned long long)bytes_out);
    unlink(link);
    delete top;
    return 0;
}
