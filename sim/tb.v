`timescale 1ns/1ps
// Testbench: host UART model <-> SoC <-> simple JTAG TAP (IDCODE/BYPASS)
module tb;
    localparam CLK_HZ = 12_000_000;
    localparam BAUD   = 1_000_000;
    localparam real BIT_NS = 1e9 / BAUD;
    localparam [31:0] IDCODE = 32'h1234_5679;

    reg clk = 0;
    always #41.667 clk = ~clk;

    reg  host_tx = 1;   // -> SoC RX
    wire host_rx;       // <- SoC TX
    wire tck, tdi, tms, trst, srst, led;
    wire tdo;

    soc #(.CLK_HZ(CLK_HZ), .BAUD(BAUD)) dut (
        .clk(clk), .RX(host_tx), .TX(host_rx), .LED(led),
        .JTAG_TCK(tck), .JTAG_TDI(tdi), .JTAG_TDO(tdo), .JTAG_TMS(tms),
        .JTAG_TRST(trst), .JTAG_SRST(srst)
    );

    // ---------------- JTAG TAP model ----------------
    localparam TLR=0, RTI=1, SDS=2, CDR=3, SDR=4, E1D=5, PDR=6, E2D=7, UDR=8,
               SIS=9, CIR=10, SIR=11, E1I=12, PIR=13, E2I=14, UIR=15;
    reg [3:0] st = TLR, ir = 4'b0001, ir_sh;
    reg [31:0] dr_sh;
    reg tdo_r = 0;
    assign tdo = tdo_r;
    always @(posedge tck or negedge trst) begin
        if (!trst) begin st <= TLR; ir <= 4'b0001; end
        else begin
            case (st)
                TLR: st <= tms ? TLR : RTI;   RTI: st <= tms ? SDS : RTI;
                SDS: st <= tms ? SIS : CDR;   CDR: st <= tms ? E1D : SDR;
                SDR: st <= tms ? E1D : SDR;   E1D: st <= tms ? UDR : PDR;
                PDR: st <= tms ? E2D : PDR;   E2D: st <= tms ? UDR : SDR;
                UDR: st <= tms ? SDS : RTI;   SIS: st <= tms ? TLR : CIR;
                CIR: st <= tms ? E1I : SIR;   SIR: st <= tms ? E1I : SIR;
                E1I: st <= tms ? UIR : PIR;   PIR: st <= tms ? E2I : PIR;
                E2I: st <= tms ? UIR : SIR;   UIR: st <= tms ? SDS : RTI;
            endcase
            if (st == TLR) ir <= 4'b0001;
            if (st == CDR) dr_sh <= (ir == 4'b0001) ? IDCODE : 32'h0;
            if (st == SDR) dr_sh <= (ir == 4'b0001) ? {tdi, dr_sh[31:1]} : {31'b0, tdi};
            if (st == CIR) ir_sh <= 4'b0101;
            if (st == SIR) ir_sh <= {tdi, ir_sh[3:1]};
            if (st == UIR) ir <= ir_sh;
        end
    end
    always @(negedge tck)
        tdo_r <= (st == SDR) ? dr_sh[0] : (st == SIR) ? ir_sh[0] : 1'b0;

    // ---------------- host UART ----------------
    task send_byte(input [7:0] b);
        integer i;
        begin
            host_tx = 0; #(BIT_NS);
            for (i = 0; i < 8; i = i + 1) begin host_tx = b[i]; #(BIT_NS); end
            host_tx = 1; #(BIT_NS);
        end
    endtask

    task recv_byte(output [7:0] b);
        integer i;
        begin
            @(negedge host_rx); #(BIT_NS * 1.5);
            for (i = 0; i < 8; i = i + 1) begin b[i] = host_rx; #(BIT_NS); end
            if (host_rx !== 1'b1) $display("ERROR: framing error");
        end
    endtask

    reg [7:0] cmd [0:63];
    reg [7:0] rsp [0:63];
    integer   cmd_len, rsp_len, errors = 0;

    task frame;   // send cmd[0..cmd_len-1], receive rsp
        integer i; reg [7:0] b;
        begin
            fork
                begin
                    send_byte(cmd_len);
                    for (i = 0; i < cmd_len; i = i + 1) send_byte(cmd[i]);
                end
                begin
                    recv_byte(b); rsp_len = b;
                    for (i = 0; i < rsp_len; i = i + 1) begin recv_byte(b); rsp[i] = b; end
                end
            join
        end
    endtask

    function [7:0] rev8(input [7:0] x);
        integer k; begin for (k = 0; k < 8; k = k + 1) rev8[k] = x[7-k]; end
    endfunction

    integer i;
    reg [31:0] id;
    reg [7:0] r3;
    initial begin
        $dumpfile("build/tb.vcd"); $dumpvars(0, tb);
        #20000;

        // 1) CMD_INFO
        cmd[0] = 8'h01; cmd[1] = 8'h00; cmd_len = 2; frame;
        $write("INFO -> len %0d: \"", rsp_len);
        for (i = 0; i < 6; i = i + 1) $write("%c", rsp[i]);
        $display("\"");
        if (rsp_len != 10 || rsp[0] != "D" || rsp[5] != "2") begin errors = errors + 1; $display("FAIL info"); end

        // 2) ping
        $display("ping..."); cmd_len = 0; frame; $display("ping ok");
        if (rsp_len != 0) begin errors = errors + 1; $display("FAIL ping"); end

        // 3) TLR (5x TMS=1), RTI, SDS, CDR, SDR; then XFER 31 bits + last bit via CLK READOUT
        //    (exactly what the OpenOCD driver emits for a 32-bit DR scan)
        cmd[0] = 8'h04; cmd[1] = 8'h70; cmd[2] = 8'h60;   // SETSIG TRST/SRST high, TMS low
        cmd[3] = 8'h02; cmd[4] = 8'h0B; cmd[5] = 8'hB8;  // FREQ 3000 kHz (div 2)
        cmd[6] = 8'h06; cmd[7] = 8'h10; cmd[8] = 8'd5;    // CLK TMS=1 x5 -> TLR
        cmd[9] = 8'h06; cmd[10] = 8'h00; cmd[11] = 8'd1;  // TMS=0 -> RTI
        cmd[12] = 8'h06; cmd[13] = 8'h10; cmd[14] = 8'd1; // TMS=1 -> SDS
        cmd[15] = 8'h06; cmd[16] = 8'h00; cmd[17] = 8'd2; // TMS=0 x2 -> CDR -> SDR
        cmd[18] = 8'h03; cmd[19] = 8'd31;                 // XFER 31 bits (read)
        cmd[20] = 0; cmd[21] = 0; cmd[22] = 0; cmd[23] = 0;
        cmd[24] = 8'h86; cmd[25] = 8'h10; cmd[26] = 8'd1; // CLK READOUT TMS=1 -> E1D (last bit)
        cmd[27] = 8'h06; cmd[28] = 8'h10; cmd[29] = 8'd1; // -> UDR
        cmd[30] = 8'h06; cmd[31] = 8'h00; cmd[32] = 8'd1; // -> RTI
        cmd[33] = 8'h00;
        cmd_len = 34; frame;
        $display("SCAN -> len %0d: %02x %02x %02x %02x | last %02x",
                 rsp_len, rsp[0], rsp[1], rsp[2], rsp[3], rsp[4]);
        // first shifted bit is at MSB of rsp[0]; IDCODE shifts out LSB first
        r3 = rev8(rsp[3]);
        id = {rsp[4][0], r3[6:0], rev8(rsp[2]), rev8(rsp[1]), rev8(rsp[0])};
        $display("IDCODE = %08x (expected %08x)", id, IDCODE);
        if (rsp_len != 5 || id != IDCODE) begin errors = errors + 1; $display("FAIL idcode"); end

        // 4) XFER with NO_READ must not produce output; GETSIG returns 1 byte
        cmd[0] = 8'h83; cmd[1] = 8'd16; cmd[2] = 8'hAA; cmd[3] = 8'h55;
        cmd[4] = 8'h05; cmd[5] = 8'h00; cmd_len = 6; frame;
        if (rsp_len != 1) begin errors = errors + 1; $display("FAIL noread/getsig len %0d", rsp_len); end

        if (errors == 0) $display("PASS");
        else             $display("FAILED with %0d errors", errors);
        $finish;
    end

    initial begin #50_000_000; $display("TIMEOUT"); $finish; end
endmodule
