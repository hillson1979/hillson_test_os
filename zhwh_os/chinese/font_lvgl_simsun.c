#include "include/chinese_font.h"
#include "../include/lvgl/stdint_compat.h"
#include "../lvgl/source/src/font/lv_font_fmt_txt.h"

extern const lv_font_t lv_font_simsun_16_cjk;

static uint32_t glyph_id(const lv_font_fmt_txt_dsc_t *font, uint32_t letter)
{
    uint16_t i;
    for (i = 0; i < font->cmap_num; ++i) {
        const lv_font_fmt_txt_cmap_t *map = &font->cmaps[i];
        uint32_t rel;
        uint32_t id = 0;
        if (letter < map->range_start) continue;
        rel = letter - map->range_start;
        if (rel >= map->range_length) continue;
        if (map->type == LV_FONT_FMT_TXT_CMAP_FORMAT0_TINY) {
            id = map->glyph_id_start + rel;
        } else if (map->type == LV_FONT_FMT_TXT_CMAP_FORMAT0_FULL) {
            const uint8_t *offsets = (const uint8_t *)map->glyph_id_ofs_list;
            id = map->glyph_id_start + offsets[rel];
        } else {
            int low = 0, high = (int)map->list_length - 1;
            while (low <= high) {
                int mid = low + (high - low) / 2;
                uint16_t value = map->unicode_list[mid];
                if (value < rel) low = mid + 1;
                else if (value > rel) high = mid - 1;
                else {
                    if (map->type == LV_FONT_FMT_TXT_CMAP_SPARSE_FULL) {
                        const uint16_t *offsets =
                            (const uint16_t *)map->glyph_id_ofs_list;
                        id = map->glyph_id_start + offsets[mid];
                    } else {
                        id = map->glyph_id_start + (uint32_t)mid;
                    }
                    break;
                }
            }
        }
        return id;
    }
    return 0;
}

/* These two symbols are the callbacks referenced by LVGL's generated font
 * object.  The bundled font is plain/uncompressed and has no kerning table,
 * so a compact implementation is enough and avoids linking all of LVGL. */
const uint8_t *lv_font_get_bitmap_fmt_txt(const lv_font_t *font,
                                           uint32_t letter)
{
    const lv_font_fmt_txt_dsc_t *data =
        (const lv_font_fmt_txt_dsc_t *)font->dsc;
    uint32_t id = glyph_id(data, letter);
    if (!id) return 0;
    return data->glyph_bitmap + data->glyph_dsc[id].bitmap_index;
}

bool lv_font_get_glyph_dsc_fmt_txt(const lv_font_t *font,
                                   lv_font_glyph_dsc_t *out,
                                   uint32_t letter, uint32_t next)
{
    const lv_font_fmt_txt_dsc_t *data =
        (const lv_font_fmt_txt_dsc_t *)font->dsc;
    const lv_font_fmt_txt_glyph_dsc_t *source;
    uint32_t id;
    (void)next;
    if (letter == '\t') letter = ' ';
    id = glyph_id(data, letter);
    if (!id || !out) return false;
    source = &data->glyph_dsc[id];
    out->resolved_font = font;
    out->adv_w = (uint16_t)((source->adv_w + 8u) >> 4);
    out->box_w = source->box_w;
    out->box_h = source->box_h;
    out->ofs_x = source->ofs_x;
    out->ofs_y = source->ofs_y;
    out->bpp = (uint8_t)data->bpp;
    out->is_placeholder = 0;
    return true;
}

int chinese_font_get_glyph(uint32_t codepoint, uint32_t next_codepoint,
                           chinese_glyph_t *glyph)
{
    lv_font_glyph_dsc_t dsc;
    const uint8_t *bitmap;
    if (!glyph || !lv_font_simsun_16_cjk.get_glyph_dsc(
            &lv_font_simsun_16_cjk, &dsc, codepoint, next_codepoint)) return 0;
    bitmap = lv_font_simsun_16_cjk.get_glyph_bitmap(
        &lv_font_simsun_16_cjk, codepoint);
    if (!bitmap && dsc.box_w && dsc.box_h) return 0;
    glyph->bitmap = bitmap;
    glyph->advance = dsc.adv_w;
    glyph->box_w = dsc.box_w;
    glyph->box_h = dsc.box_h;
    glyph->ofs_x = dsc.ofs_x;
    glyph->ofs_y = dsc.ofs_y;
    glyph->bpp = dsc.bpp;
    glyph->line_height = (uint8_t)lv_font_simsun_16_cjk.line_height;
    glyph->base_line = (uint8_t)lv_font_simsun_16_cjk.base_line;
    return 1;
}

int chinese_font_has_glyph(uint32_t codepoint)
{
    const lv_font_fmt_txt_dsc_t *data =
        (const lv_font_fmt_txt_dsc_t *)lv_font_simsun_16_cjk.dsc;
    return glyph_id(data, codepoint) != 0;
}

int chinese_font_line_height(void)
{
    return lv_font_simsun_16_cjk.line_height;
}
