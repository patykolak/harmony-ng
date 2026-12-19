/* Infrared sent from a remote's own emitter: rf_ir.h. */
#define _GNU_SOURCE
#include "rf_ir.h"
#include "rf_spi.h"
#include "rf_state.h"

#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int rf_ir_chunks(const uint8_t *blob, size_t len, uint8_t out[][25], int max) {
    if (!blob || len < 16 || len > RF_IR_BLOB_MAX) return 0;
    uint32_t crc = rf_crc32(blob, len);
    int n = 0;
    for (size_t off = 0; off < len && n < max; off += RF_IR_CHUNK_DATA, n++) {
        uint8_t *p = out[n];
        memset(p, 0, 25);
        p[0] = (uint8_t)(crc >> 24);
        p[1] = (uint8_t)(crc >> 16);
        p[2] = (uint8_t)(crc >> 8);
        p[3] = (uint8_t)crc;
        p[4] = (uint8_t)(len >> 8);
        p[5] = (uint8_t)len;
        p[6] = (uint8_t)(off / RF_IR_CHUNK_DATA);
        size_t k = len - off < RF_IR_CHUNK_DATA ? len - off : RF_IR_CHUNK_DATA;
        memcpy(p + 7, blob + off, k);
    }
    return n;
}

/* One frame to the slot, acknowledged (3 tries); the ACK's status, or -1 without one */
static int send_acked(uint8_t slot, uint8_t type, const uint8_t *payload, size_t len) {
    rf_frame_t f;
    rf_build_frame(&f, slot, type, ++g_tx_seq, RF_FLAG_ACK_REQ, payload, len);
    for (int i = 0; i < 3; i++) {
        if (rf_send_frame_acked(&f, 300) == 0) return g_ack_status;
    }
    return -1;
}

typedef struct {
    uint8_t slot;
    int repeats;
    size_t len;
    uint8_t blob[];
} ir_job_t;

static pthread_mutex_t s_send_lock = PTHREAD_MUTEX_INITIALIZER; /* one code at a time, in order */

static int send_to_slot(uint8_t slot, const uint8_t *blob, size_t len, int repeats) {
    uint32_t crc = rf_crc32(blob, len);
    uint8_t play[6] = { (uint8_t)(crc >> 24), (uint8_t)(crc >> 16), (uint8_t)(crc >> 8), (uint8_t)crc,
                        (uint8_t)(repeats > RF_IR_REPEATS_MAX ? RF_IR_REPEATS_MAX : repeats), 0 };
    int st = send_acked(slot, RF_MSG_IR_PLAY, play, sizeof(play));
    if (st < 0 && rf_wake_remote(slot, 3) == 0) {
        /* asleep (a command from the app or Home Assistant, not a key on the remote) */
        st = send_acked(slot, RF_MSG_IR_PLAY, play, sizeof(play));
    }
    if (st == RF_IR_ACK_UNKNOWN) {
        static uint8_t chunks[(RF_IR_BLOB_MAX + RF_IR_CHUNK_DATA - 1) / RF_IR_CHUNK_DATA][25];
        int n = rf_ir_chunks(blob, len, chunks, (int)(sizeof(chunks) / sizeof(chunks[0])));
        for (int i = 0; i < n; i++) {
            st = send_acked(slot, RF_MSG_IR_CODE, chunks[i], 25);
            if (st != RF_IR_ACK_OK) {
                printf("[!] IR to slot %u: chunk %d of %d %s\n", (unsigned)slot, i + 1, n,
                       st < 0 ? "not acknowledged" : "refused");
                return -1;
            }
        }
        st = send_acked(slot, RF_MSG_IR_PLAY, play, sizeof(play));
        printf("[*] IR to slot %u: code %08x sent in %d chunks\n", (unsigned)slot, crc, n);
    }
    if (st != RF_IR_ACK_OK) {
        printf("[!] IR to slot %u: code %08x %s\n", (unsigned)slot, crc,
               st < 0 ? "not acknowledged (the remote did not answer)" : "not sent by the remote");
        return -1;
    }
    return 0;
}

static void *send_worker(void *arg) {
    ir_job_t *job = (ir_job_t *)arg;
    pthread_mutex_lock(&s_send_lock);
    for (int s = 1; s <= MAX_PAIRED_REMOTES; s++) {
        if (job->slot && job->slot != s) continue;
        if (!g_paired_remotes[s - 1].active || !(g_remote_versions[s - 1].caps3 & RF_CAP3_IR_SEND)) continue;
        send_to_slot((uint8_t)s, job->blob, job->len, job->repeats);
    }
    pthread_mutex_unlock(&s_send_lock);
    free(job);
    return NULL;
}

int rf_ir_send(const uint8_t *blob, size_t len, int repeats, int slot) {
    if (!blob || len < 16 || len > RF_IR_SEND_MAX) return -1;
    if (slot < 0 || slot > MAX_PAIRED_REMOTES) return -1;
    int count = 0;
    for (int s = 1; s <= MAX_PAIRED_REMOTES; s++) {
        if (slot && slot != s) continue;
        if (g_paired_remotes[s - 1].active && (g_remote_versions[s - 1].caps3 & RF_CAP3_IR_SEND)) count++;
    }
    if (!count) return 0;
    ir_job_t *job = (ir_job_t *)malloc(sizeof(ir_job_t) + len);
    if (!job) return -1;
    job->slot = (uint8_t)slot;
    job->repeats = repeats < 0 ? 0 : repeats;
    job->len = len;
    memcpy(job->blob, blob, len);
    pthread_t th;
    if (rf_create_thread(&th, 64 * 1024, send_worker, job) != 0) {
        free(job);
        return -1;
    }
    pthread_detach(th);
    return count;
}

static int query_int(const char *q, const char *name, int def) {
    size_t nl = strlen(name);
    for (const char *p = q; p && *p && *p != ' ' && *p != '\r'; p++) {
        if ((p == q || p[-1] == '?' || p[-1] == '&') && strncmp(p, name, nl) == 0 && p[nl] == '=') {
            return atoi(p + nl + 1);
        }
    }
    return def;
}

int rf_ir_api(const char *req) {
    const char *body = strstr(req, "\r\n\r\n");
    if (!body) return 400;
    body += 4;
    const char *line_end = strstr(req, "\r\n");
    char first[256] = {0};
    size_t fl = line_end ? (size_t)(line_end - req) : 0;
    if (fl >= sizeof(first)) fl = sizeof(first) - 1;
    memcpy(first, req, fl);
    const char *q = strchr(first, '?');
    int repeats = q ? query_int(q, "repeats", 0) : 0;
    int slot = q ? query_int(q, "slot", 0) : 0;
    uint8_t *blob = (uint8_t *)malloc(RF_IR_SEND_MAX);
    if (!blob) return 500;
    size_t len = 0;
    for (const char *h = body; isxdigit((unsigned char)h[0]) && isxdigit((unsigned char)h[1]); h += 2) {
        if (len >= RF_IR_SEND_MAX) {
            free(blob);
            return 400;
        }
        unsigned v = 0;
        sscanf(h, "%2x", &v);
        blob[len++] = (uint8_t)v;
    }
    int n = rf_ir_send(blob, len, repeats, slot);
    free(blob);
    if (n < 0) return 400;
    return n > 0 ? 202 : 404;
}
