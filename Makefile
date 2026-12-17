# tinyplay - small static players on audio.c
#
#   make                  build all players
#   make BACKENDS=-DAUDIO_HAVE_OSS   only OSS (smallest)
#   make CC=i386-linux-uclibc-gcc ARCH=-march=i386
#   make install PREFIX=/usr/local
#   make FLAC_CRC=1       flacplay checks FLAC frame checksums
#   make MIDI_FIT=-DMM_FIT_NONE   midiplay with mmidi's hand-made
#                         instruments only (smaller; see mmidi's README)
#   make multi MULTI_MIDI_FIT=...  tinyplay's MIDI instruments, if not
#                         MIDI_FIT's (MULTI_MIDI_FIT= : the default bank)
#   make multi            all players in one binary, tinyplay
#                         (without opusplay: it would add 110 KB)
#   make multi OPUS=1     tinyplay with opusplay too (make clean first
#                         when switching)
#   make install-multi    it, plus a link for each player name
#                         (LINK="ln -f" for hard links)
#   make dist VERSION=1.1.0 PLATFORM=i386-linux-uclibc-static
#                         release archive: all players, tinyplay,
#                         tinyplay.sh, tinyplay-ui.sh, tinyctl.sh,
#                         README, licenses; + .sha256 (the release
#                         build: see README, "Release archives")
#                         (dynamic build: also LDFLAGS="-s -Wl,--gc-sections")

CC       ?= cc
ARCH     ?=
BACKENDS ?= -DAUDIO_HAVE_PULSE -DAUDIO_HAVE_OSS -DAUDIO_HAVE_TINYALSA
CFLAGS   ?= -Os -Wall -ffunction-sections -fdata-sections
LDFLAGS  ?= -static -s -Wl,--gc-sections
LDLIBS   ?= -lm
PREFIX   ?= /usr/local
FLAC_CRC ?=
MIDI_FIT ?=
# tinyplay's MIDI instruments; the same as midiplay's unless set
# (releases: midiplay MM_FIT_NONE, small; tinyplay the default bank)
MULTI_MIDI_FIT ?= $(MIDI_FIT)
OPUS     ?=
BINDIR   ?= $(PREFIX)/bin
LINK     ?= ln -sf
VERSION  ?= 1.1.0
PLATFORM ?= $(shell uname -m)-linux

# Pulse/PipeWire buffer: 120 ms, the server taking 20 ms at a time (as
# midiero). The 50 ms default is too tight for midiplay, which renders
# 93 ms blocks: dense passages, or a busy or slow machine, ran the
# server dry and the sound stuttered.
PULSE    ?= -DAUDIO_PULSE_LATENCY_MS=120 -DAUDIO_PULSE_PERIOD_MS=20

# gnu99: pcm.c (TinyALSA) needs struct timespec from the GNU headers
ALL_CFLAGS = -std=gnu99 $(ARCH) $(CFLAGS) $(BACKENDS) $(PULSE) -I.

AUDIO_SRC = audio/audio.c audio/pcm.c
AUDIO_DEP = $(AUDIO_SRC) volume.h audio/audio.h audio/pcm.h audio/asound.h audio/asoundlib.h

SCRIPTS = tinyplay.sh tinyplay-ui.sh tinyctl.sh
PLAYERS = flacplay midiplay mp3play oggplay opusplay wavplay
# the players in tinyplay
MULTI_PLAYERS = flacplay midiplay mp3play oggplay wavplay $(if $(OPUS),opusplay)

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

# libopus, decoder only, fixed point (no FPU needed), smallest variant
OPUS_DIR = third_party/opus
OPUS_SRC = $(wildcard $(OPUS_DIR)/celt/*.c $(OPUS_DIR)/silk/*.c \
                      $(OPUS_DIR)/src/*.c)
OPUS_HDR = $(wildcard $(OPUS_DIR)/include/*.h $(OPUS_DIR)/*/*.h \
                      $(OPUS_DIR)/*/*/*.h)
OPUS_DEF = -DOPUS_BUILD -DFIXED_POINT -DDISABLE_FLOAT_API -DVAR_ARRAYS \
           -DSMALL_FOOTPRINT -I$(OPUS_DIR)/include -I$(OPUS_DIR)/celt \
           -I$(OPUS_DIR)/silk

opusplay: opusplay.c $(OPUS_SRC) $(OPUS_HDR) $(AUDIO_DEP)
	$(CC) $(ALL_CFLAGS) $(OPUS_DEF) opusplay.c $(OPUS_SRC) $(AUDIO_SRC) -o $@ $(LDFLAGS) $(LDLIBS)

wavplay: wavplay.c $(AUDIO_DEP)
	$(CC) $(ALL_CFLAGS) wavplay.c $(AUDIO_SRC) -o $@ $(LDFLAGS) $(LDLIBS)

# All players in one binary: each player's main() becomes <name>_main,
# tinyplay.c picks one. The objects go to multi/.
M = multi
MULTI_OBJ = $(M)/tinyplay.o $(M)/flacplay.o $(M)/midiplay.o $(M)/mp3play.o \
            $(M)/oggplay.o $(M)/wavplay.o $(M)/mmidi.o $(M)/audio.o $(M)/pcm.o \
            $(M)/volume.o \
            $(if $(OPUS),$(M)/opusplay.o $(OPUS_OBJ))
OPUS_OBJ = $(patsubst $(OPUS_DIR)/%.c,$(M)/opus/%.o,$(OPUS_SRC))

multi: tinyplay

tinyplay: $(MULTI_OBJ)
	$(CC) $(ALL_CFLAGS) $(MULTI_OBJ) -o $@ $(LDFLAGS) $(LDLIBS)

$(M)/tinyplay.o: tinyplay.c
	@mkdir -p $(M)
	$(CC) $(ALL_CFLAGS) $(if $(OPUS),-DTINYPLAY_OPUS) -c tinyplay.c -o $@
$(M)/flacplay.o: flacplay.c third_party/dr_flac.h volume.h audio/audio.h
	@mkdir -p $(M)
	$(CC) $(ALL_CFLAGS) $(FLAC_DEF) -DVOLUME_SHARED -Dmain=flacplay_main -c flacplay.c -o $@
$(M)/midiplay.o: midiplay.c $(MMIDI)/mmidi.h volume.h audio/audio.h
	@mkdir -p $(M)
	$(CC) $(ALL_CFLAGS) -DVOLUME_SHARED -Dmain=midiplay_main -c midiplay.c -o $@
$(M)/mp3play.o: mp3play.c third_party/minimp3.h third_party/minimp3_ex.h volume.h audio/audio.h
	@mkdir -p $(M)
	$(CC) $(ALL_CFLAGS) -DVOLUME_SHARED -Dmain=mp3play_main -c mp3play.c -o $@
$(M)/oggplay.o: oggplay.c third_party/stb_vorbis.c volume.h audio/audio.h
	@mkdir -p $(M)
	$(CC) $(ALL_CFLAGS) -DVOLUME_SHARED -Dmain=oggplay_main -c oggplay.c -o $@
$(M)/opusplay.o: opusplay.c $(OPUS_HDR) volume.h audio/audio.h
	@mkdir -p $(M)
	$(CC) $(ALL_CFLAGS) $(OPUS_DEF) -DVOLUME_SHARED -Dmain=opusplay_main -c opusplay.c -o $@
$(M)/opus/%.o: $(OPUS_DIR)/%.c $(OPUS_HDR)
	@mkdir -p $(dir $@)
	$(CC) $(ALL_CFLAGS) $(OPUS_DEF) -c $< -o $@
$(M)/wavplay.o: wavplay.c volume.h audio/audio.h
	@mkdir -p $(M)
	$(CC) $(ALL_CFLAGS) -DVOLUME_SHARED -Dmain=wavplay_main -c wavplay.c -o $@
# the players' volume.h code, once (they are built with -DVOLUME_SHARED)
$(M)/volume.o: volume.c volume.h audio/audio.h
	@mkdir -p $(M)
	$(CC) $(ALL_CFLAGS) -c volume.c -o $@
$(M)/mmidi.o: $(MMIDI)/mmidi.c $(MMIDI)/mmidi.h $(MMIDI)/gm_tables.h
	@mkdir -p $(M)
	$(CC) $(ALL_CFLAGS) -DMM_NO_OSS $(MULTI_MIDI_FIT) -c $(MMIDI)/mmidi.c -o $@
$(M)/audio.o: $(AUDIO_DEP)
	@mkdir -p $(M)
	$(CC) $(ALL_CFLAGS) -c audio/audio.c -o $@
$(M)/pcm.o: $(AUDIO_DEP)
	@mkdir -p $(M)
	$(CC) $(ALL_CFLAGS) -c audio/pcm.c -o $@

install: all
	mkdir -p $(DESTDIR)$(BINDIR)
	cp $(PLAYERS) $(SCRIPTS) $(DESTDIR)$(BINDIR)/
	cd $(DESTDIR)$(BINDIR) && chmod 755 $(SCRIPTS)

install-multi: multi
	mkdir -p $(DESTDIR)$(BINDIR)
	cp tinyplay $(SCRIPTS) $(DESTDIR)$(BINDIR)/
	cd $(DESTDIR)$(BINDIR) && chmod 755 $(SCRIPTS)
	cd $(DESTDIR)$(BINDIR) && for p in $(MULTI_PLAYERS); do \
	    rm -f $$p && $(LINK) tinyplay $$p; done

DIST = tinyplay-$(VERSION)-$(PLATFORM)
DIST_DOCS = README.md LICENSE THIRD-PARTY-NOTICES

dist: all multi
	rm -rf $(DIST) $(DIST).tar.gz
	mkdir $(DIST)
	cp $(PLAYERS) tinyplay $(SCRIPTS) $(DIST_DOCS) $(DIST)/
	cd $(DIST) && chmod 755 $(SCRIPTS)
	tar -cf - $(DIST) | gzip -9 > $(DIST).tar.gz
	sha256sum $(DIST).tar.gz > $(DIST).tar.gz.sha256
	rm -rf $(DIST)
	@echo "$(DIST).tar.gz"

clean:
	rm -f $(PLAYERS) tinyplay
	rm -rf $(M) tinyplay-*-*/

.PHONY: all multi install install-multi dist clean
