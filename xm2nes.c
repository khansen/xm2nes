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

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xm2nes.h"

#define SET_INSTRUMENT_COMMAND_BASE 0xB0
#define SET_SPEED_COMMAND_BASE 0xC0
#define SET_VOLUME_COMMAND_BASE 0xD0
#define SET_EFFECT_COMMAND_BASE 0xE0
#define SET_INSTRUMENT_COMMAND 0xF0
#define RELEASE_COMMAND 0xF1
#define SET_SPEED_COMMAND 0xF2
#define END_ROW_COMMAND 0xF3

#define XM_MAX_NOTE 96
#define XM_KEY_OFF_NOTE 97
#define XM_MAX_INSTRUMENT 128
#define NES_MAX_TONAL_INSTRUMENT 31
#define NES_MAX_DMC_SAMPLE_INDEX 63

static int ensure_capacity(unsigned char **buf, int *cap, int needed)
{
    if (needed <= *cap)
        return 1;
    while (*cap < needed)
        *cap *= 2;
    {
        unsigned char *nb = (unsigned char *)realloc(*buf, *cap);
        if (!nb)
            return 0;
        *buf = nb;
    }
    return 1;
}

/**
  Prints \a size bytes of data defined by \a buf to \a out.
*/
static void print_chunk(FILE *out, const char *label,
                        const unsigned char *buf, int size, int cols)
{
    int i, j, m;
    int pos = 0;
    if (label)
        fprintf(out, "%s:\n", label);
    for (i = 0; i < size / cols; ++i) {
        fprintf(out, ".db ");
        for (j = 0; j < cols-1; ++j)
            fprintf(out, "$%.2X,", buf[pos++]);
        fprintf(out, "$%.2X\n", buf[pos++]);
    }
    m = size % cols;
    if (m > 0) {
        fprintf(out, ".db ");
        for (j = 0; j < m-1; ++j)
            fprintf(out, "$%.2X,", buf[pos++]);
        fprintf(out, "$%.2X\n", buf[pos++]);
    }
}

struct pattern_source {
    const struct xm *xm;
    const char *filename;
    int channel;
    int start, length;
    const unsigned char *indices;
    int index; /* channel-local encoding, before order compression */
};

/* Cell diagnostics identify all original uses, even for a partial
   conversion. Size diagnostics describe only the emitted encoding. */
static void print_location(const char *filename, const struct xm *xm,
                           int pattern, int channel, int row,
                           const struct pattern_source *encoding)
{
    const struct xm_header *h = &xm->header;
    int order, count = 0;
    unsigned char orders[256];
    for (order = 0; order < h->song_length; ++order) {
        if (h->pattern_order_table[order] != pattern)
            continue;
        if (encoding) {
            int pos = order - encoding->start;
            if (pos < 0 || pos >= encoding->length || encoding->indices[pos] != encoding->index)
                continue;
        }
        orders[count++] = order;
    }

    fprintf(stderr, "%s: pattern %d (", filename ? filename : "<input>", pattern);
    fputs(count == 0 ? "unreferenced" : count == 1 ? "order " : "orders ", stderr);
    for (order = 0; order < count; ++order)
        fprintf(stderr, "%s%d", order ? ", " : "", orders[order]);
    fprintf(stderr, "), channel %d", channel);
    if (row >= 0)
        fprintf(stderr, ", row %d", row);
    fputs(": ", stderr);
}

/* Equal channel data may share an encoding. Conversely, a leading volume
   command may split one XM pattern into two. Report each source cell once. */
static void pattern_warning(const struct pattern_source *src, int row,
                            const char *format, ...)
{
    enum { CURRENT = 1, EARLIER = 2 };
    unsigned char seen[256] = {0};
    int pos, pi;
    for (pos = 0; pos < src->length; ++pos) {
        pi = src->xm->header.pattern_order_table[src->start + pos];
        if (src->indices[pos] == src->index)
            seen[pi] |= CURRENT;
        else if (row >= 0 && src->indices[pos] < src->index)
            seen[pi] |= EARLIER;
    }
    for (pi = 0; pi < src->xm->header.pattern_count; ++pi) {
        va_list args;
        if (seen[pi] != CURRENT)
            continue;
        print_location(src->filename, src->xm, pi, src->channel, row, row < 0 ? src : NULL);
        va_start(args, format);
        vfprintf(stderr, format, args);
        va_end(args);
    }
}

static int validate_xm_patterns(const struct xm *xm, const char *input_filename)
{
    const char *fname = input_filename ? input_filename : "<input>";
    int pi;
    for (pi = 0; pi < xm->header.pattern_count; ++pi) {
        const struct xm_pattern *pattern = &xm->patterns[pi];
        int row;
        for (row = 0; row < pattern->row_count; ++row) {
            int chn;
            const struct xm_pattern_slot *row_slots = &pattern->data[row * xm->header.channel_count];
            for (chn = 0; chn < xm->header.channel_count; ++chn) {
                const struct xm_pattern_slot *n = &row_slots[chn];
                if (n->note > XM_KEY_OFF_NOTE) {
                    print_location(fname, xm, pi, chn, row, NULL);
                    fprintf(stderr, "invalid note 0x%.2X (expected 0..97)\n", n->note);
                    return -1;
                }
                if (n->instrument > XM_MAX_INSTRUMENT) {
                    print_location(fname, xm, pi, chn, row, NULL);
                    fprintf(stderr, "invalid instrument %d (expected 0..128)\n", n->instrument);
                    return -1;
                }
            }
        }
    }
    return 0;
}

/**
  Checks if the given \a pattern is empty.
*/
static int is_pattern_empty_for_channel(const struct xm_pattern *pattern,
					int channel_count, int channel)
{
    int row;
    const struct xm_pattern_slot *slot = &pattern->data[channel];
    for (row = 0; row < pattern->row_count; ++row, slot += channel_count) {
        if ((slot->note != 0) || (slot->instrument != 0) || (slot->volume != 0)
            || (slot->effect_type != 0) || (slot->effect_param != 0)) {
            return 0;
        }
    }
    return 1;
}

/**
 Tests if the patterns \a p1 and \a p2 are equal (contain identical data) 
 for the given \a channel.
 */
static int are_patterns_equal_for_channel(
    const struct xm_pattern *p1,
    const struct xm_pattern *p2,
    int channel_count, int channel)
{
    int row;
    const struct xm_pattern_slot *s1;
    const struct xm_pattern_slot *s2;
    if (p1->row_count != p2->row_count)
        return 0;
    s1 = &p1->data[channel];
    s2 = &p2->data[channel];
    for (row = 0; row < p1->row_count; ++row,
        s1 += channel_count, s2 += channel_count) {
        if ((s1->note != s2->note)
            || (s1->instrument != s2->instrument)
            || (s1->volume != s2->volume)
            || (s1->effect_type != s2->effect_type)
            || (s1->effect_param != s2->effect_param)) {
            return 0;
	}
    }
    return 1;
}

/* Speed, panning and ignored commands do not replace a running effect. */
static int replaces_tonal_effect(const struct xm_pattern_slot *n)
{
    if (n->effect_type == 0xE)
        return (n->effect_param >> 4) == 8 || (n->effect_param >> 4) == 0xC;
    return (n->effect_type >= 1 && n->effect_type <= 7) || n->effect_type == 0xA;
}

struct pattern_ref {
    unsigned char index;
    unsigned char preserve_effect;
};

/* Volume resets end explicit effects, not the instrument default.
   A simultaneous speed command can continue a pitch effect.
   A part can start after a different song, with the mixer still live. */
static void pattern_entries(const struct xm *xm, int channel,
                            const unsigned char *orders, int length,
                            unsigned char *preserve)
{
    enum { CLEAR, DEFAULT_EFFECT, PITCH } state = CLEAR;
    int pos;
    for (pos = 0; pos < length; ++pos) {
        const struct xm_pattern *p = &xm->patterns[orders[pos]];
        int row, last_type = 0, instrument = 0, inherited = 1;
        preserve[pos] = 0;
        for (row = 0; row < p->row_count; ++row) {
            const struct xm_pattern_slot *n = &p->data[row * xm->header.channel_count + channel];
            int type = n->effect_type;
            if (last_type && (!type || type == 0xC)) {
                state = CLEAR;
                inherited = 0;
            }
            if (inherited && !n->instrument
                && (type == 0xC || (!n->note && n->volume == 0x50 && !replaces_tonal_effect(n)))) {
                preserve[pos] = state == DEFAULT_EFFECT || (state == PITCH && type == 0xF);
                if (!preserve[pos])
                    state = CLEAR;
                inherited = 0;
            }
            if (n->instrument && instrument != n->instrument) {
                instrument = n->instrument;
                state = DEFAULT_EFFECT;
                inherited = 0;
            }
            if (replaces_tonal_effect(n)) {
                state = type >= 1 && type <= 5 ? PITCH : CLEAR;
                inherited = 0;
            }
            last_type = type == 0xC ? 0 : type;
        }
    }
}

/* Retain XM pattern numbering order. Share equal channel data unless the
   same leading volume command needs two different encodings. */
static int index_patterns(const struct xm *xm, int channel, const unsigned char *orders,
                          int length, struct pattern_ref *refs, unsigned char *table)
{
    unsigned char preserve[256] = {0};
    int i, pos, count = 0;
    if (channel < 4)
        pattern_entries(xm, channel, orders, length, preserve);
    for (i = 0; i < xm->header.pattern_count; ++i) {
        for (pos = 0; pos < length; ++pos) {
            int j;
            if (orders[pos] != i)
                continue;
            for (j = 0; j < count; ++j) {
                if (refs[j].preserve_effect == preserve[pos]
                    && are_patterns_equal_for_channel(&xm->patterns[i], &xm->patterns[refs[j].index],
                                                      xm->header.channel_count, channel))
                    break;
            }
            if (j == count) {
                refs[j].index = i;
                refs[j].preserve_effect = preserve[pos];
                ++count;
            }
            table[pos] = j;
        }
    }
    return count;
}

static void encode_order_table(unsigned char *order_table, int length,
                               int pattern_offset, int *order_table_size)
{
    int i;
    int prev = -1;
    int count = 0;
    int pos = 0;
    /* Loop compression only shortens runs, so writing in place is safe. */
    for (i = 0; i < length; ++i) {
        int j = order_table[i];
        if (count == 0) {
            prev = j;
            ++count;
        } else {
            if (prev == j) {
                ++count;
            } else {
                if (count <= 4) {
                    if (count > 3)
                        order_table[pos++] = prev + pattern_offset;
                    if (count > 2)
                        order_table[pos++] = prev + pattern_offset;
                    if (count > 1)
                        order_table[pos++] = prev + pattern_offset;
                    order_table[pos++] = prev + pattern_offset;
                } else {
                    order_table[pos++] = 0xFB;
                    order_table[pos++] = count;
                    order_table[pos++] = prev + pattern_offset;
                    order_table[pos++] = 0xFC;
                }
                prev = j;
                count = 1;
            }
        }
    }
    if (count != 0) {
        if (count <= 4) {
            if (count > 3)
                order_table[pos++] = prev + pattern_offset;
            if (count > 2)
                order_table[pos++] = prev + pattern_offset;
            if (count > 1)
                order_table[pos++] = prev + pattern_offset;
            order_table[pos++] = prev + pattern_offset;
        } else {
            order_table[pos++] = 0xFB;
            order_table[pos++] = count;
            order_table[pos++] = prev + pattern_offset;
            order_table[pos++] = 0xFC;
        }
    }
    *order_table_size = pos;
}

static int min(int a, int b) { return a < b ? a : b; }

/* XM levels include 64, which would wrap to zero in a four-bit command. */
static unsigned char nes_volume(unsigned char level)
{
    return min(level >> 2, 15);
}

/* Preserve the DMC stream's row boundaries, including blank rows after
   speed changes. Volume commands never select or trigger a sample. */
static unsigned char dmc_row_mask(const struct xm_pattern_slot *slots,
                                  int stride, int count, unsigned char last_type)
{
    unsigned char flags = 0, last_instr = 0xFF, last_param = 0;
    int i;
    for (i = 0; i < count; ++i) {
        const struct xm_pattern_slot *n = &slots[i * stride];
        if ((n->note && n->note != XM_KEY_OFF_NOTE) || (!n->effect_type && last_type))
            flags |= 1 << i;
        if (n->instrument && n->instrument != last_instr) {
            last_instr = n->instrument;
            flags |= 1 << i;
            last_type = last_param = 0;
        }
        if (n->effect_type && (n->effect_type != last_type
            || (n->effect_param && n->effect_param != last_param))) {
            if (n->effect_param)
                last_param = n->effect_param;
            flags |= 1 << i;
        }
        last_type = n->effect_type;
    }
    return flags;
}

/**
  Converts one channel of the given pattern to NES format.
  Returns 0 on success, -1 on validation or allocation error.
*/
static int convert_xm_pattern_to_nes(const struct pattern_source *src,
                                      int pattern_index, int preserve_effect,
                                      const struct instr_mapping *instr_map,
                                      unsigned char **out, int *out_size)
{
    const struct xm_pattern *pattern = &src->xm->patterns[pattern_index];
    int channel_count = src->xm->header.channel_count;
    int channel = src->channel;
    unsigned char lastinstr = 0xFF;
    unsigned char lastefftype = 0x00;
    unsigned char lasteffparam = 0x00;
    enum { INHERITED, OTHER, VOLUME_EFFECT } effect = preserve_effect ? OTHER : INHERITED;
    const struct xm_pattern_slot *slots = &pattern->data[channel];
    const char *fname = src->filename ? src->filename : "<input>";
    int row;
    int sz = 1024;
    unsigned char *data = (unsigned char *)malloc(sz);
    int pos = 0;

    *out = NULL;
    *out_size = 0;
    if (!data) {
        fprintf(stderr, "%s: out of memory converting pattern %d, channel %d\n",
                fname, pattern_index, channel);
        return -1;
    }

    /* Validate all notes and instruments before indexing instr_map. */
    for (row = 0; row < pattern->row_count; ++row) {
        const struct xm_pattern_slot *n = &slots[row * channel_count];
        if (n->note > XM_KEY_OFF_NOTE) {
            print_location(fname, src->xm, pattern_index, channel, row, NULL);
            fprintf(stderr, "invalid note 0x%.2X (expected 0..97)\n", n->note);
            free(data);
            return -1;
        }
        if (n->instrument > XM_MAX_INSTRUMENT) {
            print_location(fname, src->xm, pattern_index, channel, row, NULL);
            fprintf(stderr, "invalid instrument %d (expected 0..128)\n", n->instrument);
            free(data);
            return -1;
        }
    }

    data[pos++] = pattern->row_count;
    /* process channel in 8-row chunks */
    for (row = 0; row < pattern->row_count; row += 8) {
        int i;
        int count = min(8, pattern->row_count - row);
        int flags_pos = pos;
        if (!ensure_capacity(&data, &sz, pos + 1)) {
            free(data);
            return -1;
        }
        data[pos++] = channel == 4
            ? dmc_row_mask(&slots[row * channel_count], channel_count, count, lastefftype)
            : 0;
        for (i = 0; i < count; ++i) {
            const struct xm_pattern_slot *n = &slots[(row+i)*channel_count];
            int row_pos = pos;
            int set_volume = n->volume >= 0x10 && n->volume <= 0x50;
            if (channel == 4 && set_volume)
                pattern_warning(src, row + i, "ignoring DMC volume %02x\n", n->volume);
            if (channel == 4 && !(data[flags_pos] & (1 << i))) {
                lastefftype = n->effect_type;
                continue;
            }
            if (!ensure_capacity(&data, &sz, pos + 16)) {
                free(data);
                return -1;
            }

            switch (channel) {
                case 0:
                case 1:
                case 2:
                case 3:
                if (set_volume) {
                    data[pos++] = SET_VOLUME_COMMAND_BASE | nes_volume(n->volume - 0x10);
                } else if (n->volume) {
                    pattern_warning(src, row + i, "ignoring volume value %02x\n", n->volume);
                }

                /* Patterns can inherit a cut or slide, even after blank rows.
                   Clear it for Cxx or a held full-volume command. Keep legacy
                   lower-volume rows unchanged unless a cut or slide is known. */
                if ((lastefftype && !n->effect_type)
                    || (n->effect_type == 0xC && (lastefftype || effect == INHERITED))
                    || (set_volume && !n->note && (effect == VOLUME_EFFECT
                        || (effect == INHERITED && n->volume == 0x50))
                        && !replaces_tonal_effect(n))) {
                    data[pos++] = SET_EFFECT_COMMAND_BASE;
                    effect = OTHER;
                }

                if (n->instrument && (n->instrument != lastinstr)) {
                    int target = instr_map[n->instrument - 1].target_instr;
                    if (target < 0) {
                        print_location(fname, src->xm, pattern_index, channel, row + i, NULL);
                        fprintf(stderr, "unmapped tonal instrument %d\n", n->instrument);
                        free(data);
                        return -1;
                    }
                    if (target > NES_MAX_TONAL_INSTRUMENT) {
                        print_location(fname, src->xm, pattern_index, channel, row + i, NULL);
                        fprintf(stderr, "tonal instrument %d maps to invalid target %d (expected 0..%d)\n",
                                n->instrument, target, NES_MAX_TONAL_INSTRUMENT);
                        free(data);
                        return -1;
                    }
                    if (target < 0x10) {
                        data[pos++] = SET_INSTRUMENT_COMMAND_BASE | target;
                    } else {
                        data[pos++] = SET_INSTRUMENT_COMMAND;
                        data[pos++] = (unsigned char)target;
                    }
                    lastinstr = n->instrument;
                    /* setting instrument resets effect */
                    lastefftype = 0;
                    lasteffparam = 0;
                    effect = OTHER;
                }

                /* Cxx is absolute, including C00 and repeated values. */
                /* Exy has an absolute argument, independent of slide memory. */
                if (n->effect_type == 0xC || (n->effect_type == 0xE && replaces_tonal_effect(n))
                    || (n->effect_type && (n->effect_type != lastefftype
                    || (n->effect_param && n->effect_param != lasteffparam)))) {
                    switch (n->effect_type) {
                        case 0x1:
                        case 0x2:
                        case 0x3:
                        case 0x4:
                        case 0x5: /* This is actually arpeggio -- see hack in xm.c */
                        case 0x6:
                        case 0x7:
                        case 0xA: {
                            unsigned char tp = n->effect_type;
                            if (tp == 0xA)
                                tp = 6; /* volume slide mapped to 6 */
                            effect = (tp == 6 || tp == 7) ? VOLUME_EFFECT : OTHER;
                            data[pos++] = SET_EFFECT_COMMAND_BASE | tp;
                            if (n->effect_param != 0)
                                lasteffparam = n->effect_param;
                            data[pos++] = lasteffparam;
                            break;
                        }

                        case 0xC:
                        data[pos++] = SET_VOLUME_COMMAND_BASE | nes_volume(n->effect_param);
                        break;

                        case 0xE:
                        switch ((n->effect_param & 0xF0) >> 4) {
                            case 0x8: /* pulse modulation */
                                effect = OTHER;
                                data[pos++] = SET_EFFECT_COMMAND_BASE | 9;
                                data[pos++] = n->effect_param & 0x0F;
                                break;
                            case 0xC: /* note cut */
                                effect = VOLUME_EFFECT;
                                data[pos++] = SET_EFFECT_COMMAND_BASE | 8;
                                data[pos++] = n->effect_param & 0x0F;
                                break;
                            default:
                                pattern_warning(src, row + i, "ignoring effect %x%02x\n",
                                                n->effect_type, n->effect_param);
                                break;
                        }
                        break;

                        case 0xF:
                        if (n->effect_param < 0x10) {
                            data[pos++] = SET_SPEED_COMMAND_BASE | n->effect_param;
                        } else {
                            data[pos++] = SET_SPEED_COMMAND;
                            data[pos++] = n->effect_param;
                        }
                        break;

                        default:
                        pattern_warning(src, row + i, "ignoring effect %x%02x\n",
                                        n->effect_type, n->effect_param);
                        break;
                    }
                }
                lastefftype = n->effect_type == 0xC ? 0 : n->effect_type;

                /* Derive the mask from the commands actually emitted. */
                if (pos == row_pos && !n->note)
                    continue;
                data[flags_pos] |= 1 << i;
                if (n->note != 0) {
                    if (n->note == XM_KEY_OFF_NOTE) {
                        data[pos++] = RELEASE_COMMAND;
                        data[pos++] = END_ROW_COMMAND;
                    } else {
                        int transpose = 0;
                        if (lastinstr != 0xFF && lastinstr >= 1 && lastinstr <= XM_MAX_INSTRUMENT)
                            transpose = instr_map[lastinstr-1].transpose;
                        /* Warn before narrowing, preserving the existing encoding. */
                        long long note = (long long)n->note + transpose;
                        /* Noise maps use the low clamp to select index 0.
                           Larger underflows can wrap to a different index. */
                        int minimum = channel == 3 ? -128 : 0;
                        if (note < minimum || note >= 0x80)
                            pattern_warning(src, row + i, "note overflow (%d %+d)\n",
                                            n->note, transpose);
                        data[pos++] = (unsigned char)note;
                        if (data[pos-1] >= 0x80)
                            data[pos-1] = 0;
                    }
                } else
                    data[pos++] = END_ROW_COMMAND;
                break;

                /* dpcm */
                case 4:
                if (n->effect_type != 0) {
                    switch (n->effect_type) {
                        case 0xF:
                            if (n->effect_param < 0x10) {
                                data[pos++] = SET_SPEED_COMMAND_BASE | n->effect_param;
                            } else {
                                data[pos++] = SET_SPEED_COMMAND;
                                data[pos++] = n->effect_param;
                            }
                            break;
                        default:
                            pattern_warning(src, row + i, "ignoring effect %x%02x\n",
                                            n->effect_type, n->effect_param);
                            ;
                    }
                }
                if (n->note >= 1 && n->note <= XM_MAX_NOTE) {
                    int mapped_index;
                    long dmc_sample_index;
                    if (n->instrument == 0) {
                        print_location(fname, src->xm, pattern_index, channel, row + i, NULL);
                        fprintf(stderr, "DMC note 0x%.2X has no instrument\n", n->note);
                        free(data);
                        return -1;
                    }
                    mapped_index = instr_map[n->instrument - 1].target_instr;
                    if (mapped_index < 0) {
                        print_location(fname, src->xm, pattern_index, channel, row + i, NULL);
                        fprintf(stderr, "unmapped DMC instrument %d\n", n->instrument);
                        free(data);
                        return -1;
                    }
                    if (mapped_index > NES_MAX_DMC_SAMPLE_INDEX) {
                        print_location(fname, src->xm, pattern_index, channel, row + i, NULL);
                        fprintf(stderr, "DMC instrument %d maps to invalid sample index %d (expected 0..%d)\n",
                                n->instrument, mapped_index, NES_MAX_DMC_SAMPLE_INDEX);
                        free(data);
                        return -1;
                    }
                    dmc_sample_index = (long)mapped_index;
                    if (instr_map[n->instrument - 1].transpose != 0) {
                        /* Transpose is used to indicate that this is a "multi-sample" */
                        /* Ideally there should be a separate attribute for that */
                        dmc_sample_index += (long)n->note + (long)instr_map[n->instrument - 1].transpose;
                    }
                    if (dmc_sample_index < 0 || dmc_sample_index > NES_MAX_DMC_SAMPLE_INDEX) {
                        print_location(fname, src->xm, pattern_index, channel, row + i, NULL);
                        fprintf(stderr, "DMC sample index %ld out of range (expected 0..%d)\n",
                                dmc_sample_index, NES_MAX_DMC_SAMPLE_INDEX);
                        free(data);
                        return -1;
                    }
                    data[pos++] = (unsigned char)dmc_sample_index;
                } else {
                    /* Empty note (0) or key-off (97): end row without triggering a DMC sample. */
                    data[pos++] = END_ROW_COMMAND;
                }
                break;
            }
        }
    }

    *out = data;
    *out_size = pos;
    return 0;
}

static void print_pattern_table(int channel_count, int unused_channels,
                                int *unique_pattern_count,
                                const char *label_prefix, FILE *out)
{
    int chn;
    fprintf(out, "%spattern_table:\n", label_prefix);
    for (chn = 0; chn < channel_count; ++chn) {
	int i;
        if (unused_channels & (1 << chn))
            continue;
	for (i = 0; i < unique_pattern_count[chn]; ++i)
	    fprintf(out, ".dw %schn%d_ptn%d\n", label_prefix, chn, i);
    }
}

static void print_song_struct(int channel_count, int unused_channels,
                              int default_tempo, int *order_data_size,
                              unsigned char *order_data, int song_length,
                              const char *label_prefix, FILE *out)
{
    int chn;
    int order_offset = 0;
    fprintf(out, "%ssong:\n", label_prefix);
    for (chn = 0; chn < channel_count; ++chn) {
        if (chn >= 5)
            break;
        if (unused_channels & (1 << chn)) {
            fprintf(out, ".db $FF\n");
        } else {
            fprintf(out, ".db %d,%d\n", order_offset, default_tempo);
            order_offset += order_data_size[chn] + 2;
        }
    }
    fprintf(out, ".dw %sinstrument_table\n", label_prefix);
    fprintf(out, ".dw %spattern_table\n", label_prefix);
    order_offset = 0;
    for (chn = 0; chn < channel_count; ++chn) {
        if (chn >= 5)
            break;
        if (unused_channels & (1 << chn))
            continue;
        print_chunk(out, 0, &order_data[chn * song_length],
                    order_data_size[chn], 16);
        fprintf(out, ".db $FE,%d\n", order_offset); /* loop back to the beginning */
        order_offset += order_data_size[chn] + 2;
    }
}

/**
  Converts the given \a xm to NES format; writes the 6502 assembly
  language representation of the song to \a out.
  Returns 0 on success, -1 on error (writing nothing to \a out on error).
*/
int convert_xm_to_nes(const struct xm *xm,
                      const struct xm2nes_options *options,
                      FILE *out)
{
    const char *fname = (options && options->input_filename) ? options->input_filename : "<input>";
    int chn;
    int unused_channels;
    int *unique_pattern_count = NULL;
    unsigned char ***converted_data = NULL;
    int **converted_size = NULL;
    unsigned char *order_data = NULL;
    int *order_data_size = NULL;
    int song_length;
    int order_start_offset;
    int order_end_offset;
    int status = 0;

    /* Reject malformed XM header counts above the 256-entry XM order/pattern limit. */
    if (xm->header.song_length > 256) {
        fprintf(stderr, "%s: invalid song length %u (expected 0..256)\n",
                fname, (unsigned int)xm->header.song_length);
        return -1;
    }
    if (xm->header.pattern_count > 256) {
        fprintf(stderr, "%s: invalid pattern count %u (expected 0..256)\n",
                fname, (unsigned int)xm->header.pattern_count);
        return -1;
    }

    /* Preflight-validate all pattern cells (including patterns omitted from the order table). */
    if (validate_xm_patterns(xm, options->input_filename) != 0)
        return -1;

    if (xm->header.song_length == 0 || xm->header.channel_count == 0) {
        if (options->input_filename && options->program_version)
            fprintf(out, "; Generated from %s by %s\n", options->input_filename, options->program_version);
        return 0;
    }

    order_end_offset = options->order_end_offset;
    if ((order_end_offset == -1) || (options->order_end_offset >= xm->header.song_length))
        order_end_offset = xm->header.song_length - 1;
    order_start_offset = options->order_start_offset;
    if (order_start_offset < 0)
        order_start_offset = 0;
    else if (order_start_offset > order_end_offset)
        order_start_offset = order_end_offset;
    song_length = order_end_offset - order_start_offset + 1;

    {
        int i;
        for (i = order_start_offset; i <= order_end_offset; ++i) {
            if (xm->header.pattern_order_table[i] >= xm->header.pattern_count) {
                fprintf(stderr, "%s: order %d references out-of-range pattern %d (pattern count %d)\n",
                        fname, i, xm->header.pattern_order_table[i], xm->header.pattern_count);
                return -1;
            }
        }
    }

    unused_channels = 0;
    unique_pattern_count = (int *)calloc(xm->header.channel_count, sizeof(int));
    converted_data = (unsigned char ***)calloc(xm->header.channel_count, sizeof(unsigned char **));
    converted_size = (int **)calloc(xm->header.channel_count, sizeof(int *));
    order_data = (unsigned char *)malloc(xm->header.channel_count * song_length * sizeof(unsigned char));
    order_data_size = (int *)calloc(xm->header.channel_count, sizeof(int));
    if (!unique_pattern_count || !converted_data
        || !converted_size || !order_data || !order_data_size) {
        fprintf(stderr, "%s: out of memory allocating conversion tables\n", fname);
        status = -1;
        goto cleanup;
    }

    /* Index the selected patterns and convert each distinct encoding. */
    for (chn = 0; chn < xm->header.channel_count; ++chn) {
        struct pattern_ref refs[256];
        int i;
        if (!((1 << chn) & options->channels)) {
            unused_channels |= 1 << chn;
            continue;
        }

        unique_pattern_count[chn] = index_patterns(
            xm, chn, xm->header.pattern_order_table + order_start_offset, song_length,
            refs, &order_data[chn * song_length]);

        {
            int j;
            int has_non_empty_pattern = 0;
            for (j = 0; j < unique_pattern_count[chn]; ++j) {
                int pi = refs[j].index;
	        if (!is_pattern_empty_for_channel(&xm->patterns[pi], xm->header.channel_count, chn)) {
                    has_non_empty_pattern = 1;
                    break;
                }
            }
            if (!has_non_empty_pattern) {
                unused_channels |= 1 << chn;
                continue;
            }
        }

        if (chn >= 5) {
            unsigned char seen[256] = {0};
            int j;
            for (j = order_start_offset; j <= order_end_offset; ++j) {
                int pi = xm->header.pattern_order_table[j];
                if (seen[pi])
                    continue;
                seen[pi] = 1;
                if (!is_pattern_empty_for_channel(&xm->patterns[pi], xm->header.channel_count, chn)) {
                    print_location(options->input_filename, xm, pi, chn, -1, NULL);
                    fputs("ignoring channel\n", stderr);
                }
            }
            continue;
        }

        converted_data[chn] = (unsigned char **)calloc(unique_pattern_count[chn], sizeof(unsigned char *));
        converted_size[chn] = (int *)calloc(unique_pattern_count[chn], sizeof(int));
        if (!converted_data[chn] || !converted_size[chn]) {
            fprintf(stderr, "%s: out of memory allocating converted pattern buffers for channel %d\n", fname, chn);
            status = -1;
            goto cleanup;
        }

	for (i = 0; i < unique_pattern_count[chn]; ++i) {
            const struct pattern_source src = {
                xm, options->input_filename, chn, order_start_offset, song_length,
                &order_data[chn * song_length], i
            };
            if (convert_xm_pattern_to_nes(&src, refs[i].index, refs[i].preserve_effect,
                                          options->instr_map, &converted_data[chn][i],
                                          &converted_size[chn][i]) != 0) {
                status = -1;
                goto cleanup;
            }
            if (converted_size[chn][i] >= 256)
                pattern_warning(&src, -1, "encoded pattern size %d bytes (threshold 256)\n",
                                converted_size[chn][i]);
	}
    }

    /* Compress order tables and convert local indexes to global indexes. */
    {
        int pattern_offset = 0, order_bytes = 0;
        for (chn = 0; chn < xm->header.channel_count; ++chn) {
            if (unused_channels & (1 << chn))
                continue;
            encode_order_table(&order_data[chn * song_length], song_length,
                               pattern_offset, &order_data_size[chn]);
            pattern_offset += unique_pattern_count[chn];
            order_bytes += order_data_size[chn] + 2; /* $FE and loop target */
        }
        if (pattern_offset > 0xF0 || order_bytes > 256) {
            fprintf(stderr, "%s: too many patterns or order bytes (%d/240, %d/256)\n",
                    fname, pattern_offset, order_bytes);
            status = -1;
            goto cleanup;
        }
    }

    /* All validation and conversion succeeded; now emit output. */
    if (options->input_filename && options->program_version)
        fprintf(out, "; Generated from %s by %s\n", options->input_filename, options->program_version);

    for (chn = 0; chn < xm->header.channel_count; ++chn) {
        int i;
        if ((unused_channels & (1 << chn)) || chn >= 5)
            continue;
        for (i = 0; i < unique_pattern_count[chn]; ++i) {
            fprintf(out, "%schn%d_ptn%d:\n", options->label_prefix, chn, i);
            print_chunk(out, NULL, converted_data[chn][i], converted_size[chn][i], 16);
        }
    }

    /* Print the pattern pointer table. */
    print_pattern_table(xm->header.channel_count, unused_channels,
                        unique_pattern_count, options->label_prefix, out);

    /* Print song header + order tables. */
    print_song_struct(xm->header.channel_count, unused_channels,
                      xm->header.default_tempo, order_data_size,
                      order_data, song_length,
                      options->label_prefix, out);

cleanup:
    for (chn = 0; chn < xm->header.channel_count; ++chn) {
        if (converted_data && converted_data[chn]) {
            int i;
            int cnt = unique_pattern_count ? unique_pattern_count[chn] : 0;
            for (i = 0; i < cnt; ++i)
                free(converted_data[chn][i]);
            free(converted_data[chn]);
        }
        if (converted_size)
            free(converted_size[chn]);
    }
    free(converted_data);
    free(converted_size);
    free(unique_pattern_count);
    free(order_data);
    free(order_data_size);
    return status;
}
