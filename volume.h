/*
 * volume.h - software volume for the tinyplay players.
 *
 *   -v N      start at N percent, 0 to 100 (default 100: the samples
 *             are left exactly as they are)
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
 * vol_init() after setting up its other signals, and vol_apply() on
 * every block of samples it outputs.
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
static int vol_option(const char *s) {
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
static void vol_init(const char *name, int quiet) {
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
static void vol_apply(int16_t *s, size_t n) {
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

#endif
