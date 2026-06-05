//============================================================================
//
//  Native Video DDR3 Reader (Sonic Mania) — Phase 9 scope cut (4:3 only).
//
//============================================================================

module native_video_reader (
    input  wire        ddr_clk,
    input  wire        ddr_busy,
    output reg   [7:0] ddr_burstcnt,
    output reg  [28:0] ddr_addr,
    input  wire [63:0] ddr_dout,
    input  wire        ddr_dout_ready,
    output reg         ddr_rd,
    output wire [63:0] ddr_din,
    output wire  [7:0] ddr_be,
    output wire        ddr_we,
    input  wire        clk_vid,
    input  wire        ce_pix,
    input  wire        reset,
    input  wire        de,
    input  wire        hblank,
    input  wire        vblank,
    input  wire        new_frame,
    input  wire        new_line,
    input  wire  [8:0] vcount,
    input  wire signed [3:0] v_scale,
    output reg   [7:0] r_out,
    output reg   [7:0] g_out,
    output reg   [7:0] b_out,
    input  wire        enable,
    output wire        frame_ready,
    output wire        diag_ddr_rd,
    output wire        diag_ctrl_rx,
    output wire        diag_line_rx
);

assign ddr_din = 64'd0;
assign ddr_be  = 8'hFF;
assign ddr_we  = 1'b0;

localparam [28:0] CTRL_ADDR   = 29'h07400000;
localparam [28:0] BUF0_ADDR   = 29'h07400020;
localparam [28:0] BUF1_ADDR   = 29'h07404B20;
localparam [7:0]  LINE_BURST  = 8'd80;
localparam [28:0] LINE_STRIDE = 29'd80;
localparam [8:0]  V_ACTIVE    = 9'd240;
localparam [19:0] TIMEOUT_MAX = 20'hF_FFFF;

reg [8:0] v_src_start;
reg [8:0] v_visible_top;
reg [8:0] v_visible_lines;
reg [9:0] v_step;

always @(*) begin
    case (v_scale)
        4'sd4: begin
            v_src_start    = 9'd16;
            v_visible_top  = 9'd0;
            v_visible_lines = 9'd240;
            v_step         = 10'd222;
        end
        4'sd3: begin
            v_src_start    = 9'd12;
            v_visible_top  = 9'd0;
            v_visible_lines = 9'd240;
            v_step         = 10'd230;
        end
        4'sd2: begin
            v_src_start    = 9'd8;
            v_visible_top  = 9'd0;
            v_visible_lines = 9'd240;
            v_step         = 10'd239;
        end
        4'sd1: begin
            v_src_start    = 9'd4;
            v_visible_top  = 9'd0;
            v_visible_lines = 9'd240;
            v_step         = 10'd248;
        end
        -4'sd1: begin
            v_src_start    = 9'd0;
            v_visible_top  = 9'd4;
            v_visible_lines = 9'd232;
            v_step         = 10'd265;
        end
        -4'sd2: begin
            v_src_start    = 9'd0;
            v_visible_top  = 9'd8;
            v_visible_lines = 9'd224;
            v_step         = 10'd274;
        end
        -4'sd3: begin
            v_src_start    = 9'd0;
            v_visible_top  = 9'd12;
            v_visible_lines = 9'd216;
            v_step         = 10'd284;
        end
        -4'sd4: begin
            v_src_start    = 9'd0;
            v_visible_top  = 9'd16;
            v_visible_lines = 9'd208;
            v_step         = 10'd295;
        end
        default: begin
            v_src_start    = 9'd0;
            v_visible_top  = 9'd0;
            v_visible_lines = 9'd240;
            v_step         = 10'd256;
        end
    endcase
end

wire [8:0] v_visible_bottom = v_visible_top + v_visible_lines;
wire       v_line_visible   = (vcount >= v_visible_top) && (vcount < v_visible_bottom);

reg [1:0] enable_sync;
always @(posedge ddr_clk) begin
    if (reset)
        enable_sync <= 2'b0;
    else
        enable_sync <= {enable_sync[0], enable};
end
wire enable_ddr = enable_sync[1];

reg [1:0] new_frame_sync;
always @(posedge ddr_clk) begin
    if (reset)
        new_frame_sync <= 2'b0;
    else
        new_frame_sync <= {new_frame_sync[0], new_frame};
end
wire new_frame_ddr = ~new_frame_sync[1] & new_frame_sync[0];

reg [1:0] new_line_sync;
always @(posedge ddr_clk) begin
    if (reset)
        new_line_sync <= 2'b0;
    else
        new_line_sync <= {new_line_sync[0], new_line};
end
wire new_line_ddr = ~new_line_sync[1] & new_line_sync[0];

reg [1:0] vblank_sync;
always @(posedge ddr_clk) begin
    if (reset)
        vblank_sync <= 2'b0;
    else
        vblank_sync <= {vblank_sync[0], vblank};
end
wire vblank_ddr = vblank_sync[1];

reg [1:0] reset_vid_sync;
always @(posedge clk_vid or posedge reset)
    if (reset) reset_vid_sync <= 2'b11;
    else       reset_vid_sync <= {reset_vid_sync[0], 1'b0};
wire reset_vid = reset_vid_sync[1];

reg frame_ready_reg;
reg [1:0] frame_ready_sync;
always @(posedge clk_vid) begin
    if (reset_vid)
        frame_ready_sync <= 2'b0;
    else
        frame_ready_sync <= {frame_ready_sync[0], frame_ready_reg};
end
wire frame_ready_vid = frame_ready_sync[1];
assign frame_ready = frame_ready_vid;

localparam [3:0] ST_IDLE         = 4'd0;
localparam [3:0] ST_POLL_CTRL    = 4'd1;
localparam [3:0] ST_WAIT_CTRL    = 4'd2;
localparam [3:0] ST_CHECK_CTRL   = 4'd3;
localparam [3:0] ST_READ_LINE    = 4'd4;
localparam [3:0] ST_WAIT_LINE    = 4'd5;
localparam [3:0] ST_LINE_DONE    = 4'd6;
localparam [3:0] ST_WAIT_DISPLAY = 4'd7;

reg  [3:0]  state;
reg  [31:0] ctrl_word;
reg  [29:0] prev_frame_counter;
reg         active_buffer;
reg  [28:0] buf_base_addr;
reg  [8:0]  cur_line;
reg  [6:0]  beat_count;
reg         first_frame_loaded;
reg  [4:0]  stale_vblank_count;
reg         preloading;
reg  [19:0] timeout_cnt;
reg  [17:0] src_accum;
reg  [8:0]  display_line;
reg         diag_ddr_rd_reg;
reg         diag_ctrl_rx_reg;
reg         diag_line_rx_reg;

wire [8:0] src_line = (src_accum[17:8] > (V_ACTIVE - 9'd1)) ? (V_ACTIVE - 9'd1) : src_accum[17:8];

reg [1:0] diag_ddr_rd_sync;
reg [1:0] diag_ctrl_rx_sync;
reg [1:0] diag_line_rx_sync;
always @(posedge clk_vid) begin
    if (reset_vid) begin
        diag_ddr_rd_sync  <= 2'b0;
        diag_ctrl_rx_sync <= 2'b0;
        diag_line_rx_sync <= 2'b0;
    end else begin
        diag_ddr_rd_sync  <= {diag_ddr_rd_sync[0],  diag_ddr_rd_reg};
        diag_ctrl_rx_sync <= {diag_ctrl_rx_sync[0], diag_ctrl_rx_reg};
        diag_line_rx_sync <= {diag_line_rx_sync[0], diag_line_rx_reg};
    end
end
assign diag_ddr_rd  = diag_ddr_rd_sync[1];
assign diag_ctrl_rx = diag_ctrl_rx_sync[1];
assign diag_line_rx = diag_line_rx_sync[1];

reg         fifo_wr;
reg  [63:0] fifo_wr_data;
wire        fifo_full;
reg [3:0] fifo_aclr_cnt;
wire fifo_aclr_ddr_active = (fifo_aclr_cnt != 4'd0);
wire fifo_aclr = reset | fifo_aclr_ddr_active;

always @(posedge ddr_clk) begin
    if (reset) begin
        state              <= ST_IDLE;
        ddr_rd             <= 1'b0;
        ddr_burstcnt       <= 8'd1;
        ddr_addr           <= 29'd0;
        ctrl_word          <= 32'd0;
        prev_frame_counter <= 30'd0;
        active_buffer      <= 1'b0;
        buf_base_addr      <= 29'd0;
        cur_line           <= 9'd0;
        beat_count         <= 7'd0;
        first_frame_loaded <= 1'b0;
        frame_ready_reg    <= 1'b0;
        stale_vblank_count <= 5'd0;
        preloading         <= 1'b0;
        timeout_cnt        <= 20'd0;
        src_accum          <= 18'd0;
        display_line       <= 9'd0;
        fifo_wr            <= 1'b0;
        fifo_wr_data       <= 64'd0;
        fifo_aclr_cnt      <= 4'd0;
        diag_ddr_rd_reg    <= 1'b0;
        diag_ctrl_rx_reg   <= 1'b0;
        diag_line_rx_reg   <= 1'b0;
    end
    else begin
        fifo_wr <= 1'b0;

        if (fifo_aclr_cnt != 4'd0)
            fifo_aclr_cnt <= fifo_aclr_cnt - 4'd1;

        if (!ddr_busy)
            ddr_rd <= 1'b0;

        if (state == ST_WAIT_LINE && ddr_dout_ready) begin
            fifo_wr      <= 1'b1;
            fifo_wr_data <= ddr_dout;
            beat_count   <= beat_count + 7'd1;
            timeout_cnt  <= 20'd0;
            diag_line_rx_reg <= 1'b1;
        end

        case (state)
            ST_IDLE: begin
                if (enable_ddr && new_frame_ddr)
                    state <= ST_POLL_CTRL;
            end

            ST_POLL_CTRL: begin
                if (!ddr_busy) begin
                    ddr_addr        <= CTRL_ADDR;
                    ddr_burstcnt    <= 8'd1;
                    ddr_rd          <= 1'b1;
                    timeout_cnt     <= 20'd0;
                    state           <= ST_WAIT_CTRL;
                    diag_ddr_rd_reg <= 1'b1;
                end
                else if (timeout_cnt == TIMEOUT_MAX) begin
                    timeout_cnt <= 20'd0;
                    state       <= ST_IDLE;
                end
                else begin
                    timeout_cnt <= timeout_cnt + 20'd1;
                end
            end

            ST_WAIT_CTRL: begin
                if (ddr_dout_ready) begin
                    ctrl_word        <= ddr_dout[31:0];
                    state            <= ST_CHECK_CTRL;
                    timeout_cnt      <= 20'd0;
                    diag_ctrl_rx_reg <= 1'b1;
                end
                else if (timeout_cnt == TIMEOUT_MAX) begin
                    state <= ST_IDLE;
                end
                else begin
                    timeout_cnt <= timeout_cnt + 20'd1;
                end
            end

            ST_CHECK_CTRL: begin
                if (ctrl_word[31:2] != prev_frame_counter) begin
                    active_buffer      <= ctrl_word[0];
                    stale_vblank_count <= 5'd0;
                    buf_base_addr      <= ctrl_word[0] ? BUF1_ADDR : BUF0_ADDR;
                    cur_line           <= 9'd0;
                    display_line       <= 9'd0;
                    src_accum          <= {v_src_start, 8'd0};
                    preloading         <= (v_visible_top == 9'd0);
                    fifo_aclr_cnt      <= 4'd8;
                    state              <= (v_visible_top == 9'd0) ? ST_READ_LINE : ST_WAIT_DISPLAY;
                    if (first_frame_loaded)
                        frame_ready_reg <= 1'b1;
                end
                else if (first_frame_loaded) begin
                    if (stale_vblank_count < 5'd30)
                        stale_vblank_count <= stale_vblank_count + 5'd1;
                    cur_line      <= 9'd0;
                    display_line  <= 9'd0;
                    src_accum     <= {v_src_start, 8'd0};
                    preloading    <= (v_visible_top == 9'd0);
                    fifo_aclr_cnt <= 4'd8;
                    state         <= (v_visible_top == 9'd0) ? ST_READ_LINE : ST_WAIT_DISPLAY;
                end
                else begin
                    state <= ST_IDLE;
                end
            end

            ST_READ_LINE: begin
                if (!ddr_busy && !fifo_aclr_ddr_active) begin
                    ddr_addr     <= buf_base_addr + (src_line * LINE_STRIDE);
                    ddr_burstcnt <= LINE_BURST;
                    ddr_rd       <= 1'b1;
                    beat_count   <= 7'd0;
                    timeout_cnt  <= 20'd0;
                    state        <= ST_WAIT_LINE;
                end
            end

            ST_WAIT_LINE: begin
                if (beat_count == LINE_BURST) begin
                    state <= ST_LINE_DONE;
                end
                else if (timeout_cnt == TIMEOUT_MAX) begin
                    state <= ST_IDLE;
                end
                else if (!ddr_dout_ready) begin
                    timeout_cnt <= timeout_cnt + 20'd1;
                end
            end

            ST_LINE_DONE: begin
                cur_line <= cur_line + 9'd1;
                src_accum <= src_accum + {8'd0, v_step};

                if (cur_line == v_visible_lines - 9'd1) begin
                    first_frame_loaded <= 1'b1;
                    frame_ready_reg    <= 1'b1;
                    preloading         <= 1'b0;
                    prev_frame_counter <= ctrl_word[31:2];
                    state              <= ST_IDLE;
                end
                else if (preloading && cur_line < 9'd1) begin
                    state <= ST_READ_LINE;
                end
                else begin
                    preloading <= 1'b0;
                    state      <= ST_WAIT_DISPLAY;
                end
            end

            ST_WAIT_DISPLAY: begin
                if (new_line_ddr && !vblank_ddr && display_line < V_ACTIVE - 9'd1) begin
                    display_line <= display_line + 9'd1;
                    if ((display_line + 9'd1) >= v_visible_top &&
                        (display_line + 9'd1) < v_visible_bottom &&
                        cur_line < v_visible_lines) begin
                        if (cur_line == 9'd0)
                            preloading <= 1'b1;
                        state <= ST_READ_LINE;
                    end
                end
            end

            default: state <= ST_IDLE;
        endcase
    end
end

wire [63:0] fifo_rd_data;
wire        fifo_empty;
reg         fifo_rd;

dcfifo #(
    .intended_device_family ("Cyclone V"),
    .lpm_numwords           (256),
    .lpm_showahead          ("ON"),
    .lpm_type               ("dcfifo"),
    .lpm_width              (64),
    .lpm_widthu             (8),
    .overflow_checking      ("ON"),
    .rdsync_delaypipe       (4),
    .underflow_checking     ("ON"),
    .use_eab                ("ON"),
    .wrsync_delaypipe       (4)
) line_fifo (
    .aclr     (fifo_aclr),
    .data     (fifo_wr_data),
    .rdclk    (clk_vid),
    .rdreq    (fifo_rd),
    .wrclk    (ddr_clk),
    .wrreq    (fifo_wr),
    .q        (fifo_rd_data),
    .rdempty  (fifo_empty),
    .wrfull   (fifo_full),
    .eccstatus(),
    .rdfull   (),
    .rdusedw  (),
    .wrempty  (),
    .wrusedw  ()
);

reg  [63:0] pixel_word;
reg  [1:0]  pixel_sub;
reg         pixel_word_valid;

wire [15:0] cur_pix = pixel_word[{pixel_sub, 4'b0000} +: 16];
wire  [7:0] dec_r = {cur_pix[15:11], cur_pix[15:13]};
wire  [7:0] dec_g = {cur_pix[10:5],  cur_pix[10:9]};
wire  [7:0] dec_b = {cur_pix[4:0],   cur_pix[4:2]};

always @(posedge clk_vid) begin
    if (reset_vid) begin
        fifo_rd          <= 1'b0;
        r_out            <= 8'd0;
        g_out            <= 8'd0;
        b_out            <= 8'd0;
        pixel_word       <= 64'd0;
        pixel_sub        <= 2'd0;
        pixel_word_valid <= 1'b0;
    end
    else begin
        fifo_rd <= 1'b0;

        if (ce_pix) begin
            if (de && frame_ready_vid && v_line_visible) begin
                if (pixel_word_valid) begin
                    r_out <= dec_r;
                    g_out <= dec_g;
                    b_out <= dec_b;

                    if (pixel_sub == 2'd3) begin
                        pixel_word_valid <= 1'b0;
                        if (!fifo_empty) begin
                            pixel_word       <= fifo_rd_data;
                            pixel_word_valid <= 1'b1;
                            pixel_sub        <= 2'd0;
                            fifo_rd          <= 1'b1;
                        end
                    end
                    else begin
                        pixel_sub <= pixel_sub + 2'd1;
                    end
                end
                else if (!fifo_empty) begin
                    pixel_word       <= fifo_rd_data;
                    pixel_word_valid <= 1'b1;
                    pixel_sub        <= 2'd0;
                    fifo_rd          <= 1'b1;
                    r_out <= {fifo_rd_data[15:11], fifo_rd_data[15:13]};
                    g_out <= {fifo_rd_data[10:5],  fifo_rd_data[10:9]};
                    b_out <= {fifo_rd_data[4:0],   fifo_rd_data[4:2]};
                end
                else begin
                    r_out <= 8'd0;
                    g_out <= 8'd0;
                    b_out <= 8'd0;
                end
            end
            else begin
                r_out            <= 8'd0;
                g_out            <= 8'd0;
                b_out            <= 8'd0;
                pixel_sub        <= 2'd0;
                pixel_word_valid <= 1'b0;
            end
        end
    end
end

endmodule


