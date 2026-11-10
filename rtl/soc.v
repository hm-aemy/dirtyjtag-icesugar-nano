// DirtyJTAG SoC for iCESugar-nano (iCE40LP1K-CM36)
//   FemtoRV32 Quark + 6 KB BRAM + UART (iCELink CDC) + JTAG shifter
//
// Memory map (24-bit address space):
//   0x000000 - 0x000FFF  RAM (code + data), initialised from fw/firmware.hex
//   0x400000             UART  W: tx byte  R: [7:0] rx byte (pops), [8] rx_valid, [9] tx_busy, [10] overrun
//   0x400010             JTAG SIG
//   0x400014             JTAG SHIFT
//   0x400018             JTAG DIV
//   0x40001C             LED
module soc #(
    parameter CLK_HZ   = 12_000_000,
    parameter BAUD     = 115_200,
    parameter RAM_BYTES = 4096,
    parameter FIRMWARE = "fw/firmware.hex"
) (
    input  wire clk,
    input  wire RX,
    output wire TX,
    output wire LED,
    output wire JTAG_TCK,
    output wire JTAG_TDI,
    input  wire JTAG_TDO,
    output wire JTAG_TMS,
    output wire JTAG_TRST,
    output wire JTAG_SRST
);
    // ---------------- reset ----------------
    reg [7:0] por = 0;
    wire      rst = !por[7];
    always @(posedge clk) if (rst) por <= por + 1'b1;

    // ---------------- CPU ----------------
    wire [31:0] mem_addr, mem_wdata, mem_rdata;
    wire [3:0]  mem_wmask;
    wire        mem_rstrb;
    wire        mem_wstrb = |mem_wmask;

    FemtoRV32 #(.RESET_ADDR(32'h0), .ADDR_WIDTH(24)) cpu (
        .clk(clk), .mem_addr(mem_addr), .mem_wdata(mem_wdata), .mem_wmask(mem_wmask),
        .mem_rdata(mem_rdata), .mem_rstrb(mem_rstrb), .mem_rbusy(1'b0), .mem_wbusy(1'b0),
        .reset(!rst)
    );

    wire is_io = mem_addr[22];

    // ---------------- RAM ----------------
    localparam WORDS = RAM_BYTES / 4;
    (* no_rw_check *) reg [31:0] RAM [0:WORDS-1];
    initial $readmemh(FIRMWARE, RAM);
    wire [$clog2(WORDS)-1:0] waddr = mem_addr[$clog2(WORDS)+1:2];
    reg  [31:0] ram_rdata;
    always @(posedge clk) begin
        if (!is_io) begin
            if (mem_wmask[0]) RAM[waddr][ 7: 0] <= mem_wdata[ 7: 0];
            if (mem_wmask[1]) RAM[waddr][15: 8] <= mem_wdata[15: 8];
            if (mem_wmask[2]) RAM[waddr][23:16] <= mem_wdata[23:16];
            if (mem_wmask[3]) RAM[waddr][31:24] <= mem_wdata[31:24];
        end
        ram_rdata <= RAM[waddr];
    end

    // ---------------- IO ----------------
    wire sel_uart = is_io && (mem_addr[4:2] == 3'd0);
    wire sel_jtag = is_io && (mem_addr[4] == 1'b1) && (mem_addr[3:2] != 2'd3);
    wire sel_led  = is_io && (mem_addr[4:2] == 3'd7);

    wire [7:0] rx_data;
    wire       rx_valid, tx_busy, rx_overrun;
    uart #(.CLK_HZ(CLK_HZ), .BAUD(BAUD)) uart0 (
        .clk(clk), .rst(rst), .rx(RX), .tx(TX),
        .tx_we(sel_uart && mem_wstrb), .tx_data(mem_wdata[7:0]), .tx_busy(tx_busy),
        .rx_re(sel_uart && mem_rstrb), .rx_data(rx_data), .rx_valid(rx_valid),
        .rx_overrun(rx_overrun)
    );

    wire [31:0] jtag_rdata;
    wire        trst_n, srst_n;
    jtag_io jtag0 (
        .clk(clk), .rst(rst), .we(sel_jtag && mem_wstrb), .addr(mem_addr[3:2]),
        .wdata(mem_wdata), .rdata(jtag_rdata),
        .tck(JTAG_TCK), .tdi(JTAG_TDI), .tms(JTAG_TMS), .trst_n(trst_n), .srst_n(srst_n),
        .tdo(JTAG_TDO)
    );
    assign JTAG_TRST = trst_n;
    // SRST: open drain (drive low only), needs pull-up on target
    assign JTAG_SRST = srst_n ? 1'bz : 1'b0;

    reg led;
    always @(posedge clk)
        if (rst) led <= 1'b0;
        else if (sel_led && mem_wstrb) led <= mem_wdata[0];
    assign LED = led;

    // registered IO read (sampled by the CPU one cycle after rstrb)
    reg [31:0] io_rdata;
    always @(posedge clk)
        io_rdata <= sel_uart ? {21'b0, rx_overrun, tx_busy, rx_valid, rx_data} :
                    sel_jtag ? jtag_rdata :
                    sel_led  ? {31'b0, led} : 32'b0;

    reg is_io_d;
    always @(posedge clk) is_io_d <= is_io;
    assign mem_rdata = is_io_d ? io_rdata : ram_rdata;
endmodule
