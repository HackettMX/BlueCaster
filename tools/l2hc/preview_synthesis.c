/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* Offline analytical synthesis only; not a decoder or a Bluetooth payload. */
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include "l2hc_native.c"

enum { N = L2HC_FRAME_SAMPLES, CHANNELS = L2HC_CHANNELS };

static void get_base_spectrum(L2hcEncoderState *st) {
    const int16_t *bands = get_active_band_table(st);
    for (int ch = 0; ch < CHANNELS; ch++) {
        for (int b = 0; b < L2HC_NUM_BANDS; b++) {
            const double step = ldexp(1.0, st->quant_scale[ch][b]);
            for (int k = bands[b]; k < bands[b + 1]; k++) {
                st->mdct_buf[ch][k] = (float)(st->q_mdct[ch][k] *
                    (st->q_sign[ch][k] ? step : -step));
            }
        }
    }
    if (st->ms_flag) {
        for (int k = 0; k < N; k++) {
            const float mid = st->mdct_buf[0][k], side = st->mdct_buf[1][k];
            st->mdct_buf[0][k] = mid + side;
            st->mdct_buf[1][k] = mid - side;
        }
    }
}

/* analyze_pcm already applies 2/N. Invert by transposing the cosine
 * matrix, unfolding the antisymmetric/symmetric halves, and using the
 * reversed analysis window. Keep the tail for the next overlap. */
static void synthesize(L2hcEncoderState *st, double tail[CHANNELS][N],
                       int32_t *out, int *clipped) {
    for (int ch = 0; ch < CHANNELS; ch++) {
        double folded[N] = {0};
        for (int k = 0; k < N; k++) {
            const double value = st->mdct_buf[ch][k];
            for (int i = 0; i < N; i++) folded[i] += g_cos_table[k][i] * value;
        }
        for (int i = 0; i < N; i++) {
            const int mirror = i < N / 2 ? i : N - 1 - i;
            const double front = (i < N / 2 ? folded[mirror] : -folded[mirror])
                * MDCT_HRA_WINDOW_480_10MS[2 * N - 1 - i];
            const double sample = (front + tail[ch][i]) * 256.0;
            tail[ch][i] = folded[N / 2 + mirror] * MDCT_HRA_WINDOW_480_10MS[N - 1 - i];
            if (sample >= INT32_MAX) {
                out[i * CHANNELS + ch] = INT32_MAX;
                *clipped = 1;
            } else if (sample <= INT32_MIN) {
                out[i * CHANNELS + ch] = INT32_MIN;
                *clipped = 1;
            } else {
                out[i * CHANNELS + ch] = (int32_t)llround(sample);
            }
        }
    }
}

int main(int argc, char **argv) {
    if (argc != 2 || (strcmp(argv[1], "no-quant") && strcmp(argv[1], "640") && strcmp(argv[1], "960"))) {
        fputs("Usage: preview_synthesis no-quant|640|960 < input.s32le > output.s32le\n", stderr);
        return 1;
    }
#ifdef _WIN32
    if (_setmode(_fileno(stdin), _O_BINARY) == -1 || _setmode(_fileno(stdout), _O_BINARY) == -1) return 1;
#endif
    const int rate = atoi(argv[1]);
    L2hcEncoderState *st = l2hc_native_create();
    if (!st) return 1;
    if (rate) l2hc_native_set_bitrate(st, (uint16_t)rate);
    double tail[CHANNELS][N] = {{0}};
    int32_t in[N * CHANNELS], out[N * CHANNELS];
    uint8_t payload[L2HC_MAX_FRAME_BYTES];
    int clipped = 0;
    size_t pending = 0;
    int status = 0;
    for (;;) {
        const size_t bytes = fread(in, 1, sizeof(in), stdin);
        if (ferror(stdin) || bytes % (sizeof(*in) * CHANNELS) != 0) { status = 1; break; }
        if (!bytes && !pending) break;
        memset((unsigned char *)in + bytes, 0, sizeof(in) - bytes);
        if (rate) {
            if (l2hc_native_encode(st, in, N * CHANNELS, payload, sizeof(payload)) < 0) { status = 1; break; }
            get_base_spectrum(st);
        } else {
            analyze_pcm(st, in);
        }
        synthesize(st, tail, out, &clipped);
        if (pending && fwrite(out, 1, pending, stdout) != pending) { status = 1; break; }
        pending = bytes;
    }
    if (fflush(stdout)) status = 1;
    if (clipped) fputs("Preview: some samples exceeded output range\n", stderr);
    if (status) fputs("Preview: failed to synthesize PCM\n", stderr);
    l2hc_native_destroy(st);
    return status;
}
