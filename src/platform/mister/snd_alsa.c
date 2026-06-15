/*
 * snd_alsa.c — backend de audio ALSA para Mister_duke3d
 *
 * Implementa la interfaz de audio de TyrDN3D/WinDN3D usando ALSA (libasound).
 * DN3D mezcla PCM por software y llama a estas funciones para transferir
 * el resultado al hardware de audio.
 *
 * Funciones que este módulo debe exportar hacia el engine:
 *   SNDDMA_Init()       — inicializa ALSA y configura el DMA buffer
 *   SNDDMA_GetDMAPos()  — posición actual de lectura del DMA
 *   SNDDMA_Submit()     — envía samples acumulados
 *   SNDDMA_Shutdown()   — cierra ALSA
 *
 * Compilar con: -lasound
 *
 * Licencia: GPL-2.0
 */

#include "DN3Ddef.h"
#include "sound.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <alsa/asoundlib.h>

/* -----------------------------------------------------------------------
 * Configuración de audio
 * --------------------------------------------------------------------- */
#define ALSA_DEVICE      "default"
#define AUDIO_CHANNELS   2
#define AUDIO_RATE       48000          /* Hz — evita el resampler fijo de MrAudio */
#define AUDIO_BITS       16
#define AUDIO_SAMPLES    512            /* periodo moderado para bajar retardo sin ir al límite */
#define AUDIO_BUFFERS    4              /* margen suficiente para evitar cortes */

/* Tamaño del DMA buffer que DN3D escribe directamente */
#define DMA_BUFFER_SAMPLES  (AUDIO_SAMPLES * AUDIO_BUFFERS * AUDIO_CHANNELS)
#define DMA_BUFFER_BYTES    (DMA_BUFFER_SAMPLES * (AUDIO_BITS / 8))

/* -----------------------------------------------------------------------
 * Estado interno
 * --------------------------------------------------------------------- */
static snd_pcm_t    *g_pcm_handle  = NULL;
static int16_t      *g_dma_buffer  = NULL;   /* buffer circular que DN3D rellena */
static unsigned int  g_dma_pos     = 0;      /* posición de escritura DMA (en samples) */
static unsigned int  g_submit_pos  = 0;      /* posición hasta donde ya se envió ALSA  */
static unsigned int  g_old_paintedtime = 0;  /* paintedtime ya entregado al PCM        */
static uint64_t      g_total_written_frames = 0;
static snd_pcm_state_t g_last_pcm_state = SND_PCM_STATE_DISCONNECTED;
static unsigned int    g_xrun_count = 0;

static void snd_alsa_resync_ring_after_xrun(void)
{
    unsigned int ring_samples;
    unsigned int reprime_frames;
    unsigned int reprime_paintedtime;

    if (!shm)
        return;

    ring_samples = (unsigned int)shm->samples;
    reprime_frames = AUDIO_SAMPLES;
    if ((unsigned int)paintedtime < reprime_frames)
        reprime_frames = (unsigned int)paintedtime;

    /*
     * Tras un XRUN ALSA vuelve a PREPARED con el buffer vacío.
     * Si tomamos paintedtime tal cual, el siguiente Submit() puede no
     * escribir nada nuevo y el stream queda parado para siempre.  Reenvía
     * al menos un periodo ya mezclado del ring para rearmar el PCM.
     */
    reprime_paintedtime = (unsigned int)paintedtime - reprime_frames;

    g_total_written_frames = 0;
    g_dma_pos = 0;
    shm->samplepos = 0;
    g_old_paintedtime = reprime_paintedtime;
    g_submit_pos = (reprime_paintedtime * (unsigned int)AUDIO_CHANNELS) % ring_samples;

    fprintf(stderr, "[SND_ALSA] rearmado tras XRUN: paintedtime=%u reprime=%u submit_pos=%u\n",
            g_old_paintedtime,
            reprime_frames,
            g_submit_pos);
}

static const char *snd_alsa_state_name(snd_pcm_state_t state)
{
    switch (state) {
    case SND_PCM_STATE_OPEN: return "OPEN";
    case SND_PCM_STATE_SETUP: return "SETUP";
    case SND_PCM_STATE_PREPARED: return "PREPARED";
    case SND_PCM_STATE_RUNNING: return "RUNNING";
    case SND_PCM_STATE_XRUN: return "XRUN";
    case SND_PCM_STATE_DRAINING: return "DRAINING";
    case SND_PCM_STATE_PAUSED: return "PAUSED";
    case SND_PCM_STATE_SUSPENDED: return "SUSPENDED";
    case SND_PCM_STATE_DISCONNECTED: return "DISCONNECTED";
    default: return "UNKNOWN";
    }
}

static void snd_alsa_log_state_change(const char *where)
{
    snd_pcm_state_t state;

    if (!g_pcm_handle)
        return;

    state = snd_pcm_state(g_pcm_handle);
    if (state != g_last_pcm_state) {
        fprintf(stderr, "[SND_ALSA] state %s -> %s (%s)\n",
                snd_alsa_state_name(g_last_pcm_state),
                snd_alsa_state_name(state),
                where);
        g_last_pcm_state = state;
    }
}

static int snd_alsa_recover_stream(const char *where, int err)
{
    int recovered;
    int was_xrun;

    if (!g_pcm_handle)
        return -1;

    was_xrun = (err == -EPIPE) || (snd_pcm_state(g_pcm_handle) == SND_PCM_STATE_XRUN);

    if (err == -EPIPE)
        g_xrun_count++;

    fprintf(stderr, "[SND_ALSA] %s: %s (state=%s, xruns=%u)\n",
            where,
            snd_strerror(err),
            snd_alsa_state_name(snd_pcm_state(g_pcm_handle)),
            g_xrun_count);

    recovered = snd_pcm_recover(g_pcm_handle, err, 1);
    if (recovered < 0) {
        fprintf(stderr, "[SND_ALSA] %s: recover failed: %s\n",
                where,
                snd_strerror(recovered));
        snd_alsa_log_state_change("recover-failed");
        return recovered;
    }

    snd_alsa_log_state_change("recover");

    if (was_xrun)
        snd_alsa_resync_ring_after_xrun();

    return 0;
}

static int snd_alsa_write_frames(const int16_t *src, snd_pcm_uframes_t frames)
{
    while (frames > 0) {
        snd_pcm_sframes_t written = snd_pcm_writei(g_pcm_handle, src, frames);

        if (written == -EAGAIN)
            continue;

        if (written < 0) {
            if (snd_alsa_recover_stream("snd_pcm_writei", (int)written) < 0)
                return -1;
            continue;
        }

        if (written == 0)
            break;

        g_total_written_frames += (uint64_t)written;
        src += written * AUDIO_CHANNELS;
        frames -= (snd_pcm_uframes_t)written;

        snd_alsa_log_state_change("write");

        if (snd_pcm_state(g_pcm_handle) == SND_PCM_STATE_PREPARED) {
            int start_err = snd_pcm_start(g_pcm_handle);
            if (start_err < 0) {
                if (snd_alsa_recover_stream("snd_pcm_start", start_err) < 0)
                    return -1;
                continue;
            }
            snd_alsa_log_state_change("write-start");
        }
    }

    return 0;
}

/* -----------------------------------------------------------------------
 * SNDDMA_Init
 * --------------------------------------------------------------------- */
qboolean SNDDMA_Init(void)
{
    int err;
    int dir = 0;
    snd_pcm_hw_params_t *hw_params = NULL;
    snd_pcm_sw_params_t *sw_params = NULL;
    unsigned int rate = AUDIO_RATE;
    snd_pcm_uframes_t period_size = AUDIO_SAMPLES;
    snd_pcm_uframes_t buffer_size = AUDIO_SAMPLES * AUDIO_BUFFERS;

    err = snd_pcm_open(&g_pcm_handle, ALSA_DEVICE, SND_PCM_STREAM_PLAYBACK, 0);
    if (err < 0) {
        fprintf(stderr, "[SND_ALSA] snd_pcm_open: %s\n", snd_strerror(err));
        return false;
    }

    snd_pcm_hw_params_alloca(&hw_params);
    snd_pcm_hw_params_any(g_pcm_handle, hw_params);
    snd_pcm_hw_params_set_access(g_pcm_handle, hw_params, SND_PCM_ACCESS_RW_INTERLEAVED);
    snd_pcm_hw_params_set_format(g_pcm_handle, hw_params, SND_PCM_FORMAT_S16_LE);
    snd_pcm_hw_params_set_channels(g_pcm_handle, hw_params, AUDIO_CHANNELS);
    snd_pcm_hw_params_set_rate_near(g_pcm_handle, hw_params, &rate, 0);
    snd_pcm_hw_params_set_period_size_near(g_pcm_handle, hw_params, &period_size, 0);
    snd_pcm_hw_params_set_buffer_size_near(g_pcm_handle, hw_params, &buffer_size);

    err = snd_pcm_hw_params(g_pcm_handle, hw_params);
    if (err < 0) {
        fprintf(stderr, "[SND_ALSA] hw_params: %s\n", snd_strerror(err));
        snd_pcm_close(g_pcm_handle);
        g_pcm_handle = NULL;
        return false;
    }

    snd_pcm_hw_params_get_rate(hw_params, &rate, &dir);
    snd_pcm_hw_params_get_period_size(hw_params, &period_size, &dir);
    snd_pcm_hw_params_get_buffer_size(hw_params, &buffer_size);

    snd_pcm_sw_params_alloca(&sw_params);
    snd_pcm_sw_params_current(g_pcm_handle, sw_params);
    snd_pcm_sw_params_set_start_threshold(g_pcm_handle, sw_params, 1);
    snd_pcm_sw_params_set_avail_min(g_pcm_handle, sw_params, period_size);

    err = snd_pcm_sw_params(g_pcm_handle, sw_params);
    if (err < 0) {
        fprintf(stderr, "[SND_ALSA] sw_params: %s\n", snd_strerror(err));
        snd_pcm_close(g_pcm_handle);
        g_pcm_handle = NULL;
        return false;
    }

    snd_pcm_prepare(g_pcm_handle);

    /* Allocate DMA buffer */
    g_dma_buffer = (int16_t *)calloc(DMA_BUFFER_SAMPLES, sizeof(int16_t));
    if (!g_dma_buffer) {
        snd_pcm_close(g_pcm_handle);
        g_pcm_handle = NULL;
        return false;
    }

    /* Point shm at the static sn struct defined in common/snd_dma.c.
     * snd_dma.c allocates shm in the fakedma path only; for real audio
     * SNDDMA_Init is responsible for setting shm before returning. */
    shm = &sn;

    /* Expose the DMA buffer to DN3D via shm */
    shm->channels        = AUDIO_CHANNELS;
    shm->samples         = DMA_BUFFER_SAMPLES;
    shm->submission_chunk= 1;
    shm->samplepos       = 0;
    shm->samplebits      = AUDIO_BITS;
    shm->speed           = (int)rate;
    shm->buffer          = (unsigned char *)g_dma_buffer;

    g_dma_pos    = 0;
    g_submit_pos = 0;
    g_old_paintedtime = 0;
    g_total_written_frames = 0;
    g_last_pcm_state = snd_pcm_state(g_pcm_handle);
    g_xrun_count = 0;

    fprintf(stderr, "[SND_ALSA] Iniciado: %d Hz, %d bits, %d canales, periodo=%lu, buffer=%lu\n",
            (int)rate, AUDIO_BITS, AUDIO_CHANNELS,
            (unsigned long)period_size, (unsigned long)buffer_size);
    snd_alsa_log_state_change("init");
    return true;
}

/* -----------------------------------------------------------------------
 * SNDDMA_GetDMAPos
 * Devuelve la posición de lectura actual del DMA (en samples).
 * DN3D la usa para saber cuánto puede escribir.
 * --------------------------------------------------------------------- */
int SNDDMA_GetDMAPos(void)
{
    snd_pcm_sframes_t delay_frames = 0;
    int delay_err;
    uint64_t played_frames;

    if (!g_pcm_handle || !shm)
        return 0;

    snd_alsa_log_state_change("getpos");

    delay_err = snd_pcm_delay(g_pcm_handle, &delay_frames);
    if (delay_err < 0) {
        if (snd_alsa_recover_stream("snd_pcm_delay", delay_err) < 0)
            return shm->samplepos;
        delay_frames = 0;
    }

    if (snd_pcm_state(g_pcm_handle) == SND_PCM_STATE_XRUN) {
        if (snd_alsa_recover_stream("snd_pcm_state", -EPIPE) < 0)
            return shm->samplepos;
        delay_frames = 0;
    }

    if (delay_frames < 0)
        delay_frames = 0;

    played_frames = g_total_written_frames;
    if (played_frames > (uint64_t)delay_frames)
        played_frames -= (uint64_t)delay_frames;
    else
        played_frames = 0;

    g_dma_pos = (unsigned int)((played_frames * AUDIO_CHANNELS) % (uint64_t)shm->samples);
    shm->samplepos = (int)g_dma_pos;
    return shm->samplepos;
}

/* -----------------------------------------------------------------------
 * SNDDMA_Submit
 * Envía los samples que DN3D ha escrito desde la última llamada.
 * --------------------------------------------------------------------- */
void SNDDMA_Submit(void)
{
    unsigned int frames_to_write;

    if (!g_pcm_handle || !g_dma_buffer || !shm)
        return;

    if ((unsigned int)paintedtime < g_old_paintedtime) {
        g_old_paintedtime = 0;
        g_submit_pos = 0;
    }

    frames_to_write = (unsigned int)paintedtime - g_old_paintedtime;

    while (frames_to_write > 0) {
        unsigned int ring_frames = ((unsigned int)shm->samples - g_submit_pos) / (unsigned int)AUDIO_CHANNELS;
        unsigned int chunk_frames = (frames_to_write < ring_frames) ? frames_to_write : ring_frames;
        const int16_t *src = g_dma_buffer + g_submit_pos;

        if (snd_alsa_write_frames(src, (snd_pcm_uframes_t)chunk_frames) < 0)
            return;

        g_submit_pos = (g_submit_pos + chunk_frames * (unsigned int)AUDIO_CHANNELS)
                       % (unsigned int)shm->samples;
        g_old_paintedtime += chunk_frames;
        frames_to_write -= chunk_frames;
    }
}

/* -----------------------------------------------------------------------
 * SNDDMA_LockBuffer / SNDDMA_UnlockBuffer
 * TyrDN3D calls these around the mix loop.  ALSA writei is blocking so
 * no explicit lock is needed; just satisfy the interface.
 * --------------------------------------------------------------------- */
int
SNDDMA_LockBuffer(void)
{
    return 0;
}

void
SNDDMA_UnlockBuffer(void)
{
}

/* -----------------------------------------------------------------------
 * SNDDMA_Shutdown
 * --------------------------------------------------------------------- */
void SNDDMA_Shutdown(void)
{
    if (g_pcm_handle) {
        snd_pcm_drain(g_pcm_handle);
        snd_pcm_close(g_pcm_handle);
        g_pcm_handle = NULL;
    }
    free(g_dma_buffer);
    g_dma_buffer = NULL;
    g_dma_pos = 0;
    g_submit_pos = 0;
    g_old_paintedtime = 0;
    g_total_written_frames = 0;
    g_last_pcm_state = SND_PCM_STATE_DISCONNECTED;
    g_xrun_count = 0;
}
