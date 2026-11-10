// JTAG pin controller with a small hardware shifter.
//
// Registers (word offsets):
//  0 SIG   W: bit1 TCK, bit2 TDI, bit4 TMS, bit5 TRST, bit6 SRST (DirtyJTAG SIG_* layout)
//            bits [15:8] = write mask (same layout); mask 0 => write all
//          R: same layout + bit3 TDO, bit31 busy
//  1 SHIFT W: [7:0] TDI bits (MSB first), [10:8] nbits-1, [11] TMS during shift
//          R: [7:0] captured TDO (shifted in from LSB), bit31 busy
//  2 DIV   W/R: [7:0] TCK half period in clk cycles (min 1)
module jtag_io (
    input  wire        clk,
    input  wire        rst,
    input  wire        we,
    input  wire [1:0]  addr,
    input  wire [31:0] wdata,
    output reg  [31:0] rdata,     // combinational
    output reg         tck,
    output reg         tdi,
    output reg         tms,
    output reg         trst_n,
    output reg         srst_n,
    input  wire        tdo
);
    reg        tdo_r;
    always @(posedge clk) tdo_r <= tdo;

    reg [7:0]  div;
    reg [7:0]  cnt;
    reg [7:0]  sh_out, sh_in;
    reg [3:0]  bits;           // remaining bits
    reg        phase;          // 0: TCK low phase, 1: TCK high phase
    wire       busy = (bits != 0);

    always @(*) begin
        case (addr)
            2'd0: rdata = {busy, 24'b0, srst_n, trst_n, tms, tdo_r, tdi, tck, 1'b0};
            2'd1: rdata = {busy, 23'b0, sh_in};
            2'd2: rdata = {24'b0, div};
            default: rdata = 32'b0;
        endcase
    end

    wire [7:0] m = (wdata[15:8] == 8'b0) ? 8'hff : wdata[15:8];

    always @(posedge clk) begin
        if (rst) begin
            tck <= 0; tdi <= 0; tms <= 0; trst_n <= 1; srst_n <= 1;
            div <= 8'd6; bits <= 0; phase <= 0; cnt <= 0; sh_in <= 0; sh_out <= 0;
        end else begin
            if (we && !busy) begin
                case (addr)
                    2'd0: begin
                        if (m[1]) tck    <= wdata[1];
                        if (m[2]) tdi    <= wdata[2];
                        if (m[4]) tms    <= wdata[4];
                        if (m[5]) trst_n <= wdata[5];
                        if (m[6]) srst_n <= wdata[6];
                    end
                    2'd1: begin
                        tms    <= wdata[11];
                        tdi    <= wdata[7];
                        sh_out <= {wdata[6:0], 1'b0};
                        bits   <= {1'b0, wdata[10:8]} + 4'd1;
                        tck    <= 1'b0;
                        phase  <= 1'b0;
                        cnt    <= (div == 0) ? 8'd0 : div - 1'b1;
                    end
                    2'd2: div <= wdata[7:0];
                    default: ;
                endcase
            end else if (busy) begin
                if (cnt != 0) begin
                    cnt <= cnt - 1'b1;
                end else begin
                    cnt <= (div == 0) ? 8'd0 : div - 1'b1;
                    if (!phase) begin
                        tck   <= 1'b1;               // rising edge: target samples TDI/TMS
                        phase <= 1'b1;
                    end else begin
                        sh_in <= {sh_in[6:0], tdo_r}; // sample TDO at end of high phase
                        tck   <= 1'b0;               // falling edge: target updates TDO
                        phase <= 1'b0;
                        bits  <= bits - 1'b1;
                        if (bits != 1) begin
                            tdi    <= sh_out[7];
                            sh_out <= {sh_out[6:0], 1'b0};
                        end
                    end
                end
            end
        end
    end
endmodule
