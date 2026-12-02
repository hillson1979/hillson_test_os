/* matmul.c — Matrix operations for Q4_K_M quantized inference */
#include "matmul.h"
#include <stdint.h>

/* Minimal math functions for freestanding environment */
float expf(float x) {
    if (x < -87.0f) return 0.0f;
    if (x > 88.0f) x = 88.0f;
    const float ln2 = 0.69314718056f;
    int power = (int)(x / ln2);
    float r = x - (float)power * ln2;
    float term = 1.0f, sum = 1.0f;
    for (int i = 1; i <= 14; ++i) { term *= r / (float)i; sum += term; }
    while (power > 0) { sum *= 2.0f; --power; }
    while (power < 0) { sum *= 0.5f; ++power; }
    return sum;
}
float sqrtf(float x) {
    float r = x;
    for (int i = 0; i < 10; i++) r = (r + x/r) * 0.5f;
    return r;
}
static float cosf(float x) {
    const float pi = 3.14159265359f, two_pi = 6.28318530718f;
    while (x > pi) x -= two_pi;
    while (x < -pi) x += two_pi;
    float term = 1.0f, sum = 1.0f;
    for (int i = 1; i <= 16; ++i) {
        term *= -(x * x) / ((float)(2 * i - 1) * (float)(2 * i));
        sum += term;
    }
    return sum;
}
static float sinf(float x) {
    const float pi = 3.14159265359f, two_pi = 6.28318530718f;
    while (x > pi) x -= two_pi;
    while (x < -pi) x += two_pi;
    float term = x, sum = x;
    for (int i = 1; i <= 16; ++i) {
        term *= -(x * x) / ((float)(2 * i) * (float)(2 * i + 1));
        sum += term;
    }
    return sum;
}
static float logf(float x) {
    if (x <= 0.0f) return -1.0e30f;
    union { float f; uint32_t u; } v = { x };
    int exponent = (int)((v.u >> 23) & 0xff) - 127;
    v.u = (v.u & 0x007fffffU) | 0x3f800000U;
    float mantissa = v.f;
    float t = (mantissa - 1.0f) / (mantissa + 1.0f);
    float t2 = t * t, term = t, sum = t;
    for (int i = 3; i <= 25; i += 2) { term *= t2; sum += term / (float)i; }
    return 2.0f * sum + (float)exponent * 0.69314718056f;
}
static float powf(float x, float y) { return expf(y * logf(x)); }
#include <stdint.h>
/* math functions self-implemented above */

/* ================================================================
 * Q4_K_M Dequantization
 * Super-block: 256 weights per block
 * Layout: d(16bit) + dmin(16bit) + scales(6bit×16) + qs(4bit×256)
 * ================================================================ */
static int __attribute__((unused)) dequantize_q4_K_legacy(const void *qweight, float *output, int n_weights) {
    const uint8_t *qw = (const uint8_t *)qweight;
    int n_blocks = n_weights / 256;
    int out_idx = 0;

    for (int b = 0; b < n_blocks; b++) {
        /* Read super-block header: d (float16) + dmin (float16) */
        uint16_t d_raw = qw[0] | (qw[1] << 8);
        uint16_t m_raw = qw[2] | (qw[3] << 8);

        /* Half-float to float conversion */
        float d, dmin;
        {
            uint32_t sign = (d_raw >> 15) & 1;
            uint32_t exp  = (d_raw >> 10) & 0x1F;
            uint32_t mant = d_raw & 0x3FF;
            if (exp == 0)      d = 0.0f;
            else if (exp < 31) d = (1.0f - 2.0f*sign) * ((float)(1 << (exp-15)) * (1.0f + mant/1024.0f));
            else               d = (sign ? -1.0f/0.0f : 1.0f/0.0f);
        }
        {
            uint32_t sign = (m_raw >> 15) & 1;
            uint32_t exp  = (m_raw >> 10) & 0x1F;
            uint32_t mant = m_raw & 0x3FF;
            if (exp == 0)      dmin = 0.0f;
            else if (exp < 31) dmin = (1.0f - 2.0f*sign) * ((float)(1 << (exp-15)) * (1.0f + mant/1024.0f));
            else               dmin = (sign ? -1.0f/0.0f : 1.0f/0.0f);
        }
        (void)dmin;
        qw += 4;

        /* Read 12 scale bytes → 16 6-bit scales */
        int sc[16];
        for (int i = 0; i < 12; i++) {
            uint8_t bv = qw[i];
            int j = (i / 3) * 4;
            if (i % 3 == 0) {
                sc[j]   = bv & 0x3F;
                sc[j+1] = (bv >> 6) | ((qw[i+1] & 0x0F) << 2);
            } else if (i % 3 == 1) {
                sc[j+2] = (qw[i] >> 4) | ((qw[i+1] & 0x03) << 4);
                sc[j+3] = (qw[i+1] >> 2) & 0x3F;
            }
        }
        qw += 12;

        /* Read 128 quantized bytes → 256 4-bit values */
        for (int j = 0; j < 128; j++) {
            uint8_t bv = qw[j];
            int ql = bv & 0xF;
            int qh = bv >> 4;
            int si_l = sc[j / 16] - 32;
            int si_h = sc[(j / 16) + 8] - 32;
            output[out_idx++] = d * (float)(ql - 8 + si_l);
            output[out_idx++] = d * (float)(qh - 8 + si_h);
        }
        qw += 128;
    }
    return out_idx;
}

/* ================================================================
 * Float GEMM: C[M×N] = A[M×K] × B[K×N]
 * ================================================================ */
static float ggml_half_to_float(uint16_t h) {
    uint32_t sign = (uint32_t)(h & 0x8000) << 16;
    uint32_t exponent = (h >> 10) & 0x1f;
    uint32_t mantissa = h & 0x3ff;
    union { uint32_t u; float f; } value;
    if (exponent == 0) {
        if (!mantissa) value.u = sign;
        else {
            int e = -14;
            while (!(mantissa & 0x400)) { mantissa <<= 1; e--; }
            mantissa &= 0x3ff;
            value.u = sign | ((uint32_t)(e + 127) << 23) | (mantissa << 13);
        }
    } else if (exponent == 31) value.u = sign | 0x7f800000 | (mantissa << 13);
    else value.u = sign | ((exponent + 112) << 23) | (mantissa << 13);
    return value.f;
}

int dequantize_q4_K_M(const void *qweight, float *output, int n_weights) {
    const uint8_t *p = (const uint8_t *)qweight;
    int out = 0;
    if (n_weights % 256) return -1;
    for (int b = 0; b < n_weights / 256; b++, p += 144) {
        float d = ggml_half_to_float((uint16_t)(p[0] | ((uint16_t)p[1] << 8)));
        float dmin = ggml_half_to_float((uint16_t)(p[2] | ((uint16_t)p[3] << 8)));
        const uint8_t *s = p + 4;
        const uint8_t *qs = p + 16;
        int sc[8], mn[8];
        for (int j = 0; j < 8; j++) {
            if (j < 4) { sc[j] = s[j] & 0x3f; mn[j] = s[j + 4] & 0x3f; }
            else {
                sc[j] = (s[j + 4] & 0x0f) | ((s[j - 4] >> 6) << 4);
                mn[j] = (s[j + 4] >> 4) | ((s[j] >> 6) << 4);
            }
        }
        for (int chunk = 0; chunk < 4; chunk++) {
            for (int j = 0; j < 32; j++) {
                uint8_t q = qs[chunk * 32 + j];
                int base = (chunk / 2) * 128;
                output[base + j] = d * sc[chunk] * (q & 15) - dmin * mn[chunk];
                output[base + j + 64 + (chunk % 2) * 32] = d * sc[chunk + 4] * (q >> 4) - dmin * mn[chunk + 4];
            }
        }
        out += 256;
    }
    return out;
}

int dequantize_q6_K(const void *qweight, float *output, int n_weights) {
    const uint8_t *p = (const uint8_t *)qweight;
    if (n_weights % 256) return -1;
    for (int b = 0; b < n_weights / 256; b++, p += 210, output += 256) {
        const uint8_t *ql = p, *qh = p + 128;
        const int8_t *sc = (const int8_t *)(p + 192);
        float d = ggml_half_to_float((uint16_t)(p[208] | ((uint16_t)p[209] << 8)));
        for (int l = 0; l < 32; l++) {
            uint8_t h = qh[l];
            uint8_t q1 = ql[l], q2 = ql[l + 32], q3 = ql[l + 64], q4 = ql[l + 96];
            int s = l / 16;
            output[l]       = d * sc[s]     * ((int)((q1 & 15) | ((h & 3) << 4)) - 32);
            output[l + 32]  = d * sc[s + 2] * ((int)((q2 & 15) | ((h & 12) << 2)) - 32);
            output[l + 64]  = d * sc[s + 4] * ((int)((q3 & 15) | (h & 48)) - 32);
            output[l + 96]  = d * sc[s + 6] * ((int)((q4 & 15) | ((h & 192) >> 2)) - 32);
            output[l + 128] = d * sc[s + 1] * ((int)((q1 >> 4) | ((h & 3) << 4)) - 32);
            output[l + 160] = d * sc[s + 3] * ((int)((q2 >> 4) | ((h & 12) << 2)) - 32);
            output[l + 192] = d * sc[s + 5] * ((int)((q3 >> 4) | (h & 48)) - 32);
            output[l + 224] = d * sc[s + 7] * ((int)((q4 >> 4) | ((h & 192) >> 2)) - 32);
        }
    }
    return n_weights;
}

int ggml_dequantize_row(const void *weights, int ggml_type,
                        float *output, int n_elements) {
    const uint8_t *p = (const uint8_t *)weights;
    if (!p || !output || n_elements <= 0) return -1;
    if (ggml_type == 12) return dequantize_q4_K_M(p, output, n_elements);
    if (ggml_type == 14) return dequantize_q6_K(p, output, n_elements);
    if (ggml_type == 0) {
        const float *src = (const float *)weights;
        for (int i = 0; i < n_elements; ++i) output[i] = src[i];
        return n_elements;
    }
    if (ggml_type == 1) {
        for (int i = 0; i < n_elements; ++i) {
            uint16_t h = (uint16_t)p[i * 2] | ((uint16_t)p[i * 2 + 1] << 8);
            output[i] = ggml_half_to_float(h);
        }
        return n_elements;
    }
    return -1;
}

void matmul_ggml_quant_f32(const void *weights, int ggml_type,
                           const float *x, float *y, int n, int d) {
    const uint8_t *base = (const uint8_t *)weights;
    if (!base || !x || !y || n <= 0 || d <= 0) return;
    uint32_t block_elements = (ggml_type == 12 || ggml_type == 14) ? 256u : 1u;
    uint32_t block_bytes = ggml_type == 12 ? 144u :
                           ggml_type == 14 ? 210u :
                           ggml_type == 0 ? 4u :
                           ggml_type == 1 ? 2u : 0u;
    if (!block_bytes || (uint32_t)d % block_elements) return;
    uint32_t row_bytes = ((uint32_t)d / block_elements) * block_bytes;
    for (int row = 0; row < n; ++row) {
        const uint8_t *src = base + (uint32_t)row * row_bytes;
        float sum = 0.0f;
        if (ggml_type == 0) {
            const float *v = (const float *)src;
            for (int i = 0; i < d; ++i) sum += v[i] * x[i];
        } else if (ggml_type == 1) {
            for (int i = 0; i < d; ++i) {
                uint16_t h = (uint16_t)src[i * 2] | ((uint16_t)src[i * 2 + 1] << 8);
                sum += ggml_half_to_float(h) * x[i];
            }
        } else {
            float dequant[256];
            for (int off = 0; off < d; off += 256) {
                int rc = ggml_type == 12
                    ? dequantize_q4_K_M(src + (off / 256) * 144, dequant, 256)
                    : dequantize_q6_K(src + (off / 256) * 210, dequant, 256);
                if (rc != 256) { sum = 0.0f; break; }
                for (int j = 0; j < 256; ++j) sum += dequant[j] * x[off + j];
            }
        }
        y[row] = sum;
    }
}

void matmul_ggml_2d_f32(const void *weights, int ggml_type,
                        const float *x, float *y, int n, int d) {
    const uint8_t *base = (const uint8_t *)weights;
    uint32_t block_elements = (ggml_type == 12 || ggml_type == 14) ? 256u : 1u;
    uint32_t block_bytes = ggml_type == 12 ? 144u :
                           ggml_type == 14 ? 210u :
                           ggml_type == 0 ? 4u :
                           ggml_type == 1 ? 2u : 0u;
    if (!base || !x || !y || !block_bytes || n <= 0 || d <= 0 ||
        (uint32_t)n % block_elements) return;
    uint32_t blocks_per_column = (uint32_t)n / block_elements;
    uint32_t column_bytes = blocks_per_column * block_bytes;
    for (int out = 0; out < d; ++out) {
        const uint8_t *column = base + (uint32_t)out * column_bytes;
        float sum = 0.0f;
        if (ggml_type == 0) {
            const float *v = (const float *)column;
            for (int i = 0; i < n; ++i) sum += x[i] * v[i];
        } else if (ggml_type == 1) {
            for (int i = 0; i < n; ++i) {
                uint16_t h = (uint16_t)column[i * 2] | ((uint16_t)column[i * 2 + 1] << 8);
                sum += x[i] * ggml_half_to_float(h);
            }
        } else {
            float block[256];
            for (uint32_t b = 0; b < blocks_per_column; ++b) {
                const uint8_t *p = column + b * block_bytes;
                int rc = ggml_type == 12
                    ? dequantize_q4_K_M(p, block, 256)
                    : dequantize_q6_K(p, block, 256);
                if (rc != 256) return;
                for (int i = 0; i < 256; ++i)
                    sum += x[b * 256 + (uint32_t)i] * block[i];
            }
        }
        y[out] = sum;
    }
}

void matmul_f32(const float *A, const float *B, float *C, int M, int N, int K) {
    for (int i = 0; i < M; i++) {
        for (int j = 0; j < N; j++) {
            float sum = 0.0f;
            for (int k = 0; k < K; k++) {
                sum += A[i * K + k] * B[k * N + j];
            }
            C[i * N + j] = sum;
        }
    }
}

/* ================================================================
 * RMS Normalization
 * ================================================================ */
void rms_norm(const float *x, float *out, int n, float eps) {
    float ss = 0.0f;
    for (int i = 0; i < n; i++) ss += x[i] * x[i];
    ss = ss / (float)n + eps;
    ss = 1.0f / sqrtf(ss);
    for (int i = 0; i < n; i++) out[i] = x[i] * ss;
}

void rms_norm_weighted(const float *x, const void *weight, int weight_type,
                       float *out, int n, float eps) {
    rms_norm(x, out, n, eps);
    if (!weight) return;
    if (weight_type == 0) {
        const float *w = (const float *)weight;
        for (int i = 0; i < n; ++i) out[i] *= w[i];
    } else if (weight_type == 1) {
        const uint8_t *w = (const uint8_t *)weight;
        for (int i = 0; i < n; ++i) {
            uint16_t h = (uint16_t)w[i * 2] | ((uint16_t)w[i * 2 + 1] << 8);
            out[i] *= ggml_half_to_float(h);
        }
    }
}

/* ================================================================
 * RoPE (Rotary Position Embedding)
 * ================================================================ */
void rope_one(float *v, int head_dim, int pos, float theta) {
    for (int i = 0; i < head_dim; i += 2) {
        float freq = 1.0f / powf(theta, (float)i / (float)head_dim);
        float val  = (float)pos * freq;
        float cosv = cosf(val);
        float sinv = sinf(val);

        float v0 = v[i], v1 = v[i + 1];
        v[i]     = v0 * cosv - v1 * sinv;
        v[i + 1] = v1 * cosv + v0 * sinv;
    }
}

void rope(float *q, float *k, int head_dim, int pos, float theta) {
    rope_one(q, head_dim, pos, theta);
    rope_one(k, head_dim, pos, theta);
}

/* ================================================================
 * Softmax
 * ================================================================ */
void softmax(float *x, int n) {
    float max_val = x[0];
    for (int i = 1; i < n; i++) if (x[i] > max_val) max_val = x[i];

    float sum = 0.0f;
    for (int i = 0; i < n; i++) {
        x[i] = expf(x[i] - max_val);
        sum += x[i];
    }
    float inv = 1.0f / sum;
    for (int i = 0; i < n; i++) x[i] *= inv;
}

/* ================================================================
 * SiLU activation (in-place)
 * ================================================================ */
void silu(float *x, int n) {
    for (int i = 0; i < n; i++) {
        float s = 1.0f / (1.0f + expf(-x[i]));
        x[i] = x[i] * s;
    }
}

/* ================================================================
 * Vector ops
 * ================================================================ */
void add_vec(float *a, const float *b, int n) {
    for (int i = 0; i < n; i++) a[i] += b[i];
}

void mul_scalar(float *x, float s, int n) {
    for (int i = 0; i < n; i++) x[i] *= s;
}

/* ================================================================
 * Quantized GEMM: Q4_K_M weight × float input
 *   weight[K][N] in Q4_K_M → dequantize row → dot with input
 * ================================================================ */
void matmul_q4_f32(const void *qw, const float *x, float *y, int n, int d) {
    /* n = output dim, d = input dim */
    /* qw has n rows, each with d/2 bytes (Q4 = 0.5 bytes/weight) */
    const uint8_t *qbytes = (const uint8_t *)qw;
    int block_sz = 4 + 12 + 128; /* sizeof(block_q4_K) */
    int n_blocks = d / 256;

    for (int i = 0; i < n; i++) {
        float sum = 0.0f;
        const uint8_t *row = qbytes + i * n_blocks * block_sz;

        for (int b = 0; b < n_blocks; b++) {
            float tmp[256];
            dequantize_q4_K_M(row + b * block_sz, tmp, 256);
            for (int j = 0; j < 256; j++) {
                sum += tmp[j] * x[b * 256 + j];
            }
        }
        y[i] = sum;
    }
}
