/* Now playing on the activity screen: remote_nowplaying.h */
#include "remote_nowplaying.h"
#include "remote_state.h"
#include "remote_fb.h"
#include "remote_ui.h"
#include "remote_i18n.h"
#include "../rf_proto.h"

#include <stdio.h>
#include <string.h>

typedef struct {
    uint8_t gen, count, have;  /* the blob being received: its generation, chunks, those received */
    uint8_t ver;
    uint32_t got;              /* bitmap of the chunks received */
    uint8_t data[RF_NP_BLOB_MAX];
} np_build_t;

static remote_np_t s_np[RF_NP_ENTRIES];
static np_build_t s_build[RF_NP_ENTRIES];

void remote_np_clear(void) {
    memset(s_np, 0, sizeof(s_np));
    memset(s_build, 0, sizeof(s_build));
}

void remote_np_set(int entry, const remote_np_t *np) {
    if (entry < 0 || entry >= RF_NP_ENTRIES) return;
    if (np) s_np[entry] = *np;
    else memset(&s_np[entry], 0, sizeof(s_np[entry]));
}

static void copy_text(char *out, const uint8_t *p, uint8_t n) {
    memcpy(out, p, n);
    out[n] = '\0';
}

/* The blob whole: parsed into the entry; -1 when it does not hold together */
static int take_blob(int entry, uint8_t ver, const uint8_t *b, int len) {
    remote_np_t np = {0};
    if (len < 6) return -1;
    np.dev_idx = b[0];
    np.playing = b[1];
    np.volume = b[2];
    np.muted = b[3];
    int tl = b[4];
    if (tl > RF_NP_TEXT_MAX || 5 + tl + 1 > len) return -1;
    copy_text(np.title, b + 5, (uint8_t)tl);
    int al = b[5 + tl];
    if (al > RF_NP_TEXT_MAX || 6 + tl + al > len) return -1;
    copy_text(np.artist, b + 6 + tl, (uint8_t)al);
    np.ver = ver;
    np.valid = true;
    s_np[entry] = np;
    return 0;
}

int remote_np_frame(const uint8_t *p, uint8_t len) {
    if (len < 5) return -1;
    uint8_t ver = p[0], entry = p[1], gen = p[2], idx = p[3], count = p[4];
    if (entry >= RF_NP_ENTRIES) return -1;
    if (!g_has_hub_config || ver != g_config_version) return -1; /* indexes of another config */
    int max_chunks = (RF_NP_BLOB_MAX + RF_NP_CHUNK_DATA - 1) / RF_NP_CHUNK_DATA;
    if (count == 0) { /* the entry is cleared */
        memset(&s_np[entry], 0, sizeof(s_np[entry]));
        memset(&s_build[entry], 0, sizeof(s_build[entry]));
        return 0;
    }
    if (count > max_chunks || idx >= count) return -1;
    np_build_t *b = &s_build[entry];
    if (b->gen != gen || b->count != count || b->ver != ver || !b->have) {
        memset(b, 0, sizeof(*b));
        b->gen = gen;
        b->count = count;
        b->ver = ver;
        b->have = 1;
    }
    memcpy(b->data + idx * RF_NP_CHUNK_DATA, p + 5,
           (size_t)(idx * RF_NP_CHUNK_DATA + RF_NP_CHUNK_DATA <= RF_NP_BLOB_MAX ? RF_NP_CHUNK_DATA
                                                                               : RF_NP_BLOB_MAX - idx * RF_NP_CHUNK_DATA));
    b->got |= 1u << idx;
    if (b->got != (1u << count) - 1) return 0; /* more to come */
    int r = take_blob(entry, ver, b->data, count * RF_NP_CHUNK_DATA > RF_NP_BLOB_MAX ? RF_NP_BLOB_MAX : count * RF_NP_CHUNK_DATA);
    b->have = 0;
    b->got = 0;
    return r;
}

static int rank(uint8_t playing) {
    return playing == RF_NP_PLAYING ? 0 : playing == RF_NP_PAUSED ? 1 : 2;
}

const remote_np_t *remote_np_current(void) {
    if (!remote_activity_running()) return NULL;
    const rf_activity_t *act = rf_activity_by_id(g_active_activity_id);
    if (!act) return NULL;
    const remote_np_t *best = NULL;
    for (int k = 0; k < RF_NP_ENTRIES; k++) {
        const remote_np_t *e = &s_np[k];
        if (!e->valid || e->ver != g_config_version) continue;
        if (e->playing != RF_NP_PLAYING && e->playing != RF_NP_PAUSED && !e->title[0]) continue;
        bool used = false;
        for (int i = 0; i < act->dev_count; i++) used = used || act->devs[i] == e->dev_idx;
        if (!used) continue;
        if (!best || rank(e->playing) < rank(best->playing)) best = e;
    }
    return best;
}

int remote_np_band_h(void) {
    return remote_np_current() ? 2 * g_font_main.height + 14 : 0;
}

/* A triangle pointing right, filled, as rows of the framebuffer */
static void draw_play(int x, int y, int h, uint16_t c) {
    int half = (h - 1) / 2, full = h * 4 / 5; /* as wide at its middle as 4/5 of its height */
    for (int i = 0; i < h; i++) {
        int d = i <= half ? i : h - 1 - i;
        fb_fill_rect(x, y + i, half ? d * full / half + 1 : 1, 1, c);
    }
}

static void draw_pause(int x, int y, int h, uint16_t c) {
    int bw = h / 3;
    fb_fill_rect(x, y, bw, h, c);
    fb_fill_rect(x + h - bw, y, bw, h, c);
}

void remote_np_render_band(int y) {
    const remote_np_t *np = remote_np_current();
    if (!np) return;
    int h = remote_np_band_h();
    fb_fill_rect(0, y, FB_WIDTH, h, RGB_CARD);
    fb_fill_rect(0, y, FB_WIDTH, 1, RGB_DIVIDER);

    /* the state on the left */
    int icon = 14, ix = 10, iy = y + (h - icon) / 2;
    if (np->playing == RF_NP_PLAYING) draw_play(ix, iy, icon, RGB_GREEN);
    else if (np->playing == RF_NP_PAUSED) draw_pause(ix, iy, icon, RGB_YELLOW);
    else fb_fill_rect(ix + 2, iy + 2, icon - 4, icon - 4, RGB_TEXT_MUTED);

    /* the volume on the right: "M" when muted */
    int right = FB_WIDTH - 8;
    char vol[8] = "";
    if (np->muted == 1) snprintf(vol, sizeof(vol), "M");
    else if (np->volume <= 100) snprintf(vol, sizeof(vol), "%u%%", (unsigned)np->volume);
    if (vol[0]) {
        int vw = fb_text_width_aa(vol, &g_font_main);
        fb_draw_text_aa(right - vw, y + (h - g_font_main.height) / 2, vol, np->muted == 1 ? RGB_RED : RGB_TEXT_MUTED, &g_font_main);
        right -= vw + 8;
    }

    /* the title above the artist; a title alone sits in the middle */
    int tx = ix + icon + 10, tw = right - tx;
    const char *title = np->title[0] ? np->title : (np->playing == RF_NP_PLAYING ? tr(STR_ACTIVE) : "");
    char fit[96];
    if (np->artist[0]) {
        fb_draw_text_aa(tx, y + 5, fb_fit_text_aa(fit, sizeof(fit), title, &g_font_main, tw), RGB_WHITE, &g_font_main);
        fb_draw_text_aa(tx, y + 9 + g_font_main.height, fb_fit_text_aa(fit, sizeof(fit), np->artist, &g_font_main, tw),
                        RGB_TEXT_MUTED, &g_font_main);
    } else {
        fb_draw_text_aa(tx, y + (h - g_font_main.height) / 2, fb_fit_text_aa(fit, sizeof(fit), title, &g_font_main, tw),
                        RGB_WHITE, &g_font_main);
    }
}
