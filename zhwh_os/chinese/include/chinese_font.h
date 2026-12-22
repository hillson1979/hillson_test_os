#ifndef HILLSON_CHINESE_FONT_H
#define HILLSON_CHINESE_FONT_H

#include "stdint_compat.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct chinese_glyph {
    const uint8_t *bitmap;
    uint16_t advance;
    uint16_t box_w;
    uint16_t box_h;
    int16_t ofs_x;
    int16_t ofs_y;
    uint8_t bpp;
    uint8_t line_height;
    uint8_t base_line;
} chinese_glyph_t;

/* The Qt-like Chinese backend uses one generated GB2312 data file.  Returns
 * zero only when the codepoint is outside that unified font. */
int chinese_font_get_glyph(uint32_t codepoint, uint32_t next_codepoint,
                           chinese_glyph_t *glyph);
int chinese_font_has_glyph(uint32_t codepoint);
int chinese_font_line_height(void);

#ifdef __cplusplus
}
#endif

#endif
