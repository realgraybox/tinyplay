# tinyplay - small static players on audio.c
#
#   make                  build all players
#   make BACKENDS=-DAUDIO_HAVE_OSS   only OSS (smallest)
#   make CC=i386-linux-uclibc-gcc ARCH=-march=i386
#   make install PREFIX=/usr/local
#   make VORBIS=stb       oggplay on stb_vorbis (smaller) instead of
#                         minivorbis; run "make clean" when switching

CC       ?= cc
ARCH     ?=
BACKENDS ?= -DAUDIO_HAVE_PULSE -DAUDIO_HAVE_OSS -DAUDIO_HAVE_TINYALSA
CFLAGS   ?= -Os -Wall -ffunction-sections -fdata-sections
LDFLAGS  ?= -static -s -Wl,--gc-sections
LDLIBS   ?= -lm
PREFIX   ?= /usr/local
VORBIS   ?= minivorbis
BINDIR   ?= $(PREFIX)/bin

# gnu99: pcm.c (TinyALSA) needs struct timespec from the GNU headers
ALL_CFLAGS = -std=gnu99 $(ARCH) $(CFLAGS) $(BACKENDS) -I.

AUDIO_SRC = audio/audio.c audio/pcm.c
AUDIO_DEP = $(AUDIO_SRC) audio/audio.h audio/pcm.h audio/asound.h audio/asoundlib.h

PLAYERS = mp3play oggplay wavplay

# Vorbis decoder for oggplay
ifeq ($(VORBIS),stb)
# no push API (we decode from memory), no stdio, no comment parsing
VORBIS_DEF = -DOGGPLAY_STB -DSTB_VORBIS_NO_PUSHDATA_API \
             -DSTB_VORBIS_NO_STDIO -DSTB_VORBIS_NO_COMMENTS
VORBIS_OBJ = third_party/stb_vorbis.o
else
VORBIS_DEF =
VORBIS_OBJ = third_party/minivorbis.o
endif

all: $(PLAYERS)

mp3play: mp3play.c third_party/minimp3.h third_party/minimp3_ex.h $(AUDIO_DEP)
	$(CC) $(ALL_CFLAGS) mp3play.c $(AUDIO_SRC) -o $@ $(LDFLAGS) $(LDLIBS)

# libogg + libvorbis on their own, without warnings: not our code
third_party/minivorbis.o: third_party/minivorbis.c third_party/minivorbis.h
	$(CC) $(ALL_CFLAGS) -w -c third_party/minivorbis.c -o $@

third_party/stb_vorbis.o: third_party/stb_vorbis.c
	$(CC) $(ALL_CFLAGS) $(VORBIS_DEF) -w -c third_party/stb_vorbis.c -o $@

oggplay: oggplay.c $(VORBIS_OBJ) $(AUDIO_DEP)
	$(CC) $(ALL_CFLAGS) $(VORBIS_DEF) oggplay.c $(VORBIS_OBJ) $(AUDIO_SRC) -o $@ $(LDFLAGS) $(LDLIBS)

wavplay: wavplay.c $(AUDIO_DEP)
	$(CC) $(ALL_CFLAGS) wavplay.c $(AUDIO_SRC) -o $@ $(LDFLAGS) $(LDLIBS)

install: all
	mkdir -p $(DESTDIR)$(BINDIR)
	cp $(PLAYERS) tinyplay.sh $(DESTDIR)$(BINDIR)/
	chmod 755 $(DESTDIR)$(BINDIR)/tinyplay.sh

clean:
	rm -f $(PLAYERS) third_party/minivorbis.o third_party/stb_vorbis.o

.PHONY: all install clean
