#ifndef REMOTE_NOWPLAYING_H
#define REMOTE_NOWPLAYING_H

#include <stdbool.h>
#include <stdint.h>

/*
 * Now playing (RF_MSG_NOW_PLAYING, rf_nowplaying.h on the Hub): what up to RF_NP_ENTRIES devices
 * of the config play, as Home Assistant reports it. The activity screen shows, in a band at its
 * bottom, the entry of a device the running activity uses (playing before paused before the
 * rest); activity_screen_bottom() leaves room for it.
 */

typedef struct {
    bool valid;
    uint8_t ver;         /* the config version dev_idx belongs to */
    uint8_t dev_idx;
    uint8_t playing;     /* RF_NP_* */
    uint8_t volume;      /* 0..100, RF_NP_NONE */
    uint8_t muted;       /* 0, 1, RF_NP_NONE */
    char title[64];
    char artist[64];
} remote_np_t;

/* One chunk; 0 when it is taken (the ACK's status), -1 when it belongs to another config or
 * cannot be (dropped, acknowledged all the same) */
int remote_np_frame(const uint8_t *payload, uint8_t len);

/* The entry the activity screen shows, NULL when none (no activity running, or none of its devices
 * plays anything) */
const remote_np_t *remote_np_current(void);

/* The height of the band, 0 while remote_np_current() is NULL */
int remote_np_band_h(void);

/* Draws the band between y and y + remote_np_band_h() */
void remote_np_render_band(int y);

/* Everything forgotten (a new config, the render tool) */
void remote_np_clear(void);

/* The render tool: one entry as if the Hub had sent it */
void remote_np_set(int entry, const remote_np_t *np);

#endif /* REMOTE_NOWPLAYING_H */
