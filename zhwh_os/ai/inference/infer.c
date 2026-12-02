/*
 * ai/infer.c — IBM Granite 3.0 Nano Inference Engine
 */
#include "transformer.h"
#include "gguf.h"
#include "matmul.h"
#include <stdint.h>
#include <string.h>

extern void *sbrk(int increment);
extern int lsdisk(const char *path, char *buf, int max);
extern int read(int fd, char *buf, int len);
extern int lseek(int fd, int offset, int whence);

static char *hp = NULL;
static char *hp_end = NULL;
static uint64_t load_total_bytes;
static uint64_t loaded_bytes;
static uint32_t next_progress_percent = 5;

static void log_load_progress(uint32_t percent) {
    char message[40] = "[AI] model loading: ";
    char digits[4];
    int n = 0, p = 20;
    do { digits[n++] = (char)('0' + percent % 10); percent /= 10; } while (percent && n < 3);
    while (n) message[p++] = digits[--n];
    message[p++] = '%'; message[p++] = '\n'; message[p] = 0;
    gguf_log_event(message);
}

void *malloc(int sz) {
    if (sz <= 0) return NULL;
    int aligned = (sz + 15) & ~15;
    if (!hp || hp + aligned > hp_end) {
        int grow = aligned > 4*1024*1024 ? aligned : 4*1024*1024;
        grow = (grow + 4095) & ~4095;
        char *block = (char *)sbrk(grow);
        if (!block) return NULL;
        hp = block;
        hp_end = block + grow;
    }
    void *p = hp;
    hp += aligned;
    return p;
}
void free(void *p) { (void)p; }

extern int printf(const char *fmt, ...);

/* Select the first GGUF-like file reported by the mounted USB filesystem. */
static int find_model_path(char *out, int out_sz) {
    char listing[2048];
    int n = lsdisk("/usb", listing, sizeof(listing));
    if (n <= 0) return -1;
    printf("[AI] /usb:\n%s", listing);
    for (int i = 0; i < n;) {
        char name[128];
        int p = 0;
        while (i < n && listing[i] == '\n') i++;
        while (i < n && listing[i] != '\n' && listing[i] != ' ' && p < (int)sizeof(name)-1)
            name[p++] = listing[i++];
        name[p] = 0;
        while (i < n && listing[i] != '\n') i++;
        if (p >= 4) {
            int a = p - 4;
            int short_ggu = name[a] == '.' &&
                (name[p-1] == 'U' || name[p-1] == 'u') &&
                (name[p-2] == 'G' || name[p-2] == 'g') &&
                (name[p-3] == 'G' || name[p-3] == 'g');
            int long_gguf = p >= 5 && name[p-5] == '.' &&
                (name[p-4] == 'G' || name[p-4] == 'g') &&
                (name[p-3] == 'G' || name[p-3] == 'g') &&
                (name[p-2] == 'U' || name[p-2] == 'u') &&
                (name[p-1] == 'F' || name[p-1] == 'f');
            if (short_ggu || long_gguf) {
                int q = 0;
                const char *prefix = "/usb/";
                while (prefix[q] && q < out_sz-1) { out[q] = prefix[q]; q++; }
                for (int j = 0; j < p && q < out_sz-1; j++) out[q++] = name[j];
                out[q] = 0;
                return 0;
            }
        }
        if (i < n) i++;
    }
    return -1;
}

/* Minimal snprintf for tensor name formatting */
static void fmt_name(char *buf, int sz, const char *pfx, int num, const char *sfx) {
    int p = 0;
    while (*pfx && p < sz-1) buf[p++] = *pfx++;
    if (num >= 100)  { buf[p++] = '0' + num/100; num %= 100; }
    if (num >= 10)   { buf[p++] = '0' + num/10;  num %= 10; }
    buf[p++] = '0' + num;
    while (*sfx && p < sz-1) buf[p++] = *sfx++;
    buf[p] = 0;
}

/* Load weight tensor from GGUF file by name */
static int load_tensor(gguf_ctx_t *ctx, const char *name, void **ptr,
                       uint32_t *loaded_type) {
    for (uint64_t i = 0; i < ctx->n_tensors; i++) {
        gguf_tensor_t *t = &ctx->tensors[i];
        int m = 1, j = 0;
        while (name[j] && t->name[j] && j < 127) { if (name[j] != t->name[j]) { m = 0; break; } j++; }
        if (!m || name[j] || t->name[j]) continue;

        uint64_t bytes = gguf_tensor_nbytes(t->ggml_type, t->shape, t->n_dims);
        if (!bytes || bytes > 0x7fffffffULL) {
            printf("[AI] unsupported tensor type/size: %s type=%d\n", name, t->ggml_type);
            return -1;
        }
        if (t->ggml_type != 12 && t->ggml_type != 14 &&
            t->ggml_type != 0 && t->ggml_type != 1) {
            printf("[AI] unsupported tensor type: %s type=%d\n", name, t->ggml_type);
            return -1;
        }
        int sz = (int)bytes;

        *ptr = malloc(sz);
        if (!*ptr) return -1;
        if (loaded_type) *loaded_type = t->ggml_type;
        if (ctx->fd != -1) {
            int fd = ctx->fd;
            printf("[AI] loading %s (%d bytes)\n", name, sz);
            uint64_t absolute_offset = ctx->data_offset + t->offset;
            if (absolute_offset > 0x7fffffffULL) return -1;
            if (lseek(fd, (int)absolute_offset, 0) < 0) return -1;
            int done = 0;
            while (done < sz) {
                int got = read(fd, (char *)*ptr + done, sz - done);
                if (got <= 0) return -1;
                done += got;
                loaded_bytes += (uint32_t)got;
                if (load_total_bytes && loaded_bytes * 100u >=
                    load_total_bytes * next_progress_percent) {
                    printf("[AI] model loading: %u%% (%u/%u MiB)\n",
                           next_progress_percent,
                           (uint32_t)(loaded_bytes >> 20),
                           (uint32_t)(load_total_bytes >> 20));
                    log_load_progress(next_progress_percent);
                    next_progress_percent += 5;
                }
            }
        }
        return 0;
    }
    return -1;
}

int main(int argc, char **argv) {
    printf("[AI] IBM Granite 3.0 Nano Inference\n");
    const char *prompt = "Hello";
    if (argc > 1 && argv[1] && argv[1][0])
        prompt = argv[1];
    else if (argc > 0 && argv[0] && argv[0][0])
        prompt = argv[0];
    printf("[AI] prompt: %s\n", prompt);

    char model_path[160];
    if (find_model_path(model_path, sizeof(model_path)) < 0) {
        printf("[AI] no GGUF model found under /usb\n");
        return -1;
    }
    printf("[AI] model: %s\n", model_path);
    gguf_ctx_t ctx;
    if (gguf_open(model_path, &ctx) < 0) {
        printf("[AI] model open failed: %s\n", model_path);
        return -1;
    }

    model_t m = {0};
    if (ctx.n_vocab != 49155 || ctx.n_embd != 2048 || ctx.n_head != 32 ||
        ctx.n_head_kv != 8 || ctx.n_layer != 40 || ctx.n_ff != 8192 ||
        ctx.n_ctx != 4096 || strcmp(ctx.arch, "granite")) {
        printf("[AI] unsupported model metadata/configuration\n");
        gguf_close(&ctx);
        return -1;
    }
    m.n_vocab   = (int)ctx.n_vocab;
    m.n_embd    = (int)ctx.n_embd;
    m.n_head    = (int)ctx.n_head;
    m.n_head_kv = (int)ctx.n_head_kv;
    m.n_layer   = (int)ctx.n_layer;
    m.n_ff      = (int)ctx.n_ff;
    m.n_ctx     = 256;
    m.eos_token_id = (int)ctx.eos_token_id;
    m.norm_eps  = ctx.f_norm_eps > 0.0f ? ctx.f_norm_eps : 1.0e-5f;
    m.rope_theta = ctx.f_rope_theta > 0.0f ? ctx.f_rope_theta : 10000.0f;
    m.embedding_scale = ctx.f_embedding_scale > 0.0f ? ctx.f_embedding_scale : 1.0f;
    m.residual_scale = ctx.f_residual_scale > 0.0f ? ctx.f_residual_scale : 1.0f;
    m.logit_scale = ctx.f_logit_scale > 0.0f ? ctx.f_logit_scale : 1.0f;

    load_total_bytes = 0;
    for (uint64_t i = 0; i < ctx.n_tensors; ++i)
        load_total_bytes += gguf_tensor_nbytes(ctx.tensors[i].ggml_type,
                                                ctx.tensors[i].shape,
                                                ctx.tensors[i].n_dims);
    loaded_bytes = 0;
    next_progress_percent = 5;
    struct ai_mem_stats_local { uint32_t total_pages, free_pages, used_pages; } mem;
    int mem_rc;
    __asm__ volatile("int $0x80" : "=a"(mem_rc) : "a"(4), "b"(&mem) : "memory");
    if (mem_rc == 0) {
        uint64_t available = (uint64_t)mem.free_pages * 4096u;
        uint64_t required = load_total_bytes + 64u * 1024u * 1024u;
        if (available < required) {
            printf("[AI] insufficient RAM: need about %u MiB plus runtime, free %u MiB\n",
                   (uint32_t)(load_total_bytes >> 20),
                   (uint32_t)(available >> 20));
            gguf_close(&ctx);
            return -1;
        }
    }

    printf("[AI] %d layers, d=%d, vocab=%d\n", m.n_layer, m.n_embd, m.n_vocab);

    /* Allocate per-layer weight arrays */
    m.attn_norm = malloc(m.n_layer * sizeof(void*));
    m.attn_q    = malloc(m.n_layer * sizeof(void*));
    m.attn_k    = malloc(m.n_layer * sizeof(void*));
    m.attn_v    = malloc(m.n_layer * sizeof(void*));
    m.attn_o    = malloc(m.n_layer * sizeof(void*));
    m.ffn_norm  = malloc(m.n_layer * sizeof(void*));
    m.ffn_gate  = malloc(m.n_layer * sizeof(void*));
    m.ffn_up    = malloc(m.n_layer * sizeof(void*));
    m.ffn_down  = malloc(m.n_layer * sizeof(void*));
    m.attn_norm_type = malloc(m.n_layer * sizeof(uint32_t));
    m.attn_q_type = malloc(m.n_layer * sizeof(uint32_t));
    m.attn_k_type = malloc(m.n_layer * sizeof(uint32_t));
    m.attn_v_type = malloc(m.n_layer * sizeof(uint32_t));
    m.attn_o_type = malloc(m.n_layer * sizeof(uint32_t));
    m.ffn_norm_type = malloc(m.n_layer * sizeof(uint32_t));
    m.ffn_gate_type = malloc(m.n_layer * sizeof(uint32_t));
    m.ffn_up_type = malloc(m.n_layer * sizeof(uint32_t));
    m.ffn_down_type = malloc(m.n_layer * sizeof(uint32_t));
    if (!m.attn_norm || !m.attn_q || !m.attn_k || !m.attn_v || !m.attn_o ||
        !m.ffn_norm || !m.ffn_gate || !m.ffn_up || !m.ffn_down ||
        !m.attn_norm_type || !m.attn_q_type || !m.attn_k_type ||
        !m.attn_v_type || !m.attn_o_type || !m.ffn_norm_type ||
        !m.ffn_gate_type || !m.ffn_up_type || !m.ffn_down_type) {
        printf("[AI] unable to allocate tensor tables\n");
        gguf_close(&ctx);
        return -1;
    }

    /* Load weights */
    if (load_tensor(&ctx, "token_embd.weight", &m.tok_embeddings, &m.tok_embeddings_type) < 0 ||
        load_tensor(&ctx, "output_norm.weight", &m.output_norm, &m.output_norm_type) < 0 ||
        load_tensor(&ctx, "output.weight", &m.output_weight, &m.output_weight_type) < 0) {
        gguf_close(&ctx);
        return -1;
    }

    char name[128];
    for (int l = 0; l < m.n_layer; l++) {
        fmt_name(name, sizeof(name), "blk.", l, ".attn_norm.weight");    if (load_tensor(&ctx, name, &m.attn_norm[l], &m.attn_norm_type[l]) < 0) goto load_fail;
        fmt_name(name, sizeof(name), "blk.", l, ".attn_q.weight");       if (load_tensor(&ctx, name, &m.attn_q[l], &m.attn_q_type[l]) < 0) goto load_fail;
        fmt_name(name, sizeof(name), "blk.", l, ".attn_k.weight");       if (load_tensor(&ctx, name, &m.attn_k[l], &m.attn_k_type[l]) < 0) goto load_fail;
        fmt_name(name, sizeof(name), "blk.", l, ".attn_v.weight");       if (load_tensor(&ctx, name, &m.attn_v[l], &m.attn_v_type[l]) < 0) goto load_fail;
        fmt_name(name, sizeof(name), "blk.", l, ".attn_output.weight");  if (load_tensor(&ctx, name, &m.attn_o[l], &m.attn_o_type[l]) < 0) goto load_fail;
        fmt_name(name, sizeof(name), "blk.", l, ".ffn_norm.weight");     if (load_tensor(&ctx, name, &m.ffn_norm[l], &m.ffn_norm_type[l]) < 0) goto load_fail;
        fmt_name(name, sizeof(name), "blk.", l, ".ffn_gate.weight");     if (load_tensor(&ctx, name, &m.ffn_gate[l], &m.ffn_gate_type[l]) < 0) goto load_fail;
        fmt_name(name, sizeof(name), "blk.", l, ".ffn_up.weight");       if (load_tensor(&ctx, name, &m.ffn_up[l], &m.ffn_up_type[l]) < 0) goto load_fail;
        fmt_name(name, sizeof(name), "blk.", l, ".ffn_down.weight");     if (load_tensor(&ctx, name, &m.ffn_down[l], &m.ffn_down_type[l]) < 0) goto load_fail;
    }

    printf("[AI] weights loaded, init model...\n");
    if (model_init(&m) < 0) {
        printf("[AI] KV cache allocation failed\n");
        return -1;
    }

    char chat_prompt[768];
    const char *prefix = "<|start_of_role|>user<|end_of_role|>";
    const char *suffix = "<|end_of_text|>\n<|start_of_role|>assistant<|end_of_role|>";
    int plen = 0;
    while (*prefix) chat_prompt[plen++] = *prefix++;
    for (int i = 0; prompt[i] && plen < (int)sizeof(chat_prompt) - 96; ++i)
        chat_prompt[plen++] = prompt[i];
    while (*suffix && plen < (int)sizeof(chat_prompt) - 1) chat_prompt[plen++] = *suffix++;
    chat_prompt[plen] = 0;

    int tokens[1024];
    int n = gguf_tokenize(&ctx, chat_prompt, tokens, 1024 - 128);
    if (n <= 0) {
        printf("[AI] tokenizer failed (GGUF BPE metadata/prompt unsupported)\n");
        gguf_close(&ctx);
        return -1;
    }
    printf("[AI] prompt encoded as %d Granite tokens; generating...\n", n);
    int generated = model_generate(&m, tokens, n, 96, 0.0f);
    if (generated < 0) {
        printf("[AI] generation failed\n");
        gguf_close(&ctx);
        return -1;
    }
    char response[8192];
    int response_len = gguf_decode_tokens(&ctx, tokens + n, generated,
                                          response, sizeof(response));
    if (response_len < 0) {
        printf("[AI] response token decoding failed\n");
        gguf_close(&ctx);
        return -1;
    }
    printf("[AI] %s\n", response);

    model_free(&m);
    gguf_close(&ctx);
    return 0;
load_fail:
    printf("[AI] required model tensor could not be loaded\n");
    gguf_close(&ctx);
    return -1;
}
