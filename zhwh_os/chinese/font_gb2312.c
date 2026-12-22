#include "include/chinese_gb2312_font.h"

static int find_glyph(uint32_t codepoint)
{
    int low = 0;
    int high = (int)chinese_gb2312_glyph_count - 1;

    if (codepoint > 0xFFFFu) return -1;
    while (low <= high) {
        int middle = low + (high - low) / 2;
        uint16_t candidate = chinese_gb2312_codepoints[middle];
        if (candidate < codepoint)
            low = middle + 1;
        else if (candidate > codepoint)
            high = middle - 1;
        else
            return middle;
    }
    return -1;
}

int chinese_gb2312_get_glyph(uint32_t codepoint, chinese_glyph_t *glyph)
{
    int index;
    if (!glyph) return 0;
    index = find_glyph(codepoint);
    if (index < 0) return 0;

    glyph->bitmap = chinese_gb2312_bitmaps[index];
    glyph->advance = 16;
    glyph->box_w = 16;
    glyph->box_h = 16;
    glyph->ofs_x = 0;
    glyph->ofs_y = 0;
    glyph->bpp = 1;
    glyph->line_height = 19;
    glyph->base_line = 3;
    return 1;
}

int chinese_gb2312_has_glyph(uint32_t codepoint)
{
    return find_glyph(codepoint) >= 0;
}

int chinese_font_get_glyph(uint32_t codepoint, uint32_t next_codepoint,
                           chinese_glyph_t *glyph)
{
    (void)next_codepoint;
    return chinese_gb2312_get_glyph(codepoint, glyph);
}

int chinese_font_has_glyph(uint32_t codepoint)
{
    return chinese_gb2312_has_glyph(codepoint);
}

int chinese_font_line_height(void)
{
    return 19;
}
