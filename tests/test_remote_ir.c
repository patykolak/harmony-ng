/*
 * The remote's own IR emitter (payload/source/remote/remote_ir.c): the bits per carrier period
 * as the stock hal chooses them, the bitstream of a code (decoded back to marks and spaces), the
 * code cache filled by RF_MSG_IR_CODE chunks and checked by CRC-32, and RF_MSG_IR_PLAY of a code
 * that is not cached. /dev/ir is not opened.
 *
 * Build: gcc -Wall -O2 -Ipayload/source -Ipayload/source/remote tests/test_remote_ir.c \
 *            payload/source/remote/remote_ir.c -lpthread
 */
#include "remote_ir.h"
#include "rf_proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(cond, ...) do { if (cond) { printf("  [PASS] "); } else { printf("  [FAIL] "); failures++; } printf(__VA_ARGS__); printf("\n"); } while (0)

static void put16(uint8_t *p, unsigned v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

/* A blob as ir_encoder.c makes it: 38 kHz, duty 33 %, lead-in 0, a start sequence of
 * mark 9000 / space 4500 / mark 560 / space 1690 / mark 560 / space 40000, a repeat sequence of
 * mark 9000 / space 2250 / mark 560 / space 40000 */
static size_t make_blob(uint8_t *b, unsigned pre_us, int with_repeat) {
    memset(b, 0, 64);
    uint32_t period = 1000000000u / 38000u;
    b[0] = 1;
    b[1] = (uint8_t)(period >> 24);
    b[2] = (uint8_t)(period >> 16);
    b[3] = (uint8_t)(period >> 8);
    b[4] = (uint8_t)period;
    b[5] = 33;
    put16(&b[6], pre_us);
    static const unsigned start[] = { 0x8000 | 9000, 4500, 0x8000 | 560, 1690, 0x8000 | 560, 30000 };
    static const unsigned rep[] = { 0x8000 | 9000, 2250, 0x8000 | 560, 30000 };
    size_t at = 16;
    put16(&b[10], (unsigned)at);
    put16(&b[at], 6);
    for (int i = 0; i < 6; i++) put16(&b[at + 2 + i * 2], start[i]);
    at += 2 + 12;
    if (with_repeat) {
        put16(&b[12], (unsigned)at);
        put16(&b[at], 4);
        for (int i = 0; i < 4; i++) put16(&b[at + 2 + i * 2], rep[i]);
        at += 2 + 8;
    }
    return at;
}

/* The marks and spaces of a bitstream: a carrier period with any 1 bit is mark. Durations in
 * carrier periods; returns how many runs. */
static int runs(const uint8_t *bits, size_t len, unsigned n, int *mark, unsigned *periods, int max) {
    int k = -1;
    size_t total = len * 8;
    for (size_t p = 0; p + n <= total; p += n) {
        int m = 0;
        for (unsigned i = 0; i < n; i++) {
            size_t b = p + i;
            if (bits[b >> 3] & (0x80u >> (b & 7))) m = 1;
        }
        if (k < 0 || mark[k] != m) {
            if (k + 1 >= max) break;
            k++;
            mark[k] = m;
            periods[k] = 0;
        }
        periods[k]++;
    }
    return k + 1;
}

int main(void) {
    printf("[-] Bits per carrier period, as hal's mcbsp_ir_pulse_bits()\n");
    uint32_t bit_ns = 0;
    CHECK(remote_ir_pulse_bits(1000000000u / 38000u, &bit_ns) == 28 && bit_ns == 940, "38 kHz: 28 bits of 940 ns (%u)", bit_ns);
    CHECK(remote_ir_pulse_bits(1000000000u / 40000u, &bit_ns) == 30 && bit_ns == 834, "40 kHz: 30 bits, exact");
    CHECK(remote_ir_pulse_bits(1000000000u / 36000u, &bit_ns) == 20, "36 kHz: 20 bits");
    CHECK(remote_ir_pulse_bits(1000000000u / 56000u, &bit_ns) == 12, "56 kHz: 12 bits");
    CHECK(remote_ir_pulse_bits(0, &bit_ns) == 0, "no period: none");

    printf("[-] The bitstream of a press\n");
    uint8_t blob[64];
    size_t blen = make_blob(blob, 0, 1);
    uint8_t *bits = NULL;
    size_t nbytes = 0;
    uint32_t clock = 0;
    int rc = remote_ir_encode(blob, blen, 2, &bits, &nbytes, &clock);
    CHECK(rc == 0 && bits && nbytes > 0, "encodes (%zu bytes)", nbytes);
    CHECK(clock == 31250000u / 940u, "the clock ioctl value is 31250000 / bit period (%u)", clock);
    /* duty 33 %: ceil(28 * 33 / 100) = 10 bits on, 18 off */
    int on = 0;
    for (int i = 0; i < 28; i++) on += (bits[i >> 3] >> (7 - (i & 7))) & 1;
    CHECK(bits[0] == 0xFF && on == 10, "a mark period starts with 10 one bits of 28, most significant bit first (%d)", on);
    int mark[64];
    unsigned per[64];
    int nr = runs(bits, nbytes, 28, mark, per, 64);
    unsigned p_us = 26315 / 1000;
    /* start, two repeats: 6 + 4 + 4 words, marks and spaces alternate; trailing spaces merge */
    CHECK(nr >= 13 && mark[0] == 1 && mark[1] == 0, "marks and spaces alternate (%d runs)", nr);
    CHECK(per[0] >= 9000 / 27 - 2 && per[0] <= 9000 / 26 + 2, "the first mark is 9 ms (%u periods of %u us)", per[0], p_us);
    CHECK(per[1] >= 4500 / 27 - 2 && per[1] <= 4500 / 26 + 2, "then 4.5 ms of space (%u)", per[1]);
    CHECK(per[2] >= 20 && per[2] <= 23, "a 560 us mark is 21 periods (%u)", per[2]);
    /* the repeats: 9 ms mark, 2.25 ms space */
    int reps = 0;
    for (int i = 0; i + 1 < nr; i++)
        if (mark[i] && per[i] > 300 && !mark[i + 1] && per[i + 1] > 80 && per[i + 1] < 90) reps++;
    CHECK(reps == 2, "two repeat parts follow the start part (%d)", reps);
    CHECK(!mark[nr - 1], "it ends in silence");
    free(bits);

    blen = make_blob(blob, 0, 0);
    rc = remote_ir_encode(blob, blen, 1, &bits, &nbytes, &clock);
    nr = runs(bits, nbytes, 28, mark, per, 64);
    int frames = 0;
    for (int i = 0; i < nr; i++) frames += mark[i] && per[i] > 300;
    CHECK(rc == 0 && frames == 2, "no repeat sequence: the frame again (%d frames)", frames);
    free(bits);

    blen = make_blob(blob, 5000, 0);
    rc = remote_ir_encode(blob, blen, 0, &bits, &nbytes, &clock);
    nr = runs(bits, nbytes, 28, mark, per, 64);
    CHECK(rc == 0 && !mark[0] && per[0] >= 5000 / 27, "the lead-in silence comes first (%u periods)", per[0]);
    free(bits);
    CHECK(remote_ir_encode(blob, 10, 0, &bits, &nbytes, &clock) != 0, "a blob shorter than its header is refused");
    blob[17] = 200; /* a word count past the end */
    CHECK(remote_ir_encode(blob, blen, 0, &bits, &nbytes, &clock) != 0, "a sequence past the end is refused");

    printf("[-] The code cache\n");
    blen = make_blob(blob, 0, 1);
    uint32_t crc = rf_crc32(blob, blen);
    uint8_t play[25] = { (uint8_t)(crc >> 24), (uint8_t)(crc >> 16), (uint8_t)(crc >> 8), (uint8_t)crc, 3, 0 };
    CHECK(remote_ir_play(play, sizeof(play)) == RF_IR_ACK_UNKNOWN, "a code not sent yet is unknown");
    unsigned chunks = (unsigned)((blen + RF_IR_CHUNK_DATA - 1) / RF_IR_CHUNK_DATA);
    int st = -1;
    for (unsigned i = 0; i < chunks; i++) {
        uint8_t p[25] = {0};
        memcpy(p, play, 4);
        p[4] = (uint8_t)(blen >> 8);
        p[5] = (uint8_t)blen;
        p[6] = (uint8_t)i;
        size_t n = blen - i * RF_IR_CHUNK_DATA < RF_IR_CHUNK_DATA ? blen - i * RF_IR_CHUNK_DATA : RF_IR_CHUNK_DATA;
        memcpy(p + 7, blob + i * RF_IR_CHUNK_DATA, n);
        if (i == 0) continue; /* the first one comes last */
        st = remote_ir_code_chunk(p, sizeof(p));
    }
    CHECK(st == RF_IR_ACK_OK && remote_ir_play(play, sizeof(play)) == RF_IR_ACK_UNKNOWN,
          "a code with a chunk missing is not played");
    {
        uint8_t p[25] = {0};
        memcpy(p, play, 4);
        p[4] = (uint8_t)(blen >> 8);
        p[5] = (uint8_t)blen;
        p[6] = 0;
        memcpy(p + 7, blob, RF_IR_CHUNK_DATA);
        st = remote_ir_code_chunk(p, sizeof(p));
    }
    CHECK(st == RF_IR_ACK_OK, "the last chunk completes it");
    uint8_t wrong[25] = { 9, 9, 9, 9, 0, 16, 0 };
    memcpy(wrong + 7, blob, 16);
    CHECK(remote_ir_code_chunk(wrong, sizeof(wrong)) == RF_IR_ACK_FAILED, "a code whose CRC does not match is dropped");
    uint8_t toolong[25] = { 1, 1, 1, 1, 0x10, 0x00, 0 };
    CHECK(remote_ir_code_chunk(toolong, sizeof(toolong)) == RF_IR_ACK_FAILED, "a blob over %d bytes is refused", RF_IR_BLOB_MAX);

    if (failures) {
        printf("test_remote_ir: %d FAILED\n", failures);
        return 1;
    }
    printf("test_remote_ir: all passed\n");
    return 0;
}
