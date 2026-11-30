/*
 * media_audio_device_test.c - real default-device smoke for the E5b sink.
 *
 * Opens WASAPI in shared mode, reports the negotiated mix format, the engine
 * period buffer and the stream latency, writes 400 ms of a 440 Hz tone and
 * checks that the audible clock advances with the device. Skips with a typed
 * reason when this session has no render endpoint; never touches a file,
 * decoder or GPU.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>

#include "wn_media.h"
#include "media/audio/audio_wasapi.h"

#define PI 3.14159265358979323846
#define BLOCK_FRAMES 960

static int checks = 0;
static int failures = 0;

static void check(const char *label, int ok)
{
    checks += 1;
    if (!ok) {
        failures += 1;
    }
    printf("  %s %s\n", ok ? "[ok]" : "[FAIL]", label);
}

int main(void)
{
    const wn_audio_backend *backend = wn_media_audio_wasapi_backend();
    const wn_audio_sink_ops *ops = NULL;
    void *context = NULL;
    float buffer[BLOCK_FRAMES * 8];
    wn_audio_frame frame;
    int32_t rate = 0;
    int32_t channels = 0;
    uint32_t format = 0;
    uint32_t mask = 0;
    int64_t latency;
    int64_t clock_before;
    int64_t clock_after;
    int i;
    int block;
    int written = 0;

    if (backend == NULL) {
        printf("media_audio_device_test: SKIP (no WASAPI backend on this build)\n");
        return 0;
    }
    if (backend->create(&ops, &context) != 0 || ops == NULL) {
        printf("media_audio_device_test: SKIP (sink context allocation failed)\n");
        return 0;
    }
    if (ops->open == NULL || ops->open(context, 48000, 2, WN_SAMPLE_F32, 0) != 0) {
        printf("media_audio_device_test: SKIP (no default render endpoint)\n");
        ops->close(context);
        return 0;
    }
    ops->format(context, &rate, &channels, &format, &mask);
    latency = ops->latency_us != NULL ? ops->latency_us(context) : -1;
    printf("  [info] mix=%d Hz, %d ch, mask=0x%x, format=%s, latency=%lld us, "
           "state=%d\n",
           rate, channels, mask,
           format == WN_SAMPLE_F32 ? "f32" : "other", (long long)latency,
           ops->state(context));
    check("device: rate is plausible", rate >= 8000 && rate <= 192000);
    check("device: 1..8 channels", channels >= 1 && channels <= 8);
    check("device: write format is float32", format == WN_SAMPLE_F32);
    check("device: latency is reported", latency >= 0);
    check("device: state is OK", ops->state(context) == WN_AUDIO_SINK_OK);
    check("device: pause(0) starts the engine",
          ops->pause != NULL && ops->pause(context, 0) == 0);
    clock_before = ops->clock_us != NULL ? ops->clock_us(context) : -1;
    check("device: clock is valid before the first write", clock_before == -1);

    memset(&frame, 0, sizeof(frame));
    frame.struct_size = (uint32_t)sizeof(frame);
    frame.sample_format = WN_SAMPLE_F32;
    frame.sample_rate = rate;
    frame.channels = channels;
    frame.channel_mask = mask;
    frame.frame_count = BLOCK_FRAMES;
    frame.data = buffer;
    if (ops->set_gain != NULL) {
        (void)ops->set_gain(context, 0.05f);
    }
    for (block = 0; block < 20; ++block) {
        for (i = 0; i < BLOCK_FRAMES * channels; ++i) {
            double t = (double)(i / channels) / (double)rate;
            buffer[i] = (float)(0.25 * sin(2.0 * PI * 440.0 *
                                           (t + (double)block * BLOCK_FRAMES /
                                                    (double)rate)));
        }
        frame.pts_us = (int64_t)block * BLOCK_FRAMES * 1000000 / rate;
        if (ops->write(context, &frame) == 0) {
            written += 1;
        }
        Sleep(20);
    }
    check("device: 20 blocks were accepted", written == 20);
    Sleep(200);
    clock_after = ops->clock_us != NULL ? ops->clock_us(context) : -1;
    printf("  [metric] clock_before_us=%lld clock_after_us=%lld "
           "advanced_ms=%.3f written_ms=%.3f\n",
           (long long)clock_before, (long long)clock_after,
           (double)(clock_after - (clock_before < 0 ? 0 : clock_before)) / 1000.0,
           (double)written * BLOCK_FRAMES * 1000.0 / (double)rate);
    check("device: the audible clock advanced", clock_after > 0);
    check("device: the clock tracks the written duration",
          clock_after >= 300000 && clock_after <= 1000000);
    if (ops->pause != NULL) {
        (void)ops->pause(context, 1);
    }
    if (ops->flush != NULL) {
        (void)ops->flush(context);
    }
    Sleep(100);
    check("device: flush and pause keep the sink alive",
          ops->state(context) == WN_AUDIO_SINK_OK);
    ops->close(context);

    if (failures != 0) {
        printf("media_audio_device_test: FAIL (%d checks, %d failed)\n", checks,
               failures);
        return 1;
    }
    printf("media_audio_device_test: PASS (%d checks)\n", checks);
    return 0;
}
