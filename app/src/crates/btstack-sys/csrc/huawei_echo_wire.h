/* SPDX-License-Identifier: Apache-2.0 OR MIT */
#ifndef BLUECASTER_HUAWEI_ECHO_WIRE_H
#define BLUECASTER_HUAWEI_ECHO_WIRE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define HUAWEI_ECHO_MAX 64

/* Wire facts documented by CodecInjector PR #2 (cc063853). The profile
 * block below is the reported handset's baseline, with UHD bit 26 clear. */
static const uint8_t huawei_echo_profile[] = {9, 9, 0, 0, 1, 0x5a, 0x81, 0xe8, 0x03, 1, 2, 5};

static uint16_t huawei_echo_crc(const uint8_t *bytes, size_t len){
    uint16_t crc = 0;
    for (size_t i = 0; i < len; i++){
        crc ^= (uint16_t)((uint16_t)bytes[i] << 8);
        for (unsigned bit = 0; bit < 8; bit++){
            const uint16_t poly = (crc & 0x8000u) ? 0x8005u : 0;
            crc = (uint16_t)((crc << 1) ^ poly);
        }
    }
    return crc;
}

static size_t huawei_echo_frame(uint8_t *out, uint8_t magic, uint8_t svc, uint8_t cmd,
                                const uint8_t *payload, size_t len){
    out[0] = magic;
    out[1] = svc;
    out[2] = cmd;
    memcpy(out + 3, payload, len);
    const uint16_t crc = huawei_echo_crc(out, len + 3);
    out[len + 3] = (uint8_t)crc;
    out[len + 4] = (uint8_t)(crc >> 8);
    return len + 5;
}

static bool huawei_echo_valid(const uint8_t *data, size_t len, size_t limit){
    if (len < 5 || len > limit) return false;
    const uint16_t crc = huawei_echo_crc(data, len - 2);
    return data[len - 2] == (uint8_t)crc && data[len - 1] == (uint8_t)(crc >> 8);
}

/* Strict TLV walk. Unknown tags are harmless, malformed or duplicate known
 * fields are not. The two tables below describe different wire messages. */
static bool huawei_echo_fields(const uint8_t *p, size_t len, const uint8_t sizes[4],
                               const uint8_t tags[4], uint8_t *out){
    uint8_t seen = 0;
    while (len >= 3){
        size_t n = p[1] | ((size_t)p[2] << 8);
        if (n > len - 3) return false;
        size_t pos = 0;
        for (unsigned i = 0; i < 4; i++){
            if (tags[i] == p[0]){
                if (n != sizes[i] || (seen & (1u << i))) return false;
                seen |= (uint8_t)(1u << i);
                memcpy(out + pos, p + 3, n);
                break;
            }
            pos += sizes[i];
        }
        p += n + 3;
        len -= n + 3;
    }
    return len == 0 && seen == 15;
}

static bool huawei_echo_peer_profile(const uint8_t *p, size_t len){
    if (len == 9 || (len == 12 && p[0] == 9 && p[1] == 9 && p[2] == 0)) return true;
    const uint8_t sizes[] = {1, 4, 1, 2};
    const uint8_t tags[] = {1, 3, 4, 5};
    uint8_t fields[8];
    return huawei_echo_fields(p, len, sizes, tags, fields);
}

static bool huawei_echo_known(uint8_t svc, uint8_t cmd){
    return (svc == 1 && cmd == 1) || (svc == 5 && cmd == 1) || (svc == 8 && cmd == 10);
}

static size_t huawei_echo_reply(const uint8_t *data, size_t len, bool allow_ack, uint8_t *out, bool *acked){
    *acked = false;
    if (len < 5 || data[0] != 0x3f) return 0;
    const uint8_t svc = data[1], cmd = data[2];
    if (!huawei_echo_known(svc, cmd)){
        /* A captured 04/03 request is longer than 64 bytes. No request
         * body is copied, except the first byte (message type). */
        if (!allow_ack || len == 5 || !huawei_echo_valid(data, len, 256)) return 0;
        const uint8_t ack[] = {data[3], 1, 0, 0};
        *acked = true;
        return huawei_echo_frame(out, 0xf3, svc, cmd, ack, sizeof(ack));
    }
    if (!huawei_echo_valid(data, len, HUAWEI_ECHO_MAX)) return 0;
    if (svc == 5 && cmd == 1 && len == 17 && data[3] == 9 && data[4] == 9 && data[5] == 0){
        return huawei_echo_frame(out, 0xf3, svc, cmd, huawei_echo_profile, sizeof(huawei_echo_profile));
    }
    if (svc == 1 && cmd == 1 && len > 5 && data[3] == 1){
        const uint8_t services[] = {1, 10, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
        return huawei_echo_frame(out, 0xf3, svc, cmd, services, sizeof(services));
    }
    if (svc == 8 && cmd == 10){
        const uint8_t sizes[] = {4, 1, 2, 6};
        const uint8_t tags[] = {1, 2, 3, 4};
        uint8_t audio[16] = {45, 13, 0};
        if (huawei_echo_fields(data + 3, len - 5, sizes, tags, audio + 3)){
            return huawei_echo_frame(out, 0xf3, svc, cmd, audio, sizeof(audio));
        }
    }
    return 0;
}
#endif
