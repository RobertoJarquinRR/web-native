/*
 * wn_blob_map.c - read-only file mapping for the .wnui loader.
 *
 * Moved verbatim out of wn_blob.c so the validator stays under its reviewed
 * file-size ceiling. Windows uses CreateFileMapping; every other platform reads
 * the file into a malloc'd buffer.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "document/wn_blob_map.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

int wn_blob_map_open(WnBlobMap *map, const char *path)
{
    memset(map, 0, sizeof(*map));
#if defined(_WIN32)
    {
        HANDLE file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                                  FILE_ATTRIBUTE_NORMAL, NULL);
        LARGE_INTEGER length;
        HANDLE mapping;
        if (file == INVALID_HANDLE_VALUE) {
            return 1;
        }
        if (!GetFileSizeEx(file, &length) || length.QuadPart <= 0 ||
            (uint64_t)length.QuadPart > (uint64_t)(size_t)-1) {
            CloseHandle(file);
            return 1;
        }
        mapping = CreateFileMappingA(file, NULL, PAGE_READONLY, 0, 0, NULL);
        CloseHandle(file);
        if (mapping == NULL) {
            return 1;
        }
        map->data = (const unsigned char *)MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
        if (map->data == NULL) {
            CloseHandle(mapping);
            return 1;
        }
        map->mapping = (void *)map->data;
        map->mapping_handle = (void *)mapping;
        map->size = (size_t)length.QuadPart;
        return 0;
    }
#else
    {
        FILE *file = fopen(path, "rb");
        long length;
        unsigned char *buffer;
        if (file == NULL) {
            return 1;
        }
        if (fseek(file, 0, SEEK_END) != 0 || (length = ftell(file)) <= 0 ||
            fseek(file, 0, SEEK_SET) != 0) {
            fclose(file);
            return 1;
        }
        buffer = (unsigned char *)malloc((size_t)length);
        if (buffer == NULL || fread(buffer, 1, (size_t)length, file) != (size_t)length) {
            free(buffer);
            fclose(file);
            return 1;
        }
        fclose(file);
        map->data = buffer;
        map->mapping = buffer;
        map->size = (size_t)length;
        return 0;
    }
#endif
}

void wn_blob_map_close(WnBlobMap *map)
{
#if defined(_WIN32)
    if (map->mapping != NULL) {
        UnmapViewOfFile(map->mapping);
    }
    if (map->mapping_handle != NULL) {
        CloseHandle((HANDLE)map->mapping_handle);
    }
#else
    free(map->mapping);
#endif
    memset(map, 0, sizeof(*map));
}
