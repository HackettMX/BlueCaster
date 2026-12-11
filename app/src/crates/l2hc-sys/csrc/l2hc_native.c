/*
 * Native Huawei L2HC (Low-Latency High-Definition Codec) Audio Encoder
 * Adapted for BlueCaster from the MIT-licensed upstream C encoder.
 * See ../SOURCE.md and ../LICENSE.upstream.
 *
 * SPDX-License-Identifier: MIT
 */

#include "l2hc_native.h"
#include "l2hc_tables.h"

#include <stdlib.h>
#include <string.h>
#include <math.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define L2HC_NUM_BANDS 32

enum {
    L2HC_GAIN_MIN = -8,
    L2HC_GAIN_MAX = 23,
    L2HC_GAIN_STEPS = 8,
    L2HC_GAIN_INDEX_MAX = (L2HC_GAIN_MAX - L2HC_GAIN_MIN + 1) * L2HC_GAIN_STEPS - 1,
};

/* Bitstream writer matching L2HC 64-bit word format (big-endian WordsToBytes) */
typedef struct {
    uint64_t words[(L2HC_MAX_FRAME_BYTES + sizeof(uint64_t) - 1) / sizeof(uint64_t)];
    int word_idx;
    int bits_left;
    int total_bits;
} L2hcBitWriter;

static void bw_init(L2hcBitWriter *w) {
    memset(w->words, 0, sizeof(w->words));
    w->word_idx = 0;
    w->bits_left = 64;
    w->total_bits = 0;
}

static void bw_write(L2hcBitWriter *w, uint64_t val, int nbits) {
    if (nbits <= 0) return;
    if (nbits > 64 || w->total_bits > L2HC_MAX_FRAME_BYTES * 8 - nbits) {
        w->total_bits = L2HC_MAX_FRAME_BYTES * 8 + 1;
        return;
    }
    if (w->bits_left == 0) {
        w->word_idx++;
        w->bits_left = 64;
    }
    w->total_bits += nbits;
    val &= (nbits == 64) ? ~0ULL : ((1ULL << nbits) - 1ULL);
    if (w->bits_left >= nbits) {
        w->bits_left -= nbits;
        w->words[w->word_idx] |= (val << w->bits_left);
    } else {
        int top = w->bits_left;
        int bot = nbits - top;
        w->words[w->word_idx] |= (val >> bot);
        w->word_idx++;
        w->bits_left = 64 - bot;
        w->words[w->word_idx] = (val << w->bits_left);
    }
}

static void bw_flush(L2hcBitWriter *w, uint8_t *out, int target_bytes) {
    int byte_idx = 0;
    for (int i = 0; byte_idx < target_bytes; i++) {
        uint64_t word = w->words[i];
        for (int b = 7; b >= 0 && byte_idx < target_bytes; b--) {
            out[byte_idx++] = (uint8_t)(word >> (b * 8));
        }
    }
}

/* Only the 48 kHz / 10 ms mode is exposed. Initialize once under the Rust
 * constructor lock, before the streaming thread starts. The table is then
 * immutable. The two halves of each row reuse the exact MDCT symmetries
 * cos(n) == -cos(N-1-n) and cos(N+n) == cos(2*N-1-n).
 */
static double g_cos_table[L2HC_FRAME_SAMPLES][L2HC_FRAME_SAMPLES];
static int g_cos_ready;

static void ensure_cos_tables(void) {
    if (g_cos_ready) return;
    const int N = L2HC_FRAME_SAMPLES;
    for (int k = 0; k < N; k++) {
        const double angle = ((double)k + 0.5) * M_PI / N;
        for (int n = 0; n < N / 2; n++) {
            g_cos_table[k][n] = cos(((double)n + 0.5 + N / 2) * angle);
            g_cos_table[k][N / 2 + n] = cos(((double)n + 0.5 + 3 * N / 2) * angle);
        }
    }
    g_cos_ready = 1;
}

static void compute_fast_mdct(const float *in_2n, float *out_n) {
    const int N = L2HC_FRAME_SAMPLES;
    double folded[L2HC_FRAME_SAMPLES];
    for (int n = 0; n < N / 2; n++) {
        folded[n] = (double)in_2n[n] - (double)in_2n[N - 1 - n];
        folded[N / 2 + n] = (double)in_2n[N + n] + (double)in_2n[2 * N - 1 - n];
    }
    for (int k = 0; k < N; k++) {
        const double *row = g_cos_table[k];
        double a = 0.0, b = 0.0, c = 0.0, d = 0.0;
        for (int n = 0; n < N; n += 4) {
            a += folded[n] * row[n];
            b += folded[n + 1] * row[n + 1];
            c += folded[n + 2] * row[n + 2];
            d += folded[n + 3] * row[n + 3];
        }
        out_n[k] = (float)(((a + b) + (c + d)) * (2.0 / N));
    }
}

typedef struct {
    int target_frame_bytes;
    int target_frame_bits;

    /* Overlap-add input history */
    float prev_samples[L2HC_CHANNELS][L2HC_FRAME_SAMPLES];

    /* Working buffers */
    float mdct_buf[L2HC_CHANNELS][L2HC_FRAME_SAMPLES];
    int32_t q_mdct[L2HC_CHANNELS][L2HC_FRAME_SAMPLES];
    int16_t q_sign[L2HC_CHANNELS][L2HC_FRAME_SAMPLES];
    int16_t scale_factors[L2HC_CHANNELS][L2HC_NUM_BANDS];
    int16_t bit_depths[L2HC_CHANNELS][L2HC_NUM_BANDS];
    int16_t quant_scale[L2HC_CHANNELS][L2HC_NUM_BANDS];

    int ms_flag;
    int global_gain;
    int frac_gain;
    int band_table_idx;
    int diff_sf_flag;
    int t1_idx[L2HC_CHANNELS];
    int t2_idx[L2HC_CHANNELS];
    int t4_idx[L2HC_CHANNELS];

} L2hcEncoderState;

static inline const int16_t *get_active_band_table(const L2hcEncoderState *st) {
    return &BAND_480[st->band_table_idx * (L2HC_NUM_BANDS + 1)];
}

static int band_scale_factor(float peak) {
    int sf;
    (void)frexpf(peak, &sf);
    /* A b-bit magnitude represents values below 2^sf. Use the upper
     * exponent, including headroom when the peak is an exact power of two. */
    if (sf < -8) return -8;
    if (sf > 23) return 23;
    return sf;
}

/*
 * Dynamic Band Table Selection and Scale Factor Computation.
 * Matches UpdateBandIdAndSF_0013c254.c and UpdateBandIdAndSFGetTotalScale_0013c094.c:
 *   Evaluates tables 0..7 to find the table that minimizes total scale factor cost.
 *   For 48kHz full-band stereo, selects Table 4 (full 480 bins, 32 balanced bands).
 *   Range: [-8, 23]
 */
static void select_band_table_and_compute_sf(L2hcEncoderState *st) {
    int min_cost = INT32_MAX;
    for (int t = 0; t < 8; t++) {
        const int16_t *tbl = &BAND_480[t * (L2HC_NUM_BANDS + 1)];
        int16_t factors[L2HC_CHANNELS][L2HC_NUM_BANDS];
        int cost = 0;
        for (int ch = 0; ch < L2HC_CHANNELS; ch++) {
            const float *spec = st->mdct_buf[ch];
            for (int b = 0; b < L2HC_NUM_BANDS; b++) {
                float peak = 0.0f;
                for (int k = tbl[b]; k < tbl[b + 1]; k++) {
                    const float a = fabsf(spec[k]);
                    if (a > peak) peak = a;
                }
                const int sf = peak > 0.0f ? band_scale_factor(peak) : -8;
                factors[ch][b] = (int16_t)sf;
                cost += (tbl[b + 1] - tbl[b]) * (sf > 0 ? sf : 0);
            }
        }
        if (cost < min_cost) {
            min_cost = cost;
            st->band_table_idx = t;
            memcpy(st->scale_factors, factors, sizeof(factors));
        }
    }
}

static void select_scale_factor_coding(L2hcEncoderState *st) {
    /* Check if scale factors qualify for Huffman differential encoding (delta <= 6) */
    st->diff_sf_flag = 1;
    for (int ch = 0; ch < L2HC_CHANNELS; ch++) {
        for (int b = 1; b < L2HC_NUM_BANDS; b++) {
            int delta = st->scale_factors[ch][b] - st->scale_factors[ch][b - 1];
            if (abs(delta) > 6) {
                st->diff_sf_flag = 0;
                return;
            }
        }
    }
}

/*
 * Quantize spectral bins.
 * Matches QuantMDCT_001340ec.c:
 *   step     = 2^global_gain (since bd > 0, psy_scale[b] = global_gain)
 *   inv_step = 1.0 / step = ldexpf(1.0, -global_gain)
 *   rounding = 0.375 for bd==1, 0.5 for bd>1
 *   q_val    = clamp((int)(fabsf(coeff) * inv_step + rounding), 0, max_val)
 *   sign     = 1 for positive, 0 for negative/zero
 */
static int count_bits_rough(const int16_t *bds, int num_bands, const int16_t *band_widths) {
    float loc[32];
    for (int i = 0; i < num_bands - 1; i++) {
        int b = (bds[i] >= 1) && (bds[i + 1] < 1);
        loc[i] = b ? 0.7f : 1.0f;
    }
    loc[num_bands - 1] = 1.0f;

    for (int i = 0; i < num_bands - 1; i++) {
        int b = (bds[i + 1] >= 1) && (bds[i] < 1);
        if (b) {
            loc[i + 1] = (float)(0.7 * (double)loc[i + 1]);
        }
    }

    int bits = 0;
    for (int i = 0; i < num_bands; i++) {
        int bd = bds[i];
        if (bd <= 0) continue;
        int w = band_widths[i];
        if (bd == 2) {
            double d15 = (double)(2 - 1) * 0.1 + 0.5;
            if ((double)loc[i] <= d15) d15 = (double)loc[i];
            bits += (int)((double)w * 1.9) + (int)((float)w * (float)d15);
        } else if (bd == 1) {
            double d15 = (double)(1 - 1) * 0.1 + 0.5;
            if ((double)loc[i] <= d15) d15 = (double)loc[i];
            bits += (int)((double)w * 0.96) + (int)((float)w * (float)d15);
        } else {
            double d15 = (double)(bd - 1) * 0.1 + 0.5;
            if ((double)loc[i] <= d15) d15 = (double)loc[i];
            bits += (int)((double)w * ((double)bd + 2.79 - 3.0)) + (int)((float)w * (float)d15);
        }
    }
    return bits;
}

static int count_frame_bits_frac(const L2hcEncoderState *st, const int16_t *widths,
                                 int side_bits, int gain, int fg) {
    int bits = side_bits;
    for (int ch = 0; ch < L2HC_CHANNELS; ch++) {
        int16_t bds[L2HC_NUM_BANDS];
        int active_samples = 0;
        for (int b = 0; b < L2HC_NUM_BANDS; b++) {
            int bd = st->scale_factors[ch][b] - gain;
            if (bd < 0) bd = 0;
            bds[b] = (int16_t)bd;
            if (bd > 0) {
                active_samples += widths[b];
            }
        }

        /* Apply frac_gain demotion matching UpdatePsyQuantScaleQuater */
        if (fg > 0) {
            int demote_samples = (active_samples * fg) >> 3;
            for (int b = L2HC_NUM_BANDS - 1; b >= 0 && demote_samples > 0; b--) {
                if (bds[b] > 0) {
                    bds[b]--;
                    demote_samples -= widths[b];
                }
            }
        }

        bits += count_bits_rough(bds, L2HC_NUM_BANDS, widths);
    }
    return bits;
}



static void quantize_spectrum(L2hcEncoderState *st, int ch) {
    const int N = L2HC_FRAME_SAMPLES;
    const float *spec = st->mdct_buf[ch];
    int32_t *q = st->q_mdct[ch];
    int16_t *sign = st->q_sign[ch];
    const int16_t *tbl = get_active_band_table(st);

    int active_samples = 0;
    for (int b = 0; b < L2HC_NUM_BANDS; b++) {
        int sf = st->scale_factors[ch][b];
        int bd = sf - st->global_gain;
        if (bd < 0) bd = 0;
        st->bit_depths[ch][b] = (int16_t)bd;
        st->quant_scale[ch][b] = (int16_t)st->global_gain;
        if (bd > 0) {
            active_samples += (tbl[b + 1] - tbl[b]);
        }
    }

    /* Apply frac_gain demotion (matches UpdatePsyQuantScaleQuater) */
    if (st->frac_gain > 0) {
        int demote_samples = (active_samples * st->frac_gain) >> 3;
        for (int b = L2HC_NUM_BANDS - 1; b >= 0 && demote_samples > 0; b--) {
            if (st->bit_depths[ch][b] > 0) {
                st->bit_depths[ch][b]--;
                st->quant_scale[ch][b]++;
                demote_samples -= (tbl[b + 1] - tbl[b]);
            }
        }
    }

    for (int b = 0; b < L2HC_NUM_BANDS; b++) {
        int start_bin = tbl[b];
        int end_bin = tbl[b + 1];
        if (start_bin >= N) break;
        if (end_bin > N) end_bin = N;

        int bd = st->bit_depths[ch][b];
        if (bd == 0) {
            for (int k = start_bin; k < end_bin; k++) {
                q[k] = 0;
                sign[k] = 0;
            }
            continue;
        }

        int max_val = (int)((1U << bd) - 1U);
        float inv_step = ldexpf(1.0f, -st->quant_scale[ch][b]);
        float rounding = (bd == 1) ? 0.375f : 0.5f;

        for (int k = start_bin; k < end_bin; k++) {
            float val = spec[k];
            double magnitude = (double)fabsf(val) * (double)inv_step + (double)rounding;
            int q_val = magnitude >= (double)max_val ? max_val : (int)magnitude;
            q[k] = q_val;
            sign[k] = (val > 0.0f) ? 1 : 0;
        }
    }
}

/*
 * Exact Bitstream Packing matching:
 * 1. PackHeader (7 bits)
 * 2. PackMDCTBits (low_br: 1, ms_flag: 1, gain: 5, frac_gain: 3, band_table_idx: 3, diff_sf: 1)
 * 3. PackScaleFactor (Ch0 SF, Ch1 SF)
 * 4. PackMDCT table indices: 3 x 2 bits per channel (4tup, 2tup, 1tup) = 12 bits!
 * 5. PackMDCTHighBitRate:
 *    For each channel:
 *      Pass 1: Pack1TupThree MSB Huffman symbols across all bd>=3 bands
 *      Pass 2: Pack1TupThree LSB residual bits across all bd>=3 bands
 *      Pack2TupTwo
 *      Pack4TupOne
 *      Sign bits (1 bit per non-zero coeff)
 * 6. Zero padding to target_frame_bits
 */

static const int16_t *g_huf_1tup_tables[4] = {
    HUF_ENC_1TUP_THREE_1, HUF_ENC_1TUP_THREE_2, HUF_ENC_1TUP_THREE_3, HUF_ENC_1TUP_THREE_4
};
static const int16_t *g_huf_2tup_tables[4] = {
    HUF_ENC_2TUP_TWO_1, HUF_ENC_2TUP_TWO_2, HUF_ENC_2TUP_TWO_3, HUF_ENC_2TUP_TWO_4
};
static const int16_t *g_huf_4tup_tables[4] = {
    HUF_ENC_4TUP_ONE_1, HUF_ENC_4TUP_ONE_2, HUF_ENC_4TUP_ONE_3, HUF_ENC_4TUP_ONE_4
};

/* Collect tuple histograms once per channel, then score the four codebooks
 * using only the histogram. This also counts the exact bits the writer
 * will use, including raw tails and only the signs of nonzero bins.
 */
static int select_huffman_table(const int16_t *const tables[4], const int *counts,
                                int symbols, int *best_table) {
    int min_bits = INT32_MAX;
    for (int t = 0; t < 4; t++) {
        int bits = 0;
        for (int v = 0; v < symbols; v++) bits += counts[v] * tables[t][v * 3 + 2];
        if (bits < min_bits) {
            min_bits = bits;
            *best_table = t;
        }
    }
    return min_bits;
}

static int count_side_bits(const L2hcEncoderState *st) {
    int bits = 21 + L2HC_CHANNELS * 6;
    if (!st->diff_sf_flag) return bits + L2HC_CHANNELS * L2HC_NUM_BANDS * 5;
    for (int ch = 0; ch < L2HC_CHANNELS; ch++) {
        bits += 5;
        for (int b = 1; b < L2HC_NUM_BANDS; b++) {
            const int delta = abs(st->scale_factors[ch][b] - st->scale_factors[ch][b - 1]);
            bits += HUF_ENC_DIFF_SF[delta * 3 + 2] + (delta != 0);
        }
    }
    return bits;
}

static int count_frame_exact_bits(L2hcEncoderState *st, int bits) {
    const int16_t *tbl = get_active_band_table(st);
    for (int ch = 0; ch < L2HC_CHANNELS; ch++) {
        const int32_t *q = st->q_mdct[ch];
        int h1[8] = {0}, h2[16] = {0}, h4[16] = {0};
        int acc2 = 0, acc4 = 0, count2 = 0, count4 = 0;
        for (int b = 0; b < L2HC_NUM_BANDS; b++) {
            const int bd = st->bit_depths[ch][b];
            if (bd == 0) continue;
            const int start = tbl[b], end = tbl[b + 1];
            if (bd >= 3) bits += (end - start) * (bd - 3);
            for (int k = start; k < end; k++) {
                const int v = q[k];
                bits += (v != 0);
                if (bd >= 3) {
                    h1[v >> (bd - 3)]++;
                } else if (bd == 2) {
                    acc2 = (acc2 << 2) | v;
                    if (++count2 == 2) {
                        h2[acc2]++;
                        acc2 = count2 = 0;
                    }
                } else {
                    acc4 = (acc4 << 1) | v;
                    if (++count4 == 4) {
                        h4[acc4]++;
                        acc4 = count4 = 0;
                    }
                }
            }
        }
        bits += count2 * 2 + count4;
        bits += select_huffman_table(g_huf_1tup_tables, h1, 8, &st->t1_idx[ch]);
        bits += select_huffman_table(g_huf_2tup_tables, h2, 16, &st->t2_idx[ch]);
        bits += select_huffman_table(g_huf_4tup_tables, h4, 16, &st->t4_idx[ch]);
    }
    return bits;
}

static int quantize_gain(L2hcEncoderState *st, int index, int side_bits) {
    st->global_gain = L2HC_GAIN_MIN + index / L2HC_GAIN_STEPS;
    st->frac_gain = index % L2HC_GAIN_STEPS;
    for (int ch = 0; ch < L2HC_CHANNELS; ch++) quantize_spectrum(st, ch);
    return count_frame_exact_bits(st, side_bits);
}

/* Use the first fitting gain from the rough estimator and upward exact
 * correction. At the coarsest gain all bands are inactive, so the side
 * information alone always fits the supported frame sizes. */
static void quantize_to_frame_budget(L2hcEncoderState *st) {
    const int side_bits = count_side_bits(st);
    int index = L2HC_GAIN_INDEX_MAX;
    const int16_t *tbl = get_active_band_table(st);
    int16_t widths[L2HC_NUM_BANDS];
    for (int b = 0; b < L2HC_NUM_BANDS; b++) widths[b] = tbl[b + 1] - tbl[b];

    for (int g = L2HC_GAIN_MAX; g >= L2HC_GAIN_MIN; g--) {
        int fg = 0;
        while (fg < L2HC_GAIN_STEPS &&
               count_frame_bits_frac(st, widths, side_bits, g, fg) > st->target_frame_bits) {
            fg++;
        }
        if (fg == L2HC_GAIN_STEPS) break;
        index = (g - L2HC_GAIN_MIN) * L2HC_GAIN_STEPS + fg;
    }

    while (quantize_gain(st, index, side_bits) > st->target_frame_bits &&
           index < L2HC_GAIN_INDEX_MAX) {
        index++;
    }
}

static void pack_frame(L2hcEncoderState *st, L2hcBitWriter *w) {
    const int16_t *tbl = get_active_band_table(st);

    /* Sync, 48 kHz stereo, 10 ms. */
    bw_write(w, 0x2e, 7);

    /* 2. Control Flags */
    bw_write(w, 0, 1); /* low_bitrate_flag = 0 for >= 320 kbps */
    bw_write(w, st->ms_flag, 1);
    bw_write(w, (uint64_t)(st->global_gain + 8), 5); /* global_gain (5 bits) */
    bw_write(w, (uint64_t)st->frac_gain, 3); /* frac_gain (3 bits: 0x109a) */
    bw_write(w, (uint64_t)st->band_table_idx, 3); /* band_table_idx (3 bits: 0x1016) */
    bw_write(w, st->diff_sf_flag, 1); /* diff_sf_flag */

    /* 3. Scale Factors */
    for (int ch = 0; ch < L2HC_CHANNELS; ch++) {
        if (st->diff_sf_flag) {
            bw_write(w, (uint64_t)(st->scale_factors[ch][0] + 8), 5);
            for (int b = 1; b < L2HC_NUM_BANDS; b++) {
                int delta = st->scale_factors[ch][b] - st->scale_factors[ch][b - 1];
                int abs_d = abs(delta);
                if (abs_d > 6) abs_d = 6;
                int code = HUF_ENC_DIFF_SF[abs_d * 3 + 1];
                int len  = HUF_ENC_DIFF_SF[abs_d * 3 + 2];
                bw_write(w, code, len);
                if (abs_d > 0) {
                    bw_write(w, (delta > 0) ? 1 : 0, 1);
                }
            }
        } else {
            for (int b = 0; b < L2HC_NUM_BANDS; b++) {
                int sf = st->scale_factors[ch][b] + 8;
                if (sf < 0) sf = 0;
                if (sf > 31) sf = 31;
                bw_write(w, (uint64_t)sf, 5);
            }
        }
    }

    /* 4. Table selection: 3 x 2 bits per channel (4tup, 2tup, 1tup) */
    for (int ch = 0; ch < L2HC_CHANNELS; ch++) {
        bw_write(w, (uint64_t)st->t4_idx[ch], 2);
        bw_write(w, (uint64_t)st->t2_idx[ch], 2);
        bw_write(w, (uint64_t)st->t1_idx[ch], 2);
    }

    /* 5. Spectral Data per Channel (PackMDCTHighBitRate) */
    for (int ch = 0; ch < L2HC_CHANNELS; ch++) {
        const int32_t *q = st->q_mdct[ch];

        /* 5a. Pack1TupThree - PASS 1: MSB Huffman symbols across all bd>=3 bands */
        for (int b = 0; b < L2HC_NUM_BANDS; b++) {
            int bd = st->bit_depths[ch][b];
            if (bd < 3) continue;
            int start_bin = tbl[b];
            int end_bin = tbl[b + 1];
            int shift = bd - 3;
            for (int k = start_bin; k < end_bin; k++) {
                int msb = q[k] >> shift;
                if (msb > 7) msb = 7;
                const int16_t *tbl1 = g_huf_1tup_tables[st->t1_idx[ch]];
                int code = tbl1[msb * 3 + 1];
                int len  = tbl1[msb * 3 + 2];
                bw_write(w, code, len);
            }
        }

        /* 5b. Pack1TupThree - PASS 2: LSB residual bits across all bd>=3 bands */
        for (int b = 0; b < L2HC_NUM_BANDS; b++) {
            int bd = st->bit_depths[ch][b];
            if (bd < 3) continue;
            int start_bin = tbl[b];
            int end_bin = tbl[b + 1];
            int shift = bd - 3;
            if (shift > 0) {
                uint32_t mask = (1 << shift) - 1;
                for (int k = start_bin; k < end_bin; k++) {
                    bw_write(w, q[k] & mask, shift);
                }
            }
        }

        /* 5c. Pack2TupTwo (bands with bd == 2) */
        {
            int acc = 0, count = 0;
            const int16_t *tbl2 = g_huf_2tup_tables[st->t2_idx[ch]];
            for (int b = 0; b < L2HC_NUM_BANDS; b++) {
                if (st->bit_depths[ch][b] != 2) continue;
                int start_bin = tbl[b];
                int end_bin = tbl[b + 1];
                for (int k = start_bin; k < end_bin; k++) {
                    acc = (acc << 2) | (q[k] & 3);
                    count++;
                    if (count == 2) {
                        int code = tbl2[acc * 3 + 1];
                        int len  = tbl2[acc * 3 + 2];
                        bw_write(w, code, len);
                        acc = 0;
                        count = 0;
                    }
                }
            }
            if (count > 0) {
                bw_write(w, acc & 3, 2);
            }
        }

        /* 5d. Pack4TupOne (bands with bd == 1) */
        {
            int acc = 0, count = 0;
            const int16_t *tbl4 = g_huf_4tup_tables[st->t4_idx[ch]];
            for (int b = 0; b < L2HC_NUM_BANDS; b++) {
                if (st->bit_depths[ch][b] != 1) continue;
                int start_bin = tbl[b];
                int end_bin = tbl[b + 1];
                for (int k = start_bin; k < end_bin; k++) {
                    acc = (acc << 1) | (q[k] & 1);
                    count++;
                    if (count == 4) {
                        int code = tbl4[acc * 3 + 1];
                        int len  = tbl4[acc * 3 + 2];
                        bw_write(w, code, len);
                        acc = 0;
                        count = 0;
                    }
                }
            }
            if (count > 0) {
                bw_write(w, acc & ((1 << count) - 1), count);
            }
        }

        /* 5e. Sign bits (for all active bands with bd > 0, 1 bit per non-zero coeff) */
        for (int b = 0; b < L2HC_NUM_BANDS; b++) {
            if (st->bit_depths[ch][b] <= 0) continue;
            int start_bin = tbl[b];
            int end_bin = tbl[b + 1];
            for (int k = start_bin; k < end_bin; k++) {
                if (q[k] > 0) {
                    bw_write(w, st->q_sign[ch][k], 1);
                }
            }
        }
    }

    /* 6. PackMDCTRes: fine residual bits across ranked bands (matches Ghidra PackMDCTResBranch_0013e648) */
    {
        const int N = L2HC_FRAME_SAMPLES;
        int peak_band = 0;
        int max_sf = -100;
        for (int b = 0; b < L2HC_NUM_BANDS; b++) {
            for (int ch = 0; ch < L2HC_CHANNELS; ch++) {
                if (st->scale_factors[ch][b] > max_sf) {
                    max_sf = st->scale_factors[ch][b];
                    peak_band = b;
                }
            }
        }

        int ranked[2 * L2HC_NUM_BANDS];
        int total_bands = 0;
        for (int zero_depth = 1; zero_depth >= 0; zero_depth--) {
            for (int dist = 0; dist < L2HC_NUM_BANDS; dist++) {
                const int first = peak_band - dist;
                const int last = peak_band + dist;
                for (int b = first; b <= last; b += dist ? 2 * dist : 1) {
                    if (b < 0 || b >= L2HC_NUM_BANDS) continue;
                    for (int ch = 0; ch < L2HC_CHANNELS; ch++) {
                        if ((st->bit_depths[ch][b] == 0) == zero_depth) {
                            ranked[total_bands++] = b * L2HC_CHANNELS + ch;
                        }
                    }
                }
            }
        }

        for (int r = 0; r < total_bands; r++) {
            if (w->total_bits >= st->target_frame_bits) break;
            int idx = ranked[r];
            int band = idx / L2HC_CHANNELS;
            int ch   = idx % L2HC_CHANNELS;

            int bd = st->bit_depths[ch][band];
            int start_bin = tbl[band];
            int end_bin = tbl[band + 1];
            if (start_bin >= N) continue;
            if (end_bin > N) end_bin = N;

            const float *spec = st->mdct_buf[ch];
            const int32_t *q = st->q_mdct[ch];

            if (bd < 1) {
                int sf = st->scale_factors[ch][band];
                float inv_scale = ldexpf(1.0f, 1 - sf);
                for (int k = start_bin; k < end_bin; k++) {
                    if (w->total_bits >= st->target_frame_bits) break;
                    float mag = fabsf(spec[k]);
                    int has_energy = ((int)(inv_scale * mag + 0.375f) > 0) ? 1 : 0;
                    if (has_energy && w->total_bits + 2 <= st->target_frame_bits) {
                        bw_write(w, 2U | (spec[k] > 0.0f), 2);
                    } else {
                        bw_write(w, 0, 1);
                    }
                }
            } else {
                float offset = (bd == 1) ? 0.125f : 0.0f;
                float step = ldexpf(1.0f, st->quant_scale[ch][band]);
                for (int k = start_bin; k < end_bin; k++) {
                    if (w->total_bits >= st->target_frame_bits) break;
                    if (q[k] != 0) {
                        float threshold = step * (offset + (float)q[k]);
                        int bit = (fabsf(spec[k]) >= threshold) ? 1 : 0;
                        bw_write(w, bit, 1);
                    }
                }
            }
        }

        /* The unwritten tail is already zero from bw_init. */
    }
}

static void analyze_pcm(L2hcEncoderState *st, const int32_t *pcm) {
    const int N = L2HC_FRAME_SAMPLES;
    const int channels = L2HC_CHANNELS;
    for (int ch = 0; ch < channels; ch++) {
        float win_in[L2HC_FRAME_SAMPLES * 2];
        for (int i = 0; i < N; i++) {
            /* Rust hands off interleaved, MSB-aligned PCM. Discard the
             * low byte exactly as the former packed-24 input path did. */
            const int32_t msb = pcm[i * channels + ch] & ~INT32_C(255);
            const float sample = (float)msb * (1.0f / 256.0f);
            win_in[i] = st->prev_samples[ch][i];
            win_in[N + i] = sample * MDCT_HRA_WINDOW_480_10MS[N + i];
            st->prev_samples[ch][i] = sample * MDCT_HRA_WINDOW_480_10MS[i];
        }
        compute_fast_mdct(win_in, st->mdct_buf[ch]);
    }
}

static int encode_pcm(L2hcEncoderState *st, const int32_t *pcm, uint8_t *out) {
    const int N = L2HC_FRAME_SAMPLES;
    analyze_pcm(st, pcm);

    /* 3. Select optimal Band Table and compute Scale Factors on L/R */
    select_band_table_and_compute_sf(st);

    /* 4. CheckMS: Mid/Side evaluation matching CheckMS_0013c62c.c */
    st->ms_flag = 0;
    {
        const int16_t *tbl = get_active_band_table(st);
        int cost_lr = 0;
        for (int ch = 0; ch < 2; ch++) {
            for (int b = 0; b < L2HC_NUM_BANDS; b++) {
                int w = tbl[b + 1] - tbl[b];
                cost_lr += w * (int)st->scale_factors[ch][b];
            }
        }

        /* Keep L/R intact unless the M/S candidate wins. */
        float mid_side[L2HC_CHANNELS][L2HC_FRAME_SAMPLES];
        for (int k = 0; k < N; k++) {
            float l = st->mdct_buf[0][k];
            float r = st->mdct_buf[1][k];
            mid_side[0][k] = (l + r) * 0.5f;
            mid_side[1][k] = (l - r) * 0.5f;
        }

        /* Compute scale factors on Mid and Side */
        int16_t sf_ms[2][L2HC_NUM_BANDS];
        int cost_ms = 0;
        for (int ch = 0; ch < 2; ch++) {
            const float *spec = mid_side[ch];
            for (int b = 0; b < L2HC_NUM_BANDS; b++) {
                int start = tbl[b];
                int end = tbl[b + 1];
                float peak = 1e-10f;
                for (int k = start; k < end; k++) {
                    float a = fabsf(spec[k]);
                    if (a > peak) peak = a;
                }
                int sf = band_scale_factor(peak);
                sf_ms[ch][b] = (int16_t)sf;
                cost_ms += (end - start) * sf;
            }
        }

        if (cost_ms < cost_lr) {
            st->ms_flag = 1;
            memcpy(st->mdct_buf, mid_side, sizeof(mid_side));
            memcpy(st->scale_factors, sf_ms, sizeof(sf_ms));
        }
    }
    select_scale_factor_coding(st);

    /* 5. Quantize to the first gain that fits the exact bit budget. */
    quantize_to_frame_budget(st);

    /* 6. Assemble Bitstream */
    L2hcBitWriter bw;
    bw_init(&bw);
    pack_frame(st, &bw);

    /* 7. Flush to output buffer */
    if (bw.total_bits > st->target_frame_bits) return -3;
    bw_flush(&bw, out, st->target_frame_bytes);
    return st->target_frame_bytes;
}

l2hc_native_t l2hc_native_create(void) {
    L2hcEncoderState *st = calloc(1, sizeof(*st));
    if (!st) return NULL;
    ensure_cos_tables();
    l2hc_native_set_bitrate(st, 640);
    return st;
}

int l2hc_native_set_bitrate(l2hc_native_t enc, uint16_t kbps) {
    if (!enc || (kbps != 320 && kbps != 480 && kbps != 640 && kbps != L2HC_MAX_KBPS)) return -1;
    L2hcEncoderState *st = enc;
    st->target_frame_bytes = kbps * 10 / 8;
    st->target_frame_bits = st->target_frame_bytes * 8;
    return 0;
}

void l2hc_native_reset(l2hc_native_t enc) {
    if (enc) {
        L2hcEncoderState *st = enc;
        memset(st->prev_samples, 0, sizeof(st->prev_samples));
    }
}

int l2hc_native_encode(l2hc_native_t enc, const int32_t *pcm, size_t samples,
                      uint8_t *out, size_t out_capacity) {
    if (!enc || !pcm || !out || samples != L2HC_FRAME_SAMPLES * L2HC_CHANNELS) return -1;
    L2hcEncoderState *st = enc;
    if (out_capacity < (size_t)st->target_frame_bytes) return -2;
    return encode_pcm(st, pcm, out);
}

void l2hc_native_destroy(l2hc_native_t enc) {
    free(enc);
}
