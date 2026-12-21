#include "include/chinese_utf8.h"

static int continuation(uint8_t value)
{
    return (value & 0xc0u) == 0x80u;
}

int chinese_utf8_decode(const char *text, int available, uint32_t *codepoint)
{
    uint8_t a, b, c, d;
    uint32_t cp;
    if (!text || available <= 0 || !text[0]) return 0;
    a = (uint8_t)text[0];
    if (a < 0x80u) {
        if (codepoint) *codepoint = a;
        return 1;
    }
    if (a >= 0xc2u && a <= 0xdfu && available >= 2) {
        b = (uint8_t)text[1];
        if (continuation(b)) {
            if (codepoint) *codepoint = ((uint32_t)(a & 0x1fu) << 6) | (b & 0x3fu);
            return 2;
        }
    } else if (a >= 0xe0u && a <= 0xefu && available >= 3) {
        b = (uint8_t)text[1]; c = (uint8_t)text[2];
        if (continuation(b) && continuation(c) &&
            !(a == 0xe0u && b < 0xa0u) && !(a == 0xedu && b >= 0xa0u)) {
            cp = ((uint32_t)(a & 0x0fu) << 12) |
                 ((uint32_t)(b & 0x3fu) << 6) | (c & 0x3fu);
            if (codepoint) *codepoint = cp;
            return 3;
        }
    } else if (a >= 0xf0u && a <= 0xf4u && available >= 4) {
        b = (uint8_t)text[1]; c = (uint8_t)text[2]; d = (uint8_t)text[3];
        if (continuation(b) && continuation(c) && continuation(d) &&
            !(a == 0xf0u && b < 0x90u) && !(a == 0xf4u && b >= 0x90u)) {
            cp = ((uint32_t)(a & 0x07u) << 18) |
                 ((uint32_t)(b & 0x3fu) << 12) |
                 ((uint32_t)(c & 0x3fu) << 6) | (d & 0x3fu);
            if (codepoint) *codepoint = cp;
            return 4;
        }
    }
    if (codepoint) *codepoint = 0xfffdu;
    return 1;
}

int chinese_utf8_encode(uint32_t cp, char out[4])
{
    if (!out || cp > 0x10ffffu || (cp >= 0xd800u && cp <= 0xdfffu)) return 0;
    if (cp < 0x80u) { out[0] = (char)cp; return 1; }
    if (cp < 0x800u) {
        out[0] = (char)(0xc0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3fu));
        return 2;
    }
    if (cp < 0x10000u) {
        out[0] = (char)(0xe0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3fu));
        out[2] = (char)(0x80u | (cp & 0x3fu));
        return 3;
    }
    out[0] = (char)(0xf0u | (cp >> 18));
    out[1] = (char)(0x80u | ((cp >> 12) & 0x3fu));
    out[2] = (char)(0x80u | ((cp >> 6) & 0x3fu));
    out[3] = (char)(0x80u | (cp & 0x3fu));
    return 4;
}

int chinese_utf8_next_offset(const char *text, int length, int offset)
{
    uint32_t cp;
    int used;
    if (!text || length <= 0) return 0;
    if (offset < 0) offset = 0;
    if (offset >= length) return length;
    used = chinese_utf8_decode(text + offset, length - offset, &cp);
    return used > 0 ? offset + used : offset;
}

int chinese_utf8_prev_offset(const char *text, int length, int offset)
{
    int pos;
    (void)length;
    if (!text || offset <= 0) return 0;
    pos = offset - 1;
    while (pos > 0 && (((uint8_t)text[pos] & 0xc0u) == 0x80u)) --pos;
    return pos;
}

int chinese_utf8_count(const char *text, int length)
{
    int count = 0, offset = 0, next;
    if (!text || length <= 0) return 0;
    while (offset < length && text[offset]) {
        next = chinese_utf8_next_offset(text, length, offset);
        if (next <= offset) break;
        offset = next;
        ++count;
    }
    return count;
}

int chinese_utf8_prefix(const char *text, int length, int byte_limit)
{
    int offset = 0, next;
    if (!text || length <= 0 || byte_limit <= 0) return 0;
    if (byte_limit > length) byte_limit = length;
    while (offset < length && text[offset]) {
        next = chinese_utf8_next_offset(text, length, offset);
        if (next <= offset || next > byte_limit) break;
        offset = next;
    }
    return offset;
}
