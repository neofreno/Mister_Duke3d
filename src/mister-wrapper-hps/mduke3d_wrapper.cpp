/*
 * mduke3d_wrapper.cpp — Mister_duke3d HPS wrapper (v2)
 *
 * Derivado conceptualmente de sonicmania_wrapper.cpp (kimchiman52/sonic-mania-mister).
 *
 * Responsabilidades (v2 — todas las prioridades implementadas):
 *   1.  CPU affinity: wrapper fijado a CPU 1 (sched_setaffinity), engine corre en CPU 0.
 *   2.  Loop OSD no-bloqueante: waitpid(WNOHANG) + 1 ms sleep durante el juego.
 *   3.  Validación del core FPGA: comprueba el RBF via sysfs; asume ya cargado por OSD.
 *   4.  Escalado de reloj ARM: sysfs cpufreq → max al arrancar, restaura al salir.
 *   5.  SHM joystick bridge: crea /dev/shm/duke3d-mister-joy; polling evdev en el loop.
 *   6.  Variables de entorno DN3D_*: env vars completas para el engine.
 *   7.  Loop de reinicio (restart loop): soporte SIGUSR1 para reiniciar el engine.
 *   8.  Manejo de señales mejorado: forward al hijo + SIGUSR1 restart.
 *
 * NOTA FASE 2 (pendiente): OSD rendering completo (HandleUI/OsdUpdate via SPI,
 * user_io_status_get para CONF_STR, video_init) requiere integrar el upstream
 * Main_MiSTer (fpga_io.cpp, user_io.cpp, osd.cpp, video.cpp, menu.cpp, etc.)
 * con el patrón descrito en sonic_mania_ref/vendor/Main_MiSTer.UPSTREAM.md.
 *
 * Convención de invocación (igual que MiSTer_SonicMania):
 *   Mister_duke3d [<DN3D.rbf>]
 *   argv[1] = ruta al RBF (opcional; fallback a kRBFPathDefault).
 *
 * Licencia: GPL-2.0
 */

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sched.h>
#include <signal.h>
#include <time.h>
#include <stdarg.h>
#include <linux/input.h>

#ifdef MISTER_DUKE3D_FULL_WRAPPER
#include "fpga_io.h"
#include "frame_timer.h"
#include "input.h"
#include "menu.h"
#include "offload.h"
#include "osd.h"
#include "support/arcade/mra_loader.h"
#include "user_io.h"

// Provided by input.cpp; returns the current digital mask for player index.
uint32_t build_joy_mask(int player);
#endif

extern char **environ;  /* declarado en <unistd.h>; explícito para execve */

/* -----------------------------------------------------------------------
 * Rutas de instalación en MiSTer
 * --------------------------------------------------------------------- */
static const char *kGamesDir       = "/media/fat/games/DUKE3D";
static const char *kGamesPathArg   = "-j/media/fat/games/DUKE3D";
static const char *kGroupFilePath  = "/media/fat/games/DUKE3D/duke3d.grp";
static const char *kEnginePath     = "/media/fat/games/DUKE3D/bin/duke3d-mister";
static const char *kCfgPath        = "/media/fat/games/DUKE3D/duke3d.cfg";
static const char *kRBFPathDefault = "/media/fat/_Other/DUKE3D.rbf";
static const char *kLogDir         = "/media/fat/games/DUKE3D/logs";
static const char *kWrapperLogPath = "/media/fat/games/DUKE3D/logs/osd-wrapper.log";
static const char *kLastRunPath    = "/media/fat/games/DUKE3D/logs/last-run.log";
static const char *kJoyShmPath     = "/dev/shm/duke3d-mister-joy";
static const useconds_t kCoreSettleDelayUsec = 2 * 1000 * 1000;

/* -----------------------------------------------------------------------
 * CPU governor / cpufreq
 * En DE10-Nano cpu0 y cpu1 comparten dominio de frecuencia.
 * --------------------------------------------------------------------- */
static const char *kCpufreqMaxNode = "/sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq";
static const char *kCpufreqGovNode = "/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor";
static const char *kCpufreqMaxKHz  = "1000000";  /* 1 GHz — límite seguro DE10-Nano */

/* -----------------------------------------------------------------------
 * Joystick SHM layout
 * Compatible con el patrón mister_joy_shm.h de Main_MiSTer.
 * --------------------------------------------------------------------- */
#define DN3D_JOY_SHM_MAGIC    0x514B414Bu   /* "QKAK" */
#define DN3D_JOY_SHM_VERSION  1u
#define DN3D_JOY_MAX_PLAYERS  2

/* Bits de botón (compatibles con input.h SYS_BTN_* de Main_MiSTer) */
enum {
    QJOY_RIGHT   = (1u <<  0),
    QJOY_LEFT    = (1u <<  1),
    QJOY_DOWN    = (1u <<  2),
    QJOY_UP      = (1u <<  3),
    QJOY_A       = (1u <<  4),
    QJOY_B       = (1u <<  5),
    QJOY_X       = (1u <<  6),
    QJOY_Y       = (1u <<  7),
    QJOY_L       = (1u <<  8),
    QJOY_R       = (1u <<  9),
    QJOY_SELECT  = (1u << 10),
    QJOY_START   = (1u << 11),
};

struct DN3DJoyShm {
    uint32_t magic;
    uint32_t version;
    uint32_t joy_mask[DN3D_JOY_MAX_PLAYERS];
    int8_t   left_stick_x[DN3D_JOY_MAX_PLAYERS];
    int8_t   left_stick_y[DN3D_JOY_MAX_PLAYERS];
    int8_t   right_stick_x[DN3D_JOY_MAX_PLAYERS];
    int8_t   right_stick_y[DN3D_JOY_MAX_PLAYERS];
};

/* -----------------------------------------------------------------------
 * Estado global del wrapper
 * --------------------------------------------------------------------- */
static FILE                  *g_log          = nullptr;
static volatile sig_atomic_t  g_child_pid    = -1;
static volatile sig_atomic_t  g_restart_flag = 0;
static volatile sig_atomic_t  g_exit_signal  = 0;
static DN3DJoyShm           *g_joy_shm      = nullptr;
static char                   g_cpu_max_orig[32] = {};

#ifdef MISTER_DUKE3D_FULL_WRAPPER
static bool                   g_full_ui_ready = false;
static uint32_t               g_restart_status_prev = 0;

enum {
    DN3D_OSD_OPT_MUSIC_OFF      = 10,
    DN3D_OSD_TRIGGER_RESTART    = 22,
};
#endif

/* -----------------------------------------------------------------------
 * Logging
 * --------------------------------------------------------------------- */
static void log_open(void)
{
    mkdir(kLogDir, 0755);
    g_log = fopen(kWrapperLogPath, "w");
    if (!g_log) g_log = stderr;
    if (g_log != stderr) setvbuf(g_log, nullptr, _IOLBF, 0);
}

static void log_msg(const char *level, const char *fmt, ...)
{
    if (!g_log) return;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    time_t now = time(nullptr);
    struct tm *t = localtime(&now);
    char ts[32];
    strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", t);

    fprintf(g_log, "[%s] [%s] %s\n", ts, level, buf);
}

#define LOG_INFO(...)  log_msg("INFO ", __VA_ARGS__)
#define LOG_WARN(...)  log_msg("WARN ", __VA_ARGS__)
#define LOG_ERROR(...) log_msg("ERROR", __VA_ARGS__)

/* -----------------------------------------------------------------------
 * Manejo de señales
 * --------------------------------------------------------------------- */
static void sig_forward(int sig)
{
    g_exit_signal = sig;
    pid_t child = (pid_t)g_child_pid;
    if (child > 0) kill(child, SIGTERM);
}

static void sig_restart(int /*sig*/)
{
    g_restart_flag = 1;
    pid_t child = (pid_t)g_child_pid;
    if (child > 0) kill(child, SIGTERM);
}

static void install_signal_handlers(void)
{
    struct sigaction act = {};
    sigemptyset(&act.sa_mask);

    act.sa_handler = sig_forward;
    sigaction(SIGINT,  &act, nullptr);
    sigaction(SIGHUP,  &act, nullptr);
    sigaction(SIGTERM, &act, nullptr);

    act.sa_handler = sig_restart;
    sigaction(SIGUSR1, &act, nullptr);

    act.sa_handler = SIG_IGN;
    sigaction(SIGUSR2, &act, nullptr);
    sigaction(SIGPIPE, &act, nullptr);
}

/* -----------------------------------------------------------------------
 * Escalado de reloj ARM (sysfs cpufreq)
 * --------------------------------------------------------------------- */
static void cpufreq_read_max(char *buf, size_t sz)
{
    buf[0] = '\0';
    int fd = open(kCpufreqMaxNode, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    ssize_t n = read(fd, buf, sz - 1);
    close(fd);
    if (n > 0) {
        buf[n] = '\0';
        char *nl = strchr(buf, '\n');
        if (nl) *nl = '\0';
    }
}

static void cpufreq_write(const char *node, const char *value)
{
    int fd = open(node, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return;
    (void)write(fd, value, strlen(value));
    close(fd);
}

static void arm_clock_scale_up(void)
{
    cpufreq_read_max(g_cpu_max_orig, sizeof(g_cpu_max_orig));
    cpufreq_write(kCpufreqGovNode, "performance");
    cpufreq_write(kCpufreqMaxNode, kCpufreqMaxKHz);
    if (g_cpu_max_orig[0])
        LOG_INFO("arm_clock: prev=%s KHz → max=%s KHz", g_cpu_max_orig, kCpufreqMaxKHz);
    else
        LOG_WARN("arm_clock: cpufreq sysfs no accesible");
}

static void arm_clock_restore(void)
{
    if (!g_cpu_max_orig[0]) return;
    cpufreq_write(kCpufreqGovNode, "ondemand");
    cpufreq_write(kCpufreqMaxNode, g_cpu_max_orig);
    LOG_INFO("arm_clock: restaurado a %s KHz", g_cpu_max_orig);
}

/* -----------------------------------------------------------------------
 * Joystick SHM — creación
 * --------------------------------------------------------------------- */
static void joy_shm_create(void)
{
    int fd = open(kJoyShmPath, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        LOG_WARN("joy_shm: no se pudo crear %s: %s", kJoyShmPath, strerror(errno));
        return;
    }
    if (ftruncate(fd, sizeof(DN3DJoyShm)) < 0) {
        LOG_WARN("joy_shm: ftruncate falló: %s", strerror(errno));
        close(fd);
        return;
    }
    g_joy_shm = (DN3DJoyShm *)mmap(nullptr, sizeof(DN3DJoyShm),
                                     PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (g_joy_shm == MAP_FAILED) {
        g_joy_shm = nullptr;
        LOG_WARN("joy_shm: mmap falló: %s", strerror(errno));
        return;
    }
    memset(g_joy_shm, 0, sizeof(DN3DJoyShm));
    g_joy_shm->magic   = DN3D_JOY_SHM_MAGIC;
    g_joy_shm->version = DN3D_JOY_SHM_VERSION;
    LOG_INFO("joy_shm: creado en %s", kJoyShmPath);
}

static void joy_shm_destroy(void)
{
    if (g_joy_shm) {
        munmap(g_joy_shm, sizeof(DN3DJoyShm));
        g_joy_shm = nullptr;
    }
    unlink(kJoyShmPath);
}

#ifdef MISTER_DUKE3D_FULL_WRAPPER
static void full_wrapper_prepare_transition(void)
{
    pid_t child = (pid_t)g_child_pid;
    if (child <= 0)
        return;

    /*
     * Keep this hook non-blocking. Waiting/reaping here can race with the
     * main wait loop and leave the wrapper stuck after an OSD transition.
     */
    LOG_INFO("transition: solicitando parada de child_pid=%d", (int)child);
    kill(child, SIGTERM);

    // During core transitions/reboot we must not leave the engine running.
    usleep(20000);
    kill(child, SIGKILL);
}

static bool full_wrapper_runtime_init(const char *rbf_path)
{
    if (fpga_io_init() < 0) {
        LOG_ERROR("full_wrapper: fpga_io_init() falló");
        return false;
    }

    offload_start();
    user_io_init(rbf_path, nullptr);
    user_io_name_override("duke3d", 0);
    user_io_read_core_name();
    OsdCoreNameSet(user_io_get_core_name());

    mgl_get()->done = 1;
    user_io_send_buttons(1);
    fpga_set_transition_hook(full_wrapper_prepare_transition);
    g_full_ui_ready = true;
    LOG_INFO("full_wrapper: runtime Main_MiSTer inicializado");
    return true;
}

static void full_wrapper_runtime_shutdown(void)
{
    if (!g_full_ui_ready) return;
    fpga_set_transition_hook(nullptr);
    offload_stop();
    g_full_ui_ready = false;
}

static void full_wrapper_service_ui(void)
{
    if (!g_full_ui_ready) return;

    if (!is_fpga_ready(1)) {
        fpga_wait_to_reset();
        return;
    }

    user_io_poll();
    frame_timer();
    input_poll(0);

    HandleUI();
    OsdUpdate();

    uint32_t triggers = user_io_status_trigger_take();
    if (triggers & (1u << DN3D_OSD_TRIGGER_RESTART)) {
        LOG_INFO("osd: restart engine solicitado");
        g_restart_flag = 1;
        pid_t child = (pid_t)g_child_pid;
        if (child > 0) kill(child, SIGTERM);
    }

    // Fallback: if the T trigger pulse is missed, detect rising edge on status bit.
    uint32_t restart_status = user_io_status_get("[22]") & 1u;
    if (restart_status && !g_restart_status_prev) {
        LOG_INFO("osd: restart engine solicitado (status edge)");
        g_restart_flag = 1;
        pid_t child = (pid_t)g_child_pid;
        if (child > 0) kill(child, SIGTERM);
    }
    g_restart_status_prev = restart_status;
}
#endif

/* -----------------------------------------------------------------------
 * Polling evdev ligero para joystick SHM
 * Abre hasta DN3D_JOY_MAX_PLAYERS gamepads desde /dev/input/eventN.
 * --------------------------------------------------------------------- */
#define MAX_JOY_DEVS DN3D_JOY_MAX_PLAYERS

static int  g_joy_fds[MAX_JOY_DEVS]          = { -1, -1 };
static char g_joy_devpaths[MAX_JOY_DEVS][64] = {};
static uint32_t g_joy_raw_mask[MAX_JOY_DEVS] = {};
static int8_t g_joy_raw_lx[MAX_JOY_DEVS] = {};
static int8_t g_joy_raw_ly[MAX_JOY_DEVS] = {};
static int8_t g_joy_raw_rx[MAX_JOY_DEVS] = {};
static int8_t g_joy_raw_ry[MAX_JOY_DEVS] = {};

static bool input_bit_is_set(const uint8_t *bits, int code)
{
    return (bits[code / 8] >> (code % 8)) & 1;
}

static int joy_try_open(const char *path)
{
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;

    uint8_t evbits[EV_MAX / 8 + 1] = {};
    if (ioctl(fd, EVIOCGBIT(0, sizeof(evbits)), evbits) < 0) {
        close(fd); return -1;
    }

    if (!input_bit_is_set(evbits, EV_KEY)) {
        close(fd);
        return -1;
    }

    uint8_t keybits[KEY_MAX / 8 + 1] = {};
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keybits)), keybits) < 0) {
        close(fd); return -1;
    }

    uint8_t absbits[ABS_MAX / 8 + 1] = {};
    if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(absbits)), absbits) < 0) {
        memset(absbits, 0, sizeof(absbits));
    }

    bool has_face_button =
        input_bit_is_set(keybits, BTN_GAMEPAD) ||
        input_bit_is_set(keybits, BTN_SOUTH) ||
        input_bit_is_set(keybits, BTN_EAST) ||
        input_bit_is_set(keybits, BTN_NORTH) ||
        input_bit_is_set(keybits, BTN_WEST) ||
        input_bit_is_set(keybits, BTN_A) ||
        input_bit_is_set(keybits, BTN_B) ||
        input_bit_is_set(keybits, BTN_X) ||
        input_bit_is_set(keybits, BTN_Y);

    bool has_dpad =
        input_bit_is_set(keybits, BTN_DPAD_UP) ||
        input_bit_is_set(keybits, BTN_DPAD_DOWN) ||
        input_bit_is_set(keybits, BTN_DPAD_LEFT) ||
        input_bit_is_set(keybits, BTN_DPAD_RIGHT) ||
        input_bit_is_set(absbits, ABS_HAT0X) ||
        input_bit_is_set(absbits, ABS_HAT0Y);

    if (!has_face_button && !has_dpad) {
        LOG_INFO("joy: ignorando %s (sin firma de gamepad)", path);
        close(fd);
        return -1;
    }

    return fd;
}

static void joy_scan_devices(void)
{
    for (int i = 0; i < MAX_JOY_DEVS; i++) {
        if (g_joy_fds[i] >= 0) { close(g_joy_fds[i]); g_joy_fds[i] = -1; }
        g_joy_devpaths[i][0] = '\0';
    }
    DIR *dir = opendir("/dev/input");
    if (!dir) return;
    int found = 0;
    struct dirent *de;
    while ((de = readdir(dir)) && found < MAX_JOY_DEVS) {
        if (strncmp(de->d_name, "event", 5) != 0) continue;
        char path[64];
        snprintf(path, sizeof(path), "/dev/input/%s", de->d_name);
        int fd = joy_try_open(path);
        if (fd < 0) continue;
        g_joy_fds[found] = fd;
        snprintf(g_joy_devpaths[found], 64, "%s", path);
        LOG_INFO("joy: player%d → %s", found, path);
        found++;
    }
    closedir(dir);
}

static uint32_t evkey_to_joymask(uint16_t code)
{
    switch (code) {
        case BTN_SOUTH:     return QJOY_A;
        case BTN_EAST:      return QJOY_B;
        case BTN_NORTH:     return QJOY_Y;
        case BTN_WEST:      return QJOY_X;
        case BTN_TL:        return QJOY_L;
        case BTN_TR:        return QJOY_R;
        case BTN_SELECT:    return QJOY_SELECT;
        case BTN_START:     return QJOY_START;
        case BTN_DPAD_UP:   return QJOY_UP;
        case BTN_DPAD_DOWN: return QJOY_DOWN;
        case BTN_DPAD_LEFT: return QJOY_LEFT;
        case BTN_DPAD_RIGHT:return QJOY_RIGHT;
        default:            return 0;
    }
}

static int8_t evabs_to_i8(int value)
{
    /* Common evdev ranges: 0..255, 0..65535, or -32768..32767. */
    if (value >= 0 && value <= 255) {
        return (int8_t)(value - 128);
    }
    if (value >= 0 && value <= 65535) {
        int scaled = (value * 255) / 65535;
        return (int8_t)(scaled - 128);
    }
    if (value < -32768) value = -32768;
    if (value > 32767) value = 32767;
    return (int8_t)(value / 256);
}

static void joy_poll(void)
{
    if (!g_joy_shm) return;
    for (int p = 0; p < MAX_JOY_DEVS; p++) {
        int fd = g_joy_fds[p];
        if (fd < 0) continue;
        struct input_event ev;
        while (read(fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
            if (ev.type == EV_KEY) {
                uint32_t bit = evkey_to_joymask(ev.code);
                if (bit) {
                    if (ev.value) g_joy_raw_mask[p] |= bit;
                    else          g_joy_raw_mask[p] &= ~bit;
                }
            } else if (ev.type == EV_ABS) {
                int8_t norm = evabs_to_i8((int)ev.value);
                if (ev.code == ABS_X)  g_joy_raw_lx[p] = norm;
                if (ev.code == ABS_Y)  g_joy_raw_ly[p] = norm;
                if (ev.code == ABS_RX) g_joy_raw_rx[p] = norm;
                if (ev.code == ABS_RY) g_joy_raw_ry[p] = norm;
                if (ev.code == ABS_Z)  g_joy_raw_rx[p] = norm;
                if (ev.code == ABS_RZ) g_joy_raw_ry[p] = norm;
                if (ev.code == ABS_HAT0X) {
                    g_joy_raw_mask[p] &= ~(QJOY_LEFT | QJOY_RIGHT);
                    if (ev.value < 0) g_joy_raw_mask[p] |= QJOY_LEFT;
                    if (ev.value > 0) g_joy_raw_mask[p] |= QJOY_RIGHT;
                }
                if (ev.code == ABS_HAT0Y) {
                    g_joy_raw_mask[p] &= ~(QJOY_UP | QJOY_DOWN);
                    if (ev.value < 0) g_joy_raw_mask[p] |= QJOY_UP;
                    if (ev.value > 0) g_joy_raw_mask[p] |= QJOY_DOWN;
                }
            }
        }

        g_joy_shm->left_stick_x[p] = g_joy_raw_lx[p];
        g_joy_shm->left_stick_y[p] = g_joy_raw_ly[p];
        g_joy_shm->right_stick_x[p] = g_joy_raw_rx[p];
        g_joy_shm->right_stick_y[p] = g_joy_raw_ry[p];
        g_joy_shm->joy_mask[p] = g_joy_raw_mask[p];

        if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            close(fd);
            g_joy_fds[p] = -1;
            g_joy_raw_mask[p] = 0;
            g_joy_raw_lx[p] = 0;
            g_joy_raw_ly[p] = 0;
            g_joy_raw_rx[p] = 0;
            g_joy_raw_ry[p] = 0;
            g_joy_shm->joy_mask[p] = 0;
        }
    }
}

#ifdef MISTER_DUKE3D_FULL_WRAPPER
static void joy_poll_from_full_wrapper(void)
{
    if (!g_joy_shm) return;

    const uint32_t valid_bits = QJOY_RIGHT | QJOY_LEFT | QJOY_DOWN | QJOY_UP |
                                QJOY_A | QJOY_B | QJOY_X | QJOY_Y |
                                QJOY_L | QJOY_R | QJOY_SELECT | QJOY_START;

    for (int p = 0; p < DN3D_JOY_MAX_PLAYERS; ++p) {
        uint32_t raw_mask = g_joy_raw_mask[p];
        uint32_t mapped_mask = build_joy_mask(p);
        int8_t lx = 0, ly = 0, rx = 0, ry = 0;
        if (input_get_analog_stick(p, 0, &lx, &ly)) {
            if (abs((int)g_joy_raw_lx[p]) > abs((int)lx)) lx = g_joy_raw_lx[p];
            if (abs((int)g_joy_raw_ly[p]) > abs((int)ly)) ly = g_joy_raw_ly[p];
            g_joy_shm->left_stick_x[p] = lx;
            g_joy_shm->left_stick_y[p] = ly;
        }
        if (input_get_analog_stick(p, 1, &rx, &ry)) {
            if (abs((int)g_joy_raw_rx[p]) > abs((int)rx)) rx = g_joy_raw_rx[p];
            if (abs((int)g_joy_raw_ry[p]) > abs((int)ry)) ry = g_joy_raw_ry[p];
            g_joy_shm->right_stick_x[p] = rx;
            g_joy_shm->right_stick_y[p] = ry;
        }

        g_joy_shm->joy_mask[p] = (raw_mask | mapped_mask) & valid_bits;
    }
}
#endif
/* -----------------------------------------------------------------------
 * Comprobaciones previas al lanzamiento
 * --------------------------------------------------------------------- */
static bool check_file_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static bool line_starts_with_key(const char *line, const char *key)
{
    while (*line == ' ' || *line == '\t') line++;
    size_t klen = strlen(key);
    if (strncmp(line, key, klen) != 0) return false;
    char c = line[klen];
    return (c == ' ' || c == '\t' || c == '=' || c == '\r' || c == '\n' || c == '\0');
}

static bool enforce_cfg_native_resolution(void)
{
    FILE *in = fopen(kCfgPath, "r");
    if (!in) {
        in = fopen(kCfgPath, "w");
        if (!in) {
            LOG_WARN("No se pudo crear %s: %s", kCfgPath, strerror(errno));
            return false;
        }
        fprintf(in,
                "[Screen Setup]\n"
                "ScreenWidth = 320\n"
                "ScreenHeight = 200\n"
                "ScreenMode = 1\n"
                "ScreenBPP = 8\n"
                "\n[Setup]\n"
                "ForceSetup = 0\n");
        fclose(in);
        LOG_INFO("cfg: creado %s con resolución nativa 320x200", kCfgPath);
        return true;
    }

    char tmp_path[PATH_MAX];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", kCfgPath);
    FILE *out = fopen(tmp_path, "w");
    if (!out) {
        fclose(in);
        LOG_WARN("No se pudo crear temporal %s: %s", tmp_path, strerror(errno));
        return false;
    }

    bool saw_screen = false, in_screen = false;
    bool saw_setup = false, in_setup = false;
    bool wrote_w = false, wrote_h = false, wrote_mode = false, wrote_bpp = false;
    bool wrote_force = false;

    char line[1024];
    while (fgets(line, sizeof(line), in)) {
        if (line[0] == '[') {
            if (in_screen) {
                if (!wrote_w) fprintf(out, "ScreenWidth = 320\n");
                if (!wrote_h) fprintf(out, "ScreenHeight = 200\n");
                if (!wrote_mode) fprintf(out, "ScreenMode = 1\n");
                if (!wrote_bpp) fprintf(out, "ScreenBPP = 8\n");
                in_screen = false;
            }
            if (in_setup) {
                if (!wrote_force) fprintf(out, "ForceSetup = 0\n");
                in_setup = false;
            }

            if (strncmp(line, "[Screen Setup]", 14) == 0) {
                saw_screen = true;
                in_screen = true;
            } else if (strncmp(line, "[Setup]", 7) == 0) {
                saw_setup = true;
                in_setup = true;
            }

            fputs(line, out);
            continue;
        }

        if (in_screen) {
            if (line_starts_with_key(line, "ScreenWidth")) { fprintf(out, "ScreenWidth = 320\n"); wrote_w = true; continue; }
            if (line_starts_with_key(line, "ScreenHeight")) { fprintf(out, "ScreenHeight = 200\n"); wrote_h = true; continue; }
            if (line_starts_with_key(line, "ScreenMode")) { fprintf(out, "ScreenMode = 1\n"); wrote_mode = true; continue; }
            if (line_starts_with_key(line, "ScreenBPP")) { fprintf(out, "ScreenBPP = 8\n"); wrote_bpp = true; continue; }
        }
        if (in_setup) {
            if (line_starts_with_key(line, "ForceSetup")) { fprintf(out, "ForceSetup = 0\n"); wrote_force = true; continue; }
        }

        fputs(line, out);
    }

    if (in_screen) {
        if (!wrote_w) fprintf(out, "ScreenWidth = 320\n");
        if (!wrote_h) fprintf(out, "ScreenHeight = 200\n");
        if (!wrote_mode) fprintf(out, "ScreenMode = 1\n");
        if (!wrote_bpp) fprintf(out, "ScreenBPP = 8\n");
    }
    if (in_setup) {
        if (!wrote_force) fprintf(out, "ForceSetup = 0\n");
    }
    if (!saw_screen) {
        fprintf(out,
                "\n[Screen Setup]\n"
                "ScreenWidth = 320\n"
                "ScreenHeight = 200\n"
                "ScreenMode = 1\n"
                "ScreenBPP = 8\n");
    }
    if (!saw_setup) {
        fprintf(out,
                "\n[Setup]\n"
                "ForceSetup = 0\n");
    }

    fclose(in);
    fclose(out);

    if (rename(tmp_path, kCfgPath) < 0) {
        LOG_WARN("No se pudo reemplazar %s: %s", kCfgPath, strerror(errno));
        unlink(tmp_path);
        return false;
    }

    LOG_INFO("cfg: forzada resolución 320x200 en %s", kCfgPath);
    return true;
}

static bool validate_environment(const char *rbf_path)
{
    bool ok = true;
    if (!check_file_exists(kGroupFilePath)) {
        LOG_ERROR("No se encuentra duke3d.grp en %s", kGroupFilePath);
        ok = false;
    } else {
        struct stat st; stat(kGroupFilePath, &st);
        LOG_INFO("duke3d.grp encontrado (%ld bytes)", (long)st.st_size);
    }
    if (!check_file_exists(kEnginePath)) {
        LOG_ERROR("No se encuentra el engine en %s", kEnginePath);
        ok = false;
    }
    (void)enforce_cfg_native_resolution();
    if (!check_file_exists(rbf_path))
        LOG_WARN("RBF no encontrado en %s; asumiendo cargado por OSD", rbf_path);
    return ok;
}

/* -----------------------------------------------------------------------
 * Liberación del RESET del core FPGA
 *
 * El OSD Main_MiSTer activa el reset del core (gp_out[31:30]=0b01) antes
 * de hacer execl() del wrapper (en fpga_core_reset(1) dentro de
 * app_restart). El wrapper hereda ese estado con RESET activo, por lo que
 * native_video_timing nunca genera sync hasta que el RESET se libere.
 *
 * Mecanismo (sys_top.v):
 *   resetd  <= gp_out[31:30];
 *   if(resetd==1) reset_req <= 1;              // gp_out[31:30]=01 → assert
 *   if(resetd==2 && resetd2==0) reset_req <= 0; // 00→10 transition → release
 *
 * Para liberar: escribir 0x00000000 y luego 0x80000000 en el registro
 * gp_out (SOCFPGA_MGR_ADDRESS + 0x10 = 0xFF706010).
 *
 * El bit 31 del gp_out también habilita el SPI bus (necesario para que
 * el FPGA acepte transacciones del HPS). Por eso Main_MiSTer siempre
 * mantiene bit31=1 después del release. Nosotros hacemos lo mismo.
 * --------------------------------------------------------------------- */
#define SOCFPGA_MGR_PADDR  0xFF706000u
#define SOCFPGA_MGR_SIZE   0x1000u
#define GPO_OFFSET         0x10u
#define GPO_SPI_EN_BIT     0x80000000u  /* bit31: enables SPI bus */

static void fpga_release_reset(void)
{
    int fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
    if (fd < 0) {
        LOG_WARN("fpga_release_reset: no se pudo abrir /dev/mem: %s", strerror(errno));
        return;
    }

    void *map = mmap(nullptr, SOCFPGA_MGR_SIZE,
                     PROT_READ | PROT_WRITE, MAP_SHARED,
                     fd, (off_t)SOCFPGA_MGR_PADDR);
    close(fd);

    if (map == MAP_FAILED) {
        LOG_WARN("fpga_release_reset: mmap falló: %s", strerror(errno));
        return;
    }

    volatile uint32_t *gpo = (volatile uint32_t *)((uint8_t *)map + GPO_OFFSET);

    /* Lee el valor actual para preservar los bits del bus SPI y otros */
    uint32_t cur = *gpo;

    /* Paso 1: resetd = 0b00 (limpia bits 31 y 30) */
    *gpo = cur & ~0xC0000000u;
    /* Pequeña pausa para que el FPGA vea la transición */
    usleep(1000);

    /* Paso 2: resetd = 0b10 (sólo bit31=1) → reset_req <= 0 en sys_top.v */
    *gpo = (cur & ~0xC0000000u) | GPO_SPI_EN_BIT;

    munmap(map, SOCFPGA_MGR_SIZE);
    LOG_INFO("fpga_release_reset: RESET liberado (gpo: 0x%08X → 0x%08X → 0x%08X)",
             cur,
             cur & ~0xC0000000u,
             (cur & ~0xC0000000u) | GPO_SPI_EN_BIT);
}

/* -----------------------------------------------------------------------
 * Limpieza del framebuffer DDR3 antes de que el engine arranque.
 *
 * Al recargar el core FPGA, la DDR3 retiene el último frame de la sesión
 * anterior (o el patrón de test-video). El native_video_reader lee ese
 * contenido durante los ~20 s de arranque del wrapper, mostrando al usuario
 * una imagen "congelada" que parece un cuelgue.
 *
 * Solución: escribir CTRL=0 a la dirección base del framebuffer justo
 * después de liberar el RESET. Con frame_counter=0 == prev_frame_counter=0
 * (coinciden en reset), la FPGA entra en stall y mantiene la pantalla en
 * negro hasta que el engine publique el primer frame real.
 *
 * Las constantes deben coincidir con native_video_writer.h:
 *   NVW_DDR3_BASE    = 0x3A000000
 *   NVW_CTRL_OFFSET  = 0x00000 (primer uint32_t)
 *   NVW_REGION_SIZE  debe cubrir hasta la segunda región para memset
 * --------------------------------------------------------------------- */
#define NVW_DDR3_BASE_PADDR  0x3A000000u
#define NVW_CTRL_REGION_SIZE 0x1000u     /* map only the first 4 KB for the CTRL word */

static void ddr3_clear_fb(void)
{
    int fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
    if (fd < 0) {
        LOG_WARN("ddr3_clear_fb: no se pudo abrir /dev/mem: %s", strerror(errno));
        return;
    }

    void *map = mmap(nullptr, NVW_CTRL_REGION_SIZE,
                     PROT_READ | PROT_WRITE, MAP_SHARED,
                     fd, (off_t)NVW_DDR3_BASE_PADDR);
    close(fd);

    if (map == MAP_FAILED) {
        LOG_WARN("ddr3_clear_fb: mmap falló: %s", strerror(errno));
        return;
    }

    /* Escribir CTRL=0: frame_counter=0 == prev_frame_counter=0 en la FPGA
     * recién reseteada → la FPGA queda en stall y no muestra contenido viejo. */
    volatile uint32_t *ctrl = (volatile uint32_t *)map;
    *ctrl = 0u;
    __sync_synchronize();

    munmap(map, NVW_CTRL_REGION_SIZE);
    LOG_INFO("ddr3_clear_fb: CTRL DDR3 puesto a 0 (pantalla en negro durante arranque)");
}

/* -----------------------------------------------------------------------
 * Carga del core FPGA
 *
 * En MiSTer, el OSD de Main_MiSTer carga el RBF antes de lanzar el
 * wrapper. Si el sysfs fpga_manager está disponible se usa; si no, se
 * asume que el core ya está cargado (comportamiento correcto en prod).
 *
 * NOTA FASE 2: carga directa via MMIO (/dev/mem → 0xFF000000) requiere
 * fpga_io.cpp del upstream Main_MiSTer.
 * --------------------------------------------------------------------- */
static void load_fpga_core(const char *rbf_path)
{
    const char *node = "/sys/class/fpga_manager/fpga0/firmware";
    int fd = open(node, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        LOG_INFO("fpga_manager sysfs no accesible; asumiendo RBF cargado por OSD");
        return;
    }
    const char *base = strrchr(rbf_path, '/');
    const char *name = base ? base + 1 : rbf_path;
    if (write(fd, name, strlen(name)) < 0)
        LOG_WARN("fpga_manager: write falló (%s); asumiendo ya cargado", strerror(errno));
    else
        LOG_INFO("fpga_manager: solicitada carga de %s", name);
    close(fd);
}

/* -----------------------------------------------------------------------
 * Variables de entorno del proceso hijo (DN3D_*)
 *
 * NOTA FASE 2: cuando duke3d.sv defina bits CONF_STR, aquí se leerán via
 * user_io_status_get("[N]") para pasar DN3D_SKILL, DN3D_MUSIC, etc.
 * --------------------------------------------------------------------- */
static void build_child_env(const char *rbf_path)
{
    setenv("HOME",               kGamesDir, 1);
    setenv("DN3D_HOME",         kGamesDir, 1);
    setenv("DN3D_BASEDIR",      kGamesDir, 1);
    setenv("DN3D_NATIVE_VIDEO", "1",       1);
    setenv("SDL_VIDEODRIVER",    "dummy",   1);
    setenv("SDL_VIDEO_DRIVER",   "dummy",   1);
    setenv("SDL_RENDER_DRIVER",  "software",1);
    setenv("SDL_AUDIODRIVER",    "alsa",    1);
    setenv("ALSA_CARD",          "default", 1);
    setenv("AUDIODEV",           "default", 1);
#ifdef MISTER_DUKE3D_FULL_WRAPPER
    const uint32_t fps_overlay = g_full_ui_ready ? user_io_status_get("[12:11]") : 0;
    setenv("DN3D_FPS_OVERLAY",
           fps_overlay == 1 ? "1" :
           fps_overlay == 2 ? "2" : "0", 1);
#else
    setenv("DN3D_FPS_OVERLAY", "0", 1);
#endif

    if (g_joy_shm)
        setenv("DN3D_JOY_SHM", kJoyShmPath, 1);
    if (rbf_path && rbf_path[0])
        setenv("DN3D_RBF_PATH", rbf_path, 1);
}

static bool child_option_music_disabled(void)
{
    /* Never force -nocdaudio from wrapper; let game config control music. */
    return false;
}

/* -----------------------------------------------------------------------
 * Loop de espera no-bloqueante (patrón sonicmania_wrapper:wait_for_child)
 * --------------------------------------------------------------------- */
static int wait_for_child_nonblocking(pid_t child)
{
    int joy_rescan_ctr = 0;
    int restart_kill_ctr = 0;
    int status = 0;
    for (;;) {
        pid_t rc = waitpid(child, &status, WNOHANG);
        if (rc == child) break;
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }

        if (g_restart_flag) {
            if (++restart_kill_ctr >= 500) {
                pid_t running_child = (pid_t)g_child_pid;
                if (running_child > 0) {
                    LOG_WARN("restart: child no termina con SIGTERM, enviando SIGKILL pid=%d", (int)running_child);
                    kill(running_child, SIGKILL);
                }
                restart_kill_ctr = -1000000;
            }
        } else {
            restart_kill_ctr = 0;
        }

        /* Re-escaneo de joysticks cada ~5 s */
        if (++joy_rescan_ctr >= 5000) {
            joy_rescan_ctr = 0;
            for (int p = 0; p < MAX_JOY_DEVS; p++) {
                if (g_joy_fds[p] < 0 && g_joy_devpaths[p][0])
                    g_joy_fds[p] = joy_try_open(g_joy_devpaths[p]);
            }
        }
    #ifdef MISTER_DUKE3D_FULL_WRAPPER
        full_wrapper_service_ui();
        joy_poll();
        joy_poll_from_full_wrapper();
    #else
        joy_poll();
    #endif
        usleep(1000);
    }
    if (WIFEXITED(status))   return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
}

/* -----------------------------------------------------------------------
 * Lanzamiento único del engine (fork/execve)
 * --------------------------------------------------------------------- */
static int launch_engine_once(const char *rbf_path)
{
    bool music_disabled = child_option_music_disabled();
    int last_run_fd = open(kLastRunPath,
                           O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (last_run_fd < 0) {
        LOG_ERROR("No se puede abrir last-run.log: %s", strerror(errno));
        return EXIT_FAILURE;
    }

    LOG_INFO("launch: %s%s", kEnginePath, music_disabled ? " -nocdaudio" : "");

    int err_pipe[2];
    if (pipe2(err_pipe, O_CLOEXEC) < 0) {
        LOG_ERROR("pipe2 falló: %s", strerror(errno));
        close(last_run_fd);
        return EXIT_FAILURE;
    }

    build_child_env(rbf_path);

    pid_t child = fork();
    if (child < 0) {
        LOG_ERROR("fork() falló: %s", strerror(errno));
        close(err_pipe[0]); close(err_pipe[1]);
        close(last_run_fd);
        return EXIT_FAILURE;
    }

    if (child == 0) {
        /* ---- proceso hijo (engine DN3D) ---- */
        close(err_pipe[0]);

        // Never leave duke3d-mister orphaned if wrapper exits on transition/reboot.
        prctl(PR_SET_PDEATHSIG, SIGKILL);

        /* Fijar engine a CPU 0 (wrapper está en CPU 1) */
        cpu_set_t cpu_set;
        CPU_ZERO(&cpu_set);
        CPU_SET(0, &cpu_set);
        sched_setaffinity(0, sizeof(cpu_set), &cpu_set);

        int null_fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (null_fd >= 0) { dup2(null_fd, STDIN_FILENO); close(null_fd); }
        dup2(last_run_fd, STDOUT_FILENO);
        dup2(last_run_fd, STDERR_FILENO);
        if (last_run_fd > STDERR_FILENO) close(last_run_fd);

        prctl(PR_SET_NAME, "duke3d-mister", 0, 0, 0);

        const char *child_argv[5] = { kEnginePath, kGamesPathArg, nullptr, nullptr, nullptr };
        if (music_disabled)
            child_argv[2] = "-nocdaudio";
        execve(kEnginePath, const_cast<char **>(child_argv), environ);

        int exec_errno = errno;
        (void)write(err_pipe[1], &exec_errno, sizeof(exec_errno));
        _exit(127);
    }

    /* ---- proceso padre ---- */
    g_child_pid = child;
    close(err_pipe[1]);
    close(last_run_fd);

    int exec_errno = 0;
    ssize_t exec_read = read(err_pipe[0], &exec_errno, sizeof(exec_errno));
    close(err_pipe[0]);

    LOG_INFO("child_pid=%d", (int)child);

    if (exec_read > 0) {
        LOG_ERROR("execve() falló: %s", strerror(exec_errno));
        g_child_pid = -1;
        return EXIT_FAILURE;
    }

    int exit_code = wait_for_child_nonblocking(child);
    g_child_pid = -1;
    LOG_INFO("child_exit=%d%s", exit_code, g_restart_flag ? " (restart)" : "");
    return exit_code;
}

/* -----------------------------------------------------------------------
 * Loop principal del wrapper
 *
 * Patrón for(;;) de sonicmania_wrapper_run().
 * --------------------------------------------------------------------- */
#ifdef MISTER_DUKE3D_FULL_WRAPPER
int mduke3d_wrapper_run(int argc, char *argv[])
#else
static int mduke3d_wrapper_run(int argc, char *argv[])
#endif
{
    const char *rbf_path = (argc > 1 && argv[1] && argv[1][0])
                           ? argv[1] : kRBFPathDefault;

    log_open();
    LOG_INFO("==== Mister_duke3d wrapper launch (v2) ====");
    LOG_INFO("pid=%d ppid=%d rbf=%s", getpid(), getppid(), rbf_path);

    install_signal_handlers();

#ifdef MISTER_DUKE3D_FULL_WRAPPER
    if (!full_wrapper_runtime_init(rbf_path)) {
        if (g_log && g_log != stderr) fclose(g_log);
        return EXIT_FAILURE;
    }
#endif

    if (!validate_environment(rbf_path)) {
        LOG_ERROR("Validación fallida — abortando.");
#ifdef MISTER_DUKE3D_FULL_WRAPPER
        full_wrapper_runtime_shutdown();
#endif
        if (g_log && g_log != stderr) fclose(g_log);
        return EXIT_FAILURE;
    }

    load_fpga_core(rbf_path);

    /* Liberar el RESET del core FPGA. El OSD Main_MiSTer activa el reset
     * (fpga_core_reset(1)) antes de hacer execl() del wrapper. Sin esta
     * llamada, native_video_timing permanece en reset y el CRT no sincroniza. */
    fpga_release_reset();

    /* Limpiar el registro CTRL del framebuffer DDR3. Sin esto, la FPGA lee
     * el frame_counter de la sesión anterior y muestra el último frame
     * congelado (o el patrón de test-video) durante los ~20 s de arranque,
     * lo que el usuario interpreta como un cuelgue ("patrón fijo"). */
    ddr3_clear_fb();

    LOG_INFO("esperando %.1f s para que el core quede estable antes de lanzar el engine",
             (double)kCoreSettleDelayUsec / 1000000.0);
    usleep(kCoreSettleDelayUsec);

    arm_clock_scale_up();
    joy_shm_create();
    joy_scan_devices();
#ifdef MISTER_DUKE3D_FULL_WRAPPER
    LOG_INFO("joy: analog=Main_MiSTer, botones=Main_MiSTer+evdev");
#else
    LOG_INFO("joy: fuente=evdev");
#endif

    int last_exit = EXIT_SUCCESS;

    for (;;) {
        g_restart_flag = 0;
        g_exit_signal = 0;
        int exit_code = launch_engine_once(rbf_path);
        last_exit = exit_code;

        if (g_restart_flag) {
            LOG_INFO("restart: reiniciando engine...");
            usleep(500 * 1000);
            continue;
        }
        if (g_exit_signal == SIGTERM || g_exit_signal == SIGINT || g_exit_signal == SIGHUP) {
            LOG_INFO("wrapper recibió señal %d — salida limpia", (int)g_exit_signal);
            break;
        }
        /* SIGTERM / SIGINT provienen del OSD — salida limpia del wrapper */
        if (exit_code == (128 + SIGTERM) || exit_code == (128 + SIGINT)) {
            LOG_INFO("engine terminado por señal (exit=%d) — saliendo", exit_code);
            break;
        }
        /* Cualquier otra salida (exit=0 o fallo) → reiniciar automáticamente.
         * En headless MiSTer no hay forma de "salir al menú"; el OSD usa SIGTERM. */
        LOG_WARN("engine finalizado (exit=%d) — reiniciando en 2s...", exit_code);
        usleep(2 * 1000 * 1000);
    }

    arm_clock_restore();
    joy_shm_destroy();
    for (int p = 0; p < MAX_JOY_DEVS; p++) {
        if (g_joy_fds[p] >= 0) { close(g_joy_fds[p]); g_joy_fds[p] = -1; }
    }

#ifdef MISTER_DUKE3D_FULL_WRAPPER
    full_wrapper_runtime_shutdown();
#endif

    if (g_log && g_log != stderr) fclose(g_log);
    return last_exit;
}

#ifndef MISTER_DUKE3D_FULL_WRAPPER
/* -----------------------------------------------------------------------
 * Punto de entrada
 *
 * Patrón sonicmania_main.cpp:
 *   1. CPU affinity: wrapper fijado a CPU 1.
 *   2. Delega a mduke3d_wrapper_run().
 * --------------------------------------------------------------------- */
int main(int argc, char *argv[])
{
    /* Fijar wrapper a CPU 1; engine correrá en CPU 0 */
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(1, &set);
    sched_setaffinity(0, sizeof(set), &set);

    prctl(PR_SET_NAME, "Mister_duke3d", 0, 0, 0);

    return mduke3d_wrapper_run(argc, argv);
}
#endif

