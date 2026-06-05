/*
 * native_video_writer.c — implementación del escritor de framebuffer DDR3
 *
 * Licencia: GPL-2.0
 */

#include "native_video_writer.h"

#include <stdio.h>
#include <stdlib.h>
#include <sched.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <time.h>

/* -----------------------------------------------------------------------
 * Estado interno
 * --------------------------------------------------------------------- */
static int              g_devmem_fd  = -1;
static void            *g_mmap_base  = MAP_FAILED;
static volatile uint32_t *g_ctrl_reg = NULL; /* registro CTRL: (frame_cnt<<2)|active_buf */
static nvw_feedback_t  *g_feedback   = NULL;
static uint16_t        *g_buf[2]     = { NULL, NULL };
static uint32_t         g_write_buf  = 0;    /* índice del buffer de escritura actual */
static uint32_t         g_frame_cnt  = 0;

/* -----------------------------------------------------------------------
 * nvw_init
 * --------------------------------------------------------------------- */
int nvw_init(void)
{
    g_devmem_fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (g_devmem_fd < 0) {
        perror("nvw_init: open /dev/mem");
        return -1;
    }

    g_mmap_base = mmap(NULL,
                       NVW_REGION_SIZE,
                       PROT_READ | PROT_WRITE,
                       MAP_SHARED,
                       g_devmem_fd,
                       (off_t)NVW_DDR3_BASE);

    if (g_mmap_base == MAP_FAILED) {
        perror("nvw_init: mmap");
        close(g_devmem_fd);
        g_devmem_fd = -1;
        return -1;
    }

    /* Punteros a las regiones mapeadas */
    uint8_t *base  = (uint8_t *)g_mmap_base;
    g_ctrl_reg     = (volatile uint32_t *)(base + NVW_CTRL_OFFSET);
    g_feedback     = (nvw_feedback_t    *)(base + NVW_FEEDBACK_OFFSET);
    g_buf[0]       = (uint16_t          *)(base + NVW_BUF0_OFFSET);
    g_buf[1]       = (uint16_t          *)(base + NVW_BUF1_OFFSET);

    /* Estado inicial: ARM escribe en BUF0, FPGA escanea BUF1.
     * El RTL espera bits[31:2]=frame_counter, bit[0]=active_buf en un
     * único registro de 32 bits (NVW_CTRL_PACK). */
    g_write_buf = 0;
    g_frame_cnt = 0;
    *g_ctrl_reg = NVW_CTRL_PACK(0, 1); /* frame_cnt=0, active_buf=1 (FPGA←BUF1) */

    /* Limpiar ambos buffers a negro */
    memset(g_buf[0], 0, NVW_FB_SIZE);
    memset(g_buf[1], 0, NVW_FB_SIZE);

    fprintf(stderr, "[NVW] Framebuffer DDR3 mapeado en 0x%08lX, tamaño 0x%lX\n",
            (unsigned long)NVW_DDR3_BASE, (unsigned long)NVW_REGION_SIZE);
    return 0;
}

/* -----------------------------------------------------------------------
 * nvw_shutdown
 * --------------------------------------------------------------------- */
void nvw_shutdown(void)
{
    if (g_mmap_base != MAP_FAILED) {
        munmap(g_mmap_base, NVW_REGION_SIZE);
        g_mmap_base = MAP_FAILED;
    }
    if (g_devmem_fd >= 0) {
        close(g_devmem_fd);
        g_devmem_fd = -1;
    }
    g_ctrl_reg = NULL;
    g_feedback = NULL;
    g_buf[0]   = NULL;
    g_buf[1]   = NULL;
}

/* -----------------------------------------------------------------------
 * nvw_begin_frame
 * Devuelve el buffer de escritura (el que NO está siendo escaneado).
 * --------------------------------------------------------------------- */
uint16_t *nvw_begin_frame(void)
{
    /* Desempaquetar active_buf del registro CTRL (bit 0) para saber
     * qué buffer está mostrando la FPGA; el ARM escribe en el opuesto. */
    uint32_t cur_active = *g_ctrl_reg & 1u;
    g_write_buf = 1u - cur_active;
    return g_buf[g_write_buf];
}

/* -----------------------------------------------------------------------
 * nvw_end_frame
 * Conmuta el buffer activo y actualiza el frame counter.
 * Si wait_vblank != 0, espera hasta que la FPGA haya incrementado su
 * vblank_count (indicando que empezó a leer el nuevo buffer).
 * --------------------------------------------------------------------- */
void nvw_end_frame(int wait_vblank)
{
    g_frame_cnt++;

    /* Barrera de memoria: todos los writes al framebuffer deben ser visibles
     * antes de actualizar el registro CTRL (el RTL lo lee al inicio de cada
     * vblank para decidir qué buffer escanear). */
    __sync_synchronize();

    /* Escribir el CTRL empaquetado: bits[31:2]=frame_counter, bit[0]=active_buf.
     * La FPGA detecta frame nuevo comparando ctrl_word[31:2] con el valor
     * previo — AMBOS campos deben ir en la misma palabra de 32 bits. */
    *g_ctrl_reg = NVW_CTRL_PACK(g_frame_cnt, g_write_buf);

    if (wait_vblank) {
        /* Espera hasta que la FPGA incremente vblank_count o timeout ~33 ms */
        uint32_t old_vblank = g_feedback->vblank_count;
        struct timespec ts_deadline;
        clock_gettime(CLOCK_MONOTONIC, &ts_deadline);
        ts_deadline.tv_nsec += 33 * 1000000L; /* 33 ms */
        if (ts_deadline.tv_nsec >= 1000000000L) {
            ts_deadline.tv_sec++;
            ts_deadline.tv_nsec -= 1000000000L;
        }

        while (g_feedback->vblank_count == old_vblank) {
            struct timespec now;
            clock_gettime(CLOCK_MONOTONIC, &now);
            if (now.tv_sec > ts_deadline.tv_sec ||
                (now.tv_sec == ts_deadline.tv_sec &&
                 now.tv_nsec >= ts_deadline.tv_nsec)) {
                break; /* timeout: no bloquear el engine */
            }
            /* yield para no quemar CPU en el busy-wait */
            sched_yield();
        }
    }
}

/* -----------------------------------------------------------------------
 * nvw_get_frame_counter
 * --------------------------------------------------------------------- */
uint32_t nvw_get_frame_counter(void)
{
    return g_frame_cnt;
}
