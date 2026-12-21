#ifndef HILLSON_CHINESE_IME_H
#define HILLSON_CHINESE_IME_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct chinese_ime {
    int enabled;
    char composition[16];
    int composition_len;
    int page;
    int selected;
} chinese_ime_t;

void chinese_ime_init(chinese_ime_t *ime);
void chinese_ime_toggle(chinese_ime_t *ime);
void chinese_ime_clear(chinese_ime_t *ime);
int chinese_ime_input_letter(chinese_ime_t *ime, int letter);
int chinese_ime_backspace(chinese_ime_t *ime);
int chinese_ime_change_page(chinese_ime_t *ime, int delta);
int chinese_ime_move_selection(chinese_ime_t *ime, int delta);
int chinese_ime_selected_slot(const chinese_ime_t *ime);
int chinese_ime_candidate_count(const chinese_ime_t *ime);
int chinese_ime_candidate(const chinese_ime_t *ime, int slot,
                          char out[5]);
int chinese_ime_select(chinese_ime_t *ime, int slot, char out[5]);
const char *chinese_ime_candidates(const chinese_ime_t *ime,
                                   char *out, int out_size);

#ifdef __cplusplus
}
#endif
#endif
