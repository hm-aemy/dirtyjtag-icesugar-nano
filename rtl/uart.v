// Minimal 8N1 UART with 256-byte RX FIFO (one EBR) and single-byte TX.
// Binary safe (no ^C handling, unlike the FemtoRV UART).
module uart #(
    parameter CLK_HZ = 12_000_000,
    parameter BAUD   = 115_200
) (
    input  wire       clk,
    input  wire       rst,
    input  wire       rx,
    output reg        tx,
    // TX
    input  wire       tx_we,
    input  wire [7:0] tx_data,
    output wire       tx_busy,
    // RX FIFO
    input  wire       rx_re,        // pop (only if rx_valid)
    output wire [7:0] rx_data,
    output wire       rx_valid,
    output reg        rx_overrun    // sticky
);
    localparam DIV = (CLK_HZ + BAUD/2) / BAUD;
    localparam W   = $clog2(DIV + 1);

    // ---------------- TX ----------------
    reg [W-1:0] tx_cnt;
    reg [3:0]   tx_bits;
    reg [8:0]   tx_sh;
    assign tx_busy = (tx_bits != 0);

    always @(posedge clk) begin
        if (rst) begin
            tx <= 1'b1; tx_bits <= 0; tx_cnt <= 0;
        end else if (!tx_busy) begin
            if (tx_we) begin
                tx      <= 1'b0;            // start bit
                tx_sh   <= {1'b1, tx_data}; // data + stop
                tx_bits <= 4'd10;
                tx_cnt  <= DIV - 1;
            end
        end else if (tx_cnt != 0) begin
            tx_cnt <= tx_cnt - 1'b1;
        end else begin
            tx_cnt  <= DIV - 1;
            tx_bits <= tx_bits - 1'b1;
            if (tx_bits != 1) begin
                tx    <= tx_sh[0];
                tx_sh <= {1'b1, tx_sh[8:1]};
            end
        end
    end

    // ---------------- RX ----------------
    reg [1:0]   rx_s = 2'b11;
    always @(posedge clk) rx_s <= {rx_s[0], rx};
    wire rxd = rx_s[1];

    reg [W-1:0] rx_cnt;
    reg [3:0]   rx_bits;
    reg [7:0]   rx_sh;
    reg         rx_strobe;

    always @(posedge clk) begin
        rx_strobe <= 1'b0;
        if (rst) begin
            rx_bits <= 0;
        end else if (rx_bits == 0) begin
            if (!rxd) begin                 // start bit edge
                rx_bits <= 4'd10;
                rx_cnt  <= DIV/2;           // sample mid start bit
            end
        end else if (rx_cnt != 0) begin
            rx_cnt <= rx_cnt - 1'b1;
        end else begin
            rx_cnt  <= DIV - 1;
            rx_bits <= rx_bits - 1'b1;
            case (rx_bits)
                4'd10: if (rxd) rx_bits <= 0;     // false start
                4'd1:  rx_strobe <= rxd;          // valid stop bit
                default: rx_sh <= {rxd, rx_sh[7:1]};
            endcase
        end
    end

    // ---------------- RX FIFO (EBR) ----------------
    reg [7:0] fifo [0:255];
    reg [7:0] wp, wp_d, rp;
    reg [7:0] fifo_q;
    always @(posedge clk) begin
        if (rx_strobe) fifo[wp] <= rx_sh;
        fifo_q <= fifo[rp];
    end
    assign rx_data  = fifo_q;
    assign rx_valid = (rp != wp_d);   // wp_d: write is visible on fifo_q one cycle later

    always @(posedge clk) begin
        if (rst) begin
            wp <= 0; wp_d <= 0; rp <= 0; rx_overrun <= 0;
        end else begin
            wp_d <= wp;
            if (rx_strobe) begin
                if (wp + 8'd1 == rp) rx_overrun <= 1'b1;
                else                 wp <= wp + 8'd1;
            end
            if (rx_re && rx_valid) rp <= rp + 8'd1;
        end
    end
endmodule
