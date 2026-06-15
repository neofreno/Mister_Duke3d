/*
 * vid_mister.c — TyrDN3D VID backend for Mister_duke3d
 *
 * Implements the full VID_* interface required by TyrDN3D's software
 * renderer.  8-bit palette-indexed frames (320×240) are expanded to RGB565
 * and written to the DDR3 framebuffer via native_video_writer.
 *
 * Globals NOT defined here (already in common/vid_mode.c):
 *   modelist, nummodes, vid_testingmode, vid_realmode, vid_testendtime
 *
 * Functions NOT defined here (already in common/vid_mode.c):
 *   VID_SortModeList, VID_MenuInitState, VID_MenuDraw, VID_MenuKey,
 *   VID_GetCmdlineMode, VID_InitModeCvars, VID_NumModes_f,
 *   VID_DescribeModes_f, VID_DescribeMode_f, VID_DescribeCurrentMode_f
 *
 * License: GPL-2.0
 */

#include "DN3Ddef.h"
#include "d_local.h"
#ifdef NQ_HACK
#include "host.h"
#endif
#include "input.h"
#include "sys.h"
#include "console.h"
#include "native_video_writer.h"

/* -----------------------------------------------------------------------
 * Required globals — declared extern in include/vid.h;
 * NOT in vid_mode.c so we define them here.
 * --------------------------------------------------------------------- */
viddef_t vid;
qvidmode_t badmode;
int vid_modenum = VID_MODE_NONE;
unsigned short d_8to16table[256];
unsigned d_8to24table[256];
void (*vid_menudrawfn)(void) = NULL;
void (*vid_menukeyfn)(knum_t keynum) = NULL;
void (*VID_SetGammaRamp)(unsigned short ramp[3][256]) = NULL;

/* -----------------------------------------------------------------------
 * mouseactive — defined here for non-Windows builds (in_win.c on Windows).
 * uiWheelMessage is Windows-only; provide a dummy to satisfy the extern.
 * --------------------------------------------------------------------- */
qboolean mouseactive = false;
unsigned int uiWheelMessage = 0;

/* -----------------------------------------------------------------------
 * DN3D software renderer dimensions: 320×240 mapped 1:1 into the
 * 320×240 physical framebuffer.
 * --------------------------------------------------------------------- */
#define DN3D_W         320
#define DN3D_H         240
#define LB_TOP          0
#define SURFCACHE_SZ    (SURFCACHE_SIZE_AT_320X200 + ((DN3D_W * DN3D_H) - 64000) * 3)

/* Internal render buffers (static — no Hunk needed for our fixed size) */
static byte     s_vid_buffer[DN3D_W * DN3D_H];
static short    s_zbuffer[DN3D_W * DN3D_H];
static byte     s_surfcache[SURFCACHE_SZ];
static uint16_t       s_pal565[256];          /* palette LUT: DN3D index → RGB565 */
static byte           s_raw_palette[256 * 3]; /* last palette received from engine */
static unsigned short s_gamma_ramp[3][256];   /* current gamma ramp (16-bit per channel) */
static qboolean       s_gamma_ramp_valid = false;

static inline uint16_t rgb_to_565(byte r, byte g, byte b)
{
    return (uint16_t)(((r & 0xF8u) << 8) | ((g & 0xFCu) << 3) | (b >> 3));
}

/* Apply current gamma ramp (if any) and rebuild s_pal565 from s_raw_palette. */
static void
rebuild_palette_lut(void)
{
    int i;
    for (i = 0; i < 256; i++) {
        byte r = s_raw_palette[i * 3 + 0];
        byte g = s_raw_palette[i * 3 + 1];
        byte b = s_raw_palette[i * 3 + 2];
        if (s_gamma_ramp_valid) {
            r = (byte)(s_gamma_ramp[0][r] >> 8);
            g = (byte)(s_gamma_ramp[1][g] >> 8);
            b = (byte)(s_gamma_ramp[2][b] >> 8);
        }
        s_pal565[i] = rgb_to_565(r, g, b);
    }
}

/* -----------------------------------------------------------------------
 * VID_SetGammaRamp_impl — called by TyrDN3D when the 'gamma' cvar changes.
 * The ramp is 3 channels × 256 entries; ramp[c][i] >> 8 = 8-bit output.
 * --------------------------------------------------------------------- */
static void
VID_SetGammaRamp_impl(unsigned short ramp[3][256])
{
    int i;
    for (i = 0; i < 256; i++) {
        s_gamma_ramp[0][i] = ramp[0][i];
        s_gamma_ramp[1][i] = ramp[1][i];
        s_gamma_ramp[2][i] = ramp[2][i];
    }
    s_gamma_ramp_valid = true;
    rebuild_palette_lut();
}

/* -----------------------------------------------------------------------
 * VID_SetPalette / VID_ShiftPalette
 * --------------------------------------------------------------------- */
void
VID_SetPalette(const byte *palette)
{
    memcpy(s_raw_palette, palette, sizeof(s_raw_palette));
    rebuild_palette_lut();
}

void
VID_ShiftPalette(const byte *palette)
{
    VID_SetPalette(palette);
}

/* -----------------------------------------------------------------------
 * VID_Init
 * --------------------------------------------------------------------- */
void
VID_Init(const byte *palette)
{
    if (nvw_init() != 0)
        Sys_Error("VID_Init: nvw_init() failed — cannot map DDR3 framebuffer");

    VID_SetGammaRamp = VID_SetGammaRamp_impl;
    VID_SetPalette(palette);

    vid.maxwarpwidth  = vid.width  = vid.conwidth  = DN3D_W;
    vid.maxwarpheight = vid.height = vid.conheight = DN3D_H;
    vid.aspect        = (float)4 / 3;
    vid.numpages      = 2;
    vid.colormap      = host_colormap;
    vid.fullbright    = 256 - LittleLong(*((int *)vid.colormap + 2048));
    vid.buffer        = vid.conbuffer  = s_vid_buffer;
    vid.rowbytes      = vid.conrowbytes = DN3D_W;

    d_pzbuffer = s_zbuffer;
    D_InitCaches(s_surfcache, sizeof(s_surfcache));

    Con_Printf("VID_Init: MiSTer DDR3 %dx%d fb (render %dx%d, %d-line letterbox)\n",
               NVW_FB_WIDTH, NVW_FB_HEIGHT, DN3D_W, DN3D_H, LB_TOP);
}

/* -----------------------------------------------------------------------
 * VID_Shutdown
 * --------------------------------------------------------------------- */
void
VID_Shutdown(void)
{
    nvw_shutdown();
}

/* -----------------------------------------------------------------------
 * VID_Update — expand full 8-bit frame to DDR3 RGB565 framebuffer.
 * The dirty-rect list (rects) is ignored; we always blit the whole frame.
 * --------------------------------------------------------------------- */
void
VID_Update(vrect_t *rects)
{
    uint16_t *dst;
    int x, y;

    (void)rects;

    /* ---- DIAGNOSTIC: log s_vid_buffer content first few frames ---- */
    {
        static int diag_frames = 0;
        if (diag_frames < 5) {
            int nonzero = 0;
            for (int i = 0; i < DN3D_W * DN3D_H; i++)
                if (s_vid_buffer[i]) nonzero++;
            fprintf(stderr, "[VID] frame=%d nonzero_pixels=%d pal565[1]=0x%04x\n",
                    diag_frames, nonzero, s_pal565[1]);
            diag_frames++;
        }
    }
    /* ---- END DIAGNOSTIC ---- */

    dst = nvw_begin_frame();

    /* Black letterbox — top */
    memset(dst, 0, (size_t)LB_TOP * NVW_FB_WIDTH * sizeof(uint16_t));

    /* Palette expand: 8-bit index → RGB565 with letterbox offset */
    for (y = 0; y < DN3D_H; y++) {
        const byte   *src_row = s_vid_buffer + y * DN3D_W;
        uint16_t     *dst_row = dst + (y + LB_TOP) * NVW_FB_WIDTH;
        for (x = 0; x < DN3D_W; x++)
            dst_row[x] = s_pal565[src_row[x]];
    }

    /* Black letterbox — bottom */
    memset(dst + (LB_TOP + DN3D_H) * NVW_FB_WIDTH, 0,
           (size_t)(NVW_FB_HEIGHT - LB_TOP - DN3D_H) *
           NVW_FB_WIDTH * sizeof(uint16_t));

    nvw_end_frame(0);
}

/* -----------------------------------------------------------------------
 * D_BeginDirectRect / D_EndDirectRect — loading-screen console icon.
 * Unused on MiSTer; stubs are required by the engine.
 * --------------------------------------------------------------------- */
void
D_BeginDirectRect(int x, int y, const byte *pbitmap, int width, int height)
{
    (void)x; (void)y; (void)pbitmap; (void)width; (void)height;
}

void
D_EndDirectRect(int x, int y, int width, int height)
{
    (void)x; (void)y; (void)width; (void)height;
}

/* -----------------------------------------------------------------------
 * Sys_SendKeyEvents — pump the SDL event queue.
 * On UNIX targets sys_unix.c does NOT provide this; the convention is
 * that the vid backend defines it and delegates to IN_ProcessEvents.
 * --------------------------------------------------------------------- */
void
Sys_SendKeyEvents(void)
{
    IN_ProcessEvents();
}

/* -----------------------------------------------------------------------
 * Remaining VID stubs
 * --------------------------------------------------------------------- */
void
VID_LockBuffer(void)
{
}

void
VID_UnlockBuffer(void)
{
}

qboolean
VID_IsFullScreen(void)
{
    return true;
}

qboolean
VID_SetMode(const qvidmode_t *mode, const byte *palette)
{
    (void)mode;
    (void)palette;
    return true;
}

qboolean
VID_CheckAdequateMem(int width, int height)
{
    (void)width;
    (void)height;
    return true;
}
