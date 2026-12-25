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

#include "convert.h"

struct syntax_rules {
    const char *byte, *word, *hex, *comment;
};

static const struct syntax_rules rules[] = {
    [XORCYST] = { ".db", ".dw", "$", ";" },
    [RGBDS]   = { "db", "dw", "$", ";" },
    [WLA_DX]  = { ".db", ".dw", "$", ";" },
    [GNU_AS]  = { ".byte", ".word", "0x", "@" }
};

static void bytes(FILE *out, const struct syntax_rules *s,
                  const unsigned char *data, int length)
{
    for (int i = 0; i < length; ++i) {
        if (i % 16 == 0)
            fprintf(out, "%s ", s->byte);
        fprintf(out, "%s%02X%c", s->hex, data[i], (i + 1) % 16 && i + 1 < length ? ',' : '\n');
    }
}

static void orders(FILE *out, const struct syntax_rules *s, const struct track *track)
{
    bytes(out, s, track->orders, track->length);
    fprintf(out, "%s %sFE,%d\n", s->byte, s->hex, track->offset);
}

static void song_pointers(FILE *out, const struct syntax_rules *s, const char *prefix)
{
    fprintf(out, "%s %sinstrument_table\n", s->word, prefix);
    fprintf(out, "%s %spattern_table\n", s->word, prefix);
}

static void shared_header(FILE *out, const struct syntax_rules *s, const char *prefix,
                          const struct song *song, int gba)
{
    fprintf(out, "%ssong:\n", prefix);
    if (gba)
        song_pointers(out, s, prefix);
    for (int ch = 0; ch < song->slots; ++ch) {
        const struct track *track = &song->tracks[ch];
        if (track->count)
            fprintf(out, "%s %d,%d\n", s->byte, track->offset, song->tempo);
        else
            fprintf(out, "%s %sFF\n", s->byte, s->hex);
    }
    if (!gba)
        song_pointers(out, s, prefix);
    for (int ch = 0; ch < song->slots; ++ch) {
        if (song->tracks[ch].count)
            orders(out, s, &song->tracks[ch]);
    }
}

static void sms_header(FILE *out, const struct syntax_rules *s, const char *prefix,
                       const struct song *song)
{
    for (int ch = 0; ch < song->slots; ++ch) {
        if (song->tracks[ch].count) {
            fprintf(out, "%schn%d_order:\n", prefix, ch);
            orders(out, s, &song->tracks[ch]);
        }
    }
    fprintf(out, "%ssong:\n", prefix);
    fprintf(out, ".db %d ; channel count \n", song->slots);
    fprintf(out, ".db %d ; speed\n", song->tempo);
    for (int ch = 0; ch < song->slots; ++ch) {
        if (song->tracks[ch].count) {
            fprintf(out, ".dw %schn%d_order, %schn%d_pattern_table, %schn%d_instrument_table, 0\n",
                    prefix, ch, prefix, ch, prefix, ch);
        } else {
            fprintf(out, ".dw 0, 0, 0, 0\n");
        }
    }
}

void write_song(const struct song *song, const struct options *options, FILE *out)
{
    const struct syntax_rules *s = &rules[options->syntax];
    const char *prefix = options->label_prefix;
    int sms = options->player == SMS, gba = options->player == GBA;
    fprintf(out, "%s Generated from %s by %s\n", s->comment, options->input_filename,
            options->program_version);
    if (gba) {
        fprintf(out, ".section .rodata\n.global %ssong\n.extern %sinstrument_table\n",
                prefix, prefix);
    }
    for (int ch = 0; ch < song->slots; ++ch) {
        const struct track *track = &song->tracks[ch];
        for (int i = 0; i < track->count; ++i) {
            fprintf(out, "%schn%d_ptn%d:\n", prefix, ch, i);
            bytes(out, s, track->patterns[i].data, track->patterns[i].size);
        }
    }
    if (gba)
        fputs(".align 4\n", out);
    if (!sms)
        fprintf(out, "%spattern_table:\n", prefix);
    for (int ch = 0; ch < song->slots; ++ch) {
        const struct track *track = &song->tracks[ch];
        if (sms && track->count)
            fprintf(out, "%schn%d_pattern_table:\n", prefix, ch);
        for (int i = 0; i < track->count; ++i)
            fprintf(out, "%s %schn%d_ptn%d\n", s->word, prefix, ch, i);
    }
    if (sms)
        sms_header(out, s, prefix, song);
    else
        shared_header(out, s, prefix, song, gba);
}
