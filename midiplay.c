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
 //midiplay.c
/*
 * Tiny MIDI player: realgraybox/mmidi (v1) synthesizes a General MIDI
 * sound set built in, with no soundfont file; audio.c for output.
 *
 *   midiplay [-q] [-r N] [-v N] [-m] [-t] [-s POS] [-b pulse|oss|tinyalsa] file.mid|-
 *   midiplay -p [-q] [-r N] [-v N] [-m] [-t] [-s POS] file.mid > out.raw
 *
 *   -q      quiet: no messages from midiplay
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
 * Plays Standard MIDI Files, format 0, 1 and 2, and RIFF RMID (.rmi).
 * The file is read into memory first, so -r works from a pipe too.
 *
 * Repeats are gapless (mmidi's loop mode): the song starts again at its
 * end-of-track marker, and notes still ringing carry on into the next
 * pass; the last pass ends with its tail. A song without length (all
 * events at once) cannot loop and is loaded again instead.
 *
 * Ctrl-C stops at once; a second Ctrl-C kills it.
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "third_party/mmidi/mmidi.h"
#include "audio/audio.h"
#include "volume.h"

#define RATE 44100              /* mmidi renders at this rate */
#define BLOCK 4096              /* frames per audio write */
#define STEP 256                /* frames per render: mm_passes() is checked
                                   after each, so a pass is counted exactly
                                   (any size gives the same output) */

static volatile sig_atomic_t stop;

static void on_signal(int sig) {
    stop = 1;
    signal(sig, SIG_DFL);   /* a second Ctrl-C kills the program */
}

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
            "usage: midiplay [-q] [-r N] [-v N] [-m] [-t] [-s POS] [-b pulse|oss|tinyalsa] file.mid|-\n"
            "       midiplay -p [-q] [-r N] [-v N] [-m] [-t] [-s POS] file.mid > out.raw\n");
}

int main(int argc, char **argv) {
    static short pcm[BLOCK * 2];
    enum audio_backend backend = AUDIO_BACKEND_NONE;
    const char *path = NULL;
    unsigned char *data;
    size_t size = 0;
    mm_synth *synth;
    FILE *f;
    long repeat = 1, reloads = 0, passes_seen = 0;
    int quiet = 0, to_stdout = 0, opened = 0, i, rc = 0;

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
            to_stdout = 1;
        } else if ((strcmp(argv[i], "-r") == 0 ||
                    strcmp(argv[i], "--loop") == 0) && i + 1 < argc) {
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
        } else if ((argv[i][0] != '-' || strcmp(argv[i], "-") == 0) && !path) {
            path = argv[i];
        } else {
            usage();
            return 2;
        }
    }
    /* at once: a volume signal before it would end the player */
    vol_init("midiplay", quiet);

    if (!path) {
        usage();
        return 2;
    }

    f = strcmp(path, "-") == 0 ? stdin : fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "midiplay: %s: %s\n", path, strerror(errno));
        return 1;
    }
    data = read_all(f, &size);
    if (f != stdin)
        fclose(f);
    if (!data) {
        fprintf(stderr, "midiplay: %s: cannot read it\n", path);
        return 1;
    }

    synth = mm_create(RATE);
    if (!synth) {
        fprintf(stderr, "midiplay: out of memory\n");
        free(data);
        return 1;
    }
    if (mm_load_mem(synth, data, size) != 0) {
        fprintf(stderr, "midiplay: %s: not a usable MIDI file\n", path);
        mm_free(synth);
        free(data);
        return 1;
    }
    if (!quiet)
        fprintf(stderr, "midiplay: %s: General MIDI, built-in sounds\n", path);
    /* gapless repeats: loop, and stop looping during the last pass */
    if (repeat != 1)
        mm_set_loop(synth, 1);
    /* -s: mmidi jumps there without rendering (the events up to it are
       applied; notes held at that point stay silent) */
    if (pos_skip_s > 0) {
        mm_skip(synth, (long)(pos_skip_s * RATE + 0.5));
        pos_skip_s = 0;
        passes_seen = mm_passes(synth);
    }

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

    if (!to_stdout) {
        if ((backend == AUDIO_BACKEND_NONE ? audio_init(RATE, 2)
                                           : audio_init_backend(backend, RATE, 2)) < 0) {
            fprintf(stderr, "midiplay: no audio output (backend compiled in?)\n");
            mm_free(synth);
            free(data);
            return 1;
        }
        opened = 1;
    }

    while (!stop) {
        int n = 0, over = 0, err;

        /* fill a block, a few frames at a time, watching the pass count */
        while (n < BLOCK) {
            int got = mm_render(synth, pcm + 2 * n, STEP);

            n += got;
            /* a new pass began in these frames (to within STEP) */
            if (mm_passes(synth) + reloads != passes_seen) {
                passes_seen = mm_passes(synth) + reloads;
                pos_pass(n, RATE);
            }
            /* the last pass has begun: let it end, with its tail */
            if (repeat > 1 && mm_passes(synth) + reloads >= repeat - 1)
                mm_set_loop(synth, 0);
            if (got < STEP) {
                over = 1;
                break;
            }
        }

        if (n > 0) {
            vol_apply(pcm, (size_t)n * 2);
            err = to_stdout ? write_all(STDOUT_FILENO, pcm, (size_t)n * 4)
                            : audio_write(pcm, n);
            if (err < 0) {
                if (!stop) {
                    fprintf(stderr, "midiplay: output failed\n");
                    rc = 1;
                }
                break;
            }
            pos_written(n, RATE, !to_stdout);
        }
        if (over) {
            /*
             * The song ended. With looping on, it ends only if it has no
             * length (it cannot loop): load it again for the next pass.
             */
            long done = mm_passes(synth) + reloads + 1;

            if (repeat >= 1 && done >= repeat)
                break;
            reloads = done;
            if (mm_load_mem(synth, data, size) != 0)
                break;
        }
    }

    if (opened) {
        if (stop)
            audio_drop();   /* interrupted: stop at once */
        else
            audio_close();  /* finished: play out what is buffered */
    }
    mm_free(synth);
    free(data);
    return rc;
}
