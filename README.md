# tinyplay
Small static command-line sound players for Linux, built on
[audio](https://github.com/realgraybox/audio). They are fallbacks for
machines that have none of the usual players (SoX, mpg123, aplay ...),
for example as the players behind fkiss's kissplay.sh.

    mp3play     MP3 (MPEG 1/2/2.5 layer I, II, III), via minimp3
    wavplay     WAV (uncompressed PCM, 8/16 bit, mono/stereo)
    kissplay.sh picks the first player found for a file

Each player is one C file. Output goes to the desktop sound server
(PulseAudio or PipeWire) when one runs, so it plays alongside other
programs; otherwise straight to the device through OSS or TinyALSA.
No libraries are linked: the players build as small static binaries
(wavplay is about 40 KB with uClibc; mp3play adds the MP3 decoder).

## Build

    make
    make install PREFIX=/usr/local      # players and kissplay.sh

Options:

    make CC=i386-linux-uclibc-gcc ARCH=-march=i386
    make BACKENDS=-DAUDIO_HAVE_OSS      # one backend only, smallest

BACKENDS defaults to all three: -DAUDIO_HAVE_PULSE -DAUDIO_HAVE_OSS
-DAUDIO_HAVE_TINYALSA. With more than one, the sound server is tried
first, then OSS, then TinyALSA.

## Use

    mp3play [-q] [-r N] [-b pulse|oss|tinyalsa] file.mp3
    mp3play -p [-q] [-r N] file.mp3 > out.raw
    wavplay [-q] [-r N] [-b pulse|oss|tinyalsa] file.wav|-

    -q      no messages from the player
    -r N    play N times, gapless; N < 1 (e.g. -1): until stopped
            (mp3play also takes --loop N)
    -b B    use only this audio backend
    -p      mp3play: raw PCM to stdout (S16_LE, 44100 Hz, stereo)

Ctrl-C stops at once; a second Ctrl-C kills the player.

mp3play uses minimp3_ex, which skips ID3v1/ID3v2/APE tags and, where
the file has a LAME/Xing header, trims the encoder's silence at both
ends, so repeats are gapless.

## Tests

    tests/test_mp3_files.sh DIR         decode every .mp3 in DIR
    tests/generate_mp3_variants.sh F    make test variants of F (ffmpeg)

mp3play's decoded output was checked against minimp3's conformance
vectors (minimp3/vectors): identical to minimp3's own decoder for all
of them, apart from one stream that switches between mono and stereo
(mp3play outputs those mono frames as stereo).

## Layout

    mp3play.c wavplay.c kissplay.sh Makefile
    audio/        copy of realgraybox/audio (commit 7de2e25)
    third_party/  minimp3.h, minimp3_ex.h from lieff/minimp3
                  (commit 48e3a08), CC0: see LICENSE.minimp3
    tests/        test scripts

To update audio/ or minimp3, copy the files from those repositories
and change the commit noted above.

## License
The players and audio/ are under the zlib-style license in their
source file headers. minimp3 is public domain (CC0). kissplay.sh
comes from fkiss.
