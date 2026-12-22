#ifndef HILLSON_CHINESE_PINYIN_DICT_H
#define HILLSON_CHINESE_PINYIN_DICT_H

typedef struct chinese_pinyin_dict_entry {
    const char *pinyin;
    const char *candidates;
} chinese_pinyin_dict_entry_t;

#ifdef __cplusplus
extern "C" {
#endif

extern const chinese_pinyin_dict_entry_t chinese_pinyin_dict[];

#ifdef __cplusplus
}
#endif

#endif
