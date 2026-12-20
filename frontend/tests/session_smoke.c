/* SPDX-License-Identifier: BSD-3-Clause
 * Copyright (c) 2026 Vanni Brutto */

/* Scripted run of the player's session code against a core file, without a
 * window or an audio device.
 *
 *   session_smoke CORE CONTENT WORKDIR [FRAMES [WAIT_SECONDS]]
 *
 * It loads the core once, runs CONTENT, saves and loads a state, changes the
 * content from inside a callback, asks for shutdown from inside a callback
 * and checks what the host was told on the way. Exit status 0 means every
 * check passed.
 *
 * The core loads content in stages over real time. With WAIT_SECONDS the
 * test keeps running, at about real time, until the core can capture a state
 * or that many seconds have passed; a playable game then also proves audio
 * and a state round trip. Without it, a state the core is not ready to
 * capture is an accepted outcome. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "player_os.h"
#include "player_session.h"

typedef struct probe {
    player_session *session;
    const char *content;
    unsigned width, height;
    uint64_t pictures, bad_pictures, polls, messages, errors;
    uint64_t audio_since_timing;
    double sample_rate, fps;
    unsigned rotation;
    long change_at_poll, stop_at_poll;
    int failures;
} probe;

static void check(probe *p, int condition, const char *what)
{
    printf("%s: %s\n", condition ? "ok" : "FAILED", what);
    if (!condition) ++p->failures;
}

static void on_video(void *user, const void *pixels, unsigned width, unsigned height, size_t pitch)
{
    probe *p = user;
    const player_av *av = player_session_av(p->session);
    if (!pixels) return;
    ++p->pictures;
    if (!width || !height || pitch < (size_t)width * 4 || width > av->max_width || height > av->max_height)
        ++p->bad_pictures;
    else {
        /* Touch the first and last pixel of the picture the core lent us. */
        const unsigned char *rows = pixels;
        volatile unsigned char first = rows[0], last = rows[(size_t)(height - 1) * pitch + (size_t)width * 4 - 1];
        (void)first;
        (void)last;
    }
    p->width = width;
    p->height = height;
}

static void on_audio(void *user, const int16_t *frames, size_t count)
{
    probe *p = user;
    (void)frames;
    p->audio_since_timing += count;
}

static void on_poll(void *user)
{
    probe *p = user;
    ++p->polls;
    if (p->change_at_poll && (long)p->polls == p->change_at_poll)
        player_session_request_load(p->session, p->content);
    if (p->stop_at_poll && (long)p->polls == p->stop_at_poll)
        player_session_request_shutdown(p->session);
}

static bool on_button(void *user, unsigned port, unsigned id)
{
    (void)user;
    (void)port;
    (void)id;
    return false;
}

static void on_av(void *user, const player_av *av, bool timing)
{
    probe *p = user;
    if (timing) {
        p->sample_rate = av->sample_rate;
        p->fps = av->fps;
        p->audio_since_timing = 0;
    }
}

static bool on_rotation(void *user, unsigned quarter_turns)
{
    ((probe *)user)->rotation = quarter_turns;
    return true;
}

static void on_message(void *user, const char *text, unsigned milliseconds, player_message_level level)
{
    probe *p = user;
    ++p->messages;
    if (level == PLAYER_MESSAGE_ERROR) ++p->errors;
    printf("message (%u ms, level %d): %s\n", milliseconds, (int)level, text);
}

static bool on_rumble(void *user, unsigned port, bool strong, uint16_t strength)
{
    (void)user;
    (void)port;
    (void)strong;
    (void)strength;
    return true;
}

static void on_log(void *user, int level, const char *text)
{
    (void)user;
    if (level >= (getenv("PLAYER_SMOKE_VERBOSE") ? 0 : 2)) fprintf(stderr, "core: %s", text);
}

static long file_size(const char *path)
{
    FILE *stream = player_os_fopen(path, "rb");
    long size = -1;
    if (stream && !fseek(stream, 0, SEEK_END)) size = ftell(stream);
    if (stream) fclose(stream);
    return size;
}

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: %s CORE CONTENT WORKDIR [FRAMES [WAIT_SECONDS]]\n", argv[0]);
        return 2;
    }
    long frames = argc > 4 ? atol(argv[4]) : 600;
    long wait_seconds = argc > 5 ? atol(argv[5]) : 0;
    char system_dir[2048], save_dir[2048], state[2048], options_file[2048], error[512];
    snprintf(system_dir, sizeof(system_dir), "%s%csystem", argv[3], PLAYER_PATH_SEPARATOR);
    snprintf(save_dir, sizeof(save_dir), "%s%csaves", argv[3], PLAYER_PATH_SEPARATOR);
    snprintf(state, sizeof(state), "%s%csmoke.state", argv[3], PLAYER_PATH_SEPARATOR);
    snprintf(options_file, sizeof(options_file), "%s%coptions.cfg", argv[3], PLAYER_PATH_SEPARATOR);
    probe p;
    memset(&p, 0, sizeof(p));
    p.content = argv[2];
    check(&p, player_os_mkdirs(system_dir) && player_os_mkdirs(save_dir), "work directories");

    player_host host = {&p, on_video, on_audio, on_poll, on_button, on_av, on_rotation,
                        on_message, on_rumble, on_log};
    player_session_config config = {argv[1], system_dir, save_dir};
    p.session = player_session_open(&config, &host, error, sizeof(error));
    if (!p.session) {
        fprintf(stderr, "%s\n", error);
        return 1;
    }

    /* Options exist before any content and hold their declared defaults. */
    player_options *options = player_session_options(p.session);
    int defaults = options->count > 0;
    const player_option *choice = NULL;
    for (size_t i = 0; i < options->count; ++i) {
        const player_option *option = &options->items[i];
        if (strcmp(option->value, option->default_value)) defaults = 0;
        if (!choice && option->value_count > 1) choice = option;
    }
    check(&p, defaults, "version 2 options declared with their defaults");
    if (choice) {
        char key[256], other[256];
        snprintf(key, sizeof(key), "%s", choice->key);
        snprintf(other, sizeof(other), "%s",
                 choice->values[strcmp(choice->values[0], choice->default_value) ? 0 : 1]);
        check(&p, !player_options_select(options, key, "\001not a value"), "an undeclared value is refused");
        check(&p, player_options_select(options, key, other) && player_options_write(options, options_file),
              "a changed option is written");
        check(&p, player_options_select(options, key, player_options_find(options, key)->default_value) &&
                  player_options_read(options, options_file) &&
                  !strcmp(player_options_value(options, key), other), "and read back");
        player_options_select(options, key, player_options_find(options, key)->default_value);
        player_os_remove(options_file);
    }

    check(&p, player_session_run(p.session) == PLAYER_RUN_IDLE, "idle without content");
    check(&p, player_session_load(p.session, p.content), "the core accepts the content");
    const player_av *av = player_session_av(p.session);
    check(&p, av->fps > 1.0 && av->sample_rate > 1000.0 && av->base_width && av->base_height &&
              av->aspect > 0.0f, "timing and geometry announced at load");
    printf("av: %ux%u (max %ux%u) aspect %.4f, %.3f fps, %.0f Hz\n", av->base_width, av->base_height,
           av->max_width, av->max_height, av->aspect, av->fps, av->sample_rate);

    long ran = 0;
    for (; ran < frames && player_session_run(p.session) == PLAYER_RUN_CONTINUE; ++ran) {}
    const player_session_counters *count = player_session_count(p.session);
    check(&p, ran == frames, "the content keeps running");
    check(&p, p.pictures > 0 && !p.bad_pictures, "pictures are XRGB8888 rows inside the announced maximum");
    check(&p, count->pictures + count->repeated_pictures >= (uint64_t)frames, "one picture or repeat per run");
    check(&p, p.polls >= (uint64_t)frames, "input is polled on every run");
    double seconds = p.fps > 0.0 ? (double)count->runs / p.fps : 0.0;
    double audio = p.sample_rate > 0.0 ? (double)count->audio_frames / p.sample_rate : 0.0;
    printf("ran %.2f s of video, received %.2f s of audio, %llu pictures, %llu repeats\n", seconds, audio,
           (unsigned long long)count->pictures, (unsigned long long)count->repeated_pictures);
    check(&p, audio <= seconds + 0.5, "audio does not outrun video");

    /* A state is either saved whole and loads again, or refused with nothing left behind. */
    player_os_remove(state);
    bool saved = player_session_save_state(p.session, state, error, sizeof(error));
    for (long waited = 0; !saved && waited < wait_seconds * 250; ++waited) {
        player_os_sleep(4);
        if (player_session_run(p.session) != PLAYER_RUN_CONTINUE) break;
        if (waited % 25 == 24) saved = player_session_save_state(p.session, state, error, sizeof(error));
    }
    if (wait_seconds) {
        check(&p, saved, "the content became playable and captured a state");
        check(&p, count->audio_frames > 0 && !p.errors, "a playable content produces audio and no error");
    }
    if (saved) {
        long size = file_size(state);
        printf("state file: %ld bytes\n", size);
        check(&p, size > 24, "the state file holds a header and the capture");
        check(&p, player_session_load_state(p.session, state, error, sizeof(error)), "the state loads again");
        check(&p, player_session_run(p.session) == PLAYER_RUN_CONTINUE, "the content runs after the load");
        /* A damaged file is reported and kept. */
        FILE *stream = player_os_fopen(state, "wb");
        if (stream) {
            fputs("ANYBORPS", stream);
            fclose(stream);
        }
        check(&p, !player_session_load_state(p.session, state, error, sizeof(error)) && file_size(state) == 8,
              "a damaged state file is refused and kept");
        check(&p, player_session_run(p.session) == PLAYER_RUN_CONTINUE, "the content runs after the refusal");
    } else {
        printf("state not captured: %s\n", error);
        check(&p, file_size(state) < 0, "a refused capture leaves no file");
    }
    player_os_remove(state);
    check(&p, !player_session_load_state(p.session, state, error, sizeof(error)), "a missing state is reported");

    /* New content asked from inside a callback: the core stays loaded. */
    uint64_t loads = count->loads;
    p.change_at_poll = (long)p.polls + 3;
    for (ran = 0; ran < 120 && player_session_run(p.session) == PLAYER_RUN_CONTINUE; ++ran) {}
    check(&p, ran == 120 && count->loads == loads + 1, "content changed from inside a callback");

    p.stop_at_poll = (long)p.polls + 3;
    player_run last = PLAYER_RUN_CONTINUE;
    for (ran = 0; ran < 10 && last == PLAYER_RUN_CONTINUE; ++ran) last = player_session_run(p.session);
    check(&p, last == PLAYER_RUN_SHUTDOWN && ran == 3 && !player_session_loaded(p.session),
          "shutdown asked from inside a callback ends after that run");
    check(&p, player_session_load(p.session, p.content) && player_session_run(p.session) == PLAYER_RUN_CONTINUE,
          "the loaded core accepts content again");
    player_session_close(p.session);
    printf("%s (%d failed)\n", p.failures ? "FAILED" : "PASSED", p.failures);
    return p.failures ? 1 : 0;
}
