#!/bin/sh
# tinyctl.sh - control the tinyplay players while they play
#
#   tinyctl.sh [-p PID] pause|resume|toggle|up|down|mute|stop|status
#
#   pause    pause playback (the player is stopped with SIGSTOP)
#   resume   go on (SIGCONT)
#   toggle   pause if playing, resume if paused
#   up       3 dB louder, up to 100% (SIGUSR1)
#   down     3 dB softer, then silent (SIGUSR2)
#   mute     mute on/off; up or down also end it (SIGURG)
#   stop     end playback (SIGTERM)
#   status   list the players running: pid, name, playing or paused
#
# Without -p it acts on every tinyplay player running for this user:
# flacplay, midiplay, mp3play, oggplay, opusplay, wavplay and tinyplay
# (also when started by tinyplay.sh or another program). -p PID acts
# on that player only. Volume and pause work from any program, so a
# front end (a script, GTK, Qt ...) can do the same with kill:
#   kill -STOP PID   kill -CONT PID   kill -USR1 PID   kill -USR2 PID
#   kill -URG PID
#
# A paused player keeps the sound device; another program that needs
# the device to itself (ALSA hw: or OSS without a sound server) waits
# or fails until it is resumed or stopped.

usage() {
  echo "usage: tinyctl.sh [-p PID] pause|resume|toggle|up|down|mute|stop|status" >&2
  exit 2
}

pid=
if [ "$1" = -p ]; then
  [ -n "$2" ] || usage
  pid=$2
  shift 2
fi
[ $# -eq 1 ] || usage
cmd=$1

me=$(id -u)

# the player processes: this user's, by program name
players() {
  if [ -n "$pid" ]; then
    [ -d "/proc/$pid" ] && echo "$pid"
    return
  fi
  for d in /proc/[0-9]*; do
    [ -r "$d/comm" ] || continue
    read -r name 2>/dev/null < "$d/comm" || continue
    case $name in
      flacplay|midiplay|mp3play|oggplay|opusplay|wavplay|tinyplay) ;;
      *) continue ;;
    esac
    # only our own: the Uid line of status
    uid=$(sed -n 's/^Uid:[[:space:]]*\([0-9]*\).*/\1/p' "$d/status" 2>/dev/null)
    [ "$uid" = "$me" ] || [ "$me" = 0 ] || continue
    echo "${d#/proc/}"
  done
}

# T: stopped (paused); anything else: playing
state() {
  s=$(sed 's/^.*) \(.\).*/\1/' "/proc/$1/stat" 2>/dev/null)
  [ "$s" = T ] && echo paused || echo playing
}

list=$(players)
if [ -z "$list" ]; then
  echo "tinyctl.sh: no player running" >&2
  exit 1
fi

rc=0
for p in $list; do
  case $cmd in
    pause)  kill -STOP "$p" ;;
    resume) kill -CONT "$p" ;;
    toggle) if [ "$(state "$p")" = paused ]; then kill -CONT "$p"
            else kill -STOP "$p"; fi ;;
    up)     kill -USR1 "$p" ;;
    down)   kill -USR2 "$p" ;;
    mute)   kill -URG "$p" ;;
    # a paused player must go on to see the request to end
    stop)   kill -TERM "$p" && kill -CONT "$p" ;;
    status) read -r name 2>/dev/null < "/proc/$p/comm"
            echo "$p $name $(state "$p")" ;;
    *)      usage ;;
  esac || rc=1
done
exit $rc
