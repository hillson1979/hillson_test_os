/* transformer.c — Granite model forward pass */
#include "transformer.h"
#include "matmul.h"
#include <stdint.h>

extern void *malloc(int sz);
#ifdef AI_INFERENCE_AGENT
extern void free(void *p);
#else
extern void free(void *p);
#endif
#define MODEL_FREE(p) free(p)

static uint16_t f32_to_f16(float value) {
    union { float f; uint32_t u; } v = { value };
    uint32_t sign = (v.u >> 16) & 0x8000;
    int exp = (int)((v.u >> 23) & 0xff) - 112;
    uint32_t mant = v.u & 0x7fffff;
    if (exp <= 0) return (uint16_t)sign;
    if (exp >= 31) return (uint16_t)(sign | 0x7c00);
    return (uint16_t)(sign | ((uint32_t)exp << 10) | (mant >> 13));
}

static float f16_to_f32(uint16_t value) {
    uint32_t sign = ((uint32_t)value & 0x8000) << 16;
    uint32_t exp = (value >> 10) & 0x1f;
    uint32_t mant = value & 0x3ff;
    union { uint32_t u; float f; } v;
    if (exp == 0) v.u = sign;
    else if (exp == 31) v.u = sign | 0x7f800000 | (mant << 13);
    else v.u = sign | ((exp + 112) << 23) | (mant << 13);
    return v.f;
}

static uint32_t ggml_row_bytes(int type, int elements) {
    if (type == 12) return (uint32_t)(elements / 256) * 144u;
    if (type == 14) return (uint32_t)(elements / 256) * 210u;
    if (type == 0) return (uint32_t)elements * 4u;
    if (type == 1) return (uint32_t)elements * 2u;
    return 0;
}
/* printf, expf, sqrtf etc — linked from matmul.c and OS libc */

int model_init(model_t *m) {
    int head_dim = m->n_embd / m->n_head;

    /* Allocate KV cache: [n_layer][n_ctx, n_head_kv * head_dim] */
    m->k_cache = malloc(m->n_layer * sizeof(uint16_t*));
    m->v_cache = malloc(m->n_layer * sizeof(uint16_t*));
    if (!m->k_cache || !m->v_cache) return -1;
    for (int i = 0; i < m->n_layer; i++) {
        m->k_cache[i] = malloc(m->n_ctx * m->n_head_kv * head_dim * sizeof(uint16_t));
        m->v_cache[i] = malloc(m->n_ctx * m->n_head_kv * head_dim * sizeof(uint16_t));
        if (!m->k_cache[i] || !m->v_cache[i]) return -1;
    }
    m->cache_pos = 0;
    return 0;
}

void model_free(model_t *m) {
    for (int i = 0; i < m->n_layer; i++) { MODEL_FREE(m->k_cache[i]); MODEL_FREE(m->v_cache[i]); }
    MODEL_FREE(m->k_cache); MODEL_FREE(m->v_cache);
}

/* ================================================================
 * Single-head attention
 * ================================================================ */
static void attention_layer(model_t *m, int layer, const float *x, float *out,
                             int n_tokens, int head_dim, int n_head, int n_kv_head) {
    int n_groups = n_head / n_kv_head;  /* GQA: group query heads */
    int dim = n_head * head_dim;

    /* Allocate scratch space for Q, K, V, attn scores */
    float *q = malloc(n_tokens * dim * sizeof(float));
    float *k = malloc(n_tokens * n_kv_head * head_dim * sizeof(float));
    float *v = malloc(n_tokens * n_kv_head * head_dim * sizeof(float));
    int total_kv = m->cache_pos + n_tokens;
    float *scores = malloc(n_tokens * n_head * total_kv * sizeof(float));

    /* Q = xWq, K = xWk, V = xWv */
    matmul_ggml_2d_f32(m->attn_q[layer], m->attn_q_type[layer], x, q, m->n_embd, dim);
    matmul_ggml_2d_f32(m->attn_k[layer], m->attn_k_type[layer], x, k,
                       m->n_embd, n_kv_head * head_dim);
    matmul_ggml_2d_f32(m->attn_v[layer], m->attn_v_type[layer], x, v,
                       m->n_embd, n_kv_head * head_dim);

    /* RoPE on Q, K */
    for (int t = 0; t < n_tokens; t++) {
        for (int h = 0; h < n_head; h++) {
            rope_one(q + t * dim + h * head_dim, head_dim,
                     m->cache_pos + t, m->rope_theta);
        }
        for (int h = 0; h < n_kv_head; h++) {
            float *kh = k + t * n_kv_head * head_dim + h * head_dim;
            rope_one(kh, head_dim, m->cache_pos + t, m->rope_theta);
        }
    }

    /* Store K, V in cache */
    uint16_t *kc = m->k_cache[layer];
    uint16_t *vc = m->v_cache[layer];
    int cache_start = m->cache_pos;
    if (cache_start + n_tokens > m->n_ctx) return;
    for (int t = 0; t < n_tokens; t++) {
        for (int i = 0; i < n_kv_head * head_dim; i++) {
            kc[(cache_start + t) * n_kv_head * head_dim + i] = f32_to_f16(k[t * n_kv_head * head_dim + i]);
            vc[(cache_start + t) * n_kv_head * head_dim + i] = f32_to_f16(v[t * n_kv_head * head_dim + i]);
        }
    }
    total_kv = cache_start + n_tokens;

    /* Scaled dot-product attention */
    float scale = 1.0f / sqrtf((float)head_dim);
    for (int t = 0; t < n_tokens; t++) {
        for (int h = 0; h < n_head; h++) {
            int kh = h / n_groups;
            float *s = scores + t * n_head * total_kv + h * total_kv;
            for (int j = 0; j < total_kv; j++) {
                float dot = 0.0f;
                for (int d = 0; d < head_dim; d++) {
                    dot += q[t * dim + h * head_dim + d] *
                           f16_to_f32(kc[j * n_kv_head * head_dim + kh * head_dim + d]);
                }
                s[j] = dot * scale;
            }
            softmax(s, total_kv);

            /* Weighted sum of values */
            for (int d = 0; d < head_dim; d++) {
                float sum = 0.0f;
                for (int j = 0; j < total_kv; j++) {
                    sum += s[j] *
                           f16_to_f32(vc[j * n_kv_head * head_dim + kh * head_dim + d]);
                }
                out[t * dim + h * head_dim + d] = sum;
            }
        }
    }

    /* Output projection */
    float *attn_out = malloc(n_tokens * dim * sizeof(float));
    matmul_ggml_2d_f32(m->attn_o[layer], m->attn_o_type[layer], out,
                       attn_out, dim, dim);

    /* Residual: out = attn_out + x (pre-norm architecture) */
    for (int i = 0; i < n_tokens * dim; i++) out[i] = attn_out[i];

    free(attn_out); free(scores); free(v); free(k); free(q);
}

/* ================================================================
 * Feed-Forward Network (SwiGLU)
 * ================================================================ */
static void ffn_layer(model_t *m, int layer, const float *x, float *residual,
                      int n_tokens, int dim) {
    float *gate = malloc(n_tokens * m->n_ff * sizeof(float));
    float *up   = malloc(n_tokens * m->n_ff * sizeof(float));
    float *down = malloc(n_tokens * dim * sizeof(float));

    matmul_ggml_2d_f32(m->ffn_gate[layer], m->ffn_gate_type[layer], x, gate,
                       dim, m->n_ff);
    matmul_ggml_2d_f32(m->ffn_up[layer], m->ffn_up_type[layer], x, up,
                       dim, m->n_ff);

    /* SwiGLU: gate * SiLU(gate) * up */
    silu(gate, n_tokens * m->n_ff);
    for (int i = 0; i < n_tokens * m->n_ff; i++) gate[i] = gate[i] * up[i];

    matmul_ggml_2d_f32(m->ffn_down[layer], m->ffn_down_type[layer], gate,
                       down, m->n_ff, dim);

    /* Residual */
    for (int i = 0; i < n_tokens * dim; i++)
        residual[i] += m->residual_scale * down[i];

    free(down); free(up); free(gate);
}

/* ================================================================
 * Full forward pass: input token → logits[vocab]
 * ================================================================ */
int model_forward(model_t *m, int token, float *logits) {
    int dim = m->n_embd;
    int head_dim = dim / m->n_head;
    if (token < 0 || token >= m->n_vocab || m->cache_pos >= m->n_ctx) return -1;

    /* Embedding lookup */
    float *x = malloc(dim * sizeof(float));
    {
        /* token_embeddings[token] → x */
        float tmp_buf[4096];
        uint32_t row_bytes = ggml_row_bytes(m->tok_embeddings_type, dim);
        if (!row_bytes || ggml_dequantize_row((char*)m->tok_embeddings +
                (uint32_t)token * row_bytes, m->tok_embeddings_type,
                tmp_buf, dim) != dim) {
            free(x);
            return -1;
        }
        for (int i = 0; i < dim; i++) x[i] = tmp_buf[i] * m->embedding_scale;
    }

    float *norm_buf = malloc(dim * sizeof(float));
    if (!norm_buf) { free(x); return -1; }

    /* Process layers */
    for (int l = 0; l < m->n_layer; l++) {
        /* Pre-norm */
        rms_norm_weighted(x, m->attn_norm[l], m->attn_norm_type[l],
                          norm_buf, dim, m->norm_eps);

        /* Attention */
        float *attn_x = malloc(dim * sizeof(float));
        if (!attn_x) { free(norm_buf); free(x); return -1; }
        attention_layer(m, l, norm_buf, attn_x, 1, head_dim, m->n_head, m->n_head_kv);
        for (int i = 0; i < dim; i++) x[i] += m->residual_scale * attn_x[i];
        free(attn_x);

        /* FFN */
        rms_norm_weighted(x, m->ffn_norm[l], m->ffn_norm_type[l],
                          norm_buf, dim, m->norm_eps);
        ffn_layer(m, l, norm_buf, x, 1, dim);
    }

    /* Final norm + output projection */
    rms_norm_weighted(x, m->output_norm, m->output_norm_type,
                      norm_buf, dim, m->norm_eps);
    matmul_ggml_2d_f32(m->output_weight, m->output_weight_type,
                       norm_buf, logits, dim, m->n_vocab);
    for (int i = 0; i < m->n_vocab; ++i) logits[i] *= m->logit_scale;

    free(norm_buf); free(x);
    m->cache_pos += 1;
    return 0;
}

/* ================================================================
 * Autoregressive generation
 * ================================================================ */
static int sample_token(float *logits, int n, float temp) {
    if (temp <= 0.0f) {
        /* Greedy */
        int best = 0;
        float best_val = logits[0];
        for (int i = 1; i < n; i++) if (logits[i] > best_val) { best_val = logits[i]; best = i; }
        return best;
    }
    /* Temperature sampling */
    float sum = 0.0f;
    for (int i = 0; i < n; i++) { logits[i] = expf(logits[i] / temp); sum += logits[i]; }
    /* Simple argmax after temperature (proper sampling needs random) */
    int best = 0;
    float best_val = logits[0];
    for (int i = 1; i < n; i++) if (logits[i] > best_val) { best_val = logits[i]; best = i; }
    return best;
}

int model_generate(model_t *m, int *tokens, int n_prompt, int max_new, float temp) {
    float *logits = malloc(m->n_vocab * sizeof(float));
    if (!logits) return -1;

    /* Process prompt */
    for (int i = 0; i < n_prompt; i++) {
        if (model_forward(m, tokens[i], logits) < 0) { free(logits); return -1; }
    }

    /* Generate */
    int n_gen = 0;
    for (; n_gen < max_new; n_gen++) {
        int next = sample_token(logits, m->n_vocab, temp);
        if (next == m->eos_token_id) break;
        tokens[n_prompt + n_gen] = next;
        if (model_forward(m, next, logits) < 0) { free(logits); return -1; }
    }

    free(logits);
    return n_gen;
}

/* Interactive generation keeps the prompt untouched and emits each token so
 * callers can stream decoded text without retaining a second token buffer. */
int model_generate_stream(model_t *m, const int *prompt_tokens, int n_prompt,
                          int max_new, int stop_token_id,
                          void (*emit_token)(int token_id, void *context),
                          void *context) {
    if (!m || !prompt_tokens || n_prompt <= 0 || max_new <= 0 || !emit_token ||
        n_prompt + max_new > m->n_ctx) return -1;

    float *logits = malloc(m->n_vocab * sizeof(float));
    if (!logits) return -1;

    for (int i = 0; i < n_prompt; ++i) {
        if (model_forward(m, prompt_tokens[i], logits) < 0) {
            free(logits);
            return -1;
        }
    }

    int generated = 0;
    for (; generated < max_new; ++generated) {
        int token = sample_token(logits, m->n_vocab, 0.0f);
        if (token == stop_token_id) break;
        emit_token(token, context);
        if (model_forward(m, token, logits) < 0) {
            free(logits);
            return -1;
        }
    }

    free(logits);
    return generated;
}
