/*
 * Copyright (C) 2026 M. Glargaard, aka graybox
 *
 * This software is provided "as-is", without any express or implied
 * warranty. In no event will the authors be held liable for any damages
 * arising from the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not
 *    claim that you wrote the original software. If you use this software
 *    in a product, an acknowledgment in the product documentation would
 *    be appreciated but is not required.
 *
 * 2. Altered source versions must be plainly marked as such, and must not
 *    be misrepresented as being the original software.
 *
 * 3. This notice may not be removed or altered from any source distribution.
 */
 //wavplay.c
/*
 * Tiny WAV player using audio.c.
 *
 *   wavplay [-q] [-r N] [-b pulse|oss|tinyalsa] file.wav
 *   wavplay -b oss - < file.wav
 *
 *   -q      quiet: no messages from wavplay
 *   -r N    play N times, gapless; N < 1 (e.g. -1): until stopped
 *           (files only, not stdin)
 *   -b B    use only this audio backend
 *
 * Plays uncompressed PCM WAV, 8 or 16 bit, mono or stereo, any rate.
 * Audio is always handed to audio_write() as S16 interleaved stereo.
 * Ctrl-C stops at once; a second Ctrl-C kills the program.
 */
#define _POSIX_C_SOURCE 200809L

#include "audio/audio.h"

#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BLOCK_FRAMES 1024

static volatile sig_atomic_t stop;

static void on_signal(int sig) {
    stop = 1;
    signal(sig, SIG_DFL);   /* a second Ctrl-C kills the program */
}

static uint32_t le32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static unsigned le16(const unsigned char *p) {
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}

/* Skip n bytes; works on pipes too. */
static int skip(FILE *f, uint32_t n) {
    while (n--)
        if (getc(f) == EOF)
            return -1;
    return 0;
}

struct wav {
    unsigned channels;
    unsigned bits;
    uint32_t rate;
    uint32_t data_bytes;    /* 0xFFFFFFFF or 0: play until EOF */
};

static int wav_open(FILE *f, struct wav *w) {
    unsigned char h[12], c[8], fmt[40];
    int have_fmt = 0;

    if (fread(h, 1, 12, f) != 12 ||
        memcmp(h, "RIFF", 4) != 0 || memcmp(h + 8, "WAVE", 4) != 0) {
        fprintf(stderr, "wavplay: not a RIFF/WAVE file\n");
        return -1;
    }

    for (;;) {
        uint32_t size;

        if (fread(c, 1, 8, f) != 8) {
            fprintf(stderr, "wavplay: no data chunk\n");
            return -1;
        }
        size = le32(c + 4);

        if (memcmp(c, "fmt ", 4) == 0) {
            uint32_t n = size < sizeof(fmt) ? size : sizeof(fmt);
            unsigned tag;

            if (size < 16 || fread(fmt, 1, n, f) != n ||
                skip(f, size - n + (size & 1)) < 0)
                return -1;

            tag = le16(fmt);
            if (tag == 0xFFFE && n >= 26)       /* WAVE_FORMAT_EXTENSIBLE */
                tag = le16(fmt + 24);
            w->channels = le16(fmt + 2);
            w->rate = le32(fmt + 4);
            w->bits = le16(fmt + 14);

            if (tag != 1) {
                fprintf(stderr, "wavplay: only uncompressed PCM is supported\n");
                return -1;
            }
            if ((w->bits != 8 && w->bits != 16) ||
                (w->channels != 1 && w->channels != 2) || w->rate == 0) {
                fprintf(stderr, "wavplay: unsupported format: %u ch, %u bit\n",
                        w->channels, w->bits);
                return -1;
            }
            have_fmt = 1;
        } else if (memcmp(c, "data", 4) == 0) {
            if (!have_fmt) {
                fprintf(stderr, "wavplay: data chunk before fmt chunk\n");
                return -1;
            }
            w->data_bytes = size;
            return 0;
        } else if (skip(f, size + (size & 1)) < 0) {    /* chunks are padded */
            return -1;
        }
    }
}

static int parse_backend(const char *s, enum audio_backend *b) {
    if (strcmp(s, "pulse") == 0)
        *b = AUDIO_BACKEND_PULSE;
    else if (strcmp(s, "oss") == 0)
        *b = AUDIO_BACKEND_OSS;
    else if (strcmp(s, "tinyalsa") == 0)
        *b = AUDIO_BACKEND_TINYALSA;
    else
        return -1;
    return 0;
}

static void usage(void) {
    fprintf(stderr, "usage: wavplay [-q] [-r N] [-b pulse|oss|tinyalsa] file.wav|-\n");
}

int main(int argc, char **argv) {
    static unsigned char in[BLOCK_FRAMES * 4];
    static int16_t out[BLOCK_FRAMES * 2];
    enum audio_backend backend = AUDIO_BACKEND_NONE;
    const char *path = NULL;
    struct wav w;
    FILE *f;
    size_t in_frame;
    uint32_t left;
    long repeat = 1, pass = 0, data_pos;
    int unlimited, quiet = 0, i, rc = 0;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-q") == 0) {
            quiet = 1;
        } else if (strcmp(argv[i], "-r") == 0 && i + 1 < argc) {
            char *end;
            repeat = strtol(argv[++i], &end, 10);
            if (*end != '\0' || end == argv[i]) {
                usage();
                return 2;
            }
        } else if (strcmp(argv[i], "-b") == 0 && i + 1 < argc) {
            if (parse_backend(argv[++i], &backend) < 0) {
                usage();
                return 2;
            }
        } else if (!path) {
            path = argv[i];
        } else {
            usage();
            return 2;
        }
    }
    if (!path) {
        usage();
        return 2;
    }

    f = strcmp(path, "-") == 0 ? stdin : fopen(path, "rb");
    if (!f) {
        perror(path);
        return 1;
    }
    if (wav_open(f, &w) < 0) {
        if (f != stdin)
            fclose(f);
        return 1;
    }

    if (!quiet)
        fprintf(stderr, "wavplay: %s: %u Hz, %u bit, %s\n", path,
                (unsigned)w.rate, w.bits, w.channels == 1 ? "mono" : "stereo");
    data_pos = ftell(f);      /* -1 on pipes: no repeats there */

    if ((backend == AUDIO_BACKEND_NONE ? audio_init((int)w.rate, 2)
                                       : audio_init_backend(backend, (int)w.rate, 2)) < 0) {
        fprintf(stderr, "wavplay: no audio output (backend compiled in?)\n");
        if (f != stdin)
            fclose(f);
        return 1;
    }

    /*
     * sigaction, not signal(): same behaviour on glibc, musl and uClibc.
     * No SA_RESTART, so a blocked read returns on Ctrl-C.
     */
    {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = on_signal;
        sa.sa_flags = 0;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGINT, &sa, NULL);
        sigaction(SIGTERM, &sa, NULL);
    }

    in_frame = (size_t)w.channels * (w.bits / 8);
    unlimited = w.data_bytes == 0 || w.data_bytes == 0xFFFFFFFFu;
    left = w.data_bytes;

    while (!stop) {
        size_t want = BLOCK_FRAMES * in_frame;
        size_t got, frames, k;

        if (!unlimited && want > left)
            want = left - left % in_frame;

        got = want ? fread(in, 1, want, f) : 0;
        frames = got / in_frame;
        if (frames == 0) {
            /* end of the data: again from the start, or done */
            if (stop || (repeat >= 1 && ++pass >= repeat))
                break;
            if (data_pos < 0 || fseek(f, data_pos, SEEK_SET) != 0) {
                fprintf(stderr, "wavplay: -r needs a file, not a pipe\n");
                break;
            }
            clearerr(f);
            left = w.data_bytes;
            continue;
        }
        if (!unlimited)
            left -= (uint32_t)(frames * in_frame);

        /* convert to S16 stereo; byte-wise, so endian-independent */
        for (k = 0; k < frames; k++) {
            int16_t l, r;

            if (w.bits == 16) {
                const unsigned char *p = in + k * in_frame;
                l = (int16_t)le16(p);
                r = w.channels == 2 ? (int16_t)le16(p + 2) : l;
            } else {
                const unsigned char *p = in + k * in_frame;
                l = (int16_t)(((int)p[0] - 128) * 256);
                r = w.channels == 2 ? (int16_t)(((int)p[1] - 128) * 256) : l;
            }
            out[2 * k] = l;
            out[2 * k + 1] = r;
        }

        if (audio_write(out, (int)frames) < 0) {
            fprintf(stderr, "wavplay: audio_write failed\n");
            rc = 1;
            break;
        }
    }

    if (stop)
        audio_drop();   /* interrupted: stop at once */
    else
        audio_close();  /* finished: play out what is buffered */
    if (f != stdin)
        fclose(f);
    return rc;
}
