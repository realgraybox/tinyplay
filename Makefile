# tinyplay - small static players on audio.c
#
#   make                  build all players
#   make BACKENDS=-DAUDIO_HAVE_OSS   only OSS (smallest)
#   make CC=i386-linux-uclibc-gcc ARCH=-march=i386
#   make install PREFIX=/usr/local
#   make FLAC_CRC=1       flacplay checks FLAC frame checksums
#   make MIDI_FIT=-DMM_FIT_NONE   midiplay with mmidi's hand-made
#                         instruments only (smaller; see mmidi's README)

CC       ?= cc
ARCH     ?=
BACKENDS ?= -DAUDIO_HAVE_PULSE -DAUDIO_HAVE_OSS -DAUDIO_HAVE_TINYALSA
CFLAGS   ?= -Os -Wall -ffunction-sections -fdata-sections
LDFLAGS  ?= -static -s -Wl,--gc-sections
LDLIBS   ?= -lm
PREFIX   ?= /usr/local
FLAC_CRC ?=
MIDI_FIT ?=
BINDIR   ?= $(PREFIX)/bin

# gnu99: pcm.c (TinyALSA) needs struct timespec from the GNU headers
ALL_CFLAGS = -std=gnu99 $(ARCH) $(CFLAGS) $(BACKENDS) -I.

AUDIO_SRC = audio/audio.c audio/pcm.c
AUDIO_DEP = $(AUDIO_SRC) audio/audio.h audio/pcm.h audio/asound.h audio/asoundlib.h

PLAYERS = flacplay midiplay mp3play oggplay wavplay

all: $(PLAYERS)

# -fwrapv: on damaged data, dr_flac's sample prediction can overflow;
# this makes that wrap (noise) instead of undefined behaviour
FLAC_DEF = -fwrapv $(if $(FLAC_CRC),-DFLACPLAY_CRC)

flacplay: flacplay.c third_party/dr_flac.h $(AUDIO_DEP)
	$(CC) $(ALL_CFLAGS) $(FLAC_DEF) flacplay.c $(AUDIO_SRC) -o $@ $(LDFLAGS) $(LDLIBS)

MMIDI = third_party/mmidi

# mmidi without its own OSS output: midiplay uses audio.c
midiplay: midiplay.c $(MMIDI)/mmidi.c $(MMIDI)/mmidi.h $(MMIDI)/gm_tables.h $(AUDIO_DEP)
	$(CC) $(ALL_CFLAGS) -DMM_NO_OSS $(MIDI_FIT) midiplay.c $(MMIDI)/mmidi.c $(AUDIO_SRC) -o $@ $(LDFLAGS) $(LDLIBS)

mp3play: mp3play.c third_party/minimp3.h third_party/minimp3_ex.h $(AUDIO_DEP)
	$(CC) $(ALL_CFLAGS) mp3play.c $(AUDIO_SRC) -o $@ $(LDFLAGS) $(LDLIBS)

oggplay: oggplay.c third_party/stb_vorbis.c $(AUDIO_DEP)
	$(CC) $(ALL_CFLAGS) oggplay.c $(AUDIO_SRC) -o $@ $(LDFLAGS) $(LDLIBS)

wavplay: wavplay.c $(AUDIO_DEP)
	$(CC) $(ALL_CFLAGS) wavplay.c $(AUDIO_SRC) -o $@ $(LDFLAGS) $(LDLIBS)

install: all
	mkdir -p $(DESTDIR)$(BINDIR)
	cp $(PLAYERS) tinyplay.sh $(DESTDIR)$(BINDIR)/
	chmod 755 $(DESTDIR)$(BINDIR)/tinyplay.sh

clean:
	rm -f $(PLAYERS)

.PHONY: all install clean
