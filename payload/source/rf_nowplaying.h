#ifndef RF_NOWPLAYING_H
#define RF_NOWPLAYING_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "rf_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Now playing on the remotes (RF_MSG_NOW_PLAYING, remotes that report RF_CAP3_NOW_PLAYING).
 * Home Assistant reports what a media player plays (docs/API.md 13.4 playing, volume, muted,
 * title, artist); the daemon writes it to DEVICE_STATE_NP_FILE (device_state.h), one line a
 * device. Each remote gets up to RF_NP_ENTRIES of the devices of its config, playing first, then
 * paused, then the rest, each by its index in that config; the remote shows the one its running
 * activity uses. A remote that does not acknowledge (asleep) gets what it missed the next time it
 * is heard. The device ids of a slot's config are kept on flash with its config version, so a Hub
 * restart does not lose them while the remote keeps that config.
 */

#define RF_NP_DEVICES_MAX 64

/* The config push delivered config version ver to slot, whose device index i is ids[i] */
void rf_nowplaying_set_devices(uint8_t slot, uint8_t ver, const char ids[][32], int n);

/* From the activity sync loop: a change of the file goes to every remote that shows it */
void rf_nowplaying_poll(void);

/* A frame came from the slot (the remote is awake): what it did not acknowledge goes again.
 * restarted: its VERSION_REPORT, a remote that (re)started and shows nothing. */
void rf_nowplaying_remote_heard(uint8_t slot, int restarted);

/* One entry as it goes to a remote (separate for the tests) */
typedef struct {
    uint8_t dev_idx;
    uint8_t playing;   /* RF_NP_* */
    uint8_t volume;    /* 0..100, RF_NP_NONE */
    uint8_t muted;     /* 0, 1, RF_NP_NONE */
    char title[64];
    char artist[64];
} rf_np_entry_t;

/* The entries of a file text for a config whose device index i is ids[i]: at most RF_NP_ENTRIES,
 * playing first, then paused, then idle or a title alone, each group in the file's order. */
int rf_nowplaying_pick(const char *text, const char ids[][32], int n_ids, rf_np_entry_t *out);

/* The blob of an entry (RF_MSG_NOW_PLAYING, at most RF_NP_BLOB_MAX bytes); its length. Inline: the
 * remote's tests send what the Hub sends. */
static inline size_t rf_nowplaying_blob(const rf_np_entry_t *e, uint8_t *blob) {
    size_t tl = strlen(e->title), al = strlen(e->artist);
    if (tl > RF_NP_TEXT_MAX) tl = RF_NP_TEXT_MAX;
    if (al > RF_NP_TEXT_MAX) al = RF_NP_TEXT_MAX;
    size_t n = 0;
    blob[n++] = e->dev_idx;
    blob[n++] = e->playing;
    blob[n++] = e->volume;
    blob[n++] = e->muted;
    blob[n++] = (uint8_t)tl;
    memcpy(blob + n, e->title, tl);
    n += tl;
    blob[n++] = (uint8_t)al;
    memcpy(blob + n, e->artist, al);
    return n + al;
}

/* Tests: other files (NULL: the defaults), and everything known forgotten */
void rf_nowplaying_set_files(const char *np_file, const char *devices_dir);

#ifdef __cplusplus
}
#endif

#endif /* RF_NOWPLAYING_H */
