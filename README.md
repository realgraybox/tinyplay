# tinyplay
Small static command-line sound players for Linux, built on
[audio](https://github.com/realgraybox/audio). They are fallbacks for
machines that have none of the usual players (SoX, mpg123, ogg123,
aplay ...).

    flacplay    FLAC (any bit depth and rate), via dr_flac
    midiplay    MIDI (.mid, .rmi), via mmidi: General MIDI sounds
                built in, no soundfont needed
    mp3play     MP3 (MPEG 1/2/2.5 layer I, II, III), via minimp3
    oggplay     Ogg Vorbis, via stb_vorbis
    opusplay    Ogg Opus (.opus), via libopus (decoder only)
    wavplay     WAV, mono/stereo: PCM 8/16/24/32 bit, float, A-law,
                u-law, Microsoft ADPCM, IMA ADPCM
    tinyplay.sh plays any of these with the best player found
    tinyplay-ui.sh  plays files with keys: pause, volume, mute, next
    tinyctl.sh  the same controls from another terminal or program
    tinyplay    optional: the players in one binary (opusplay only
                when asked for)

Each player is one C file (plus libopus for opusplay). Output goes to
the desktop sound server (PulseAudio or PipeWire) when one runs, so it
plays alongside other programs; otherwise straight to the device
through OSS or TinyALSA. No libraries are linked: the players build as
small static binaries (32-bit uClibc: wavplay 50 KB, mp3play 74 KB,
oggplay 84 KB, flacplay 102 KB, or 119 KB built with frame
checksums, midiplay 129 KB, or 78 KB with MIDI_FIT=-DMM_FIT_NONE,
opusplay 144 KB).

flacplay is large for its format: dr_flac works in 64-bit integers,
which take several instructions each on 32-bit CPUs. opusplay is the
largest: Opus decoding takes about 110 KB of code, against 30-50 KB
for MP3, Vorbis or FLAC. It is built in fixed point, so it needs no
FPU.

## Build

    make
    make install PREFIX=/usr/local      # players and tinyplay.sh

Options:

    make CC=i386-linux-uclibc-gcc ARCH=-march=i386
    make BACKENDS=-DAUDIO_HAVE_OSS      # one backend only, smallest
    make FLAC_CRC=1                     # flacplay checks frame checksums
    make MIDI_FIT=-DMM_FIT_NONE         # midiplay: hand-made instruments
                                        # only (smaller)
    make multi OPUS=1                   # tinyplay with opusplay inside
    make MULTI_MIDI_FIT=...             # tinyplay's MIDI instruments,
                                        # if not MIDI_FIT's

## Release archives

    make clean
    make dist VERSION=1.1.0 PLATFORM=i386-linux-uclibc-static \
              CC=i386-linux-uclibc-gcc ARCH=-march=i386 \
              MIDI_FIT=-DMM_FIT_NONE MULTI_MIDI_FIT= OPUS=1

That is the release build since 1.1.0: midiplay with mmidi's small
hand-made instruments, tinyplay with the fuller default bank and with
opusplay. A dynamic glibc build:

    make dist VERSION=1.1.0 PLATFORM=x86_64-linux-glibc \
              LDFLAGS="-s -Wl,--gc-sections"

Each makes tinyplay-VERSION-PLATFORM.tar.gz (all six players, tinyplay,
tinyplay.sh, tinyplay-ui.sh, tinyctl.sh, README.md, LICENSE,
THIRD-PARTY-NOTICES) and its .sha256.
A dynamic build needs at least the glibc of the machine it is built
on; see which with
objdump -T tinyplay | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1

## One binary (optional)

    make multi                          # tinyplay: all but opusplay
    make multi OPUS=1                   # tinyplay: all six (make clean
                                        # first when switching)
    make install-multi PREFIX=/usr/local
    make install-multi LINK="ln -f"     # hard links instead of symlinks

Each player in its own static binary carries its own copy of the C
library code it uses and of audio.c. tinyplay holds the players with
one copy of those. 32-bit uClibc: tinyplay 255 KB, the five separate
players (all but opusplay) 438 KB together; with
MIDI_FIT=-DMM_FIT_NONE 204 KB against 387 KB. opusplay is left out
unless OPUS=1: it would add about 110 KB, more than tinyplay's MP3,
Vorbis and FLAC decoders together. install-multi
installs tinyplay and tinyplay.sh, with a link for each player name.
The separate players stay the default; both build from the same
sources.

tinyplay picks the player by

    the name it is called by     mp3play song.mp3   (a link)
    the first argument           tinyplay mp3play song.mp3
    the file itself              tinyplay song.mp3

For the last it reads the file's first bytes: FLAC, MP3 (also after an
ID3 tag, and Layer I/II/III frames without one), Ogg Vorbis, MIDI and
RMID, WAV (MP3 inside WAV goes to mp3play), Ogg Opus (with OPUS=1;
otherwise a message points to opusplay). FLAC in Ogg is refused with a
message. Only when the bytes don't tell does the
extension decide. All options are the player's: tinyplay -r -1
song.ogg. Reading stdin needs the player named: tinyplay mp3play - <
song.mp3.

BACKENDS defaults to all three: -DAUDIO_HAVE_PULSE -DAUDIO_HAVE_OSS
-DAUDIO_HAVE_TINYALSA. With more than one, the sound server is tried
first, then OSS, then TinyALSA.

The sound server gets a 120 ms buffer, taken 20 ms at a time
(PULSE="-DAUDIO_PULSE_LATENCY_MS=120 -DAUDIO_PULSE_PERIOD_MS=20", the
default). Less can make midiplay stutter in dense passages.

## Use

    flacplay [-q] [-r N] [-v N] [-m] [-t] [-s POS] [-b pulse|oss|tinyalsa] file.flac|-
    flacplay -p [-q] [-r N] [-v N] [-m] [-t] [-s POS] file.flac > out.raw
    midiplay [-q] [-r N] [-v N] [-m] [-t] [-s POS] [-b pulse|oss|tinyalsa] file.mid|-
    midiplay -p [-q] [-r N] [-v N] [-m] [-t] [-s POS] file.mid > out.raw
    mp3play [-q] [-r N] [-v N] [-m] [-t] [-s POS] [-b pulse|oss|tinyalsa] file.mp3
    mp3play -p [-q] [-r N] [-v N] [-m] [-t] [-s POS] file.mp3 > out.raw
    oggplay [-q] [-r N] [-v N] [-m] [-t] [-s POS] [-b pulse|oss|tinyalsa] file.ogg|-
    oggplay -p [-q] [-r N] [-v N] [-m] [-t] [-s POS] file.ogg > out.raw
    opusplay [-q] [-r N] [-v N] [-m] [-t] [-s POS] [-b pulse|oss|tinyalsa] file.opus|-
    opusplay -p [-q] [-r N] [-v N] [-m] [-t] [-s POS] file.opus > out.raw
    wavplay [-q] [-r N] [-v N] [-m] [-t] [-s POS] [-b pulse|oss|tinyalsa] file.wav|-
    tinyplay.sh [-r N] file
    tinyplay-ui.sh [-v N] file...
    tinyctl.sh [-p PID] pause|resume|toggle|up|down|mute|stop|status

    -q      no messages from the player
    -r N    play N times, gapless; N < 1 (e.g. -1): until stopped
            (all but wavplay also take --loop N)
    -b B    use only this audio backend
    -v N    start volume in percent, 0-100 (default 100)
    -m      start muted
    -t      report the playing position on stderr every 0.5 s
    -s POS  start at POS: seconds (12.5), m:ss or h:mm:ss; -r's
            later passes start at the beginning
    -p      raw PCM to stdout instead (S16_LE, 44100 Hz, stereo)

Ctrl-C stops at once; a second Ctrl-C kills the player.

mp3play uses minimp3_ex, which skips ID3v1/ID3v2/APE tags and, where
the file has a LAME/Xing header, trims the encoder's silence at both
ends, so repeats are gapless.

oggplay plays mono and stereo as they are and mixes 3 to 8 channels
(5.1, 7.1 ...) down to stereo. Vorbis is sample exact, so repeats are
gapless. The file is read into memory first, so -r works from a pipe
too. stb_vorbis keeps oggplay small (about 40% of the decoder code of
libvorbis) but plays only the first stream of a chained file (several
streams in one file, as saved from internet radio) and no files from
encoders before 2004 (floor 0). tinyplay.sh tries SoX and ogg123
first, which play those.

opusplay plays at 48 kHz, as Opus always decodes; where the device
can't run at it, the backend resamples. Mono and stereo play as they
are, 3 to 8 channels (5.1, 7.1 ...) are mixed down to stereo. The
encoder's start-up samples and the end padding are trimmed, so repeats
are gapless, and the volume gain in the file's header is applied.
Chained files (several streams in one) play through; other streams in
the file, such as video, are skipped. The file is read into memory
first, so -r works from a pipe too. A file cut short plays up to the
cut. libopus is upstream's decoder, unchanged (release v1.6.1), built
in fixed point with its small-footprint option; tinyplay.sh also
sends Opus inside .ogg files to it.

flacplay plays any bit depth as 16 bit and any rate as it is: where
the device can't run at it, the backend resamples (e.g. 96 kHz files
on a 48 kHz card). Mono and stereo play as they are, 3 to 8 channels
are mixed down to stereo. The file is read as it plays, so large
files need little memory; from a pipe (-) it plays once. ID3 tags and
embedded cover art are skipped. Frame checksums are not checked by
default (smaller); a damaged frame then plays as noise instead of
being skipped. make FLAC_CRC=1 builds it with the check.

midiplay plays Standard MIDI Files (format 0, 1 and 2) and RIFF RMID
with mmidi's built-in General MIDI sound set: all 128 programs and a
drum kit, synthesized at start-up, so no soundfont or sample file is
needed. The default build takes mmidi's default bank (instruments
fitted to TimGM6mb); MIDI_FIT chooses families as mmidi's FIT does
(see mmidi's README). Output is identical to mmidi's own mmplay.
Repeats (-r N, and -r -1 for ever) are gapless: the song starts again
at its end-of-track marker, notes still ringing carry on into the next
pass, and the last pass ends with its tail.

tinyplay.sh tries the usual players first and the tinyplay ones last;
see the list at its top. Use it as the sound player of programs that
run a command per file, e.g. fkiss -midiplayer "tinyplay.sh -r %r".

## Volume and pause while playing

Every player takes signals while it plays:

    SIGUSR1   3 dB louder, up to 100%
    SIGUSR2   3 dB softer; one step below about -48 dB is silence
    SIGURG    mute on/off (louder or softer also end it)
    SIGSTOP   pause; SIGCONT goes on
    SIGTERM   stop (as Ctrl-C)

so anything that can send a signal can be the remote control: a
script, a GTK or Qt front end, a key binding in the window manager.

tinyplay-ui.sh plays files with keys to control them:

    tinyplay-ui.sh -v 50 *.mp3

    space, p    pause / go on        m          mute on/off
    +, up       louder               n, right   next file
    -, down     softer               b, left    back (see below)
                                     q, Ctrl-C  quit

b goes to the start of the file playing, or within its first 3 s to
the file before, as most players do.

It shows one status line (playing or paused, volume, muted) and
carries the volume and the mute over from file to file. It uses the player for the
file type (or tinyplay), never another program, and needs only stty
and dd (busybox has both). Without a terminal it just plays the files.

tinyctl.sh sends the same from another terminal or a program, to every
player running or to one (-p PID):

    tinyctl.sh down             # softer
    tinyctl.sh toggle           # pause / go on
    tinyctl.sh status           # pid, name, playing or paused

The volume scales the samples in the player before they are output:
the same on every backend and with -p, never louder than the file (no
clipping), and the system mixer is left alone. At 100% the samples
are untouched. A change is heard after the output buffer, about
0.1 s. Pause stops the player process; a paused player keeps the
sound device, so a program that needs the device to itself (ALSA hw:
or OSS without a sound server) waits until it goes on or stops. A
player started in the foreground of a terminal shows as Stopped there
when paused, and the shell's prompt comes back; tinyctl.sh resume (or
fg) continues it. (tinyplay-ui.sh has no such quirk: it keeps the
terminal.)

## For front ends

A front end runs one player per file and controls it with the signals
above. -v and -m set the volume and mute it starts with; -s where it
starts, so a click on a progress bar starts a new player there. With -t the
player reports what has been heard, every half second, from the start
of the pass, counting from -s's position (-r starts each later pass
again at 0):

    mp3play: time 12.5

The position is what has been played out, less what the device still
holds; on Pulse it runs about 0.1 s ahead. Volume changes are
reported as

    mp3play: volume 50%
    mp3play: volume 50% (muted)

(not with -q; the time lines come with -q too, as -t asks for them).
These lines keep their form; other messages on stderr
are for people and may change.

Front ends: tinyplay-ui.sh (keys, in a terminal), tinyctl.sh (remote
control from scripts), and tinyplayx, an X11 player of 166 KB static
(https://github.com/realgraybox/tinyplayx).

How -s gets there: FLAC, MP3, Ogg Vorbis and WAV jump to the exact
sample (FLAC by the file's seek table, which encoders write by default;
without one dr_flac reads its way there frame by frame). Opus jumps by
the Ogg pages and decodes the last 80 ms before the position, which
Opus needs to settle. MIDI jumps with mmidi's mm_skip(): the events
up to the position are applied without rendering, so it is instant;
notes held at that point stay silent until the next one begins. From
stdin, the others decode up to the position.

## Tests

    tests/test_mp3_files.sh DIR         decode every .mp3 in DIR
    tests/generate_mp3_variants.sh F    make test variants of F (ffmpeg)

mp3play's decoded output was checked against minimp3's conformance
vectors (minimp3/vectors): identical to minimp3's own decoder for all
of them, apart from one stream that switches between mono and stereo
(mp3play outputs those mono frames as stereo). oggplay was checked
against ffmpeg's Vorbis decoder: same length and within rounding (PSNR
above 96 dB), mono to 5.1, tones, noise and sweeps. FLAC is lossless,
so flacplay was checked against the audio the files were made from:
identical, sample for sample, at 16 and 24 bit (top 16 bits), mono to
5.1, with ID3 tags and cover art, and from a pipe. opusplay's output
is identical to libopus's own fixed-point decoder (upstream's
opus_decode), mono to 5.1, speech (SILK), music (CELT), hybrid,
2.5 to 120 ms frames, chained and with a video stream alongside; it
is within rounding of ffmpeg's float decoder (PSNR 82-96 dB) at exactly
the same length.

Damaged files: all three players decoded thousands of damaged copies
of their test files (bytes changed; files cut short; bytes dropped or
inserted), each with the normal build and with AddressSanitizer and
UBSan: no crashes, hangs or memory errors (mp3play and oggplay 5200
files each, flacplay 2800). For flacplay this found signed overflow
in dr_flac on damaged data, hence -fwrapv in its build rule.
opusplay: 5000 damaged files (also played twice with -r 2), normal and
with AddressSanitizer and UBSan: no crashes, hangs or memory errors.
midiplay: 835 damaged MIDI files found no crashes or memory errors,
but damaged time values that left hours of silence; mmidi now limits
any silence between events (64 beats or 32 s). A new round of 555
damaged files with that mmidi: no crashes, hangs or memory errors.

## Layout

    flacplay.c midiplay.c mp3play.c oggplay.c opusplay.c wavplay.c
    tinyplay.c volume.h
    tinyplay.sh tinyplay-ui.sh tinyctl.sh Makefile
    audio/        copy of realgraybox/audio (commit 0231f53)
    third_party/  mmidi/: mmidi.c, mmidi.h, gm_tables.h from
                  realgraybox/mmidi v1 (commit 4a86532), zlib
                  dr_flac.h from mackron/dr_libs (commit dfbebc3),
                  public domain or MIT-0 (license at the end of the file)
                  minimp3.h, minimp3_ex.h from lieff/minimp3
                  (commit 48e3a08), CC0: see LICENSE.minimp3
                  stb_vorbis.c from nothings/stb (commit 6b5799b),
                  MIT or public domain (license at the end of the file)
                  opus/: libopus v1.6.1 from xiph/opus, decoder files
                  only, BSD 3-clause: see opus/COPYING, opus/SOURCE
    tests/        test scripts

To update audio/, mmidi, dr_flac, minimp3 or stb_vorbis, copy the files
from those repositories and change the commit noted above; for libopus
see third_party/opus/SOURCE.

## License
tinyplay (the players, tinyplay.c, tinyplay.sh) and audio/ are under
the zlib-style license in LICENSE and the source file headers.
THIRD-PARTY-NOTICES lists the other components with their licenses
(TinyALSA BSD 3-clause, minimp3 CC0, stb_vorbis and dr_flac public
domain or MIT, mmidi zlib, libopus BSD 3-clause, and uClibc's LGPL 2.1
for statically linked builds) and is part of every release archive.
