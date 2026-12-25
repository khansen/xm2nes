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

#ifndef PATTERN_H
#define PATTERN_H

#include "convert.h"

#define XM_KEY_OFF_NOTE 97
#define XM_MAX_INSTRUMENT 128

struct pattern_source {
    const struct xm *xm;
    const char *filename;
    int channel;
    int start, length;
    const unsigned char *indices;
    int index; /* channel-local encoding, before order compression */
};

void print_location(const char *, const struct xm *, int pattern, int channel,
                    int row, const struct pattern_source *);
void pattern_warning(const struct pattern_source *, int row, const char *, ...);
int replaces_tonal_effect(const struct xm_pattern_slot *);
int encode_pattern(const struct pattern_source *, int pattern, int preserve_effect,
                   const struct options *, struct pattern *);

#endif
