//============================================================================
//
//  Native Video Timing Generator (Sonic Mania) — Phase 9 scope cut (4:3 only).
//
//  4:3 mode:
//    320x240 active area @ 60.07 Hz (429x262 total).
//    CLK_VIDEO: 27.000 MHz (dedicated video PLL), CE_PIXEL: divide-by-4
//    Pixel clock: 27.000 / 4 = 6.7500 MHz
//    H: 320 active + 14 FP + 32 sync + 63 BP = 429 total
//    V: 240 active +  6 FP +  3 sync + 13 BP = 262 total
//    Frame rate: 6,750,000 / (429 * 262) = 60.07 Hz
//    H_freq:     6,750,000 / 429         = 15,734 Hz (NTSC-exact)
//
//  16:9 widescreen support is deferred to Phase 10 (requires altpll_reconfig
//  for runtime PLL coefficient reconfiguration).
//
//  Forked from 3S-ARM native_video_timing.sv (384x224 @ 59.5995 Hz).
//
//  Copyright (C) 2026 Sonic Mania MiSTer Port
//  Licensed under GNU General Public License v2+
//
//============================================================================

module native_video_timing (
    input  wire        clk,
    input  wire        ce_pix,
    input  wire        reset,
    input  wire signed [5:0] h_offset,
    input  wire signed [3:0] v_offset,
    output reg         hsync,
    output reg         vsync,
    output reg         hblank,
    output reg         vblank,
    output reg         de,
    output reg  [9:0]  hcount,
    output reg  [8:0]  vcount,
    output reg         new_frame,
    output reg         new_line
);

localparam [9:0] H_ACTIVE = 10'd320;
localparam [9:0] H_FP     = 10'd14;
localparam [5:0] H_SYNC   = 6'd32;
localparam [9:0] H_BP     = 10'd63;
localparam [9:0] H_TOTAL  = 10'd429;

localparam [8:0] V_ACTIVE = 9'd240;
localparam [8:0] V_FP     = 9'd6;
localparam [4:0] V_SYNC   = 5'd3;
localparam [8:0] V_BP     = 9'd13;
localparam [8:0] V_TOTAL  = 9'd262;

wire [9:0] h_off_signext = {{4{h_offset[5]}}, h_offset};
wire [8:0] v_off_signext = {{5{v_offset[3]}}, v_offset};

wire [9:0] h_sync_start = H_ACTIVE + H_FP - h_off_signext;
wire [9:0] h_sync_end   = h_sync_start + H_SYNC;
wire [8:0] v_sync_start = V_ACTIVE + V_FP - v_off_signext;
wire [8:0] v_sync_end   = v_sync_start + V_SYNC;

always @(posedge clk) begin
    if (reset) begin
        hcount    <= 10'd0;
        vcount    <= 9'd0;
        hsync     <= 1'b0;
        vsync     <= 1'b0;
        hblank    <= 1'b0;
        vblank    <= 1'b0;
        de        <= 1'b1;
        new_frame <= 1'b0;
        new_line  <= 1'b0;
    end
    else if (ce_pix) begin
        new_frame <= 1'b0;
        new_line  <= 1'b0;

        if (hcount == H_TOTAL - 1) begin
            hcount <= 10'd0;
            if (vcount == V_TOTAL - 1)
                vcount <= 9'd0;
            else
                vcount <= vcount + 9'd1;
        end
        else begin
            hcount <= hcount + 10'd1;
        end

        if (hcount == H_ACTIVE - 1)
            hblank <= 1'b1;
        else if (hcount == H_TOTAL - 1)
            hblank <= 1'b0;

        if (hcount == h_sync_start - 1)
            hsync <= 1'b1;
        else if (hcount == h_sync_end - 1)
            hsync <= 1'b0;

        if (hcount == H_TOTAL - 1) begin
            if (vcount == V_ACTIVE - 1)
                vblank <= 1'b1;
            else if (vcount == V_TOTAL - 1)
                vblank <= 1'b0;
        end

        if (hcount == H_TOTAL - 1) begin
            if (vcount == v_sync_start - 1)
                vsync <= 1'b1;
            else if (vcount == v_sync_end - 1)
                vsync <= 1'b0;
        end

        if (hcount == H_ACTIVE - 1)
            new_line <= 1'b1;

        if (hcount == H_TOTAL - 1 && vcount == V_ACTIVE - 1)
            new_frame <= 1'b1;

        begin
            reg next_hblank, next_vblank;

            if (hcount == H_ACTIVE - 1)
                next_hblank = 1'b1;
            else if (hcount == H_TOTAL - 1)
                next_hblank = 1'b0;
            else
                next_hblank = hblank;

            if (hcount == H_TOTAL - 1) begin
                if (vcount == V_ACTIVE - 1)
                    next_vblank = 1'b1;
                else if (vcount == V_TOTAL - 1)
                    next_vblank = 1'b0;
                else
                    next_vblank = vblank;
            end
            else
                next_vblank = vblank;

            de <= ~next_hblank & ~next_vblank;
        end
    end
end

endmodule