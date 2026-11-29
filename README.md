# tinyplay
Small static command-line sound players for Linux, built on
[audio](https://github.com/realgraybox/audio). They are fallbacks for
machines that have none of the usual players (SoX, mpg123, ogg123,
aplay ...).

    mp3play     MP3 (MPEG 1/2/2.5 layer I, II, III), via minimp3
    oggplay     Ogg Vorbis, via minivorbis (libogg + libvorbis)
                or stb_vorbis (smaller; make VORBIS=stb)
    wavplay     WAV (uncompressed PCM, 8/16 bit, mono/stereo)
    tinyplay.sh plays any of these with the best player found

Each player is one C file. Output goes to the desktop sound server
(PulseAudio or PipeWire) when one runs, so it plays alongside other
programs; otherwise straight to the device through OSS or TinyALSA.
No libraries are linked: the players build as small static binaries
(with uClibc: wavplay about 40 KB, mp3play about 66 KB).

## Build

    make
    make install PREFIX=/usr/local      # players and tinyplay.sh

Options:

    make CC=i386-linux-uclibc-gcc ARCH=-march=i386
    make BACKENDS=-DAUDIO_HAVE_OSS      # one backend only, smallest
    make VORBIS=stb                     # oggplay on stb_vorbis

Run "make clean" when changing VORBIS.

BACKENDS defaults to all three: -DAUDIO_HAVE_PULSE -DAUDIO_HAVE_OSS
-DAUDIO_HAVE_TINYALSA. With more than one, the sound server is tried
first, then OSS, then TinyALSA.

## Use

    mp3play [-q] [-r N] [-b pulse|oss|tinyalsa] file.mp3
    mp3play -p [-q] [-r N] file.mp3 > out.raw
    oggplay [-q] [-r N] [-b pulse|oss|tinyalsa] file.ogg|-
    oggplay -p [-q] [-r N] file.ogg > out.raw
    wavplay [-q] [-r N] [-b pulse|oss|tinyalsa] file.wav|-
    tinyplay.sh [-r N] file

    -q      no messages from the player
    -r N    play N times, gapless; N < 1 (e.g. -1): until stopped
            (mp3play and oggplay also take --loop N)
    -b B    use only this audio backend
    -p      raw PCM to stdout instead (S16_LE, 44100 Hz, stereo)

Ctrl-C stops at once; a second Ctrl-C kills the player.

mp3play uses minimp3_ex, which skips ID3v1/ID3v2/APE tags and, where
the file has a LAME/Xing header, trims the encoder's silence at both
ends, so repeats are gapless.

oggplay plays mono and stereo as they are and mixes 3 to 8 channels
(5.1, 7.1 ...) down to stereo. Vorbis is sample exact, so repeats are
gapless. It decodes with one of two libraries, chosen at build time:

                     minivorbis (default)     stb_vorbis (VORBIS=stb)
    code size        libogg + libvorbis       about 40% of that
    chained files    play through             first stream only
    pre-2004 files   play                     not supported (floor 0)
    -r from a pipe   plays once               works (file read to memory)
    math library     needs sinf/cosf          double functions only

tinyplay.sh tries the usual players first and the tinyplay ones last;
see the list at its top. Use it as the sound player of programs that
run a command per file, e.g. fkiss -midiplayer "tinyplay.sh -r %r".

## Tests

    tests/test_mp3_files.sh DIR         decode every .mp3 in DIR
    tests/generate_mp3_variants.sh F    make test variants of F (ffmpeg)

mp3play's decoded output was checked against minimp3's conformance
vectors (minimp3/vectors): identical to minimp3's own decoder for all
of them, apart from one stream that switches between mono and stereo
(mp3play outputs those mono frames as stereo). oggplay was checked
against ffmpeg's Vorbis decoder, with both libraries: same length and
within rounding (PSNR above 120 dB with minivorbis, above 96 dB with
stb_vorbis), mono to 5.1, tones, noise and sweeps, and chained files.

## Layout

    mp3play.c oggplay.c wavplay.c tinyplay.sh Makefile
    audio/        copy of realgraybox/audio (commit 7de2e25)
    third_party/  minimp3.h, minimp3_ex.h from lieff/minimp3
                  (commit 48e3a08), CC0: see LICENSE.minimp3
                  minivorbis.h from edubart/minivorbis (commit 4e40a16:
                  libogg 1.3.4, libvorbis 1.3.7), BSD: LICENSE.minivorbis
                  minivorbis.c compiles its implementation
                  stb_vorbis.c from nothings/stb (commit 6b5799b),
                  MIT or public domain (license at the end of the file)
    tests/        test scripts

To update audio/, minimp3, minivorbis or stb_vorbis, copy the files from those
repositories and change the commit noted above.

## License
The players, tinyplay.sh and audio/ are under the zlib-style license
in the source file headers. minimp3 is public domain (CC0);
minivorbis, libogg and libvorbis are under the BSD-style license in
third_party/LICENSE.minivorbis; stb_vorbis is MIT or public domain.
