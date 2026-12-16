/*
 * volume.c - volume.h's code once, for tinyplay (make multi): the players
 * are built with -DVOLUME_SHARED and call this copy.
 */
#define _POSIX_C_SOURCE 200809L

#include "audio/audio.h"
#define VOLUME_IMPL
#include "volume.h"
