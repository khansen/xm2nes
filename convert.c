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

#include "pattern.h"

/* Cell diagnostics identify all original uses, even for a partial
   conversion. Size diagnostics describe only the emitted encoding. */
void print_location(const char *filename, const struct xm *xm,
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
void pattern_warning(const struct pattern_source *src, int row,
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

static int empty(const struct xm_pattern *pattern, int channels, int channel)
{
    for (int row = 0; row < pattern->row_count; ++row) {
        const struct xm_pattern_slot *s = &pattern->data[row * channels + channel];
        if (s->note || s->instrument || s->volume || s->effect_type || s->effect_param)
            return 0;
    }
    return 1;
}

static int equal(const struct xm_pattern *a, const struct xm_pattern *b,
                 int channels, int channel)
{
    if (a == b)
        return 1;
    if (a->row_count != b->row_count)
        return 0;
    for (int row = 0; row < a->row_count; ++row) {
        int pos = row * channels + channel;
        const struct xm_pattern_slot *x = &a->data[pos], *y = &b->data[pos];
        if (x->note != y->note || x->instrument != y->instrument || x->volume != y->volume
            || x->effect_type != y->effect_type || x->effect_param != y->effect_param)
            return 0;
    }
    return 1;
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
                            unsigned char *preserve, int passes)
{
    enum { CLEAR, DEFAULT_EFFECT, PITCH } state = CLEAR;
    for (int i = 0; i < length * passes; ++i) {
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
                          int length, struct pattern_ref *refs, unsigned char *table,
                          enum player player)
{
    unsigned char preserve[256] = {0};
    int i, pos, count = 0;
    /* GB-family players inherit the effect across the loop. NES parts
       can follow another song, so analyze their first entry instead. */
    if (player != NES || channel != 4)
        pattern_entries(xm, channel, orders, length, preserve, player == NES ? 1 : 2);
    for (i = 0; i < xm->header.pattern_count; ++i) {
        for (pos = 0; pos < length; ++pos) {
            int j;
            if (orders[pos] != i)
                continue;
            for (j = 0; j < count; ++j) {
                if (refs[j].preserve_effect == preserve[pos]
                    && equal(&xm->patterns[i], &xm->patterns[refs[j].index],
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

static int build_track(const struct xm *xm, const struct options *options,
                       int ch, struct track *track, int length)
{
    const unsigned char *orders = xm->header.pattern_order_table + options->start;
    if (options->channels && !(options->channels & (1u << ch)))
        return 0;
    int pos = 0;
    while (pos < length && empty(&xm->patterns[orders[pos]], xm->header.channel_count, ch))
        ++pos;
    if (pos == length)
        return 0;
    if (ch >= options->tracks) {
        if (options->player != SMS)
            return 0;
        print_location(options->input_filename, xm, orders[pos], ch, -1, NULL);
        fprintf(stderr, "active channel outside the 13-track SMS player\n");
        return 1;
    }

    struct pattern_ref refs[256];
    track->length = length;
    track->count = index_patterns(xm, ch, orders, length, refs, track->orders,
                                  options->player);
    track->patterns = calloc(track->count, sizeof(*track->patterns));
    if (!track->patterns) {
        perror("calloc");
        return 1;
    }
    for (int i = 0; i < track->count; ++i) {
        const struct pattern_source src = {
            xm, options->input_filename, ch, options->start, length, track->orders, i
        };
        struct pattern *p = &track->patterns[i];
        if (encode_pattern(&src, refs[i].index, refs[i].preserve_effect, options, p))
            return 1;
        if (p->size >= 256)
            pattern_warning(&src, -1, "encoded pattern size %d bytes (threshold 256)\n", p->size);
    }
    return 0;
}

/* Assign shared IDs while compacting in place. NES uses $FB,count,id,$FC
   for long runs. The order stream can only get shorter. */
static void shared_orders(struct track *track, int base, int compress)
{
    int out = 0;
    for (int pos = 0; pos < track->length;) {
        int local = track->orders[pos++];
        int count = 1;
        if (compress) {
            while (pos < track->length && track->orders[pos] == local) {
                ++pos;
                ++count;
            }
        }
        if (count > 4) {
            track->orders[out++] = 0xFB;
            track->orders[out++] = count;
            track->orders[out++] = base + local;
            track->orders[out++] = 0xFC;
        } else {
            while (count--)
                track->orders[out++] = base + local;
        }
    }
    track->length = out;
}

static int layout(struct song *song, const struct options *options)
{
    int patterns = 0, bytes = 0;
    for (int ch = 0; ch < song->slots; ++ch) {
        struct track *track = &song->tracks[ch];
        if (!track->count)
            continue;
        if (options->player == SMS) {
            /* SMS doubles an ID in an eight-bit register, losing bit 7.
               Orders and pattern IDs are both local to this track. */
            if (track->count > 128 || track->length + 2 > 256) {
                fprintf(stderr, "%s: channel %d: too many patterns or order bytes (%d/128, %d/256)\n",
                        options->input_filename, ch, track->count, track->length + 2);
                return 1;
            }
            continue;
        }
        track->offset = bytes;
        if (patterns + track->count <= 240)
            shared_orders(track, patterns, options->player == NES);
        patterns += track->count;
        bytes += track->length + 2; /* $FE and the loop destination */
        if (patterns > 240 || bytes > 256) {
            fprintf(stderr, "%s: too many patterns or order bytes (%d/240, %d/256)\n",
                    options->input_filename, patterns, bytes);
            return 1;
        }
    }
    return 0;
}

int convert(const struct xm *xm, const struct options *options, FILE *out)
{
    const struct xm_header *h = &xm->header;
    const char *name = options->input_filename;
    int end = options->end < 0 ? h->song_length - 1 : options->end;
    if (options->start > end || end >= h->song_length) {
        fprintf(stderr, "%s: invalid XM order range\n", name);
        return 1;
    }
    for (int pos = options->start; pos <= end; ++pos) {
        if (h->pattern_order_table[pos] >= h->pattern_count) {
            fprintf(stderr, "%s: order %d references out-of-range pattern %d (pattern count %d)\n",
                    name, pos, h->pattern_order_table[pos], h->pattern_count);
            return 1;
        }
    }
    if (validate_xm_patterns(xm, name))
        return 1;

    struct song song = {0};
    song.tempo = h->default_tempo + (options->player != NES);
    if (song.tempo > 255) {
        fprintf(stderr, "%s: initial speed exceeds one byte\n", name);
        return 1;
    }
    song.slots = options->tracks;
    if (options->player == SMS && h->channel_count > song.slots)
        song.slots = h->channel_count;
    int status = 1;
    for (int ch = 0; ch < h->channel_count; ++ch) {
        if (build_track(xm, options, ch, &song.tracks[ch], end - options->start + 1))
            goto cleanup;
    }
    if (layout(&song, options))
        goto cleanup;
    write_song(&song, options, out);
    status = 0;
cleanup:
    for (int ch = 0; ch < song.slots; ++ch) {
        struct track *track = &song.tracks[ch];
        if (track->patterns) {
            for (int i = 0; i < track->count; ++i)
                free(track->patterns[i].data);
            free(track->patterns);
        }
    }
    return status;
}
