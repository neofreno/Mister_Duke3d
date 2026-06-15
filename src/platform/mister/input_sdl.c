/*
 * input_sdl.c — backend de input SDL/Linux para Mister_duke3d
 *
 * Fase 1: input mediante SDL2 (teclado, ratón, gamepad USB).
 * Fase 2 (futura): migrar a MiSTer SHM / evdev nativo.
 *
 * Implementa la interfaz de input de TyrDN3D:
 *   IN_Init()      — inicializar dispositivos
 *   IN_Shutdown()  — liberar
 *   IN_Commands()  — procesar botones a comandos DN3D
 *   IN_Move()      — aplicar movimiento de ratón al usercmd
 *
 * Compilar con: $(sdl2-config --cflags --libs)
 *
 * Licencia: GPL-2.0
 */

/* TyrDN3D engine headers (available when built as part of TyrDN3D NQ) */
#include "client.h"
#include "DN3Ddef.h"
#include "input.h"
#include "keys.h"

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <SDL2/SDL.h>

/* -----------------------------------------------------------------------
 * Estado de ratón
 * --------------------------------------------------------------------- */
static int g_mouse_rel_x = 0;
static int g_mouse_rel_y = 0;
static int g_mouse_btns  = 0;
static int g_initialized = 0;

/* -----------------------------------------------------------------------
 * MiSTer wrapper joystick SHM bridge
 * --------------------------------------------------------------------- */
#define DN3D_JOY_SHM_MAGIC    0x514B414Bu
#define DN3D_JOY_SHM_VERSION  1u

enum {
    QJOY_RIGHT  = (1u << 0),
    QJOY_LEFT   = (1u << 1),
    QJOY_DOWN   = (1u << 2),
    QJOY_UP     = (1u << 3),
    QJOY_A      = (1u << 4),
    QJOY_B      = (1u << 5),
    QJOY_X      = (1u << 6),
    QJOY_Y      = (1u << 7),
    QJOY_L      = (1u << 8),
    QJOY_R      = (1u << 9),
    QJOY_SELECT = (1u << 10),
    QJOY_START  = (1u << 11),
};

typedef struct DN3DJoyShm {
    uint32_t magic;
    uint32_t version;
    uint32_t joy_mask[2];
    int8_t   left_stick_x[2];
    int8_t   left_stick_y[2];
    int8_t   right_stick_x[2];
    int8_t   right_stick_y[2];
} DN3DJoyShm;

static DN3DJoyShm *g_joy_shm = NULL;
static uint32_t g_prev_joy_mask = 0;

static void IN_EnsureDefaultJoyBindings(void)
{
    struct {
        knum_t key;
        const char *binding;
    } defaults[] = {
        { K_JOY1, "+attack" },
        { K_JOY2, "+jump" },
        { K_JOY3, "impulse 10" },
        { K_JOY4, "+speed" },
        { K_AUX1, "+moveleft" },
        { K_AUX2, "+moveright" },
        { K_AUX3, "togglemenu" },
        { K_AUX4, "impulse 10" },
    };

    unsigned int i;
    for (i = 0; i < sizeof(defaults) / sizeof(defaults[0]); ++i) {
        const char *existing = keybindings[defaults[i].key];
        if (!existing || !existing[0]) {
            Key_SetBinding(defaults[i].key, defaults[i].binding);
        }
    }
}

static void IN_ProcessJoyShm(void)
{
    if (!g_joy_shm) return;

    uint32_t mask = g_joy_shm->joy_mask[0];
    uint32_t changed = mask ^ g_prev_joy_mask;
    if (!changed) return;

    struct {
        uint32_t bit;
        knum_t key;
    } map[] = {
        { QJOY_UP,     K_UPARROW },
        { QJOY_DOWN,   K_DOWNARROW },
        { QJOY_LEFT,   K_LEFTARROW },
        { QJOY_RIGHT,  K_RIGHTARROW },
        { QJOY_A,      K_JOY1 },
        { QJOY_B,      K_JOY2 },
        { QJOY_X,      K_JOY3 },
        { QJOY_Y,      K_JOY4 },
        { QJOY_L,      K_AUX1 },
        { QJOY_R,      K_AUX2 },
        { QJOY_SELECT, K_AUX3 },
        { QJOY_START,  K_AUX4 },
    };

    unsigned int i;
    for (i = 0; i < sizeof(map) / sizeof(map[0]); ++i) {
        if (changed & map[i].bit) {
            qboolean down = (mask & map[i].bit) ? true : false;
            Key_Event(map[i].key, down);
        }
    }

    g_prev_joy_mask = mask;
}

/* _windowed_mouse — required by input.h interface */
cvar_t _windowed_mouse = { "_windowed_mouse", "1", true };

/* -----------------------------------------------------------------------
 * SDL scancode → TyrDN3D key number (knum_t from keys.h)
 * N.B. ASCII letters fall through the default branch.
 * --------------------------------------------------------------------- */
static knum_t sdl_scancode_to_DN3D(SDL_Scancode sc)
{
    switch (sc) {
        case SDL_SCANCODE_RETURN:    return K_ENTER;
        case SDL_SCANCODE_ESCAPE:    return K_ESCAPE;
        case SDL_SCANCODE_SPACE:     return K_SPACE;
        case SDL_SCANCODE_UP:        return K_UPARROW;
        case SDL_SCANCODE_DOWN:      return K_DOWNARROW;
        case SDL_SCANCODE_LEFT:      return K_LEFTARROW;
        case SDL_SCANCODE_RIGHT:     return K_RIGHTARROW;
        case SDL_SCANCODE_LALT:
        case SDL_SCANCODE_RALT:      return K_ALT;
        case SDL_SCANCODE_LCTRL:
        case SDL_SCANCODE_RCTRL:     return K_CTRL;
        case SDL_SCANCODE_LSHIFT:
        case SDL_SCANCODE_RSHIFT:    return K_SHIFT;
        case SDL_SCANCODE_F1:        return K_F1;
        case SDL_SCANCODE_F2:        return K_F2;
        default:
            /* Printable ASCII a–z */
            if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z)
                return (knum_t)('a' + (sc - SDL_SCANCODE_A));
            return (knum_t)0;
    }
}

/* -----------------------------------------------------------------------
 * IN_Init
 * --------------------------------------------------------------------- */
void IN_Init(void)
{
    if (SDL_InitSubSystem(SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER) < 0) {
        fprintf(stderr, "[IN_SDL] SDL_Init error: %s\n", SDL_GetError());
        return;
    }

    /* Capturar ratón relativo */
    Cvar_RegisterVariable(&_windowed_mouse);
    SDL_SetRelativeMouseMode(SDL_TRUE);

    g_mouse_rel_x = 0;
    g_mouse_rel_y = 0;
    g_mouse_btns  = 0;
    g_initialized = 1;
    mouseactive   = true;

    IN_EnsureDefaultJoyBindings();

    {
        const char *shm_path = getenv("DN3D_JOY_SHM");
        if (shm_path && shm_path[0]) {
            int fd = open(shm_path, O_RDONLY | O_CLOEXEC);
            if (fd >= 0) {
                g_joy_shm = (DN3DJoyShm *)mmap(NULL, sizeof(DN3DJoyShm), PROT_READ, MAP_SHARED, fd, 0);
                close(fd);
                if (g_joy_shm == MAP_FAILED) {
                    g_joy_shm = NULL;
                } else if (g_joy_shm->magic != DN3D_JOY_SHM_MAGIC ||
                           g_joy_shm->version != DN3D_JOY_SHM_VERSION) {
                    munmap(g_joy_shm, sizeof(DN3DJoyShm));
                    g_joy_shm = NULL;
                } else {
                    g_prev_joy_mask = g_joy_shm->joy_mask[0];
                }
            }
        }
    }

    fprintf(stderr, "[IN_SDL] Input SDL2 iniciado\n");
}

/* -----------------------------------------------------------------------
 * IN_Shutdown
 * --------------------------------------------------------------------- */
void IN_Shutdown(void)
{
    if (g_initialized) {
        if (g_joy_shm) {
            munmap(g_joy_shm, sizeof(DN3DJoyShm));
            g_joy_shm = NULL;
        }

        SDL_SetRelativeMouseMode(SDL_FALSE);
        SDL_QuitSubSystem(SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER);
        g_initialized = 0;
        mouseactive   = false;
    }
}

/* -----------------------------------------------------------------------
 * IN_ProcessEvents — llamada interna; procesa la cola SDL.
 * En TyrDN3D, el engine llama a IN_Commands() cada frame.
 * --------------------------------------------------------------------- */
void IN_ProcessEvents(void)
{
    SDL_Event ev;

    g_mouse_rel_x = 0;
    g_mouse_rel_y = 0;

    while (SDL_PollEvent(&ev)) {
        switch (ev.type) {
            case SDL_QUIT:
                /* TODO: notificar a DN3D que debe salir */
                break;

            case SDL_KEYDOWN:
            case SDL_KEYUP: {
                knum_t qkey = sdl_scancode_to_DN3D(ev.key.keysym.scancode);
                if (qkey) Key_Event(qkey, ev.type == SDL_KEYDOWN);
                break;
            }

            case SDL_MOUSEMOTION:
                g_mouse_rel_x += ev.motion.xrel;
                g_mouse_rel_y += ev.motion.yrel;
                break;

            case SDL_MOUSEBUTTONDOWN:
            case SDL_MOUSEBUTTONUP: {
                knum_t btn = (knum_t)0;
                if      (ev.button.button == SDL_BUTTON_LEFT)   btn = K_MOUSE1;
                else if (ev.button.button == SDL_BUTTON_RIGHT)  btn = K_MOUSE2;
                else if (ev.button.button == SDL_BUTTON_MIDDLE) btn = K_MOUSE3;
                if (btn) Key_Event(btn, ev.type == SDL_MOUSEBUTTONDOWN);
                break;
            }

            default:
                break;
        }
    }
}

/* -----------------------------------------------------------------------
 * IN_Commands — procesar eventos de botones (llamado por DN3D cada frame)
 * --------------------------------------------------------------------- */
void IN_Commands(void)
{
    if (!g_initialized) return;
    IN_ProcessEvents();
    IN_ProcessJoyShm();
}

/* -----------------------------------------------------------------------
 * IN_Move — apply accumulated SDL mouse movement to DN3D view angles.
 * m_yaw / m_pitch are cvars defined in NQ/cl_main.c (both = 0.022).
 * --------------------------------------------------------------------- */
extern cvar_t m_yaw;
extern cvar_t m_pitch;

void IN_Move(usercmd_t *cmd)
{
    (void)cmd;

    if (!g_initialized || (!g_mouse_rel_x && !g_mouse_rel_y))
        return;

    cl.viewangles[YAW]   -= m_yaw.value   * (float)g_mouse_rel_x;
    cl.viewangles[PITCH] += m_pitch.value * (float)g_mouse_rel_y;

    if (cl.viewangles[PITCH] >  80.0f) cl.viewangles[PITCH] =  80.0f;
    if (cl.viewangles[PITCH] < -70.0f) cl.viewangles[PITCH] = -70.0f;

    g_mouse_rel_x = 0;
    g_mouse_rel_y = 0;
}

void IN_ModeChanged(void)  {}
void IN_ClearStates(void)  { g_mouse_rel_x = g_mouse_rel_y = g_mouse_btns = 0; }
void IN_Accumulate(void)   {}
