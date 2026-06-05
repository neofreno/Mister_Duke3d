/*
 * vid_mister.h — backend de vídeo MiSTer para TyrDN3D/WinDN3D
 *
 * Interfaz del backend que reemplaza al backend SDL/X11 de DN3D.
 * Conecta las funciones VID_* de DN3D con NativeVideoWriter.
 *
 * Licencia: GPL-2.0
 */

#ifndef VID_MISTER_H
#define VID_MISTER_H

#include <stdint.h>

/* -----------------------------------------------------------------------
 * Constantes del render DN3D
 * El render interno usa 320×240 y llena el framebuffer físico 320×240.
 * --------------------------------------------------------------------- */
#define DN3D_RENDER_W  320
#define DN3D_RENDER_H  240
#define FB_PHYS_W       320
#define FB_PHYS_H       240
#define LETTERBOX_TOP   ((FB_PHYS_H - DN3D_RENDER_H) / 2)
#define LETTERBOX_BOT   (FB_PHYS_H - DN3D_RENDER_H - LETTERBOX_TOP)

/* -----------------------------------------------------------------------
 * API pública — llamada desde DN3D/vid.c o equivalente
 * --------------------------------------------------------------------- */

/**
 * VID_MiSTer_Init — inicializa el backend (NativeVideoWriter + paleta).
 * Retorna 0 en éxito, -1 en error.
 */
int VID_MiSTer_Init(void);

/**
 * VID_MiSTer_Update — copia un frame 8-bit palettizado al framebuffer DDR3.
 *
 * @param src       puntero al inicio del buffer 8-bit de DN3D (vid.buffer)
 * @param rowbytes  stride en bytes de cada línea del buffer fuente
 * @param palette   paleta RGB (768 bytes: R,G,B × 256 entradas)
 */
void VID_MiSTer_Update(const uint8_t *src, int rowbytes, const uint8_t *palette);

/**
 * VID_MiSTer_Shutdown — libera recursos.
 */
void VID_MiSTer_Shutdown(void);

/**
 * VID_MiSTer_SetPalette — reconstruye la tabla de conversión a RGB565.
 * Llámalo cuando DN3D cambie la paleta (gamma, fade, etc.).
 */
void VID_MiSTer_SetPalette(const uint8_t *palette);

#endif /* VID_MISTER_H */
