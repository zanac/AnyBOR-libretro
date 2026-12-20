/* SPDX-License-Identifier: BSD-3-Clause
 * Copyright (c) 2026 Vanni Brutto */
#include "player_os.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>

static wchar_t *wide(const char *text)
{
    int count = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    wchar_t *out = count > 0 ? malloc((size_t)count * sizeof(*out)) : NULL;
    if (out && !MultiByteToWideChar(CP_UTF8, 0, text, -1, out, count)) {
        free(out);
        out = NULL;
    }
    return out;
}

FILE *player_os_fopen(const char *path, const char *mode)
{
    wchar_t *wpath = wide(path), *wmode = wide(mode);
    FILE *stream = wpath && wmode ? _wfopen(wpath, wmode) : NULL;
    free(wpath);
    free(wmode);
    return stream;
}

static bool make_dir(const char *path)
{
    wchar_t *wpath = wide(path);
    bool ok = wpath && (CreateDirectoryW(wpath, NULL) || GetLastError() == ERROR_ALREADY_EXISTS);
    free(wpath);
    return ok;
}

bool player_os_commit(FILE *stream, const char *temporary, const char *path)
{
    bool ok = !fflush(stream) && !_commit(_fileno(stream));
    ok = !fclose(stream) && ok;
    wchar_t *from = wide(temporary), *to = wide(path);
    ok = ok && from && to &&
         MoveFileExW(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!ok && from) DeleteFileW(from);
    free(from);
    free(to);
    return ok;
}

void player_os_remove(const char *path)
{
    wchar_t *wpath = wide(path);
    if (wpath) DeleteFileW(wpath);
    free(wpath);
}

bool player_os_app_dir(char *out, size_t size)
{
    wchar_t buffer[32768];
    DWORD length = GetModuleFileNameW(NULL, buffer, (DWORD)(sizeof(buffer) / sizeof(*buffer)));
    if (!length || length >= sizeof(buffer) / sizeof(*buffer)) return false;
    while (length && buffer[length - 1] != L'\\' && buffer[length - 1] != L'/') --length;
    if (length) --length;
    buffer[length] = 0;
    return WideCharToMultiByte(CP_UTF8, 0, buffer, -1, out, (int)size, NULL, NULL) > 0;
}

bool player_os_is_separator(char c) { return c == '\\' || c == '/'; }

void *player_os_library_open(const char *path, char *error, size_t error_size)
{
    wchar_t *wpath = wide(path);
    HMODULE module = wpath ? LoadLibraryExW(wpath, NULL, LOAD_WITH_ALTERED_SEARCH_PATH) : NULL;
    if (!module && error_size)
        snprintf(error, error_size, "LoadLibrary failed with error %lu", (unsigned long)GetLastError());
    free(wpath);
    return module;
}

void *player_os_library_symbol(void *library, const char *name)
{
    return (void *)(uintptr_t)GetProcAddress((HMODULE)library, name);
}

void player_os_library_close(void *library) { FreeLibrary((HMODULE)library); }

uint64_t player_os_thread(void) { return GetCurrentThreadId(); }

void player_os_sleep(unsigned milliseconds) { Sleep(milliseconds); }

#else
#include <dlfcn.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

FILE *player_os_fopen(const char *path, const char *mode) { return fopen(path, mode); }

static bool make_dir(const char *path)
{
    return !mkdir(path, 0777) || errno == EEXIST;
}

bool player_os_commit(FILE *stream, const char *temporary, const char *path)
{
    bool ok = !fflush(stream) && !fsync(fileno(stream));
    ok = !fclose(stream) && ok;
    ok = ok && !rename(temporary, path);
    if (!ok) remove(temporary);
    return ok;
}

void player_os_remove(const char *path) { remove(path); }

bool player_os_app_dir(char *out, size_t size)
{
    char buffer[4096];
#if defined(__APPLE__)
    uint32_t capacity = sizeof(buffer);
    char raw[4096];
    if (_NSGetExecutablePath(raw, &capacity) || !realpath(raw, buffer)) return false;
    size_t length = strlen(buffer);
#else
    ssize_t count = readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
    if (count <= 0) return false;
    size_t length = (size_t)count;
    buffer[length] = 0;
#endif
    while (length && buffer[length - 1] != '/') --length;
    if (length > 1) --length;
    if (length + 1 > size) return false;
    memcpy(out, buffer, length);
    out[length] = 0;
    return true;
}

bool player_os_is_separator(char c) { return c == '/'; }

void *player_os_library_open(const char *path, char *error, size_t error_size)
{
    void *library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!library && error_size) snprintf(error, error_size, "%s", dlerror());
    return library;
}

void *player_os_library_symbol(void *library, const char *name) { return dlsym(library, name); }

void player_os_library_close(void *library) { dlclose(library); }

uint64_t player_os_thread(void) { return (uint64_t)(uintptr_t)pthread_self(); }

void player_os_sleep(unsigned milliseconds) { usleep(milliseconds * 1000u); }
#endif

bool player_os_mkdirs(const char *path)
{
    size_t length = strlen(path);
    char *copy = malloc(length + 1);
    if (!copy) return false;
    memcpy(copy, path, length + 1);
    for (size_t i = 1; i < length; ++i) {
        if (!player_os_is_separator(copy[i]) || copy[i - 1] == ':') continue;
        char kept = copy[i];
        copy[i] = 0;
        make_dir(copy);
        copy[i] = kept;
    }
    bool ok = make_dir(copy);
    free(copy);
    return ok;
}
