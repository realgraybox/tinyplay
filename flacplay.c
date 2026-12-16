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
 //flacplay.c
/*
 * Tiny FLAC player: mackron/dr_flac for decoding, audio.c for output.
 *
 *   flacplay [-q] [-r N] [-v N] [-m] [-t] [-s POS] [-b pulse|oss|tinyalsa] file.flac|-
 *   flacplay -p [-q] [-r N] [-v N] [-m] [-t] [-s POS] file.flac > out.raw
 *
 *   -q      quiet: no messages from flacplay
 *   -r N    play N times, gapless; N < 1 (e.g. -1): until stopped
 *           (--loop N is the same; files only, not pipes)
 *   -b B    use only this audio backend
 *   -v N    start volume in percent, 0-100 (default 100); while it
 *           plays, SIGUSR1 turns it up 3 dB and SIGUSR2 down 3 dB
 *           (SIGURG: mute on/off)
 *   -m      start muted
 *   -t      report the position on stderr every 0.5 s
 *   -s POS  start at POS: seconds, m:ss or h:mm:ss (first pass only)
 *   -p      write raw PCM to stdout instead (S16_LE, 44100 Hz, stereo)
 *
 * Any bit depth (8 to 32) is played as 16 bit, any rate as it is (the
 * backend resamples if the device can't run at it). Mono and stereo
 * play as they are; 3 to 8 channels are mixed down to stereo. The file
 * is read as it plays, not loaded whole. Ctrl-C stops at once; a
 * second Ctrl-C kills it.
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
 * Our own stdio callbacks (pipes too), no FLAC-in-Ogg, no SIMD paths:
 * smaller, and the same code on every CPU.
 *
 * No frame checksums either, unless built with -DFLACPLAY_CRC (make
 * FLAC_CRC=1): smaller. A damaged frame then plays as noise instead of
 * being skipped. Build with -fwrapv (the Makefile does): on damaged
 * data dr_flac's sample prediction can overflow, and -fwrapv makes
 * that wrap around instead of being undefined behaviour.
 */
#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_STDIO
#define DR_FLAC_NO_OGG
#define DR_FLAC_NO_SIMD
#ifndef FLACPLAY_CRC
#define DR_FLAC_NO_CRC
#endif
#include "third_party/dr_flac.h"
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
 * Downmix weights (left, right), in 1/256, for FLAC (= WAV) channel
 * order:
 * 3: L R C  4: FL FR BL BR  5: FL FR C BL BR  6: FL FR C LFE BL BR
 * 7: FL FR C LFE BC SL SR   8: FL FR C LFE BL BR SL SR
 * Centre and surrounds at -3 dB; LFE left out.
 */
static const unsigned char mix_w[9][8][2] = {
    [3] = { {255, 0}, {0, 255}, {181, 181} },
    [4] = { {255, 0}, {0, 255}, {181, 0}, {0, 181} },
    [5] = { {255, 0}, {0, 255}, {181, 181}, {181, 0}, {0, 181} },
    [6] = { {255, 0}, {0, 255}, {181, 181}, {0, 0}, {181, 0}, {0, 181} },
    [7] = { {255, 0}, {0, 255}, {181, 181}, {0, 0}, {128, 128},
            {181, 0}, {0, 181} },
    [8] = { {255, 0}, {0, 255}, {181, 181}, {0, 0}, {181, 0}, {0, 181},
            {181, 0}, {0, 181} },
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
            fprintf(stderr, "flacplay: no audio output (backend compiled in?)\n");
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
            "usage: flacplay [-q] [-r N] [-v N] [-m] [-t] [-s POS] [-b pulse|oss|tinyalsa] file.flac|-\n"
            "       flacplay -p [-q] [-r N] [-v N] [-m] [-t] [-s POS] file.flac > out.raw\n");
}

/*
 * The decoder, behind five functions:
 *   dec_open(path)       0, or -1 after printing why
 *   dec_describe(path)   print the format line
 *   dec_read(buf, max, &channels, &rate)
 *                        interleaved samples: frames > 0, 0 at the end,
 *                        -1 after printing an error
 *   dec_rewind()         back to the start: 0, or -1 (pipe)
 *   dec_close()
 */
static const char *channels_name(int channels) {
    return channels == 1 ? "mono" :
           channels == 2 ? "stereo" : "multichannel (mixed down)";
}

static FILE *fl_file;
static int fl_close_file;
static drflac *fl;

/* dr_flac reads through these: stdio, so stdin (a pipe) works too */
static size_t cb_read(void *f, void *p, size_t n) {
    return fread(p, 1, n, (FILE *)f);
}

/*
 * dr_flac skips metadata by seeking forward; on a pipe, read past it
 * instead. Other seeks (to the start, for -r) fail on a pipe.
 */
static drflac_bool32 cb_seek(void *f, int off, drflac_seek_origin origin) {
    int whence = origin == DRFLAC_SEEK_SET ? SEEK_SET :
                 origin == DRFLAC_SEEK_END ? SEEK_END : SEEK_CUR;
    unsigned char skip[4096];

    if (fseek((FILE *)f, (long)off, whence) == 0)
        return DRFLAC_TRUE;
    if (whence != SEEK_CUR || off < 0)
        return DRFLAC_FALSE;
    clearerr((FILE *)f);
    while (off > 0) {
        size_t n = fread(skip, 1, off < (int)sizeof(skip) ? (size_t)off
                                                         : sizeof(skip),
                         (FILE *)f);
        if (n == 0)
            return DRFLAC_FALSE;
        off -= (int)n;
    }
    return DRFLAC_TRUE;
}

static drflac_bool32 cb_tell(void *f, drflac_int64 *pos) {
    long p = ftell((FILE *)f);

    if (p < 0)
        return DRFLAC_FALSE;
    *pos = p;
    return DRFLAC_TRUE;
}

static int dec_open(const char *path) {
    int from_stdin = strcmp(path, "-") == 0;

    fl_file = from_stdin ? stdin : fopen(path, "rb");
    if (!fl_file) {
        fprintf(stderr, "flacplay: %s: %s\n", path, strerror(errno));
        return -1;
    }
    fl_close_file = !from_stdin;

    fl = drflac_open(cb_read, cb_seek, cb_tell, fl_file, NULL);
    if (!fl) {
        fprintf(stderr, "flacplay: %s: not a FLAC file\n", path);
        return -1;
    }
    if (fl->channels < 1 || fl->channels > 8 || fl->sampleRate == 0) {
        fprintf(stderr, "flacplay: %s: unsupported format\n", path);
        return -1;
    }
    return 0;
}

/* -s: dr_flac jumps exactly; not on a pipe (pos_skip() drops instead) */
static void dec_seek(void) {
    drflac_uint64 to = (drflac_uint64)(pos_skip_s * fl->sampleRate + 0.5);

    if (fl_close_file && (fl->totalPCMFrameCount == 0 || to < fl->totalPCMFrameCount) &&
        drflac_seek_to_pcm_frame(fl, to))
        pos_skip_s = 0;
}

static void dec_describe(const char *path) {
    fprintf(stderr, "flacplay: %s: %u Hz, %u bit, %s\n", path,
            (unsigned)fl->sampleRate, (unsigned)fl->bitsPerSample,
            channels_name(fl->channels));
}

static long dec_read(int16_t *buf, int max, int *channels, int *rate) {
    drflac_uint64 frames = (drflac_uint64)(max / fl->channels);

    /* -p resamples to 44100 Hz into a buffer sized for >= 8000 Hz */
    if (fl->sampleRate < 8000) {
        frames = frames * fl->sampleRate / 8000;
        if (frames == 0)
            frames = 1;
    }
    *channels = fl->channels;
    *rate = (int)fl->sampleRate;
    return (long)drflac_read_pcm_frames_s16(fl, frames, buf);
}

static int dec_rewind(void) {
    return drflac_seek_to_pcm_frame(fl, 0) ? 0 : -1;
}

static void dec_close(void) {
    if (fl)
        drflac_close(fl);
    if (fl_file && fl_close_file)
        fclose(fl_file);
    fl = NULL;
    fl_file = NULL;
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
    vol_init("flacplay", quiet);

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
                fprintf(stderr, "flacplay: -r needs a file, not a pipe\n");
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
                    fprintf(stderr, "flacplay: output failed\n");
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
