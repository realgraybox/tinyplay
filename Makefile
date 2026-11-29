# tinyplay - small static players on audio.c
#
#   make                  build all players
#   make BACKENDS=-DAUDIO_HAVE_OSS   only OSS (smallest)
#   make CC=i386-linux-uclibc-gcc ARCH=-march=i386
#   make install PREFIX=/usr/local

CC       ?= cc
ARCH     ?=
BACKENDS ?= -DAUDIO_HAVE_PULSE -DAUDIO_HAVE_OSS -DAUDIO_HAVE_TINYALSA
CFLAGS   ?= -Os -Wall -ffunction-sections -fdata-sections
LDFLAGS  ?= -static -s -Wl,--gc-sections
LDLIBS   ?= -lm
PREFIX   ?= /usr/local
BINDIR   ?= $(PREFIX)/bin

# gnu99: pcm.c (TinyALSA) needs struct timespec from the GNU headers
ALL_CFLAGS = -std=gnu99 $(ARCH) $(CFLAGS) $(BACKENDS) -I.

AUDIO_SRC = audio/audio.c audio/pcm.c
AUDIO_DEP = $(AUDIO_SRC) audio/audio.h audio/pcm.h audio/asound.h audio/asoundlib.h

PLAYERS = mp3play oggplay wavplay

all: $(PLAYERS)

mp3play: mp3play.c third_party/minimp3.h third_party/minimp3_ex.h $(AUDIO_DEP)
	$(CC) $(ALL_CFLAGS) mp3play.c $(AUDIO_SRC) -o $@ $(LDFLAGS) $(LDLIBS)

# libogg + libvorbis on their own, without warnings: not our code
third_party/minivorbis.o: third_party/minivorbis.c third_party/minivorbis.h
	$(CC) $(ALL_CFLAGS) -w -c third_party/minivorbis.c -o $@

oggplay: oggplay.c third_party/minivorbis.o third_party/minivorbis.h $(AUDIO_DEP)
	$(CC) $(ALL_CFLAGS) oggplay.c third_party/minivorbis.o $(AUDIO_SRC) -o $@ $(LDFLAGS) $(LDLIBS)

wavplay: wavplay.c $(AUDIO_DEP)
	$(CC) $(ALL_CFLAGS) wavplay.c $(AUDIO_SRC) -o $@ $(LDFLAGS) $(LDLIBS)

install: all
	mkdir -p $(DESTDIR)$(BINDIR)
	cp $(PLAYERS) tinyplay.sh $(DESTDIR)$(BINDIR)/
	chmod 755 $(DESTDIR)$(BINDIR)/tinyplay.sh

clean:
	rm -f $(PLAYERS) third_party/minivorbis.o

.PHONY: all install clean
