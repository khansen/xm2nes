/*
    This file is part of xm2nes.

    xm2nes is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    xm2nes is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with xm2nes.  If not, see <http://www.gnu.org/licenses/>.
*/

#define _POSIX_C_SOURCE 200809L
#include "convert.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const struct {
    const char *name;
    const char *version;
    int tracks;
    enum syntax syntax;
} players[] = {
#define TOOL(name) "xm2" name, "xm2" name " " VERSION
    [NES] = { TOOL("nes"), 5, XORCYST },
    [GB]  = { TOOL("gb"),  4, RGBDS },
    [GG]  = { TOOL("gg"),  4, WLA_DX },
    [SMS] = { TOOL("sms"), 13, WLA_DX },
    [GBA] = { TOOL("gba"), 4, GNU_AS }
#undef TOOL
};

static const char *const assemblers[] = {
    [XORCYST] = "xorcyst", [RGBDS] = "rgbds", [WLA_DX] = "wla-dx", [GNU_AS] = "gnu"
};

static void usage(enum player player)
{
    printf("Usage: %s [OPTION...] FILE.xm\n"
           "  --asm=NAME              Assembler (%s%s)\n"
           "  --output=FILE           Write to FILE instead of stdout\n"
           "  --channels=LIST         Comma-separated channels, 0 to %d\n"
           "  --order-start=INDEX     First XM order (zero-based)\n"
           "  --order-end=INDEX       Last XM order (inclusive)\n"
           "  --instruments-map=FILE  Map instruments and transpose notes\n"
           "  --label-prefix=PREFIX   Override the input file stem\n"
           "  --verbose               Show XM header on stderr\n"
           "  --help                  Show options\n"
           "  --version               Show version\n",
           players[player].name, assemblers[players[player].syntax],
           player == GB ? " or wla-dx" : "", players[player].tracks - 1);
}

static int number(const char *s, int min, int max, int *value)
{
    char *end;
    errno = 0;
    long n = strtol(s, &end, 0);
    if (end == s || *end || isspace((unsigned char)*s) || errno || n < min || n > max)
        return 0;
    *value = (int)n;
    return 1;
}

static int channels(const char *s, struct options *options)
{
    unsigned int mask = 0;
    for (;;) {
        char *end;
        if (!isdigit((unsigned char)*s))
            return 0;
        long ch = strtol(s, &end, 10);
        if (ch >= options->tracks || (mask & (1u << ch)))
            return 0;
        mask |= 1u << ch;
        if (!*end)
            break;
        if (*end != ',')
            return 0;
        s = end + 1;
    }
    options->channels = mask;
    return 1;
}

static const char *mapping_line(char *line, struct instr_mapping *map,
                                unsigned char *defined)
{
    int source = 0, target = -1, transpose = 0, has_transpose = 0;
    char *p = line + strspn(line, " \t");
    if (!*p || *p == '#')
        return NULL;
    while (*p) {
        char *attr = p;
        while (isalpha((unsigned char)*p))
            ++p;
        char *end = p;
        p += strspn(p, " \t");
        if (*p != ':')
            return "expected ':' after attribute";
        *end = '\0';
        ++p;
        p += strspn(p, " \t");
        char *value = p;
        p += strcspn(p, " \t");
        if (*p)
            *p++ = '\0';
        if (!strcmp(attr, "source") && !source) {
            if (!number(value, 1, 128, &source))
                return "invalid source instrument (expected 1..128)";
        } else if (!strcmp(attr, "target") && target < 0) {
            if (!number(value, 0, 63, &target))
                return "invalid target instrument (expected 0..63)";
        } else if (!strcmp(attr, "transpose") && !has_transpose) {
            if (!number(value, -1000, 1000, &transpose))
                return "invalid transpose (expected -1000..1000)";
            has_transpose = 1;
        } else {
            return "unknown or repeated attribute";
        }
        p += strspn(p, " \t");
    }
    if (!source)
        return "missing source instrument";
    if (defined[source - 1])
        return "instrument already mapped";
    --source;
    defined[source] = 1;
    map[source].target_instr = target < 0 ? source : target;
    map[source].transpose = transpose;
    return NULL;
}

static int read_map(const char *path, struct instr_mapping *map)
{
    FILE *fp = fopen(path, "r");
    if (!fp) {
        perror(path);
        return 0;
    }
    unsigned char defined[128] = {0};
    char *line = NULL;
    size_t capacity = 0;
    ssize_t len;
    int ok = 1, lineno = 0;
    while ((len = getline(&line, &capacity, fp)) >= 0) {
        ++lineno;
        if (len && line[len - 1] == '\n')
            --len;
        if (len && line[len - 1] == '\r')
            --len;
        line[len] = '\0';
        const char *error = memchr(line, 0, len) ? "embedded NUL in instrument map"
                                                 : mapping_line(line, map, defined);
        if (error) {
            fprintf(stderr, "%s:%d: %s\n", path, lineno, error);
            ok = 0;
            break;
        }
    }
    if (ok && (!feof(fp) || ferror(fp))) {
        fprintf(stderr, "%s: failed to read instrument map\n", path);
        ok = 0;
    }
    free(line);
    fclose(fp);
    return ok;
}

/* A fixed-size temporary basename also works for NAME_MAX destinations. */
static int save(const char *path, const struct xm *xm, const struct options *options)
{
    struct stat st;
    mode_t mode;
    if (lstat(path, &st) == 0) {
        if (!S_ISREG(st.st_mode)) {
            fprintf(stderr, "%s: refusing to overwrite non-regular file\n", path);
            return 1;
        }
        mode = st.st_mode & 0777;
    } else if (errno == ENOENT) {
        mode_t mask = umask(0);
        umask(mask);
        mode = 0666 & ~mask;
    } else {
        perror(path);
        return 1;
    }
    const char *slash = strrchr(path, '/');
    size_t dir = slash ? (size_t)(slash - path) + 1 : 0;
    static const char suffix[] = ".xm2nes.XXXXXX";
    char *tmp = malloc(dir + sizeof(suffix));
    if (!tmp) {
        perror("malloc");
        return 1;
    }
    memcpy(tmp, path, dir);
    memcpy(tmp + dir, suffix, sizeof(suffix));
    int fd = mkstemp(tmp);
    int status = 1;
    if (fd == -1) {
        perror(path);
    } else {
        FILE *out = fdopen(fd, "w");
        if (!out) {
            perror(path);
            close(fd);
        } else {
            status = convert(xm, options, out);
            int failed = ferror(out) || fflush(out) || fchmod(fd, mode);
            if (fclose(out) || failed) {
                fprintf(stderr, "%s: failed to write output\n", path);
                status = 1;
            }
            if (!status && rename(tmp, path)) {
                perror(path);
                status = 1;
            }
        }
        if (status)
            unlink(tmp);
    }
    free(tmp);
    return status;
}

static char *label_prefix(const char *prefix, const char *input)
{
    size_t len;
    if (prefix) {
        len = strlen(prefix);
    } else {
        const char *slash = strrchr(input, '/');
        prefix = slash ? slash + 1 : input;
        const char *dot = strrchr(prefix, '.');
        len = dot ? (size_t)(dot - prefix) : strlen(prefix);
    }
    char *label = malloc(len + 2);
    if (label) {
        memcpy(label, prefix, len);
        strcpy(label + len, "_");
    }
    return label;
}

int run_converter(enum player player, int argc, char **argv)
{
    struct instr_mapping map[128];
    struct options options = {
        .player = player, .syntax = players[player].syntax,
        .tracks = players[player].tracks, .instr_map = map,
        .program_version = players[player].version, .end = -1
    };
    const char *input = NULL, *output = NULL, *mapfile = NULL, *prefix = NULL;
    int verbose = 0;
    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        int ok = 1;
        if (!strcmp(arg, "--version")) {
            puts(options.program_version);
            return 0;
        } else if (!strcmp(arg, "--help") || !strcmp(arg, "--usage")) {
            usage(player);
            return 0;
        } else if (!strcmp(arg, "--verbose")) {
            verbose = 1;
        } else if (!strncmp(arg, "--asm=", 6)) {
            if (player == GB && !strcmp(arg + 6, "wla-dx"))
                options.syntax = WLA_DX;
            else if (!strcmp(arg + 6, assemblers[players[player].syntax]))
                options.syntax = players[player].syntax;
            else
                ok = 0;
        } else if (!strncmp(arg, "--output=", 9)) {
            output = arg + 9;
        } else if (!strncmp(arg, "--channels=", 11)) {
            ok = channels(arg + 11, &options);
        } else if (!strncmp(arg, "--instruments-map=", 18)) {
            mapfile = arg + 18;
        } else if (!strncmp(arg, "--label-prefix=", 15)) {
            prefix = arg + 15;
        } else if (!strncmp(arg, "--order-start=", 14)) {
            ok = number(arg + 14, 0, 255, &options.start);
        } else if (!strncmp(arg, "--order-end=", 12)) {
            ok = number(arg + 12, 0, 255, &options.end);
        } else if (*arg != '-' && !input) {
            input = arg;
        } else {
            ok = 0;
        }
        if (!ok) {
            fprintf(stderr, "%s: invalid argument '%s'\n", players[player].name, arg);
            return 1;
        }
    }
    if (!input) {
        fprintf(stderr, "%s: missing XM filename\n", players[player].name);
        return 1;
    }
    for (int i = 0; i < 128; ++i) {
        map[i].target_instr = mapfile && player == NES ? -1 : i;
        map[i].transpose = 0;
    }
    if (mapfile && !read_map(mapfile, map))
        return 1;

    FILE *fp = fopen(input, "rb");
    if (!fp) {
        perror(input);
        return 1;
    }
    struct xm xm;
    int error = xm_read(fp, &xm);
    fclose(fp);
    if (error) {
        static const char *const errors[] = {
            [XM_FORMAT_ERROR] = "invalid XM header or pattern",
            [XM_VERSION_ERROR] = "expected XM version 1.04 or newer",
            [XM_HEADER_SIZE_ERROR] = "unsupported XM header size",
            [XM_PREMATURE_END_OF_FILE_ERROR] = "incomplete XM header or pattern",
            [XM_MEMORY_ERROR] = "out of memory reading XM"
        };
        fprintf(stderr, "%s: %s\n", input, errors[error]);
        return 1;
    }
    if (verbose)
        xm_print_header(&xm.header, stderr);
    char *label = label_prefix(prefix, input);
    int status;
    options.input_filename = input;
    options.label_prefix = label;
    if (!label) {
        perror("malloc");
        status = 1;
    } else if (output) {
        status = save(output, &xm, &options);
    } else {
        status = convert(&xm, &options, stdout);
        if (fflush(stdout) || ferror(stdout)) {
            fprintf(stderr, "%s: failed to write output\n", players[player].name);
            status = 1;
        }
    }
    free(label);
    xm_destroy(&xm);
    return status;
}
