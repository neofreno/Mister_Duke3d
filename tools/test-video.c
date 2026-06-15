/*
 * test-video.c — herramienta de diagnóstico de framebuffer DDR3 para Mister_duke3d
 *
 * Binario armhf independiente que hace mmap de la región DDR3 de video nativo
 * en 0x3A000000 y escribe un patrón de prueba RGB565 en los buffers 0/1,
 * alternando el control word a ~60 Hz. Sirve para validar el pipeline del
 * core FPGA ANTES de que exista el engine de DUKE3D.
 *
 * Disposición de memoria (coincide con rtl/native_video_reader.sv y
 * src/platform/mister/native_video_writer.h):
 *
 *   0x3A000000 + 0x00000 : control word [31:2]=frame_counter, [0]=active_buf
 *   0x3A000000 + 0x00100 : buffer 0  (320×240×2 = 153.600 bytes = 0x25800)
 *   0x3A000000 + 0x25900 : buffer 1
 *
 * Build:
 *   arm-linux-gnueabihf-gcc -O2 -Wall -static -o test-video tools/test-video.c
 *   (o mediante ./tools/build-armhf.sh test-video)
 *
 * Uso en MiSTer (el core FPGA debe estar ya cargado):
 *   /media/fat/games/DUKE3D/test-video [patrón]
 *       patrón: "bars" (por defecto), "checker", "solid-red",
 *               "solid-green", "solid-blue", "solid-white", "solid-black"
 *   SIGINT / Ctrl-C para parar.
 *
 * Nota: el FPGA sólo lee la DDR3 cuando el bit NATIVE_VID_ACTIVE está activo.
 * Si este programa arranca antes de que el wrapper habilite el video nativo,
 * el FPGA mantendrá la pantalla en negro.
 *
 * Adaptado de sonic-mania-mister/tools/mister-wrapper/test-frame-writer.c
 * Licencia: GPL-2.0
 */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

/* -----------------------------------------------------------------------
 * Constantes de memoria — deben coincidir con native_video_writer.h
 * --------------------------------------------------------------------- */
#define DDR_PHYS_BASE     0x3A000000u
#define DDR_REGION_SIZE   0x00060000u   /* 384 KB: dos buffers 320x240 + ctrl */

#define FRAME_WIDTH       320
#define FRAME_HEIGHT      240
#define FRAME_BYTES       (FRAME_WIDTH * FRAME_HEIGHT * 2u)  /* 153.600 = 0x25800 */

#define CTRL_OFFSET       0x00000000u
#define BUF0_OFFSET       0x00000100u
#define BUF1_OFFSET       0x00025900u

static volatile sig_atomic_t g_stop = 0;

static void handle_sig(int sig)
{
    (void)sig;
    g_stop = 1;
}

/* -----------------------------------------------------------------------
 * Helpers RGB565: bit 15..11=R(5), 10..5=G(6), 4..0=B(5)
 * --------------------------------------------------------------------- */
static inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((uint16_t)(r >> 3) << 11) |
                      ((uint16_t)(g >> 2) << 5)  |
                      ((uint16_t)(b >> 3)));
}

/* -----------------------------------------------------------------------
 * Patrones de relleno
 * --------------------------------------------------------------------- */

/* 8 barras de color NTSC estándar */
static void fill_color_bars(uint16_t *frame)
{
    static const uint8_t bars[8][3] = {
        {255, 255, 255},  /* blanco   */
        {255, 255,   0},  /* amarillo */
        {  0, 255, 255},  /* cian     */
        {  0, 255,   0},  /* verde    */
        {255,   0, 255},  /* magenta  */
        {255,   0,   0},  /* rojo     */
        {  0,   0, 255},  /* azul     */
        {  0,   0,   0},  /* negro    */
    };
    for (int y = 0; y < FRAME_HEIGHT; y++) {
        for (int x = 0; x < FRAME_WIDTH; x++) {
            int bar = (x * 8) / FRAME_WIDTH;
            frame[y * FRAME_WIDTH + x] =
                rgb565(bars[bar][0], bars[bar][1], bars[bar][2]);
        }
    }
}

/* Tablero de ajedrez 16×16 con fase animada */
static void fill_checker(uint16_t *frame, int phase)
{
    for (int y = 0; y < FRAME_HEIGHT; y++) {
        for (int x = 0; x < FRAME_WIDTH; x++) {
            int cell = (((x + phase) / 16) + (y / 16)) & 1;
            frame[y * FRAME_WIDTH + x] =
                cell ? rgb565(200, 200, 200) : rgb565(40, 40, 40);
        }
    }
}

/* Relleno sólido */
static void fill_solid(uint16_t *frame, uint8_t r, uint8_t g, uint8_t b)
{
    uint16_t px = rgb565(r, g, b);
    for (int i = 0; i < FRAME_WIDTH * FRAME_HEIGHT; i++)
        frame[i] = px;
}

/* -----------------------------------------------------------------------
 * main
 * --------------------------------------------------------------------- */
int main(int argc, char *argv[])
{
    const char *pattern = (argc > 1) ? argv[1] : "bars";

    signal(SIGINT,  handle_sig);
    signal(SIGTERM, handle_sig);

    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) {
        fprintf(stderr, "open(/dev/mem) falló: %s\n", strerror(errno));
        return 1;
    }

    void *ddr = mmap(NULL, DDR_REGION_SIZE,
                     PROT_READ | PROT_WRITE, MAP_SHARED,
                     fd, (off_t)DDR_PHYS_BASE);
    if (ddr == MAP_FAILED) {
        fprintf(stderr, "mmap(0x%x, 0x%x) falló: %s\n",
                DDR_PHYS_BASE, DDR_REGION_SIZE, strerror(errno));
        close(fd);
        return 1;
    }

    volatile uint32_t *ctrl = (volatile uint32_t *)((uint8_t *)ddr + CTRL_OFFSET);
    uint16_t          *buf0 = (uint16_t          *)((uint8_t *)ddr + BUF0_OFFSET);
    uint16_t          *buf1 = (uint16_t          *)((uint8_t *)ddr + BUF1_OFFSET);

    /* Limpiar ambos buffers para no mostrar basura antes del primer frame */
    memset(buf0, 0, FRAME_BYTES);
    memset(buf1, 0, FRAME_BYTES);

    uint32_t frame_counter = 1;
    int      active        = 0;   /* 0=buf0 activo, 1=buf1 activo */
    int      phase         = 0;

    fprintf(stderr,
            "test-video: patrón=%s  320×240 RGB565  región=0x%08x..0x%08x\n",
            pattern, DDR_PHYS_BASE, DDR_PHYS_BASE + DDR_REGION_SIZE);
    fprintf(stderr, "Pulsa Ctrl-C para parar.\n");

    while (!g_stop) {
        uint16_t *target = active ? buf1 : buf0;

        if      (!strcmp(pattern, "bars"))        fill_color_bars(target);
        else if (!strcmp(pattern, "checker"))     fill_checker(target, phase);
        else if (!strcmp(pattern, "solid-red"))   fill_solid(target, 255,   0,   0);
        else if (!strcmp(pattern, "solid-green")) fill_solid(target,   0, 255,   0);
        else if (!strcmp(pattern, "solid-blue"))  fill_solid(target,   0,   0, 255);
        else if (!strcmp(pattern, "solid-white")) fill_solid(target, 255, 255, 255);
        else if (!strcmp(pattern, "solid-black")) fill_solid(target,   0,   0,   0);
        else                                      fill_color_bars(target);

        /* Barrera de memoria: los datos de pixel deben llegar a DDR3 antes
         * de actualizar el control word. Con MAP_SHARED /dev/mem en ARM
         * el acceso es strongly ordered, pero la barrera del compilador es
         * necesaria para evitar reordenaciones. */
        __sync_synchronize();

        /* Publicar frame:
         *   ctrl[31:2] = frame_counter (incrementa cada frame → el FPGA
         *                detecta cuando hay un nuevo frame disponible)
         *   ctrl[0]    = active_buf   (0=buf0, 1=buf1)
         */
        *ctrl = (frame_counter << 2) | (uint32_t)(active & 1);

        frame_counter++;
        active ^= 1;
        phase  += 2;

        /* ~60 Hz (16,7 ms). El FPGA tiene su propio timing; esto sólo
         * mantiene la animación visible. */
        struct timespec ts = { 0, 16666666L };
        nanosleep(&ts, NULL);
    }

    fprintf(stderr, "test-video: parado (frame_counter=%u)\n", frame_counter);

    munmap(ddr, DDR_REGION_SIZE);
    close(fd);
    return 0;
}

