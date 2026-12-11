/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* Benchmarks dense and tonal stereo, including PCM handoff and framing.
 * Define BENCH_UPSTREAM_API for a locally preserved pre-migration encoder. */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif
#if defined(BENCH_UPSTREAM_API) && defined(_MSC_VER) && !defined(__clang__)
#define __attribute__(x)
#endif
#include "l2hc_native.c"

enum { N = 480, FRAMES = 2000, INPUTS = 64 };

static double now_ms(void) {
#ifdef _WIN32
    LARGE_INTEGER count, frequency;
    QueryPerformanceCounter(&count);
    QueryPerformanceFrequency(&frequency);
    return (double)count.QuadPart * 1000.0 / (double)frequency.QuadPart;
#else
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
#endif
}

static int cmp_double(const void *a, const void *b) {
    const double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static void bench(int rate, int dense) {
    static int32_t pcm[INPUTS][2 * N];
    uint32_t random = 421;
    for (int f = 0; f < INPUTS; f++) {
        for (int k = 0; k < N; k++) {
            for (int ch = 0; ch < 2; ch++) {
                random = 1664525U * random + 1013904223U;
                const double t = (double)(f * N + k) / 48000;
                const double x = dense ? ((double)(random >> 8) / 8388608.0 - 1.0) * 0.8
                    : 0.4 * sin(2 * M_PI * (ch ? 330.0 : 440.0) * t) + 0.2 * cos(2 * M_PI * 2391.0 * t);
                pcm[f][2 * k + ch] = (int32_t)(8388607.0 * x) * 256;
            }
        }
    }
    const double init = now_ms();
    l2hc_native_t enc = l2hc_native_create();
    assert(enc);
    const double startup = now_ms() - init;
#ifdef BENCH_UPSTREAM_API
    const L2hcEncParam params = {48000, 24, 2, N, (int16_t)rate};
    assert(l2hc_native_set_param(enc, &params) == 0);
#else
    assert(l2hc_native_set_bitrate(enc, (uint16_t)rate) == 0);
#endif
    double timings[FRAMES], sum = 0;
    unsigned checksum = 0;
    for (int f = -50; f < FRAMES; f++) {
        uint8_t out[1200];
        const int32_t *input = pcm[(f + INPUTS) % INPUTS];
        const double start = now_ms();
#ifdef BENCH_UPSTREAM_API
        uint8_t packed[2 * N * 3];
        for (int k = 0; k < 2 * N; k++) {
            const uint32_t value = (uint32_t)input[k];
            for (int b = 0; b < 3; b++) packed[3 * k + b] = (uint8_t)(value >> (8 * (1 + b)));
        }
        uint32_t count = 0;
        assert(l2hc_native_encode(enc, packed, sizeof(packed), out, &count) == 0);
        const int bytes = (int)count;
#else
        const int bytes = l2hc_native_encode(enc, input, 2 * N, out, sizeof(out));
#endif
        const double time = now_ms() - start;
        assert(bytes == rate * 10 / 8);
        checksum += out[(f + 50) % bytes];
        if (f >= 0) { timings[f] = time; sum += time; }
    }
    qsort(timings, FRAMES, sizeof(double), cmp_double);
    printf("%d %s: startup %.2f ms, mean %.3f ms, p95 %.3f ms, p99 %.3f ms, checksum %u\n",
           rate, dense ? "dense" : "tones", startup, sum / FRAMES, timings[FRAMES * 95 / 100],
           timings[FRAMES * 99 / 100], checksum);
    l2hc_native_destroy(enc);
}

int main(void) {
    for (int rate = 640; rate <= 960; rate += 320) {
        bench(rate, 0);
        bench(rate, 1);
    }
    return 0;
}
