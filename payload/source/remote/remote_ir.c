/* Infrared from the remote's own emitter: remote_ir.h. */
#define _GNU_SOURCE
#include "remote_ir.h"
#include "../rf_proto.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

/* ── the bit period, as hal's mcbsp_ir_pulse_bits() ── */

unsigned remote_ir_pulse_bits(uint32_t period_ns, uint32_t *bit_ns) {
    if (bit_ns) *bit_ns = 0;
    if (period_ns == 0) return 0;
    uint32_t ir_freq = 1000000000u / period_ns;
    unsigned best_n = 0;
    uint32_t best_err = 0x7fffffffu;
    for (unsigned n = 2; n <= 72; n += 2) {
        uint32_t bp = (period_ns + n - 1) / n;                 /* the bit period, ns */
        if (bp == 0) continue;
        uint32_t r2 = 31250000u / bp;                           /* the bit rate / 32 */
        if (r2 == 0) continue;
        uint32_t div = (uint32_t)((149999999ull + r2) / (32ull * r2));
        if (div == 0 || div > 255) continue;
        uint32_t bitclk = REMOTE_IR_MCBSP_HZ / div;
        if (bitclk > REMOTE_IR_BITCLK_MAX) continue;
        uint32_t f = bitclk / n;
        uint32_t err = f > ir_freq ? f - ir_freq : ir_freq - f;
        if (err >= best_err) continue;
        best_err = err;
        best_n = n;
        if (err == 0) break;
    }
    if (best_n && bit_ns) *bit_ns = (period_ns + best_n - 1) / best_n;
    return best_n;
}

/* ── the bit writer: most significant bit of each byte first, as hal's ── */

typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t bits;
    int failed;
} bitw_t;

static void put_bits(bitw_t *w, int one, unsigned count) {
    if (w->failed) return;
    size_t need = (w->bits + count + 7) / 8;
    if (need > w->cap) {
        size_t cap = w->cap ? w->cap : 8192;
        while (cap < need) cap *= 2;
        uint8_t *nb = (uint8_t *)realloc(w->buf, cap);
        if (!nb) {
            w->failed = 1;
            return;
        }
        memset(nb + w->cap, 0, cap - w->cap);
        w->buf = nb;
        w->cap = cap;
    }
    if (one) {
        for (unsigned i = 0; i < count; i++) {
            size_t b = w->bits + i;
            w->buf[b >> 3] |= (uint8_t)(0x80u >> (b & 7));
        }
    }
    w->bits += count; /* zeros: the buffer is zeroed */
}

/* the zero padding hal's writer adds at each flush */
static void pad_byte(bitw_t *w) {
    if (w->bits & 7) put_bits(w, 0, 8 - (unsigned)(w->bits & 7));
}

typedef struct {
    uint32_t period_ns;
    unsigned on_bits, off_bits;
} carrier_t;

/* One sequence of the blob at loc: its word count, then the words. 0, or -1 when it is not in
 * the blob. */
static int put_sequence(bitw_t *w, const carrier_t *c, const uint8_t *blob, size_t len, size_t loc) {
    if (loc + 2 > len) return -1;
    size_t count = ((size_t)blob[loc] << 8) | blob[loc + 1];
    if (loc + 2 + count * 2 > len) return -1;
    for (size_t i = 0; i < count; i++) {
        uint16_t word = (uint16_t)((blob[loc + 2 + i * 2] << 8) | blob[loc + 3 + i * 2]);
        uint64_t dur_ns = (uint64_t)(word & 0x7fff) * 1000u;
        int mark = (word & 0x8000) != 0;
        /* hal: a carrier period goes out while what is left reaches half a period */
        if (dur_ns < c->period_ns / 2) continue;
        for (uint64_t sent = 0; dur_ns - c->period_ns / 2 >= sent; sent += c->period_ns) {
            put_bits(w, mark, c->on_bits);
            put_bits(w, 0, c->off_bits);
        }
    }
    pad_byte(w);
    return w->failed ? -1 : 0;
}

static size_t seq_loc(const uint8_t *blob, size_t len, int at, size_t fallback, int need_words) {
    size_t loc = ((size_t)blob[at] << 8) | blob[at + 1];
    if (loc < 16 || loc + 2 > len) return fallback;
    if (need_words && !blob[loc] && !blob[loc + 1]) return fallback; /* a word count of 0 is none */
    return loc;
}

int remote_ir_encode(const uint8_t *blob, size_t blob_len, int repeats, uint8_t **out, size_t *out_len,
                     uint32_t *clock) {
    if (!blob || blob_len < 16 || !out || !out_len || !clock) return -1;
    *out = NULL;
    *out_len = 0;
    carrier_t c;
    c.period_ns = ((uint32_t)blob[1] << 24) | ((uint32_t)blob[2] << 16) | ((uint32_t)blob[3] << 8) | blob[4];
    if (c.period_ns == 0) c.period_ns = 1000000000u / 38000u;
    uint32_t bit_ns = 0;
    unsigned n = remote_ir_pulse_bits(c.period_ns, &bit_ns);
    if (!n || !bit_ns) return -1;
    unsigned duty = blob[5];
    if (duty < 1 || duty > 50) duty = 50;
    c.on_bits = (n * duty + 99) / 100;
    c.off_bits = n - c.on_bits;
    *clock = 31250000u / bit_ns;

    size_t start = seq_loc(blob, blob_len, 10, 16, 0);
    size_t repeat = seq_loc(blob, blob_len, 12, start, 1);    /* no repeat sequence: the frame again */
    size_t finish = seq_loc(blob, blob_len, 14, 0, 1);        /* 0: none */
    if (repeats < 0) repeats = 0;
    if (repeats > RF_IR_REPEATS_MAX) repeats = RF_IR_REPEATS_MAX;

    bitw_t w = {0};
    uint32_t pre_ns = (uint32_t)(((blob[6] << 8) | blob[7])) * 1000u;
    for (uint32_t t = 0; t < pre_ns; t += c.period_ns) put_bits(&w, 0, n);
    pad_byte(&w);
    int rc = put_sequence(&w, &c, blob, blob_len, start);
    for (int i = 0; rc == 0 && i < repeats; i++) rc = put_sequence(&w, &c, blob, blob_len, repeat);
    if (rc == 0 && finish) rc = put_sequence(&w, &c, blob, blob_len, finish);
    put_bits(&w, 0, 32);
    pad_byte(&w);
    if (rc != 0 || w.failed) {
        free(w.buf);
        return -1;
    }
    *out = w.buf;
    *out_len = w.bits / 8;
    return 0;
}

/* ── sending ── */

/* The most one write() takes (harmony_ir.c: SZ_1M) */
#define REMOTE_IR_MAX_BITS_BYTES (1024u * 1024u)

/* The emitter, opened once; the stock hal opens it write-only */
static int s_fd = -1;
static pthread_mutex_t s_dev_lock = PTHREAD_MUTEX_INITIALIZER;

static int ir_open_locked(void) {
    if (s_fd >= 0) return 0;
    s_fd = open(REMOTE_IR_DEVICE, O_WRONLY | O_CLOEXEC);
    if (s_fd < 0) {
        printf("[!] IR: cannot open %s: %s\n", REMOTE_IR_DEVICE, strerror(errno));
        return -1;
    }
    return 0;
}

/* Called from the RF thread (the version report): it must never wait for a send in progress,
 * which holds the lock for as long as the driver takes. While one is on, the emitter is open. */
int remote_ir_available(void) {
    if (pthread_mutex_trylock(&s_dev_lock) != 0) return 1;
    int ok = ir_open_locked() == 0;
    pthread_mutex_unlock(&s_dev_lock);
    return ok;
}

static int ir_send_bits(const uint8_t *bits, size_t len, uint32_t clock) {
    pthread_mutex_lock(&s_dev_lock);
    int rc = ir_open_locked();
    if (rc == 0 && ioctl(s_fd, IR_IOC_CLOCK, clock) < 0) {
        printf("[!] IR: cannot set the bit clock %u: %s\n", clock, strerror(errno));
        rc = -1;
    }
    /* One write(), one buffer: the stock hal wrote 8 KB at a time, which the 2.6.37 driver chained
     * in linked EDMA slots; the 6.18 driver sends each buffer as its own DMA transfer, and the
     * EDMA clears the McBSP's pending transmit event when it starts the next one, so a second
     * buffer never starts (the emitter then repeats its last word until a restart). */
    if (rc == 0 && len > REMOTE_IR_MAX_BITS_BYTES) {
        printf("[!] IR: %zu bytes of bits, more than %u\n", len, (unsigned)REMOTE_IR_MAX_BITS_BYTES);
        rc = -1;
    }
    while (rc == 0) {
        ssize_t w = write(s_fd, bits, len);
        if (w < 0 && errno == EINTR) continue;
        if (w != (ssize_t)len) {
            printf("[!] IR: write: %s\n", w < 0 ? strerror(errno) : "short write");
            rc = -1;
        }
        break;
    }
    if (rc == 0 && ioctl(s_fd, IR_IOC_START, 0) < 0) {
        printf("[!] IR: cannot start: %s\n", strerror(errno));
        rc = -1;
    }
    if (rc == 0 && ioctl(s_fd, IR_IOC_COMPLETE, 0) < 0) {
        printf("[!] IR: did not complete: %s\n", strerror(errno));
        rc = -1;
    }
    if (rc != 0 && s_fd >= 0) {
        close(s_fd); /* opened again for the next code */
        s_fd = -1;
    }
    pthread_mutex_unlock(&s_dev_lock);
    return rc;
}

/* ── the code cache ── */

#define IR_CACHE_SLOTS 6
#define IR_CHUNKS_MAX ((RF_IR_BLOB_MAX + RF_IR_CHUNK_DATA - 1) / RF_IR_CHUNK_DATA)

typedef struct {
    uint32_t crc;
    uint16_t len;
    uint8_t have[(IR_CHUNKS_MAX + 7) / 8];
    int complete;
    unsigned long used; /* for the least recently used one */
    uint8_t data[RF_IR_BLOB_MAX];
} ir_code_t;

static ir_code_t s_cache[IR_CACHE_SLOTS];
static unsigned long s_use_counter;
static pthread_mutex_t s_cache_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static ir_code_t *cache_find_locked(uint32_t crc, int complete_only) {
    for (int i = 0; i < IR_CACHE_SLOTS; i++) {
        if (s_cache[i].len && s_cache[i].crc == crc && (!complete_only || s_cache[i].complete)) return &s_cache[i];
    }
    return NULL;
}

int remote_ir_code_chunk(const uint8_t *p, size_t len) {
    if (!p || len < 7) return RF_IR_ACK_FAILED;
    uint32_t crc = be32(p);
    unsigned total = ((unsigned)p[4] << 8) | p[5];
    unsigned idx = p[6];
    unsigned chunks = (total + RF_IR_CHUNK_DATA - 1) / RF_IR_CHUNK_DATA;
    if (total < 16 || total > RF_IR_BLOB_MAX || idx >= chunks) return RF_IR_ACK_FAILED;
    pthread_mutex_lock(&s_cache_lock);
    ir_code_t *c = cache_find_locked(crc, 0);
    if (c && c->len != total) c = NULL;
    if (!c) {
        /* a free slot, else the least recently used one */
        c = &s_cache[0];
        for (int i = 0; i < IR_CACHE_SLOTS; i++) {
            if (!s_cache[i].len) {
                c = &s_cache[i];
                break;
            }
            if (s_cache[i].used < c->used) c = &s_cache[i];
        }
        memset(c->have, 0, sizeof(c->have));
        c->crc = crc;
        c->len = (uint16_t)total;
        c->complete = 0;
        c->used = ++s_use_counter;
    }
    unsigned off = idx * RF_IR_CHUNK_DATA;
    unsigned n = total - off < RF_IR_CHUNK_DATA ? total - off : RF_IR_CHUNK_DATA;
    memcpy(c->data + off, p + 7, n);
    c->have[idx / 8] |= (uint8_t)(1u << (idx % 8));
    int all = 1;
    for (unsigned i = 0; i < chunks; i++) {
        if (!(c->have[i / 8] & (1u << (i % 8)))) {
            all = 0;
            break;
        }
    }
    int rc = RF_IR_ACK_OK;
    if (all && !c->complete) {
        if (rf_crc32(c->data, c->len) == crc) {
            c->complete = 1;
        } else {
            printf("[!] IR: code %08x arrived with another CRC, dropped\n", crc);
            c->len = 0;
            rc = RF_IR_ACK_FAILED;
        }
    }
    pthread_mutex_unlock(&s_cache_lock);
    return rc;
}

/* One code waits while another is on air: a newer press takes its place */
typedef struct {
    uint8_t *blob;
    size_t len;
    int repeats;
} ir_job_t;

static pthread_mutex_t s_job_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_job_cond = PTHREAD_COND_INITIALIZER;
static ir_job_t s_job;
static int s_worker;

static void *ir_worker(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&s_job_lock);
        while (!s_job.blob) pthread_cond_wait(&s_job_cond, &s_job_lock);
        ir_job_t job = s_job;
        s_job.blob = NULL;
        pthread_mutex_unlock(&s_job_lock);
        uint8_t *bits = NULL;
        size_t nbits = 0;
        uint32_t clock = 0;
        if (remote_ir_encode(job.blob, job.len, job.repeats, &bits, &nbits, &clock) != 0) {
            printf("[!] IR: the code does not encode (%zu bytes)\n", job.len);
        } else if (ir_send_bits(bits, nbits, clock) == 0) {
            printf("[*] IR: sent %zu bytes of bits (clock %u, %d repeat parts)\n", nbits, clock, job.repeats);
        }
        free(bits);
        free(job.blob);
    }
    return NULL;
}

int remote_ir_play(const uint8_t *p, size_t len) {
    if (!p || len < 6) return RF_IR_ACK_FAILED;
    uint32_t crc = be32(p);
    pthread_mutex_lock(&s_cache_lock);
    ir_code_t *c = cache_find_locked(crc, 1);
    uint8_t *copy = NULL;
    size_t clen = 0;
    if (c) {
        c->used = ++s_use_counter;
        clen = c->len;
        copy = (uint8_t *)malloc(clen);
        if (copy) memcpy(copy, c->data, clen);
    }
    pthread_mutex_unlock(&s_cache_lock);
    if (!c) return RF_IR_ACK_UNKNOWN;
    if (!copy) return RF_IR_ACK_FAILED;
    pthread_mutex_lock(&s_job_lock);
    if (!s_worker) {
        pthread_t th;
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setstacksize(&at, 64 * 1024);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&th, &at, ir_worker, NULL) == 0) s_worker = 1;
        pthread_attr_destroy(&at);
    }
    if (!s_worker) {
        pthread_mutex_unlock(&s_job_lock);
        free(copy);
        return RF_IR_ACK_FAILED;
    }
    free(s_job.blob); /* a press not yet on air gives way to this one */
    s_job.blob = copy;
    s_job.len = clen;
    s_job.repeats = p[4] > RF_IR_REPEATS_MAX ? RF_IR_REPEATS_MAX : p[4];
    pthread_cond_signal(&s_job_cond);
    pthread_mutex_unlock(&s_job_lock);
    return RF_IR_ACK_OK;
}
