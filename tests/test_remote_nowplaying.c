/*
 * The remote's now playing (payload/source/remote/remote_nowplaying.c): chunks put together into
 * an entry (in any order, a new generation restarts them), a frame of another config dropped, a
 * cleared entry, and the entry the activity screen shows (a device the running activity uses,
 * playing before paused). The drawing primitives are stubs.
 *
 * Build: gcc -Wall -O2 -Ipayload/source -Ipayload/source/remote tests/test_remote_nowplaying.c
 *        payload/source/remote/remote_nowplaying.c
 */
#include "remote_nowplaying.h"
#include "remote_state.h"
#include "remote_ui.h"
#include "remote_i18n.h"
#include "rf_proto.h"
#include "rf_nowplaying.h"

#include <stdio.h>
#include <string.h>

theme_t g_theme;
static font_aa_t s_font = { .height = 14 };
char g_active_activity_id[32];
uint8_t g_config_version = 7;
bool g_has_hub_config = true;
static rf_activity_t s_act[2];
static int s_fills;

bool remote_activity_running(void) { return g_active_activity_id[0] && strcmp(g_active_activity_id, "-1") != 0; }
const rf_activity_t *rf_activity_by_id(const char *id) {
    for (int i = 0; i < 2; i++) if (strcmp(s_act[i].id, id) == 0) return &s_act[i];
    return NULL;
}
void fb_fill_rect(int x, int y, int w, int h, uint16_t c) { (void)x; (void)y; (void)w; (void)h; (void)c; s_fills++; }
void fb_draw_text_aa(int x, int y, const char *t, uint16_t c, const font_aa_t *f) { (void)x; (void)y; (void)t; (void)c; (void)f; }
int fb_text_width_aa(const char *t, const font_aa_t *f) { (void)f; return (int)strlen(t) * 7; }
const char *fb_fit_text_aa(char *out, size_t size, const char *t, const font_aa_t *f, int w) {
    (void)f; (void)w; snprintf(out, size, "%s", t); return out;
}
const char *tr(remote_str_id_t id) { (void)id; return "ACTIVE"; }

static int failures;
#define CHECK(c, ...) do { printf((c) ? "  [PASS] " : "  [FAIL] "); if (!(c)) failures++; printf(__VA_ARGS__); printf("\n"); } while (0)

/* Sends a blob as the Hub does; order: chunk indexes in this order (NULL: 0, 1, ...) */
static int send_blob(uint8_t ver, uint8_t entry, uint8_t gen, const rf_np_entry_t *e, const int *order) {
    uint8_t blob[RF_NP_BLOB_MAX];
    size_t len = rf_nowplaying_blob(e, blob);
    int chunks = (int)((len + RF_NP_CHUNK_DATA - 1) / RF_NP_CHUNK_DATA);
    int r = 0;
    for (int k = 0; k < chunks; k++) {
        int c = order ? order[k] : k;
        uint8_t p[25] = {0};
        p[0] = ver; p[1] = entry; p[2] = gen; p[3] = (uint8_t)c; p[4] = (uint8_t)chunks;
        int off = c * RF_NP_CHUNK_DATA, take = (int)len - off;
        if (take > RF_NP_CHUNK_DATA) take = RF_NP_CHUNK_DATA;
        memcpy(p + 5, blob + off, (size_t)take);
        r = remote_np_frame(p, sizeof(p));
    }
    return r;
}

int main(void) {
    g_theme.font_main = &s_font;
    snprintf(s_act[0].id, sizeof(s_act[0].id), "2");
    s_act[0].dev_count = 2; s_act[0].devs[0] = 0; s_act[0].devs[1] = 2;
    snprintf(s_act[1].id, sizeof(s_act[1].id), "1");
    s_act[1].dev_count = 1; s_act[1].devs[0] = 1;
    snprintf(g_active_activity_id, sizeof(g_active_activity_id), "2");

    printf("[-] An entry in chunks\n");
    rf_np_entry_t e = { .dev_idx = 0, .playing = RF_NP_PLAYING, .volume = 35, .muted = 0 };
    snprintf(e.title, sizeof(e.title), "%s", "Zażółć gęślą jaźń: a title of sixty-three bytes.......");
    snprintf(e.artist, sizeof(e.artist), "%s", "Miles Davis Quintet and friends, a long artist name too");
    int order[] = { 6, 0, 3, 1, 5, 2, 4 };
    CHECK(send_blob(7, 0, 1, &e, order) == 0, "seven chunks out of order are taken");
    const remote_np_t *np = remote_np_current();
    CHECK(np && np->dev_idx == 0 && np->playing == RF_NP_PLAYING && np->volume == 35 && np->muted == 0 &&
          strcmp(np->title, e.title) == 0 && strcmp(np->artist, e.artist) == 0, "put together whole");
    CHECK(remote_np_band_h() == 2 * 14 + 14, "the band takes two lines (%d)", remote_np_band_h());
    s_fills = 0;
    remote_np_render_band(250);
    CHECK(s_fills > 0, "and is drawn");

    printf("[-] What the activity screen shows\n");
    rf_np_entry_t p2 = { .dev_idx = 2, .playing = RF_NP_PAUSED, .volume = RF_NP_NONE, .muted = 1 };
    snprintf(p2.title, sizeof(p2.title), "Paused one");
    send_blob(7, 1, 1, &p2, NULL);
    CHECK(remote_np_current() && remote_np_current()->dev_idx == 0, "playing before paused");
    uint8_t clear[25] = { 7, 0, 2, 0, 0 };
    CHECK(remote_np_frame(clear, 25) == 0 && remote_np_current() && remote_np_current()->dev_idx == 2,
          "entry 0 cleared: the paused one");
    snprintf(g_active_activity_id, sizeof(g_active_activity_id), "1");
    CHECK(!remote_np_current() && remote_np_band_h() == 0, "an activity without that device: no band");
    snprintf(g_active_activity_id, sizeof(g_active_activity_id), "-1");
    CHECK(!remote_np_current(), "no activity: no band");
    snprintf(g_active_activity_id, sizeof(g_active_activity_id), "2");

    printf("[-] Frames the remote drops\n");
    CHECK(send_blob(6, 0, 3, &e, NULL) == -1 && remote_np_current()->dev_idx == 2, "another config version");
    uint8_t bad[25] = { 7, 5, 1, 0, 1 };
    CHECK(remote_np_frame(bad, 25) == -1, "an entry past RF_NP_ENTRIES");
    uint8_t many[25] = { 7, 0, 1, 0, 9 };
    CHECK(remote_np_frame(many, 25) == -1, "more chunks than a blob can have");
    /* half a blob, then a new generation: the old chunks are not mixed in */
    rf_np_entry_t a = e;
    snprintf(a.title, sizeof(a.title), "First");
    uint8_t blob[RF_NP_BLOB_MAX];
    size_t len = rf_nowplaying_blob(&e, blob);
    uint8_t p[25] = { 7, 0, 4, 0, (uint8_t)((len + 19) / 20) };
    memcpy(p + 5, blob, 20);
    CHECK(remote_np_frame(p, 25) == 0, "the first chunk of a long blob");
    CHECK(send_blob(7, 0, 5, &a, NULL) == 0 && remote_np_current()->dev_idx == 0 &&
          strcmp(remote_np_current()->title, "First") == 0, "a new generation restarts it");
    g_config_version = 8;
    CHECK(!remote_np_current(), "a new config: the entries of the old one are not shown");
    g_config_version = 7;

    if (failures) {
        printf("test_remote_nowplaying: %d FAILED\n", failures);
        return 1;
    }
    printf("test_remote_nowplaying: all passed\n");
    return 0;
}
