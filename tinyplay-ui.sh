#!/bin/sh
# tinyplay-ui.sh - play files, with keys to control them
#
#   tinyplay-ui.sh [-v N] file...
#
#   space, p      pause / go on
#   +, up         louder (3 dB)
#   -, down       softer
#   m             mute on/off (louder or softer also end it)
#   n, right      next file
#   b, left       back: the start of this file; within its first 3 s,
#                 the file before
#   q, Ctrl-C     quit
#
# -v N: the start volume in percent, 0-100. The volume and the mute
# carry over to the next file.
#
# Plays with the tinyplay players: the one for the file type if it is
# installed (also as a link to tinyplay), else tinyplay itself. Needs
# stty and dd (busybox has both). Without a terminal the files just
# play one after another.

usage() {
  echo "usage: tinyplay-ui.sh [-v N] file..." >&2
  exit 2
}

pct=100
if [ "$1" = -v ]; then
  case $2 in
    ''|*[!0-9]*) usage ;;
  esac
  [ "$2" -le 100 ] || usage
  pct=$2
  shift 2
fi
[ $# -ge 1 ] || usage

have() { command -v "$1" >/dev/null 2>&1; }

# the player for file $1, in p
player_for() {
  lc=$(printf '%s' "$1" | tr 'A-Z' 'a-z')
  case $lc in
    *.mp3|*.mp2|*.mp1|*.mpga) p=mp3play ;;
    *.flac) p=flacplay ;;
    *.opus) p=opusplay ;;
    *.ogg|*.oga)
      # Opus inside: its first page holds the header at byte 28
      if [ "$(dd if="$1" bs=1 skip=28 count=8 2>/dev/null)" = OpusHead ]
      then p=opusplay; else p=oggplay; fi ;;
    *.mid|*.midi|*.rmi|*.kar|*.smf) p=midiplay ;;
    *.wav|*.wave) p=wavplay ;;
    *) p= ;;
  esac
  [ -n "$p" ] && have "$p" && return 0
  p=tinyplay
  have tinyplay
}

# Without a terminal: no keys, just play.
if ! [ -t 0 ] || ! [ -t 1 ]; then
  rc=0
  for f in "$@"; do
    if player_for "$f"; then "$p" -v "$pct" "$f" || rc=1
    else echo "tinyplay-ui.sh: no player for $f" >&2; rc=1; fi
  done
  exit $rc
fi

# The volume as the players keep it (volume.h): a gain, 32768 = 100%.
gain=$((pct * 32768 / 100))
muted=0
up()   { if [ $gain -eq 0 ]; then gain=130; else gain=$((gain * 46286 / 32768)); fi
         [ $gain -gt 32256 ] && gain=32768; muted=0; }
down() { gain=$((gain * 23198 / 32768)); [ $gain -lt 130 ] && gain=0; muted=0; }
percent() { pct=$(((gain * 100 + 16384) / 32768)); }

pid=
paused=0        # this script alone pauses the player (Ctrl-Z is ignored)
running() {
  [ -n "$pid" ] && read -r st 2>/dev/null < "/proc/$pid/stat" || return 1
  st=${st##*) }
  [ "${st%% *}" != Z ]
}
sig() { kill -"$1" "$pid" 2>/dev/null; }
stop_player() {
  if [ -n "$pid" ]; then
    kill -TERM "$pid" 2>/dev/null
    kill -CONT "$pid" 2>/dev/null
    wait "$pid" 2>/dev/null
    pid=
  fi
}

# b: the start of this file, or within its first 3 s the one before
back() {
  if [ $(($(date +%s) - started)) -lt 3 ] && [ $n -gt 1 ]; then go=-1
  else go=0; fi
  stop_player
}

status() {
  percent
  if [ $paused = 1 ]; then s=paused; else s=playing; fi
  if [ $gain -gt 0 ] && [ $pct -eq 0 ]; then v='<1%'; else v="$pct%"; fi
  [ $muted = 1 ] && v="$v, muted"
  printf '\r  %s, volume %s   [space pause, +/- volume, m mute, n/b next/back, q quit]\033[K' "$s" "$v"
}

old=$(stty -g)
cleanup() {
  stop_player
  stty "$old"
  printf '\n'
}
trap cleanup EXIT
trap 'exit 130' INT TERM HUP
# Ctrl-Z would stop this script with the terminal still in key mode;
# the players inherit the ignore (p pauses instead).
trap '' TSTP
# keys one at a time, unechoed; a read waits at most 0.2 s
stty -icanon -echo min 0 time 2

esc=$(printf '\033')
n=1             # the file playing: the n-th argument
go=1            # where to after it: 1 next, 0 again, -1 the one before
quit=0
while [ $n -ge 1 ] && [ $n -le $# ] && [ $quit = 0 ]; do
  eval "f=\${$n}"
  printf '\r\033[K[%d/%d] %s\n' $n $# "$f"
  if ! player_for "$f"; then
    echo "tinyplay-ui.sh: no player for $f"
    # on in the same direction; back from the first goes forward
    if [ $go = -1 ] && [ $n -gt 1 ]; then n=$((n - 1)); else go=1; n=$((n + 1)); fi
    continue
  fi
  go=1
  started=$(date +%s)
  percent
  paused=0
  if [ $muted = 1 ]; then m=-m; else m=; fi
  "$p" -q -v "$pct" $m "$f" &
  pid=$!
  gain=$((pct * 32768 / 100))
  shown=0
  while running; do
    k=$(dd bs=1 count=1 2>/dev/null)
    case $k in
      ' '|p|P) if [ $paused = 1 ]; then sig CONT; paused=0
               else sig STOP; paused=1; fi ;;
      +|=)     up; sig USR1 ;;
      -|_)     down; sig USR2 ;;
      m|M)     muted=$((1 - muted)); sig URG ;;
      n|N)     stop_player ;;
      b|B)     back ;;
      q|Q)     quit=1; stop_player ;;
      "$esc")  k=$(dd bs=1 count=2 2>/dev/null)
               case $k in
                 '[A'|OA) up; sig USR1 ;;
                 '[B'|OB) down; sig USR2 ;;
                 '[C'|OC) stop_player ;;
                 '[D'|OD) back ;;
               esac ;;
      '')      # nothing pressed: the status line once the player's
               # own start-up messages (if any) are out
               if [ $shown = 0 ] && running; then status; shown=1; fi
               continue ;;
    esac
    [ -n "$pid" ] && running && { status; shown=1; }
  done
  [ -n "$pid" ] && wait "$pid"
  pid=
  n=$((n + go))
  if [ $n -lt 1 ]; then n=1; fi
done
exit 0
