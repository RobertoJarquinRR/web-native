/*
 * io.c - subtitle file loading and object teardown.
 *
 * The file path uses the engine's ANSI/UTF-8 convention and the same 16 MiB
 * cap as the memory parser; a short read is an error, not a truncated parse.
 */
#include "media/subtitles/subtitles_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "webnative.h"
#include "wn_internal.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

wn_subtitle_load_status wn_subtitles_load_file_ex(const char *path_utf8,
                                                  wn_subtitles **out)
{
    wn_subtitles *subtitles;
    char *buffer;
    size_t size;

    if (out != NULL) {
        *out = NULL;
    }
    wn_clear_error();
    if (path_utf8 == NULL || path_utf8[0] == '\0') {
        wn_set_error("subtitle path is empty");
        return WN_SUBTITLE_LOAD_INVALID;
    }
#if defined(_WIN32)
    {
        HANDLE file;
        LARGE_INTEGER length;
        uint64_t total_read = 0;

        file = CreateFileA(path_utf8, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (file == INVALID_HANDLE_VALUE) {
            wn_set_error("cannot open subtitle file '%s'", path_utf8);
            return WN_SUBTITLE_LOAD_IO;
        }
        if (!GetFileSizeEx(file, &length) || length.QuadPart <= 0) {
            CloseHandle(file);
            wn_set_error("cannot read subtitle file '%s'", path_utf8);
            return WN_SUBTITLE_LOAD_IO;
        }
        if ((uint64_t)length.QuadPart > (uint64_t)WN_SUBTITLE_MAX_BYTES) {
            CloseHandle(file);
            wn_set_error("subtitle file exceeds %u bytes",
                         (unsigned)WN_SUBTITLE_MAX_BYTES);
            return WN_SUBTITLE_LOAD_PARSE;
        }
        size = (size_t)length.QuadPart;
        buffer = (char *)subs_pool_alloc(size);
        if (buffer == NULL) {
            CloseHandle(file);
            wn_set_error("out of memory reading subtitle file");
            return WN_SUBTITLE_LOAD_MEMORY;
        }
        while (total_read < (uint64_t)size) {
            uint64_t remaining = (uint64_t)size - total_read;
            DWORD want = (DWORD)(remaining > 0x7FFFFFFFu ? 0x7FFFFFFFu
                                                         : remaining);
            DWORD chunk = 0;
            if (!ReadFile(file, buffer + (size_t)total_read, want, &chunk,
                          NULL) ||
                chunk == 0) {
                break;
            }
            total_read += (uint64_t)chunk;
        }
        CloseHandle(file);
        if (total_read != (uint64_t)size) {
            subs_pool_release(buffer, size);
            wn_set_error("cannot read subtitle file '%s'", path_utf8);
            return WN_SUBTITLE_LOAD_IO;
        }
    }
#else
    {
        FILE *file = fopen(path_utf8, "rb");
        long length;
        if (file == NULL) {
            wn_set_error("cannot open subtitle file '%s'", path_utf8);
            return WN_SUBTITLE_LOAD_IO;
        }
        if (fseek(file, 0, SEEK_END) != 0 ||
            (length = ftell(file)) <= 0 || fseek(file, 0, SEEK_SET) != 0) {
            fclose(file);
            wn_set_error("cannot read subtitle file '%s'", path_utf8);
            return WN_SUBTITLE_LOAD_IO;
        }
        if ((unsigned long)length > (unsigned long)WN_SUBTITLE_MAX_BYTES) {
            fclose(file);
            wn_set_error("subtitle file exceeds %u bytes",
                         (unsigned)WN_SUBTITLE_MAX_BYTES);
            return WN_SUBTITLE_LOAD_PARSE;
        }
        size = (size_t)length;
        buffer = (char *)subs_pool_alloc(size);
        if (buffer == NULL) {
            fclose(file);
            wn_set_error("out of memory reading subtitle file");
            return WN_SUBTITLE_LOAD_MEMORY;
        }
        if (fread(buffer, 1, size, file) != size) {
            subs_pool_release(buffer, size);
            fclose(file);
            wn_set_error("cannot read subtitle file '%s'", path_utf8);
            return WN_SUBTITLE_LOAD_IO;
        }
        fclose(file);
    }
#endif

    subtitles = wn_subtitles_parse(buffer, size);
    subs_pool_release(buffer, size);
    if (subtitles == NULL) {
        const char *error = wn_last_error();
        if (error != NULL && strstr(error, "out of memory") != NULL) {
            return WN_SUBTITLE_LOAD_MEMORY;
        }
        return WN_SUBTITLE_LOAD_PARSE;
    }
    if (out != NULL) {
        *out = subtitles;
    }
    return WN_SUBTITLE_LOAD_OK;
}

wn_subtitles *wn_subtitles_load_file(const char *path_utf8)
{
    wn_subtitles *subtitles = NULL;
    (void)wn_subtitles_load_file_ex(path_utf8, &subtitles);
    return subtitles;
}

void wn_subtitles_free(wn_subtitles *subtitles)
{
    if (subtitles == NULL) {
        return;
    }
    subs_pool_release(subtitles->cues,
                      (size_t)subtitles->capacity * sizeof(wn_subtitle_entry));
    subs_pool_release(subtitles->text, subtitles->text_capacity);
    subs_pool_object_released();
    subs_pool_release(subtitles, sizeof(*subtitles));
}
