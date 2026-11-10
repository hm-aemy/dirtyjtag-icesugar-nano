// Simple JTAG TAP model: 4-bit IR, IDCODE (0001, default) and BYPASS (1111)
module jtag_tap #(parameter [31:0] IDCODE = 32'h1234_5679) (
    input  wire tck, tms, tdi, trst_n,
    output reg  tdo
);
    localparam TLR=0, RTI=1, SDS=2, CDR=3, SDR=4, E1D=5, PDR=6, E2D=7, UDR=8,
               SIS=9, CIR=10, SIR=11, E1I=12, PIR=13, E2I=14, UIR=15;
    reg [3:0] st = TLR, ir = 4'b0001, ir_sh = 0;
    reg [31:0] dr_sh = 0;
    initial tdo = 0;
    always @(posedge tck or negedge trst_n) begin
        if (!trst_n) begin st <= TLR; ir <= 4'b0001; end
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
                default: st <= TLR;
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
        tdo <= (st == SDR) ? dr_sh[0] : (st == SIR) ? ir_sh[0] : 1'b0;
endmodule
