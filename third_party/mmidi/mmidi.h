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
 * mmidi.h - minimal embedded General MIDI player.
 *
 * Self-contained: the instruments are synthesized at start-up from the
 * tables in gm_tables.h, so no soundfont file is needed at runtime.
 *
 * Typical use as a fallback for an external player, in a forked child:
 *
 *     pid = fork();
 *     if (pid == 0) _exit(mm_play_file(name) ? 1 : 0);
 *
 * mm_play_file() plays through OSS (/dev/dsp) and returns promptly on
 * SIGTERM/SIGINT, discarding buffered audio, so the device is released fast.
 *
 * Compile options for mmidi.c: -DMM_NO_OSS, -DMM_NO_REVERB, -DMM_PLAIN
 * (see the top of mmidi.c).  Reverb strength follows each channel's CC 91
 * (GM default 40); the room itself is set by the RV_* defines in mmidi.c.
 */
#ifndef MMIDI_H
#define MMIDI_H
#include <stddef.h>

typedef struct mm_synth mm_synth;

mm_synth *mm_create(int rate);                 /* output sample rate, e.g. 44100 */
void mm_free(mm_synth *s);

/* load a Standard MIDI File (format 0/1/2, also RIFF RMID); 0 = ok. Format 2:
   the tracks play one after another. A silence between two events longer
   than 64 beats or 32 s (a damaged time value or tempo) is shortened to that */
int mm_load_file(mm_synth *s, const char *path);
int mm_load_mem(mm_synth *s, const void *data, size_t size);

/* render interleaved stereo 16-bit frames; returns frames written,
   fewer than asked (possibly 0) once the song has ended. The output does not
   depend on how many frames each call asks for, and loading the same song
   again gives the same samples */
int mm_render(mm_synth *s, short *out, int frames);

/* 1 once the last event of the loaded song has played (the notes may still
   be ringing out and mm_render still returning their tail); 0 before, and
   always 0 while looping */
int mm_ended(const mm_synth *s);

/* 1: at its end the loaded song starts again at once, without the tail, and
   mm_render never ends (gapless loops); 0 (default): it plays once. The
   setting stays across song loads. A song that has already ended does not
   start again */
void mm_set_loop(mm_synth *s, int on);

/* how many times the loaded song has started again while looping: 0 during
   the first pass, 1 during the second, ...; back to 0 at each load. For N
   gapless passes: loop on, and once mm_passes() reaches N - 1, loop off: the
   last pass then ends with its tail */
int mm_passes(const mm_synth *s);

/* jump ahead by 'frames' without rendering them, e.g. to start partway into
   the song: the events up to there are applied (tempo, programs,
   controllers, pitch bend) but no note is played; notes that would still be
   held at that point stay silent, the music resumes with the next note.
   Sounding notes stop and the reverb is emptied. While looping it goes on
   into the next pass (counted by mm_passes). Returns the frames skipped, less
   if the song ended first (then mm_render returns 0) */
long mm_skip(mm_synth *s, long frames);

/* send a live MIDI channel message (no file needed) */
void mm_midi(mm_synth *s, int status, int d1, int d2);

#ifndef MM_NO_OSS
/* blocking playback through OSS; 0 = ok */
int mm_play_file(const char *path);
#endif

#endif
