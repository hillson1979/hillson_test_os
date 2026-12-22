#ifndef HILLSON_CHINESE_GB2312_FONT_H
#define HILLSON_CHINESE_GB2312_FONT_H

#include "stdint_compat.h"
#include "chinese_font.h"

#define CHINESE_GB2312_BYTES_PER_GLYPH 32

#ifdef __cplusplus
extern "C" {
#endif

extern const uint16_t chinese_gb2312_codepoints[];
extern const uint8_t
    chinese_gb2312_bitmaps[][CHINESE_GB2312_BYTES_PER_GLYPH];
extern const uint32_t chinese_gb2312_glyph_count;

int chinese_gb2312_get_glyph(uint32_t codepoint, chinese_glyph_t *glyph);
int chinese_gb2312_has_glyph(uint32_t codepoint);

#ifdef __cplusplus
}
#endif

#endif
