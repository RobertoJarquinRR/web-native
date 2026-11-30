/*
 * support.c - small shared helpers for the runtime_r2 tool.
 *
 * Timing, JSON string escaping and size parsing are used by more than one
 * report shape, so they live here instead of being duplicated per module.
 */
#include "tools/runtime/runtime_private.h"

#include <stdlib.h>
#include <string.h>

double r2_now_ms(void)
{
    LARGE_INTEGER freq, tick;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&tick);
    return (double)tick.QuadPart * 1000.0 / (double)freq.QuadPart;
}


void r2_json_escape(FILE *f, const char *text)
{
    fputc('"', f);
    for (const char *p = text; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c == '"' || c == '\\') {
            fputc('\\', f);
            fputc(c, f);
        } else if (c < 0x20) {
            fprintf(f, "\\u%04x", c);
        } else {
            fputc(c, f);
        }
    }
    fputc('"', f);
}

int r2_parse_size(const char *text, int *w, int *h)
{
    int a = 0, b = 0;
    if (sscanf(text, "%dx%d", &a, &b) != 2) {
        return 1;
    }
    if (a <= 0 || b <= 0 || a > 16384 || b > 16384) {
        return 1;
    }
    *w = a;
    *h = b;
    return 0;
}
