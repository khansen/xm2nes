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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>

#include "xm2nes.h"

static char program_version[] = "xm2nes 6.0.1";

/* Prints usage message and exits. */
static void usage()
{
    printf(
        "Usage: xm2nes [--output=FILE] [--channels=CHANNELS]\n"
        "              [--order-start=OFFSET] [--order-end=OFFSET]\n"
        "              [--label-prefix=PREFIX]\n"
        "              [--instruments-map=FILE] [--verbose]\n"
        "              [--help] [--usage] [--version]\n"
        "              FILE\n");
    exit(0);
}

/* Prints help message and exits. */
static void help()
{
    printf("Usage: xm2nes [OPTION...] FILE\n"
           "xm2nes converts Fasttracker ][ eXtended Module (XM) files to Kent's NES music format.\n\n"
           "Options:\n\n"
           "  --output=FILE                   Store output in FILE\n"
           "  --channels=CHANNELS             Process only CHANNELS (0,1,2,3,4)\n"
           "  --order-start=OFFSET            Start offset in pattern order table (0)\n"
           "  --order-end=OFFSET              End offset in pattern order table (song_length-1)\n"
           "  --instruments-map=FILE          Read instrument mapping information from FILE\n"
           "  --label-prefix=PREFIX           Use PREFIX as the prefix of 6502 assembly labels\n"
           "  --verbose                       Print progress information to standard output\n"  
           "  --help                          Give this help list\n"
           "  --usage                         Give a short usage message\n"
           "  --version                       Print program version\n");
    exit(0);
}

/* Prints version and exits. */
static void version()
{
    printf("%s\n", program_version);
    exit(0);
}

#define IS_SPACE(c) ( ((c) == '\t') || ((c) == ' ') )

static void eat_ws(char *s, int *i)
{
    while (IS_SPACE(s[*i])) (*i)++;
}

static int get_ident(char *s, int i)
{
    int len = 0;
    while (isalpha((unsigned char)s[i+len]))
        ++len;
    return len;
}

static int get_value(char *s, int i)
{
    int len = 0;
    while (s[i+len] && !IS_SPACE(s[i+len]) && s[i+len] != '\n' && s[i+len] != '\r')
        ++len;
    return len;
}

static int parse_int_token(const char *s, int len, long min_val, long max_val, long *out)
{
    char buf[64];
    char *end = NULL;
    long val;
    if (len <= 0 || len >= (int)sizeof(buf))
        return 0;
    memcpy(buf, s, len);
    buf[len] = '\0';
    if (buf[0] == '+' || buf[0] == '-') {
        if (!isdigit((unsigned char)buf[1]))
            return 0;
    } else if (!isdigit((unsigned char)buf[0])) {
        return 0;
    }
    errno = 0;
    val = strtol(buf, &end, 0);
    if (errno == ERANGE || end != buf + len)
        return 0;
    if (val < min_val || val > max_val)
        return 0;
    *out = val;
    return 1;
}

static int parse_instruments_map_file(const char *path, struct instr_mapping *map)
{
    int ok;
    int lineno = 0;
    int i;
    char line[1024];
    int defined_set[128/(sizeof(int)*8)];
    FILE *fp = fopen(path, "rt");
    if (!fp) {
        fprintf(stderr, "xm2nes: failed to open `%s' for reading\n", path);
        return 0;
    }
    for (i = 0; i < 128; ++i) {
        map[i].target_instr = -1;
        map[i].transpose = 0;
    }
    memset(defined_set, 0, sizeof(defined_set));
    ok = 1;
    while (ok && fgets(line, 1023, fp) != NULL) {
        int source_instr = -1;
        int target_instr = -1;
        int has_target = 0;
        int transpose = 0;
        int pos = 0;
        ++lineno;
        eat_ws(line, &pos);
        if (!line[pos] || line[pos] == '\n' || line[pos] == '\r' || line[pos] == '#')
            continue; /* Blank line or comment */
        while (line[pos] && (line[pos] != '\n') && (line[pos] != '\r')) {
            int len;
            int attr = -1;
            long lval = 0;
            eat_ws(line, &pos);
            if (!line[pos] || line[pos] == '\n' || line[pos] == '\r')
                break;
            len = get_ident(line, pos);
            if (!len) {
                fprintf(stderr, "%s:%d.%d: attribute name expected\n", path, lineno, pos+1);
                ok = 0;
                break;
            }
            if ((len == 6) && !strncmp(&line[pos], "source", 6)) {
                attr = 0;
            } else if ((len == 6) && !strncmp(&line[pos], "target", 6)) {
                attr = 1;
            } else if ((len == 9) && !strncmp(&line[pos], "transpose", 9)) {
                attr = 2;
            } else {
                fprintf(stderr, "%s:%d.%d: unknown attribute\n", path, lineno, pos+1);
                ok = 0;
                break;
            }
            pos += len;
            eat_ws(line, &pos);
            if (!line[pos] || line[pos] != ':') {
                fprintf(stderr, "%s:%d.%d: : expected\n", path, lineno, pos+1);
                ok = 0;
                break;
            }
            ++pos;
            eat_ws(line, &pos);
            len = get_value(line, pos);
            if (!len) {
                fprintf(stderr, "%s:%d.%d: value expected\n", path, lineno, pos+1);
                ok = 0;
                break;
            }
            switch (attr) {
                case 0: /* source */
                    if (!parse_int_token(&line[pos], len, 1, 128, &lval)) {
                        fprintf(stderr, "%s:%d.%d: invalid source instrument\n", path, lineno, pos+1);
                        ok = 0;
                    } else {
                        source_instr = (int)lval;
                    }
                    break;
                case 1: /* target */
                    if (!parse_int_token(&line[pos], len, 0, 63, &lval)) {
                        fprintf(stderr, "%s:%d.%d: invalid target instrument\n", path, lineno, pos+1);
                        ok = 0;
                    } else {
                        target_instr = (int)lval;
                        has_target = 1;
                    }
                    break;
                case 2: /* transpose */
                    if (!parse_int_token(&line[pos], len, -1000, 1000, &lval)) {
                        fprintf(stderr, "%s:%d.%d: invalid transpose value\n", path, lineno, pos+1);
                        ok = 0;
                    } else {
                        transpose = (int)lval;
                    }
                    break;
            }
            if (!ok)
                break;
            pos += len;
        }
        if (ok) {
            if (source_instr <= 0) {
                fprintf(stderr, "%s:%d: source attribute not specified\n", path, lineno);
                ok = 0;
                break;
            }
            --source_instr; /* make it 0-based */
            if (defined_set[source_instr / (sizeof(int)*8)]
                & (1 << (source_instr & (sizeof(int)*8-1)))) {
                fprintf(stderr, "%s:%d: instrument already mapped\n", path, lineno);
                ok = 0;
                break;
            }
            map[source_instr].target_instr = has_target ? target_instr : source_instr;
            map[source_instr].transpose = transpose;
            defined_set[source_instr / (sizeof(int)*8)] |= 1 << (source_instr & (sizeof(int)*8-1));
        }
    }
    fclose(fp);
    return ok;
}

/**
  Program entrypoint.
*/
int main(int argc, char *argv[])
{
    int verbose = 0;
    const char *input_filename = 0;
    const char *output_filename = 0;
    const char *instruments_map_filename = 0;
    const char *label_prefix = 0;
    struct xm2nes_options options;
    struct instr_mapping instr_map[128];
    {
        unsigned char i;
        for (i = 0; i < 128; ++i) {
            instr_map[i].target_instr = i;
            instr_map[i].transpose = 0;
        }
    }
    options.instr_map = instr_map;
    options.channels = 0x1F;
    options.label_prefix = 0;
    options.input_filename = 0;
    options.program_version = program_version;
    options.order_start_offset = 0;
    options.order_end_offset = -1;
    /* Process arguments. */
    {
        char *p;
        while ((p = *(++argv))) {
            if (!strncmp("--", p, 2)) {
                const char *opt = &p[2];
                if (!strncmp("output=", opt, 7)) {
                    output_filename = &opt[7];
                } else if (!strncmp("channels=", opt, 9)) {
                    const char *p = &opt[9];
                    int bad = 0;
                    options.channels = 0;
                    if (!*p)
                        bad = 1;
                    while (!bad && *p) {
                        if (*p < '0' || *p > '4') {
                            bad = 1;
                            break;
                        }
                        options.channels |= 1 << (*p - '0');
                        ++p;
                        if (*p == ',') {
                            ++p;
                            if (!*p)
                                bad = 1;
                        } else if (*p != '\0') {
                            bad = 1;
                        }
                    }
                    if (bad) {
                        fprintf(stderr, "xm2nes: invalid --channels value\n");
                        return(-1);
                    }
                    options.channels &= 0x1F;
                } else if (!strncmp("instruments-map=", opt, 16)) {
                    instruments_map_filename = &opt[16];
                } else if (!strncmp("label-prefix=", opt, 13)) {
                    label_prefix = &opt[13];
                } else if (!strncmp("order-end=", opt, 10)) {
                    long lval = 0;
                    const char *s = &opt[10];
                    if (!parse_int_token(s, (int)strlen(s), 0, 255, &lval)) {
                        fprintf(stderr, "xm2nes: invalid --order-end value `%s'\n", s);
                        return(-1);
                    }
                    options.order_end_offset = (int)lval;
                } else if (!strncmp("order-start=", opt, 12)) {
                    long lval = 0;
                    const char *s = &opt[12];
                    if (!parse_int_token(s, (int)strlen(s), 0, 255, &lval)) {
                        fprintf(stderr, "xm2nes: invalid --order-start value `%s'\n", s);
                        return(-1);
                    }
                    options.order_start_offset = (int)lval;
                } else if (!strcmp("verbose", opt)) {
                    verbose = 1;
                } else if (!strcmp("help", opt)) {
                    help();
                } else if (!strcmp("usage", opt)) {
                    usage();
                } else if (!strcmp("version", opt)) {
                    version();
                } else {
                    fprintf(stderr, "xm2nes: unrecognized option `%s'\n"
			    "Try `xm2nes --help' or `xm2nes --usage' for more information.\n", p);
                    return(-1);
                }
            } else {
                input_filename = p;
            }
        }
    }

    if (!input_filename) {
        fprintf(stderr, "xm2nes: no filename given\n"
                        "Try `xm2nes --help' or `xm2nes --usage' for more information.\n");
        return(-1);
    }

    if (!options.channels) {
        fprintf(stderr, "xm2nes: --channels argument needs to include at least one channel\n");
        return(-1);
    }

    if (instruments_map_filename) {
        if (!parse_instruments_map_file(instruments_map_filename, instr_map))
            return(-1);
    }

    {
        struct xm xm;
        FILE *out = NULL;
        char *tmp_output_filename = NULL;
        int ret = 0;

        {
            FILE *in;
            in = fopen(input_filename, "rb");
            if (!in) {
                fprintf(stderr, "xm2nes: failed to open `%s' for reading\n", input_filename);
                return(1);
            }
            if (verbose)
                fprintf(stdout, "Reading `%s'...\n", input_filename);
            {
                int xm_ret = xm_read(in, &xm);
                fclose(in);
                if (xm_ret != XM_NO_ERROR) {
                    fprintf(stderr, "xm2nes: failed to read XM file (error %d)\n", xm_ret);
                    return(1);
                }
            }
            if (verbose)
                fprintf(stdout, "OK.\n");
        }

        if (verbose)
            xm_print_header(&xm.header, stdout);

        if (verbose)
            fprintf(stdout, "Converting...\n");

        if (!output_filename) {
            out = stdout;
        } else {
            static const char tmpl_name[] = ".xm2nes.XXXXXX";
            const char *slash = strrchr(output_filename, '/');
            size_t dir_len = slash ? (size_t)(slash - output_filename) + 1 : 0;
            size_t tlen = dir_len + sizeof(tmpl_name);
            int tmp_fd;
            struct stat st;
            mode_t target_mode;
            tmp_output_filename = (char *)malloc(tlen);
            if (!tmp_output_filename) {
                fprintf(stderr, "xm2nes: out of memory\n");
                xm_destroy(&xm);
                return(1);
            }
            if (dir_len > 0)
                memcpy(tmp_output_filename, output_filename, dir_len);
            memcpy(tmp_output_filename + dir_len, tmpl_name, sizeof(tmpl_name));
            tmp_fd = mkstemp(tmp_output_filename);
            if (tmp_fd < 0) {
                fprintf(stderr, "xm2nes: failed to create temporary file for `%s'\n", output_filename);
                free(tmp_output_filename);
                xm_destroy(&xm);
                return(1);
            }
            if (lstat(output_filename, &st) == 0) {
                if (S_ISREG(st.st_mode)) {
                    target_mode = st.st_mode & 0777;
                } else {
                    mode_t mask = umask(0);
                    umask(mask);
                    target_mode = (mode_t)(0666 & ~mask);
                }
            } else if (errno == ENOENT) {
                mode_t mask = umask(0);
                umask(mask);
                target_mode = (mode_t)(0666 & ~mask);
            } else {
                fprintf(stderr, "xm2nes: failed to inspect `%s'\n", output_filename);
                close(tmp_fd);
                remove(tmp_output_filename);
                free(tmp_output_filename);
                xm_destroy(&xm);
                return(1);
            }
            if (fchmod(tmp_fd, target_mode) != 0) {
                fprintf(stderr, "xm2nes: failed to set permissions on temporary file `%s'\n", tmp_output_filename);
                close(tmp_fd);
                remove(tmp_output_filename);
                free(tmp_output_filename);
                xm_destroy(&xm);
                return(1);
            }
            out = fdopen(tmp_fd, "w");
            if (!out) {
                fprintf(stderr, "xm2nes: failed to open temporary file `%s' for writing\n", tmp_output_filename);
                close(tmp_fd);
                remove(tmp_output_filename);
                free(tmp_output_filename);
                xm_destroy(&xm);
                return(1);
            }
        }

        {
            const char *begin;
            char *prefix;
            int len;
            if (label_prefix) {
                begin = label_prefix;
                len = strlen(begin);
            } else {
                /* Use basename of input filename as prefix */
                char *last_dot;
                begin = strrchr(input_filename, '/');
                if (begin)
                    ++begin;
                else
                    begin = input_filename;
                last_dot = strrchr(begin, '.');
                if (!last_dot)
                    len = strlen(begin);
                else
                    len = last_dot - begin;
            }
            prefix = (char *)malloc(len + 2);
            if (!prefix) {
                fprintf(stderr, "xm2nes: out of memory\n");
                ret = -1;
            } else {
                prefix[len] = '_';
                prefix[len+1] = '\0';
                strncpy(prefix, begin, len);
                options.label_prefix = prefix;
                options.input_filename = input_filename;

                ret = convert_xm_to_nes(&xm, &options, out);

                free(prefix);
            }
        }

        if (output_filename) {
            int io_err = ferror(out);
            if (fclose(out) != 0)
                io_err = 1;
            if (ret != 0 || io_err) {
                if (io_err && ret == 0)
                    fprintf(stderr, "xm2nes: failed to write `%s'\n", output_filename);
                remove(tmp_output_filename);
                free(tmp_output_filename);
                xm_destroy(&xm);
                return(1);
            }
            if (rename(tmp_output_filename, output_filename) != 0) {
                fprintf(stderr, "xm2nes: failed to publish `%s'\n", output_filename);
                remove(tmp_output_filename);
                free(tmp_output_filename);
                xm_destroy(&xm);
                return(1);
            }
            free(tmp_output_filename);
        } else {
            int io_err = ferror(out);
            if (fflush(out) != 0)
                io_err = 1;
            if (ret != 0 || io_err) {
                if (io_err && ret == 0)
                    fprintf(stderr, "xm2nes: failed to write output\n");
                xm_destroy(&xm);
                return(1);
            }
        }

        if (verbose)
            fprintf(stdout, "Done.\n");

        xm_destroy(&xm);
    }
    return 0;
}
