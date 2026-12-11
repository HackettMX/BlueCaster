/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* Include the C source to test the private DSP and bitstream helpers. */
#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "l2hc_native.c"

/* Exercise every field width across 64-bit word boundaries against a
 * byte-oriented writer. In particular, a full word followed by a 64-bit
 * field must never shift a uint64_t by 64. */
static void check_bit_writer(void) {
    const uint64_t fields[] = {0, UINT64_MAX, UINT64_C(0x123456789abcdef0)};
    for (int prefix = 0; prefix <= 128; prefix++) {
        for (int width = 1; width <= 64; width++) {
            for (size_t value = 0; value < sizeof(fields) / sizeof(fields[0]); value++) {
                L2hcBitWriter writer;
                uint8_t actual[32] = {0};
                uint8_t expected[32] = {0};
                bw_init(&writer);
                for (int i = 0; i < prefix; i++) {
                    const int bit = i % 3 == 0;
                    bw_write(&writer, (uint64_t)bit, 1);
                    expected[i / 8] |= (uint8_t)(bit << (7 - i % 8));
                }
                bw_write(&writer, fields[value], width);
                for (int i = 0; i < width; i++) {
                    const int bit = (int)((fields[value] >> (width - 1 - i)) & 1U);
                    const int position = prefix + i;
                    expected[position / 8] |= (uint8_t)(bit << (7 - position % 8));
                }
                /* Follow with nonzero data to check the next word's cursor. */
                bw_write(&writer, UINT64_C(0x95), 8);
                for (int i = 0; i < 8; i++) {
                    const int bit = (0x95 >> (7 - i)) & 1;
                    const int position = prefix + width + i;
                    expected[position / 8] |= (uint8_t)(bit << (7 - position % 8));
                }
                assert(writer.total_bits == prefix + width + 8);
                const int bytes = (writer.total_bits + 7) / 8;
                bw_flush(&writer, actual, bytes);
                assert(memcmp(actual, expected, (size_t)bytes) == 0);
            }
        }
    }
}

static void check_magnitude(int gain, float magnitude, int expected) {
    L2hcEncoderState st;
    memset(&st, 0, sizeof(st));

    st.band_table_idx = 4;
    st.global_gain = gain;
    for (int b = 0; b < L2HC_NUM_BANDS; b++) st.scale_factors[0][b] = 23;
    st.mdct_buf[0][0] = magnitude;
    st.mdct_buf[0][1] = -magnitude;
    quantize_spectrum(&st, 0);
    assert(st.q_mdct[0][0] == expected);
    assert(st.q_mdct[0][1] == expected);
    assert(st.q_sign[0][0] == (magnitude > 0.0f));
    assert(st.q_sign[0][1] == 0);
    for (int k = 2; k < 480; k++) assert(st.q_mdct[0][k] == 0);
}

/* Peaks must fit the transmitted band exponent before quantization. */
static void check_scale_factor_headroom(void) {
    const float peaks[] = {
        0.0f, 0.001f, 0.5f, nextafterf(1.0f, 0.0f), 1.0f,
        nextafterf(1.0f, 2.0f), 255.0f, 256.0f, 257.0f,
        65535.0f, 65536.0f, 1000000.0f, 7000000.0f,
        nextafterf(8388608.0f, 0.0f)
    };
    for (size_t i = 0; i < sizeof(peaks) / sizeof(peaks[0]); i++) {
        L2hcEncoderState st;
        memset(&st, 0, sizeof(st));


        st.global_gain = -8;
        for (int ch = 0; ch < 2; ch++) {
            for (int k = 0; k < 480; k++) {
                st.mdct_buf[ch][k] = (k % 2 ? -1.0f : 1.0f) * peaks[i];
            }
        }
        select_band_table_and_compute_sf(&st);
        for (int ch = 0; ch < 2; ch++) {
            quantize_spectrum(&st, ch);
            const int16_t *bands = get_active_band_table(&st);
            for (int b = 0; b < L2HC_NUM_BANDS; b++) {
                assert(peaks[i] < ldexpf(1.0f, st.scale_factors[ch][b]));
                const double step = ldexp(1.0, st.quant_scale[ch][b]);
                for (int k = bands[b]; k < bands[b + 1]; k++) {
                    const double reconstructed = (double)st.q_mdct[ch][k] * step;
                    assert(fabs(reconstructed - peaks[i]) <= step);
                }
            }
        }
    }
}

/* Pre-residual spectral error detects clipped coefficients even when the
 * encoded length, header and bit budget all pass their framing checks. */
static void spectral_error(const L2hcEncoderState *st, double *signal, double *error) {
    const int16_t *bands = get_active_band_table(st);
    for (int ch = 0; ch < 2; ch++) {
        for (int b = 0; b < L2HC_NUM_BANDS; b++) {
            const double step = ldexp(1.0, st->quant_scale[ch][b]);
            for (int k = bands[b]; k < bands[b + 1]; k++) {
                const double original = st->mdct_buf[ch][k];
                const double reconstructed = (double)st->q_mdct[ch][k] * step
                    * (st->q_sign[ch][k] ? 1.0 : -1.0);
                const double difference = original - reconstructed;
                *signal += original * original;
                *error += difference * difference;
            }
        }
    }
}

typedef struct { const uint8_t *bytes; int offset; int limit; } AuditReader;
static uint32_t audit_read(AuditReader *r, int count) {
    assert(count >= 0 && count <= 31 && r->offset + count <= r->limit);
    uint32_t value = 0;
    for (int i = 0; i < count; i++) {
        value = (value << 1) | ((r->bytes[r->offset / 8] >> (7 - r->offset % 8)) & 1);
        r->offset++;
    }
    return value;
}
static int audit_huffman(AuditReader *r, const int16_t *table, int symbols) {
    uint32_t code = 0;
    for (int length = 1; length <= 16; length++) {
        code = (code << 1) | audit_read(r, 1);
        for (int symbol = 0; symbol < symbols; symbol++) {
            if (table[symbol * 3 + 2] == length && (uint16_t)table[symbol * 3 + 1] == code) return symbol;
        }
    }
    assert(!"invalid Huffman code");
    return -1;
}
static void audit_frame(L2hcEncoderState *st, const uint8_t *bytes) {
    AuditReader reader = {bytes, 0, st->target_frame_bits};
    assert(audit_read(&reader, 7) == 0x2e);
    assert(audit_read(&reader, 1) == 0);
    assert(audit_read(&reader, 1) == (uint32_t)st->ms_flag);
    const int gain = (int)audit_read(&reader, 5) - 8;
    const int fraction = (int)audit_read(&reader, 3);
    assert(gain == st->global_gain && fraction == st->frac_gain);
    assert(audit_read(&reader, 3) == (uint32_t)st->band_table_idx);
    const int differential = (int)audit_read(&reader, 1);
    int depths[2][32], tables[2][3];
    const int16_t *bands = get_active_band_table(st);
    for (int ch = 0; ch < 2; ch++) {
        int sf = 0, active = 0;
        for (int b = 0; b < 32; b++) {
            if (!differential || b == 0) sf = (int)audit_read(&reader, 5) - 8;
            else {
                int delta = audit_huffman(&reader, HUF_ENC_DIFF_SF, 7);
                if (delta) sf += audit_read(&reader, 1) ? delta : -delta;
            }
            assert(sf == st->scale_factors[ch][b]);
            depths[ch][b] = sf > gain ? sf - gain : 0;
            if (depths[ch][b]) active += bands[b + 1] - bands[b];
        }
        int demote = active * fraction / 8;
        for (int b = 31; b >= 0 && demote > 0; b--) {
            if (depths[ch][b]) { depths[ch][b]--; demote -= bands[b + 1] - bands[b]; }
        }
        for (int b = 0; b < 32; b++) assert(depths[ch][b] == st->bit_depths[ch][b]);
    }
    for (int ch = 0; ch < 2; ch++) for (int t = 0; t < 3; t++) tables[ch][t] = (int)audit_read(&reader, 2);
    for (int ch = 0; ch < 2; ch++) {
        uint32_t q[480] = {0};
        for (int b = 0; b < 32; b++) {
            if (depths[ch][b] < 3) continue;
            for (int k = bands[b]; k < bands[b + 1]; k++) q[k] = (uint32_t)audit_huffman(&reader, g_huf_1tup_tables[tables[ch][2]], 8) << (depths[ch][b] - 3);
        }
        for (int b = 0; b < 32; b++) {
            if (depths[ch][b] < 3) continue;
            for (int k = bands[b]; k < bands[b + 1]; k++) q[k] |= audit_read(&reader, depths[ch][b] - 3);
        }
        for (int tier = 2; tier >= 1; tier--) {
            int bins[480], count = 0;
            for (int b = 0; b < 32; b++) if (depths[ch][b] == tier) {
                for (int k = bands[b]; k < bands[b + 1]; k++) bins[count++] = k;
            }
            const int tuple = tier == 2 ? 2 : 4;
            const int16_t *table = tier == 2 ? g_huf_2tup_tables[tables[ch][1]] : g_huf_4tup_tables[tables[ch][0]];
            int i = 0;
            for (; i + tuple <= count; i += tuple) {
                const int value = audit_huffman(&reader, table, 16);
                for (int j = 0; j < tuple; j++) q[bins[i + j]] = (uint32_t)((value >> (tier * (tuple - 1 - j))) & ((1 << tier) - 1));
            }
            for (; i < count; i++) q[bins[i]] = audit_read(&reader, tier);
        }
        for (int k = 0; k < 480; k++) {
            assert(q[k] == (uint32_t)st->q_mdct[ch][k]);
            if (q[k]) assert(audit_read(&reader, 1) == (uint32_t)st->q_sign[ch][k]);
        }
    }
    assert(reader.offset == count_frame_exact_bits(st, count_side_bits(st)));

    /* Read residuals with a separately implemented stable ordering. A
     * nonzero energy flag at EOF would request a sign outside the frame. */
    int peak_band = 0, peak = -100;
    for (int b = 0; b < 32; b++) for (int ch = 0; ch < 2; ch++) {
        if (st->scale_factors[ch][b] > peak) {
            peak = st->scale_factors[ch][b];
            peak_band = b;
        }
    }
    int ranked[64], priority[64];
    for (int i = 0; i < 64; i++) {
        ranked[i] = i;
        priority[i] = (depths[i % 2][i / 2] == 0 ? 32 : 0) - abs(i / 2 - peak_band);
    }
    for (int i = 1; i < 64; i++) {
        const int item = ranked[i];
        int j = i;
        for (; j > 0 && priority[ranked[j - 1]] < priority[item]; j--) ranked[j] = ranked[j - 1];
        ranked[j] = item;
    }
    for (int i = 0; i < 64 && reader.offset < reader.limit; i++) {
        const int ch = ranked[i] % 2, b = ranked[i] / 2;
        for (int k = bands[b]; k < bands[b + 1] && reader.offset < reader.limit; k++) {
            const float spec = st->mdct_buf[ch][k];
            const int bd = depths[ch][b], q = st->q_mdct[ch][k];
            if (bd == 0) {
                const int left = reader.limit - reader.offset;
                const uint32_t energy = audit_read(&reader, 1);
                const float scaled = ldexpf(fabsf(spec), 1 - st->scale_factors[ch][b]);
                const uint32_t expected = left >= 2 && scaled + 0.375f >= 1.0f;
                assert(energy == expected);
                if (energy) assert(audit_read(&reader, 1) == (uint32_t)(spec > 0.0f));
            } else if (q) {
                const float threshold = ldexpf((float)q + (bd == 1 ? 0.125f : 0.0f), st->quant_scale[ch][b]);
                assert(audit_read(&reader, 1) == (uint32_t)(fabsf(spec) >= threshold));
            }
        }
    }
    while (reader.offset < reader.limit) assert(audit_read(&reader, 1) == 0);

}

static void check_encoded_frame(l2hc_native_t enc, const int32_t *pcm, int bitrate) {
    uint8_t out[L2HC_MAX_FRAME_BYTES];
    const int written = l2hc_native_encode(enc, pcm, 960, out, sizeof(out));
    assert(written == bitrate * 10 / 8);
    assert(out[0] == 0x5c);
    L2hcEncoderState *st = (L2hcEncoderState *)enc;
    assert(count_frame_exact_bits(st, count_side_bits(st)) <= st->target_frame_bits);
    audit_frame(st, out);
    const int16_t *bands = get_active_band_table(st);
    for (int ch = 0; ch < 2; ch++) {
        for (int b = 0; b < L2HC_NUM_BANDS; b++) {
            const uint32_t limit = (1U << st->bit_depths[ch][b]) - 1U;
            for (int k = bands[b]; k < bands[b + 1]; k++) {
                assert(st->q_mdct[ch][k] >= 0);
                assert((uint32_t)st->q_mdct[ch][k] <= limit);
                if (st->q_mdct[ch][k] > 0) {
                    assert(st->q_sign[ch][k] == (st->mdct_buf[ch][k] > 0.0f));
                }
            }
        }
    }
}

static void check_frames(int bitrate, double frequency, double amplitude) {
    l2hc_native_t enc = l2hc_native_create();
    assert(enc != NULL);
    assert(l2hc_native_set_bitrate(enc, (uint16_t)bitrate) == 0);
    for (int frame = 0; frame < 60; frame++) {
        int32_t pcm[960];
        for (int i = 0; i < 480; i++) {
            const int n = frame * 480 + i;
            const int32_t sample = (int32_t)(8388607.0 * amplitude * sin(2.0 * M_PI * frequency * n / 48000.0));
            pcm[i * 2] = pcm[i * 2 + 1] = sample * 256;
        }
        check_encoded_frame(enc, pcm, bitrate);
    }
    l2hc_native_destroy(enc);
}

static void check_dense_frames(int bitrate) {
    l2hc_native_t enc = l2hc_native_create();
    assert(enc != NULL);
    assert(l2hc_native_set_bitrate(enc, (uint16_t)bitrate) == 0);
    uint32_t noise = 42;
    double signal = 0.0, error = 0.0;
    for (int frame = 0; frame < 120; frame++) {
        int32_t pcm[960];
        for (int i = 0; i < 960; i++) {
            noise = noise * 1664525U + 1013904223U;
            pcm[i] = ((int32_t)(noise >> 8) - 8388608) * 256;
        }
        check_encoded_frame(enc, pcm, bitrate);
        spectral_error((L2hcEncoderState *)enc, &signal, &error);
    }
    const double snr_db = 10.0 * log10(signal / error);
    printf("%d kbps dense spectrum SNR before residuals: %.2f dB\n", bitrate, snr_db);
    assert(snr_db > (bitrate == 640 ? 30.0 : 50.0));
    l2hc_native_destroy(enc);
}

static void check_mdct_precision(void) {
    float input[960], output[480];
    for (int n = 0; n < 960; n++) {
        input[n] = (float)(7500000.0 * sin(2.0 * M_PI * 440.0 * n / 48000.0));
        input[n] *= MDCT_HRA_WINDOW_480_10MS[n];
    }
    compute_fast_mdct(input, output);
    double signal = 0.0, error = 0.0;
    for (int k = 0; k < 480; k++) {
        double reference = 0.0;
        for (int n = 0; n < 960; n++) {
            reference += (double)input[n] * cos(((double)n + 0.5 + 240.0) * ((double)k + 0.5) * M_PI / 480.0);
        }
        reference *= 2.0 / 480.0;
        const double difference = output[k] - reference;
        signal += reference * reference;
        error += difference * difference;
    }
    assert(sqrt(error / signal) < 1e-7);
}

/* With the matching reversed synthesis window, the alias terms cancel.
 * Numerical round-trip is intentionally unquantized and not a decoder. */
static void check_transform_overlap(void) {
    enum { N = L2HC_FRAME_SAMPLES };
    float source[3 * N], coeff[2][N];
    for (int n = 0; n < 3 * N; n++) {
        source[n] = (float)(0.7 * sin(0.029 * n) + 0.2 * cos(2.3 * n));
    }
    for (int f = 0; f < 2; f++) {
        float input[2 * N];
        for (int n = 0; n < 2 * N; n++) input[n] = source[f * N + n] * MDCT_HRA_WINDOW_480_10MS[n];
        compute_fast_mdct(input, coeff[f]);
    }
    double error = 0.0, signal = 0.0;
    for (int n = 0; n < N; n++) {
        double previous = 0.0, next = 0.0;
        for (int k = 0; k < N; k++) {
            const double angle = ((double)k + 0.5) * M_PI / N;
            previous += coeff[0][k] * cos((n + 0.5 + 3 * N / 2) * angle);
            next += coeff[1][k] * cos((n + 0.5 + N / 2) * angle);
        }
        const double value = previous * MDCT_HRA_WINDOW_480_10MS[N - 1 - n]
                           + next * MDCT_HRA_WINDOW_480_10MS[2 * N - 1 - n];
        const double difference = value - source[N + n];
        error += difference * difference;
        signal += (double)source[N + n] * source[N + n];
    }
    assert(sqrt(error / signal) < 2e-7);
}

/* Every sample can be independently full scale. Compute the exact worst
 * MDCT row and use its sign pattern as a legal PCM frame pair. */
static void check_analysis_unattenuated(void) {
    enum { N = L2HC_FRAME_SAMPLES };
    double maximum = 0.0;
    int strongest = 0;
    for (int k = 0; k < N; k++) {
        double row_sum = 0.0;
        for (int n = 0; n < 2 * N; n++) {
            const double angle = (n + 0.5 + N / 2) * (k + 0.5) * M_PI / N;
            row_sum += fabs(cos(angle)) * MDCT_HRA_WINDOW_480_10MS[n];
        }
        row_sum *= 2.0 / N;
        if (row_sum > maximum) { maximum = row_sum; strongest = k; }
    }
    assert(maximum > 1.4);
    printf("Unattenuated full-scale MDCT row bound: %.6f\n", maximum);
    l2hc_native_t enc = l2hc_native_create();
    assert(enc);
    assert(l2hc_native_set_bitrate(enc, 960) == 0);
    for (int f = 0; f < 2; f++) {
        int32_t pcm[2 * N];
        for (int n = 0; n < N; n++) {
            const double angle = (f * N + n + 0.5 + N / 2) * (strongest + 0.5) * M_PI / N;
            pcm[n * 2] = pcm[n * 2 + 1] = cos(angle) < 0 ? INT32_MIN : INT32_MAX;
        }
        check_encoded_frame(enc, pcm, 960);
    }
    const L2hcEncoderState *st = enc;
    assert(fabs(st->mdct_buf[0][strongest] / 8388608.0 - maximum) < 1e-6);
    assert(fabsf(st->mdct_buf[0][strongest]) > 8388608.0f);
    l2hc_native_destroy(enc);
}

int main(void) {
    check_bit_writer();
    ensure_cos_tables();
    check_mdct_precision();
    check_transform_overlap();
    check_analysis_unattenuated();
    check_scale_factor_headroom();
    check_magnitude(-8, 0.0f, 0);
    check_magnitude(-8, 1.0f, 256);
    check_magnitude(-8, nextafterf(8388608.0f, 0.0f), INT_MAX - 127);
    check_magnitude(-8, 8388608.0f, INT_MAX);
    check_magnitude(-8, 10435911.0f, INT_MAX);
    check_magnitude(0, 10435911.0f, 8388607);
    check_magnitude(22, 10435911.0f, 1);
    const double frequencies[] = {25.0, 440.0, 23975.0};
    for (int rate = 640; rate <= 960; rate += 320) {
        check_dense_frames(rate);
        for (int f = 0; f < 3; f++) {
            check_frames(rate, frequencies[f], 0.9);
            check_frames(rate, frequencies[f], 0.999999);
        }
    }
    check_frames(320, 440.0, 0.999999);
    check_frames(480, 440.0, 0.999999);
    puts("L2HC scale-factor headroom, spectral error, magnitude, sign, MDCT and framing regressions passed");
    return 0;
}
