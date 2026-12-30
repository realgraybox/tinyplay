/* zlib License
 * 
 * Copyright (c) 2026 M.Glargaard aka realgraybox
 * 
 * This software is provided 'as-is', without any express or implied
 * warranty. In no event will the authors be held liable for any damages
 * arising from the use of this software.
 * 
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 * 
 * 1. The origin of this software must not be misrepresented; you must not
 *    claim that you wrote the original software. If you use this software
 *    in a product, an acknowledgment in the product documentation would be
 *    appreciated but is not required.
 * 2. Altered source versions must be plainly marked as such, and must not be
 *    misrepresented as being the original software.
 * 3. This notice may not be removed or altered from any source distribution.
 */
 
/*
 * mmidi.c - minimal embedded General MIDI player (see mmidi.h).
 *
 * Synth: wavetable voices with the SoundFont 2 voice model, limited to what
 * the instrument tables use: volume envelope, modulation envelope (to pitch
 * and filter cutoff), two triangle LFOs (to volume / pitch), resonant
 * lowpass, velocity to filter cutoff (a zone modulator), key ranges,
 * layering, tuning, and the SF2 default modulators for velocity, volume,
 * expression, pan, mod wheel and pitch bend (range via RPN 0).  Waves are
 * band-limited per key range.
 * A small stereo reverb (Schroeder/Freeverb style) is fed by each zone's
 * reverb send plus 20 % of CC 91 (the SoundFont default modulator).
 *
 * Build: cc -O2 -c mmidi.c
 *   -DMM_NO_OSS       leave out the OSS player (mm_play_file)
 *   -DMM_NO_REVERB    leave out the reverb
 *   -DMM_PLAIN        one full-band wave per instrument, like "mksf2 -n":
 *                     brighter high notes, with some aliasing
 */
#include "mmidi.h"
#include "gm_tables.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define NGEN      61
#define MAXVOICE  64
#define BLOCK     32          /* control-rate block (samples) */
#ifndef MM_MAX_GAP
#define MM_MAX_GAP 64         /* longest silence between two events, in beats */
#endif
#define CYCLE     256         /* points per tonal wave cycle */
#define F60       261.6255653
#define MASTER    0.35f

/* ---------- waves (built once) ---------- */
typedef struct { float *d; int ls, le; double rate; } Wave;
static Wave wv[NWAVES][NBANDS];
static int built_rate;

static float nz_gain[64];                      /* live noise colours' gain, at the rate of build_waves */
static float mt_gain[64];                      /* live rings' gain, likewise */

static int build_waves(int rate) {
    if (built_rate) return 0;
    for (int w = 0; w < W_NOISE; w++) {
        const WaveDef wd = gm_wave(w);
        int A = wd.atk_cycles, len = (A + 1) * CYCLE + 2, prev = -1, last = -1;
        double scale = 0;
        for (int b = 0; b < NBANDS; b++) {
            if (!gm_band_used(w, b)) continue;     /* left empty: see pick_wave */
            int nh = gm_band_harmonics(w, b, rate);
#ifdef MM_PLAIN
            nh = (int)(0.45 * rate / F60);
            if (nh > wd.nharm) nh = wd.nharm;
#endif
            if (nh == prev) { wv[w][b] = wv[w][last]; continue; }
            prev = nh; last = b;
            float *d = malloc(len * sizeof *d);
            double *x = malloc(len * sizeof *x);
            if (!d || !x) { free(d); free(x); return -1; }
            for (int i = 0; i < len; i++)
                x[i] = gm_wave_point(w, nh, (double)i / CYCLE, i < A * CYCLE ? 1 - (double)i / (A * CYCLE) : 0);
            if (scale == 0) {
                double e = 0, pk = 0;
                for (int i = A * CYCLE; i < (A + 1) * CYCLE; i++) e += x[i] * x[i];
                for (int i = 0; i < len; i++) if (fabs(x[i]) > pk) pk = fabs(x[i]);
                scale = wd.rms > 0 ? wd.rms / sqrt(e / CYCLE) : -wd.rms;
                if (pk * scale > 32000) scale = 32000 / pk;
                scale /= 32768;
            }
            for (int i = 0; i < len; i++) d[i] = (float)(x[i] * scale);
            free(x);
            wv[w][b] = (Wave){d, A * CYCLE, (A + 1) * CYCLE, CYCLE * F60};
        }
    }
    int16_t *n = malloc(GM_NOISE_LEN * sizeof *n);
    float *d = malloc(GM_NOISE_LEN * sizeof *d);
    if (!n || !d) { free(n); free(d); return -1; }
    gm_make_noise(n);
    for (int i = 0; i < GM_NOISE_LEN; i++) d[i] = n[i] / 32768.0f;
    free(n);
    memset(nz_gain, 0, sizeof nz_gain);         /* measured again at this rate */
    memset(mt_gain, 0, sizeof mt_gain);
    for (int w = W_NZ0; w < W_HISS; w++) {      /* noise colours and metals: made live in render, */
        for (int b = 0; b < NBANDS; b++) wv[w][b] = (Wave){NULL, 0, 1, rate};
        int np, kind = -1, used = 0; double bw;
        if (w - W_NZ0 >= GM_NZ_COUNT) {
            const unsigned char *m = gm_metal(w - W_NZ0 - GM_NZ_COUNT, &np, &bw, &kind);
            for (int b = 0; b < NBANDS; b++) used |= gm_band_used(w, b);
            if (kind == 2 && used) {            /* except a dense metal: a loop */
                int16_t *t = malloc(GM_MT_LEN * sizeof *t);
                float *td = malloc(GM_MT_LEN * sizeof *td);
                if (!t || !td) { free(t); free(td); free(d); return -1; }
                gm_make_dense(m, np, t);
                for (int i = 0; i < GM_MT_LEN; i++) td[i] = t[i] / 32768.0f;
                free(t);
                for (int b = 0; b < NBANDS; b++) wv[w][b] = (Wave){td, 0, GM_MT_LOOP, GM_MT_RATE};
            }
        }
    }
    for (int b = 0; b < NBANDS; b++) {
        wv[W_NOISE][b] = (Wave){d, GM_NOISE_LS, GM_NOISE_LE, GM_NOISE_RATE};
        wv[W_HISS][b] = (Wave){NULL, 0, 1, rate};    /* made in render */
    }
    built_rate = rate;
    return 0;
}

/* the version of wave w for band b; a band that no zone reaches (fitted waves
   are only built where their key ranges play them) falls back to the nearest
   higher band, which has fewer harmonics and cannot alias, else a lower one */
static const Wave *pick_wave(int w, int b) {
    if (w >= W_NZ0) return &wv[w][0];          /* live: colours, metals, W_HISS */
    for (int i = b; i < NBANDS; i++) if (wv[w][i].d) return &wv[w][i];
    for (int i = b - 1; i >= 0; i--) if (wv[w][i].d) return &wv[w][i];
    return &wv[W_NOISE][0];
}

/* ---------- zones (resolved once from the tables) ---------- */
typedef struct { short g[NGEN]; unsigned char lo, hi; unsigned short ref; } Zn;   /* ref: a wave (over 255) or instrument */
static Zn *iz, *pz;           /* allocated once in build_zones, as many as the tables have */
static int ifirst[NINST + 1], pfirst[130];

static void zn_apply(Zn *z, const GmZone *src) {
    for (int i = 0; i < src->n; i++) {
        int op = src->g[i].op, v = src->g[i].val;
        if (op == G_KEYRANGE) { z->lo = v & 255; z->hi = v >> 8; }
        else if (op == G_SAMPLE || op == G_INST) z->ref = v;
        else if (op < NGEN) z->g[op] = v;
    }
}

/* parse one table into zones; defaults for instruments, zeros for presets */
static int zn_load(Zn *out, const short *def, int is_inst, int simple_inst) {
    GmZone zs[GM_MAXZONES];
    Zn base = {{0}, 0, 127, 0};
    int refop = is_inst ? G_SAMPLE : G_INST, n = 0, nz;
    if (is_inst) {
        static const int tc[] = {G_MODLFO_DELAY, G_VIBLFO_DELAY, G_MODENV_DELAY, G_MODENV_ATK,
                                 G_MODENV_HOLD, G_MODENV_DEC, G_MODENV_REL,
                                 G_DLYV, G_ATKV, G_HOLDV, G_DECV, G_RELV};
        for (unsigned i = 0; i < sizeof tc / sizeof *tc; i++) base.g[tc[i]] = -12000;
        base.g[G_FC] = 13500;
        base.g[G_SCALE] = 100;
        base.g[G_REVERB] = GM_REVERB_SEND;
    }
    if (!def) { out[0] = base; out[0].ref = simple_inst; return 1; }
    nz = gm_parse_zones(def, zs);
    int z = 0;
    if (nz && !gm_zone_has(&zs[0], refop)) zn_apply(&base, &zs[z++]);   /* global zone */
    for (; z < nz; z++) { out[n] = base; zn_apply(&out[n++], &zs[z]); }
    return n;
}

/* how many zones zn_load makes from a table */
static int zn_count(const short *def, int is_inst) {
    GmZone zs[GM_MAXZONES];
    if (!def) return 1;
    int nz = gm_parse_zones(def, zs);
    return nz - (nz && !gm_zone_has(&zs[0], is_inst ? G_SAMPLE : G_INST));
}

static int build_zones(void) {
    if (iz) return 0;
    int ni = 0, np = 1;                                   /* np: the drum kit's zone */
    for (int k = 0; k < NINST; k++) ni += zn_count(insts[k].def, 1);
    for (int p = 0; p < 128; p++) np += zn_count(gm[p].def, 0);
    iz = malloc(ni * sizeof *iz); pz = malloc(np * sizeof *pz);
    if (!iz || !pz) { free(iz); free(pz); iz = pz = NULL; return -1; }
    int n = 0;
    for (int k = 0; k < NINST; k++) { ifirst[k] = n; n += zn_load(iz + n, insts[k].def, 1, 0); }
    ifirst[NINST] = n;
    n = 0;
    for (int p = 0; p < 129; p++) {
        pfirst[p] = n;
        int k = p < 128 ? zn_load(pz + n, gm[p].def, 0, gm[p].inst) : zn_load(pz + n, NULL, 0, PERC);
        for (int z = n; p < 128 && z < n + k; z++) pz[z].g[G_ATTEN] += GM_DB_TO_ATTEN(gm_vol_db[p]);
        n += k;
    }
    pfirst[129] = n;
    return 0;
}

/* ---------- synth state ---------- */
enum { ST_DELAY, ST_ATTACK, ST_HOLD, ST_DECAY, ST_SUSTAIN, ST_RELEASE };

typedef struct {
    int on, ch, key, held, stage;
    int fresh;                       /* started, not rendered yet */
    int excl;                        /* drum choke group, 0 = none */
    unsigned age;
    const Wave *w;
    double pos, ratio, note;         /* note: effective MIDI pitch at rest */
    uint32_t seed;                   /* W_HISS noise generator */
    float cb0, cb1, ca1, ca2, cfl, cg, cx1, cx2, cy1, cy2;   /* live noise colour: highpass, floor, gain */
    int colour;                      /* a live noise colour (W_NZ0 + k), else 0 */
    int metal;                       /* partials of a live metal (cymbals), else 0 */
    double t, ea, cb;                /* envelope time, attack amp, attenuation cB */
    double dly, atk, hold, dec, rel, sus;
    double atten;                    /* static attenuation cB (gen + velocity) */
    double ml_ph, ml_inc, ml_dly, vl_ph, vl_inc, vl_dly;
    double ml_vol, ml_pitch, vl_pitch, pan;
    float rsend;                     /* the zone's reverb send, 0..1 */
    double mt, mval, mdly, matk, mhold, mdec, msus, mrel;   /* modulation envelope */
    double me_pitch, me_fc, fc, q;   /* its targets (cents); filter cutoff (cents), Q (cB) */
    int mstage;
    float gain, b0, b1, b2, a1, a2, x1, x2, y1, y2;
    int filt;                        /* 0 off, 1 fixed, 2 recomputed every block */
} Voice;

typedef struct {
    int prog, vol, expr, pan, mod, sus, rpn, range, rev;
    double bend;
} Chan;

typedef struct { uint32_t tick, seq, tempo; uint8_t type, ch, a, b; } Ev;
enum { EV_NOTE_OFF, EV_NOTE_ON, EV_CONTROL, EV_PROGRAM, EV_PITCH, EV_TEMPO, EV_END,
       EV_RESET };                    /* format 2: a new track (sequence) starts */

#ifndef MM_NO_REVERB
/* ---------- reverb: 4 damped combs + 2 allpasses per side (Freeverb) ---------- */
#define NCOMB 4
#define NALLP 2
#define RV_FEEDBACK 0.82f        /* room size: longer tail when closer to 1 */
#define RV_DAMP     0.25f        /* high-frequency damping in the tail */
#define RV_WET      2.5f         /* reverb output level */
typedef struct { float *b, st; int n, i; } Comb;
typedef struct { float *b; int n, i; } Allp;
typedef struct { Comb c[2][NCOMB]; Allp a[2][NALLP]; float *mem; } Reverb;

static int rv_init(Reverb *r, int rate) {
    static const int cl[NCOMB] = {1116, 1277, 1422, 1557}, al[NALLP] = {556, 341};
    int len[2][NCOMB + NALLP], total = 0;
    for (int ch = 0; ch < 2; ch++)          /* right side 23 samples longer: stereo */
        for (int k = 0; k < NCOMB + NALLP; k++)
            total += len[ch][k] = ((k < NCOMB ? cl[k] : al[k - NCOMB]) + 23 * ch) * rate / 44100 + 1;
    float *m = r->mem = calloc(total, sizeof *m);
    if (!m) return -1;
    for (int ch = 0; ch < 2; ch++)
        for (int k = 0; k < NCOMB + NALLP; k++) {
            if (k < NCOMB) { r->c[ch][k].b = m; r->c[ch][k].n = len[ch][k]; }
            else { r->a[ch][k - NCOMB].b = m; r->a[ch][k - NCOMB].n = len[ch][k]; }
            m += len[ch][k];
        }
    return 0;
}

static void rv_clear(Reverb *r) {
    for (int ch = 0; ch < 2; ch++) {
        for (int k = 0; k < NCOMB; k++) {
            Comb *c = &r->c[ch][k];
            memset(c->b, 0, c->n * sizeof *c->b); c->i = 0; c->st = 0;
        }
        for (int k = 0; k < NALLP; k++) {
            Allp *a = &r->a[ch][k];
            memset(a->b, 0, a->n * sizeof *a->b); a->i = 0;
        }
    }
}

static void rv_run(Reverb *r, const float *in, float *mix, int n) {
    for (int k = 0; k < n; k++) {
        float x = in[k] * 0.03f + 1e-18f;   /* tiny offset keeps the loops out of denormals */
        for (int ch = 0; ch < 2; ch++) {
            float y = 0;
            for (int j = 0; j < NCOMB; j++) {
                Comb *c = &r->c[ch][j];
                float o = c->b[c->i];
                c->st = o * (1 - RV_DAMP) + c->st * RV_DAMP;
                c->b[c->i] = x + c->st * RV_FEEDBACK;
                if (++c->i >= c->n) c->i = 0;
                y += o;
            }
            for (int j = 0; j < NALLP; j++) {
                Allp *a = &r->a[ch][j];
                float bo = a->b[a->i];
                a->b[a->i] = y + bo * 0.5f;
                if (++a->i >= a->n) a->i = 0;
                y = bo - y;
            }
            mix[2 * k + ch] += y * RV_WET;
        }
    }
}
#endif

struct mm_synth {
    int rate;
    Voice v[MAXVOICE];
    float mt[GM_MT_COUNT ? MAXVOICE : 1][GM_MT_MAX][5];   /* live metals: re, im, cos, sin, |z|^2 per partial */
    Chan c[16];
    unsigned age;
    Ev *ev;
    int nev, cap, cur;
    unsigned tpq;
    double tempo, now, next_t, last_tick_t;
    uint32_t last_tick;
    int tail, quiet, ended;
    int loaded;                       /* a file is loaded: the song can end */
    int loop;                         /* mm_set_loop: the song starts again at its end */
    int passes;                       /* how many times it has started again (mm_passes) */
    short pend[2 * BLOCK];            /* the current block's frames ... */
    int npend, ppos;                  /* ... and how many of them are handed out */                  /* samples after the last event, with and without voices */
#ifndef MM_NO_REVERB
    Reverb rv;
    float rv_in[BLOCK];
#endif
};

static double tc2s(int tc) { return pow(2, tc / 1200.0); }
static double cb2a(double cb) { return pow(10, -cb / 200); }
static double tri(double ph) { return ph < .25 ? 4 * ph : ph < .75 ? 2 - 4 * ph : 4 * ph - 4; }

static void reset_chans(mm_synth *s) {
    for (int i = 0; i < 16; i++)
        s->c[i] = (Chan){0, 100, 127, 64, 0, 0, 0x3fff, 2, 40, 0};   /* GM default reverb 40 */
}

mm_synth *mm_create(int rate) {
    mm_synth *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->rate = rate;
    if (build_waves(rate) < 0 || build_zones() < 0) { free(s); return NULL; }
    reset_chans(s);
#ifndef MM_NO_REVERB
    if (rv_init(&s->rv, rate) < 0) { free(s); return NULL; }
#endif
    s->tempo = 500000;
    s->tpq = 96;
    return s;
}

void mm_free(mm_synth *s) {
    if (!s) return;
#ifndef MM_NO_REVERB
    free(s->rv.mem);
#endif
    free(s->ev);
    free(s);
}

/* ---------- voices ---------- */
/* RBJ lowpass coefficients for cutoff fc (cents) and resonance q (cB) */
static void set_filter(Voice *v, double fc_cents, double q_cb, int rate) {
    double fc = 8.176 * tc2s((int)fc_cents);
    if (fc > 0.45 * rate) fc = 0.45 * rate;
    if (fc < 20) fc = 20;
    double q = pow(10, (q_cb / 10.0 - 3.01) / 20);
    double c = cos(2 * M_PI * fc / rate), al = sqrt(1 - c * c) / (2 * q), a0 = 1 + al;
    v->b0 = v->b2 = (float)((1 - c) / 2 / a0); v->b1 = (float)((1 - c) / a0);
    v->a1 = (float)(-2 * c / a0); v->a2 = (float)((1 - al) / a0);
}

static Voice *alloc_voice(mm_synth *s) {
    Voice *best = NULL;
    double bestscore = 1e9;
    for (int i = 0; i < MAXVOICE; i++) {
        Voice *v = &s->v[i];
        if (!v->on) return v;
        /* steal: released voices first, then the quietest, then the oldest */
        double score = (v->fresh ? 100 : v->gain) + (v->stage == ST_RELEASE ? 0 : 10) +
                       (s->age - v->age) * -1e-6;
        if (score < bestscore) { bestscore = score; best = v; }
    }
    return best;
}


/* a live noise colour: white noise (as W_HISS) through the colour's highpass,
   plus its white floor, scaled to the loop's level (GM_NZ_RMS) */
static void set_colour(Voice *v, int k, double rate) {
    double w0 = 2 * M_PI * gm_nz_hp[k] / rate, al = sin(w0) / (2 * 0.7071), c = cos(w0), a0 = 1 + al;
    v->colour = 1;
    v->cb0 = (float)((1 + c) / 2 / a0); v->cb1 = (float)(-(1 + c) / a0);
    v->ca1 = (float)(-2 * c / a0); v->ca2 = (float)((1 - al) / a0);
    v->cfl = gm_nz_floor[k] ? (float)pow(10, -gm_nz_floor[k] / 20.0) : 0;
    if (!nz_gain[k]) {                          /* once: the level of this colour, measured */
        uint32_t sd = 12345; double x1 = 0, x2 = 0, y1 = 0, y2 = 0, e = 0;
        for (int i = 0; i < 32768; i++) {
            sd = sd * 1664525u + 1013904223u;
            double u = (int32_t)sd / 2147483648.0;
            double y = v->cb0 * (u + x2) + v->cb1 * x1 - v->ca1 * y1 - v->ca2 * y2;
            x2 = x1; x1 = u; y2 = y1; y1 = y;
            if (i >= 1024) e += (y + v->cfl * u) * (y + v->cfl * u);
        }
        nz_gain[k] = (float)(GM_NZ_RMS / 32768.0 / sqrt(e / (32768 - 1024)));
    }
    v->cg = nz_gain[k] / 2147483648.0f;
}

/* a live metal: its partials as oscillators (rotating phasors) with new
   random phases on every hit, at the loop's level (GM_NZ_RMS) */
static void set_metal(mm_synth *s, Voice *v, int k) {
    int np, kind; double bw;
    const unsigned char *m = gm_metal(k, &np, &bw, &kind);
    if (kind == 2) {                            /* a dense loop: each hit starts elsewhere in it */
        v->pos = (v->seed >> 8) % GM_MT_LOOP;
        return;
    }
    float (*z)[5] = s->mt[GM_MT_COUNT ? v - s->v : 0];
    double e = 0;
    int n = 0;
    uint32_t sd = v->seed;
    for (int p = 0; p < np && n < GM_MT_MAX; p++) {
        const unsigned char *q = m + 3 * p;
        double f = q[0] << 8 | q[1], a = pow(10, -q[2] / 40.0), w = 2 * M_PI * f / s->rate;
        if (f > 0.45 * s->rate) continue;
        if (bw > 0) {                           /* ring: a resonator; z = y1, y2, a1, a2, gain */
            double a1, a2, g;
            gm_ring_coef(f, bw, s->rate, &a1, &a2, &g);
            z[n][0] = z[n][1] = 0; z[n][2] = (float)a1; z[n][3] = (float)a2; z[n][4] = (float)(g * a);
            n++; continue;
        }
        sd = sd * 1664525u + 1013904223u;
        double ph = 2 * M_PI * (sd >> 8) / 16777216.0;
        z[n][0] = (float)(a * cos(ph)); z[n][1] = (float)(a * sin(ph));
        z[n][2] = (float)cos(w); z[n][3] = (float)sin(w); z[n][4] = (float)(a * a);
        e += a * a / 2; n++;
    }
    if (bw > 0) {                               /* the ring's level, measured once at this rate */
        if (!mt_gain[k]) {
            float y[64][2] = {{0}};
            uint32_t r = 99; double e2 = 0;
            for (int i = 0; i < 32768; i++) {
                r = r * 1664525u + 1013904223u;
                double u = (int32_t)r / 2147483648.0, x = 0;
                for (int p = 0; p < n; p++) {
                    double yy = z[p][4] * u - z[p][2] * y[p][0] - z[p][3] * y[p][1];
                    y[p][1] = y[p][0]; y[p][0] = (float)yy; x += yy;
                }
                if (i >= 4096) e2 += x * x;
            }
            mt_gain[k] = (float)(GM_NZ_RMS / 32768.0 / sqrt(e2 / (32768 - 4096) + 1e-20));
        }
        for (int p = 0; p < n; p++) z[p][4] *= mt_gain[k] / 2147483648.0f;
        v->metal = -n;                          /* negative: a ring */
        return;
    }
    double g = GM_NZ_RMS / 32768.0 / sqrt(e + 1e-12);
    for (int p = 0; p < n; p++) { z[p][0] *= (float)g; z[p][1] *= (float)g; z[p][4] *= (float)(g * g); }
    v->metal = n;
}

static void start_voice(mm_synth *s, int ch, int key, int vel, const short *g, int w, int excl) {
    Voice *v = alloc_voice(s);
    double note = 60 + (key - 60) * g[G_SCALE] / 100.0 + g[G_COARSE] + g[G_FINE] / 100.0;
    const Wave *wave = pick_wave(w, gm_band_for(note));
    memset(v, 0, sizeof *v);
    v->on = 1; v->ch = ch; v->key = key; v->age = ++s->age;
    v->fresh = 1; v->excl = excl;
    v->w = wave;
    v->note = note;
    v->ratio = wave->rate / s->rate;
    v->seed = (uint32_t)s->age * 2654435761u + 1;
    v->metal = 0;
    if (w >= W_NZ0 && w - W_NZ0 < GM_NZ_COUNT) set_colour(v, w - W_NZ0, s->rate);
    else if (w >= W_NZ0 && w < W_HISS) set_metal(s, v, w - W_NZ0 - GM_NZ_COUNT);
    v->dly = tc2s(g[G_DLYV]); v->atk = tc2s(g[G_ATKV]); v->hold = tc2s(g[G_HOLDV]);
    v->dec = tc2s(g[G_DECV]); v->rel = tc2s(g[G_RELV]);
    if (v->rel < .006) v->rel = .006;
    v->sus = g[G_SUSV] < 0 ? 0 : g[G_SUSV] > 1440 ? 1440 : g[G_SUSV];
    v->mdly = tc2s(g[G_MODENV_DELAY]); v->matk = tc2s(g[G_MODENV_ATK]);
    v->mhold = tc2s(g[G_MODENV_HOLD]); v->mdec = tc2s(g[G_MODENV_DEC]);
    v->mrel = tc2s(g[G_MODENV_REL]);
    v->msus = 1 - (g[G_MODENV_SUS] < 0 ? 0 : g[G_MODENV_SUS] > 1000 ? 1000 : g[G_MODENV_SUS]) / 1000.0;
    v->me_pitch = g[G_MODENV_PITCH]; v->me_fc = g[G_MODENV_FC];
    /* attenuation generator scaled 0.4 like EMU hardware / FluidSynth;
       velocity follows the SF2 default concave curve: gain = (vel/127)^2 */
    v->atten = g[G_ATTEN] * 0.4 - 400 * log10(vel / 127.0);
    v->ml_dly = tc2s(g[G_MODLFO_DELAY]); v->ml_inc = 8.176 * tc2s(g[G_MODLFO_FREQ]) / s->rate;
    v->vl_dly = tc2s(g[G_VIBLFO_DELAY]); v->vl_inc = 8.176 * tc2s(g[G_VIBLFO_FREQ]) / s->rate;
    v->ml_vol = g[G_MODLFO_VOL]; v->ml_pitch = g[G_MODLFO_PITCH]; v->vl_pitch = g[G_VIBLFO_PITCH];
    v->pan = g[G_PAN] / 1000.0;
    v->rsend = g[G_REVERB] / 1000.0f;
    v->stage = ST_DELAY;
    /* softer notes are darker: velocity lowers the cutoff by up to G_VELFC cents
       (the zone's velocity-to-cutoff modulator, linear, 0 at velocity 127) */
    v->fc = g[G_FC] - g[G_VELFC] * (127 - vel) / 127.0;
    v->q = g[G_Q];
    if (v->me_fc) v->filt = 2;
    else if (v->fc < 13500 && 8.176 * tc2s((int)v->fc) < 0.45 * s->rate) {
        set_filter(v, v->fc, v->q, s->rate);
        v->filt = 1;
    }
}

static void release(Voice *v) {
    if (v->stage == ST_RELEASE) return;
    v->mstage = ST_RELEASE;
    if (v->stage <= ST_ATTACK) v->cb = v->ea > 1e-5 ? -200 * log10(v->ea) : 960;
    v->stage = ST_RELEASE;
}

/* fast fade (20 ms) for choked or retriggered-in-group voices */
static void choke(Voice *v) {
    if (v->rel > .02) v->rel = .02;
    v->held = 0;
    release(v);
}

static void note_on(mm_synth *s, int ch, int key, int vel) {
    int p = ch == 9 ? 128 : s->c[ch].prog;
    int excl = ch == 9 ? gm_drum_excl[key] : 0;
    short g[NGEN];
    for (int i = 0; i < MAXVOICE; i++) {
        Voice *v = &s->v[i];
        if (!v->on || v->ch != ch) continue;
        if (excl && v->excl == excl) choke(v);                   /* e.g. hi-hats */
        else if (v->key == key && v->stage != ST_RELEASE) { v->held = 0; release(v); }  /* repeat */
    }
    for (int i = pfirst[p]; i < pfirst[p + 1]; i++) {
        const Zn *P = &pz[i];
        if (key < P->lo || key > P->hi) continue;
        for (int j = ifirst[P->ref]; j < ifirst[P->ref + 1]; j++) {
            const Zn *I = &iz[j];
            if (key < I->lo || key > I->hi) continue;
            for (int k = 0; k < NGEN; k++) g[k] = I->g[k] + P->g[k];   /* preset values add */
            start_voice(s, ch, key, vel, g, I->ref, excl);
        }
    }
}

static void note_off(mm_synth *s, int ch, int key) {
    for (int i = 0; i < MAXVOICE; i++) {
        Voice *v = &s->v[i];
        if (v->on && v->ch == ch && v->key == key && !v->held && v->stage != ST_RELEASE) {
            if (s->c[ch].sus) v->held = 1;
            else release(v);
        }
    }
}

static void control(mm_synth *s, int ch, int cc, int val) {
    Chan *c = &s->c[ch];
    switch (cc) {
    case 1: c->mod = val; break;
    case 6: if (c->rpn == 0) c->range = val > 24 ? 24 : val; break;   /* bend range */
    case 7: c->vol = val; break;
    case 10: c->pan = val; break;
    case 11: c->expr = val; break;
    case 91: c->rev = val; break;                             /* reverb send */
    case 64:
        c->sus = val >= 64;
        if (!c->sus)
            for (int i = 0; i < MAXVOICE; i++)
                if (s->v[i].on && s->v[i].ch == ch && s->v[i].held) { s->v[i].held = 0; release(&s->v[i]); }
        break;
    case 100: c->rpn = (c->rpn & 0x3f80) | val; break;
    case 101: c->rpn = (c->rpn & 0x7f) | val << 7; break;
    case 120:                                                 /* all sound off */
        for (int i = 0; i < MAXVOICE; i++) if (s->v[i].ch == ch) s->v[i].on = 0;
        break;
    case 121:                                                 /* reset controllers */
        c->mod = 0; c->expr = 127; c->bend = 0; c->rpn = 0x3fff;
        control(s, ch, 64, 0);
        break;
    case 123: case 124: case 125: case 126: case 127:        /* all notes off */
        for (int i = 0; i < MAXVOICE; i++)
            if (s->v[i].on && s->v[i].ch == ch) { s->v[i].held = 0; release(&s->v[i]); }
        break;
    }
}

void mm_midi(mm_synth *s, int status, int d1, int d2) {
    int ch = status & 15;
    d1 &= 127; d2 &= 127;
    switch (status & 0xf0) {
    case 0x80: note_off(s, ch, d1); break;
    case 0x90: if (d2) note_on(s, ch, d1, d2); else note_off(s, ch, d1); break;
    case 0xb0: control(s, ch, d1, d2); break;
    case 0xc0: s->c[ch].prog = d1; break;
    case 0xe0: s->c[ch].bend = ((d2 << 7 | d1) - 8192) / 8192.0; break;
    case 0xf0:
        if (status == 0xfe)       /* format 2: a new sequence starts. The sounding notes are
                                     released; each channel keeps its program, bank, controllers
                                     and pitch bend, which later sequences often rely on */
            for (int i = 0; i < MAXVOICE; i++)
                if (s->v[i].on) { s->v[i].held = 0; release(&s->v[i]); }
        break;
    }
}

/* render n (<= BLOCK) frames of all voices, adding into mix */
static void render_block(mm_synth *s, float *mix, int n) {
    double dt = (double)n / s->rate;
    for (int i = 0; i < MAXVOICE; i++) {
        Voice *v = &s->v[i];
        if (!v->on) continue;
        Chan *c = &s->c[v->ch];

        /* volume envelope */
        double eg;
        switch (v->stage) {
        case ST_DELAY:
            if ((v->t += dt) >= v->dly) { v->stage = ST_ATTACK; v->t = 0; }
            break;
        case ST_ATTACK:
            if ((v->ea += dt / v->atk) >= 1) { v->ea = 1; v->stage = ST_HOLD; v->t = 0; }
            break;
        case ST_HOLD:
            if ((v->t += dt) >= v->hold) v->stage = ST_DECAY;
            break;
        case ST_DECAY:
            if ((v->cb += 1440 * dt / v->dec) >= v->sus) { v->cb = v->sus; v->stage = ST_SUSTAIN; }
            break;
        case ST_RELEASE:
            v->cb += 1440 * dt / v->rel;
            break;
        }
        if (v->stage >= ST_DECAY && v->cb >= 960) { v->on = 0; continue; }
        eg = v->stage <= ST_ATTACK ? v->ea : v->stage == ST_HOLD ? 1 : cb2a(v->cb);

        /* modulation envelope (linear 0..1), only when something uses it */
        if (v->me_pitch || v->me_fc) {
            switch (v->mstage) {
            case ST_DELAY:
                if ((v->mt += dt) >= v->mdly) { v->mstage = ST_ATTACK; v->mt = 0; }
                break;
            case ST_ATTACK:
                if ((v->mval += dt / v->matk) >= 1) { v->mval = 1; v->mstage = ST_HOLD; v->mt = 0; }
                break;
            case ST_HOLD:
                if ((v->mt += dt) >= v->mhold) v->mstage = ST_DECAY;
                break;
            case ST_DECAY:
                if ((v->mval -= dt / v->mdec) <= v->msus) { v->mval = v->msus; v->mstage = ST_SUSTAIN; }
                break;
            case ST_RELEASE:
                if ((v->mval -= dt / v->mrel) < 0) v->mval = 0;
                break;
            }
        }

        /* LFOs */
        double ml = 0, vl = 0;
        if ((v->ml_dly -= dt) < 0) { ml = tri(v->ml_ph); v->ml_ph = fmod(v->ml_ph + v->ml_inc * n, 1); }
        if ((v->vl_dly -= dt) < 0) { vl = tri(v->vl_ph); v->vl_ph = fmod(v->vl_ph + v->vl_inc * n, 1); }

        double vol = (c->vol / 127.0) * (c->vol / 127.0) * (c->expr / 127.0) * (c->expr / 127.0);
        float g1 = (float)(eg * cb2a(v->atten + ml * v->ml_vol) * vol);
        double pitch = v->note + c->bend * c->range +
                       (vl * (v->vl_pitch + c->mod * 50 / 127.0) + ml * v->ml_pitch + v->mval * v->me_pitch) / 100;
        if (v->filt == 2) set_filter(v, v->fc + v->mval * v->me_fc, v->q, s->rate);
        double step = v->ratio * pow(2, (pitch - 60) / 12);
#ifndef MM_NO_REVERB
        float *rin = s->rv_in, send = v->rsend + c->rev / 127.0f * 0.2f;
#endif
        double p = v->pan + (c->pan - 64) / 128.0;
        p = p < -.5 ? -.5 : p > .5 ? .5 : p;
        /* constant-power pan; two cosines so gcc does not emit GNU sincos() */
        float gl = (float)cos((p + .5) * M_PI / 2), gr = (float)cos((.5 - p) * M_PI / 2);

        const float *d = v->w->d;
        int ls = v->w->ls, le = v->w->le;
        float mb[BLOCK];
        if (v->metal < 0) {                     /* a ring: noise through its resonators */
            float (*z)[5] = s->mt[GM_MT_COUNT ? i : 0], u[BLOCK];
            for (int k = 0; k < n; k++) { v->seed = v->seed * 1664525u + 1013904223u; u[k] = (float)(int32_t)v->seed; mb[k] = 0; }
            for (int p = 0; p < -v->metal; p++) {
                float y1 = z[p][0], y2 = z[p][1], a1 = z[p][2], a2 = z[p][3], g = z[p][4];
                for (int k = 0; k < n; k++) { float y = g * u[k] - a1 * y1 - a2 * y2; y2 = y1; y1 = y; mb[k] += y; }
                z[p][0] = y1; z[p][1] = y2;
            }
        }
        else if (v->metal) {                    /* the metal's partials for this block */
            float (*z)[5] = s->mt[GM_MT_COUNT ? i : 0];
            for (int k = 0; k < n; k++) mb[k] = 0;
            for (int p = 0; p < v->metal; p++) {
                float re = z[p][0], im = z[p][1], c = z[p][2], sn = z[p][3];
                for (int k = 0; k < n; k++) {
                    float r2 = re * c - im * sn; im = re * sn + im * c; re = r2; mb[k] += re;
                }
                float q = 1.5f - 0.5f * (re * re + im * im) / z[p][4];   /* keep |z| (rounding drift) */
                z[p][0] = re * q; z[p][1] = im * q;
            }
        }
        const float hl = (float)(GM_HISS_LEVEL * sqrt(s->rate / 44100.0) / 2147483648.0);
        float g0 = v->gain, dg = (g1 - g0) / n;
        double pos = v->pos;
        for (int k = 0; k < n; k++) {
            float x;
            if (d) { int ip = (int)pos; float fr = (float)(pos - ip); x = d[ip] + (d[ip + 1] - d[ip]) * fr; }
            else if (v->metal) x = mb[k];
            else if (v->colour) {
                v->seed = v->seed * 1664525u + 1013904223u;
                float u = (float)(int32_t)v->seed;
                float y = v->cb0 * (u + v->cx2) + v->cb1 * v->cx1 - v->ca1 * v->cy1 - v->ca2 * v->cy2;
                v->cx2 = v->cx1; v->cx1 = u; v->cy2 = v->cy1; v->cy1 = y;
                x = (y + v->cfl * u) * v->cg;
            }
            else { v->seed = v->seed * 1664525u + 1013904223u; x = (float)(int32_t)v->seed * hl; }
            if (v->filt) {
                float y = v->b0 * x + v->b1 * v->x1 + v->b2 * v->x2 - v->a1 * v->y1 - v->a2 * v->y2;
                v->x2 = v->x1; v->x1 = x; v->y2 = v->y1; v->y1 = y; x = y;
            }
            x *= g0 + dg * k;
            mix[2 * k] += x * gl;
            mix[2 * k + 1] += x * gr;
#ifndef MM_NO_REVERB
            rin[k] += x * send;
#endif
            pos += step;
            while (pos >= le) pos -= le - ls;
        }
        v->pos = pos;
        v->gain = g1;
        v->fresh = 0;
    }
}

/* ---------- sequencer ---------- */
static double ticks_to_samples(mm_synth *s, uint32_t dticks) {
    return dticks * (s->tempo / 1e6) / s->tpq * s->rate;
}

static void set_next(mm_synth *s) {
    if (s->cur < s->nev)
        s->next_t = s->last_tick_t + ticks_to_samples(s, s->ev[s->cur].tick - s->last_tick);
}

static void play_event(mm_synth *s, const Ev *e) {
    s->last_tick_t += ticks_to_samples(s, e->tick - s->last_tick);
    s->last_tick = e->tick;
    switch (e->type) {
    case EV_TEMPO: if (e->tempo) s->tempo = e->tempo; break;
    case EV_RESET:                   /* the notes still sounding fade out on their release */
        mm_midi(s, 0xfe, 0, 0);
        s->tempo = 500000;
        break;
    case EV_NOTE_ON: mm_midi(s, 0x90 | e->ch, e->a, e->b); break;
    case EV_NOTE_OFF: mm_midi(s, 0x80 | e->ch, e->a, 0); break;
    case EV_CONTROL: mm_midi(s, 0xb0 | e->ch, e->a, e->b); break;
    case EV_PROGRAM: mm_midi(s, 0xc0 | e->ch, e->a, 0); break;
    case EV_PITCH: mm_midi(s, 0xe0 | e->ch, e->a, e->b); break;
    }
}

/* one control block (BLOCK frames, or fewer up to the next event) into s->pend;
   0 = the song is over (its tail rung out) */
static int render_one(mm_synth *s) {
    float mix[2 * BLOCK];
    for (;;) {
        while (s->cur < s->nev && s->next_t <= s->now) {
            play_event(s, &s->ev[s->cur++]);
            set_next(s);
        }
        /* looping: at the end the song starts again, gaplessly (a song with
           no length does not loop, one that has already ended does not come back) */
        if (!s->loop || !s->loaded || s->ended || s->cur < s->nev || !s->ev[s->nev - 1].tick) break;
        for (int i = 0; i < MAXVOICE; i++)
            if (s->v[i].on) { s->v[i].held = 0; release(&s->v[i]); }
        reset_chans(s);
        s->cur = 0; s->last_tick = 0; s->tempo = 500000;   /* last_tick_t: the end, the new start */
        s->passes++;
        set_next(s);
    }
    int n = BLOCK;
    if (s->cur < s->nev && s->next_t - s->now < n) {
        n = (int)ceil(s->next_t - s->now);
        if (n < 1) n = 1;
    }
    if (s->loaded && s->cur >= s->nev && !s->ended) {   /* song over: release stuck notes */
        s->ended = 1;
        for (int i = 0; i < MAXVOICE; i++)
            if (s->v[i].on) { s->v[i].held = 0; release(&s->v[i]); }
    }
    if (s->loaded && s->cur >= s->nev) {   /* let voices ring out (max 3 s) */
        int any = 0;
        for (int i = 0; i < MAXVOICE; i++) any |= s->v[i].on;
        if (any) s->tail += n; else s->quiet += n;
#ifndef MM_NO_REVERB
        if (s->quiet > s->rate * 3 / 2) return 0;      /* then 1.5 s of reverb tail */
#else
        if (s->quiet) return 0;
#endif
        if (s->tail > 3 * s->rate) return 0;
    }
    memset(mix, 0, sizeof mix);
#ifndef MM_NO_REVERB
    memset(s->rv_in, 0, sizeof s->rv_in);
#endif
    render_block(s, mix, n);
#ifndef MM_NO_REVERB
    rv_run(&s->rv, s->rv_in, mix, n);
#endif
    for (int k = 0; k < 2 * n; k++) {
        float x = mix[k] * MASTER, a = x < 0 ? -x : x;
        if (a > .75f) {               /* soft knee: smooth instead of hard clipping */
            a = .75f + .25f * (float)tanh((a - .75f) * 4);
            x = x < 0 ? -a : a;
        }
        s->pend[k] = (short)(x * 32767);
    }
    s->npend = n; s->ppos = 0;
    s->now += n;
    return 1;
}

/* the blocks follow the song alone, never the size of the calls, so the
   output does not depend on how many frames each call asks for */
int mm_render(mm_synth *s, short *out, int frames) {
    int done = 0;
    while (done < frames) {
        if (s->ppos >= s->npend && !render_one(s)) break;
        int k = s->npend - s->ppos;
        if (k > frames - done) k = frames - done;
        memcpy(out + 2 * done, s->pend + 2 * s->ppos, 2 * k * sizeof *out);
        s->ppos += k; done += k;
    }
    return done;
}

int mm_ended(const mm_synth *s) {
    return s->loaded && s->cur >= s->nev;
}

void mm_set_loop(mm_synth *s, int on) {
    s->loop = on != 0;
}

int mm_passes(const mm_synth *s) {
    return s->passes;
}

/* jump ahead: the events up to the new point are applied (tempo, programs,
   controllers, pitch bend) but no note is played, the notes sounding stop
   and the reverb is emptied; the output after it does not depend on the
   size of the calls, as always */
long mm_skip(mm_synth *s, long frames) {
    if (!s->loaded || frames <= 0) return 0;
    double from = s->now - (s->npend - s->ppos);    /* what has been handed out, not what is rendered */
    double target = from + frames;
    memset(s->v, 0, sizeof s->v);
#ifndef MM_NO_REVERB
    rv_clear(&s->rv);
#endif
    s->npend = s->ppos = 0;
    for (;;) {
        while (s->cur < s->nev && s->next_t <= target) {
            const Ev *e = &s->ev[s->cur++];
            if (e->type == EV_NOTE_ON || e->type == EV_NOTE_OFF) {   /* only its time */
                s->last_tick_t += ticks_to_samples(s, e->tick - s->last_tick);
                s->last_tick = e->tick;
            } else play_event(s, e);
            set_next(s);
        }
        if (!s->loop || s->ended || s->cur < s->nev || !s->ev[s->nev - 1].tick) break;
        reset_chans(s);              /* looping: on into the next pass, as mm_render */
        s->cur = 0; s->last_tick = 0; s->tempo = 500000;
        s->passes++;
        set_next(s);
    }
    s->now = target;
    if (s->cur >= s->nev) {          /* past the end: nothing left to ring out */
        long left = s->last_tick_t > from ? (long)(s->last_tick_t - from + 0.5) : 0;
        s->ended = 1; s->quiet = s->rate * 2; s->tail = 0;
        return left < frames ? left : frames;
    }
    return frames;
}

/* ---------- Standard MIDI File parser ---------- */
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

static int read_vlq(const uint8_t *b, size_t n, size_t *pos, uint32_t *out) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        if (*pos >= n) return -1;
        uint8_t c = b[(*pos)++];
        v = v << 7 | (c & 127);
        if (!(c & 128)) { *out = v; return 0; }
    }
    return -1;
}

static int add_event(mm_synth *s, uint32_t tick, int type, int ch, int a, int b, uint32_t tempo) {
    if (s->nev == s->cap) {
        int cap = s->cap ? s->cap * 2 : 1024;
        Ev *e = realloc(s->ev, cap * sizeof *e);
        if (!e) return -1;
        s->ev = e; s->cap = cap;
    }
    s->ev[s->nev] = (Ev){tick, (uint32_t)s->nev, tempo, (uint8_t)type, (uint8_t)ch, (uint8_t)a, (uint8_t)b};
    s->nev++;
    return 0;
}

/* tolerant parser: a damaged track keeps the events read before the damage.
   Its ticks start at 'base'. *end is where the track ends: its end-of-track
   event, at most 8 beats after its last other event (a damaged time value must
   not give hours of silence), or without one the tick of that last event.
   seq (format 2): the end-of-track event is placed at *end, not at its tick. */
static int parse_track(mm_synth *s, const uint8_t *buf, size_t size, uint32_t base, int seq,
                       uint32_t *end) {
    size_t pos = 0;
    uint32_t tick = base, delta, len, last = base;
    uint8_t running = 0;
    int eot = 0;
    while (pos < size) {
        if (read_vlq(buf, size, &pos, &delta) < 0 || pos >= size) break;
        tick += delta;
        uint8_t st = buf[pos];
        if (st & 0x80) pos++;
        else if (running) st = running;
        else break;
        if (st == 0xff) {                                    /* meta event */
            if (pos >= size) break;
            uint8_t meta = buf[pos++];
            if (read_vlq(buf, size, &pos, &len) < 0 || len > size - pos) break;
            if (meta == 0x51 && len == 3) {
                if (add_event(s, tick, EV_TEMPO, 0, 0, 0,
                        (uint32_t)buf[pos] << 16 | buf[pos + 1] << 8 | buf[pos + 2]) < 0) return -1;
                last = tick;
            }
            if (meta == 0x2f) { eot = 1; break; }            /* end of track */
            pos += len;
            continue;
        }
        if (st == 0xf0 || st == 0xf7) {                      /* sysex */
            if (read_vlq(buf, size, &pos, &len) < 0 || len > size - pos) break;
            pos += len;
            continue;
        }
        if (st > 0xf0) {                                     /* stray system common */
            pos += st == 0xf2 ? 2 : st == 0xf1 || st == 0xf3 ? 1 : 0;
            continue;
        }
        running = st;
        int cmd = st & 0xf0, ch = st & 15, need = cmd == 0xc0 || cmd == 0xd0 ? 1 : 2;
        if (pos + need > size) break;
        int a = buf[pos] & 127, b = need == 2 ? buf[pos + 1] & 127 : 0, r = 0;
        pos += need;
        switch (cmd) {
        case 0x80: r = add_event(s, tick, EV_NOTE_OFF, ch, a, b, 0); break;
        case 0x90: r = add_event(s, tick, b ? EV_NOTE_ON : EV_NOTE_OFF, ch, a, b, 0); break;
        case 0xb0: r = add_event(s, tick, EV_CONTROL, ch, a, b, 0); break;
        case 0xc0: r = add_event(s, tick, EV_PROGRAM, ch, a, 0, 0); break;
        case 0xe0: r = add_event(s, tick, EV_PITCH, ch, a, b, 0); break;
        default: continue;                                   /* aftertouch: ignored */
        }
        if (r < 0) return -1;
        last = tick;
    }
    *end = eot && tick - last <= 8 * (uint32_t)s->tpq ? tick : eot ? last + 8 * (uint32_t)s->tpq : last;
    /* the song lasts until the end of its tracks */
    if (eot && add_event(s, seq ? *end : tick, EV_END, 0, 0, 0, 0) < 0) return -1;
    return 0;
}

/* order by tick; at equal ticks note-offs first, then file order (stable) */
static int ev_cmp(const void *x, const void *y) {
    const Ev *a = x, *b = y;
    if (a->tick != b->tick) return a->tick < b->tick ? -1 : 1;
    int oa = a->type != EV_NOTE_OFF, ob = b->type != EV_NOTE_OFF;
    if (oa != ob) return oa - ob;
    return a->seq < b->seq ? -1 : a->seq > b->seq;
}

/* a failed load leaves no song: nothing sounds and the synth is live, as after mm_create() */
static void no_song(mm_synth *s) {
    memset(s->v, 0, sizeof s->v);
    reset_chans(s);
    s->nev = s->cur = s->loaded = s->ended = 0;
    s->npend = s->ppos = 0;                         /* drop the rest of the last block */
    s->passes = 0;
}

static int load_mem(mm_synth *s, const void *data, size_t size) {
    const uint8_t *buf = data;
    size_t pos = 0;
    /* RIFF RMID wrapper: find the embedded MThd */
    if (size >= 20 && !memcmp(buf, "RIFF", 4) && !memcmp(buf + 8, "RMID", 4)) {
        for (pos = 12; pos + 4 <= size && memcmp(buf + pos, "MThd", 4); pos++) ;
    }
    if (size < pos + 14 || memcmp(buf + pos, "MThd", 4) || be32(buf + pos + 4) < 6) return -1;
    unsigned format = be16(buf + pos + 8), tracks = be16(buf + pos + 10), division = be16(buf + pos + 12);
    if (format > 2 || (division & 0x8000) || !division) return -1;
    s->tpq = division;
    pos += 8 + be32(buf + pos + 4);
    s->nev = 0;
    s->loaded = 0;
    /* format 0 and 1: all tracks play together from tick 0. Format 2: each
       track is a sequence of its own; they play one after another, each
       starting where the previous one ended, with the sounding notes
       released and the tempo back to 120 bpm in between (EV_RESET); the
       channels keep their state */
    uint32_t base = 0;
    for (unsigned t = 0; t < tracks && pos + 8 <= size; ) {
        uint32_t len = be32(buf + pos + 4), tend;
        size_t avail = size - pos - 8;
        if (len > avail) len = (uint32_t)avail;              /* truncated: take what is there */
        if (!memcmp(buf + pos, "MTrk", 4)) {
            int n0 = s->nev;
            if (format == 2 && t > 0 && add_event(s, base, EV_RESET, 0, 0, 0, 0) < 0) return -1;
            if (parse_track(s, buf + pos + 8, len, base, format == 2, &tend) < 0) return -1;
            if (format == 2) {                               /* an empty track adds nothing */
                int k = n0;
                while (k < s->nev && (s->ev[k].type == EV_RESET || s->ev[k].type == EV_END)) k++;
                if (k == s->nev) s->nev = n0;
                else base = tend;
            }
            t++;
        }                                                    /* other chunks are skipped */
        pos += 8 + (size_t)len;
    }
    if (s->nev) qsort(s->ev, s->nev, sizeof *s->ev, ev_cmp);
    /* a damaged time value or tempo can put an event minutes or hours after
       the one before it: a gap (all tracks silent) longer than MM_MAX_GAP
       beats, or than MM_MAX_GAP beats at 120 bpm in time, is shortened to
       that, the later events moved earlier. The gap counts from the last
       note on or off: controllers or tempo changes in it do not split it */
    uint32_t prev = 0, placed = 0, shift = 0, tempo = 500000;
    for (int i = 0; i < s->nev; i++) {
        double lim = MM_MAX_GAP * (double)s->tpq;
        if (tempo > 500000) lim = lim * 500000 / tempo;
        uint32_t t = s->ev[i].tick - shift, maxgap = (uint32_t)lim;
        if (t - prev > maxgap) {      /* never before an event already placed: the order stays */
            uint32_t nt = prev + maxgap > placed ? prev + maxgap : placed;
            shift += t - nt; t = nt;
        }
        s->ev[i].tick = placed = t;
        if (s->ev[i].type <= EV_NOTE_ON || s->ev[i].type == EV_RESET) prev = t;
        if (s->ev[i].type == EV_TEMPO && s->ev[i].tempo) tempo = s->ev[i].tempo;
        if (s->ev[i].type == EV_RESET) tempo = 500000;
    }
    /* keep one end-of-track marker, at most 8 beats (and 4 s
       at the tempo there) after the last other event */
    uint32_t last = 0, end = 0;
    int m = 0;
    tempo = 500000;
    for (int i = 0; i < s->nev; i++) {
        if (s->ev[i].type == EV_END) { if (s->ev[i].tick > end) end = s->ev[i].tick; }
        else {
            last = s->ev[i].tick; s->ev[m++] = s->ev[i];
            if (s->ev[i].type == EV_TEMPO && s->ev[i].tempo) tempo = s->ev[i].tempo;
            if (s->ev[i].type == EV_RESET) tempo = 500000;
        }
    }
    s->nev = m;
    if (m && end > last) {
        double lim = 8.0 * s->tpq;
        if (tempo > 500000) lim = lim * 500000 / tempo;
        if (end - last > (uint32_t)lim) end = last + (uint32_t)lim;
        add_event(s, end, EV_END, 0, 0, 0, 0);      /* fits: an event was removed */
    }
    memset(s->v, 0, sizeof s->v);
    reset_chans(s);
    s->age = 0;                       /* the same song gives the same samples */
#ifndef MM_NO_REVERB
    rv_clear(&s->rv);
#endif
    s->cur = 0; s->now = 0; s->last_tick = 0; s->last_tick_t = 0; s->tail = s->quiet = s->ended = 0;
    s->npend = s->ppos = 0;
    s->passes = 0;
    s->tempo = 500000;
    set_next(s);
    s->loaded = s->nev > 0;
    return s->loaded ? 0 : -1;
}

int mm_load_mem(mm_synth *s, const void *data, size_t size) {
    int r = load_mem(s, data, size);
    if (r < 0) no_song(s);
    return r;
}

int mm_load_file(mm_synth *s, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { no_song(s); return -1; }
    long n = -1;
    void *buf = NULL;
    if (!fseek(f, 0, SEEK_END) && (n = ftell(f)) > 0 && !fseek(f, 0, SEEK_SET) &&
        (buf = malloc(n)) && fread(buf, 1, n, f) != (size_t)n) n = -1;
    fclose(f);
    int r = n > 0 && buf ? mm_load_mem(s, buf, n) : -1;
    if (r < 0) no_song(s);                          /* also when the file could not be read */
    free(buf);
    return r;
}

/* ---------- OSS playback ---------- */
#ifndef MM_NO_OSS
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/soundcard.h>

static volatile sig_atomic_t mm_stop;
static void mm_on_signal(int sig) { (void)sig; mm_stop = 1; }

int mm_play_file(const char *path) {
    int fd = open("/dev/dsp", O_WRONLY);
    if (fd < 0) { perror("/dev/dsp"); return -1; }
    int frag = 0x0008000b, fmt = AFMT_S16_NE, chans = 2, rate = 44100;   /* 8 x 2 KB */
    ioctl(fd, SNDCTL_DSP_SETFRAGMENT, &frag);
    if (ioctl(fd, SNDCTL_DSP_SETFMT, &fmt) < 0 || fmt != AFMT_S16_NE ||
        ioctl(fd, SNDCTL_DSP_CHANNELS, &chans) < 0 || chans < 1 || chans > 2 ||
        ioctl(fd, SNDCTL_DSP_SPEED, &rate) < 0 || rate < 8000) {
        fprintf(stderr, "/dev/dsp: cannot set 16-bit output\n");
        close(fd);
        return -1;
    }
    mm_synth *s = mm_create(rate);
    if (!s || mm_load_file(s, path) < 0) {
        fprintf(stderr, "%s: cannot load MIDI file\n", path);
        mm_free(s); close(fd);
        return -1;
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = mm_on_signal;          /* no SA_RESTART: write() returns EINTR */
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    short buf[2 * 1024];
    int n;
    while (!mm_stop && (n = mm_render(s, buf, 1024)) > 0) {
        if (chans == 1)
            for (int i = 0; i < n; i++) buf[i] = (short)((buf[2 * i] + buf[2 * i + 1]) / 2);
        const char *p = (const char *)buf;
        size_t left = (size_t)n * chans * sizeof(short);
        while (left && !mm_stop) {
            ssize_t w = write(fd, p, left);
            if (w < 0) { if (errno == EINTR) continue; mm_stop = 1; break; }
            p += w; left -= (size_t)w;
        }
    }
    ioctl(fd, mm_stop ? SNDCTL_DSP_RESET : SNDCTL_DSP_SYNC, 0);   /* drop or drain */
    close(fd);
    mm_free(s);
    return 0;
}
#endif
