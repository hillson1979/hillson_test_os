#include "include/gguf.h"
#include <stdint.h>
#include <string.h>

#ifdef GGUF_TOKENIZER_HOST_TEST
#include <stdlib.h>
#else
extern void *malloc(int size);
#endif

#define HASH_CAP 131072u
#define MAX_PRETOKEN_BYTES 512
#define MAX_ENCODED_BYTES (MAX_PRETOKEN_BYTES * 3)

static const gguf_ctx_t *g_ctx;
static int *g_vocab_hash;
static int *g_merge_hash;

static uint32_t hash_text(const char *s) {
    uint32_t h = 2166136261u;
    while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
    return h;
}

static int lookup_hash(const int *table, char *const *strings, const char *key) {
    uint32_t slot = hash_text(key) & (HASH_CAP - 1u);
    for (uint32_t n = 0; n < HASH_CAP; ++n) {
        int item = table[slot];
        if (!item) return -1;
        if (!strcmp(strings[item - 1], key)) return item - 1;
        slot = (slot + 1u) & (HASH_CAP - 1u);
    }
    return -1;
}

static int insert_hash(int *table, char *const *strings, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t slot = hash_text(strings[i]) & (HASH_CAP - 1u);
        while (table[slot]) slot = (slot + 1u) & (HASH_CAP - 1u);
        table[slot] = (int)i + 1;
    }
    return 0;
}

static int tokenizer_init(const gguf_ctx_t *ctx) {
    if (ctx == g_ctx && g_vocab_hash && g_merge_hash) return 0;
    if (!ctx || !ctx->vocab || ctx->n_vocab == 0 || !ctx->merges || !ctx->n_merges)
        return -1;
    g_vocab_hash = (int *)malloc(HASH_CAP * sizeof(int));
    g_merge_hash = (int *)malloc(HASH_CAP * sizeof(int));
    if (!g_vocab_hash || !g_merge_hash) return -1;
    memset(g_vocab_hash, 0, HASH_CAP * sizeof(int));
    memset(g_merge_hash, 0, HASH_CAP * sizeof(int));
    insert_hash(g_vocab_hash, ctx->vocab, ctx->n_vocab);
    insert_hash(g_merge_hash, ctx->merges, ctx->n_merges);
    g_ctx = ctx;
    return 0;
}

static int byte_category(uint8_t c) {
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r') return 0;
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c >= 0x80) return 1;
    if (c >= '0' && c <= '9') return 2;
    return 3;
}

static int encode_byte(uint8_t b, char *out) {
    uint32_t cp;
    if ((b >= 33 && b <= 126) || (b >= 161 && b <= 172) || b >= 174) {
        cp = b;
    } else {
        uint32_t offset = 0;
        for (uint32_t i = 0; i < b; ++i)
            if (!((i >= 33 && i <= 126) || (i >= 161 && i <= 172) || i >= 174))
                ++offset;
        cp = 256 + offset;
    }
    if (cp < 0x80) { out[0] = (char)cp; return 1; }
    if (cp < 0x800) {
        out[0] = (char)(0xc0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3f));
        return 2;
    }
    out[0] = (char)(0xe0 | (cp >> 12));
    out[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
    out[2] = (char)(0x80 | (cp & 0x3f));
    return 3;
}

struct piece { uint16_t start, end; };

static int tokenize_pretoken(const gguf_ctx_t *ctx, const uint8_t *text, int len,
                             int *ids, int capacity, int *used) {
    char encoded[MAX_ENCODED_BYTES];
    struct piece pieces[MAX_PRETOKEN_BYTES];
    int encoded_len = 0, piece_count = 0;
    if (len > MAX_PRETOKEN_BYTES) return -1;
    for (int i = 0; i < len; ++i) {
        int start = encoded_len;
        encoded_len += encode_byte(text[i], encoded + encoded_len);
        if (piece_count >= MAX_PRETOKEN_BYTES) return -1;
        pieces[piece_count].start = (uint16_t)start;
        pieces[piece_count].end = (uint16_t)encoded_len;
        ++piece_count;
    }
    while (piece_count > 1) {
        int best = -1, best_rank = 0x7fffffff;
        char pair[2 * MAX_ENCODED_BYTES + 2];
        for (int i = 0; i + 1 < piece_count; ++i) {
            int left_len = pieces[i].end - pieces[i].start;
            int right_len = pieces[i + 1].end - pieces[i + 1].start;
            if (left_len + right_len + 2 > (int)sizeof(pair)) continue;
            memcpy(pair, encoded + pieces[i].start, left_len);
            pair[left_len] = ' ';
            memcpy(pair + left_len + 1, encoded + pieces[i + 1].start, right_len);
            pair[left_len + right_len + 1] = 0;
            int rank = lookup_hash(g_merge_hash, ctx->merges, pair);
            if (rank >= 0 && rank < best_rank) { best = i; best_rank = rank; }
        }
        if (best < 0) break;
        pieces[best].end = pieces[best + 1].end;
        for (int i = best + 1; i + 1 < piece_count; ++i) pieces[i] = pieces[i + 1];
        --piece_count;
    }
    for (int i = 0; i < piece_count; ++i) {
        int n = pieces[i].end - pieces[i].start;
        char token[MAX_ENCODED_BYTES + 1];
        memcpy(token, encoded + pieces[i].start, n);
        token[n] = 0;
        int id = lookup_hash(g_vocab_hash, ctx->vocab, token);
        if (id < 0 || *used >= capacity) return -1;
        ids[(*used)++] = id;
    }
    return 0;
}

static int tokenize_plain(const gguf_ctx_t *ctx, const char *text,
                          int *ids, int capacity, int *used) {
    const uint8_t *p = (const uint8_t *)text;
    int remaining = (int)strlen(text);
    while (remaining > 0) {
        int cat = byte_category(*p), len = 1;
        if (cat == 0 && remaining > 1 && byte_category(p[1]) != 0) {
            cat = byte_category(p[1]);
            len = 2;
            while (len < remaining && byte_category(p[len]) == cat) ++len;
        } else {
            while (len < remaining && byte_category(p[len]) == cat) ++len;
        }
        while (len > MAX_PRETOKEN_BYTES) {
            if (tokenize_pretoken(ctx, p, MAX_PRETOKEN_BYTES, ids, capacity, used) < 0) return -1;
            p += MAX_PRETOKEN_BYTES; remaining -= MAX_PRETOKEN_BYTES; len -= MAX_PRETOKEN_BYTES;
        }
        if (tokenize_pretoken(ctx, p, len, ids, capacity, used) < 0) return -1;
        p += len; remaining -= len;
    }
    return 0;
}

int gguf_tokenize(const gguf_ctx_t *ctx, const char *text, int *ids, int capacity) {
    if (!text || !ids || capacity <= 0 || tokenizer_init(ctx) < 0) return -1;
    int used = 0;
    const char *p = text;
    while (*p) {
        const char *special = 0;
        for (const char *q = p; *q; ++q) {
            if (q[0] == '<' && q[1] == '|') { special = q; break; }
        }
        if (!special) {
            if (tokenize_plain(ctx, p, ids, capacity, &used) < 0) return -1;
            break;
        }
        if (special > p) {
            char plain[2048];
            int n = (int)(special - p);
            if (n >= (int)sizeof(plain)) return -1;
            memcpy(plain, p, n); plain[n] = 0;
            if (tokenize_plain(ctx, plain, ids, capacity, &used) < 0) return -1;
        }
        const char *end = special;
        while (*end && !(end[0] == '|' && end[1] == '>')) ++end;
        if (!*end) return -1;
        int n = (int)(end + 2 - special);
        char marker[128];
        if (n >= (int)sizeof(marker)) return -1;
        memcpy(marker, special, n); marker[n] = 0;
        int id = lookup_hash(g_vocab_hash, ctx->vocab, marker);
        if (id < 0 || used >= capacity) return -1;
        ids[used++] = id;
        p = end + 2;
    }
    return used;
}

static int decode_codepoint(const char *s, int *length, uint32_t *cp) {
    uint8_t a = (uint8_t)s[0];
    if (a < 0x80) { *cp = a; *length = 1; return 0; }
    if ((a & 0xe0) == 0xc0) { *cp = a & 0x1f; *length = 2; }
    else if ((a & 0xf0) == 0xe0) { *cp = a & 0x0f; *length = 3; }
    else if ((a & 0xf8) == 0xf0) { *cp = a & 0x07; *length = 4; }
    else return -1;
    for (int i = 1; i < *length; ++i) *cp = (*cp << 6) | ((uint8_t)s[i] & 0x3f);
    return 0;
}

int gguf_decode_tokens(const gguf_ctx_t *ctx, const int *ids, int count,
                       char *output, int output_capacity) {
    if (!ctx || !ctx->vocab || !ids || !output || output_capacity <= 0) return -1;
    int used = 0;
    for (int t = 0; t < count; ++t) {
        if (ids[t] < 0 || (uint32_t)ids[t] >= ctx->n_vocab) return -1;
        const char *token = ctx->vocab[ids[t]];
        if (token[0] == '<' && token[1] == '|') continue;
        for (int i = 0; token[i];) {
            int length; uint32_t cp;
            if (decode_codepoint(token + i, &length, &cp) < 0) return -1;
            i += length;
            uint32_t mapped = 0;
            if ((cp >= 33 && cp <= 126) || (cp >= 161 && cp <= 172) || (cp >= 174 && cp <= 255)) {
                mapped = cp;
            } else if (cp >= 256 && cp < 512) {
                uint32_t index = cp - 256;
                for (uint32_t b = 0; b < 256; ++b) {
                    if ((b >= 33 && b <= 126) || (b >= 161 && b <= 172) || (b >= 174 && b <= 255)) continue;
                    if (!index--) { mapped = b; break; }
                }
            } else return -1;
            if (used + 1 >= output_capacity) { output[used] = 0; return used; }
            output[used++] = (char)mapped;
        }
    }
    output[used] = 0;
    return used;
}

int gguf_decode_token(const gguf_ctx_t *ctx, int id, char *output,
                      int output_capacity) {
    if (!ctx || !ctx->vocab || id < 0 || (uint32_t)id >= ctx->n_vocab ||
        !output || output_capacity <= 0) return -1;
    if (ctx->vocab[id][0] == '<' && ctx->vocab[id][1] == '|') {
        output[0] = 0;
        return 0;
    }
    return gguf_decode_tokens(ctx, &id, 1, output, output_capacity);
}
