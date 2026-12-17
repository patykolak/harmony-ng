#ifndef REMOTE_IR_H
#define REMOTE_IR_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Infrared from the remote's own emitter (the Elite, Ultimate and Touch have one): the Hub sends
 * a device's IR code over RF (RF_MSG_IR_CODE, RF_MSG_IR_PLAY) when the device's controlPort has
 * IR_PORT_REMOTE, and the remote sends it.
 *
 * The emitter hangs on the DaVinci's McBSP0, driven by the stock kernel's built-in ir_juniper
 * driver as /dev/ir (misc 10,54), opened write-only. As the stock /usr/bin/hal does it (its
 * mcbsp_ir_* functions, and the ir_send_thread that feeds them):
 *   - each carrier period is n bits (an even n from 2 to 72, remote_ir_pulse_bits()): the first
 *     ceil(n * duty / 100) are 1 in a mark, the rest 0; a space is all 0
 *   - the bit clock is set with ioctl(IR_IOC_CLOCK, 31250000 / bit period in ns), passed as a
 *     value, not a pointer
 *   - the bits go out with write(), most significant bit of each byte first; then
 *     ioctl(IR_IOC_START, 0) and ioctl(IR_IOC_COMPLETE, 0), which returns when it is on air
 *   - the stream: the lead-in silence of the code's header, the start sequence, the repeat
 *     sequence as many times as asked, the finish sequence, each padded to a whole byte, then 32
 *     zero bits.
 * The code is the Hub's encoded blob (ir_encoder.h): a 16-byte header (period in ns at [1..4],
 * duty in percent at [5], lead-in silence in us at [6..7], the start, repeat and finish sequence
 * offsets at [10..15]) and the sequences, each a big-endian word count and words (bit 15 a mark,
 * the low 15 bits microseconds), the format the stock hal takes on /ir/ir_send.
 */

#define REMOTE_IR_DEVICE "/dev/ir"
#define IR_IOC_CLOCK     0x40044e20  /* _IOW('N', 32, int): bit clock, 31250000 / bit period (ns) */
#define IR_IOC_START     0x40044e21  /* _IOW('N', 33, int): start sending what was written (0) */
#define IR_IOC_COMPLETE  0x40044e22  /* _IOW('N', 34, int): wait until it is out (0) */

/* hal's limits: the McBSP divider of the 150 MHz clock is at most 255, the bit clock at most
 * 1.2 MHz, each half of a period at most 64 bits */
#define REMOTE_IR_MCBSP_HZ   150000000u
#define REMOTE_IR_BITCLK_MAX 1200000u

/* The bits per carrier period for a carrier of period_ns: the even n from 2 to 72 whose real
 * frequency (the McBSP's bit clock / n) is nearest the code's, as hal's mcbsp_ir_pulse_bits();
 * 0 when none fits. *bit_ns gets the bit period, ceil(period_ns / n). */
unsigned remote_ir_pulse_bits(uint32_t period_ns, uint32_t *bit_ns);

/* The bitstream of a press: the blob's start part, repeats repeat parts and its finish part.
 * *out (malloc'd, the caller frees it) gets the bytes and *out_len their count, *clock the
 * IR_IOC_CLOCK value. 0, or -1 for a blob that does not hold together or out of memory. */
int remote_ir_encode(const uint8_t *blob, size_t blob_len, int repeats, uint8_t **out, size_t *out_len,
                     uint32_t *clock);

/* The code cache, filled by RF_MSG_IR_CODE: a chunk; returns RF_IR_ACK_OK or RF_IR_ACK_FAILED */
int remote_ir_code_chunk(const uint8_t *payload, size_t len);
/* RF_MSG_IR_PLAY: RF_IR_ACK_UNKNOWN when the code is not cached, RF_IR_ACK_FAILED when it cannot
 * go out, else RF_IR_ACK_OK and the code is sent from a thread of its own (the RF loop goes on) */
int remote_ir_play(const uint8_t *payload, size_t len);
/* Whether the remote has an emitter it can open (for RF_CAP3_IR_SEND) */
int remote_ir_available(void);

#ifdef __cplusplus
}
#endif

#endif /* REMOTE_IR_H */
