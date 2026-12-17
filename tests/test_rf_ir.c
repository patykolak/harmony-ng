/*
 * hub_rf's side of IR from a remote's own emitter (payload/source/rf_ir.c): the chunks of a code
 * (CRC-32, length, index, 18 bytes each), POST /api/rf/ir-send (hex body, repeats, the answer when
 * no remote can send it), and a send: RF_MSG_IR_PLAY first, the chunks and the play again when the
 * remote does not hold the code, a sleeping remote woken. The radio is a stub that answers with
 * scripted ACK statuses.
 *
 * Build: gcc -Wall -O2 -Ipayload/source tests/test_rf_ir.c payload/source/rf_ir.c -lpthread
 */
#include "rf_ir.h"
#include "rf_spi.h"
#include "rf_state.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

uint8_t g_tx_seq;
paired_remote_t g_paired_remotes[MAX_PAIRED_REMOTES];
remote_version_t g_remote_versions[MAX_PAIRED_REMOTES];
__thread int g_ack_status;

static int failures;
#define CHECK(cond, ...) do { if (cond) { printf("  [PASS] "); } else { printf("  [FAIL] "); failures++; } printf(__VA_ARGS__); printf("\n"); } while (0)

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static uint8_t s_types[256];
static int s_sent;
static int s_script[64]; /* the ACK status of each acked send in turn; -1: no ACK */
static int s_script_n, s_script_at;
static int s_wakes;

int rf_send_frame(rf_frame_t *frame) {
    (void)frame;
    return 0;
}
int rf_send_frame_acked(rf_frame_t *frame, int timeout_ms) {
    (void)timeout_ms;
    pthread_mutex_lock(&s_lock);
    if (s_sent < 256) s_types[s_sent] = frame->msg_type;
    s_sent++;
    int st = s_script_at < s_script_n ? s_script[s_script_at] : 0;
    s_script_at++;
    pthread_mutex_unlock(&s_lock);
    if (st < 0) return -1;
    g_ack_status = st;
    return 0;
}
int rf_wake_remote(uint8_t slot, int attempts) {
    (void)slot;
    (void)attempts;
    s_wakes++;
    return 0;
}

static void script(const int *st, int n) {
    pthread_mutex_lock(&s_lock);
    memcpy(s_script, st, (size_t)n * sizeof(int));
    s_script_n = n;
    s_script_at = 0;
    s_sent = 0;
    pthread_mutex_unlock(&s_lock);
}

static int settle(void) {
    int last = -1;
    for (int i = 0; i < 40; i++) {
        usleep(15000);
        pthread_mutex_lock(&s_lock);
        int n = s_sent;
        pthread_mutex_unlock(&s_lock);
        if (n == last && i > 4) return n;
        last = n;
    }
    return last;
}

int main(void) {
    uint8_t blob[40];
    for (int i = 0; i < 40; i++) blob[i] = (uint8_t)(i * 7 + 1);

    printf("[-] The chunks of a code\n");
    uint8_t ch[8][25];
    int n = rf_ir_chunks(blob, sizeof(blob), ch, 8);
    uint32_t crc = rf_crc32(blob, sizeof(blob));
    CHECK(n == 3, "40 bytes: 3 chunks of 18 (%d)", n);
    CHECK(ch[0][0] == (uint8_t)(crc >> 24) && ch[2][3] == (uint8_t)crc && ch[1][4] == 0 && ch[1][5] == 40 && ch[2][6] == 2,
          "each with the CRC-32, the length and its index");
    CHECK(memcmp(ch[1] + 7, blob + 18, 18) == 0 && memcmp(ch[2] + 7, blob + 36, 4) == 0 && ch[2][11] == 0,
          "and its 18 bytes, the last one padded with zeros");
    CHECK(rf_ir_chunks(blob, 10, ch, 8) == 0, "a code shorter than a header has none");

    printf("[-] POST /api/rf/ir-send\n");
    char req[256];
    char hex[81];
    for (int i = 0; i < 40; i++) snprintf(hex + i * 2, 3, "%02x", blob[i]);
    snprintf(req, sizeof(req), "POST /api/rf/ir-send?repeats=2 HTTP/1.1\r\nHost: x\r\n\r\n%s", hex);
    CHECK(rf_ir_api(req) == 404, "no remote that can send IR: 404");
    CHECK(rf_ir_api("POST /api/rf/ir-send HTTP/1.1\r\n\r\nzz") == 400, "a body that is not a code: 400");

    g_paired_remotes[0].active = true;
    g_remote_versions[0].caps3 = 0;
    CHECK(rf_ir_api(req) == 404, "a remote without RF_CAP3_IR_SEND does not count");

    printf("[-] A send\n");
    g_remote_versions[0].caps3 = RF_CAP3_IR_SEND;
    int s1[] = { RF_IR_ACK_UNKNOWN, 0, 0, 0, RF_IR_ACK_OK };
    script(s1, 5);
    CHECK(rf_ir_api(req) == 202, "one remote that can: 202, sent from a thread");
    int sent = settle();
    CHECK(sent == 5 && s_types[0] == RF_MSG_IR_PLAY && s_types[1] == RF_MSG_IR_CODE && s_types[3] == RF_MSG_IR_CODE &&
          s_types[4] == RF_MSG_IR_PLAY, "the remote did not hold it: play, 3 chunks, play again (%d frames)", sent);

    int s2[] = { RF_IR_ACK_OK };
    script(s2, 1);
    CHECK(rf_ir_send(blob, sizeof(blob), 1, 0) == 1, "pressed again");
    sent = settle();
    CHECK(sent == 1 && s_types[0] == RF_MSG_IR_PLAY, "a cached code: one frame (%d)", sent);

    int s3[] = { -1, -1, -1, RF_IR_ACK_OK };
    script(s3, 4);
    s_wakes = 0;
    rf_ir_send(blob, sizeof(blob), 0, 1);
    sent = settle();
    CHECK(s_wakes == 1 && sent == 4, "a remote that does not answer is woken, then asked again (%d frames)", sent);

    int s4[] = { RF_IR_ACK_UNKNOWN, 0, RF_IR_ACK_FAILED };
    script(s4, 3);
    rf_ir_send(blob, sizeof(blob), 0, 0);
    sent = settle();
    CHECK(sent == 3, "a chunk the remote refuses ends the send (%d frames)", sent);

    CHECK(rf_ir_send(blob, sizeof(blob), 0, 2) == 0, "slot 2 is not paired: none");
    CHECK(rf_ir_send(blob, 8, 0, 0) == -1, "a code shorter than a header: refused");

    if (failures) {
        printf("test_rf_ir: %d FAILED\n", failures);
        return 1;
    }
    printf("test_rf_ir: all passed\n");
    return 0;
}
