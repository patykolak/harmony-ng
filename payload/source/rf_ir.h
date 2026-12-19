#ifndef RF_IR_H
#define RF_IR_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Infrared sent from a remote's own emitter (RF_MSG_IR_PLAY / RF_MSG_IR_CODE, remotes that report
 * RF_CAP3_IR_SEND): hub_daemon hands hub_rf the encoded code of a device whose controlPort has
 * IR_PORT_REMOTE (POST /api/rf/ir-send), and hub_rf sends it to the remotes. A remote keeps the
 * last codes by CRC-32: the first press of a code sends it in chunks, the next ones only ask for
 * it to be played.
 */

/* The longest code hub_rf takes (its API buffer holds the hex) */
#define RF_IR_SEND_MAX 1800

/* Sends the code to every active remote that can send IR (slot 0), or to that slot, from a thread
 * of its own: the call returns at once. repeats: the repeat parts after the start part.
 * The number of remotes it goes to, 0 when none can, -1 for a code that is not valid. */
int rf_ir_send(const uint8_t *blob, size_t len, int repeats, int slot);

/* POST /api/rf/ir-send?repeats=N[&slot=S] with the code as hex in the body: the HTTP status
 * (202 sent to at least one remote, 404 no remote that can, 400 a body that is not a code) */
int rf_ir_api(const char *query_and_body);

/* The frames one send of the code to one slot takes, for the tests: the RF_MSG_IR_CODE chunks of
 * the code into out (at most max, each RF payload 25 bytes); returns the count */
int rf_ir_chunks(const uint8_t *blob, size_t len, uint8_t out[][25], int max);

#ifdef __cplusplus
}
#endif

#endif /* RF_IR_H */
