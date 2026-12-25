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

#ifndef CONVERT_H
#define CONVERT_H

#include "xm.h"
#include "instrmap.h"

enum player { NES, GB, GG, SMS, GBA };
enum syntax { XORCYST, RGBDS, WLA_DX, GNU_AS };

struct options {
    enum player player;
    enum syntax syntax;
    int tracks;
    unsigned int channels;
    const struct instr_mapping *instr_map;
    const char *label_prefix;
    const char *input_filename;
    const char *program_version;
    int start, end;
};

struct pattern {
    unsigned char *data;
    int size;
};

struct track {
    struct pattern *patterns;
    int count;
    unsigned char orders[256];
    int length, offset;
};

struct song {
    int slots, tempo;
    struct track tracks[XM_MAX_CHANNELS];
};

int run_converter(enum player, int argc, char **argv);
int convert(const struct xm *, const struct options *, FILE *);
void write_song(const struct song *, const struct options *, FILE *);

#endif
