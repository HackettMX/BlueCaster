/* SPDX-License-Identifier: Apache-2.0 OR MIT */
/* Included in the patched l2cap.c, so Echo uses BTstack's own packet
 * serializer and ACL credits. All access is on its run-loop thread. */
#include "huawei_echo_wire.h"

#define HUAWEI_ECHO_QUEUE 4
static struct {
    bool armed;
    bool allow_ack;
    bd_addr_t target;
    hci_con_handle_t handle;
    bool started;
    bool send_request;
    uint8_t request_id;
    unsigned count;
    struct {
        uint8_t id;
        uint8_t len;
        bool ack;
        uint8_t data[HUAWEI_ECHO_MAX];
    } pending[HUAWEI_ECHO_QUEUE];
} bc_echo;

void bluecaster_huawei_echo_arm(const uint8_t *addr, bool allow_ack){
    memset(&bc_echo, 0, sizeof(bc_echo));
    bc_echo.handle = HCI_CON_HANDLE_INVALID;
    if (addr){
        memcpy(bc_echo.target, addr, sizeof(bd_addr_t));
        bc_echo.armed = true;
        bc_echo.allow_ack = allow_ack;
    }
}

static bool bc_echo_matches(const hci_connection_t *conn){
    return bc_echo.armed && conn && conn->address_type == BD_ADDR_TYPE_ACL &&
           memcmp(conn->address, bc_echo.target, sizeof(bd_addr_t)) == 0;
}

static bool bc_echo_encrypted(hci_con_handle_t handle){
    return bc_echo_matches(hci_connection_for_handle(handle)) && gap_security_level(handle) >= LEVEL_2;
}

static void bc_echo_run(void);

bool bluecaster_huawei_echo_start(hci_con_handle_t handle){
    if (!bc_echo_encrypted(handle) || bc_echo.started) return false;
    bc_echo.started = true;
    bc_echo.handle = handle;
    bc_echo.send_request = true;
    bc_echo_run();
    return true;
}

static void bc_echo_disconnected(hci_con_handle_t handle){
    if (!bc_echo.armed || bc_echo.handle != handle) return;
    bc_echo.handle = HCI_CON_HANDLE_INVALID;
    bc_echo.started = false;
    bc_echo.send_request = false;
    bc_echo.request_id = 0;
    bc_echo.count = 0;
}

static bool bc_echo_receive(hci_con_handle_t handle, uint8_t code, uint8_t id,
                             const uint8_t *data, uint16_t len){
    if (!bc_echo_encrypted(handle) || id == 0) return false;
    if (code == ECHO_RESPONSE){
        if (id != bc_echo.request_id) return false;
        if (huawei_echo_valid(data, len, HUAWEI_ECHO_MAX) && data[0] == 0xf3 && data[1] == 5 && data[2] == 1 &&
            huawei_echo_peer_profile(data + 3, len - 5)){
            log_info("BlueCaster: Huawei Echo1 peer profile received (id %u, %u bytes)", id, len);
        } else {
            log_info("BlueCaster: Huawei Echo1 got no valid peer profile (id %u, %u bytes)", id, len);
        }
        bc_echo.request_id = 0;
        return true;
    }
    if (bc_echo.count == HUAWEI_ECHO_QUEUE) return false;
    uint8_t *out = bc_echo.pending[bc_echo.count].data;
    size_t size = huawei_echo_reply(data, len, bc_echo.allow_ack, out, &bc_echo.pending[bc_echo.count].ack);
    if (size == 0) return false;
    bc_echo.pending[bc_echo.count].id = id;
    bc_echo.pending[bc_echo.count].len = (uint8_t)size;
    bc_echo.handle = handle;
    bc_echo.count++;
    return true;
}

static void bc_echo_run(void){
    if (!bc_echo.armed || (!bc_echo.count && !bc_echo.send_request)) return;
    hci_connection_t *conn = hci_connection_for_bd_addr_and_type(bc_echo.target, BD_ADDR_TYPE_ACL);
    if (!conn || gap_security_level(conn->con_handle) < LEVEL_2) return;
    const hci_con_handle_t handle = conn->con_handle;
    if (!hci_can_send_acl_packet_now(handle)) return;
    if (bc_echo.count){
        uint8_t id = bc_echo.pending[0].id;
        bool ack = bc_echo.pending[0].ack;
        uint8_t svc = bc_echo.pending[0].data[1], cmd = bc_echo.pending[0].data[2];
        if (l2cap_send_classic_signaling_packet(handle, ECHO_RESPONSE, id,
                bc_echo.pending[0].len, bc_echo.pending[0].data) != ERROR_CODE_SUCCESS) return;
        bc_echo.count--;
        memmove(bc_echo.pending, bc_echo.pending + 1, bc_echo.count * sizeof(bc_echo.pending[0]));
        if (ack){
            log_info("BlueCaster: Huawei Hiecho generic ACK for %02x/%02x (id %u)", svc, cmd, id);
        } else {
            log_info("BlueCaster: Huawei Hiecho replied to %02x/%02x (id %u)", svc, cmd, id);
        }
        if (bc_echo.count || !bc_echo.send_request || !hci_can_send_acl_packet_now(handle)) return;
    }
    uint8_t frame[5 + sizeof(huawei_echo_profile)];
    size_t len = huawei_echo_frame(frame, 0x3f, 5, 1, huawei_echo_profile, sizeof(huawei_echo_profile));
    uint8_t id = l2cap_next_sig_id();
    if (l2cap_send_classic_signaling_packet(handle, ECHO_REQUEST, id, (int)len, frame) != ERROR_CODE_SUCCESS) return;
    bc_echo.send_request = false;
    bc_echo.request_id = id;
    log_info("BlueCaster: Huawei Echo1 request sent (id %u)", id);
}
