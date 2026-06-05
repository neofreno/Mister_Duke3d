//============================================================================
//
//  Native Video Top-Level Wrapper (Sonic Mania) — Phase 9 scope cut (4:3 only).
//
//============================================================================

module native_video_top (
    input  wire        clk_sys,
    input  wire        clk_vid,
    input  wire        ce_pix,
    input  wire        reset,
    input  wire signed [5:0] h_offset,
    input  wire signed [3:0] v_offset,
    input  wire signed [3:0] v_scale,
    input  wire        ddr_busy,
    output wire  [7:0] ddr_burstcnt,
    output wire [28:0] ddr_addr,
    input  wire [63:0] ddr_dout,
    input  wire        ddr_dout_ready,
    output wire        ddr_rd,
    output wire [63:0] ddr_din,
    output wire  [7:0] ddr_be,
    output wire        ddr_we,
    output wire  [7:0] vga_r,
    output wire  [7:0] vga_g,
    output wire  [7:0] vga_b,
    output wire        vga_hs,
    output wire        vga_vs,
    output wire        vga_de,
    output wire        vga_hblank,
    output wire        vga_vblank,
    input  wire        enable,
    output wire        active,
    output wire        vsync_out
);

wire        tim_hsync;
wire        tim_vsync;
wire        tim_hblank;
wire        tim_vblank;
wire        tim_de;
wire [9:0]  tim_hcount;
wire [8:0]  tim_vcount;
wire        tim_new_frame;
wire        tim_new_line;

native_video_timing timing (
    .clk        (clk_vid),
    .ce_pix     (ce_pix),
    .reset      (1'b0),
    .h_offset   (h_offset),
    .v_offset   (v_offset),
    .hsync      (tim_hsync),
    .vsync      (tim_vsync),
    .hblank     (tim_hblank),
    .vblank     (tim_vblank),
    .de         (tim_de),
    .hcount     (tim_hcount),
    .vcount     (tim_vcount),
    .new_frame  (tim_new_frame),
    .new_line   (tim_new_line)
);

wire [7:0]  reader_r, reader_g, reader_b;
wire        reader_frame_ready;

native_video_reader reader (
    .ddr_clk        (clk_sys),
    .ddr_busy       (ddr_busy),
    .ddr_burstcnt   (ddr_burstcnt),
    .ddr_addr       (ddr_addr),
    .ddr_dout       (ddr_dout),
    .ddr_dout_ready (ddr_dout_ready),
    .ddr_rd         (ddr_rd),
    .ddr_din        (ddr_din),
    .ddr_be         (ddr_be),
    .ddr_we         (ddr_we),
    .clk_vid        (clk_vid),
    .ce_pix         (ce_pix),
    .reset          (reset),
    .de             (tim_de),
    .hblank         (tim_hblank),
    .vblank         (tim_vblank),
    .new_frame      (tim_new_frame),
    .new_line       (tim_new_line),
    .vcount         (tim_vcount),
    .v_scale        (v_scale),
    .r_out          (reader_r),
    .g_out          (reader_g),
    .b_out          (reader_b),
    .enable         (enable),
    .frame_ready    (reader_frame_ready)
);

assign vga_r      = reader_r;
assign vga_g      = reader_g;
assign vga_b      = reader_b;
assign vga_hs     = tim_hsync;
assign vga_vs     = tim_vsync;
assign vga_de     = tim_de;
assign vga_hblank = tim_hblank;
assign vga_vblank = tim_vblank;
assign active     = enable & reader_frame_ready;
assign vsync_out  = tim_vsync;

endmodule