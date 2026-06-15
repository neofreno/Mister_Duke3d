/*
 * duke3d.sv — módulo emu del core Mister_duke3d
 *
 * Interfaz estándar MiSTer (compatible con sys_top.v de Main_MiSTer).
 * clk_sys (100 MHz) proviene del framework vía HPS_BUS[43].
 * CLK_VIDEO (27 MHz) generado por pll_video a partir de CLK_50M.
 * CE_PIXEL = ÷4 → 6.75 MHz pixel rate efectivo.
 *
 * El core usa native video (NATIVE_VID_ACTIVE = 1) → no pasa por
 * el scaler HDMI; sys_top usa vs_fix/hs_fix del propio emu.
 *
 * Basado en el patrón de sonic-mania-mister.
 * Licencia: GPL-2.0
 */

module emu (
    input  wire        CLK_50M,
    input  wire        RESET,

    // ---- HPS bus (49 bits: [48]=fb_en [47:46]=sl [45]=f1 [44]=hdmi_vs
    //  [43]=clk100 [42]=clk_ihdmi [41]=ce_hpix [40]=hde [39]=hhs [38]=hvs
    //  [37]=io_wait [36]=clk_sys [35]=io_fpga [34]=io_uio [33]=io_strobe
    //  [32]=io_wide [31:16]=io_din [15:0]=io_dout ) --------------------
    inout  wire [48:0] HPS_BUS,

    // Video output (8-bit per channel, sync activo-alto)
    output wire [7:0]  VGA_R,
    output wire [7:0]  VGA_G,
    output wire [7:0]  VGA_B,
    output wire        VGA_HS,
    output wire        VGA_VS,
    output wire        VGA_DE,
    output wire        VGA_F1,           // interlace field (unused, tie 0)
    output wire        VGA_SCALER,       // request scaler (unused, tie 0)
    output wire        VGA_DISABLE,      // blank VGA out (unused, tie 0)

    // HDMI metadata
    input  wire [11:0] HDMI_WIDTH,
    input  wire [11:0] HDMI_HEIGHT,
    output wire        HDMI_FREEZE,
    output wire        HDMI_BLACKOUT,
    output wire        HDMI_BOB_DEINT,

    // Clock/pixel enable outputs for sys_top scaler
    output wire        CLK_VIDEO,
    output wire        CE_PIXEL,
    output wire  [1:0] VGA_SL,          // scanlines (0 = off)
    output wire [12:0] VIDEO_ARX,       // aspect ratio X (0 = auto)
    output wire [12:0] VIDEO_ARY,       // aspect ratio Y

    // LEDs
    output wire        LED_USER,
    output wire  [1:0] LED_POWER,
    output wire  [1:0] LED_DISK,

    // Audio
    input  wire        CLK_AUDIO,
    output wire [15:0] AUDIO_L,
    output wire [15:0] AUDIO_R,
    output wire        AUDIO_S,
    output wire  [1:0] AUDIO_MIX,

    // ADC (unused)
    inout  wire  [3:0] ADC_BUS,

    // 64-bit DDRAM (bus compartido con sysmem_lite en sys_top)
    output wire        DDRAM_CLK,
    output wire  [7:0] DDRAM_BURSTCNT,
    output wire [28:0] DDRAM_ADDR,
    output wire [63:0] DDRAM_DIN,
    output wire  [7:0] DDRAM_BE,
    output wire        DDRAM_WE,
    output wire        DDRAM_RD,
    input  wire [63:0] DDRAM_DOUT,
    input  wire        DDRAM_DOUT_READY,
    input  wire        DDRAM_BUSY,

    // SDRAM (unused — tie off)
    inout  wire [15:0] SDRAM_DQ,
    output wire [12:0] SDRAM_A,
    output wire        SDRAM_DQML,
    output wire        SDRAM_DQMH,
    output wire  [1:0] SDRAM_BA,
    output wire        SDRAM_nCS,
    output wire        SDRAM_nWE,
    output wire        SDRAM_nRAS,
    output wire        SDRAM_nCAS,
    output wire        SDRAM_CLK,
    output wire        SDRAM_CKE,

    // Buttons / OSD
    input  wire  [1:0] BUTTONS,
    input  wire        OSD_STATUS,

    // SD card (unused)
    output wire        SD_SCK,
    output wire        SD_MOSI,
    input  wire        SD_MISO,
    output wire        SD_CS,
    input  wire        SD_CD,

    // UART (unused)
    input  wire        UART_CTS,
    output wire        UART_RTS,
    input  wire        UART_RXD,
    output wire        UART_TXD,
    output wire        UART_DTR,
    input  wire        UART_DSR,

    // User I/O (unused)
    output wire  [6:0] USER_OUT,
    input  wire  [6:0] USER_IN,

    // Native video mode active flag (tells sys_top to skip HDMI scaler)
    output wire        NATIVE_VID_ACTIVE
);

// =========================================================================
// clk_sys: 100 MHz proveniente de sysmem_lite vía HPS_BUS[43].
// HPS_BUS[43] = clk_100m en sys_top, que es la salida .clock de
// sysmem_lite (HPS h2f_user0_clk, 100 MHz, sincronizado con f2sdram).
// HPS_BUS[36] era un bucle combinacional (hps_io escribe [36]=clk_sys
// pero duke3d.sv leía [36] como fuente → wire sin driver → 0 Hz).
// =========================================================================
wire clk_sys = HPS_BUS[43];

// =========================================================================
// PLL: 50 MHz → 27 MHz (CLK_VIDEO)
// pixel clock: 27 MHz ÷ 4 (CE_PIXEL) = 6.75 MHz
// H_freq = 6,750,000 / H_TOTAL(429) = 15,734 Hz  (NTSC-exact)
// =========================================================================
pll_video u_pll_video (
    .refclk  (CLK_50M),
    .rst     (1'b0),
    .outclk_0(CLK_VIDEO)   // 27 MHz
);

// =========================================================================
// CE_PIXEL: divide-by-4 en el dominio CLK_VIDEO → 6.75 MHz
// =========================================================================
reg [1:0] ce_cnt;
always @(posedge CLK_VIDEO) ce_cnt <= ce_cnt + 2'd1;
assign CE_PIXEL = (ce_cnt == 2'd3);
wire ce_pix2x = (ce_cnt[0] == 1'b0);

// =========================================================================
// Resets sincronizados
// =========================================================================
reg [2:0] rst_sys_ff;
always @(posedge clk_sys or posedge RESET)
    if (RESET) rst_sys_ff <= 3'b111; else rst_sys_ff <= {rst_sys_ff[1:0], 1'b0};
wire rst_sys = rst_sys_ff[2];

reg [2:0] rst_vid_ff;
always @(posedge CLK_VIDEO or posedge RESET)
    if (RESET) rst_vid_ff <= 3'b111; else rst_vid_ff <= {rst_vid_ff[1:0], 1'b0};
wire rst_vid = rst_vid_ff[2];

// =========================================================================
// NATIVE_VID_ACTIVE: 1 → salida nativa 15kHz a través del conector VGA.
// sys_top bypasa el scandoubler y usa hs/vs/de del propio emu.
// =========================================================================
assign NATIVE_VID_ACTIVE = 1'b1;

// =========================================================================
// DDRAM_CLK: el framework espera recibir el reloj de bus DDR del emu.
// Usamos clk_sys (100 MHz, ya sincronizado con sysmem_lite).
// =========================================================================
assign DDRAM_CLK = clk_sys;

// =========================================================================
// OSD / HPS I/O
// hps_io maneja todo el bus; solo conectamos las señales que usamos.
// =========================================================================
wire [31:0] joystick_0, joystick_1;
wire        forced_scandoubler;
wire  [1:0] buttons;
wire [127:0] status;

localparam CONF_STR = {
    "duke3d;",
    "O[10],Music,On,Off;",
    "O[12:11],FPS Overlay,Off,Simple,Detailed;",
    "O[14:13],Scanlines,Off,25%,50%,75%;",
    "O[38:37],Scale,V-Integer,Normal,Narrower HV-Integer,Wider HV-Integer;",
    "O[42:39],H Size,0,+1,+2,+3,+4,-4,-3,-2,-1;",
    "O[50:47],V Size,0,+1,+2,+3,+4,-4,-3,-2,-1;",
    "O[29:25],H Position,0,+1,+2,+3,+4,+5,+6,+7,+8,-8,-7,-6,-5,-4,-3,-2,-1;",
    "O[46:43],V Position,0,+1,+2,+3,+4,+5,+6,+7,-8,-7,-6,-5,-4,-3,-2,-1;",
    "-;",
    "T[22],Restart;",
    "-;",
    "J1,Fire,Jump,Next Weapon,Prev Weapon,Open,Run,Select,Start;",
    "jn,A,B,X,Y,L,R,Select,Start;",
    "V,v",`BUILD_DATE
};

hps_io #(.CONF_STR(CONF_STR), .CONF_STR_BRAM(1)) u_hps_io (
    .clk_sys          (clk_sys),
    .HPS_BUS          (HPS_BUS),
    .joystick_0       (joystick_0),
    .joystick_1       (joystick_1),
    .buttons          (buttons),
    .status           (status),
    .forced_scandoubler(forced_scandoubler)
);

wire core_reset = RESET;

wire [1:0] vscale = status[38:37];

wire [3:0] hsize_raw = status[42:39];
reg  [3:0] hsize_scale;
always @(*) begin
    case (hsize_raw)
        4'd5:    hsize_scale = 4'b1100; // -4
        4'd6:    hsize_scale = 4'b1101; // -3
        4'd7:    hsize_scale = 4'b1110; // -2
        4'd8:    hsize_scale = 4'b1111; // -1
        default: hsize_scale = hsize_raw;
    endcase
end
wire hsize_enable = (hsize_scale != 4'd0);

wire [3:0] vsize_raw = status[50:47];
reg  [3:0] vsize_scale;
always @(*) begin
    case (vsize_raw)
        4'd5:    vsize_scale = 4'b1100; // -4
        4'd6:    vsize_scale = 4'b1101; // -3
        4'd7:    vsize_scale = 4'b1110; // -2
        4'd8:    vsize_scale = 4'b1111; // -1
        default: vsize_scale = vsize_raw;
    endcase
end

wire [4:0] hpos_idx = (status[29:25] > 5'd16) ? 5'd16 : status[29:25];
reg signed [5:0] hpos_shifted;
always @(*) begin
    case (hpos_idx)
        5'd0:    hpos_shifted = -6'sd10; //  0
        5'd1:    hpos_shifted = -6'sd9;  // +1
        5'd2:    hpos_shifted = -6'sd8;  // +2
        5'd3:    hpos_shifted = -6'sd7;  // +3
        5'd4:    hpos_shifted = -6'sd6;  // +4
        5'd5:    hpos_shifted = -6'sd5;  // +5
        5'd6:    hpos_shifted = -6'sd4;  // +6
        5'd7:    hpos_shifted = -6'sd3;  // +7
        5'd8:    hpos_shifted = -6'sd2;  // +8
        5'd9:    hpos_shifted = -6'sd18; // -8
        5'd10:   hpos_shifted = -6'sd17; // -7
        5'd11:   hpos_shifted = -6'sd16; // -6
        5'd12:   hpos_shifted = -6'sd15; // -5
        5'd13:   hpos_shifted = -6'sd14; // -4
        5'd14:   hpos_shifted = -6'sd13; // -3
        5'd15:   hpos_shifted = -6'sd12; // -2
        default: hpos_shifted = -6'sd11; // -1
    endcase
end

wire ar_full = 1'b0;
wire [11:0] arx_in = ar_full ? 12'd0 : 12'd4;
wire [11:0] ary_in = ar_full ? 12'd0 : 12'd3;

// =========================================================================
// Arranque auxiliar SDRAM/DDRAM siguiendo el patrón de Sonic Mania.
// El lector de vídeo nativo no toma el bus DDR hasta que cfg[15] sube.
// =========================================================================
reg  [26:0] sdram_addr;
wire        sdram_ready;
wire [15:0] sdram_dout;
reg  [15:0] sdram_din;
reg         sdram_we;
reg         sdram_rd;
reg  [15:0] cfg = 16'd0;

sdram u_sdram (
    .init      (core_reset),
    .clk       (clk_sys),
    .SDRAM_DQ  (SDRAM_DQ),
    .SDRAM_A   (SDRAM_A),
    .SDRAM_DQML(SDRAM_DQML),
    .SDRAM_DQMH(SDRAM_DQMH),
    .SDRAM_BA  (SDRAM_BA),
    .SDRAM_nCS (SDRAM_nCS),
    .SDRAM_nWE (SDRAM_nWE),
    .SDRAM_nRAS(SDRAM_nRAS),
    .SDRAM_nCAS(SDRAM_nCAS),
    .SDRAM_CLK (SDRAM_CLK),
    .SDRAM_CKE (SDRAM_CKE),
    .wtbt      (2'd3),
    .addr      (sdram_addr),
    .dout      (sdram_dout),
    .din       (sdram_din),
    .we        (sdram_we),
    .rd        (sdram_rd),
    .ready     (sdram_ready)
);

always @(posedge clk_sys) begin
    reg [4:0] state = 5'd0;

    sdram_rd <= 1'b0;
    sdram_we <= 1'b0;

    if (core_reset) begin
        state <= 5'd0;
        cfg <= 16'd0;
    end else begin
        case (state)
            5'd0: if (sdram_ready) begin
                cfg <= 16'd0;
                state <= state + 1'd1;
            end
            5'd1: begin
                sdram_addr <= 'h4000000;
                sdram_din  <= 16'd3128;
                sdram_we   <= 1'b1;
                state      <= state + 1'd1;
            end
            5'd2: state <= state + 1'd1;
            5'd3: if (sdram_ready) begin
                sdram_addr <= 'h2000000;
                sdram_din  <= 16'd2064;
                sdram_we   <= 1'b1;
                state      <= state + 1'd1;
            end
            5'd4: state <= state + 1'd1;
            5'd5: if (sdram_ready) begin
                sdram_addr <= 'h0000000;
                sdram_din  <= 16'd1032;
                sdram_we   <= 1'b1;
                state      <= state + 1'd1;
            end
            5'd6: state <= state + 1'd1;
            5'd7: if (sdram_ready) begin
                sdram_addr <= 'h1000000;
                sdram_din  <= 16'd12345;
                sdram_we   <= 1'b1;
                state      <= state + 1'd1;
            end
            5'd8: state <= state + 1'd1;
            5'd9: if (sdram_ready) begin
                sdram_addr <= 'h4000000;
                sdram_rd   <= 1'b1;
                state      <= state + 1'd1;
            end
            5'd10: state <= state + 1'd1;
            5'd11: if (sdram_ready) begin
                cfg[2]     <= (sdram_dout == 16'd3128);
                sdram_addr <= 'h2000000;
                sdram_rd   <= 1'b1;
                state      <= state + 1'd1;
            end
            5'd12: state <= state + 1'd1;
            5'd13: if (sdram_ready) begin
                cfg[1]     <= (sdram_dout == 16'd2064);
                sdram_addr <= 'h0000000;
                sdram_rd   <= 1'b1;
                state      <= state + 1'd1;
            end
            5'd14: state <= state + 1'd1;
            5'd15: if (sdram_ready) begin
                cfg[0]  <= (sdram_dout == 16'd1032);
                cfg[15] <= 1'b1;
                state   <= state + 1'd1;
            end
            5'd16: begin
                sdram_addr <= clear_addr[24:0];
                sdram_din  <= 16'd0;
                sdram_we   <= clear_we;
            end
        endcase
    end
end

wire use_nv = cfg[15];

wire  [7:0] old_ddr_burstcnt;
wire [28:0] old_ddr_addr;
wire        old_ddr_rd;
wire [63:0] old_ddr_din;
wire  [7:0] old_ddr_be;
wire        old_ddr_we;

reg         clear_we;
reg  [28:0] clear_addr = 29'd0;

ddram u_boot_ddr (
    .reset           (core_reset),
    .DDRAM_CLK       (clk_sys),
    .DDRAM_BUSY      (DDRAM_BUSY),
    .DDRAM_BURSTCNT  (old_ddr_burstcnt),
    .DDRAM_ADDR      (old_ddr_addr),
    .DDRAM_DOUT      (DDRAM_DOUT),
    .DDRAM_DOUT_READY(DDRAM_DOUT_READY & ~use_nv),
    .DDRAM_RD        (old_ddr_rd),
    .DDRAM_DIN       (old_ddr_din),
    .DDRAM_BE        (old_ddr_be),
    .DDRAM_WE        (old_ddr_we),
    .addr            (clear_addr),
    .dout            (),
    .din             (8'd0),
    .we              (clear_we),
    .rd              (1'b0),
    .ready           ()
);

always @(posedge clk_sys) begin
    reg [4:0] cnt = 5'd9;

    if (~core_reset && cfg[15]) begin
        cnt <= cnt + 1'b1;
        clear_we <= &cnt;
        if (cnt == 5'd8) clear_addr <= clear_addr + 1'd1;
    end else begin
        clear_we <= 1'b0;
    end
end

// =========================================================================
// Ruta de vídeo nativo siguiendo la arquitectura de Sonic Mania:
// native_video_top -> hsize -> salida negra hasta frame_ready.
// =========================================================================
wire  [7:0] nv_ddr_burstcnt;
wire [28:0] nv_ddr_addr;
wire        nv_ddr_rd;
wire [63:0] nv_ddr_din;
wire  [7:0] nv_ddr_be;
wire        nv_ddr_we;
wire  [7:0] nv_r, nv_g, nv_b;
wire        nv_hs, nv_vs, nv_de;
wire        nv_hblank, nv_vblank;
wire        nv_active;

native_video_top u_native_video (
    .clk_sys        (clk_sys),
    .clk_vid        (CLK_VIDEO),
    .ce_pix         (CE_PIXEL),
    .reset          (core_reset),
    .h_offset       (hpos_shifted),
    .v_offset       ($signed(status[46:43])),
    .v_scale        ($signed(vsize_scale)),
    .ddr_busy       (DDRAM_BUSY),
    .ddr_burstcnt   (nv_ddr_burstcnt),
    .ddr_addr       (nv_ddr_addr),
    .ddr_dout       (DDRAM_DOUT),
    .ddr_dout_ready (DDRAM_DOUT_READY & use_nv),
    .ddr_rd         (nv_ddr_rd),
    .ddr_din        (nv_ddr_din),
    .ddr_be         (nv_ddr_be),
    .ddr_we         (nv_ddr_we),
    .vga_r          (nv_r),
    .vga_g          (nv_g),
    .vga_b          (nv_b),
    .vga_hs         (nv_hs),
    .vga_vs         (nv_vs),
    .vga_de         (nv_de),
    .vga_hblank     (nv_hblank),
    .vga_vblank     (nv_vblank),
    .enable         (use_nv),
    .active         (nv_active),
    .vsync_out      ()
);

wire [7:0] hs_nv_r, hs_nv_g, hs_nv_b;
wire       hs_nv_hs, hs_nv_vs, hs_nv_hb, hs_nv_vb;

hsize #(.COLORW(8)) u_hsize (
    .clk      (CLK_VIDEO),
    .pxl_cen  (CE_PIXEL),
    .pxl2_cen (ce_pix2x),
    .scale    (hsize_scale),
    .enable   (hsize_enable),
    .r_in     (nv_r),
    .g_in     (nv_g),
    .b_in     (nv_b),
    .HS_in    (nv_hs),
    .VS_in    (nv_vs),
    .HB_in    (nv_hblank),
    .VB_in    (nv_vblank),
    .HS_out   (hs_nv_hs),
    .VS_out   (hs_nv_vs),
    .HB_out   (hs_nv_hb),
    .VB_out   (hs_nv_vb),
    .r_out    (hs_nv_r),
    .g_out    (hs_nv_g),
    .b_out    (hs_nv_b)
);

wire hs_de = ~(hs_nv_hb | hs_nv_vb);
wire vga_de_raw = hs_de;

video_freak u_video_freak (
    .CLK_VIDEO   (CLK_VIDEO),
    .CE_PIXEL    (CE_PIXEL),
    .VGA_VS      (VGA_VS),
    .HDMI_WIDTH  (HDMI_WIDTH),
    .HDMI_HEIGHT (HDMI_HEIGHT),
    .VGA_DE      (VGA_DE),
    .VIDEO_ARX   (VIDEO_ARX),
    .VIDEO_ARY   (VIDEO_ARY),
    .VGA_DE_IN   (vga_de_raw),
    .ARX         (arx_in),
    .ARY         (ary_in),
    .CROP_SIZE   (12'd0),
    .CROP_OFF    (5'd0),
    .SCALE       (vscale)
);

assign DDRAM_BURSTCNT = use_nv ? nv_ddr_burstcnt : old_ddr_burstcnt;
assign DDRAM_ADDR     = use_nv ? nv_ddr_addr     : old_ddr_addr;
assign DDRAM_RD       = use_nv ? nv_ddr_rd       : old_ddr_rd;
assign DDRAM_DIN      = use_nv ? nv_ddr_din      : old_ddr_din;
assign DDRAM_BE       = use_nv ? nv_ddr_be       : old_ddr_be;
assign DDRAM_WE       = use_nv ? nv_ddr_we       : old_ddr_we;

assign VGA_R  = nv_active ? hs_nv_r : 8'd0;
assign VGA_G  = nv_active ? hs_nv_g : 8'd0;
assign VGA_B  = nv_active ? hs_nv_b : 8'd0;
assign VGA_HS = hs_nv_hs;
assign VGA_VS = hs_nv_vs;
assign VGA_SCALER     = 1'b0;
assign VGA_DISABLE    = 1'b0;
assign VGA_F1         = 1'b0;
assign VGA_SL         = status[14:13];
assign HDMI_FREEZE    = 1'b0;
assign HDMI_BLACKOUT  = 1'b0;
assign HDMI_BOB_DEINT = 1'b0;

// =========================================================================
// Audio: silencio (el wrapper de HPS usa ALSA directamente en Linux)
// =========================================================================
assign AUDIO_L   = 16'd0;
assign AUDIO_R   = 16'd0;
assign AUDIO_S   = 1'b0;
assign AUDIO_MIX = 2'b00;

// =========================================================================
// LEDs: sin uso activo en esta revisión
// =========================================================================
assign LED_USER  = nv_active;
assign LED_POWER = 2'b00;
assign LED_DISK  = 2'b00;

// =========================================================================
// Periféricos no usados: tie-off seguro
// =========================================================================
assign SD_SCK    = 1'b0;
assign SD_MOSI   = 1'b0;
assign SD_CS     = 1'b1;

assign UART_RTS  = 1'b1;
assign UART_TXD  = 1'b1;
assign UART_DTR  = 1'b1;

assign USER_OUT  = 7'b1111111;

endmodule
