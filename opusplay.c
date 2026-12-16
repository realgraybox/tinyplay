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
 //opusplay.c
/*
 * Tiny Ogg Opus player: libopus (decoder only, fixed point) for
 * decoding, audio.c for output.
 *
 *   opusplay [-q] [-r N] [-v N] [-m] [-t] [-s POS] [-b pulse|oss|tinyalsa] file.opus|-
 *   opusplay -p [-q] [-r N] [-v N] [-m] [-t] [-s POS] file.opus > out.raw
 *
 *   -q      quiet: no messages from opusplay
 *   -r N    play N times, gapless; N < 1 (e.g. -1): until stopped
 *           (--loop N is the same)
 *   -b B    use only this audio backend
 *   -v N    start volume in percent, 0-100 (default 100); while it
 *           plays, SIGUSR1 turns it up 3 dB and SIGUSR2 down 3 dB
 *           (SIGURG: mute on/off)
 *   -m      start muted
 *   -t      report the position on stderr every 0.5 s
 *   -s POS  start at POS: seconds, m:ss or h:mm:ss (first pass only)
 *   -p      write raw PCM to stdout instead (S16_LE, 44100 Hz, stereo)
 *
 * Opus always decodes at 48000 Hz. Mono and stereo play as they are;
 * 3 to 8 channels (5.1, 7.1 ...) are mixed down to stereo. The encoder's
 * start-up samples and the end padding are trimmed, so repeats are
 * gapless, and the volume gain in the header is applied. Chained files
 * (several streams in one, as saved from internet radio) play through;
 * other streams in the file (video, say) are skipped. Ctrl-C stops at
 * once; a second Ctrl-C kills it.
 *
 * The whole file is read into memory first, so -r works from a pipe
 * too.
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "opus_multistream.h"
#include "audio/audio.h"
#include "volume.h"

#define PIPE_RATE 44100
#define OPUS_RATE 48000

/* the longest Opus packet: 120 ms */
#define FRAME_MAX 5760
/* resampled to 44100 Hz from 48000 Hz: never more frames */
#define PIPE_MAX (FRAME_MAX + 1)
#define CHANNELS_MAX 8
/* larger packets than any encoder makes are dropped */
#define PACKET_MAX (1 << 20)

static volatile sig_atomic_t stop;

static void on_signal(int sig) {
    stop = 1;
    signal(sig, SIG_DFL);   /* a second Ctrl-C kills the program */
}

struct out {
    int to_stdout;
    enum audio_backend backend;
    int rate;               /* rate the audio device is open at; 0: closed */
    int pipe_rate;          /* -p: input rate the resampler is set up for */
    uint64_t phase;         /* -p resampler position */
};

static int write_all(int fd, const void *data, size_t bytes) {
    const unsigned char *p = data;

    while (bytes != 0) {
        ssize_t n = write(fd, p, bytes);

        if (n > 0) {
            p += n;
            bytes -= (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) {
            if (stop)
                return -1;
            continue;
        }
        return -1;
    }
    return 0;
}

/*
 * -p only: 44100 Hz by picking the nearest earlier input frame
 * (phase accumulator). Enough for piping into other tools.
 */
static size_t resample_to_pipe(const int16_t *in, size_t frames, int in_rate,
                               uint64_t *phase, int16_t *out) {
    size_t i, n = 0;
    uint64_t ph = *phase;

    for (i = 0; i < frames; i++) {
        ph += PIPE_RATE;            /* each input frame: 44100/in_rate */
        while (ph >= (uint64_t)in_rate) {   /* output frames, on average */
            out[2 * n] = in[2 * i];
            out[2 * n + 1] = in[2 * i + 1];
            n++;
            ph -= (uint64_t)in_rate;
        }
    }
    *phase = ph;
    return n;
}

/*
 * Downmix weights (left, right), in 1/256, for Vorbis channel order:
 * 3: L C R  4: FL FR RL RR  5: FL C FR RL RR  6: FL C FR RL RR LFE
 * 7: FL C FR SL SR RC LFE   8: FL C FR SL SR RL RR LFE
 * Centre and surrounds at -3 dB; LFE left out.
 */
static const unsigned char mix_w[9][8][2] = {
    [3] = { {255, 0}, {181, 181}, {0, 255} },
    [4] = { {255, 0}, {0, 255}, {181, 0}, {0, 181} },
    [5] = { {255, 0}, {181, 181}, {0, 255}, {181, 0}, {0, 181} },
    [6] = { {255, 0}, {181, 181}, {0, 255}, {181, 0}, {0, 181}, {0, 0} },
    [7] = { {255, 0}, {181, 181}, {0, 255}, {181, 0}, {0, 181},
            {128, 128}, {0, 0} },
    [8] = { {255, 0}, {181, 181}, {0, 255}, {181, 0}, {0, 181},
            {181, 0}, {0, 181}, {0, 0} },
};

/* Interleaved samples, 1 to 8 channels, to interleaved stereo. */
static void to_stereo(const int16_t *in, int frames, int channels,
                      int16_t *st) {
    int i, c;

    if (channels == 1) {
        for (i = 0; i < frames; i++)
            st[2 * i] = st[2 * i + 1] = in[i];
        return;
    }
    if (channels == 2) {
        memcpy(st, in, (size_t)frames * 2 * sizeof(*in));
        return;
    }
    {
        int32_t sum_l = 0, sum_r = 0;

        for (c = 0; c < channels; c++) {
            sum_l += mix_w[channels][c][0];
            sum_r += mix_w[channels][c][1];
        }
        for (i = 0; i < frames; i++) {
            const int16_t *f = in + (size_t)i * (size_t)channels;
            int32_t l = 0, r = 0;

            for (c = 0; c < channels; c++) {
                l += f[c] * (int32_t)mix_w[channels][c][0];
                r += f[c] * (int32_t)mix_w[channels][c][1];
            }
            st[2 * i] = (int16_t)(l / sum_l);       /* no clipping: weights */
            st[2 * i + 1] = (int16_t)(r / sum_r);   /* are normalised */
        }
    }
}

/* Send decoded samples (any rate, 1 to 8 channels) to the output. */
static int emit(struct out *o, const int16_t *pcm, int frames,
                int channels, int rate) {
    static int16_t st[FRAME_MAX * 2];
    static int16_t piped[PIPE_MAX * 2];

    if (frames <= 0 || frames > FRAME_MAX || rate <= 0)
        return 0;

    to_stereo(pcm, frames, channels, st);
    vol_apply(st, (size_t)frames * 2);
    if (o->to_stdout)
        pos_written(frames, rate, 0);

    if (o->to_stdout) {
        if (rate != o->pipe_rate) {     /* new rate: start afresh */
            o->pipe_rate = rate;
            o->phase = 0;
        }
        if (rate == PIPE_RATE)
            return write_all(STDOUT_FILENO, st, (size_t)frames * 4);
        return write_all(STDOUT_FILENO, piped,
                         resample_to_pipe(st, (size_t)frames, rate,
                                          &o->phase, piped) * 4);
    }

    if (rate != o->rate) {      /* first samples, or a link at another rate */
        int rc;

        if (o->rate)
            audio_close();
        rc = o->backend == AUDIO_BACKEND_NONE
             ? audio_init(rate, 2)
             : audio_init_backend(o->backend, rate, 2);
        if (rc < 0) {
            fprintf(stderr, "opusplay: no audio output (backend compiled in?)\n");
            o->rate = 0;
            return -1;
        }
        o->rate = rate;
    }
    if (audio_write(st, frames) < 0)
        return -1;
    pos_written(frames, rate, 1);
    return 0;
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

/* the whole file, or stdin, in memory */
static unsigned char *read_all(FILE *f, size_t *len) {
    unsigned char *buf = NULL;
    size_t cap = 0, n = 0;

    for (;;) {
        size_t got;

        if (n == cap) {
            unsigned char *nb;
            cap = cap ? cap * 2 : 65536;
            nb = realloc(buf, cap);
            if (!nb) {
                free(buf);
                return NULL;
            }
            buf = nb;
        }
        got = fread(buf + n, 1, cap - n, f);
        n += got;
        if (got == 0)
            break;
    }
    if (ferror(f)) {
        free(buf);
        return NULL;
    }
    *len = n;
    return buf;
}

static void usage(void) {
    fprintf(stderr,
            "usage: opusplay [-q] [-r N] [-v N] [-m] [-t] [-s POS] [-b pulse|oss|tinyalsa] file.opus|-\n"
            "       opusplay -p [-q] [-r N] [-v N] [-m] [-t] [-s POS] file.opus > out.raw\n");
}

/*
 * The decoder, behind five functions:
 *   dec_open(path)       0, or -1 after printing why
 *   dec_describe(path)   print the format line
 *   dec_read(buf, &channels)
 *                        interleaved 48 kHz samples: frames > 0, 0 at
 *                        the end, -1 after printing an error
 *   dec_rewind()         back to the start: 0, or -1
 *   dec_close()
 */
static const char *channels_name(int channels) {
    return channels == 1 ? "mono" :
           channels == 2 ? "stereo" : "multichannel (mixed down)";
}

static unsigned char *data;         /* the whole file */
static size_t data_len, pos;        /* pos: the next page */

/* the page being read */
static const unsigned char *lacing, *body;
static int nseg, seg;               /* segments on it; the next one */
static size_t body_off;

/* the Opus stream being played */
static OpusMSDecoder *dec;
static int have_stream, stream_ended, header_done, stream_channels;
static int new_stream;              /* its first packet is the header */
static uint32_t serial;
static int64_t preskip, decoded, limit;     /* limit: -1 until the last page */

static unsigned char *packet;
static size_t packet_len;           /* the whole packet last returned */
static size_t part_len;             /* the packet being put together */
static int packet_bad;              /* too large, or its start was lost */

static uint32_t rd32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* a page's granule position (sample count); -1: none */
static int64_t granule(const unsigned char *h) {
    uint64_t u = 0;
    int i;

    for (i = 7; i >= 0; i--)
        u = (u << 8) | h[6 + i];
    return (int64_t)u;
}

/*
 * The next Ogg page, past any damage. Of a page cut off at the end of
 * the file, the whole packets play. Pages of other streams than the one playing are skipped,
 * except a stream's first page, which may start the next Opus link.
 */
static int next_page(void) {
    while (pos + 27 <= data_len) {
        const unsigned char *h = data + pos;
        size_t len = 0, have;
        int i, n, cut = 0;

        if (memcmp(h, "OggS", 4) != 0 || h[4] != 0) {
            pos++;                  /* lost: find the next page */
            continue;
        }
        n = h[26];
        if (pos + 27 + (size_t)n > data_len)
            break;
        have = data_len - (pos + 27 + (size_t)n);
        for (i = 0; i < n; i++) {
            if (len + h[27 + i] > have) {
                n = i;              /* cut off: up to the last whole */
                cut = 1;            /* segment; a partial packet is */
                break;              /* then never complete */
            }
            len += h[27 + i];
        }
        pos = cut ? data_len : pos + 27 + (size_t)h[26] + len;

        if (h[5] & 2) {             /* first page of a stream */
            if (have_stream && !stream_ended)
                continue;           /* another stream alongside: skip */
            if (len < 8 || memcmp(h + 27 + h[26], "OpusHead", 8) != 0)
                continue;           /* not Opus */
            have_stream = 1;
            stream_ended = 0;
            header_done = 0;
            serial = rd32(h + 14);
            new_stream = 1;
            part_len = 0;
            packet_bad = 0;
        } else if (!have_stream || stream_ended || rd32(h + 14) != serial) {
            continue;
        }

        if (!(h[5] & 1)) {          /* no packet carries over: drop any */
            part_len = 0;           /* part left from a lost page */
            packet_bad = 0;
        } else if (part_len == 0) {
            packet_bad = 1;         /* its start was lost */
        }
        if ((h[5] & 4) && !cut) {   /* last page: it gives the length */
            int64_t g = granule(h);
            limit = g < 0 ? 0 : g;
            stream_ended = 1;
        }
        lacing = h + 27;
        body = h + 27 + h[26];
        nseg = n;
        seg = 0;
        body_off = 0;
        return 1;
    }
    return 0;
}

/* The next whole packet of the stream, in packet/packet_len: 1, or 0. */
static int next_packet(void) {
    for (;;) {
        while (seg < nseg) {
            size_t n = lacing[seg++];

            if (!packet_bad && part_len + n <= PACKET_MAX) {
                memcpy(packet + part_len, body + body_off, n);
                part_len += n;
            } else {
                packet_bad = 1;
            }
            body_off += n;
            if (n == 255)
                continue;           /* the packet goes on */
            if (packet_bad) {
                part_len = 0;
                packet_bad = 0;
                continue;
            }
            packet_len = part_len;  /* done: the next one starts afresh */
            part_len = 0;
            return 1;
        }
        if (!next_page())
            return 0;
    }
}

/* The OpusHead packet: set up the decoder. 0, or -1 after printing why. */
static int open_stream(const char *path) {
    const unsigned char *p = packet;
    unsigned char map[CHANNELS_MAX] = { 0, 1 };
    const unsigned char *mapping = map;
    int channels, family, streams = 1, coupled, err = 0;

    if (packet_len < 19 || memcmp(p, "OpusHead", 8) != 0 || (p[8] & 0xF0)) {
        fprintf(stderr, "opusplay: %s: damaged Opus header\n", path);
        return -1;
    }
    channels = p[9];
    family = p[18];
    coupled = channels - 1;
    if (family == 1 && channels >= 1 && channels <= CHANNELS_MAX &&
        packet_len >= 21 + (size_t)channels) {
        streams = p[19];
        coupled = p[20];
        mapping = p + 21;
    } else if (family != 0 || channels < 1 || channels > 2) {
        fprintf(stderr, "opusplay: %s: %d channels, mapping %d: not supported\n",
                path, channels, family);
        return -1;
    }

    if (dec)
        opus_multistream_decoder_destroy(dec);
    dec = opus_multistream_decoder_create(OPUS_RATE, channels, streams,
                                          coupled, mapping, &err);
    if (!dec) {
        fprintf(stderr, "opusplay: %s: damaged Opus header\n", path);
        return -1;
    }
    /* output gain, Q7.8 dB */
    opus_multistream_decoder_ctl(dec, OPUS_SET_GAIN((int16_t)(p[16] | (p[17] << 8))));
    stream_channels = channels;
    preskip = p[10] | (p[11] << 8);
    decoded = 0;
    limit = -1;
    header_done = 0;
    return 0;
}

/* From the file's start to its first Opus header: 0, or -1. */
static int start(const char *path) {
    pos = 0;
    nseg = seg = 0;
    have_stream = stream_ended = 0;
    part_len = 0;
    packet_bad = 0;
    if (!next_packet()) {
        fprintf(stderr, "opusplay: %s: not an Ogg Opus file\n", path);
        return -1;
    }
    new_stream = 0;
    return open_stream(path);
}

static const char *dec_path;

static int dec_open(const char *path) {
    int from_stdin = strcmp(path, "-") == 0;
    FILE *f = from_stdin ? stdin : fopen(path, "rb");

    dec_path = path;
    if (!f) {
        fprintf(stderr, "opusplay: %s: %s\n", path, strerror(errno));
        return -1;
    }
    data = read_all(f, &data_len);
    if (!from_stdin)
        fclose(f);
    packet = malloc(PACKET_MAX);
    if (!data || !packet) {
        if (!stop)
            fprintf(stderr, "opusplay: %s: cannot read it\n", path);
        return -1;
    }
    return start(path);
}

static void dec_describe(const char *path) {
    fprintf(stderr, "opusplay: %s: Opus, %d Hz, %s\n", path, OPUS_RATE,
            channels_name(stream_channels));
}

static long dec_read(int16_t *buf, int *channels) {
    for (;;) {
        int64_t from, to;
        int n;

        if (!next_packet())
            return 0;
        if (new_stream) {           /* the next link of a chained file */
            new_stream = 0;
            if (open_stream(dec_path) < 0)
                return -1;
            continue;
        }
        if (!header_done) {
            header_done = 1;
            if (packet_len >= 8 && memcmp(packet, "OpusTags", 8) == 0)
                continue;           /* the comment tags: not needed */
        }
        n = opus_multistream_decode(dec, packet, (opus_int32)packet_len,
                                    buf, FRAME_MAX, 0);
        if (n <= 0)
            continue;               /* damaged packet: left out */

        /* trim the encoder's start-up samples and the end padding */
        from = decoded < preskip ? preskip - decoded : 0;
        to = n;
        if (limit >= 0 && decoded + to > limit)
            to = limit - decoded;
        decoded += n;
        if (from >= to)
            continue;
        if (from > 0)
            memmove(buf, buf + from * stream_channels,
                    (size_t)(to - from) * (size_t)stream_channels * sizeof(*buf));
        *channels = stream_channels;
        return (long)(to - from);
    }
}

/*
 * -s: jump by the Ogg pages' sample counts (granule positions). Decoding
 * starts after the last page that ends at least 80 ms before the
 * target, as Opus needs that much to settle; pos_skip() drops the rest.
 * Within the first link of a chained file only; past it, or near the
 * start, pos_skip() alone does the work.
 */
#define PREROLL 3840            /* 80 ms at 48 kHz */

static void dec_seek(void) {
    int64_t target = preskip + (int64_t)(pos_skip_s * OPUS_RATE + 0.5);
    int64_t best_g = -1;
    size_t p = pos, best = 0;

    while (p + 27 <= data_len) {
        const unsigned char *h = data + p;
        size_t len = 0;
        int64_t g;
        int i, n;

        if (memcmp(h, "OggS", 4) != 0 || h[4] != 0)
            break;
        n = h[26];
        if (p + 27 + (size_t)n > data_len)
            break;
        for (i = 0; i < n; i++)
            len += h[27 + i];
        if (p + 27 + (size_t)n + len > data_len)
            break;
        if (rd32(h + 14) == serial) {
            g = granule(h);
            if (g != -1) {      /* -1: no packet ends on this page */
                if (g > target - PREROLL)
                    break;
                best = p + 27 + (size_t)n + len;
                best_g = g;
            }
            if (h[5] & 4)
                break;          /* the stream's last page */
        } else if (h[5] & 2) {
            break;              /* the next link begins */
        }
        p += 27 + (size_t)n + len;
    }
    if (!best || best_g < preskip)
        return;
    pos = best;
    nseg = seg = 0;
    part_len = 0;
    packet_bad = 0;
    header_done = 1;
    decoded = best_g;
    pos_skip_s = (double)(target - best_g) / OPUS_RATE;
}

static int dec_rewind(void) {
    return start(dec_path);
}

static void dec_close(void) {
    if (dec)
        opus_multistream_decoder_destroy(dec);
    free(data);
    free(packet);
    dec = NULL;
    data = NULL;
    packet = NULL;
}

int main(int argc, char **argv) {
    static int16_t pcm[FRAME_MAX * CHANNELS_MAX];
    struct out o;
    const char *path = NULL;
    long repeat = 1, pass = 0;
    int quiet = 0, i, rc = 0;

    memset(&o, 0, sizeof(o));
    o.backend = AUDIO_BACKEND_NONE;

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
        } else if (strcmp(argv[i], "-p") == 0) {
            o.to_stdout = 1;
        } else if ((strcmp(argv[i], "-r") == 0 ||
                    strcmp(argv[i], "--loop") == 0) && i + 1 < argc) {
            char *end;
            repeat = strtol(argv[++i], &end, 10);
            if (*end != '\0' || end == argv[i]) {
                usage();
                return 2;
            }
        } else if (strcmp(argv[i], "-b") == 0 && i + 1 < argc) {
            if (parse_backend(argv[++i], &o.backend) < 0) {
                usage();
                return 2;
            }
        } else if ((argv[i][0] != '-' || strcmp(argv[i], "-") == 0) && !path) {
            path = argv[i];
        } else {
            usage();
            return 2;
        }
    }
    /* at once: a volume signal before it would end the player */
    vol_init("opusplay", quiet);

    if (!path) {
        usage();
        return 2;
    }

    if (dec_open(path) < 0) {
        dec_close();
        return 1;
    }
    if (pos_skip_s > 0)
        dec_seek();
    if (!quiet)
        dec_describe(path);

    /*
     * sigaction without SA_RESTART, so a blocked read or write returns
     * on Ctrl-C. Same behaviour on glibc, musl and uClibc.
     */
    {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = on_signal;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGINT, &sa, NULL);
        sigaction(SIGTERM, &sa, NULL);
    }

    while (!stop) {
        int channels = 0;
        long n = dec_read(pcm, &channels);

        if (n < 0) {
            rc = 1;
            break;
        }
        if (n == 0) {           /* end of the file: again, or done */
            if (repeat >= 1 && ++pass >= repeat)
                break;
            if (dec_rewind() < 0) {
                fprintf(stderr, "opusplay: cannot go back to the start\n");
                break;
            }
            pos_pass(0, 0);
            continue;
        }

        n = pos_skip(pcm, n, channels, OPUS_RATE);     /* -s */
        if (n == 0)
            continue;
        if (emit(&o, pcm, (int)n, channels, OPUS_RATE) < 0) {
            if (!stop) {
                if (o.to_stdout || o.rate)
                    fprintf(stderr, "opusplay: output failed\n");
                rc = 1;
            }
            break;
        }
    }

    if (o.rate) {
        if (stop)
            audio_drop();   /* interrupted: stop at once */
        else
            audio_close();  /* finished: play out what is buffered */
    }
    dec_close();
    return rc;
}
