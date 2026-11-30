/*
 * audio_convert.c - deterministic resampler and channel remap (E5b).
 *
 * The decoder hands interleaved s16 or f32 at its own rate/channels; the
 * device sink accepts interleaved float32 at the negotiated mix rate. The
 * mapping is exact integer arithmetic: output frame n samples the source at
 * n * src_rate / dst_rate, so a 60 s stream never accumulates a rounding
 * drift. Interpolation is linear between the two neighbouring source frames,
 * with one frame of history carried across write() calls. Channel handling is
 * explicit: mono duplicates, any->mono averages, 5.1 (FL FR FC LFE BL BR)
 * folds to stereo at -3 dB for center/surround (LFE dropped), otherwise the
 * common channels copy and extra destinations repeat the last channel.
 *
 * These functions are pure and thread-free: media_audio_test calls them with
 * synthetic tones and checks length, format, RMS and frequency.
 */
#include <math.h>
#include <string.h>

#include "audio_internal.h"

#define WN_AUDIO_MAX_CHANNELS 8

static float read_s16(const unsigned char *base, int32_t index, int32_t ch,
                      int32_t stride_bytes)
{
    const int16_t *frame = (const int16_t *)(const void *)base;
    return (float)frame[(size_t)index * (size_t)stride_bytes + (size_t)ch] *
           (1.0f / 32768.0f);
}

static float read_f32(const unsigned char *base, int32_t index, int32_t ch,
                      int32_t stride_bytes)
{
    const float *frame = (const float *)(const void *)base;
    return frame[(size_t)index * (size_t)stride_bytes + (size_t)ch];
}

static float clampf(float v)
{
    if (v > 1.0f) {
        return 1.0f;
    }
    if (v < -1.0f) {
        return -1.0f;
    }
    return v;
}

/* Reads one source frame and maps it to the destination channel layout. */
static void map_frame(const wn_audio_converter *c, const unsigned char *base,
                      int32_t index, float *out)
{
    float in[WN_AUDIO_MAX_CHANNELS];
    int32_t src = c->src_channels;
    int32_t dst = c->dst_channels;
    int32_t ch;
    if (index < 0) {
        index = 0;
    }
    for (ch = 0; ch < src && ch < WN_AUDIO_MAX_CHANNELS; ++ch) {
        if (c->src_format == WN_SAMPLE_S16) {
            in[ch] = read_s16(base, index, ch, src);
        } else {
            in[ch] = read_f32(base, index, ch, src);
        }
    }
    if (src == dst) {
        for (ch = 0; ch < dst; ++ch) {
            out[ch] = in[ch];
        }
        return;
    }
    if (src == 1) {
        for (ch = 0; ch < dst; ++ch) {
            out[ch] = in[0];
        }
        return;
    }
    if (dst == 1) {
        float sum = 0.0f;
        for (ch = 0; ch < src; ++ch) {
            sum += in[ch];
        }
        out[0] = sum / (float)src;
        return;
    }
    if (src == 6 && dst == 2) {
        const float fold = 0.70710678f;
        out[0] = in[0] + fold * in[2] + fold * in[4];
        out[1] = in[1] + fold * in[2] + fold * in[5];
        return;
    }
    for (ch = 0; ch < dst; ++ch) {
        if (ch < src) {
            out[ch] = in[ch];
        } else {
            out[ch] = in[src - 1];
        }
    }
}

void wn_media_audio_converter_init(wn_audio_converter *c, int32_t src_rate,
                                   int32_t src_channels, uint32_t src_format,
                                   int32_t dst_rate, int32_t dst_channels)
{
    if (c == NULL) {
        return;
    }
    memset(c, 0, sizeof(*c));
    c->src_rate = src_rate > 0 ? src_rate : 48000;
    c->src_channels = src_channels >= 1 ? src_channels : 1;
    if (c->src_channels > WN_AUDIO_MAX_CHANNELS) {
        c->src_channels = WN_AUDIO_MAX_CHANNELS;
    }
    c->dst_rate = dst_rate > 0 ? dst_rate : c->src_rate;
    c->dst_channels = dst_channels >= 1 ? dst_channels : 1;
    if (c->dst_channels > WN_AUDIO_MAX_CHANNELS) {
        c->dst_channels = WN_AUDIO_MAX_CHANNELS;
    }
    c->src_format = src_format == WN_SAMPLE_S16 ? WN_SAMPLE_S16
                                                : WN_SAMPLE_F32;
}

int32_t wn_media_audio_converter_capacity(const wn_audio_converter *c,
                                          int32_t src_frames)
{
    uint64_t frames;
    if (c == NULL || src_frames <= 0) {
        return 0;
    }
    frames = (uint64_t)src_frames * (uint64_t)c->dst_rate;
    frames = frames / (uint64_t)c->src_rate;
    return (int32_t)frames + 2;
}

int32_t wn_media_audio_convert(wn_audio_converter *c, const void *src,
                               int32_t src_frames, float *dst,
                               int32_t dst_capacity)
{
    const unsigned char *base = (const unsigned char *)src;
    int32_t produced = 0;
    int32_t ch;
    if (c == NULL || src == NULL || dst == NULL || src_frames <= 0 ||
        dst_capacity <= 0) {
        return 0;
    }
    for (;;) {
        /* Output frame n samples source position n * src_rate / dst_rate.
         * The numerator is exact; no accumulated error. */
        uint64_t num = c->out_index * (uint64_t)c->src_rate;
        uint64_t idx = num / (uint64_t)c->dst_rate;
        uint64_t rem = num % (uint64_t)c->dst_rate;
        float a[WN_AUDIO_MAX_CHANNELS];
        float b[WN_AUDIO_MAX_CHANNELS];
        float t;
        int32_t rel_a;
        int32_t rel_b;
        if (idx + 1 >= c->src_base + (uint64_t)src_frames) {
            break; /* the next source frame is not available yet */
        }
        if (produced >= dst_capacity) {
            break;
        }
        if (idx + 1 < c->src_base) {
            break; /* cannot happen with monotonic positions */
        }
        rel_a = (int32_t)(idx - c->src_base);
        rel_b = (int32_t)(idx + 1 - c->src_base);
        if (rel_a == -1) {
            for (ch = 0; ch < c->dst_channels; ++ch) {
                a[ch] = c->prev[ch];
            }
        } else {
            map_frame(c, base, rel_a, a);
        }
        map_frame(c, base, rel_b, b);
        t = (float)((double)rem / (double)c->dst_rate);
        for (ch = 0; ch < c->dst_channels; ++ch) {
            dst[(size_t)produced * (size_t)c->dst_channels + (size_t)ch] =
                clampf(a[ch] + (b[ch] - a[ch]) * t);
        }
        produced += 1;
        c->out_index += 1;
    }
    /* Remember the last source frame for interpolation across the boundary. */
    if (src_frames > 0) {
        map_frame(c, base, src_frames - 1, c->prev);
        c->have_prev = 1;
    }
    c->src_base += (uint64_t)src_frames;
    return produced;
}
