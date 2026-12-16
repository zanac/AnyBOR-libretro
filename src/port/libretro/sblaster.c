/* SPDX-License-Identifier: BSD-3-Clause
 * Copyright (c) 2026 retrodiv <retrodiv@proton.me>
 * Earlier incorporated material retains its original authorship notices. */
/*
 * AnyBOR audio backend.
 *
 * No audio device: the glue pulls one frame's worth of samples per video
 * frame through obor_get_audio, which drains the engine mixer synchronously
 * (update_sample). Single-threaded and deterministic.
 */
#include "libretroport.h"
#include "sblaster.h"
#include "soundmix.h"
#include "anybor_abi.h"
#include "anybor_media_diag.h"

#include <string.h>
#ifdef OBOR_HAS_MOVIE_PLAYBACK
#include "anybor_threads.h"
/* Recursive ownership mirrors SDL's callback lock. Released locks contain
 * no native handles, and can be restored with the engine's ordinary state. */
static uintptr_t audio_owner;
static unsigned int audio_depth;
void SB_lock_audio_direct(void)
{
    uintptr_t self = obor_thread_identity();
    if(__atomic_load_n(&audio_owner, __ATOMIC_ACQUIRE) == self) {
        ++audio_depth;
        return;
    }
    uintptr_t empty;
    do {
        empty = 0;
        if(__atomic_compare_exchange_n(&audio_owner, &empty, self, 0,
                                       __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) break;
        obor_thread_yield();
    } while(1);
    audio_depth = 1;
}
void SB_unlock_audio_direct(void)
{
    if(--audio_depth == 0)
        __atomic_store_n(&audio_owner, 0, __ATOMIC_RELEASE);
}
void obor_audio_fault_unlock(void)
{
    if (__atomic_load_n(&audio_owner, __ATOMIC_ACQUIRE) == obor_thread_identity()) {
        audio_depth = 0;
        __atomic_store_n(&audio_owner, 0, __ATOMIC_RELEASE);
    }
}
#else
void SB_lock_audio_direct(void) {}
void SB_unlock_audio_direct(void) {}
void obor_audio_fault_unlock(void) {}
#endif
/*
 * AnyBOR: one helper thread for the frame's stream refill (the decoding of
 * streamed music and samples). The engine starts it right before the final
 * sprite pass of a frame, which only writes pixels, and waits for it right
 * after, so the refill and the drawing overlap on two cores and nothing else
 * of the engine runs meanwhile. Off unless ANYBOR_AUDIO_THREAD=On (prototype
 * switch); without threads it is never used.
 */
#if !defined(_WIN32)
#include <pthread.h>
#include <stdlib.h>
#include "anybor_runtime.h"
/* process-local: a state restore or an engine reset must not rewrite it */
static struct
{
    pthread_mutex_t mutex;
    pthread_cond_t wake, finished;
    pthread_t thread;
    void (*job)(void);
    int started, pending, done, stop, enabled, spin;
} frame_worker OBOR_RUNTIME = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, PTHREAD_COND_INITIALIZER };

static void *frame_worker_main(void *unused)
{
    (void)unused;
    if(frame_worker.spin)
    {
        /* EXPERIMENT: busy wait, to measure the wake-up cost */
        for(;;)
        {
            while(!__atomic_load_n(&frame_worker.pending, __ATOMIC_ACQUIRE))
            {
                if(__atomic_load_n(&frame_worker.stop, __ATOMIC_ACQUIRE)) return NULL;
                __builtin_ia32_pause();
            }
            __atomic_store_n(&frame_worker.pending, 0, __ATOMIC_RELEASE);
            frame_worker.job();
            __atomic_store_n(&frame_worker.done, 1, __ATOMIC_RELEASE);
        }
    }
    pthread_mutex_lock(&frame_worker.mutex);
    for(;;)
    {
        while(!frame_worker.pending && !frame_worker.stop)
            pthread_cond_wait(&frame_worker.wake, &frame_worker.mutex);
        if(frame_worker.stop) break;
        frame_worker.pending = 0;
        pthread_mutex_unlock(&frame_worker.mutex);
        frame_worker.job();
        pthread_mutex_lock(&frame_worker.mutex);
        frame_worker.done = 1;
        pthread_cond_signal(&frame_worker.finished);
    }
    pthread_mutex_unlock(&frame_worker.mutex);
    return NULL;
}

int obor_frame_worker_begin(void (*job)(void))
{
    if(!frame_worker.enabled)
    {
        const char *value;
        if(frame_worker.enabled < 0) return 0;
        value = getenv("ANYBOR_AUDIO_THREAD");
        frame_worker.enabled = (value && (!strcmp(value, "On") || !strcmp(value, "Spin"))) ? 1 : -1;
        frame_worker.spin = value && !strcmp(value, "Spin");
        if(frame_worker.enabled < 0) return 0;
    }
    if(!frame_worker.started)
    {
        frame_worker.stop = 0;
        if(pthread_create(&frame_worker.thread, NULL, frame_worker_main, NULL))
        {
            frame_worker.enabled = -1;
            return 0;
        }
        frame_worker.started = 1;
    }
    if(frame_worker.spin)
    {
        frame_worker.job = job;
        __atomic_store_n(&frame_worker.done, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&frame_worker.pending, 1, __ATOMIC_RELEASE);
        return 1;
    }
    pthread_mutex_lock(&frame_worker.mutex);
    frame_worker.job = job;
    frame_worker.done = 0;
    frame_worker.pending = 1;
    pthread_cond_signal(&frame_worker.wake);
    pthread_mutex_unlock(&frame_worker.mutex);
    return 1;
}

void obor_frame_worker_join(void)
{
    if(frame_worker.spin)
    {
        while(!__atomic_load_n(&frame_worker.done, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
        return;
    }
    pthread_mutex_lock(&frame_worker.mutex);
    while(!frame_worker.done)
        pthread_cond_wait(&frame_worker.finished, &frame_worker.mutex);
    pthread_mutex_unlock(&frame_worker.mutex);
}

static void frame_worker_shutdown(void)
{
    if(!frame_worker.started) return;
    pthread_mutex_lock(&frame_worker.mutex);
    __atomic_store_n(&frame_worker.stop, 1, __ATOMIC_RELEASE);
    pthread_cond_signal(&frame_worker.wake);
    pthread_mutex_unlock(&frame_worker.mutex);
    pthread_join(frame_worker.thread, NULL);
    frame_worker.started = 0;
}
#else
int obor_frame_worker_begin(void (*job)(void)) { (void)job; return 0; }
void obor_frame_worker_join(void) {}
static void frame_worker_shutdown(void) {}
#endif

void SB_lock_audio(void) { SB_lock_audio_direct(); }
void SB_unlock_audio(void) { SB_unlock_audio_direct(); }
static void mix_samples(unsigned char *buffer, int bytes)
{
#ifdef WEBM
    if (obor_media_diag_enabled() && !obor_webm_diag_audio_prepare()) {
        memset(buffer, 0, (size_t)bytes);
        return;
    }
#endif
    SB_lock_audio_direct();
    obor_test_fault_phase("audio-mix");
    update_sample(buffer, bytes);
    SB_unlock_audio_direct();
}


int SB_playstart(int bits, int samplerate)
{
    if(bits != 8 && bits != 16 && bits != 24) return 0;
    obor_snd_bits = bits;
    if (samplerate > 0)
        obor_snd_rate = samplerate;
    obor_snd_started = 1;
    return 1;
}

void SB_playstop(void)
{
    frame_worker_shutdown();
    obor_snd_started = 0;
}

void SB_setvolume(char dev, char volume)
{
    (void)dev;
    (void)volume;
}

void SB_updatevolume(int volume)
{
    (void)volume;
}

/* ---- ABI: mix and deliver interleaved stereo s16 at 44100 Hz ---- */

static int32_t get_audio_impl(int16_t *out, int32_t max_frames)
{
    if (!obor_snd_started) {
        return 0;
    }

    int32_t want = 44100 / 60; /* 735 frames per 60 Hz video frame */
    if (want > max_frames)
        want = max_frames;

    if (obor_snd_rate == 44100 && obor_snd_bits == 16) {
        mix_samples((unsigned char *)out, (int)(want * 2 * sizeof(int16_t)));
        return want;
    }

    /* Engine mixing at another rate/format: pull at engine rate, then
     * convert. 8-bit output mode mixes unsigned 8-bit stereo. */
    static int16_t tmp[8192];
    int32_t src_frames = (obor_snd_rate + 30) / 60;
    if (src_frames > 4000)
        src_frames = 4000;

    if (obor_snd_bits == 16) {
        mix_samples((unsigned char *)tmp, (int)(src_frames * 2 * sizeof(int16_t)));
    } else if(obor_snd_bits == 24) {
        /* Upstream's logical 24-bit mode carries left-aligned signed PCM
         * in 32-bit words, as in the native SDL AUDIO_S32SYS backend. */
        static int32_t tmp32[8192];
        mix_samples((unsigned char *)tmp32, src_frames * 2 * sizeof(int32_t));
        for(int32_t i = 0; i < src_frames * 2; ++i)
            tmp[i] = (int16_t)(tmp32[i] >> 16);
    } else {
        static unsigned char tmp8[8192];
        mix_samples(tmp8, (int)(src_frames * 2));
        for (int32_t i = 0; i < src_frames * 2; i++)
            tmp[i] = (int16_t)((tmp8[i] - 128) << 8);
    }

    /* Nearest-sample resample src_frames@rate -> want@44100. */
    for (int32_t i = 0; i < want; i++) {
        int32_t j = (int32_t)((int64_t)i * src_frames / want);
        out[i * 2] = tmp[j * 2];
        out[i * 2 + 1] = tmp[j * 2 + 1];
    }
    return want;
}

typedef struct { int16_t *out; int32_t max_frames, result; } audio_call;
static void execute_audio(void *context)
{
    audio_call *call = (audio_call *)context;
    obor_test_fault_phase("audio");
    call->result = get_audio_impl(call->out, call->max_frames);
}

int32_t obor_get_audio(int16_t *out, int32_t max_frames)
{
    if (!out || max_frames <= 0) return 0;
    audio_call call = {out, max_frames, 0};
    return obor_protect_call(execute_audio, &call, "audio mixing") ? call.result : 0;
}
