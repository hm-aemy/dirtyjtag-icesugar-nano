// Co-simulation top for Verilator: SoC + TAP model, UART exposed to the C++ harness
`ifndef SIM_BAUD
`define SIM_BAUD 1_000_000
`endif
module vtop (
    input  wire clk,
    input  wire rx,
    output wire tx,
    output wire led
);
    wire tck, tdi, tdo, tms, trst, srst;
    soc #(.CLK_HZ(12_000_000), .BAUD(`SIM_BAUD)) dut (
        .clk(clk), .RX(rx), .TX(tx), .LED(led),
        .JTAG_TCK(tck), .JTAG_TDI(tdi), .JTAG_TDO(tdo), .JTAG_TMS(tms),
        .JTAG_TRST(trst), .JTAG_SRST(srst)
    );
    jtag_tap tap (.tck(tck), .tms(tms), .tdi(tdi), .trst_n(trst), .tdo(tdo));
endmodule
