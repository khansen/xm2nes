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

/**
  Finds the patterns that are actually used, according to the
  pattern order table.
 */
static int find_used_patterns(int song_length, const unsigned char *order_table,
                              int **used_set)
{
    int i;
    int bits_in_int = sizeof(int) * 8;
    int max_patterns = song_length > 256 ? song_length : 256;
    int set_size_in_bytes = ((max_patterns + bits_in_int-1) / bits_in_int) * sizeof(int);
    *used_set = (int *)malloc(set_size_in_bytes);
    if (!*used_set)
        return -1;
    memset(*used_set, 0, set_size_in_bytes);
    for (i = 0; i < song_length; ++i) {
        int j = order_table[i];
        (*used_set)[j / bits_in_int] |= 1 << (j & (bits_in_int-1));
    }
    return 0;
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
                    fprintf(stderr, "%s: pattern %d, row %d, channel %d: invalid note 0x%.2X (expected 0..97)\n",
                            fname, pi, row, chn, n->note);
                    return -1;
                }
                if (n->instrument > XM_MAX_INSTRUMENT) {
                    fprintf(stderr, "%s: pattern %d, row %d, channel %d: invalid instrument %d (expected 0..128)\n",
                            fname, pi, row, chn, n->instrument);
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

/**
  Finds unique patterns in the given \a xm for the given
  \a channel. Stores the indexes of the unique patterns
  in \a unique_pattern_indexes and the count in
  \a unique_pattern_count.
*/
static void find_unique_patterns_for_channel(
    const struct xm *xm, int channel,
    int *used_patterns_set,
    unsigned char *unique_pattern_indexes,
    int *unique_pattern_count)
{
    int i;
    int bits_in_int = sizeof(int) * 8;
    *unique_pattern_count = 0;
    for (i = 0; i < xm->header.pattern_count; ++i) {
        const struct xm_pattern *pattern;
        int j;
        if (!(used_patterns_set[i / bits_in_int] & (1 << (i & (bits_in_int-1)))))
            continue; /* Whole pattern is unused */
        pattern = &xm->patterns[i];
        for (j = 0; j < *unique_pattern_count; ++j) {
            int k = unique_pattern_indexes[j];
            const struct xm_pattern *other = &xm->patterns[k];
            if (are_patterns_equal_for_channel(pattern, other, xm->header.channel_count, channel)) {
                break;
            }
        }
        if (j == *unique_pattern_count)
            unique_pattern_indexes[(*unique_pattern_count)++] = i;
    }
}

/**
  Calculates the order table of the given \a xm for the given
  \a channel, based on \a unique_pattern_indexes and
  \a unique_pattern_count. Stores the result in \a order_table.
*/
static void calculate_order_table_for_channel(
    const struct xm *xm, int channel,
    int order_start_offset, int order_end_offset,
    unsigned char *unique_pattern_indexes,
    int unique_pattern_count, int pattern_offset,
    unsigned char *order_table, int *order_table_size)
{
    int i;
    int prev = -1;
    int count = 0;
    int pos = 0;
    for (i = order_start_offset; i <= order_end_offset; ++i) {
        int j;
        int k = xm->header.pattern_order_table[i];
        const struct xm_pattern *pattern = &xm->patterns[k];
        for (j = 0; j < unique_pattern_count; ++j) {
            const struct xm_pattern *other = &xm->patterns[unique_pattern_indexes[j]];
            if (are_patterns_equal_for_channel(pattern, other, xm->header.channel_count, channel))
                break;
        }
        assert(j != unique_pattern_count);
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

/* Speed and unsupported commands leave the player's current effect running. */
static int replaces_tonal_effect(const struct xm_pattern_slot *n)
{
    if (n->effect_type == 0xE)
        return (n->effect_param >> 4) == 8 || (n->effect_param >> 4) == 0xC;
    return (n->effect_type >= 1 && n->effect_type <= 7) || n->effect_type == 0xA;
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
        if (n->volume >= 0x10 && n->volume <= 0x50)
            fprintf(stderr, "volume channel bytes are ignored for channel 4 (DMC)\n");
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
  Converts the \a channel of the given \a pattern to NES format.
  Returns 0 on success, -1 on validation or allocation error.
*/
static int convert_xm_pattern_to_nes(const struct xm_pattern *pattern, int channel_count,
				     int pattern_index, int channel,
				     const char *input_filename,
				     const struct instr_mapping *instr_map,
                                     unsigned char **out, int *out_size)
{
    unsigned char lastinstr = 0xFF;
    unsigned char lastefftype = 0x00;
    unsigned char lasteffparam = 0x00;
    enum { INHERITED, OTHER, VOLUME_EFFECT } effect = INHERITED;
    const struct xm_pattern_slot *slots = &pattern->data[channel];
    const char *fname = input_filename ? input_filename : "<input>";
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
            fprintf(stderr, "%s: pattern %d, row %d, channel %d: invalid note 0x%.2X (expected 0..97)\n",
                    fname, pattern_index, row, channel, n->note);
            free(data);
            return -1;
        }
        if (n->instrument > XM_MAX_INSTRUMENT) {
            fprintf(stderr, "%s: pattern %d, row %d, channel %d: invalid instrument %d (expected 0..128)\n",
                    fname, pattern_index, row, channel, n->instrument);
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
                    fprintf(stderr, "ignoring volume value %2x in channel %d, row %d\n",
                        n->volume, channel, row+i);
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
                        fprintf(stderr, "%s: pattern %d, row %d, channel %d: unmapped tonal instrument %d\n",
                                fname, pattern_index, row + i, channel, n->instrument);
                        free(data);
                        return -1;
                    }
                    if (target > NES_MAX_TONAL_INSTRUMENT) {
                        fprintf(stderr, "%s: pattern %d, row %d, channel %d: tonal instrument %d maps to invalid target %d (expected 0..%d)\n",
                                fname, pattern_index, row + i, channel, n->instrument,
                                target, NES_MAX_TONAL_INSTRUMENT);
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
                if (n->effect_type == 0xC || (n->effect_type && (n->effect_type != lastefftype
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
                            effect = tp == 6 ? VOLUME_EFFECT : OTHER;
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
                                fprintf(stderr, "ignoring effect %x%.2x in channel %d, row %d\n",
                                        n->effect_type, n->effect_param, channel, row+i);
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
                        fprintf(stderr, "ignoring effect %x%.2x in channel %d, row %d\n",
                            n->effect_type, n->effect_param, channel, row+i);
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
                        data[pos++] = n->note + transpose;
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
                            fprintf(stderr, "ignoring effect %x%.2x in channel %d, row %d\n",
                                    n->effect_type, n->effect_param, channel, row+i);
                            ;
                    }
                }
                if (n->note >= 1 && n->note <= XM_MAX_NOTE) {
                    int mapped_index;
                    long dmc_sample_index;
                    if (n->instrument == 0) {
                        fprintf(stderr, "%s: pattern %d, row %d, channel %d: DMC note 0x%.2X has no instrument\n",
                                fname, pattern_index, row + i, channel, n->note);
                        free(data);
                        return -1;
                    }
                    mapped_index = instr_map[n->instrument - 1].target_instr;
                    if (mapped_index < 0) {
                        fprintf(stderr, "%s: pattern %d, row %d, channel %d: unmapped DMC instrument %d\n",
                                fname, pattern_index, row + i, channel, n->instrument);
                        free(data);
                        return -1;
                    }
                    if (mapped_index > NES_MAX_DMC_SAMPLE_INDEX) {
                        fprintf(stderr, "%s: pattern %d, row %d, channel %d: DMC instrument %d maps to invalid sample index %d (expected 0..%d)\n",
                                fname, pattern_index, row + i, channel, n->instrument,
                                mapped_index, NES_MAX_DMC_SAMPLE_INDEX);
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
                        fprintf(stderr, "%s: pattern %d, row %d, channel %d: DMC sample index %ld out of range (expected 0..%d)\n",
                                fname, pattern_index, row + i, channel,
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
    int *used_patterns_set = NULL;
    unsigned char **unique_pattern_indexes = NULL;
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
    unique_pattern_indexes = (unsigned char **)calloc(xm->header.channel_count, sizeof(unsigned char *));
    unique_pattern_count = (int *)calloc(xm->header.channel_count, sizeof(int));
    converted_data = (unsigned char ***)calloc(xm->header.channel_count, sizeof(unsigned char **));
    converted_size = (int **)calloc(xm->header.channel_count, sizeof(int *));
    order_data = (unsigned char *)malloc(xm->header.channel_count * song_length * sizeof(unsigned char));
    order_data_size = (int *)calloc(xm->header.channel_count, sizeof(int));
    if (!unique_pattern_indexes || !unique_pattern_count || !converted_data
        || !converted_size || !order_data || !order_data_size) {
        fprintf(stderr, "%s: out of memory allocating conversion tables\n", fname);
        status = -1;
        goto cleanup;
    }

    /* Step 1. Find the patterns that are actually used. */
    if (find_used_patterns(song_length, xm->header.pattern_order_table + order_start_offset, &used_patterns_set) != 0) {
        fprintf(stderr, "%s: out of memory allocating used pattern set\n", fname);
        status = -1;
        goto cleanup;
    }

    /* Step 2. Find and convert all unique patterns into memory before writing output. */
    for (chn = 0; chn < xm->header.channel_count; ++chn) {
	int i;
        if (!((1 << chn) & options->channels)) {
            unused_channels |= 1 << chn;
            continue;
        }

	unique_pattern_indexes[chn] = (unsigned char *)malloc(xm->header.pattern_count * sizeof(unsigned char));
        if (!unique_pattern_indexes[chn]) {
            fprintf(stderr, "%s: out of memory allocating pattern index table for channel %d\n", fname, chn);
            status = -1;
            goto cleanup;
        }
	find_unique_patterns_for_channel(xm, chn, used_patterns_set,
                                         unique_pattern_indexes[chn], &unique_pattern_count[chn]);

        {
            int j;
            int has_non_empty_pattern = 0;
            for (j = 0; j < unique_pattern_count[chn]; ++j) {
                int pi = unique_pattern_indexes[chn][j];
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
            int j;
           fprintf(stderr, "ignoring contents of channel %d; patterns \n", chn);
            for (j = 0; j < unique_pattern_count[chn]; ++j) {
                int pi = unique_pattern_indexes[chn][j];
	        if (!is_pattern_empty_for_channel(&xm->patterns[pi], xm->header.channel_count, chn))
                    fprintf(stderr, " %d", pi);
            }
            fprintf(stderr, "\n");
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
            int pi = unique_pattern_indexes[chn][i];
	    if (convert_xm_pattern_to_nes(&xm->patterns[pi], xm->header.channel_count,
                                          pi, chn, options->input_filename,
                                          options->instr_map,
                                          &converted_data[chn][i],
                                          &converted_size[chn][i]) != 0) {
                status = -1;
                goto cleanup;
            }
	    if (converted_size[chn][i] >= 256) {
                fprintf(stderr, "pattern %d, channel %d exceeds 256 bytes in size (%d)\n",
                        pi, chn, converted_size[chn][i]);
            }
	}
    }

    /* Step 3. Create order tables. */
    {
	int pattern_offset = 0;
        for (chn = 0; chn < xm->header.channel_count; ++chn) {
            if (unused_channels & (1 << chn))
                continue;
            calculate_order_table_for_channel(xm, chn, order_start_offset,
                                              order_end_offset,
                                              unique_pattern_indexes[chn],
                                              unique_pattern_count[chn], pattern_offset,
                                              &order_data[chn * song_length],
                                              &order_data_size[chn]);
	    pattern_offset += unique_pattern_count[chn];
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

    /* Step 4. Print the pattern pointer table. */
    print_pattern_table(xm->header.channel_count, unused_channels,
                        unique_pattern_count, options->label_prefix, out);

    /* Step 5. Print song header + order tables. */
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
        if (unique_pattern_indexes)
            free(unique_pattern_indexes[chn]);
    }
    free(converted_data);
    free(converted_size);
    free(unique_pattern_indexes);
    free(unique_pattern_count);
    free(order_data);
    free(order_data_size);
    free(used_patterns_set);
    return status;
}
