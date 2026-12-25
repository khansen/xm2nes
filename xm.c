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

#include "xm.h"
#include <stdlib.h>
#include <string.h>

static unsigned int le16(const unsigned char *p)
{
    return p[0] | (p[1] << 8);
}

static unsigned int le32(const unsigned char *p)
{
    return le16(p) | (le16(p + 2) << 16);
}

static int read_header(FILE *fp, struct xm_header *h)
{
    unsigned char data[336];
    if (fread(data, 1, sizeof(data), fp) != sizeof(data))
        return XM_PREMATURE_END_OF_FILE_ERROR;
    if (memcmp(data, "Extended Module: ", 17) || data[37] != 0x1a)
        return XM_FORMAT_ERROR;
    memcpy(h->module_name, data + 17, 20);
    memcpy(h->tracker_name, data + 38, 20);
    h->version = le16(data + 58);
    if (h->version < 0x0104)
        return XM_VERSION_ERROR;
    if (le32(data + 60) != 276)
        return XM_HEADER_SIZE_ERROR;
    h->song_length = le16(data + 64);
    h->restart_position = le16(data + 66);
    h->channel_count = le16(data + 68);
    h->pattern_count = le16(data + 70);
    h->instrument_count = le16(data + 72);
    h->flags = le16(data + 74);
    h->default_tempo = le16(data + 76);
    h->default_bpm = le16(data + 78);
    if (!h->song_length || h->song_length > 256 || h->pattern_count > 256
        || !h->channel_count || h->channel_count > XM_MAX_CHANNELS
        || h->instrument_count > 128 || !h->default_tempo || h->default_tempo > 255)
        return XM_FORMAT_ERROR;
    memcpy(h->pattern_order_table, data + 80, 256);
    return XM_NO_ERROR;
}

static int read_pattern(FILE *fp, int channels, struct xm_pattern *pattern)
{
    unsigned char header[9];
    if (fread(header, 1, sizeof(header), fp) != sizeof(header))
        return XM_PREMATURE_END_OF_FILE_ERROR;
    pattern->row_count = le16(header + 5);
    if (le32(header) != sizeof(header) || header[4] != 0
        || !pattern->row_count || pattern->row_count > 256)
        return XM_FORMAT_ERROR;

    int cells = channels * pattern->row_count;
    pattern->data = calloc(cells, sizeof(*pattern->data));
    if (!pattern->data)
        return XM_MEMORY_ERROR;
    int left = le16(header + 7);
    if (!left)
        return XM_NO_ERROR; /* An empty pattern has no packed cells. */

    for (int i = 0; i < cells; ++i) {
        if (!left--)
            return XM_FORMAT_ERROR;
        int flags = fgetc(fp);
        if (flags == EOF)
            return XM_PREMATURE_END_OF_FILE_ERROR;
        struct xm_pattern_slot *slot = &pattern->data[i];
        if (!(flags & 0x80)) {
            slot->note = flags;
            flags = 0x1e; /* Unpacked, with four more bytes to read. */
        }
        unsigned char *fields[] = { &slot->note, &slot->instrument, &slot->volume,
                                    &slot->effect_type, &slot->effect_param };
        for (int field = 0; field < 5; ++field) {
            if (flags & (1 << field)) {
                if (!left--)
                    return XM_FORMAT_ERROR;
                int value = fgetc(fp);
                if (value == EOF)
                    return XM_PREMATURE_END_OF_FILE_ERROR;
                *fields[field] = value;
            }
        }
        if (slot->effect_type == 0 && slot->effect_param)
            slot->effect_type = 5; /* Player arpeggio */
    }
    return left ? XM_FORMAT_ERROR : XM_NO_ERROR;
}

static void free_patterns(struct xm_pattern *patterns, int count)
{
    for (int i = 0; i < count; ++i)
        free(patterns[i].data);
    free(patterns);
}

int xm_read(FILE *fp, struct xm *xm)
{
    int ret = read_header(fp, &xm->header);
    if (ret)
        return ret;
    if (!xm->header.pattern_count)
        return XM_FORMAT_ERROR;
    xm->patterns = calloc(xm->header.pattern_count, sizeof(*xm->patterns));
    if (!xm->patterns)
        return XM_MEMORY_ERROR;
    for (int i = 0; i < xm->header.pattern_count; ++i) {
        ret = read_pattern(fp, xm->header.channel_count, &xm->patterns[i]);
        if (ret) {
            free_patterns(xm->patterns, i + 1);
            return ret;
        }
    }
    return XM_NO_ERROR;
}

void xm_print_header(const struct xm_header *head, FILE *fp)
{
    {
        char tmp[21];
        tmp[20] = '\0';
        strncpy(tmp, head->module_name, 20);
        fprintf(fp, "Module name: '%s'\n", tmp);
        strncpy(tmp, head->tracker_name, 20);
        fprintf(fp, "Tracker name: '%s'\n", tmp);
    }
    fprintf(fp, "Version: %.4X\n", head->version);
    fprintf(fp, "Song length: %d\n", head->song_length);
    fprintf(fp, "Restart position: %d\n", head->restart_position);
    fprintf(fp, "Number of channels: %d\n", head->channel_count);
    fprintf(fp, "Number of patterns: %d\n", head->pattern_count);
    fprintf(fp, "Number of instruments: %d\n", head->instrument_count);
    fprintf(fp, "Flags: %d\n", head->flags);
    fprintf(fp, "Default tempo: %d\n", head->default_tempo);
    fprintf(fp, "Default BPM: %d\n", head->default_bpm);
}

void xm_destroy(struct xm *xm)
{
    free_patterns(xm->patterns, xm->header.pattern_count);
}
