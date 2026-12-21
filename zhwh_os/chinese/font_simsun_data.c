/* Keep the generated LVGL asset unchanged.  Its configuration disables this
 * optional font globally, so this small translation unit enables it only for
 * the Qt-like Chinese backend. */
#include "../include/lvgl/stdint_compat.h"
#include "../lvgl/source/lvgl.h"
#undef LV_FONT_SIMSUN_16_CJK
#define LV_FONT_SIMSUN_16_CJK 1
#include "../lvgl/source/src/font/lv_font_simsun_16_cjk.c"
