/*
 * Copyright (C) 2026 M. Glargaard, aka graybox
 *
 * This software is provided "as-is", without any express or implied
 * warranty. In no event will the authors be held liable for any damages
 * arising from the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not
 *    claim that you wrote the original software. If you use this software
 *    in a product, an acknowledgment in the product documentation would
 *    be appreciated but is not required.
 *
 * 2. Altered source versions must be plainly marked as such, and must not
 *    be misrepresented as being the original software.
 *
 * 3. This notice may not be removed or altered from any source distribution.
 */
 //tinyplay.c
/*
 * All players in one binary (make multi). The player is chosen by
 *
 *   the name it is called by     mp3play song.mp3   (a link to tinyplay)
 *   the first argument           tinyplay mp3play song.mp3
 *   the file itself              tinyplay song.mp3
 *
 * For the last, the file's first bytes tell the format (the extension
 * only if they don't). Reading stdin (-) needs one of the first two,
 * e.g. tinyplay mp3play - < song.mp3. All options are the player's.
 *
 * Each player's main() is compiled as <name>_main (see the Makefile).
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <stdio.h>
#include <string.h>

int flacplay_main(int argc, char **argv);
int midiplay_main(int argc, char **argv);
int mp3play_main(int argc, char **argv);
int oggplay_main(int argc, char **argv);
#ifdef TINYPLAY_OPUS
int opusplay_main(int argc, char **argv);
#endif
int wavplay_main(int argc, char **argv);

static const struct player {
    const char *name;
    int (*main)(int argc, char **argv);
} players[] = {
    { "flacplay", flacplay_main },
    { "midiplay", midiplay_main },
    { "mp3play", mp3play_main },
    { "oggplay", oggplay_main },
#ifdef TINYPLAY_OPUS
    { "opusplay", opusplay_main },  /* make multi OPUS=1 */
#endif
    { "wavplay", wavplay_main },
};
#define NPLAYERS (sizeof(players) / sizeof(players[0]))

static const struct player *by_name(const char *name) {
    size_t i;

    for (i = 0; i < NPLAYERS; i++)
        if (strcmp(name, players[i].name) == 0)
            return &players[i];
    return NULL;
}

static const char *base_name(const char *path) {
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

/* MPEG audio frame header: sync, a real layer, bitrate and rate */
static int mpeg_frame(const unsigned char *b) {
    return b[0] == 0xFF && (b[1] & 0xE0) == 0xE0 &&
           ((b[1] >> 1) & 3) != 0 &&            /* layer */
           (b[2] >> 4) != 15 &&                 /* bitrate */
           ((b[2] >> 2) & 3) != 3;              /* sample rate */
}

/* The player for this file from its first bytes, or NULL (why in *why). */
static const char *sniff(const char *path, const char **why) {
    unsigned char b[64];
    size_t n, skip = 0;
    FILE *f = fopen(path, "rb");

    *why = NULL;
    if (!f) {
        *why = strerror(errno);
        return NULL;
    }
    memset(b, 0, sizeof(b));
    n = fread(b, 1, sizeof(b), f);

    /* an ID3v2 tag can be in front of MP3 and FLAC: look past it */
    if (n >= 10 && memcmp(b, "ID3", 3) == 0) {
        skip = 10 + (((size_t)(b[6] & 0x7f) << 21) | ((size_t)(b[7] & 0x7f) << 14) |
                     ((size_t)(b[8] & 0x7f) << 7) | (size_t)(b[9] & 0x7f));
        if (b[5] & 0x10)
            skip += 10;         /* footer */
        memset(b, 0, sizeof(b));
        n = fseek(f, (long)skip, SEEK_SET) == 0 ? fread(b, 1, sizeof(b), f) : 0;
    }
    fclose(f);

    if (n >= 4 && memcmp(b, "fLaC", 4) == 0)
        return "flacplay";
    if (skip)
        return "mp3play";       /* a tag, and not FLAC behind it */
    if (n >= 12 && memcmp(b, "RIFF", 4) == 0 && memcmp(b + 8, "WAVE", 4) == 0) {
        /* MP3 inside WAV (format 0x0055), fmt chunk first: mp3play */
        if (n >= 22 && memcmp(b + 12, "fmt ", 4) == 0 && b[20] == 0x55 && b[21] == 0)
            return "mp3play";
        return "wavplay";
    }
    if (n >= 12 && memcmp(b, "RIFF", 4) == 0 && memcmp(b + 8, "RMID", 4) == 0)
        return "midiplay";
    if (n >= 4 && memcmp(b, "MThd", 4) == 0)
        return "midiplay";
    if (n >= 28 && memcmp(b, "OggS", 4) == 0) {
        /* the first packet starts after the page's segment table */
        size_t p = 27 + (size_t)b[26];

        if (p + 7 <= n && memcmp(b + p, "\x01vorbis", 7) == 0)
            return "oggplay";
        if (p + 8 <= n && memcmp(b + p, "OpusHead", 8) == 0) {
#ifdef TINYPLAY_OPUS
            return "opusplay";
#else
            *why = "Ogg Opus: play it with opusplay (not built into tinyplay)";
            return NULL;
#endif
        }
        *why = p + 5 <= n && memcmp(b + p, "\x7f" "FLAC", 5) == 0
               ? "FLAC in Ogg is not supported"
               : "this Ogg codec is not supported";
        return NULL;
    }
    if (n >= 4 && mpeg_frame(b))
        return "mp3play";
    return NULL;
}

/* The player for this file name's extension, or NULL. */
static const char *by_extension(const char *path) {
    static const struct { const char *ext, *player; } map[] = {
        { ".mp3", "mp3play" }, { ".mp2", "mp3play" }, { ".mp1", "mp3play" },
        { ".ogg", "oggplay" }, { ".oga", "oggplay" },
#ifdef TINYPLAY_OPUS
        { ".opus", "opusplay" },
#endif
        { ".flac", "flacplay" },
        { ".mid", "midiplay" }, { ".midi", "midiplay" },
        { ".kar", "midiplay" }, { ".rmi", "midiplay" },
        { ".wav", "wavplay" },
    };
    const char *dot = strrchr(base_name(path), '.');
    size_t i, j;

    if (!dot)
        return NULL;
    for (i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        const char *e = map[i].ext;

        for (j = 0; dot[j] && e[j]; j++) {
            char c = dot[j];
            if (c >= 'A' && c <= 'Z')
                c = (char)(c - 'A' + 'a');
            if (c != e[j])
                break;
        }
        if (!dot[j] && !e[j])
            return map[i].player;
    }
    return NULL;
}

/* The file argument: the first non-option, skipping options' values. */
static const char *file_arg(int argc, char **argv) {
    int i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-r") == 0 || strcmp(argv[i], "--loop") == 0 ||
            strcmp(argv[i], "-b") == 0 || strcmp(argv[i], "-v") == 0 ||
            strcmp(argv[i], "-s") == 0) {
            i++;
            continue;
        }
        if (argv[i][0] != '-' || strcmp(argv[i], "-") == 0)
            return argv[i];
    }
    return NULL;
}

static void usage(void) {
    size_t i;

    fprintf(stderr,
            "usage: tinyplay [player options] file\n"
            "       tinyplay PLAYER [player options] file|-\n"
            "players:");
    for (i = 0; i < NPLAYERS; i++)
        fprintf(stderr, " %s", players[i].name);
    fprintf(stderr, "\n(or call tinyplay by a player's name, e.g. as a link)\n");
}

int main(int argc, char **argv) {
    const struct player *p = by_name(base_name(argv[0]));
    const char *path, *name, *why;

    if (p)                                      /* called as mp3play ... */
        return p->main(argc, argv);

    if (argc > 1 && (p = by_name(argv[1])) != NULL)     /* tinyplay mp3play ... */
        return p->main(argc - 1, argv + 1);

    path = file_arg(argc, argv);
    if (!path) {
        usage();
        return 2;
    }
    if (strcmp(path, "-") == 0) {
        fprintf(stderr, "tinyplay: for stdin, name the player, "
                "e.g. tinyplay mp3play -\n");
        return 2;
    }
    name = sniff(path, &why);
    if (!name && !why)
        name = by_extension(path);
    if (!name) {
        fprintf(stderr, "tinyplay: %s: %s\n", path,
                why ? why : "unknown format");
        return 1;
    }
    p = by_name(name);
    argv[0] = (char *)p->name;                  /* messages name the player */
    return p->main(argc, argv);
}
