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

#include "pattern.h"
#include <stdlib.h>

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
#define SET_GLOBAL_VOL_COMMAND 0xF7

#define NES_MAX_TONAL_INSTRUMENT 31
#define NES_MAX_DMC_SAMPLE_INDEX 63

/* Speed, panning and ignored commands do not replace a running effect. */
int replaces_tonal_effect(const struct xm_pattern_slot *n)
{
    if (n->effect_type == 0xE)
        return (n->effect_param >> 4) == 8 || (n->effect_param >> 4) == 0xC;
    return (n->effect_type >= 1 && n->effect_type <= 7) || n->effect_type == 0xA;
}

static int min(int a, int b) { return a < b ? a : b; }

/* XM levels include 64, which would wrap to zero in a four-bit command. */
static unsigned char volume(unsigned char level)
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

struct state {
    int instrument, type, param;
    enum { INHERITED, OTHER, VOLUME_EFFECT } effect;
};

static int pan(int value)
{
    if (value < 0x40)
        return PAN_LEFT_COMMAND;
    return value < 0xc0 ? PAN_CENTER_COMMAND : PAN_RIGHT_COMMAND;
}

static void speed(struct pattern *p, int param, enum player player)
{
    if (param < 16) {
        p->data[p->size++] = SET_SPEED_COMMAND_BASE | param;
    } else {
        p->data[p->size++] = SET_SPEED_COMMAND;
        p->data[p->size++] = param + (player != NES);
    }
}

static int dmc_row(const struct pattern_source *src, int index, int row,
                   const struct xm_pattern_slot *n, const struct instr_mapping *map,
                   struct pattern *p)
{
    if (n->effect_type == 0xf)
        speed(p, n->effect_param, NES);
    else if (n->effect_type)
        pattern_warning(src, row, "ignoring effect %x%02x\n", n->effect_type, n->effect_param);

    if (!n->note || n->note == XM_KEY_OFF_NOTE) {
        p->data[p->size++] = END_ROW_COMMAND;
        return 0;
    }
    if (!n->instrument) {
        print_location(src->filename, src->xm, index, src->channel, row, NULL);
        fprintf(stderr, "DMC note 0x%.2X has no instrument\n", n->note);
        return 1;
    }
    const struct instr_mapping *m = &map[n->instrument - 1];
    int sample = m->target_instr;
    if (sample < 0) {
        print_location(src->filename, src->xm, index, src->channel, row, NULL);
        fprintf(stderr, "unmapped DMC instrument %d\n", n->instrument);
        return 1;
    }
    if (sample > NES_MAX_DMC_SAMPLE_INDEX) {
        print_location(src->filename, src->xm, index, src->channel, row, NULL);
        fprintf(stderr, "DMC instrument %d maps to invalid sample index %d (expected 0..63)\n",
                n->instrument, sample);
        return 1;
    }
    /* Nonzero transpose selects a multi-sample instrument. */
    if (m->transpose)
        sample += n->note + m->transpose;
    if (sample < 0 || sample > NES_MAX_DMC_SAMPLE_INDEX) {
        print_location(src->filename, src->xm, index, src->channel, row, NULL);
        fprintf(stderr, "DMC sample index %d out of range (expected 0..63)\n", sample);
        return 1;
    }
    p->data[p->size++] = sample;
    return 0;
}

static void effect_command(const struct pattern_source *src, int row,
                           const struct xm_pattern_slot *n, enum player player,
                           struct state *state, struct pattern *p)
{
    int type = n->effect_type, param = n->effect_param;
    int global_volume = player != NES && player != GBA;
    int absolute = type == 0xc || (type == 0xe && replaces_tonal_effect(n))
        || (type == 8 && player != NES) || (type == 0x10 && global_volume);
    if (!type || (!absolute && type == state->type && (!param || param == state->param)))
        return;

    if ((type >= 1 && type <= 7) || type == 0xa) {
        if (type == 0xa)
            type = 6; /* Volume slide */
        state->effect = type == 6 || type == 7 ? VOLUME_EFFECT : OTHER;
        p->data[p->size++] = SET_EFFECT_COMMAND_BASE | type;
        if (param)
            state->param = param;
        p->data[p->size++] = state->param;
    } else if (type == 8 && player != NES) {
        p->data[p->size++] = pan(param);
    } else if (type == 0xc) {
        p->data[p->size++] = SET_VOLUME_COMMAND_BASE | volume(param);
    } else if (type == 0xe && replaces_tonal_effect(n)) {
        int cut = (param >> 4) == 0xc;
        state->effect = cut ? VOLUME_EFFECT : OTHER;
        p->data[p->size++] = SET_EFFECT_COMMAND_BASE | (cut ? 8 : 9);
        p->data[p->size++] = param & 15;
    } else if (type == 0xf) {
        speed(p, param, player);
    } else if (type == 0x10 && global_volume) {
        p->data[p->size++] = SET_GLOBAL_VOL_COMMAND;
        p->data[p->size++] = volume(param);
    } else {
        pattern_warning(src, row, "ignoring effect %x%02x\n", type, param);
    }
}

static int tonal_row(const struct pattern_source *src, int index, int row,
                     const struct xm_pattern_slot *n, const struct options *options,
                     struct state *state, struct pattern *p)
{
    int start = p->size;
    int set_volume = n->volume >= 0x10 && n->volume <= 0x50;
    int type = n->effect_type;
    int nes = options->player == NES;
    if (set_volume)
        p->data[p->size++] = SET_VOLUME_COMMAND_BASE | volume(n->volume - 0x10);
    else if (!nes && (n->volume >> 4) == 0xc)
        p->data[p->size++] = pan((n->volume & 15) << 4);
    else if (n->volume)
        pattern_warning(src, row, "ignoring volume value %02x\n", n->volume);

    /* A held full-volume row can inherit a cut or slide across patterns. */
    if ((state->type && !type)
        || (type == 0xc && (state->type || state->effect == INHERITED))
        || (set_volume && !n->note && (state->effect == VOLUME_EFFECT
            || (state->effect == INHERITED && n->volume == 0x50))
            && !replaces_tonal_effect(n))) {
        p->data[p->size++] = SET_EFFECT_COMMAND_BASE;
        state->effect = OTHER;
    }

    if (n->instrument && n->instrument != state->instrument) {
        int target = options->instr_map[n->instrument - 1].target_instr;
        if (target < 0) {
            print_location(src->filename, src->xm, index, src->channel, row, NULL);
            fprintf(stderr, "unmapped tonal instrument %d\n", n->instrument);
            return 1;
        }
        if (nes && target > NES_MAX_TONAL_INSTRUMENT) {
            print_location(src->filename, src->xm, index, src->channel, row, NULL);
            fprintf(stderr, "tonal instrument %d maps to invalid target %d (expected 0..31)\n",
                    n->instrument, target);
            return 1;
        }
        if (target < 16) {
            p->data[p->size++] = SET_INSTRUMENT_COMMAND_BASE | target;
        } else {
            p->data[p->size++] = SET_INSTRUMENT_COMMAND;
            p->data[p->size++] = target;
        }
        state->instrument = n->instrument;
        state->type = state->param = 0;
        state->effect = OTHER;
    }

    effect_command(src, row, n, options->player, state, p);
    state->type = type == 0xc ? 0 : type;
    if (p->size == start && !n->note)
        return 0;
    if (!n->note || n->note == XM_KEY_OFF_NOTE) {
        if (n->note)
            p->data[p->size++] = RELEASE_COMMAND;
        p->data[p->size++] = END_ROW_COMMAND;
    } else {
        int transpose = state->instrument ? options->instr_map[state->instrument - 1].transpose : 0;
        int note = n->note + transpose;
        /* Negative NES noise transpositions intentionally select index 0.
           Warn before narrowing while preserving the legacy byte encoding. */
        int minimum = nes && src->channel == 3 ? -128 : 0;
        if (note < minimum || note >= 128)
            pattern_warning(src, row, "note overflow (%d %+d)\n", n->note, transpose);
        p->data[p->size++] = (unsigned char)note >= 128 ? 0 : (unsigned char)note;
    }
    return 0;
}

int encode_pattern(const struct pattern_source *src, int index, int preserve_effect,
                   const struct options *options, struct pattern *p)
{
    const struct xm_pattern *pattern = &src->xm->patterns[index];
    int rows = pattern->row_count;
    int stride = src->xm->header.channel_count;
    const struct xm_pattern_slot *slots = &pattern->data[src->channel];
    int dmc = options->player == NES && src->channel == 4;
    int skipped_type = 0;
    struct state state = { .effect = preserve_effect ? OTHER : INHERITED };

    /* Per row at most volume, effect reset, instrument (2), effect (2),
       and release with end marker (2). One mask byte per eight rows. */
    p->data = malloc(1 + (rows + 7) / 8 + 8 * rows);
    if (!p->data) {
        perror("malloc");
        return 1;
    }
    p->data[p->size++] = rows;
    for (int start = 0; start < rows; start += 8) {
        int count = min(8, rows - start);
        unsigned char *flags = &p->data[p->size++];
        *flags = dmc ? dmc_row_mask(slots + start * stride, stride, count, skipped_type) : 0;
        for (int i = 0; i < count; ++i) {
            int row = start + i;
            const struct xm_pattern_slot *n = &slots[row * stride];
            if (dmc) {
                if (n->volume >= 0x10 && n->volume <= 0x50)
                    pattern_warning(src, row, "ignoring DMC volume %02x\n", n->volume);
                /* The NES mask inherits the last skipped row's effect,
                   even when a later row emitted a speed command. */
                if (!(*flags & (1 << i))) {
                    skipped_type = n->effect_type;
                    continue;
                }
                if (dmc_row(src, index, row, n, options->instr_map, p))
                    return 1;
            } else {
                int before = p->size;
                if (tonal_row(src, index, row, n, options, &state, p))
                    return 1;
                if (p->size != before)
                    *flags |= 1 << i;
            }
        }
    }
    return 0;
}
