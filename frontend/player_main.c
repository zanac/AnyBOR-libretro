/* SPDX-License-Identifier: BSD-3-Clause
 * Copyright (c) 2026 Vanni Brutto */

/* The interactive player: a libretro session shown through the platform
 * layer. All of it runs on one thread. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "player_main.h"
#include "player_os.h"
#include "player_platform.h"
#include "player_session.h"

#define STATE_SLOTS 10

typedef struct player {
    player_session *session;
    char state_dir[2048];
    unsigned slot;
    unsigned quarter_turns;
    float aspect;
    double fps;
    uint64_t deadline;
    bool retime;
    int log_level;
} player;

static void on_video(void *user, const void *pixels, unsigned width, unsigned height, size_t pitch)
{
    (void)user;
    player_platform_frame(pixels, width, height, pitch);
}

static void on_audio(void *user, const int16_t *frames, size_t count)
{
    (void)user;
    player_platform_audio_queue(frames, count);
}

static void on_poll(void *user)
{
    (void)user;
    player_platform_poll();
}

static bool on_button(void *user, unsigned port, unsigned id)
{
    (void)user;
    return player_platform_button(port, id);
}

static void on_av(void *user, const player_av *av, bool timing)
{
    player *p = user;
    p->aspect = av->aspect;
    player_platform_shape(p->aspect, p->quarter_turns);
    if (!timing) return;
    /* A new rate invalidates what is queued and the next deadline. */
    p->fps = av->fps;
    p->retime = true;
    player_platform_audio_clear();
    if (!player_platform_audio_rate(av->sample_rate))
        player_platform_message("No audio device accepts the core's sample rate", 5000, true);
}

static bool on_rotation(void *user, unsigned quarter_turns)
{
    player *p = user;
    p->quarter_turns = quarter_turns;
    player_platform_shape(p->aspect, p->quarter_turns);
    return true;
}

static void on_message(void *user, const char *text, unsigned milliseconds, player_message_level level)
{
    (void)user;
    if (level == PLAYER_MESSAGE_ERROR) fprintf(stderr, "%s\n", text);
    player_platform_message(text, milliseconds, level == PLAYER_MESSAGE_ERROR);
}

static bool on_rumble(void *user, unsigned port, bool strong, uint16_t strength)
{
    (void)user;
    return player_platform_rumble(port, strong, strength);
}

static void on_log(void *user, int level, const char *text)
{
    const player *p = user;
    if (level >= p->log_level) fputs(text, stderr);
}

static void usage(const char *program)
{
    printf("usage: %s [options] [content]\n"
           "  content              a .pak, .spk, .zip, .txt or .anybor file; a file can also\n"
           "                       be dropped on the window\n"
           "  --core FILE          the core to load (default: " PLAYER_CORE_FILE " next to the player)\n"
           "  --data-dir DIR       where options.cfg, system, saves and states live\n"
           "  --option KEY=VALUE   select a core option for this run (repeatable)\n"
           "  --list-options       print the core's options and exit\n"
           "  --fullscreen         start in fullscreen\n"
           "  --verbose            print the core's debug log\n"
           "  --frames N           stop after N runs of the core (scripted runs)\n"
           "  --snapshot FILE      save the last picture shown as a BMP (with --frames)\n"
           "keys: arrows move, A attack, S jump, D special, Q W E attack 2-4, Enter start,\n"
           "      Right Shift insert coin, Escape menu, F12 screenshot\n"
           "      F2 save state, F4 load state, F6/F7 state slot, F5 reset,\n"
           "      F11 or Alt+Enter fullscreen\n", program);
}

static void state_path(const player *p, char *out, size_t size)
{
    const char *content = player_session_content(p->session);
    const char *name = content;
    for (const char *c = content; *c; ++c)
        if (player_os_is_separator(*c)) name = c + 1;
    snprintf(out, size, "%s%c%s.state%u", p->state_dir, PLAYER_PATH_SEPARATOR, name, p->slot);
}

static void state_command(player *p, bool save)
{
    char path[4096], error[512], text[640];
    if (!player_session_loaded(p->session)) return;
    state_path(p, path, sizeof(path));
    bool ok = save ? player_session_save_state(p->session, path, error, sizeof(error))
                   : player_session_load_state(p->session, path, error, sizeof(error));
    if (ok) snprintf(text, sizeof(text), "State %u %s", p->slot, save ? "saved" : "loaded");
    else snprintf(text, sizeof(text), "State %u: %s", p->slot, error);
    if (!ok) fprintf(stderr, "%s\n", text);
    player_platform_message(text, ok ? 1500 : 5000, !ok);
    /* Saving or loading takes time the pacing clock must not try to catch up,
     * and audio queued before a load belongs to another moment. */
    p->retime = true;
    if (!save && ok) player_platform_audio_clear();
}

static void open_content(player *p, const char *path)
{
    player_platform_audio_clear();
    p->quarter_turns = 0;
    if (!player_session_load(p->session, path)) {
        char text[4352];
        snprintf(text, sizeof(text), "The core did not accept %s", path);
        fprintf(stderr, "%s\n", text);
        player_platform_message(text, 5000, true);
    }
    p->retime = true;
}

int player_main(int argc, char **argv)
{
    const char *content = NULL, *core = NULL, *data = NULL, *snapshot = NULL;
    long frames = 0, shown = 0;
    bool fullscreen = false, list = false;
    player p;
    memset(&p, 0, sizeof(p));
    p.aspect = 4.0f / 3.0f;
    p.fps = 60.0;
    p.log_level = 1;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            usage(argv[0]);
            return 0;
        } else if (!strcmp(argv[i], "--core") && i + 1 < argc) core = argv[++i];
        else if (!strcmp(argv[i], "--data-dir") && i + 1 < argc) data = argv[++i];
        else if (!strcmp(argv[i], "--option") && i + 1 < argc) ++i;
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames = atol(argv[++i]);
        else if (!strcmp(argv[i], "--snapshot") && i + 1 < argc) snapshot = argv[++i];
        else if (!strcmp(argv[i], "--list-options")) list = true;
        else if (!strcmp(argv[i], "--fullscreen")) fullscreen = true;
        else if (!strcmp(argv[i], "--verbose")) p.log_level = 0;
        else if (argv[i][0] == '-' && argv[i][1] == '-') {
            fprintf(stderr, "Unknown option %s\n", argv[i]);
            usage(argv[0]);
            return 2;
        } else content = argv[i];
    }

    char error[1024], data_dir[1536], system_dir[2048], save_dir[2048], options_file[2048];
    if (!list && !player_platform_open("AnyBOR", fullscreen, error, sizeof(error))) {
        fprintf(stderr, "%s\n", error);
        return 1;
    }
    if (data) snprintf(data_dir, sizeof(data_dir), "%s", data);
    else if (list || !player_platform_data_dir(data_dir, sizeof(data_dir))) {
        if (!list) fprintf(stderr, "No writable data directory; use --data-dir\n");
        if (!list) {
            player_platform_close();
            return 1;
        }
        data_dir[0] = 0;
    }
    size_t length = strlen(data_dir);
    while (length > 1 && player_os_is_separator(data_dir[length - 1])) data_dir[--length] = 0;
    snprintf(system_dir, sizeof(system_dir), "%s%csystem", data_dir, PLAYER_PATH_SEPARATOR);
    snprintf(save_dir, sizeof(save_dir), "%s%csaves", data_dir, PLAYER_PATH_SEPARATOR);
    snprintf(p.state_dir, sizeof(p.state_dir), "%s%cstates", data_dir, PLAYER_PATH_SEPARATOR);
    snprintf(options_file, sizeof(options_file), "%s%coptions.cfg", data_dir, PLAYER_PATH_SEPARATOR);
    if (data_dir[0] && !(player_os_mkdirs(system_dir) && player_os_mkdirs(save_dir) && player_os_mkdirs(p.state_dir))) {
        fprintf(stderr, "Cannot create the data directories under %s\n", data_dir);
        if (!list) player_platform_close();
        return 1;
    }

    player_host host = {&p, on_video, on_audio, on_poll, on_button, on_av, on_rotation,
                        on_message, on_rumble, on_log};
    player_session_config config = {core, data_dir[0] ? system_dir : NULL, data_dir[0] ? save_dir : NULL};
    p.session = player_session_open(&config, &host, error, sizeof(error));
    if (!p.session) {
        fprintf(stderr, "%s\n", error);
        if (!list) player_platform_close();
        return 1;
    }

    /* Options are settled before any content loads: the file first, then the
     * command line. */
    player_options *options = player_session_options(p.session);
    int status = 0;
    if (data_dir[0] && !player_options_read(options, options_file))
        fprintf(stderr, "Some lines of %s were not understood\n", options_file);
    for (int i = 1; i + 1 < argc; ++i) {
        if (!strcmp(argv[i], "--core") || !strcmp(argv[i], "--data-dir") || !strcmp(argv[i], "--frames") ||
            !strcmp(argv[i], "--snapshot")) {
            ++i;
            continue;
        }
        if (strcmp(argv[i], "--option")) continue;
        char *pair = argv[++i], *equals = strchr(pair, '=');
        if (equals) *equals = 0;
        if (!equals || !player_options_select(options, pair, equals + 1)) {
            fprintf(stderr, "The core does not list this value for %s; see --list-options\n", pair);
            status = 2;
        }
    }
    if (list) {
        for (size_t i = 0; i < options->count; ++i) {
            const player_option *option = &options->items[i];
            printf("%s = \"%s\"  # %s:", option->key, option->value, option->label);
            for (size_t v = 0; v < option->value_count; ++v) printf(" \"%s\"", option->values[v]);
            printf("\n");
        }
        player_session_close(p.session);
        return status;
    }
    if (status) {
        player_session_close(p.session);
        player_platform_close();
        return status;
    }

    player_platform_shape(p.aspect, 0);
    if (content) open_content(&p, content);
    else player_platform_message("Drop a game file on this window", 0, false);

    bool running = true;
    p.retime = true;
    while (running) {
        char path[4096];
        player_command command;
        while ((command = player_platform_command(path, sizeof(path))) != PLAYER_COMMAND_NONE) {
            char text[64];
            switch (command) {
            case PLAYER_COMMAND_QUIT: running = false; break;
            case PLAYER_COMMAND_SAVE_STATE: state_command(&p, true); break;
            case PLAYER_COMMAND_LOAD_STATE: state_command(&p, false); break;
            case PLAYER_COMMAND_NEXT_SLOT:
            case PLAYER_COMMAND_PREVIOUS_SLOT:
                p.slot = (p.slot + (command == PLAYER_COMMAND_NEXT_SLOT ? 1 : STATE_SLOTS - 1)) % STATE_SLOTS;
                snprintf(text, sizeof(text), "State slot %u", p.slot);
                player_platform_message(text, 1500, false);
                break;
            case PLAYER_COMMAND_RESET: player_session_request_reset(p.session); break;
            case PLAYER_COMMAND_FULLSCREEN: player_platform_fullscreen_toggle(); break;
            case PLAYER_COMMAND_OPEN: open_content(&p, path); break;
            default: break;
            }
        }
        if (!running) break;

        player_run run = player_session_run(p.session);
        if (run == PLAYER_RUN_SHUTDOWN) break;
        if (run == PLAYER_RUN_IDLE) player_platform_poll();
        if (frames && ++shown >= frames) {
            if (snapshot) player_platform_snapshot(snapshot);
            running = false;
        }
        player_platform_present();

        /* One clock paces the loop: the core's frame rate against a monotonic
         * counter. Falling far behind restarts the schedule instead of running
         * a burst of frames. */
        uint64_t now = player_platform_now();
        uint64_t period = (uint64_t)(1e9 / (p.fps > 1.0 ? p.fps : 60.0));
        if (p.retime || now > p.deadline + 4 * period) {
            /* After a stall (a suspended machine, a dragged window) what is
             * queued is stale as well. */
            if (!p.retime) player_platform_audio_clear();
            p.deadline = now;
            p.retime = false;
        }
        p.deadline += period;
        player_platform_sleep_until(p.deadline);
    }

    player_platform_audio_clear();
    player_session_close(p.session);
    player_platform_close();
    return 0;
}
