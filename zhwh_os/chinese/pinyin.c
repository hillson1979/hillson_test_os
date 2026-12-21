#include "include/chinese_ime.h"
#include "include/chinese_utf8.h"

typedef struct {
    const char * const py;
    const char * const py_mb;
} lv_pinyin_dict_t;

extern lv_pinyin_dict_t lv_ime_pinyin_def_dict[];

static const char *find_candidates(const chinese_ime_t *ime)
{
    int i, j;
    if (!ime || !ime->composition_len) return 0;
    for (i = 0; lv_ime_pinyin_def_dict[i].py; ++i) {
        const char *py = lv_ime_pinyin_def_dict[i].py;
        for (j = 0; j < ime->composition_len && py[j] == ime->composition[j]; ++j) {}
        if (j == ime->composition_len && !py[j])
            return lv_ime_pinyin_def_dict[i].py_mb;
    }
    return 0;
}

static int candidate_at(const chinese_ime_t *ime, int absolute, char out[5])
{
    const char *p = find_candidates(ime);
    int index = 0;
    if (out) out[0] = 0;
    if (!p || absolute < 0) return 0;
    while (*p) {
        uint32_t cp;
        int available = 0, used;
        while (available < 4 && p[available]) ++available;
        used = chinese_utf8_decode(p, available, &cp);
        if (used <= 0) return 0;
        if (index++ == absolute) {
            if (out) {
                int n = chinese_utf8_encode(cp, out);
                out[n] = 0;
            }
            return 1;
        }
        p += used;
    }
    return 0;
}

void chinese_ime_init(chinese_ime_t *ime)
{
    if (!ime) return;
    ime->enabled = 0;
    chinese_ime_clear(ime);
}

void chinese_ime_toggle(chinese_ime_t *ime)
{
    if (!ime) return;
    ime->enabled = !ime->enabled;
    chinese_ime_clear(ime);
}

void chinese_ime_clear(chinese_ime_t *ime)
{
    if (!ime) return;
    ime->composition_len = 0;
    ime->composition[0] = 0;
    ime->page = 0;
    ime->selected = 0;
}

int chinese_ime_input_letter(chinese_ime_t *ime, int letter)
{
    if (!ime || !ime->enabled || letter < 'A' ||
        (letter > 'Z' && letter < 'a') || letter > 'z') return 0;
    if (ime->composition_len >= (int)sizeof(ime->composition) - 1) return 1;
    if (letter >= 'A' && letter <= 'Z') letter += 'a' - 'A';
    ime->composition[ime->composition_len++] = (char)letter;
    ime->composition[ime->composition_len] = 0;
    ime->page = 0;
    ime->selected = 0;
    return 1;
}

int chinese_ime_backspace(chinese_ime_t *ime)
{
    if (!ime || !ime->composition_len) return 0;
    ime->composition[--ime->composition_len] = 0;
    ime->page = 0;
    ime->selected = 0;
    return 1;
}

int chinese_ime_candidate_count(const chinese_ime_t *ime)
{
    const char *p = find_candidates(ime);
    int count = 0;
    while (p && *p) {
        uint32_t cp;
        int available = 0, used;
        while (available < 4 && p[available]) ++available;
        used = chinese_utf8_decode(p, available, &cp);
        if (used <= 0) break;
        p += used;
        ++count;
    }
    return count;
}

int chinese_ime_change_page(chinese_ime_t *ime, int delta)
{
    int pages;
    if (!ime || !ime->composition_len) return 0;
    pages = (chinese_ime_candidate_count(ime) + 4) / 5;
    if (pages < 1) pages = 1;
    ime->page += delta;
    if (ime->page < 0) ime->page = 0;
    if (ime->page >= pages) ime->page = pages - 1;
    ime->selected = 0;
    return 1;
}

int chinese_ime_move_selection(chinese_ime_t *ime, int delta)
{
    int count, first, available, next;
    if (!ime || !ime->composition_len) return 0;
    count = chinese_ime_candidate_count(ime);
    first = ime->page * 5;
    available = count - first;
    if (available > 5) available = 5;
    if (available <= 0) {
        ime->selected = 0;
        return 1;
    }
    next = ime->selected + delta;
    if (next < 0) next = 0;
    if (next >= available) next = available - 1;
    ime->selected = next;
    return 1;
}

int chinese_ime_selected_slot(const chinese_ime_t *ime)
{
    if (!ime || !ime->composition_len) return 0;
    return ime->selected;
}

int chinese_ime_candidate(const chinese_ime_t *ime, int slot, char out[5])
{
    if (!ime || slot < 0 || slot >= 5) return 0;
    return candidate_at(ime, ime->page * 5 + slot, out);
}

int chinese_ime_select(chinese_ime_t *ime, int slot, char out[5])
{
    if (!chinese_ime_candidate(ime, slot, out)) return 0;
    chinese_ime_clear(ime);
    return 1;
}

const char *chinese_ime_candidates(const chinese_ime_t *ime,
                                   char *out, int out_size)
{
    int n = 0, slot;
    if (!out || out_size <= 0) return "";
    out[0] = 0;
    if (!ime || !ime->enabled) return out;
    out[n++] = '['; out[n++] = (char)0xE4; out[n++] = (char)0xB8;
    out[n++] = (char)0xAD; out[n++] = ']'; out[n++] = ' ';
    for (int i = 0; i < ime->composition_len && n < out_size - 1; ++i)
        out[n++] = ime->composition[i];
    if (ime->composition_len && n < out_size - 2) {
        out[n++] = ' ';
        for (slot = 0; slot < 5; ++slot) {
            char candidate[5]; int i;
            if (!chinese_ime_candidate(ime, slot, candidate)) break;
            if (n < out_size - 2)
                out[n++] = slot == ime->selected ? '>' : ' ';
            if (n < out_size - 2) out[n++] = (char)('1' + slot);
            if (n < out_size - 2) out[n++] = ':';
            for (i = 0; candidate[i] && n < out_size - 1; ++i)
                out[n++] = candidate[i];
            if (n < out_size - 1) out[n++] = ' ';
        }
    }
    out[n < out_size ? n : out_size - 1] = 0;
    return out;
}
