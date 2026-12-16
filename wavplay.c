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
 *   wavplay [-q] [-r N] [-v N] [-m] [-t] [-s POS] [-b pulse|oss|tinyalsa] file.wav
 *   wavplay -b oss - < file.wav
 *
 *   -q      quiet: no messages from wavplay
 *   -r N    play N times, gapless; N < 1 (e.g. -1): until stopped
 *           (files only, not stdin)
 *   -b B    use only this audio backend
 *   -v N    start volume in percent, 0-100 (default 100); while it
 *           plays, SIGUSR1 turns it up 3 dB and SIGUSR2 down 3 dB
 *           (SIGURG: mute on/off)
 *   -m      start muted
 *   -t      report the position on stderr every 0.5 s
 *   -s POS  start at POS: seconds, m:ss or h:mm:ss (first pass only)
 *
 * Plays WAV, mono or stereo, any rate: PCM 8/16/24/32 bit, 32/64 bit
 * float, A-law, u-law, Microsoft ADPCM and IMA ADPCM (also inside
 * WAVE_FORMAT_EXTENSIBLE). Audio is always handed to audio_write() as
 * S16 interleaved stereo.
 * Ctrl-C stops at once; a second Ctrl-C kills the program.
 */
#define _POSIX_C_SOURCE 200809L

#include "audio/audio.h"
#include "volume.h"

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

/*
 * The WAV formats wavplay decodes (format tag in the fmt chunk; for
 * WAVE_FORMAT_EXTENSIBLE, the first two bytes of the subformat GUID).
 */
#define FMT_PCM      0x0001
#define FMT_MS_ADPCM 0x0002
#define FMT_FLOAT    0x0003
#define FMT_ALAW     0x0006
#define FMT_ULAW     0x0007
#define FMT_IMA      0x0011
#define FMT_MP3      0x0055
#define FMT_EXT      0xFFFE

#define MAX_BLOCK    16384          /* ADPCM block size accepted */
#define MAX_COEF     32             /* MS ADPCM coefficient pairs kept */

struct wav {
    unsigned tag;                   /* one of the FMT_ values */
    unsigned channels;              /* 1 or 2 */
    unsigned bits;                  /* bits per sample, as stored */
    unsigned bytes;                 /* PCM/float/law: bytes per sample */
    unsigned block_align;           /* ADPCM: bytes per block */
    unsigned spb;                   /* ADPCM: frames per block */
    uint32_t rate;
    uint32_t data_bytes;            /* 0xFFFFFFFF or 0: play until EOF */
    uint32_t total;                 /* frames from the fact chunk; 0: unknown */
    int ncoef;                      /* MS ADPCM */
    int coef[MAX_COEF][2];
};

static int16_t clamp16(long v) {
    return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

/* G.711 A-law and µ-law (as in the classic Sun g711.c) */
static int16_t alaw(unsigned a) {
    int t, seg;

    a ^= 0x55;
    t = (int)(a & 0x0F) << 4;
    seg = (int)(a & 0x70) >> 4;
    if (seg == 0)
        t += 8;
    else if (seg == 1)
        t += 0x108;
    else
        t = (t + 0x108) << (seg - 1);
    return (int16_t)((a & 0x80) ? t : -t);
}

static int16_t ulaw(unsigned u) {
    int t;

    u = ~u & 0xFF;
    t = (((int)(u & 0x0F) << 3) + 0x84) << ((u & 0x70) >> 4);
    return (int16_t)((u & 0x80) ? 0x84 - t : t - 0x84);
}

/* float to int16, rounded, clipped (NaN: silence); host floats are IEEE 754 */
static int16_t from_float(double v) {
    if (v != v)
        return 0;
    v *= 32768.0;
    if (v >= 32767.0)
        return 32767;
    if (v <= -32768.0)
        return -32768;
    return (int16_t)(v >= 0 ? (long)(v + 0.5) : -(long)(-v + 0.5));
}

/* One sample of PCM/float/law at p, as int16. */
static int16_t sample(const struct wav *w, const unsigned char *p) {
    switch (w->tag) {
    case FMT_ALAW:
        return alaw(p[0]);
    case FMT_ULAW:
        return ulaw(p[0]);
    case FMT_FLOAT:
        if (w->bytes == 4) {
            uint32_t u = le32(p);
            float f;
            memcpy(&f, &u, 4);
            return from_float(f);
        } else {
            uint64_t u = (uint64_t)le32(p) | ((uint64_t)le32(p + 4) << 32);
            double d;
            memcpy(&d, &u, 8);
            return from_float(d);
        }
    default:                        /* PCM: the top 16 bits */
        switch (w->bytes) {
        case 1:
            return (int16_t)(((int)p[0] - 128) * 256);
        case 2:
            return (int16_t)le16(p);
        default:
            return (int16_t)le16(p + w->bytes - 2);
        }
    }
}

/*
 * Microsoft ADPCM: per channel a predictor index, the delta and two
 * samples, then 4-bit codes (high nibble first; in stereo high = left).
 */
static const int ms_adapt[16] = {
    230, 230, 230, 230, 307, 409, 512, 614,
    768, 614, 512, 409, 307, 230, 230, 230
};
static const int ms_coef_std[7][2] = {
    { 256, 0 }, { 512, -256 }, { 0, 0 }, { 192, 64 },
    { 240, 0 }, { 460, -208 }, { 392, -232 }
};

static size_t ms_block(const struct wav *w, const unsigned char *in, size_t n,
                       int16_t *out) {
    const unsigned ch = w->channels;
    long c1[2], c2[2], delta[2], s1[2], s2[2];
    size_t frames = 2, k;
    unsigned c;

    if (n < 7 * ch)
        return 0;
    for (c = 0; c < ch; c++) {
        int i = in[c] < (unsigned)w->ncoef ? in[c] : 0;
        c1[c] = w->coef[i][0];
        c2[c] = w->coef[i][1];
        delta[c] = (int16_t)le16(in + ch + 2 * c);
        s1[c] = (int16_t)le16(in + 3 * ch + 2 * c);
        s2[c] = (int16_t)le16(in + 5 * ch + 2 * c);
        out[c] = (int16_t)s2[c];
        out[ch + c] = (int16_t)s1[c];
    }
    for (k = 7 * ch; k < n && frames < w->spb; k++) {
        unsigned h;

        for (h = 0; h < 2 && frames < w->spb; h++) {
            /* high nibble first; in stereo the low one is the right channel */
            unsigned code = h ? in[k] & 15 : in[k] >> 4;
            unsigned chn = ch == 2 ? h : 0;
            long p = (s1[chn] * c1[chn] + s2[chn] * c2[chn]) / 256;

            p += (long)((code & 8) ? (int)code - 16 : (int)code) * delta[chn];
            s2[chn] = s1[chn];
            s1[chn] = clamp16(p);
            out[frames * ch + chn] = (int16_t)s1[chn];
            delta[chn] = (ms_adapt[code] * delta[chn]) >> 8;
            if (delta[chn] < 16)
                delta[chn] = 16;
            if (delta[chn] > 0x7FFFFFFF / 768)  /* damaged data */
                delta[chn] = 0x7FFFFFFF / 768;
            if (ch == 1 || h == 1)
                frames++;
        }
    }
    return frames < w->spb ? frames : w->spb;
}

/*
 * IMA/DVI ADPCM: per channel a sample and a step index, then groups of
 * 4 bytes per channel, 8 codes each (low nibble first).
 */
static const int ima_index[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };
static const int16_t ima_step[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37,
    41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173,
    190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658,
    724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066,
    2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
    6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289,
    16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

static size_t ima_block(const struct wav *w, const unsigned char *in, size_t n,
                        int16_t *out) {
    const unsigned ch = w->channels;
    long pred[2];
    int idx[2];
    size_t frames = 1, k;
    unsigned c, j;

    if (n < 4 * ch)
        return 0;
    for (c = 0; c < ch; c++) {
        pred[c] = (int16_t)le16(in + 4 * c);
        idx[c] = in[4 * c + 2] > 88 ? 88 : in[4 * c + 2];
        out[c] = (int16_t)pred[c];
    }
    for (k = 4 * ch; k + 4 * ch <= n && frames + 8 <= w->spb; k += 4 * ch) {
        for (c = 0; c < ch; c++) {
            for (j = 0; j < 8; j++) {
                unsigned code = (in[k + 4 * c + j / 2] >> ((j & 1) * 4)) & 15;
                int step = ima_step[idx[c]];
                long diff = step >> 3;

                if (code & 4)
                    diff += step;
                if (code & 2)
                    diff += step >> 1;
                if (code & 1)
                    diff += step >> 2;
                pred[c] = clamp16((code & 8) ? pred[c] - diff : pred[c] + diff);
                idx[c] += ima_index[code & 7];
                idx[c] = idx[c] < 0 ? 0 : idx[c] > 88 ? 88 : idx[c];
                out[(frames + j) * ch + c] = (int16_t)pred[c];
            }
        }
        frames += 8;
    }
    return frames;
}

static const char *format_name(const struct wav *w) {
    static char pcm[16];

    switch (w->tag) {
    case FMT_MS_ADPCM: return "Microsoft ADPCM";
    case FMT_IMA:      return "IMA ADPCM";
    case FMT_ALAW:     return "A-law";
    case FMT_ULAW:     return "u-law";
    case FMT_FLOAT:    return w->bytes == 4 ? "32 bit float" : "64 bit float";
    default:
        snprintf(pcm, sizeof(pcm), "%u bit", w->bits);
        return pcm;
    }
}

/* Read the fmt chunk's contents (n bytes in fmt) into w. 0, or -1. */
static int wav_fmt(struct wav *w, const unsigned char *fmt, uint32_t n,
                   const char *path) {
    unsigned extra = n >= 18 ? le16(fmt + 16) : 0;
    int i;

    w->tag = le16(fmt);
    if (w->tag == FMT_EXT && n >= 26)
        w->tag = le16(fmt + 24);
    w->channels = le16(fmt + 2);
    w->rate = le32(fmt + 4);
    w->block_align = le16(fmt + 12);
    w->bits = le16(fmt + 14);
    w->bytes = w->channels ? w->block_align / w->channels : 0;

    if (w->channels != 1 && w->channels != 2) {
        fprintf(stderr, "wavplay: %s: %u channels: only mono and stereo\n",
                path, w->channels);
        return -1;
    }
    if (w->rate == 0)
        goto bad;

    switch (w->tag) {
    case FMT_PCM:
        if (w->bytes < 1 || w->bytes > 4 || w->bits > 8 * w->bytes)
            goto bad;
        return 0;
    case FMT_FLOAT:
        if (w->bytes != 4 && w->bytes != 8)
            goto bad;
        return 0;
    case FMT_ALAW:
    case FMT_ULAW:
        if (w->bytes != 1)
            goto bad;
        return 0;
    case FMT_MS_ADPCM:
        if (w->bits != 4 || w->block_align <= 7 * w->channels ||
            w->block_align > MAX_BLOCK)
            goto bad;
        w->spb = (w->block_align - 7 * w->channels) * 2 / w->channels + 2;
        if (extra >= 4 && n >= 22 && le16(fmt + 18) >= 2 && le16(fmt + 18) <= w->spb)
            w->spb = le16(fmt + 18);
        w->ncoef = 7;
        memcpy(w->coef, ms_coef_std, sizeof(ms_coef_std));
        if (extra >= 4 && n >= 22) {
            unsigned nc = le16(fmt + 20);
            if (nc >= 1 && nc <= MAX_COEF && n >= 22 + 4 * nc) {
                w->ncoef = (int)nc;
                for (i = 0; i < (int)nc; i++) {
                    w->coef[i][0] = (int16_t)le16(fmt + 22 + 4 * i);
                    w->coef[i][1] = (int16_t)le16(fmt + 24 + 4 * i);
                }
            }
        }
        return 0;
    case FMT_IMA:
        if (w->bits != 4 || w->block_align <= 4 * w->channels ||
            w->block_align > MAX_BLOCK || (w->block_align % (4 * w->channels)))
            goto bad;
        w->spb = (w->block_align - 4 * w->channels) * 2 / w->channels + 1;
        if (extra >= 2 && n >= 20 && le16(fmt + 18) >= 1 && le16(fmt + 18) <= w->spb)
            w->spb = le16(fmt + 18);
        return 0;
    case FMT_MP3:
        fprintf(stderr, "wavplay: %s: MP3 inside WAV: play it with mp3play "
                "(or tinyplay)\n", path);
        return -1;
    default:
        fprintf(stderr, "wavplay: %s: unsupported WAV format 0x%04x\n",
                path, w->tag);
        return -1;
    }
bad:
    fprintf(stderr, "wavplay: %s: unsupported format: %u ch, %u bit, "
            "block %u\n", path, w->channels, w->bits, w->block_align);
    return -1;
}

static int wav_open(FILE *f, struct wav *w, const char *path) {
    unsigned char h[12], c[8], fmt[22 + 4 * MAX_COEF];
    int have_fmt = 0;

    memset(w, 0, sizeof(*w));
    if (fread(h, 1, 12, f) != 12 ||
        memcmp(h, "RIFF", 4) != 0 || memcmp(h + 8, "WAVE", 4) != 0) {
        fprintf(stderr, "wavplay: %s: not a RIFF/WAVE file\n", path);
        return -1;
    }

    for (;;) {
        uint32_t size;

        if (fread(c, 1, 8, f) != 8) {
            fprintf(stderr, "wavplay: %s: no data chunk\n", path);
            return -1;
        }
        size = le32(c + 4);

        if (memcmp(c, "fmt ", 4) == 0) {
            uint32_t n = size < sizeof(fmt) ? size : sizeof(fmt);

            if (size < 16 || fread(fmt, 1, n, f) != n ||
                skip(f, size - n + (size & 1)) < 0)
                return -1;
            if (wav_fmt(w, fmt, n, path) < 0)
                return -1;
            have_fmt = 1;
        } else if (memcmp(c, "fact", 4) == 0 && size >= 4) {
            unsigned char t[4];

            if (fread(t, 1, 4, f) != 4 || skip(f, size - 4 + (size & 1)) < 0)
                return -1;
            w->total = le32(t);
        } else if (memcmp(c, "data", 4) == 0) {
            if (!have_fmt) {
                fprintf(stderr, "wavplay: %s: data chunk before fmt chunk\n", path);
                return -1;
            }
            w->data_bytes = size;
            /* the fact chunk counts frames only for compressed formats */
            if (w->tag != FMT_MS_ADPCM && w->tag != FMT_IMA)
                w->total = 0;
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
    fprintf(stderr, "usage: wavplay [-q] [-r N] [-v N] [-m] [-t] [-s POS] [-b pulse|oss|tinyalsa] file.wav|-\n");
}

int main(int argc, char **argv) {
    static unsigned char in[MAX_BLOCK];
    static int16_t dec[MAX_BLOCK * 2 + 4];      /* decoded, interleaved */
    static int16_t out[BLOCK_FRAMES * 2];
    enum audio_backend backend = AUDIO_BACKEND_NONE;
    const char *path = NULL;
    struct wav w;
    FILE *f;
    size_t unit;                /* bytes read at a time */
    uint32_t left, played = 0;
    long repeat = 1, pass = 0, data_pos;
    int unlimited, adpcm, quiet = 0, i, rc = 0;

    for (i = 1; i < argc; i++) {
        if (vol_flag(argv[i])) {
            /* -m, -t: volume.h */
        } else if (strcmp(argv[i], "-v") == 0 && i + 1 < argc) {
            if (vol_option(argv[++i]) < 0) {
                usage();
                return 2;
            }
        } else if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
            if (pos_option(argv[++i]) < 0) {
                usage();
                return 2;
            }
        } else if (strcmp(argv[i], "-q") == 0) {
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
    /* at once: a volume signal before it would end the player */
    vol_init("wavplay", quiet);

    if (!path) {
        usage();
        return 2;
    }

    f = strcmp(path, "-") == 0 ? stdin : fopen(path, "rb");
    if (!f) {
        perror(path);
        return 1;
    }
    if (wav_open(f, &w, path) < 0) {
        if (f != stdin)
            fclose(f);
        return 1;
    }

    if (!quiet)
        fprintf(stderr, "wavplay: %s: %u Hz, %s, %s\n", path,
                (unsigned)w.rate, format_name(&w),
                w.channels == 1 ? "mono" : "stereo");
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

    /* ADPCM: one block at a time; the rest: BLOCK_FRAMES frames */
    adpcm = w.tag == FMT_MS_ADPCM || w.tag == FMT_IMA;
    unit = adpcm ? w.block_align : (size_t)BLOCK_FRAMES * w.channels * w.bytes;
    unlimited = w.data_bytes == 0 || w.data_bytes == 0xFFFFFFFFu;
    left = w.data_bytes;

    /* -s: jump in the file (not on a pipe: pos_skip() drops instead) */
    if (pos_skip_s > 0 && data_pos >= 0) {
        uint64_t to = (uint64_t)(pos_skip_s * w.rate + 0.5), bytes;

        if (adpcm)              /* to the block; the rest is dropped */
            to -= to % w.spb;
        bytes = adpcm ? to / w.spb * w.block_align
                      : to * w.channels * w.bytes;
        if ((unlimited || bytes < w.data_bytes) && (!w.total || to < w.total) &&
            fseek(f, data_pos + (long)bytes, SEEK_SET) == 0) {
            if (!unlimited)
                left -= (uint32_t)bytes;
            played = (uint32_t)to;
            pos_skip_s -= (double)to / w.rate;
            if (pos_skip_s * w.rate < 0.5)
                pos_skip_s = 0;
        }
    }

    while (!stop) {
        size_t want = unit, got, frames, k, done;

        if (!unlimited && want > left)
            want = left;
        if (!adpcm)
            want -= want % (w.channels * w.bytes);
        if (w.total && played >= w.total)
            want = 0;           /* the length in the fact chunk reached */

        got = want ? fread(in, 1, want, f) : 0;
        if (w.tag == FMT_MS_ADPCM) {
            frames = ms_block(&w, in, got, dec);
        } else if (w.tag == FMT_IMA) {
            frames = ima_block(&w, in, got, dec);
        } else {
            frames = got / (w.channels * w.bytes);
            for (k = 0; k < frames * w.channels; k++)
                dec[k] = sample(&w, in + k * w.bytes);
        }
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
            played = 0;
            pos_pass(0, 0);
            continue;
        }
        if (!unlimited)
            left -= (uint32_t)got;
        if (w.total && frames > w.total - played)
            frames = w.total - played;
        played += (uint32_t)frames;
        frames = (size_t)pos_skip(dec, (long)frames, (int)w.channels, (int)w.rate);
        if (frames == 0)
            continue;           /* -s: before the start position */

        /* to S16 stereo, BLOCK_FRAMES at a time */
        for (done = 0; done < frames && rc == 0; ) {
            size_t n = frames - done < BLOCK_FRAMES ? frames - done : BLOCK_FRAMES;

            for (k = 0; k < n; k++) {
                const int16_t *p = dec + (done + k) * w.channels;
                out[2 * k] = p[0];
                out[2 * k + 1] = p[w.channels - 1];
            }
            vol_apply(out, n * 2);
            if (audio_write(out, (int)n) < 0) {
                fprintf(stderr, "wavplay: audio_write failed\n");
                rc = 1;
            } else {
                pos_written((long)n, (int)w.rate, 1);
            }
            done += n;
        }
        if (rc)
            break;
    }

    if (stop)
        audio_drop();   /* interrupted: stop at once */
    else
        audio_close();  /* finished: play out what is buffered */
    if (f != stdin)
        fclose(f);
    return rc;
}
