/* Reuse LVGL's UTF-8 pinyin table without linking any LVGL widget code. */
typedef struct {
    const char * const py;
    const char * const py_mb;
} lv_pinyin_dict_t;

#ifndef NULL
#define NULL 0
#endif

#define HILLSON_PINYIN_DICT_ONLY 1
#include "../lvgl/source/src/extra/others/ime/lv_ime_pinyin.c"
