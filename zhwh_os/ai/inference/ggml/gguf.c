/* Minimal GGUF v2/v3 reader for the freestanding user-space runtime. */
#include "gguf.h"
#include <stdint.h>
#include <string.h>

#ifdef GGUF_HOST_TEST
extern void *gguf_host_sbrk(int increment);
extern int gguf_host_open(const char *path, int flags);
extern int gguf_host_read(int fd, char *buf, int len);
extern int gguf_host_close(int fd);
extern int gguf_host_lseek(int fd, int offset, int whence);
#define sbrk gguf_host_sbrk
#define open gguf_host_open
#define read gguf_host_read
#define close gguf_host_close
#define lseek gguf_host_lseek
#else
extern void *sbrk(int increment);
extern int printf(const char *fmt, ...);
extern int open(const char *path, int flags);
extern int read(int fd, char *buf, int len);
extern int close(int fd);
extern int lseek(int fd, int offset, int whence);
#endif
extern int printf(const char *fmt, ...);

void gguf_log_event(const char *message) {
#ifdef GGUF_HOST_TEST
    (void)message;
#else
    uint32_t length = 0;
    if (!message) return;
    while (message[length] && length < 511) length++;
    if (!length) return;
    __asm__ volatile("int $0x80" : : "a"(91), "b"(message), "c"(length) : "memory");
#endif
}

static void log_path_status(const char *status, const char *path) {
    char message[256];
    uint32_t p = 0;
    while (*status && p + 1 < sizeof(message)) message[p++] = *status++;
    while (*path && p + 2 < sizeof(message)) message[p++] = *path++;
    message[p++] = '\n';
    message[p] = 0;
    gguf_log_event(message);
}

static char *heap_next, *heap_end;
static void *gguf_alloc(uint32_t size) {
    uint32_t aligned = (size + 15u) & ~15u;
    if (!size || aligned < size) return 0;
    if (!heap_next || heap_next + aligned > heap_end) {
        uint32_t grow = aligned > 1024u * 1024u ? aligned : 1024u * 1024u;
        grow = (grow + 4095u) & ~4095u;
        heap_next = (char *)sbrk((int)grow);
        if (!heap_next) return 0;
        heap_end = heap_next + grow;
    }
    void *p = heap_next;
    heap_next += aligned;
    return p;
}

static uint32_t u32le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t u64le(const uint8_t *p) {
    return (uint64_t)u32le(p) | ((uint64_t)u32le(p + 4) << 32);
}
static int read_exact(int fd, void *buf, uint32_t size) {
    uint8_t *p = (uint8_t *)buf;
    while (size) {
        int want = size > 0x7fffffffU ? 0x7fffffff : (int)size;
        int got = read(fd, (char *)p, want);
        if (got <= 0) return -1;
        p += got;
        size -= (uint32_t)got;
    }
    return 0;
}
static int read_u32(int fd, uint32_t *v) {
    uint8_t b[4];
    if (read_exact(fd, b, 4) < 0) return -1;
    *v = u32le(b);
    return 0;
}
static int read_u64(int fd, uint64_t *v) {
    uint8_t b[8];
    if (read_exact(fd, b, 8) < 0) return -1;
    *v = u64le(b);
    return 0;
}
static int skip_bytes(int fd, uint64_t size) {
    uint8_t buf[256];
    while (size) {
        uint32_t n = size > sizeof(buf) ? sizeof(buf) : (uint32_t)size;
        if (read_exact(fd, buf, n) < 0) return -1;
        size -= n;
    }
    return 0;
}
static int read_string(int fd, char *dst, uint32_t cap, uint64_t *length) {
    uint64_t n;
    if (read_u64(fd, &n) < 0 || n > 0x7fffffffffffffffULL) return -1;
    if (length) *length = n;
    uint32_t copy = (dst && cap) ? (n < cap - 1 ? (uint32_t)n : cap - 1) : 0;
    if (copy && read_exact(fd, dst, copy) < 0) return -1;
    if (dst && cap) dst[copy] = 0;
    return skip_bytes(fd, n - copy);
}
static int read_alloc_string(int fd, char **out) {
    uint64_t n;
    if (!out || read_u64(fd, &n) < 0 || n >= 0x7fffffffULL) return -1;
    char *s = (char *)gguf_alloc((uint32_t)n + 1u);
    if (!s || read_exact(fd, s, (uint32_t)n) < 0) return -1;
    s[n] = 0;
    *out = s;
    return 0;
}
static int copy_text(char *dst, uint32_t cap, const char *src) {
    uint32_t i = 0;
    if (!cap) return 0;
    while (src[i] && i + 1 < cap) { dst[i] = src[i]; i++; }
    dst[i] = 0;
    return 0;
}
static uint32_t type_size(uint32_t type) {
    switch (type) {
    case GGUF_TYPE_UINT8: case GGUF_TYPE_INT8: case GGUF_TYPE_BOOL: return 1;
    case GGUF_TYPE_UINT16: case GGUF_TYPE_INT16: return 2;
    case GGUF_TYPE_UINT32: case GGUF_TYPE_INT32: case GGUF_TYPE_FLOAT32: return 4;
    case GGUF_TYPE_UINT64: case GGUF_TYPE_INT64: case GGUF_TYPE_FLOAT64: return 8;
    default: return 0;
    }
}
static int skip_value(int fd, uint32_t type, const char *key, gguf_ctx_t *ctx) {
    uint32_t size = type_size(type);
    uint8_t b[8];
    if (size) {
        if (read_exact(fd, b, size) < 0) return -1;
        if (type == GGUF_TYPE_UINT32 && key) {
            uint32_t v = u32le(b);
            if (!strcmp(key, "llama.embedding_length") || !strcmp(key, "granite.embedding_length")) ctx->n_embd = v;
            else if (!strcmp(key, "llama.block_count") || !strcmp(key, "granite.block_count")) ctx->n_layer = v;
            else if (!strcmp(key, "llama.attention.head_count") || !strcmp(key, "granite.attention.head_count")) ctx->n_head = v;
            else if (!strcmp(key, "llama.attention.head_count_kv") || !strcmp(key, "granite.attention.head_count_kv")) ctx->n_head_kv = v;
            else if (!strcmp(key, "llama.feed_forward_length") || !strcmp(key, "granite.feed_forward_length")) ctx->n_ff = v;
            else if (!strcmp(key, "llama.context_length") || !strcmp(key, "granite.context_length")) ctx->n_ctx = v;
            else if (!strcmp(key, "tokenizer.ggml.bos_token_id")) ctx->bos_token_id = v;
            else if (!strcmp(key, "tokenizer.ggml.eos_token_id")) ctx->eos_token_id = v;
        } else if ((type == GGUF_TYPE_UINT64 || type == GGUF_TYPE_INT64) && key &&
                   !strcmp(key, "general.alignment")) {
            uint64_t v = u64le(b);
            if (!v || v > 4096 || (v & (v - 1))) return -1;
            ctx->alignment = (uint32_t)v;
        } else if (type == GGUF_TYPE_FLOAT32 && key &&
                   (!strcmp(key, "llama.attention.layer_norm_rms_epsilon") ||
                    !strcmp(key, "granite.attention.layer_norm_rms_epsilon"))) {
            uint32_t bits = u32le(b);
            memcpy(&ctx->f_norm_eps, &bits, sizeof(bits));
        } else if (type == GGUF_TYPE_FLOAT32 && key) {
            uint32_t bits = u32le(b);
            float value;
            memcpy(&value, &bits, sizeof(value));
            if (!strcmp(key, "llama.rope.freq_base") || !strcmp(key, "granite.rope.freq_base")) ctx->f_rope_theta = value;
            else if (!strcmp(key, "granite.embedding_scale")) ctx->f_embedding_scale = value;
            else if (!strcmp(key, "granite.residual_scale")) ctx->f_residual_scale = value;
            else if (!strcmp(key, "granite.logit_scale")) ctx->f_logit_scale = value;
        }
        return 0;
    }
    if (type == GGUF_TYPE_STRING) return read_string(fd, 0, 0, 0);
    if (type == GGUF_TYPE_ARRAY) {
        uint32_t elem_type;
        uint64_t count;
        if (read_u32(fd, &elem_type) < 0 || read_u64(fd, &count) < 0) return -1;
        if (elem_type == GGUF_TYPE_ARRAY || elem_type > GGUF_TYPE_FLOAT64) return -1;
        if (!strcmp(key ? key : "", "tokenizer.ggml.tokens") && elem_type == GGUF_TYPE_STRING && count <= 0xffffffffULL)
            ctx->n_vocab = (uint32_t)count;
        uint32_t elem_size = type_size(elem_type);
        if (elem_size) {
            if (count > 0xffffffffffffffffULL / elem_size) return -1;
            return skip_bytes(fd, count * elem_size);
        }
        if (elem_type == GGUF_TYPE_STRING) {
            char ***destination = 0;
            if (key && !strcmp(key, "tokenizer.ggml.tokens")) destination = &ctx->vocab;
            else if (key && !strcmp(key, "tokenizer.ggml.merges")) destination = &ctx->merges;
            if (destination) {
                if (count > 100000 || count > 0xffffffffULL / sizeof(char *)) return -1;
                *destination = (char **)gguf_alloc((uint32_t)count * sizeof(char *));
                if (!*destination) return -1;
                for (uint64_t i = 0; i < count; ++i)
                    if (read_alloc_string(fd, &(*destination)[i]) < 0) return -1;
                if (destination == &ctx->merges) ctx->n_merges = (uint32_t)count;
                return 0;
            }
            for (uint64_t i = 0; i < count; i++) if (read_string(fd, 0, 0, 0) < 0) return -1;
            return 0;
        }
    }
    return -1;
}

uint64_t gguf_tensor_nbytes(uint32_t type, const uint64_t *shape, uint32_t n_dims) {
    uint64_t elements = 1;
    if (!shape || !n_dims || n_dims > 4) return 0;
    for (uint32_t i = 0; i < n_dims; i++) {
        if (!shape[i] || elements > 0xffffffffffffffffULL / shape[i]) return 0;
        elements *= shape[i];
    }
    uint32_t block_size, block_bytes;
    switch (type) {
    case 0: block_size = 1; block_bytes = 4; break;
    case 1: block_size = 1; block_bytes = 2; break;
    case 12: block_size = 256; block_bytes = 144; break;
    case 14: block_size = 256; block_bytes = 210; break;
    default: return 0;
    }
    if (elements % block_size || elements / block_size > 0xffffffffffffffffULL / block_bytes) return 0;
    return (elements / block_size) * block_bytes;
}

static void close_failed(gguf_ctx_t *ctx) {
    if (ctx->fd >= 0) close(ctx->fd);
    ctx->fd = -1;
}
int gguf_open(const char *path, gguf_ctx_t *ctx) {
    memset(ctx, 0, sizeof(*ctx));
    ctx->fd = -1;
    ctx->alignment = 32;
    gguf_log_event("[GGUF] parser start\n");
    log_path_status("[GGUF] requested path: ", path ? path : "(null)");
    int fd = open(path, 0);
    if (fd < 0) {
        printf("[GGUF] cannot open %s\n", path);
        log_path_status("[GGUF] open failed: ", path);
        return -1;
    }
    ctx->fd = fd;
    gguf_log_event("[GGUF] file opened; reading header\n");
    const char *fail_stage = "header";
    uint64_t fail_index = 0;
    uint8_t hdr[24];
    if (read_exact(fd, hdr, sizeof(hdr)) < 0 || u32le(hdr) != GGUF_MAGIC) goto fail;
    ctx->version = u32le(hdr + 4);
    ctx->n_tensors = u64le(hdr + 8);
    ctx->n_kv = u64le(hdr + 16);
    if ((ctx->version != 2 && ctx->version != 3) || ctx->n_tensors > 1000000 || ctx->n_kv > 1000000) goto fail;
    printf("[GGUF] v%d, %lld tensors, %lld kv\n", ctx->version,
           (long long)ctx->n_tensors, (long long)ctx->n_kv);

    fail_stage = "metadata";
    for (uint64_t i = 0; i < ctx->n_kv; i++) {
        fail_index = i;
        char key[256], value[256];
        uint32_t type;
        if (read_string(fd, key, sizeof(key), 0) < 0 || read_u32(fd, &type) < 0 || type > GGUF_TYPE_FLOAT64) goto fail;
        if (type == GGUF_TYPE_STRING) {
            if (read_string(fd, value, sizeof(value), 0) < 0) goto fail;
            if (!strcmp(key, "general.name")) copy_text(ctx->name, sizeof(ctx->name), value);
            else if (!strcmp(key, "general.architecture")) copy_text(ctx->arch, sizeof(ctx->arch), value);
        } else if (skip_value(fd, type, key, ctx) < 0) goto fail;
    }

    if (ctx->n_tensors > 0xffffffffULL / sizeof(gguf_tensor_t)) goto fail;
    ctx->tensors = (gguf_tensor_t *)gguf_alloc((uint32_t)(sizeof(gguf_tensor_t) * ctx->n_tensors));
    if (!ctx->tensors) goto fail;
    memset(ctx->tensors, 0, sizeof(gguf_tensor_t) * (uint32_t)ctx->n_tensors);
    fail_stage = "tensor index";
    for (uint64_t i = 0; i < ctx->n_tensors; i++) {
        fail_index = i;
        gguf_tensor_t *t = &ctx->tensors[i];
        uint8_t dims[4], raw[8];
        if (read_string(fd, t->name, sizeof(t->name), 0) < 0 || read_exact(fd, dims, 4) < 0) goto fail;
        t->n_dims = u32le(dims);
        if (!t->n_dims || t->n_dims > 4) goto fail;
        for (uint32_t d = 0; d < t->n_dims; d++) {
            if (read_exact(fd, raw, 8) < 0) goto fail;
            t->shape[d] = u64le(raw);
        }
        if (read_exact(fd, raw, 4) < 0) goto fail;
        t->ggml_type = u32le(raw);
        if (read_exact(fd, raw, 8) < 0) goto fail;
        t->offset = u64le(raw);
    }
    fail_stage = "file/data offsets";
    int pos = lseek(fd, 0, 1);
    if (pos < 0) goto fail;
    ctx->data_offset = ((uint64_t)(uint32_t)pos + ctx->alignment - 1u) & ~((uint64_t)ctx->alignment - 1u);
    if (ctx->data_offset > 0x7fffffffULL || lseek(fd, 0, 2) < 0) goto fail;
    int file_end = lseek(fd, 0, 1);
    if (file_end < 0 || (uint64_t)(uint32_t)file_end < ctx->data_offset) goto fail;
    ctx->data_size = (uint64_t)(uint32_t)file_end - ctx->data_offset;
    fail_stage = "tensor bounds";
    for (uint64_t i = 0; i < ctx->n_tensors; i++) {
        fail_index = i;
        gguf_tensor_t *t = &ctx->tensors[i];
        uint64_t bytes = gguf_tensor_nbytes(t->ggml_type, t->shape, t->n_dims);
        if (!bytes || t->offset > ctx->data_size || bytes > ctx->data_size - t->offset ||
            t->offset % ctx->alignment || ctx->data_offset + t->offset > 0x7fffffffULL) goto fail;
    }
    if (lseek(fd, pos, 0) < 0) goto fail;
    printf("[GGUF] loaded %s (%s), vocab=%d embd=%d layers=%d heads=%d/%d ff=%d\n",
           ctx->name, ctx->arch, ctx->n_vocab, ctx->n_embd, ctx->n_layer, ctx->n_head, ctx->n_head_kv, ctx->n_ff);
    gguf_log_event("[GGUF] metadata and tensor index validated\n");
    return 0;
fail:
    printf("[GGUF] invalid or unsupported GGUF structure\n");
    {
        char message[96];
        char digits[12];
        uint32_t p = 0, n = 0;
        const char *prefix = "[GGUF] parse failed at ";
        while (*prefix) message[p++] = *prefix++;
        while (*fail_stage) message[p++] = *fail_stage++;
        if (fail_index) {
            message[p++] = ' '; message[p++] = 'i'; message[p++] = '=';
            do { digits[n++] = (char)('0' + fail_index % 10); fail_index /= 10; }
            while (fail_index && n < sizeof(digits));
            while (n) message[p++] = digits[--n];
        }
        message[p++] = '\n'; message[p] = 0;
        gguf_log_event(message);
    }
    close_failed(ctx);
    return -1;
}
void gguf_close(gguf_ctx_t *ctx) {
    if (ctx && ctx->fd >= 0) close(ctx->fd);
    if (ctx) ctx->fd = -1;
}
int gguf_get_tensor(gguf_ctx_t *ctx, const char *name, void **data, uint64_t *nbytes) {
    for (uint64_t i = 0; i < ctx->n_tensors; i++) {
        gguf_tensor_t *t = &ctx->tensors[i];
        if (!strcmp(name, t->name)) {
            uint64_t size = gguf_tensor_nbytes(t->ggml_type, t->shape, t->n_dims);
            if (!size) return -1;
            *nbytes = size;
            *data = 0;
            return 0;
        }
    }
    return -1;
}
