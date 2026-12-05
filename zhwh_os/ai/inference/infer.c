/*
 * ai/infer.c — IBM Granite 3.0 Nano Inference Engine
 */
#include "transformer.h"
#include "gguf.h"
#include "matmul.h"
#include "../../user/libuser.h"
#include <stdint.h>
#ifdef AI_INFERENCE_AGENT
#include "../../ai/agent/include/agent.h"
#elif defined(AI_INFERENCE_DESKTOP)
struct ai_mem_stats { uint32_t total_pages, free_pages, used_pages; };
extern int ai_get_mem_stats(struct ai_mem_stats *stats);
#else
struct ai_mem_stats { uint32_t total_pages, free_pages, used_pages; };
static int ai_get_mem_stats(struct ai_mem_stats *stats) { (void)stats; return -1; }
#endif

extern void *sbrk(int increment);
extern int lsdisk(const char *path, char *buf, int max);
extern int read(int fd, char *buf, int len);
extern int lseek(int fd, int offset, int whence);
#ifndef AI_INFERENCE_AGENT
static int inference_getchar(void) {
    int value;
    __asm__ volatile ("int $0x80" : "=a"(value) : "a"(7) : "memory", "cc");
    return value;
}
static void inference_putchar(char c) {
    __asm__ volatile ("int $0x80" : : "a"(8), "b"((int)c) : "memory", "cc");
}
#define sys_getchar inference_getchar
#define sys_putchar inference_putchar
#endif
static char *hp = NULL;
static char *hp_end = NULL;
void *malloc(int sz);
void free(void *ptr);
#define AI_FREE(p) free(p)

#define AI_LINE_MAX 192
static uint64_t load_total_bytes;
static uint64_t loaded_bytes;
static uint32_t next_progress_percent = 5;
static void (*load_progress_callback)(uint32_t percent);
/* Keep each synchronous VFS/USB read short so the desktop pump can service
 * mouse input and refresh the live log between reads. */
static char ai_test_read_buffer[4 * 1024];
static model_t desktop_model;
static gguf_ctx_t desktop_gguf;
static int desktop_model_loaded;

static int text_equal(const char *a, const char *b) {
    while (*a && *b && *a == *b) { ++a; ++b; }
    return *a == 0 && *b == 0;
}

static void fmt_name(char *buf, int sz, const char *pfx, int num, const char *sfx);
static int load_tensor(gguf_ctx_t *ctx, const char *name, void **ptr, uint32_t *loaded_type);
static int model_load_weights(gguf_ctx_t *ctx, model_t *m);

struct ai_emit_context {
    const gguf_ctx_t *gguf;
    char *history;
    int history_capacity;
};
static void ai_emit_token(int token_id, void *opaque);
static int append_text(char *dst, int capacity, int *used, const char *src);
static int run_chat(model_t *m, gguf_ctx_t *ctx);

static void ai_log_text(const char *prefix, const char *value) {
    char message[256];
    int p = 0;
    while (*prefix && p < (int)sizeof(message) - 2) message[p++] = *prefix++;
    if (value)
        while (*value && p < (int)sizeof(message) - 2) message[p++] = *value++;
    message[p++] = '\n'; message[p] = 0;
    gguf_log_event(message);
}

/* Persist a diagnostic checkpoint only at an I/O boundary, never from a
 * FAT32/USB read callback. This preserves evidence if the following open or
 * read stalls before the desktop can return to its normal save path. */
static int ai_log_save_checkpoint(void) {
    int result;
    __asm__ volatile("int $0x80"
        : "=a"(result)
        : "a"(92)
        : "memory", "cc");
    return result;
}

int model_load_gguf(const char *path, model_t *model, gguf_ctx_t *ctx) {
    if (!path || !model || !ctx) return -1;
    memset(model, 0, sizeof(*model));
    gguf_log_event("[AI] saving diagnostic checkpoint before GGUF open\n");
    if (ai_log_save_checkpoint() == 0)
        gguf_log_event("[AI] pre-open diagnostic checkpoint saved\n");
    else
        gguf_log_event("[AI] pre-open diagnostic checkpoint failed\n");
    if (gguf_open(path, ctx) < 0) return -1;
    if (ctx->n_vocab != 49155 || ctx->n_embd != 2048 || ctx->n_head != 32 ||
        ctx->n_head_kv != 8 || ctx->n_layer != 40 || ctx->n_ff != 8192 ||
        ctx->n_ctx != 4096 || !text_equal(ctx->arch, "granite")) {
        printf("[AI] unsupported model metadata/configuration\n");
        gguf_log_event("[AI] rejected: unsupported Granite metadata/configuration\n");
        gguf_close(ctx);
        return -1;
    }
    load_total_bytes = 0;
    for (uint64_t i = 0; i < ctx->n_tensors; ++i)
        load_total_bytes += gguf_tensor_nbytes(ctx->tensors[i].ggml_type,
                                               ctx->tensors[i].shape,
                                               ctx->tensors[i].n_dims);
    loaded_bytes = 0;
    next_progress_percent = 5;
    struct ai_mem_stats stats;
    if (ai_get_mem_stats(&stats) == 0) {
        uint64_t available = (uint64_t)stats.free_pages * 4096u;
        if (available < load_total_bytes + (uint64_t)128 * 1024 * 1024) {
            printf("[AI] insufficient RAM: need %u MiB weights plus runtime\n",
                   (uint32_t)(load_total_bytes >> 20));
            gguf_log_event("[AI] rejected: insufficient free RAM for weights plus runtime\n");
            gguf_close(ctx);
            return -1;
        }
    }
    printf("[AI] loading Granite weights (%u MiB)...\n",
           (uint32_t)(load_total_bytes >> 20));
    gguf_log_event("[AI] metadata accepted; loading tensors\n");
    if (model_load_weights(ctx, model) < 0) {
        gguf_log_event("[AI] failed while loading model tensors\n");
        gguf_close(ctx);
        return -1;
    }
    gguf_log_event("[AI] tensors loaded; initializing inference cache\n");
    if (model_init(model) < 0) {
        gguf_log_event("[AI] inference cache initialization failed\n");
        gguf_close(ctx);
        return -1;
    }
    gguf_log_event("[AI] model load and initialization complete\n");
    return 0;
}

static void log_load_progress(uint32_t percent) {
    char message[40] = "[AI] model loading: ";
    char digits[4];
    int n = 0, p = 20;
    do { digits[n++] = (char)('0' + percent % 10); percent /= 10; } while (percent && n < 3);
    while (n) message[p++] = digits[--n];
    message[p++] = '%'; message[p++] = '\n'; message[p] = 0;
    gguf_log_event(message);
}

/* Select the first GGUF-like file reported by the mounted USB filesystem. */
static int find_model_path(char *out, int out_sz) {
    char listing[2048];
    int n = lsdisk("/usb", listing, sizeof(listing));
    if (n <= 0) {
        ai_log_text("[AI] /usb listing failed, result=", n < 0 ? "error" : "empty");
        return -1;
    }
    printf("[AI] /usb:\n%s", listing);
    gguf_log_event("[AI] /usb directory entries:\n");
    for (int i = 0; i < n;) {
        char name[128];
        int p = 0;
        while (i < n && listing[i] == '\n') i++;
        while (i < n && listing[i] != '\n' && listing[i] != ' ' && p < (int)sizeof(name)-1)
            name[p++] = listing[i++];
        name[p] = 0;
        while (i < n && listing[i] != '\n' && listing[i] != '\r') i++;
        if (p) ai_log_text("[AI] /usb entry: ", name);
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
                ai_log_text("[AI] selected model path: ", out);
                return 0;
            }
        }
        if (i < n) i++;
    }
    gguf_log_event("[AI] no .gguf/.ggu file found in /usb listing\n");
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
            ai_log_text("[AI] unsupported tensor size/type: ", name);
            return -1;
        }
        if (t->ggml_type != 12 && t->ggml_type != 14 &&
            t->ggml_type != 0 && t->ggml_type != 1) {
            printf("[AI] unsupported tensor type: %s type=%d\n", name, t->ggml_type);
            ai_log_text("[AI] unsupported tensor encoding: ", name);
            return -1;
        }
        int sz = (int)bytes;

        *ptr = malloc(sz);
        if (!*ptr) {
            ai_log_text("[AI] allocation failed for tensor: ", name);
            return -1;
        }
        if (loaded_type) *loaded_type = t->ggml_type;
        if (ctx->fd != -1) {
            int fd = ctx->fd;
            printf("[AI] loading %s (%d bytes)\n", name, sz);
            uint64_t absolute_offset = ctx->data_offset + t->offset;
            /* SYS_LSEEK takes a signed 32-bit offset, while GGUF v3 files can
             * exceed 2 GiB. Read forward from the beginning to reach tensors. */
            char discard[4096];
            if (lseek(fd, 0, 0) < 0) {
                ai_log_text("[AI] seek-to-start failed for tensor: ", name);
                return -1;
            }
            uint64_t skipped = 0;
            while (skipped < absolute_offset) {
                int chunk = absolute_offset - skipped > sizeof(discard)
                          ? (int)sizeof(discard) : (int)(absolute_offset - skipped);
                int got = read(fd, discard, chunk);
                if (got <= 0) {
                    ai_log_text("[AI] seek/read failed before tensor payload: ", name);
                    return -1;
                }
                skipped += (uint32_t)got;
                if (load_progress_callback) {
                    uint32_t percent = load_total_bytes
                        ? (uint32_t)((loaded_bytes * 100u) / load_total_bytes) : 0;
                    percent = (percent / 1u) * 1u;
                    load_progress_callback(percent);
                }
            }
            int done = 0;
            while (done < sz) {
                int got = read(fd, (char *)*ptr + done, sz - done);
                if (got <= 0) {
                    ai_log_text("[AI] payload read failed for tensor: ", name);
                    return -1;
                }
                done += got;
                loaded_bytes += (uint32_t)got;
                if (load_progress_callback) {
                    uint32_t percent = load_total_bytes
                        ? (uint32_t)((loaded_bytes * 100u) / load_total_bytes) : 0;
                    percent = (percent / 1u) * 1u;
                    if (percent > 95) percent = 95;
                    load_progress_callback(percent);
                }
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
    ai_log_text("[AI] required tensor missing from GGUF: ", name);
    return -1;
}

static int run_chat(model_t *m, gguf_ctx_t *ctx) {
    char line[AI_LINE_MAX], history[2048];
    int tokens[256];
    history[0] = 0;
    printf("\n[AI] Granite ready. Type /exit to return to Agent.\n");
    for (;;) {
        int length = 0;
        printf("\nYou> ");
        for (;;) {
            int c = sys_getchar();
            if (c < 0) continue;
            if (c == '\r' || c == '\n') { sys_putchar('\n'); break; }
            if ((c == 8 || c == 127) && length) {
                --length; sys_putchar('\b'); sys_putchar(' '); sys_putchar('\b');
            } else if (c >= 32 && c <= 126 && length < (int)sizeof(line) - 1) {
                line[length++] = (char)c; sys_putchar((char)c);
            }
        }
        line[length] = 0;
        if (text_equal(line, "/exit") || text_equal(line, "exit")) break;
        if (!length) continue;

        char prompt[AI_LINE_MAX + 2300];
        int used = 0;
        append_text(prompt, sizeof(prompt), &used,
            "<|start_of_role|>system<|end_of_role|>You are Hillson OS AI Assistant. Answer helpfully and concisely.<|end_of_text|>\n");
        if (history[0]) {
            append_text(prompt, sizeof(prompt), &used, "<|start_of_role|>assistant<|end_of_role|>");
            append_text(prompt, sizeof(prompt), &used, history);
            append_text(prompt, sizeof(prompt), &used, "<|end_of_text|>\n");
        }
        append_text(prompt, sizeof(prompt), &used, "<|start_of_role|>user<|end_of_role|>");
        append_text(prompt, sizeof(prompt), &used, line);
        append_text(prompt, sizeof(prompt), &used,
            "<|end_of_text|>\n<|start_of_role|>assistant<|end_of_role|>");
        int count = gguf_tokenize(ctx, prompt, tokens, 160);
        if (count <= 0 || count + 64 > m->n_ctx || m->cache_pos + count + 64 > m->n_ctx) {
            printf("[AI] context window reset\n"); history[0] = 0; m->cache_pos = 0;
            continue;
        }
        int h = (int)strlen(history);
        if (h && h < (int)sizeof(history) - length - 10)
            append_text(history, sizeof(history), &h, "\nUser: ");
        else { h = 0; history[0] = 0; }
        append_text(history, sizeof(history), &h, line);
        printf("\nAssistant> ");
        struct ai_emit_context output = { ctx, history, sizeof(history) };
        if (model_generate_stream(m, tokens, count, 64, (int)ctx->eos_token_id,
                                  ai_emit_token, &output) < 0) {
            printf("\n[AI] generation failed\n"); history[0] = 0; m->cache_pos = 0;
        } else printf("\n");
    }
    return 0;
}

static int model_load_weights(gguf_ctx_t *ctx, model_t *m) {
    m->n_vocab=(int)ctx->n_vocab; m->n_embd=(int)ctx->n_embd;
    m->n_head=(int)ctx->n_head; m->n_head_kv=(int)ctx->n_head_kv;
    m->n_layer=(int)ctx->n_layer; m->n_ff=(int)ctx->n_ff; m->n_ctx=256;
    m->eos_token_id=(int)ctx->eos_token_id;
    m->norm_eps=ctx->f_norm_eps>0?ctx->f_norm_eps:1.0e-5f;
    m->rope_theta=ctx->f_rope_theta>0?ctx->f_rope_theta:10000.0f;
    m->embedding_scale=ctx->f_embedding_scale>0?ctx->f_embedding_scale:1.0f;
    m->residual_scale=ctx->f_residual_scale>0?ctx->f_residual_scale:1.0f;
    m->logit_scale=ctx->f_logit_scale>0?ctx->f_logit_scale:1.0f;
#define ALLOC(f,t) do { m->f=malloc(m->n_layer*sizeof(t)); if(!m->f)return -1; } while(0)
    ALLOC(attn_norm,void*); ALLOC(attn_q,void*); ALLOC(attn_k,void*); ALLOC(attn_v,void*); ALLOC(attn_o,void*);
    ALLOC(ffn_norm,void*); ALLOC(ffn_gate,void*); ALLOC(ffn_up,void*); ALLOC(ffn_down,void*);
    ALLOC(attn_norm_type,uint32_t); ALLOC(attn_q_type,uint32_t); ALLOC(attn_k_type,uint32_t);
    ALLOC(attn_v_type,uint32_t); ALLOC(attn_o_type,uint32_t); ALLOC(ffn_norm_type,uint32_t);
    ALLOC(ffn_gate_type,uint32_t); ALLOC(ffn_up_type,uint32_t); ALLOC(ffn_down_type,uint32_t);
#undef ALLOC
    if(load_tensor(ctx,"token_embd.weight",&m->tok_embeddings,&m->tok_embeddings_type)<0 ||
       load_tensor(ctx,"output_norm.weight",&m->output_norm,&m->output_norm_type)<0 ||
       load_tensor(ctx,"output.weight",&m->output_weight,&m->output_weight_type)<0)return -1;
    char name[128];
    for(int l=0;l<m->n_layer;++l){
#define L(f,s,t) do{fmt_name(name,sizeof(name),"blk.",l,s);if(load_tensor(ctx,name,&m->f[l],&m->t[l])<0)return -1;}while(0)
        L(attn_norm,".attn_norm.weight",attn_norm_type); L(attn_q,".attn_q.weight",attn_q_type);
        L(attn_k,".attn_k.weight",attn_k_type); L(attn_v,".attn_v.weight",attn_v_type);
        L(attn_o,".attn_output.weight",attn_o_type); L(ffn_norm,".ffn_norm.weight",ffn_norm_type);
        L(ffn_gate,".ffn_gate.weight",ffn_gate_type); L(ffn_up,".ffn_up.weight",ffn_up_type);
        L(ffn_down,".ffn_down.weight",ffn_down_type);
#undef L
    }
    return 0;
}

static void ai_emit_token(int token_id, void *opaque) {
    struct ai_emit_context *c=opaque; char text[32];
    int n=gguf_decode_token(c->gguf,token_id,text,sizeof(text));
    for(int i=0;i<n;++i)printf("%c",text[i]);
    int used=(int)strlen(c->history);
    for(int i=0;i<n && used<c->history_capacity-1;++i)c->history[used++]=text[i];
    c->history[used]=0;
}

static int append_text(char *dst,int capacity,int *used,const char *src) {
    while(*src){if(*used>=capacity-1)return -1;dst[(*used)++]=*src++;}
    dst[*used]=0;return 0;
}

int ai_inference_main(int argc, char **argv) {
    printf("[AI] IBM Granite 3.0 Nano Inference\n");
    char model_path[160];
    if (find_model_path(model_path, sizeof(model_path)) < 0) {
        printf("[AI] no GGUF model found under /usb\n");
        return -1;
    }
    printf("[AI] model: %s\n", model_path);
    gguf_ctx_t ctx;
    model_t m;
    if (model_load_gguf(model_path, &m, &ctx) < 0) return -1;
    run_chat(&m, &ctx);
#ifndef AI_INFERENCE_AGENT
    model_free(&m);
#endif
    gguf_close(&ctx);
    (void)argc;
    (void)argv;
    return 0;
}

int ai_inference_model_is_loaded(void) {
    return desktop_model_loaded;
}

int ai_inference_load_model(void (*progress)(uint32_t percent)) {
    if (desktop_model_loaded) return 0;
    char model_path[160];
    load_progress_callback = progress;
    gguf_log_event("[AI] desktop load request started\n");
    if (find_model_path(model_path, sizeof(model_path)) < 0) {
        printf("[AI] no GGUF model found under /usb\n");
        gguf_log_event("[AI] model discovery failed\n");
        load_progress_callback = 0;
        return -1;
    }
    printf("[AI] model: %s\n", model_path);
    if (model_load_gguf(model_path, &desktop_model, &desktop_gguf) < 0) {
        gguf_log_event("[AI] model load request failed\n");
        load_progress_callback = 0;
        return -1;
    }
    desktop_model_loaded = 1;
    gguf_log_event("[AI] desktop model is resident\n");
    load_progress_callback = 0;
    return 0;
}

/* Stream a bounded prefix from the selected model without retaining weights.
 * Intended for repeated USB/FAT32 stability checks from the desktop. */
int ai_inference_test_load_model(uint32_t max_bytes,
                                 void (*progress)(uint32_t percent)) {
    if (max_bytes == 0) return -1;
    char model_path[160];
    /* Paint the test state before any synchronous USB enumeration/open call,
     * so the user can distinguish the bounded test from a full model load. */
    gguf_log_event("[AI-TEST] bounded model read test started\n");
    if (progress) progress(0);
    gguf_log_event("[AI-TEST] discovering model in /usb\n");
    if (progress) progress(0);
    if (find_model_path(model_path, sizeof(model_path)) < 0) {
        gguf_log_event("[AI-TEST] model discovery failed\n");
        if (progress) progress(0);
        return -1;
    }
    gguf_log_event("[AI-TEST] model discovered; opening file\n");
    if (progress) progress(0);

    /* This is deliberately before open(): if FAT32 directory lookup stalls,
     * the preceding discovery/USB trace is still available on the USB disk. */
    gguf_log_event("[AI-TEST] saving pre-open diagnostic checkpoint\n");
    if (ai_log_save_checkpoint() == 0)
        gguf_log_event("[AI-TEST] pre-open checkpoint saved\n");
    else
        gguf_log_event("[AI-TEST] pre-open checkpoint failed\n");

    int fd = open(model_path, O_RDONLY);
    if (fd < 0) {
        gguf_log_event("[AI-TEST] model open failed\n");
        if (progress) progress(0);
        return -1;
    }
    gguf_log_event("[AI-TEST] model open returned a valid handle\n");
    if (progress) progress(0);
    uint32_t total = 0;
    uint32_t magic = 0;
    int status = 0;
    while (total < max_bytes) {
        uint32_t want = max_bytes - total;
        if (want > sizeof(ai_test_read_buffer)) want = sizeof(ai_test_read_buffer);
        if (total == 0) {
            gguf_log_event("[AI-TEST] issuing first model read\n");
            if (progress) progress(0);
        }
        int got = read(fd, ai_test_read_buffer, (int)want);
        if (total == 0) {
            gguf_log_event(got < 0 ? "[AI-TEST] first model read returned error\n" :
                           got == 0 ? "[AI-TEST] first model read returned EOF\n" :
                                      "[AI-TEST] first model read returned data\n");
            if (progress) progress(0);
        }
        if (got < 0) { status = -1; break; }
        if (got == 0) break;
        if (total == 0) {
            if (got < 4) { status = -1; break; }
            memcpy(&magic, ai_test_read_buffer, sizeof(magic));
            if (magic != GGUF_MAGIC) { status = -1; break; }
        }
        total += (uint32_t)got;
        if (progress) {
            uint32_t percent = (uint32_t)(((uint64_t)total * 100u) / max_bytes);
            if (percent > 100) percent = 100;
            /* Pump mouse events between bounded reads; the desktop redraws
             * only when this integer percentage changes. */
            progress(percent);
        }
    }
    close(fd);
    if (status == 0 && total >= 4) {
        if (progress) progress(100);
        printf("[AI-TEST] read %u bytes from %s; GGUF magic OK\n", total, model_path);
        gguf_log_event("[AI-TEST] bounded model read test passed\n");
        return 0;
    }
    printf("[AI-TEST] read test failed after %u bytes\n", total);
    gguf_log_event("[AI-TEST] bounded model read test failed\n");
    return -1;
}

void *malloc(int sz) {
    if (sz <= 0) return NULL;
    int aligned = (sz + 15) & ~15;
    if (!hp || hp + aligned > hp_end) {
        int grow = aligned > 4 * 1024 * 1024 ? aligned : 4 * 1024 * 1024;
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
