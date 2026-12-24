/*
    This file is part of xm2gba.

    xm2gba is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    xm2gba is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with xm2gba.  If not, see <http://www.gnu.org/licenses/>.
*/

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xm2gba.h"

#define SET_INSTRUMENT_COMMAND_BASE 0xB0
#define SET_SPEED_COMMAND_BASE 0xC0
#define SET_VOLUME_COMMAND_BASE 0xD0
#define SET_EFFECT_COMMAND_BASE 0xE0
#define SET_INSTRUMENT_COMMAND 0xF0
#define RELEASE_COMMAND 0xF1
#define SET_SPEED_COMMAND 0xF2
#define END_ROW_COMMAND 0xF3
#define PAN_LEFT_COMMAND 0xF4
#define PAN_CENTER_COMMAND 0xF5
#define PAN_RIGHT_COMMAND 0xF6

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
        fprintf(out, ".byte ");
        for (j = 0; j < cols-1; ++j)
            fprintf(out, "0x%.2X,", buf[pos++]);
        fprintf(out, "0x%.2X\n", buf[pos++]);
    }
    m = size % cols;
    if (m > 0) {
        fprintf(out, ".byte ");
        for (j = 0; j < m-1; ++j)
            fprintf(out, "0x%.2X,", buf[pos++]);
        fprintf(out, "0x%.2X\n", buf[pos++]);
    }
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
   Walk twice to account for the loop back to the first order. */
static void pattern_entries(const struct xm *xm, int channel,
                            const unsigned char *orders, int length,
                            unsigned char *preserve)
{
    enum { CLEAR, DEFAULT_EFFECT, PITCH } state = CLEAR;
    int i;
    for (i = 0; i < length * 2; ++i) {
        int pos = i % length;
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

static int min(int a, int b) { return a < b ? a : b; }

/* XM levels include 64, which would wrap to zero in a four-bit command. */
static unsigned char gba_volume(unsigned char level)
{
    return min(level >> 2, 15);
}

static unsigned char volume_column_command(unsigned char value)
{
    if (value >= 0x10 && value <= 0x50)
        return SET_VOLUME_COMMAND_BASE | gba_volume(value - 0x10);
    if (value >= 0xc0 && value < 0xd0) {
        if (value < 0xc4)
            return PAN_LEFT_COMMAND;
        if (value < 0xcc)
            return PAN_CENTER_COMMAND;
        return PAN_RIGHT_COMMAND;
    }
    return 0;
}

static int should_emit_effect(const struct xm_pattern_slot *n,
                              unsigned char last_type, unsigned char last_param)
{
    /* Exy has an absolute argument, independent of slide memory. */
    if (n->effect_type == 0xE && replaces_tonal_effect(n))
        return 1;
    /* Panning and channel volume take absolute values, including zero. */
    if (n->effect_type == 0x8 || n->effect_type == 0xC)
        return 1;
    return n->effect_type != 0 && (n->effect_type != last_type
        || (n->effect_param != 0 && n->effect_param != last_param));
}

/**
  Converts one channel of the given pattern to Game Boy format.
*/
static void convert_xm_pattern_to_gba(const struct pattern_source *src,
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
    int row;
    /* Row count, one flag byte per group, then at most 1 volume, 2 instrument,
       2 effect and 2 note/release bytes per row. */
    int sz = 1 + (pattern->row_count + 7) / 8 + 7 * pattern->row_count;
    unsigned char *data = (unsigned char *)malloc(sz);
    int pos = 0;
    data[pos++] = pattern->row_count;
    /* process channel in 8-row chunks */
    for (row = 0; row < pattern->row_count; row += 8) {
        int i;
        int count = min(8, pattern->row_count - row);
        /* Fill the row mask from the commands actually emitted. */
        int flags_pos = pos++;
        data[flags_pos] = 0;
        for (i = 0; i < count; ++i) {
            const struct xm_pattern_slot *n = &slots[(row+i)*channel_count];
            unsigned char volume = volume_column_command(n->volume);
            int held_volume = !n->note && (volume & 0xF0) == SET_VOLUME_COMMAND_BASE;
            int row_pos = pos;

            switch (channel) {
                case 0:
                case 1:
                case 2:
                case 3:
                if (volume) {
                    data[pos++] = volume;
                } else if (n->volume != 0) {
                    pattern_warning(src, row + i, "ignoring volume value %02x\n", n->volume);
                }

                /* Patterns can inherit a cut or slide, even after blank rows.
                   Clear it for Cxx or a held full-volume command. Keep legacy
                   lower-volume rows unchanged unless a cut or slide is known. */
                if ((lastefftype && !n->effect_type)
                    || (n->effect_type == 0xC && (lastefftype || effect == INHERITED))
                    || (held_volume && (effect == VOLUME_EFFECT
                        || (effect == INHERITED && n->volume == 0x50))
                        && !replaces_tonal_effect(n))) {
                    data[pos++] = SET_EFFECT_COMMAND_BASE;
                    effect = OTHER;
                }

                if (n->instrument && (n->instrument != lastinstr)) {
                    if (instr_map[n->instrument - 1].target_instr < 0x10) {
                        data[pos++] = SET_INSTRUMENT_COMMAND_BASE | instr_map[n->instrument - 1].target_instr;
                    } else {
                        data[pos++] = SET_INSTRUMENT_COMMAND;
                        data[pos++] = instr_map[n->instrument - 1].target_instr;
                    }
                    lastinstr = n->instrument;
                    /* setting instrument resets effect */
                    lastefftype = 0;
                    lasteffparam = 0;
                    effect = OTHER;
                }

                if (should_emit_effect(n, lastefftype, lasteffparam)) {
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

                        case 0x8:
                        if (n->effect_param < 0x40)
                            data[pos++] = PAN_LEFT_COMMAND;
                        else if (n->effect_param < 0xC0)
                            data[pos++] = PAN_CENTER_COMMAND;
                        else
                            data[pos++] = PAN_RIGHT_COMMAND;
                        break;

                        case 0xC:
                        data[pos++] = SET_VOLUME_COMMAND_BASE | gba_volume(n->effect_param);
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
                            data[pos++] = n->effect_param + 1;
                        }
                        break;

                        default:
                        pattern_warning(src, row + i, "ignoring effect %x%02x\n",
                                        n->effect_type, n->effect_param);
                        break;
                    }
                }
                /* Cxx leaves no ongoing effect to clear on the next row. */
                lastefftype = n->effect_type == 0xC ? 0 : n->effect_type;

                if (pos == row_pos && !n->note)
                    continue;
                data[flags_pos] |= 1 << i;

                if (n->note != 0) {
                    if (n->note == 0x61) {
                        data[pos++] = RELEASE_COMMAND;
                        data[pos++] = END_ROW_COMMAND;
                    } else {
                        int transpose = 0;
                        if (lastinstr != 0xFF)
                            transpose = instr_map[lastinstr-1].transpose;
                        /* Warn before narrowing, preserving the existing encoding. */
                        long long note = (long long)n->note + transpose;
                        if (note < 0 || note >= 0x80)
                            pattern_warning(src, row + i, "note overflow (%d %+d)\n",
                                            n->note, transpose);
                        data[pos++] = (unsigned char)note;
                        if (data[pos-1] >= 0x80)
                            data[pos-1] = 0;
                    }
                } else
                    data[pos++] = END_ROW_COMMAND;
                break;
            }
        }
    }

    *out = data;
    *out_size = pos;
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
	    fprintf(out, ".word %schn%d_ptn%d\n", label_prefix, chn, i);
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
    fprintf(out, ".word %sinstrument_table\n", label_prefix);
    fprintf(out, ".word %spattern_table\n", label_prefix);
    for (chn = 0; chn < channel_count; ++chn) {
        if (chn >= 4)
            break;
        if (unused_channels & (1 << chn)) {
            fprintf(out, ".byte 0xFF\n");
        } else {
            fprintf(out, ".byte %d,%d\n", order_offset, default_tempo);
            order_offset += order_data_size[chn] + 2;
        }
    }
    order_offset = 0;
    for (chn = 0; chn < channel_count; ++chn) {
        if (chn >= 4)
            break;
        if (unused_channels & (1 << chn))
            continue;
        print_chunk(out, 0, &order_data[chn * song_length],
                    order_data_size[chn], 16);
        fprintf(out, ".byte 0xFE,%d\n", order_offset); /* loop back to the beginning */
        order_offset += order_data_size[chn] + 2;
    }
}

/**
  Converts the given \a xm to Game Boy format; writes the assembly
  language representation of the song to \a out.
*/
int convert_xm_to_gba(const struct xm *xm,
                       const struct xm2gba_options *options,
                       FILE *out)
{
    int chn;
    int unused_channels;
    int pattern_count = 0, order_bytes = 0, status = 0;
    struct pattern_ref (*entries)[256];
    int *unique_pattern_count;
    unsigned char *order_data;
    int *order_data_size;
    int song_length;
    int order_start_offset;
    const char *fname = options->input_filename ? options->input_filename : "<input>";
    int order_end_offset;
    if (xm->header.song_length == 0)
        return 0;

    order_end_offset = options->order_end_offset;
    if ((order_end_offset == -1) || (options->order_end_offset >= xm->header.song_length))
        order_end_offset = xm->header.song_length - 1;
    order_start_offset = options->order_start_offset;
    if (order_start_offset < 0)
        order_start_offset = 0;
    else if (order_start_offset > order_end_offset)
        order_start_offset = order_end_offset;
    song_length = order_end_offset - order_start_offset + 1;

    if (xm->header.song_length > 256 || xm->header.pattern_count > 256
        || order_start_offset < 0 || song_length < 1) {
        fprintf(stderr, "%s: invalid XM order range\n", fname);
        return -1;
    }
    for (chn = order_start_offset; chn <= order_end_offset; ++chn) {
        if (xm->header.pattern_order_table[chn] >= xm->header.pattern_count) {
            fprintf(stderr, "%s: invalid pattern at order %d (pattern %d)\n",
                    fname, chn, xm->header.pattern_order_table[chn]);
            return -1;
        }
    }

    unused_channels = 0;
    unique_pattern_count = (int *)malloc(xm->header.channel_count * sizeof(int));
    order_data = (unsigned char *)malloc(xm->header.channel_count * song_length * sizeof(unsigned char));
    order_data_size = (int *)malloc(xm->header.channel_count * sizeof(int));

    entries = calloc(xm->header.channel_count, sizeof(*entries));
    if (!entries || !order_data || !order_data_size || !unique_pattern_count) {
        fprintf(stderr, "out of memory\n");
        status = -1;
        goto cleanup;
    }

    /* Check every channel before emitting any data. */
    for (chn = 0; chn < xm->header.channel_count; ++chn) {
        struct pattern_ref *refs = entries[chn];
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

        if (chn >= 4) {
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

        /* The player reserves $F0 and above and has byte-sized offsets. */
        pattern_count += unique_pattern_count[chn];
        order_bytes += song_length + 2; /* $FE and loop target */
        if (pattern_count > 0xF0 || order_bytes > 256) {
            fprintf(stderr, "%s: too many patterns or order bytes (%d/240, %d/256)\n",
                    fname, pattern_count, order_bytes);
            status = -1;
            goto cleanup;
        }
    }

    fprintf(out, ".section .rodata\n");
    fprintf(out, ".global %ssong\n", options->label_prefix);
    fprintf(out, ".extern %sinstrument_table\n", options->label_prefix);

    for (chn = 0; chn < xm->header.channel_count; ++chn) {
        const struct pattern_ref *refs = entries[chn];
        int i;
        if (unused_channels & (1 << chn))
            continue;

        for (i = 0; i < unique_pattern_count[chn]; ++i) {
            unsigned char *data;
            int data_size;
            char label[256];
            const struct pattern_source src = {
                xm, options->input_filename, chn, order_start_offset, song_length,
                &order_data[chn * song_length], i
            };
            convert_xm_pattern_to_gba(&src, refs[i].index, refs[i].preserve_effect,
                                     options->instr_map, &data, &data_size);
            if (data_size >= 256)
                pattern_warning(&src, -1, "encoded pattern size %d bytes (threshold 256)\n",
                                data_size);
            sprintf(label, "%schn%d_ptn%d", options->label_prefix, chn, i);
            print_chunk(out, label, data, data_size, 16);
            free(data);
        }
    }

    /* Convert the channel-local order indexes to global pattern indexes. */
    {
        int pattern_offset = 0;
        for (chn = 0; chn < xm->header.channel_count; ++chn) {
            int i;
            if (unused_channels & (1 << chn))
                continue;
            for (i = 0; i < song_length; ++i)
                order_data[chn * song_length + i] += pattern_offset;
            order_data_size[chn] = song_length;
            pattern_offset += unique_pattern_count[chn];
        }
    }

    /* Print the pattern pointer table. */
    fprintf(out, ".align 4\n");
    print_pattern_table(xm->header.channel_count, unused_channels,
                        unique_pattern_count, options->label_prefix, out);

    /* Print song header + order tables. */
    print_song_struct(xm->header.channel_count, unused_channels,
                      xm->header.default_tempo + 1, order_data_size,
                      order_data, song_length,
                      options->label_prefix, out);

cleanup:
    free(entries);
    free(unique_pattern_count);
    free(order_data);
    free(order_data_size);
    return status;
}
