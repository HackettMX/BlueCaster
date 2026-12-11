/* SPDX-License-Identifier: MIT
 * Adapted for BlueCaster from the upstream encoder. See ../SOURCE.md. */
#ifndef L2HC_NATIVE_H
#define L2HC_NATIVE_H

#include <stddef.h>
#include <stdint.h>

#define L2HC_FRAME_SAMPLES 480
#define L2HC_CHANNELS 2
#define L2HC_MAX_KBPS 960
#define L2HC_MAX_FRAME_BYTES (L2HC_MAX_KBPS * 10 / 8)

typedef void *l2hc_native_t;

/* Creation is serialized by the Rust wrapper for shared table initialization. */
l2hc_native_t l2hc_native_create(void);
void l2hc_native_destroy(l2hc_native_t enc);
void l2hc_native_reset(l2hc_native_t enc);
int l2hc_native_set_bitrate(l2hc_native_t enc, uint16_t kbps);
/* Returns the number of bytes written or a negative error code. */
int l2hc_native_encode(l2hc_native_t enc, const int32_t *pcm, size_t samples,
                      uint8_t *out, size_t out_capacity);

#endif
