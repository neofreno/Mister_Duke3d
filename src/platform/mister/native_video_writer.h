/*
 * native_video_writer.h — escritor de framebuffer DDR3 para Mister_duke3d
 *
 * Abre /dev/mem, mapea la región DDR3 reservada para el framebuffer y
 * proporciona doble buffer con conmutación sincronizada con vblank.
 *
 * Mapa de memoria (base 0x3A000000):
 *   +0x00000  CTRL      — active_buf, frame_counter  (ARM → FPGA)
 *   +0x00040  FEEDBACK  — displayed_buf, vblank_cnt  (FPGA → ARM)
 *   +0x00100  BUF0      — 320×240 × 2 bytes RGB565
 *   +0x25900  BUF1      — 320×240 × 2 bytes RGB565
 *
 * Licencia: GPL-2.0
 */

#ifndef NATIVE_VIDEO_WRITER_H
#define NATIVE_VIDEO_WRITER_H

#include <stdint.h>

/* -----------------------------------------------------------------------
 * Constantes de configuración
 * --------------------------------------------------------------------- */
#define NVW_DDR3_BASE       0x3A000000UL
#define NVW_CTRL_OFFSET     0x00000UL
#define NVW_FEEDBACK_OFFSET 0x00040UL
#define NVW_BUF0_OFFSET     0x00100UL
#define NVW_BUF1_OFFSET     0x25900UL   /* BUF0_OFFSET + 320*240*2 = 0x25800, +0x100 alineado */

#define NVW_FB_WIDTH        320
#define NVW_FB_HEIGHT       240
#define NVW_FB_STRIDE       (NVW_FB_WIDTH * 2)              /* bytes por línea */
#define NVW_FB_SIZE         (NVW_FB_WIDTH * NVW_FB_HEIGHT * 2) /* bytes totales */

/* Región total de DDR3 a mapear (CTRL + FEEDBACK + 2 × FB) */
#define NVW_REGION_SIZE     (NVW_BUF1_OFFSET + NVW_FB_SIZE + 0x100)

/* -----------------------------------------------------------------------
 * Formato del registro CTRL en DDR3 (debe coincidir con el RTL)
 *
 * El RTL (native_video_reader.sv) lee un único qword de 64 bits en
 * CTRL_ADDR y usa sólo los 32 bits bajos (ddr_dout[31:0]) así:
 *   bits [31:2]  — frame_counter (30 bits, incrementado en cada frame)
 *   bit  [0]    — active_buf    (0 = FPGA lee BUF0, 1 = FPGA lee BUF1)
 *
 * INCORRECTO:  escribir active_buf y frame_counter como dos uint32_t
 *              separados (bits[31:2] quedarían siempre a 0 — nunca se
 *              detectaría un nuevo frame en la FSM de la FPGA).
 * --------------------------------------------------------------------- */
#define NVW_CTRL_PACK(fc, buf) \
    (((uint32_t)(fc) << 2) | ((uint32_t)(buf) & 1u))

/* Registro de feedback (bytes 0x40..0x7F): la FPGA NO escribe aquí en
 * la implementación actual — reservado para futuras versiones del RTL.
 * El campo vblank_count permanece siempre 0; nvw_end_frame(wait_vblank=0)
 * debe usarse hasta que el RTL implemente la escritura de feedback. */
typedef struct {
    volatile uint32_t vblank_count;  /* siempre 0 — FPGA no escribe aquí todavía */
    uint8_t           _pad[60];
} nvw_feedback_t;

/* -----------------------------------------------------------------------
 * API pública
 * --------------------------------------------------------------------- */

/**
 * nvw_init — inicializa el escritor y mapea DDR3.
 * Retorna 0 en éxito, -1 en error (revisa errno).
 */
int nvw_init(void);

/**
 * nvw_shutdown — desmapea DDR3 y libera recursos.
 */
void nvw_shutdown(void);

/**
 * nvw_begin_frame — devuelve puntero al buffer en el que debe escribir el ARM.
 * El puntero NO está alineado al área activa del render; el llamador es
 * responsable de calcular el offset de letterbox.
 */
uint16_t *nvw_begin_frame(void);

/**
 * nvw_end_frame — conmuta el buffer activo y notifica a la FPGA.
 * Opcionalmente espera a que la FPGA haya consumido el frame anterior
 * (comportamiento controlado por wait_vblank).
 */
void nvw_end_frame(int wait_vblank);

/**
 * nvw_get_frame_counter — devuelve el contador de frames escritos.
 */
uint32_t nvw_get_frame_counter(void);

#endif /* NATIVE_VIDEO_WRITER_H */
