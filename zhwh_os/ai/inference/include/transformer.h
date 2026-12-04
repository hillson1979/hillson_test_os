/* transformer.h — Granite Transformer model runner */
#ifndef TRANSFORMER_H
#define TRANSFORMER_H
#include <stdint.h>
#include "gguf.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int n_vocab, n_embd, n_head, n_head_kv, n_layer, n_ff, n_ctx;
    int eos_token_id;
    float norm_eps, rope_theta;
    float embedding_scale, residual_scale, logit_scale;

    /* Model weights (pointers into GGUF memory) */
    void *tok_embeddings;   /* [n_vocab, n_embd] */
    void *output_norm;      /* [n_embd] */
    void *output_weight;    /* [n_vocab, n_embd] */
    uint32_t tok_embeddings_type, output_norm_type, output_weight_type;

    /* Per-layer weights */
    void **attn_norm;      /* [n_layer][n_embd] */
    void **attn_q;         /* [n_layer][n_embd, n_head * head_dim] */
    void **attn_k;
    void **attn_v;
    void **attn_o;         /* [n_layer][n_head * head_dim, n_embd] */
    void **ffn_norm;       /* [n_layer][n_embd] */
    void **ffn_gate;       /* [n_layer][n_ff, n_embd] */
    void **ffn_up;         /* [n_layer][n_ff, n_embd] */
    void **ffn_down;       /* [n_layer][n_embd, n_ff] */
    uint32_t *attn_norm_type, *attn_q_type, *attn_k_type, *attn_v_type;
    uint32_t *attn_o_type, *ffn_norm_type, *ffn_gate_type, *ffn_up_type;
    uint32_t *ffn_down_type;

    /* KV cache */
    uint16_t **k_cache;    /* F16 [n_layer][n_ctx, n_head_kv * head_dim] */
    uint16_t **v_cache;    /* F16 [n_layer][n_ctx, n_head_kv * head_dim] */
    int     cache_pos;
} model_t;

int  model_init(model_t *m);
void model_free(model_t *m);
int  model_forward(model_t *m, int token, float *logits);
int  model_generate(model_t *m, int *tokens, int n_prompt, int max_new, float temp);
int  model_generate_stream(model_t *m, const int *prompt_tokens, int n_prompt,
                           int max_new, int stop_token_id,
                           void (*emit_token)(int token_id, void *context),
                           void *context);
int  model_load_gguf(const char *path, model_t *model, gguf_ctx_t *ctx);

/* Load and retain the local model without entering the stdin chat loop. */
int  ai_inference_load_model(void (*progress)(uint32_t percent));
int  ai_inference_test_load_model(uint32_t max_bytes,
                                  void (*progress)(uint32_t percent));
int  ai_inference_model_is_loaded(void);

#ifdef __cplusplus
}
#endif
#endif
