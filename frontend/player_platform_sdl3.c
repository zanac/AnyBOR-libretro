/* SPDX-License-Identifier: BSD-3-Clause
 * Copyright (c) 2026 Vanni Brutto */

/* The platform layer on SDL 3. Nothing outside this file includes SDL. */

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <stdio.h>
#include <string.h>

#include "libretro.h"
#include "player_main.h"
#include "player_platform.h"

#define PORTS 4
#define BUTTONS (RETRO_DEVICE_ID_JOYPAD_R3 + 1)
/* The most audio that may wait in the queue. */
#define AUDIO_QUEUE_MS 120
#define TRIGGER_HELD 12000
#define STICK_HELD 16000
#define MESSAGE_COLUMNS 76

static struct {
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_Texture *texture;
    int texture_width, texture_height;
    float aspect;
    unsigned quarter_turns;
    bool have_picture;

    SDL_AudioStream *audio;
    int audio_rate;

    SDL_Gamepad *pad[PORTS];
    SDL_JoystickID pad_id[PORTS];
    uint16_t rumble[PORTS][2];
    uint32_t held[PORTS];          /* one bit per joypad id, sampled by poll */

    char message[512];
    uint64_t message_until;        /* 0: until replaced */
    bool message_error;

    char dropped[4096];
    char snapshot[4096];
    player_command queued[8];
    unsigned queued_count;
} g;

/* Keyboard keys of port 0, in joypad id order. */
static const SDL_Scancode keyboard[BUTTONS] = {
    [RETRO_DEVICE_ID_JOYPAD_B] = SDL_SCANCODE_S,
    [RETRO_DEVICE_ID_JOYPAD_Y] = SDL_SCANCODE_A,
    [RETRO_DEVICE_ID_JOYPAD_SELECT] = SDL_SCANCODE_RSHIFT,
    [RETRO_DEVICE_ID_JOYPAD_START] = SDL_SCANCODE_RETURN,
    [RETRO_DEVICE_ID_JOYPAD_UP] = SDL_SCANCODE_UP,
    [RETRO_DEVICE_ID_JOYPAD_DOWN] = SDL_SCANCODE_DOWN,
    [RETRO_DEVICE_ID_JOYPAD_LEFT] = SDL_SCANCODE_LEFT,
    [RETRO_DEVICE_ID_JOYPAD_RIGHT] = SDL_SCANCODE_RIGHT,
    [RETRO_DEVICE_ID_JOYPAD_A] = SDL_SCANCODE_D,
    [RETRO_DEVICE_ID_JOYPAD_X] = SDL_SCANCODE_Q,
    [RETRO_DEVICE_ID_JOYPAD_L] = SDL_SCANCODE_W,
    [RETRO_DEVICE_ID_JOYPAD_R] = SDL_SCANCODE_E,
    [RETRO_DEVICE_ID_JOYPAD_L2] = SDL_SCANCODE_ESCAPE,
    [RETRO_DEVICE_ID_JOYPAD_R2] = SDL_SCANCODE_F12,
};

/* libretro names the face buttons by their place on a SNES pad. */
static const SDL_GamepadButton pad_button[BUTTONS] = {
    [RETRO_DEVICE_ID_JOYPAD_B] = SDL_GAMEPAD_BUTTON_SOUTH,
    [RETRO_DEVICE_ID_JOYPAD_Y] = SDL_GAMEPAD_BUTTON_WEST,
    [RETRO_DEVICE_ID_JOYPAD_SELECT] = SDL_GAMEPAD_BUTTON_BACK,
    [RETRO_DEVICE_ID_JOYPAD_START] = SDL_GAMEPAD_BUTTON_START,
    [RETRO_DEVICE_ID_JOYPAD_UP] = SDL_GAMEPAD_BUTTON_DPAD_UP,
    [RETRO_DEVICE_ID_JOYPAD_DOWN] = SDL_GAMEPAD_BUTTON_DPAD_DOWN,
    [RETRO_DEVICE_ID_JOYPAD_LEFT] = SDL_GAMEPAD_BUTTON_DPAD_LEFT,
    [RETRO_DEVICE_ID_JOYPAD_RIGHT] = SDL_GAMEPAD_BUTTON_DPAD_RIGHT,
    [RETRO_DEVICE_ID_JOYPAD_A] = SDL_GAMEPAD_BUTTON_EAST,
    [RETRO_DEVICE_ID_JOYPAD_X] = SDL_GAMEPAD_BUTTON_NORTH,
    [RETRO_DEVICE_ID_JOYPAD_L] = SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,
    [RETRO_DEVICE_ID_JOYPAD_R] = SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,
    [RETRO_DEVICE_ID_JOYPAD_L2] = SDL_GAMEPAD_BUTTON_INVALID,
    [RETRO_DEVICE_ID_JOYPAD_R2] = SDL_GAMEPAD_BUTTON_INVALID,
    [RETRO_DEVICE_ID_JOYPAD_L3] = SDL_GAMEPAD_BUTTON_LEFT_STICK,
    [RETRO_DEVICE_ID_JOYPAD_R3] = SDL_GAMEPAD_BUTTON_RIGHT_STICK,
};

int main(int argc, char **argv) { return player_main(argc, argv); }

bool player_platform_open(const char *title, bool fullscreen, char *error, size_t error_size)
{
    memset(&g, 0, sizeof(g));
    g.aspect = 4.0f / 3.0f;
    SDL_SetAppMetadata("AnyBOR player", NULL, NULL);
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD)) {
        snprintf(error, error_size, "SDL: %s", SDL_GetError());
        return false;
    }
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY |
                            (fullscreen ? SDL_WINDOW_FULLSCREEN : 0);
    if (!SDL_CreateWindowAndRenderer(title, 960, 720, flags, &g.window, &g.renderer)) {
        snprintf(error, error_size, "SDL: %s", SDL_GetError());
        SDL_Quit();
        return false;
    }
    /* The loop is paced by its own clock; a second wait on the display's
     * refresh would make the two drift against each other. */
    SDL_SetRenderVSync(g.renderer, 0);
    return true;
}

void player_platform_close(void)
{
    for (unsigned port = 0; port < PORTS; ++port)
        if (g.pad[port]) SDL_CloseGamepad(g.pad[port]);
    if (g.audio) SDL_DestroyAudioStream(g.audio);
    if (g.texture) SDL_DestroyTexture(g.texture);
    if (g.renderer) SDL_DestroyRenderer(g.renderer);
    if (g.window) SDL_DestroyWindow(g.window);
    memset(&g, 0, sizeof(g));
    SDL_Quit();
}

bool player_platform_data_dir(char *out, size_t size)
{
    char *path = SDL_GetPrefPath("AnyBOR", "player");
    bool ok = path && strlen(path) < size;
    if (ok) memcpy(out, path, strlen(path) + 1);
    SDL_free(path);
    return ok;
}

static void queue(player_command command)
{
    if (g.queued_count < sizeof(g.queued) / sizeof(*g.queued)) g.queued[g.queued_count++] = command;
}

static void pad_added(SDL_JoystickID id)
{
    for (unsigned port = 0; port < PORTS; ++port)
        if (g.pad[port] && g.pad_id[port] == id) return;
    for (unsigned port = 0; port < PORTS; ++port) {
        if (g.pad[port]) continue;
        g.pad[port] = SDL_OpenGamepad(id);
        g.pad_id[port] = id;
        return;
    }
}

static void pad_removed(SDL_JoystickID id)
{
    for (unsigned port = 0; port < PORTS; ++port) {
        if (!g.pad[port] || g.pad_id[port] != id) continue;
        SDL_CloseGamepad(g.pad[port]);
        g.pad[port] = NULL;
        g.rumble[port][0] = g.rumble[port][1] = 0;
    }
}

player_command player_platform_command(char *path, size_t path_size)
{
    SDL_Event event;
    while (!g.queued_count && SDL_PollEvent(&event)) {
        switch (event.type) {
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            queue(PLAYER_COMMAND_QUIT);
            break;
        case SDL_EVENT_GAMEPAD_ADDED:
            pad_added(event.gdevice.which);
            break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            pad_removed(event.gdevice.which);
            break;
        case SDL_EVENT_DROP_FILE:
            if (event.drop.data && strlen(event.drop.data) < sizeof(g.dropped)) {
                memcpy(g.dropped, event.drop.data, strlen(event.drop.data) + 1);
                queue(PLAYER_COMMAND_OPEN);
            }
            break;
        case SDL_EVENT_KEY_DOWN:
            if (event.key.repeat) break;
            switch (event.key.scancode) {
            case SDL_SCANCODE_F2: queue(PLAYER_COMMAND_SAVE_STATE); break;
            case SDL_SCANCODE_F4: queue(PLAYER_COMMAND_LOAD_STATE); break;
            case SDL_SCANCODE_F5: queue(PLAYER_COMMAND_RESET); break;
            case SDL_SCANCODE_F6: queue(PLAYER_COMMAND_PREVIOUS_SLOT); break;
            case SDL_SCANCODE_F7: queue(PLAYER_COMMAND_NEXT_SLOT); break;
            case SDL_SCANCODE_F11: queue(PLAYER_COMMAND_FULLSCREEN); break;
            case SDL_SCANCODE_RETURN:
                if (event.key.mod & SDL_KMOD_ALT) queue(PLAYER_COMMAND_FULLSCREEN);
                break;
            default: break;
            }
            break;
        default: break;
        }
    }
    if (!g.queued_count) return PLAYER_COMMAND_NONE;
    player_command command = g.queued[0];
    memmove(g.queued, g.queued + 1, --g.queued_count * sizeof(*g.queued));
    if (command == PLAYER_COMMAND_OPEN) snprintf(path, path_size, "%s", g.dropped);
    return command;
}

void player_platform_poll(void)
{
    const bool *keys = SDL_GetKeyboardState(NULL);
    bool alt = (SDL_GetModState() & SDL_KMOD_ALT) != 0;
    for (unsigned port = 0; port < PORTS; ++port) {
        uint32_t held = 0;
        SDL_Gamepad *pad = g.pad[port];
        for (unsigned id = 0; id < BUTTONS; ++id) {
            bool down = false;
            /* Alt+Enter belongs to the window, not to Start. */
            if (!port && keyboard[id] != SDL_SCANCODE_UNKNOWN && keys[keyboard[id]] &&
                !(alt && keyboard[id] == SDL_SCANCODE_RETURN))
                down = true;
            if (pad && pad_button[id] != SDL_GAMEPAD_BUTTON_INVALID && SDL_GetGamepadButton(pad, pad_button[id]))
                down = true;
            if (down) held |= 1u << id;
        }
        if (pad) {
            int x = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX);
            int y = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY);
            if (x < -STICK_HELD) held |= 1u << RETRO_DEVICE_ID_JOYPAD_LEFT;
            if (x > STICK_HELD) held |= 1u << RETRO_DEVICE_ID_JOYPAD_RIGHT;
            if (y < -STICK_HELD) held |= 1u << RETRO_DEVICE_ID_JOYPAD_UP;
            if (y > STICK_HELD) held |= 1u << RETRO_DEVICE_ID_JOYPAD_DOWN;
            if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > TRIGGER_HELD)
                held |= 1u << RETRO_DEVICE_ID_JOYPAD_L2;
            if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > TRIGGER_HELD)
                held |= 1u << RETRO_DEVICE_ID_JOYPAD_R2;
        }
        g.held[port] = held;
    }
}

bool player_platform_button(unsigned port, unsigned joypad_id)
{
    return port < PORTS && joypad_id < BUTTONS && (g.held[port] >> joypad_id & 1u);
}

bool player_platform_rumble(unsigned port, bool strong, uint16_t strength)
{
    if (port >= PORTS || !g.pad[port]) return false;
    g.rumble[port][strong ? 0 : 1] = strength;
    /* libretro sets a level that stays until changed; SDL wants a duration. */
    return SDL_RumbleGamepad(g.pad[port], g.rumble[port][0], g.rumble[port][1], 0xFFFFFFFFu);
}

void player_platform_shape(float aspect, unsigned quarter_turns)
{
    if (aspect > 0.0f) g.aspect = aspect;
    g.quarter_turns = quarter_turns & 3u;
}

void player_platform_frame(const void *pixels, unsigned width, unsigned height, size_t pitch)
{
    if (!pixels || !width || !height) return;
    if (!g.texture || g.texture_width != (int)width || g.texture_height != (int)height) {
        if (g.texture) SDL_DestroyTexture(g.texture);
        g.texture = SDL_CreateTexture(g.renderer, SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_STREAMING,
                                      (int)width, (int)height);
        g.texture_width = (int)width;
        g.texture_height = (int)height;
        g.have_picture = false;
        if (!g.texture) return;
        SDL_SetTextureScaleMode(g.texture, SDL_SCALEMODE_NEAREST);
        SDL_SetTextureBlendMode(g.texture, SDL_BLENDMODE_NONE);
    }
    /* The pitch tells SDL where each row starts; padding is skipped. */
    g.have_picture = SDL_UpdateTexture(g.texture, NULL, pixels, (int)pitch);
}

static void draw_message(int output_width, int output_height)
{
    if (!g.message[0]) return;
    if (g.message_until && SDL_GetTicks() >= g.message_until) {
        g.message[0] = 0;
        return;
    }
    float scale = output_height >= 720 ? (float)(output_height / 360) : 1.0f;
    int columns = (int)((float)output_width / (scale * SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE)) - 2;
    if (columns > MESSAGE_COLUMNS) columns = MESSAGE_COLUMNS;
    if (columns < 8) return;
    size_t length = strlen(g.message);
    int lines = (int)((length + (size_t)columns - 1) / (size_t)columns);
    float line_height = SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE + 2.0f;
    SDL_SetRenderScale(g.renderer, scale, scale);
    SDL_FRect box = {4.0f, (float)output_height / scale - 8.0f - line_height * (float)lines,
                     (float)(columns + 1) * SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE,
                     line_height * (float)lines + 4.0f};
    SDL_SetRenderDrawBlendMode(g.renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(g.renderer, 0, 0, 0, 200);
    SDL_RenderFillRect(g.renderer, &box);
    if (g.message_error) SDL_SetRenderDrawColor(g.renderer, 255, 120, 110, 255);
    else SDL_SetRenderDrawColor(g.renderer, 255, 255, 255, 255);
    for (int line = 0; line < lines; ++line) {
        char text[MESSAGE_COLUMNS + 1];
        snprintf(text, (size_t)columns + 1, "%s", g.message + (size_t)line * (size_t)columns);
        SDL_RenderDebugText(g.renderer, box.x + 4.0f, box.y + 3.0f + line_height * (float)line, text);
    }
    SDL_SetRenderScale(g.renderer, 1.0f, 1.0f);
}

void player_platform_present(void)
{
    int width = 0, height = 0;
    SDL_GetCurrentRenderOutputSize(g.renderer, &width, &height);
    SDL_SetRenderDrawColor(g.renderer, 0, 0, 0, 255);
    SDL_RenderClear(g.renderer);
    if (g.texture && g.have_picture && width > 0 && height > 0) {
        /* Fit the picture as it is seen, after rotation, into the window. */
        bool sideways = g.quarter_turns & 1u;
        float seen = sideways ? 1.0f / g.aspect : g.aspect;
        float box_width = (float)width, box_height = (float)width / seen;
        if (box_height > (float)height) {
            box_height = (float)height;
            box_width = box_height * seen;
        }
        /* The rectangle is given before rotation, around the same centre. */
        float draw_width = sideways ? box_height : box_width;
        float draw_height = sideways ? box_width : box_height;
        SDL_FRect target = {((float)width - draw_width) / 2.0f, ((float)height - draw_height) / 2.0f,
                            draw_width, draw_height};
        /* libretro turns counter-clockwise, SDL clockwise. */
        SDL_RenderTextureRotated(g.renderer, g.texture, NULL, &target,
                                 -90.0 * (double)g.quarter_turns, NULL, SDL_FLIP_NONE);
    }
    draw_message(width, height);
    if (g.snapshot[0]) {
        SDL_Surface *surface = SDL_RenderReadPixels(g.renderer, NULL);
        if (!surface || !SDL_SaveBMP(surface, g.snapshot))
            fprintf(stderr, "Cannot save %s: %s\n", g.snapshot, SDL_GetError());
        SDL_DestroySurface(surface);
        g.snapshot[0] = 0;
    }
    SDL_RenderPresent(g.renderer);
}

void player_platform_message(const char *text, unsigned milliseconds, bool error)
{
    snprintf(g.message, sizeof(g.message), "%s", text);
    for (char *c = g.message; *c; ++c)
        if ((unsigned char)*c < 32 || (unsigned char)*c > 126) *c = ' ';
    g.message_until = milliseconds ? SDL_GetTicks() + milliseconds : 0;
    g.message_error = error;
}

void player_platform_snapshot(const char *path) { snprintf(g.snapshot, sizeof(g.snapshot), "%s", path); }

void player_platform_fullscreen_toggle(void)
{
    bool fullscreen = (SDL_GetWindowFlags(g.window) & SDL_WINDOW_FULLSCREEN) != 0;
    SDL_SetWindowFullscreen(g.window, !fullscreen);
}

bool player_platform_audio_rate(double sample_rate)
{
    int rate = (int)(sample_rate + 0.5);
    if (rate < 8000 || rate > 192000) return false;
    SDL_AudioSpec spec = {SDL_AUDIO_S16, 2, rate};
    if (g.audio) {
        /* The device stays open; only the format of what is queued changes. */
        if (rate != g.audio_rate && !SDL_SetAudioStreamFormat(g.audio, &spec, NULL)) return false;
        g.audio_rate = rate;
        return true;
    }
    g.audio = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    if (!g.audio) return false;
    g.audio_rate = rate;
    return SDL_ResumeAudioStreamDevice(g.audio);
}

void player_platform_audio_queue(const int16_t *frames, size_t count)
{
    if (!g.audio || !count) return;
    int limit = g.audio_rate * 4 / 1000 * AUDIO_QUEUE_MS;
    int room = limit - SDL_GetAudioStreamQueued(g.audio);
    int bytes = (int)(count * 4);
    /* Whole frames only, and never past the limit: late audio is dropped. */
    if (bytes > room) bytes = room > 0 ? room & ~3 : 0;
    if (bytes > 0) SDL_PutAudioStreamData(g.audio, frames, bytes);
}

void player_platform_audio_clear(void)
{
    if (g.audio) SDL_ClearAudioStream(g.audio);
}

uint64_t player_platform_now(void) { return SDL_GetTicksNS(); }

void player_platform_sleep_until(uint64_t deadline)
{
    uint64_t now = SDL_GetTicksNS();
    if (deadline > now) SDL_DelayPrecise(deadline - now);
}
