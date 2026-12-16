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
 //mp3play.c
/*
 * Tiny MP3 player: lieff/minimp3 for decoding, audio.c for output.
 * minimp3_ex skips ID3/APE tags and, from the LAME/Xing header, the
 * encoder's added silence at both ends, so repeats are gapless.
 *
 *   mp3play [-q] [-r N] [-v N] [-m] [-t] [-s POS] [-b pulse|oss|tinyalsa] file.mp3
 *   mp3play -p [-q] [-r N] [-v N] [-m] [-t] [-s POS] file.mp3 > out.raw
 *
 *   -q      quiet: no messages from mp3play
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
 * Ctrl-C stops at once; a second Ctrl-C kills the program.
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ALLOW_MONO_STEREO_TRANSITION
#include "third_party/minimp3.h"
#include "third_party/minimp3_ex.h"
#include "audio/audio.h"
#include "volume.h"

#define PIPE_RATE 44100

/* one decoded frame: at most 1152 samples per channel */
#define FRAME_MAX 1152
/* resampled to 44100 Hz from as low as 8000 Hz: 1152 * 44100/8000 < 6400 */
#define PIPE_MAX 6400

static volatile sig_atomic_t stop;

static void on_signal(int sig) {
    stop = 1;
    signal(sig, SIG_DFL);   /* a second Ctrl-C kills the program */
}

struct out {
    int to_stdout;
    int quiet;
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

/* Send one decoded frame (any rate, mono or stereo) to the output. */
static int emit(struct out *o, const int16_t *pcm, int samples,
                int channels, int rate) {
    static int16_t st[FRAME_MAX * 2];
    static int16_t piped[PIPE_MAX * 2];
    int i;

    if (samples > FRAME_MAX || channels < 1 || channels > 2 || rate <= 0)
        return 0;   /* not a frame we can handle; skip it */

    /* to interleaved stereo, as audio.c expects */
    if (channels == 1) {
        for (i = 0; i < samples; i++)
            st[2 * i] = st[2 * i + 1] = pcm[i];
    } else {
        memcpy(st, pcm, (size_t)samples * 2 * sizeof(*pcm));
    }
    vol_apply(st, (size_t)samples * 2);
    if (o->to_stdout)
        pos_written(samples, rate, 0);

    if (o->to_stdout) {
        if (rate != o->pipe_rate) {     /* new rate: start afresh */
            o->pipe_rate = rate;
            o->phase = 0;
        }
        if (rate == PIPE_RATE)
            return write_all(STDOUT_FILENO, st, (size_t)samples * 4);
        return write_all(STDOUT_FILENO, piped,
                         resample_to_pipe(st, (size_t)samples, rate,
                                          &o->phase, piped) * 4);
    }

    if (rate != o->rate) {      /* first frame, or the rate changed */
        int rc;

        if (o->rate)
            audio_close();
        rc = o->backend == AUDIO_BACKEND_NONE
             ? audio_init(rate, 2)
             : audio_init_backend(o->backend, rate, 2);
        if (rc < 0) {
            fprintf(stderr, "mp3play: no audio output (backend compiled in?)\n");
            o->rate = 0;
            return -1;
        }
        o->rate = rate;
    }
    if (audio_write(st, samples) < 0)
        return -1;
    pos_written(samples, rate, 1);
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
            "usage: mp3play [-q] [-r N] [-v N] [-m] [-t] [-s POS] [-b pulse|oss|tinyalsa] file.mp3\n"
            "       mp3play -p [-q] [-r N] [-v N] [-m] [-t] [-s POS] file.mp3 > out.raw\n");
}

int main(int argc, char **argv) {
    static mp3dec_ex_t dec;
    struct out o;
    const char *path = NULL;
    long repeat = 1, pass;
    int i, rc = 0;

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
            o.quiet = 1;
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
        } else if (argv[i][0] != '-' && !path) {
            path = argv[i];
        } else {
            usage();
            return 2;
        }
    }
    /* at once: a volume signal before it would end the player */
    vol_init("mp3play", o.quiet);

    if (!path) {
        usage();
        return 2;
    }

    /* open() first only for a clear error message */
    {
        int fd = open(path, O_RDONLY);
        if (fd < 0) {
            fprintf(stderr, "mp3play: %s: %s\n", path, strerror(errno));
            return 1;
        }
        close(fd);
    }
    /* maps the file; scans it once for the frame index used by repeats */
    if (mp3dec_ex_open(&dec, path, MP3D_SEEK_TO_SAMPLE |
                       MP3D_ALLOW_MONO_STEREO_TRANSITION) != 0 ||
        dec.info.hz == 0) {
        fprintf(stderr, "mp3play: %s: no MP3 audio found\n", path);
        mp3dec_ex_close(&dec);
        return 1;
    }
    /* -s: minimp3 jumps exactly (MP3D_SEEK_TO_SAMPLE); positions count
       samples of all channels */
    if (pos_skip_s > 0) {
        uint64_t to = (uint64_t)(pos_skip_s * dec.info.hz + 0.5) *
                      (uint64_t)dec.info.channels;
        if (to < dec.samples && mp3dec_ex_seek(&dec, to) == 0)
            pos_skip_s = 0;
    }
    if (!o.quiet)
        fprintf(stderr, "mp3play: %s: %d Hz, %s, %d kbit/s\n", path,
                dec.info.hz, dec.info.channels == 1 ? "mono" : "stereo",
                dec.info.bitrate_kbps);

    /*
     * sigaction without SA_RESTART, so a blocked write returns on Ctrl-C.
     * Same behaviour on glibc, musl and uClibc.
     */
    {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = on_signal;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGINT, &sa, NULL);
        sigaction(SIGTERM, &sa, NULL);
    }

    for (pass = 0; !stop && (repeat < 1 || pass < repeat); pass++) {
        mp3dec_frame_info_t info;
        size_t frames = 0;

        if (pass > 0 && mp3dec_ex_seek(&dec, 0) != 0)
            break;
        if (pass > 0)
            pos_pass(0, 0);
        memset(&info, 0, sizeof(info));
        while (!stop) {
            mp3d_sample_t *pcm;
            /* a whole frame per call, so info always matches the samples */
            size_t n = mp3dec_ex_read_frame(&dec, &pcm, &info,
                                            MINIMP3_MAX_SAMPLES_PER_FRAME);

            if (n == 0 || !pcm || info.channels < 1)
                break;
            frames++;
            n = (size_t)pos_skip(pcm, (long)(n / (size_t)info.channels),
                                 info.channels, info.hz) * (size_t)info.channels;
            if (n == 0)
                continue;       /* -s: before the start position */
            if (emit(&o, pcm, (int)(n / (size_t)info.channels),
                     info.channels, info.hz) < 0) {
                if (!stop) {
                    if (o.to_stdout || o.rate)
                        fprintf(stderr, "mp3play: output failed\n");
                    rc = 1;
                }
                goto done;
            }
        }
        if (dec.last_error && !stop)
            fprintf(stderr, "mp3play: %s: stream format changes; stopped\n", path);
        if (frames == 0 && !stop) {
            fprintf(stderr, "mp3play: %s: no MP3 audio found\n", path);
            rc = 1;
            break;
        }
    }

done:
    if (o.rate) {
        if (stop)
            audio_drop();   /* interrupted: stop at once */
        else
            audio_close();  /* finished: play out what is buffered */
    }
    mp3dec_ex_close(&dec);
    return rc;
}
