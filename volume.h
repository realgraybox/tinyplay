/*
 * volume.h - software volume, mute and the playing position for the
 * tinyplay players.
 *
 *   -v N      start at N percent, 0 to 100 (default 100: the samples
 *             are left exactly as they are)
 *   -m        start muted
 *   -t        report the position: "NAME: time 12.5" on stderr every
 *             half second of sound heard, from the start of the pass
 *             being heard (with -r each pass starts again at 0)
 *   -s POS    start at POS: seconds (12.5), m:ss or h:mm:ss; only the
 *             first pass, -r's others start at 0
 *   SIGUSR1   3 dB louder, up to 100%
 *   SIGUSR2   3 dB softer; below about -48 dB, silent
 *   SIGURG    mute on/off; louder or softer also ends the mute.
 *             (SIGURG is ignored by default, so sending it to a player
 *             without mute does nothing.)
 *
 * The volume scales the samples just before they are output, so it is
 * the same on every backend and with -p, and the system mixer is left
 * alone. It never goes above 100%, so it never clips. A change heard
 * from the next block on, within a few tens of milliseconds.
 *
 * Each player includes this once and calls vol_option() for -v,
 * vol_init() after reading its options, vol_apply() on every block of
 * samples before it is output, pos_written() after it, and pos_pass()
 * where a new pass begins. For -s it jumps where its decoder can (and
 * clears pos_skip_s, or leaves what is still to go), and runs every
 * decoded block through pos_skip(), which drops audio until the start
 * position is reached: the way for decoders that cannot jump, and for
 * stdin.
 *
 * The position is what has been heard: the frames written less those
 * the device still holds (audio_queued_frames()). Pulse cannot tell
 * yet, so there it runs ahead by the server's buffer (about 0.1 s).
 */
#ifndef TINYPLAY_VOLUME_H
#define TINYPLAY_VOLUME_H

#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/*
 * SA_RESTART is POSIX 2008; C libraries older than that (uClibc 0.9.27)
 * hide it from programs asking for POSIX 2008. Its value on Linux:
 */
#ifndef SA_RESTART
# if defined(__alpha__) || defined(__sparc__)
#  define SA_RESTART 0x00000002
# elif defined(__hppa__)
#  define SA_RESTART 0x00000040
# else
#  define SA_RESTART 0x10000000
# endif
#endif

/*
 * In tinyplay (make multi) the players share one copy of all this, in
 * volume.c, and see only the declarations (VOLUME_SHARED); the single
 * players each have their own, static.
 */
#if defined(VOLUME_SHARED) && !defined(VOLUME_IMPL)

extern double pos_skip_s;
int  vol_option(const char *s);
void vol_init(const char *name, int quiet);
void vol_apply(int16_t *s, size_t n);
void pos_pass(long frames_ahead, int rate);
void pos_written(long frames, int rate, int to_device);
int  vol_flag(const char *arg);
int  pos_option(const char *arg);
long pos_skip(int16_t *pcm, long frames, int channels, int rate);

#else

#ifdef VOLUME_IMPL
# define VOL_FN                 /* volume.c: the one copy */
#elif defined(__GNUC__)
# define VOL_FN static __attribute__((unused))  /* a player may not need all */
#else
# define VOL_FN static
#endif

#define VOL_UNITY 32768         /* gain at 100% */
#define VOL_MIN   130           /* about -48 dB: one step lower is silence */
#define VOL_UP    46286         /* +3 dB, as a fraction of 32768 */
#define VOL_DOWN  23198         /* -3 dB */

static int vol_gain = VOL_UNITY;
static volatile sig_atomic_t vol_ups, vol_downs, vol_mutes; /* by the handler */
static sig_atomic_t vol_ups_done, vol_downs_done, vol_mutes_done;
static int vol_muted;
static const char *vol_name;
static int vol_quiet;

static void vol_signal(int sig) {
    if (sig == SIGUSR1)
        vol_ups++;
    else if (sig == SIGUSR2)
        vol_downs++;
    else
        vol_mutes++;
}

/* -v's argument: 0 on success, -1 if it is not 0 to 100. */
VOL_FN int vol_option(const char *s) {
    int n = 0;

    if (*s == '\0')
        return -1;
    for (; *s; s++) {
        if (*s < '0' || *s > '9' || n > 100)
            return -1;
        n = n * 10 + (*s - '0');
    }
    if (n > 100)
        return -1;
    vol_gain = (int)((long)n * VOL_UNITY / 100);
    return 0;
}

/*
 * The signals for louder and softer. SA_RESTART: a signal arriving in
 * the middle of writing to the device or the sound server must not
 * look like an error there.
 */
VOL_FN void vol_init(const char *name, int quiet) {
    struct sigaction sa;

    vol_name = name;
    vol_quiet = quiet;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = vol_signal;
    sa.sa_flags = SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaddset(&sa.sa_mask, SIGUSR1);
    sigaddset(&sa.sa_mask, SIGUSR2);
    sigaddset(&sa.sa_mask, SIGURG);
    sigaction(SIGUSR1, &sa, NULL);
    sigaction(SIGUSR2, &sa, NULL);
    sigaction(SIGURG, &sa, NULL);
}

/* n int16 samples (all channels), in place. */
VOL_FN void vol_apply(int16_t *s, size_t n) {
    sig_atomic_t ups = vol_ups, downs = vol_downs, mutes = vol_mutes;
    size_t i;

    if (ups != vol_ups_done || downs != vol_downs_done ||
        mutes != vol_mutes_done) {
        int pct;

        for (; vol_mutes_done != mutes; vol_mutes_done++)
            vol_muted = !vol_muted;
        if (ups != vol_ups_done || downs != vol_downs_done)
            vol_muted = 0;

        for (; vol_ups_done != ups; vol_ups_done++) {
            vol_gain = vol_gain == 0 ? VOL_MIN
                                     : (int)((long)vol_gain * VOL_UP / 32768);
            if (vol_gain > VOL_UNITY - VOL_UNITY / 64)  /* rounding */
                vol_gain = VOL_UNITY;
        }
        for (; vol_downs_done != downs; vol_downs_done++) {
            vol_gain = (int)((long)vol_gain * VOL_DOWN / 32768);
            if (vol_gain < VOL_MIN)
                vol_gain = 0;
        }
        pct = (int)(((long)vol_gain * 100 + VOL_UNITY / 2) / VOL_UNITY);
        if (!vol_quiet) {
            if (vol_gain > 0 && pct == 0)
                fprintf(stderr, "%s: volume <1%%%s\n", vol_name,
                        vol_muted ? " (muted)" : "");
            else
                fprintf(stderr, "%s: volume %d%%%s\n", vol_name, pct,
                        vol_muted ? " (muted)" : "");
        }
    }

    if (vol_muted) {
        memset(s, 0, n * sizeof(*s));
        return;
    }
    if (vol_gain == VOL_UNITY)
        return;
    for (i = 0; i < n; i++)
        s[i] = (int16_t)(((int32_t)s[i] * vol_gain) >> 15);
}

/* the position (-t) */
static int pos_on;
static double pos_us;           /* written, all passes, in microseconds */
static double pos_pass_us[2] = { 0, 0 };   /* where this pass and the one before began */
static double pos_pass_off[2] = { 0, 0 };  /* and the file time they began at (-s) */
VOL_FN double pos_skip_s;       /* -s: seconds still to drop */
static long pos_last = -1;      /* the half second last reported */

/* A new pass begins frames_ahead frames after what is written so far. */
VOL_FN void pos_pass(long frames_ahead, int rate) {
    pos_pass_us[1] = pos_pass_us[0];
    pos_pass_us[0] = pos_us + (rate > 0 ? frames_ahead * 1e6 / rate : 0);
    pos_pass_off[1] = pos_pass_off[0];
    pos_pass_off[0] = 0;
}

/* frames have been written at rate; to_device: not to a pipe (-p) */
VOL_FN void pos_written(long frames, int rate, int to_device) {
    double heard, start, off;
    long half;
    int q;

    if (!pos_on || rate <= 0)
        return;
    pos_us += frames * 1e6 / rate;
    q = to_device ? audio_queued_frames() : 0;
    heard = pos_us - (q > 0 ? q * 1e6 / rate : 0);
    if (heard >= pos_pass_us[0]) {
        start = pos_pass_us[0];
        off = pos_pass_off[0];
    } else {
        start = pos_pass_us[1];
        off = pos_pass_off[1];
    }
    if (heard < start)
        return;
    half = (long)((heard - start + off) / 500000);
    if (half != pos_last) {
        pos_last = half;
        fprintf(stderr, "%s: time %ld.%d\n", vol_name, half / 2, half % 2 ? 5 : 0);
    }
}

/* -m and -t; 1 if arg was one of them */
VOL_FN int vol_flag(const char *arg) {
    if (strcmp(arg, "-m") == 0)
        vol_muted = 1;
    else if (strcmp(arg, "-t") == 0)
        pos_on = 1;
    else
        return 0;
    return 1;
}

/* -s's argument: seconds, m:ss or h:mm:ss, with a fraction. 0, or -1. */
VOL_FN int pos_option(const char *arg) {
    double t = 0, part = 0, scale = 0;
    int digits = 0, fields = 1;
    const char *p;

    for (p = arg; *p; p++) {
        if (*p >= '0' && *p <= '9') {
            if (scale > 0) {
                part += (*p - '0') * scale;
                scale /= 10;
            } else {
                part = part * 10 + (*p - '0');
            }
            digits++;
        } else if (*p == '.' && scale == 0 && digits) {
            scale = 0.1;
        } else if (*p == ':' && scale == 0 && digits && fields < 3) {
            t = (t + part) * 60;
            part = 0;
            digits = 0;
            fields++;
        } else {
            return -1;
        }
    }
    if (!digits || t + part > 1e7)
        return -1;
    pos_skip_s = t + part;
    pos_pass_off[0] = pos_skip_s * 1e6;
    return 0;
}

/*
 * frames of decoded audio (interleaved int16) at rate: drops what lies
 * before the -s position and moves the rest to the front. The frames
 * left, 0 if all were dropped.
 */
VOL_FN long pos_skip(int16_t *pcm, long frames, int channels, int rate) {
    long drop;

    if (pos_skip_s <= 0 || rate <= 0 || frames <= 0)
        return frames;
    drop = (long)(pos_skip_s * rate + 0.5);
    if (drop >= frames) {
        pos_skip_s -= (double)frames / rate;
        if (pos_skip_s * rate < 0.5)
            pos_skip_s = 0;
        return 0;
    }
    memmove(pcm, pcm + (size_t)drop * (size_t)channels,
            (size_t)(frames - drop) * (size_t)channels * sizeof(*pcm));
    pos_skip_s = 0;
    return frames - drop;
}

#endif /* the code */

#endif
