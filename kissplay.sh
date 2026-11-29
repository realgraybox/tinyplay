#!/bin/sh
# kissplay.sh - play a sound file with what this machine has (for fkiss)
#
# Usage: kissplay.sh [-r N] FILE
#   -r N  play it N times (default 1); -1: over and over until killed
#
# fkiss uses it as its sound player when it finds it on the PATH
# ("make install" puts it next to fkiss), as "kissplay.sh -r %r": fkiss
# puts the repeat count of music(file,repeat) in place of %r. It can be
# the MIDI player too: fkiss -midiplayer "kissplay.sh -r %r".
#
# The player for each format is the first one found:
#   .ogg                   play (SoX with Vorbis), ogg123, paplay
#   .mp3                   mpg123, play (SoX with mp3), mp3play
#   .flac                  play (SoX with FLAC), paplay
#   .mid .midi .kar .rmi   timidity, adlmidiplay
#   .wav                   play (SoX), aplay, paplay, wavplay
#   others (.au ...)       play (SoX), aplay, paplay
# mp3play and wavplay are the small static players from tinyplay
# (https://github.com/realgraybox/tinyplay), for machines that have
# none of the others.
#
# Repeats are gapless where the player can loop by itself (SoX's repeat
# effect, mpg123 --loop, ogg123 --repeat, -r of mp3play and wavplay);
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
  echo "usage: kissplay.sh [-r N] FILE" >&2
  exit 2
fi
case $n in
  -[0-9]*) n=-1 ;;
  ''|*[!0-9]*) n=1 ;;
esac
[ "$n" = 0 ] && exit 0
[ -r "$f" ] || { echo "kissplay.sh: can't read $f" >&2; exit 1; }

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

case $(printf '%s' "$f" | tr 'A-Z' 'a-z') in
  *.ogg|*.oga)
    if have play && sox_reads vorbis; then sox_play; fi
    if have ogg123; then
      if [ "$n" -lt 0 ]; then exec ogg123 -q --repeat "$f"; fi
      i=0; set --
      while [ $i -lt "$n" ]; do set -- "$@" "$f"; i=$((i + 1)); done
      exec ogg123 -q "$@"
    fi
    if have paplay; then again paplay; fi ;;
  *.mp3)
    if have mpg123; then exec mpg123 -q --loop "$n" "$f"; fi
    if have play && sox_reads mp3; then sox_play; fi
    if have mp3play; then tiny mp3play; fi ;;
  *.flac)
    if have play && sox_reads flac; then sox_play; fi
    if have paplay; then again paplay; fi ;;
  *.mid|*.midi|*.kar|*.rmi)
    if have timidity; then again timidity -idq; fi
    if have adlmidiplay; then again adlmidiplay; fi ;;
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
echo "kissplay.sh: no player for $f found (see the lists in kissplay.sh)" >&2
exit 1
