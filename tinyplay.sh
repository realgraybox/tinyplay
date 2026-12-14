#!/bin/sh
# tinyplay.sh - play a sound file with what this machine has
#
# Usage: tinyplay.sh [-r N] FILE
#   -r N  play it N times (default 1); -1: over and over until killed
#
# Use it as the sound player of a program that runs a command per file.
# fkiss, for example: fkiss -midiplayer "tinyplay.sh -r %r" (fkiss puts
# the repeat count in place of %r).
#
# The player for each format is the first one found:
#   .ogg                   play (SoX with Vorbis), ogg123, paplay, oggplay
#                          (Opus inside: as .opus)
#   .opus                  play (SoX with Opus), paplay, opusplay
#   .mp3                   mpg123, play (SoX with mp3), mp3play
#   .flac                  play (SoX with FLAC), paplay, flacplay
#   .mid .midi .kar .rmi   timidity, adlmidiplay, midiplay
#   .wav                   play (SoX), aplay, paplay, wavplay
#   others (.au ...)       play (SoX), aplay, paplay
# flacplay, midiplay, mp3play, oggplay, opusplay and wavplay are the
# small static players from tinyplay
# (https://github.com/realgraybox/tinyplay), for machines that have
# none of the others. oggplay can't play chained Ogg files (several
# streams in one) or pre-2004 ones; SoX and ogg123 can.
#
# Repeats are gapless where the player can loop by itself (SoX's repeat
# effect, mpg123 --loop, ogg123 --repeat, -r of the tinyplay players);
# otherwise the player is started again, with a short gap.
#
# Change the lists below to suit; it is a plain script.

n=1
while [ $# -gt 1 ]; do
  case $1 in
    -r) n=$2; shift 2 ;;
    --) shift; break ;;
    *) break ;;
  esac
done
f=$1
if [ -z "$f" ] || [ $# -ne 1 ]; then
  echo "usage: tinyplay.sh [-r N] FILE" >&2
  exit 2
fi
case $n in
  -[0-9]*) n=-1 ;;
  ''|*[!0-9]*) n=1 ;;
esac
[ "$n" = 0 ] && exit 0
[ -r "$f" ] || { echo "tinyplay.sh: can't read $f" >&2; exit 1; }

have() { command -v "$1" > /dev/null 2>&1; }

# does SoX read this format? (sox -h lists them; "mp3", "vorbis", "flac")
sox_reads() {
  if have sox; then s=sox; elif have play; then s=play; else return 1; fi
  $s -h 2>/dev/null | sed -n '/AUDIO FILE FORMATS/,/^$/p' | grep -qw "$1"
}

# again CMD...: CMD FILE, n times or for ever; stops if CMD fails
again() {
  if [ "$n" = 1 ]; then exec "$@" "$f"; fi
  i=0
  while [ "$n" -lt 0 ] || [ $i -lt "$n" ]; do
    "$@" "$f" || exit
    i=$((i + 1))
  done
  exit 0
}

# SoX: the repeat effect plays it again in the same go: no gap
sox_play() {
  case $n in
    1) exec play -q "$f" ;;
    -1) exec play -q "$f" repeat - ;;
    *) exec play -q "$f" repeat $((n - 1)) ;;
  esac
}

# tinyplay players: -r N plays N times, gapless; -1 for ever
tiny() { exec "$1" -q -r "$n" "$f"; }

# Ogg Opus? Its first page holds only the 19+ byte header: at byte 28
is_opus() {
  [ "$(dd if="$f" bs=1 skip=28 count=8 2>/dev/null)" = OpusHead ]
}

opus() {
  if have play && sox_reads opus; then sox_play; fi
  if have paplay; then again paplay; fi
  if have opusplay; then tiny opusplay; fi
}

case $(printf '%s' "$f" | tr 'A-Z' 'a-z') in
  *.opus)
    opus ;;
  *.ogg|*.oga)
    if is_opus; then opus; fi
    if have play && sox_reads vorbis; then sox_play; fi
    if have ogg123; then
      if [ "$n" -lt 0 ]; then exec ogg123 -q --repeat "$f"; fi
      i=0; set --
      while [ $i -lt "$n" ]; do set -- "$@" "$f"; i=$((i + 1)); done
      exec ogg123 -q "$@"
    fi
    if have paplay; then again paplay; fi
    if have oggplay; then tiny oggplay; fi ;;
  *.mp3)
    if have mpg123; then exec mpg123 -q --loop "$n" "$f"; fi
    if have play && sox_reads mp3; then sox_play; fi
    if have mp3play; then tiny mp3play; fi ;;
  *.flac)
    if have play && sox_reads flac; then sox_play; fi
    if have paplay; then again paplay; fi
    if have flacplay; then tiny flacplay; fi ;;
  *.mid|*.midi|*.kar|*.rmi)
    if have timidity; then again timidity -idq; fi
    if have adlmidiplay; then again adlmidiplay; fi
    if have midiplay; then tiny midiplay; fi ;;
  *.wav)
    if have play; then sox_play; fi
    if have aplay; then again aplay -q; fi
    if have paplay; then again paplay; fi
    if have wavplay; then tiny wavplay; fi ;;
  *)
    if have play; then sox_play; fi
    if have aplay; then again aplay -q; fi
    if have paplay; then again paplay; fi ;;
esac
echo "tinyplay.sh: no player for $f found (see the lists in tinyplay.sh)" >&2
exit 1
