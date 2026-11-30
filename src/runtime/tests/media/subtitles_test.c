/*
 * subtitles_test.c - E7a SRT/WebVTT parser, offset and seek lookup.
 *
 * Inline fixtures only: no fixtures on disk except the temporary files this
 * test writes for the load-file, missing-file, corrupt-file and oversized-file
 * paths. Every successful parse is released, and the module's live object/byte
 * counters gate the repeated-load leak check.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "media/media_subtitles.h"
#include "webnative.h"

static int checks;
static int failures;

static void check(const char *label, int ok)
{
    checks += 1;
    if (!ok) {
        failures += 1;
    }
    printf("  %s %s\n", ok ? "[ok]" : "[FAIL]", label);
}

static int text_is(const wn_subtitle_cue *cue, const char *expected)
{
    size_t len = strlen(expected);
    return cue->text != NULL && cue->text_length == len &&
           memcmp(cue->text, expected, len) == 0 && cue->text[len] == '\0';
}

static int error_has(const char *needle)
{
    const char *error = wn_last_error();
    return error != NULL && strstr(error, needle) != NULL;
}

static int write_bytes(const char *path, const void *data, size_t size)
{
    FILE *file = fopen(path, "wb");
    size_t written;
    if (file == NULL) {
        return 0;
    }
    written = fwrite(data, 1, size, file);
    fclose(file);
    return written == size;
}

static int write_oversized(const char *path)
{
    FILE *file = fopen(path, "wb");
    int ok;
    if (file == NULL) {
        return 0;
    }
    ok = fseek(file, (long)WN_SUBTITLE_MAX_BYTES, SEEK_SET) == 0 &&
         fputc('x', file) != EOF;
    fclose(file);
    return ok;
}

static const char srt_simple[] =
    "1\n"
    "00:00:01,000 --> 00:00:03,500\n"
    "Hello\n"
    "world\n"
    "\n"
    "2\n"
    "00:00:04,000 --> 00:00:05,250\n"
    "Second line\n";

static const char vtt_simple[] =
    "WEBVTT - demo\n"
    "Kind: captions\n"
    "Language: en\n"
    "\n"
    "00:01.000 --> 00:02.500 align:start line:0%\n"
    "First\n"
    "\n"
    "00:01:02.500 --> 00:01:04.000\n"
    "Second\n";

static const char vtt_tight[] =
    "WEBVTT\n"
    "00:00.500 --> 00:01.000\n"
    "Tight\n";

static const char srt_bom_crlf[] =
    "\xEF\xBB\xBF" "3\r\n"
    "00:00:00,500 --> 00:00:02,000\r\n"
    "<i>A</i>\r\n"
    "<b>B</b>\r\n"
    "\r\n"
    "4\r\n"
    "00:00:03,000 --> 00:00:04,000\r\n"
    "<u>C</u> and <font>D</font>\r\n";

static const char srt_overlap[] =
    "1\n"
    "00:00:05,000 --> 00:00:07,000\n"
    "Late\n"
    "\n"
    "2\n"
    "00:00:01,000 --> 00:00:06,000\n"
    "Early\n"
    "\n"
    "3\n"
    "00:00:01,000 --> 00:00:02,000\n"
    "Tie A\n"
    "\n"
    "4\n"
    "00:00:05,000 --> 00:00:06,000\n"
    "Overlap late\n"
    "\n"
    "5\n"
    "00:00:06,500 --> 00:00:08,000\n"
    "After\n";

static const char srt_malformed[] =
    "1\n"
    "00:00:01,000 --> 00:00:02,000\n"
    "Good one\n"
    "\n"
    "2\n"
    "bad timing here\n"
    "Nope\n"
    "\n"
    "3\n"
    "00:00:04,000 --> 00:00:03,000\n"
    "Inverted\n"
    "\n"
    "4\n"
    "-00:00:01,000 --> 00:00:02,000\n"
    "Negative\n"
    "\n"
    "5\n"
    "00:00:05,000 --> 00:00:06,000\n"
    "\n"
    "6\n"
    "00:00:07,000 --> 00:00:08,000\n"
    "Good two\n";

static const char srt_window[] =
    "1\n"
    "00:00:01,000 --> 00:00:03,000\n"
    "Window\n";

static const char srt_seek[] =
    "1\n"
    "00:00:00,000 --> 00:00:02,000\n"
    "A\n"
    "\n"
    "2\n"
    "00:00:10,000 --> 00:00:12,000\n"
    "B\n"
    "\n"
    "3\n"
    "00:00:20,000 --> 00:00:22,000\n"
    "C\n";

static const char srt_file[] =
    "1\n"
    "00:00:00,250 --> 00:00:01,000\n"
    "File cue\n"
    "\n"
    "2\n"
    "00:00:02,000 --> 00:00:03,000\n"
    "File cue two\n";

static const unsigned char bad_utf8[] =
    "WEBVTT\n\n00:01.000 --> 00:02.000\n" "\xFF" "bad\n";

static const char nul_payload[] =
    "00:00:01,000 --> 00:00:02,000\nA\0B\n";

static const char no_cues[] = "not a subtitle\n";

#define US(seconds) ((int64_t)(seconds) * 1000000)

int main(void)
{
    wn_subtitles *subs;
    wn_subtitle_cue cue;
    wn_subtitle_cue cues[4];
    uint32_t total;
    int i;

    printf("subtitles_test: E7a SRT/WebVTT parser\n");

    /* --- SRT happy path ------------------------------------------------ */
    subs = wn_subtitles_parse(srt_simple, sizeof(srt_simple) - 1);
    check("srt parse", subs != NULL);
    check("srt format", wn_subtitles_format(subs) == WN_SUBTITLE_FORMAT_SRT);
    check("srt count", wn_subtitles_count(subs) == 2);
    check("srt no skipped", wn_subtitles_skipped(subs) == 0);
    check("srt no diagnostic", wn_subtitles_diagnostic(subs) == NULL);
    check("srt cue0", wn_subtitles_cue(subs, 0, &cue) == 1);
    check("srt cue0 start", cue.start_us == US(1));
    check("srt cue0 end", cue.end_us == 3500000);
    check("srt cue0 index", cue.index == 0);
    check("srt cue0 multiline text", text_is(&cue, "Hello\nworld"));
    check("srt cue0 text length", cue.text_length == 11);
    check("srt cue1", wn_subtitles_cue(subs, 1, &cue) == 1);
    check("srt cue1 start", cue.start_us == US(4));
    check("srt cue1 end", cue.end_us == 5250000);
    check("srt cue1 text", text_is(&cue, "Second line"));
    check("srt bad cue index", wn_subtitles_cue(subs, 7, &cue) == 0);
    check("srt active middle", wn_subtitles_active(subs, 2000000, 0, cues, 4) == 1);
    check("srt active text", text_is(&cues[0], "Hello\nworld"));
    check("srt end is exclusive", wn_subtitles_active(subs, 3500000, 0, cues, 4) == 0);
    check("srt second starts", wn_subtitles_active(subs, US(4), 0, cues, 4) == 1);
    check("srt next from zero", wn_subtitles_next(subs, 0, 0, &cue) == 1);
    check("srt next start", cue.start_us == US(1));
    check("srt next skips active start", wn_subtitles_next(subs, US(1), 0, &cue) == 1);
    check("srt next second cue", cue.start_us == US(4));
    wn_subtitles_free(subs);
    check("srt released", wn_subtitles_live_objects() == 0 &&
                              wn_subtitles_live_bytes() == 0);

    /* --- WebVTT happy path --------------------------------------------- */
    subs = wn_subtitles_parse(vtt_simple, sizeof(vtt_simple) - 1);
    check("vtt parse", subs != NULL);
    check("vtt format", wn_subtitles_format(subs) == WN_SUBTITLE_FORMAT_VTT);
    check("vtt count", wn_subtitles_count(subs) == 2);
    check("vtt no skipped", wn_subtitles_skipped(subs) == 0);
    check("vtt cue0", wn_subtitles_cue(subs, 0, &cue) == 1);
    check("vtt cue0 start", cue.start_us == US(1));
    check("vtt cue0 end", cue.end_us == 2500000);
    check("vtt cue0 text", text_is(&cue, "First"));
    check("vtt cue1", wn_subtitles_cue(subs, 1, &cue) == 1);
    check("vtt cue1 start", cue.start_us == 62500000);
    check("vtt cue1 end", cue.end_us == 64000000);
    check("vtt cue1 text", text_is(&cue, "Second"));
    check("vtt active", wn_subtitles_active(subs, 1500000, 0, cues, 4) == 1);
    check("vtt active text", text_is(&cues[0], "First"));
    check("vtt next", wn_subtitles_next(subs, 2500000, 0, &cue) == 1);
    check("vtt next start", cue.start_us == 62500000);
    wn_subtitles_free(subs);

    subs = wn_subtitles_parse(vtt_tight, sizeof(vtt_tight) - 1);
    check("vtt tight parse", subs != NULL);
    check("vtt tight format", wn_subtitles_format(subs) == WN_SUBTITLE_FORMAT_VTT);
    check("vtt tight count", wn_subtitles_count(subs) == 1);
    check("vtt tight start", wn_subtitles_cue(subs, 0, &cue) == 1 &&
                                  cue.start_us == 500000);
    wn_subtitles_free(subs);
    check("vtt released", wn_subtitles_live_objects() == 0 &&
                              wn_subtitles_live_bytes() == 0);

    /* --- BOM, CRLF, optional id, style tags ---------------------------- */
    subs = wn_subtitles_parse(srt_bom_crlf, sizeof(srt_bom_crlf) - 1);
    check("bom parse", subs != NULL);
    check("bom format", wn_subtitles_format(subs) == WN_SUBTITLE_FORMAT_SRT);
    check("bom count", wn_subtitles_count(subs) == 2);
    check("bom no skipped", wn_subtitles_skipped(subs) == 0);
    check("bom cue0", wn_subtitles_cue(subs, 0, &cue) == 1);
    check("bom cue0 strips tags", text_is(&cue, "A\nB"));
    check("bom cue1", wn_subtitles_cue(subs, 1, &cue) == 1);
    check("bom cue1 keeps other tags", text_is(&cue, "C and <font>D</font>"));
    wn_subtitles_free(subs);

    /* --- Overlapping cues, ordering, stable ties ----------------------- */
    subs = wn_subtitles_parse(srt_overlap, sizeof(srt_overlap) - 1);
    check("overlap parse", subs != NULL);
    check("overlap count", wn_subtitles_count(subs) == 5);
    check("overlap sorted 0", wn_subtitles_cue(subs, 0, &cue) == 1 &&
                                  text_is(&cue, "Early"));
    check("overlap sorted 1", wn_subtitles_cue(subs, 1, &cue) == 1 &&
                                  text_is(&cue, "Tie A"));
    check("overlap sorted 2", wn_subtitles_cue(subs, 2, &cue) == 1 &&
                                  text_is(&cue, "Late"));
    check("overlap sorted 3", wn_subtitles_cue(subs, 3, &cue) == 1 &&
                                  text_is(&cue, "Overlap late"));
    check("overlap sorted 4", wn_subtitles_cue(subs, 4, &cue) == 1 &&
                                  text_is(&cue, "After"));
    total = wn_subtitles_active(subs, 1500000, 0, cues, 4);
    check("overlap active at 1.5s", total == 2);
    check("overlap first active", text_is(&cues[0], "Early"));
    check("overlap tie stable", text_is(&cues[1], "Tie A"));
    total = wn_subtitles_active(subs, 5500000, 0, cues, 4);
    check("overlap three active", total == 3);
    check("overlap order 0", text_is(&cues[0], "Early"));
    check("overlap order 1", text_is(&cues[1], "Late"));
    check("overlap order 2", text_is(&cues[2], "Overlap late"));
    total = wn_subtitles_active(subs, 5500000, 0, cues, 2);
    check("overlap capacity total", total == 3);
    check("overlap capacity 0", text_is(&cues[0], "Early"));
    check("overlap capacity 1", text_is(&cues[1], "Late"));
    check("overlap count only",
          wn_subtitles_active(subs, 5500000, 0, NULL, 0) == 3);
    total = wn_subtitles_active(subs, US(6), 0, cues, 4);
    check("overlap end exclusive", total == 1);
    check("overlap end keeps long cue", text_is(&cues[0], "Late"));
    check("overlap none at 8s",
          wn_subtitles_active(subs, US(8), 0, cues, 4) == 0);
    check("overlap none at 0",
          wn_subtitles_active(subs, 0, 0, cues, 4) == 0);
    wn_subtitles_free(subs);

    /* --- Malformed cues are skipped and counted ------------------------ */
    subs = wn_subtitles_parse(srt_malformed, sizeof(srt_malformed) - 1);
    check("malformed parse", subs != NULL);
    check("malformed count", wn_subtitles_count(subs) == 2);
    check("malformed skipped", wn_subtitles_skipped(subs) == 4);
    check("malformed diagnostic", wn_subtitles_diagnostic(subs) != NULL);
    check("malformed diagnostic line",
          wn_subtitles_diagnostic(subs) != NULL &&
              strstr(wn_subtitles_diagnostic(subs), "line 6") != NULL);
    check("malformed cue0", wn_subtitles_cue(subs, 0, &cue) == 1 &&
                                text_is(&cue, "Good one"));
    check("malformed cue1", wn_subtitles_cue(subs, 1, &cue) == 1 &&
                                text_is(&cue, "Good two"));
    check("malformed lookup", wn_subtitles_active(subs, 1500000, 0, cues, 4) == 1);
    check("malformed lookup text", text_is(&cues[0], "Good one"));
    wn_subtitles_free(subs);
    check("malformed released", wn_subtitles_live_objects() == 0 &&
                                    wn_subtitles_live_bytes() == 0);

    /* --- Exact boundaries and signed offsets -------------------------- */
    subs = wn_subtitles_parse(srt_window, sizeof(srt_window) - 1);
    check("window parse", subs != NULL);
    check("window before start",
          wn_subtitles_active(subs, 999999, 0, cues, 4) == 0);
    check("window start inclusive",
          wn_subtitles_active(subs, US(1), 0, cues, 4) == 1);
    check("window last microsecond",
          wn_subtitles_active(subs, 2999999, 0, cues, 4) == 1);
    check("window end exclusive",
          wn_subtitles_active(subs, US(3), 0, cues, 4) == 0);
    check("delay before window",
          wn_subtitles_active(subs, 1500000, US(1), cues, 4) == 0);
    check("delay last microsecond",
          wn_subtitles_active(subs, 1999999, US(1), cues, 4) == 0);
    check("delay start", wn_subtitles_active(subs, 2000000, US(1), cues, 4) == 1);
    check("delay last", wn_subtitles_active(subs, 3999999, US(1), cues, 4) == 1);
    check("delay past end",
          wn_subtitles_active(subs, 4000000, US(1), cues, 4) == 0);
    check("advance shows cue early",
          wn_subtitles_active(subs, 0, -US(1), cues, 4) == 1);
    check("advance at one second",
          wn_subtitles_active(subs, US(1), -US(1), cues, 4) == 1);
    check("advance last",
          wn_subtitles_active(subs, 1999999, -US(1), cues, 4) == 1);
    check("advance end",
          wn_subtitles_active(subs, 2000000, -US(1), cues, 4) == 0);
    check("advance past end",
          wn_subtitles_active(subs, 3999999, -US(1), cues, 4) == 0);
    check("advance two seconds",
          wn_subtitles_active(subs, 3000000, -US(2), cues, 4) == 0);
    check("next with delay", wn_subtitles_next(subs, 0, US(1), &cue) == 1 &&
                                 cue.start_us == US(1));
    check("next with advance", wn_subtitles_next(subs, 3000000, -US(1), &cue) == 0);
    check("ms to us positive", WN_SUBTITLE_MS_TO_US(500) == 500000);
    check("ms to us negative", WN_SUBTITLE_MS_TO_US(-250) == -250000);
    wn_subtitles_free(subs);

    /* --- Seek correctness --------------------------------------------- */
    subs = wn_subtitles_parse(srt_seek, sizeof(srt_seek) - 1);
    check("seek parse", subs != NULL);
    check("seek count", wn_subtitles_count(subs) == 3);
    check("seek at zero", wn_subtitles_active(subs, 0, 0, cues, 4) == 1 &&
                              text_is(&cues[0], "A"));
    check("seek first", wn_subtitles_active(subs, US(1), 0, cues, 4) == 1 &&
                            text_is(&cues[0], "A"));
    check("seek middle", wn_subtitles_active(subs, US(11), 0, cues, 4) == 1 &&
                             text_is(&cues[0], "B"));
    check("seek end", wn_subtitles_active(subs, US(21), 0, cues, 4) == 1 &&
                          text_is(&cues[0], "C"));
    check("seek past end",
          wn_subtitles_active(subs, US(22), 0, cues, 4) == 0);
    check("seek gap", wn_subtitles_active(subs, 2500000, 0, cues, 4) == 0);
    check("seek jump middle",
          wn_subtitles_active(subs, US(11), 0, cues, 4) == 1 &&
              text_is(&cues[0], "B"));
    check("seek jump just before",
          wn_subtitles_active(subs, 19999999, 0, cues, 4) == 0);
    check("seek jump exact", wn_subtitles_active(subs, US(20), 0, cues, 4) == 1 &&
                                 text_is(&cues[0], "C"));
    check("next from zero", wn_subtitles_next(subs, 0, 0, &cue) == 1 &&
                                cue.start_us == US(10));
    check("next at cue start", wn_subtitles_next(subs, US(10), 0, &cue) == 1 &&
                                   cue.start_us == US(20));
    check("next while active", wn_subtitles_next(subs, US(11), 0, &cue) == 1 &&
                                   cue.start_us == US(20));
    check("next at end", wn_subtitles_next(subs, US(22), 0, &cue) == 0);
    check("next with negative offset",
          wn_subtitles_next(subs, US(1), 0, &cue) == 1 &&
              cue.start_us == US(10));
    check("next with advance offset",
          wn_subtitles_next(subs, 0, -US(10), &cue) == 1 &&
              cue.start_us == US(20));
    wn_subtitles_free(subs);
    check("seek released", wn_subtitles_live_objects() == 0 &&
                               wn_subtitles_live_bytes() == 0);

    /* --- File load, missing, corrupt, oversized ----------------------- */
    remove("subtitles_fixture.srt");
    remove("subtitles_oversized.srt");
    remove("subtitles_missing.srt");
    check("write fixture", write_bytes("subtitles_fixture.srt", srt_file,
                                       sizeof(srt_file) - 1));
    subs = wn_subtitles_load_file("subtitles_fixture.srt");
    check("file load", subs != NULL);
    check("file count", wn_subtitles_count(subs) == 2);
    check("file format", wn_subtitles_format(subs) == WN_SUBTITLE_FORMAT_SRT);
    check("file live object", wn_subtitles_live_objects() == 1);
    check("file live bytes", wn_subtitles_live_bytes() > 0);
    check("file cue text", wn_subtitles_cue(subs, 0, &cue) == 1 &&
                               text_is(&cue, "File cue"));
    wn_subtitles_free(subs);
    check("file released", wn_subtitles_live_objects() == 0 &&
                               wn_subtitles_live_bytes() == 0);

    subs = wn_subtitles_load_file("subtitles_missing.srt");
    check("missing file refused", subs == NULL);
    check("missing file error", error_has("cannot open"));

    subs = wn_subtitles_load_file(NULL);
    check("null path refused", subs == NULL && error_has("empty"));

    subs = wn_subtitles_load_file("");
    check("empty path refused", subs == NULL && error_has("empty"));

    subs = wn_subtitles_parse(bad_utf8, sizeof(bad_utf8) - 1);
    check("bad utf8 refused", subs == NULL);
    check("bad utf8 error", error_has("UTF-8"));

    subs = wn_subtitles_parse(nul_payload, sizeof(nul_payload) - 1);
    check("nul byte refused", subs == NULL);
    check("nul byte error", error_has("NUL"));

    subs = wn_subtitles_parse("", 0);
    check("empty refused", subs == NULL && error_has("empty"));

    subs = wn_subtitles_parse(srt_simple, (size_t)WN_SUBTITLE_MAX_BYTES + 1);
    check("oversized parse refused", subs == NULL);
    check("oversized parse error", error_has("exceeds"));

    check("write oversized fixture", write_oversized("subtitles_oversized.srt"));
    subs = wn_subtitles_load_file("subtitles_oversized.srt");
    check("oversized file refused", subs == NULL);
    check("oversized file error", error_has("exceeds"));

    subs = wn_subtitles_parse(no_cues, sizeof(no_cues) - 1);
    check("no cues refused", subs == NULL);
    check("no cues error", error_has("no cues"));

    subs = wn_subtitles_parse("WEBVTT\n", 7);
    check("empty vtt refused", subs == NULL && error_has("no cues"));

    check("no live after failures", wn_subtitles_live_objects() == 0 &&
                                       wn_subtitles_live_bytes() == 0);

    /* --- Repeated load/free leak gate --------------------------------- */
    for (i = 0; i < 64; ++i) {
        subs = wn_subtitles_load_file("subtitles_fixture.srt");
        if (subs == NULL) {
            break;
        }
        wn_subtitles_free(subs);
    }
    check("repeated file load", i == 64);
    check("repeated file load no leak", wn_subtitles_live_objects() == 0 &&
                                            wn_subtitles_live_bytes() == 0);

    for (i = 0; i < 64; ++i) {
        subs = wn_subtitles_parse(srt_overlap, sizeof(srt_overlap) - 1);
        if (subs == NULL) {
            break;
        }
        wn_subtitles_free(subs);
    }
    check("repeated memory parse", i == 64);
    check("repeated memory parse no leak", wn_subtitles_live_objects() == 0 &&
                                              wn_subtitles_live_bytes() == 0);

    for (i = 0; i < 32; ++i) {
        subs = wn_subtitles_parse(bad_utf8, sizeof(bad_utf8) - 1);
        if (subs != NULL) {
            wn_subtitles_free(subs);
            break;
        }
    }
    check("repeated failure", i == 32);
    check("repeated failure no leak", wn_subtitles_live_objects() == 0 &&
                                         wn_subtitles_live_bytes() == 0);

    wn_subtitles_free(NULL);
    check("free null is safe", wn_subtitles_live_objects() == 0 &&
                                   wn_subtitles_live_bytes() == 0);
    check("null accessors", wn_subtitles_format(NULL) == WN_SUBTITLE_FORMAT_NONE &&
                                wn_subtitles_count(NULL) == 0 &&
                                wn_subtitles_skipped(NULL) == 0 &&
                                wn_subtitles_diagnostic(NULL) == NULL &&
                                wn_subtitles_active(NULL, 0, 0, NULL, 0) == 0 &&
                                wn_subtitles_next(NULL, 0, 0, &cue) == 0);

    check("remove fixture", remove("subtitles_fixture.srt") == 0);
    check("remove oversized fixture", remove("subtitles_oversized.srt") == 0);

    printf("subtitles_test: %s (%d checks)\n",
           failures == 0 ? "PASS" : "FAIL", checks);
    return failures == 0 ? 0 : 1;
}
