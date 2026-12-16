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
 //oggplay.c
/*
 * Tiny Ogg Vorbis player: nothings/stb_vorbis for decoding, audio.c
 * for output.
 *
 *   oggplay [-q] [-r N] [-v N] [-m] [-t] [-s POS] [-b pulse|oss|tinyalsa] file.ogg|-
 *   oggplay -p [-q] [-r N] [-v N] [-m] [-t] [-s POS] file.ogg > out.raw
 *
 *   -q      quiet: no messages from oggplay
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
 * Mono and stereo play as they are; 3 to 8 channels are mixed down to
 * stereo. Ctrl-C stops at once; a second Ctrl-C kills it.
 *
 * The whole file is read into memory first, so -r works from a pipe
 * too. stb_vorbis plays only the first stream of a chained file (one
 * file of several streams) and no files from encoders before 2004
 * (floor 0); ogg123 and SoX play those.
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/*
 * In POSIX mode math.h may not define M_PI; stb_vorbis would then use
 * its own float value, which is less exact.
 */
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
/* decoding from memory only: no push API, no stdio, no comment tags */
#define STB_VORBIS_NO_PUSHDATA_API
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_COMMENTS
#include "third_party/stb_vorbis.c"
#include "audio/audio.h"
#include "volume.h"

#define PIPE_RATE 44100

/* one decoder read is at most READ_BYTES, so at most 2048 mono frames */
#define READ_BYTES 4096
#define FRAME_MAX (READ_BYTES / 2)
/* resampled to 44100 Hz from as low as 8000 Hz */
#define PIPE_MAX (FRAME_MAX * 6)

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
            fprintf(stderr, "oggplay: no audio output (backend compiled in?)\n");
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

static void usage(void) {
    fprintf(stderr,
            "usage: oggplay [-q] [-r N] [-v N] [-m] [-t] [-s POS] [-b pulse|oss|tinyalsa] file.ogg|-\n"
            "       oggplay -p [-q] [-r N] [-v N] [-m] [-t] [-s POS] file.ogg > out.raw\n");
}

/*
 * The decoder, behind five functions:
 *   dec_open(path)       0, or -1 after printing why
 *   dec_describe(path)   print the format line
 *   dec_read(buf, max, &channels, &rate)
 *                        interleaved samples: frames > 0, 0 at the end,
 *                        -1 after printing an error
 *   dec_rewind()         back to the start: 0, or -1
 *   dec_close()
 */
static const char *channels_name(int channels) {
    return channels == 1 ? "mono" :
           channels == 2 ? "stereo" : "multichannel (mixed down)";
}

static unsigned char *stb_data;
static stb_vorbis *stb_v;
static int stb_channels, stb_rate;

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

static int dec_open(const char *path) {
    int from_stdin = strcmp(path, "-") == 0, err = 0;
    FILE *f = from_stdin ? stdin : fopen(path, "rb");
    size_t len = 0;
    stb_vorbis_info info;

    if (!f) {
        fprintf(stderr, "oggplay: %s: %s\n", path, strerror(errno));
        return -1;
    }
    stb_data = read_all(f, &len);
    if (!from_stdin)
        fclose(f);
    if (!stb_data || len > 0x7FFFFFFF) {
        if (!stop)
            fprintf(stderr, "oggplay: %s: cannot read it\n", path);
        return -1;
    }

    stb_v = stb_vorbis_open_memory(stb_data, (int)len, &err, NULL);
    if (!stb_v) {
        fprintf(stderr, "oggplay: %s: %s\n", path,
                err == VORBIS_feature_not_supported
                ? "uses floor 0 (encoders before 2004): not supported"
                : "not an Ogg Vorbis file");
        return -1;
    }
    info = stb_vorbis_get_info(stb_v);
    stb_channels = info.channels;
    stb_rate = (int)info.sample_rate;
    if (stb_channels < 1 || stb_channels > 8) {
        fprintf(stderr, "oggplay: %s: unsupported channel count\n", path);
        return -1;
    }
    return 0;
}

/* -s: stb_vorbis jumps exactly (the file is in memory) */
static void dec_seek(void) {
    double to = pos_skip_s * stb_rate + 0.5;

    if (to < 4e9 && stb_vorbis_seek(stb_v, (unsigned int)to))
        pos_skip_s = 0;
}

static void dec_describe(const char *path) {
    fprintf(stderr, "oggplay: %s: %d Hz, %s\n", path, stb_rate,
            channels_name(stb_channels));
}

static long dec_read(int16_t *buf, int max, int *channels, int *rate) {
    *channels = stb_channels;
    *rate = stb_rate;
    /* keeps what doesn't fit for the next call (get_frame would not) */
    return stb_vorbis_get_samples_short_interleaved(stb_v, stb_channels,
                                                    buf, max);
}

static int dec_rewind(void) {
    return stb_vorbis_seek_start(stb_v) ? 0 : -1;
}

static void dec_close(void) {
    if (stb_v)
        stb_vorbis_close(stb_v);
    free(stb_data);
    stb_v = NULL;
    stb_data = NULL;
}


int main(int argc, char **argv) {
    static int16_t pcm[READ_BYTES / 2];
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
    vol_init("oggplay", quiet);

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
        int channels = 0, rate = 0;
        long n = dec_read(pcm, (int)(sizeof(pcm) / sizeof(pcm[0])),
                          &channels, &rate);

        if (n < 0) {
            rc = 1;
            break;
        }
        if (n == 0) {           /* end of the file: again, or done */
            if (repeat >= 1 && ++pass >= repeat)
                break;
            if (dec_rewind() < 0) {
                fprintf(stderr, "oggplay: cannot go back to the start\n");
                break;
            }
            pos_pass(0, 0);
            continue;
        }

        n = pos_skip(pcm, n, channels, rate);     /* -s */
        if (n == 0)
            continue;
        if (emit(&o, pcm, (int)n, channels, rate) < 0) {
            if (!stop) {
                if (o.to_stdout || o.rate)
                    fprintf(stderr, "oggplay: output failed\n");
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
