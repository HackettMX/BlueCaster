/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* Local driver for the bundled encoder: three quiet test tones. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include "l2hc_native.h"

enum { RATE = 48000, SAMPLES = 480, CHANNELS = 2, FRAMES = 500 };

static int32_t sample(int n, int ch, int channel_check) {
    /* 0.5, 2.0 and 3.5 s start; each tone is 1 s with a 10 ms fade. */
    const int since_lead = n - RATE / 2;
    if (since_lead < 0) return 0;
    const int step = since_lead / (RATE * 3 / 2);
    const int t = since_lead % (RATE * 3 / 2);
    if (step >= 3 || t >= RATE) return 0;
    /* On request: left only, right only, then both (distinct pitches). */
    if (channel_check && ((step == 0 && ch == 1) || (step == 1 && ch == 0))) return 0;
    const int freq[] = {440, 660, 880};
    const int pitch = channel_check && step == 2 && ch == 1 ? 550 : freq[step];
    const int edge = t < RATE / 2 ? t : RATE - 1 - t;
    const double fade = edge < SAMPLES ? (double)edge / SAMPLES : 1.0;
    return (int32_t)(0.12 * 8388607.0 * fade * sin(6.283185307179586 * pitch * t / RATE));
}

int main(int argc, char **argv) {
    const int channel_check = argc == 3 && strcmp(argv[2], "--channel-check") == 0;
    const int bitrate = argc >= 2 && strcmp(argv[1], "320") == 0 ? 320
                      : argc >= 2 && strcmp(argv[1], "480") == 0 ? 480
                      : argc >= 2 && strcmp(argv[1], "640") == 0 ? 640
                      : argc >= 2 && strcmp(argv[1], "960") == 0 ? 960 : 0;
    if (!bitrate || (argc != 2 && !channel_check)) {
        fputs("Expected 320, 480, 640, or 960 kbps [--channel-check]\n", stderr);
        return 1;
    }
    const uint32_t frame_bytes = bitrate * 10 / 8;
#ifdef _WIN32
    if (_setmode(_fileno(stdout), _O_BINARY) < 0) return 1;
#endif
    l2hc_native_t enc = l2hc_native_create();
    if (!enc) return 1;
    if (l2hc_native_set_bitrate(enc, (uint16_t)bitrate) != 0) {
        fprintf(stderr, "L2HC encoder rejected the %d kbps profile\n", bitrate);
        l2hc_native_destroy(enc);
        return 1;
    }
    for (int i = 0; i < FRAMES; ++i) {
        int32_t pcm[SAMPLES * CHANNELS];
        for (int j = 0; j < SAMPLES; ++j) {
            for (int ch = 0; ch < CHANNELS; ++ch) {
                pcm[j * CHANNELS + ch] = sample(i * SAMPLES + j, ch, channel_check) * 256;
            }
        }
        uint8_t frame[L2HC_MAX_FRAME_BYTES];
        const int bytes = l2hc_native_encode(enc, pcm, SAMPLES * CHANNELS, frame, sizeof(frame));
        if (bytes != (int)frame_bytes || fwrite(frame, 1, frame_bytes, stdout) != frame_bytes) {
            fprintf(stderr, "L2HC frame %d: expected %u bytes, got %d\n", i, (unsigned)frame_bytes, bytes);
            l2hc_native_destroy(enc);
            return 1;
        }
    }
    l2hc_native_destroy(enc);
    return fflush(stdout) != 0;
}
