/*
 * hub_rf's side of now playing (payload/source/rf_nowplaying.c): the daemon's file
 * (device_state.h DEVICE_STATE_NP_FILE) read, the devices of the remote's config picked (playing,
 * then paused, then the rest; at most RF_NP_ENTRIES), each sent as RF_MSG_NOW_PLAYING chunks,
 * acknowledged; nothing to a remote without RF_CAP3_NOW_PLAYING or with another config version;
 * what a remote did not acknowledge goes again when it is heard, all of it after a restart; the
 * device list kept on flash for a Hub restart. The radio is a stub.
 *
 * Build: gcc -Wall -O2 -Ipayload/source tests/test_rf_nowplaying.c payload/source/rf_nowplaying.c -lpthread
 */
#include "rf_nowplaying.h"
#include "rf_spi.h"
#include "rf_state.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

uint8_t g_tx_seq;
paired_remote_t g_paired_remotes[MAX_PAIRED_REMOTES];
remote_version_t g_remote_versions[MAX_PAIRED_REMOTES];

static int failures;
#define CHECK(cond, ...) do { if (cond) { printf("  [PASS] "); } else { printf("  [FAIL] "); failures++; } printf(__VA_ARGS__); printf("\n"); } while (0)

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
#define MAX_FRAMES 128
static rf_frame_t s_frames[MAX_FRAMES];
static int s_nframes;
static int s_no_ack;

int rf_send_frame(rf_frame_t *frame) {
    (void)frame;
    return 0;
}
int rf_send_frame_acked(rf_frame_t *frame, int timeout_ms) {
    (void)timeout_ms;
    pthread_mutex_lock(&s_lock);
    if (s_nframes < MAX_FRAMES) s_frames[s_nframes] = *frame;
    s_nframes++;
    int rc = s_no_ack ? -1 : 0;
    pthread_mutex_unlock(&s_lock);
    return rc;
}

static char s_file[] = "/tmp/test_rf_np_XXXXXX";
static char s_dir[] = "/tmp/test_rf_np_dir_XXXXXX";

static void write_file(const char *text) {
    char tmp[64];
    snprintf(tmp, sizeof(tmp), "%s.tmp", s_file);
    FILE *f = fopen(tmp, "w");
    fputs(text, f);
    fclose(f);
    rename(tmp, s_file);
}

static void clear_frames(void) {
    pthread_mutex_lock(&s_lock);
    s_nframes = 0;
    pthread_mutex_unlock(&s_lock);
}

static int settle(void) {
    int last = -1;
    for (int i = 0; i < 50; i++) {
        usleep(20000);
        pthread_mutex_lock(&s_lock);
        int n = s_nframes;
        pthread_mutex_unlock(&s_lock);
        if (n == last && i >= 5) return n;
        last = n;
    }
    return last;
}

/* The blobs the frames sent put together, per entry: "e<entry>:<dev>/<playing>/<title>" or
 * "e<entry>:-" for a cleared one, joined by spaces */
static const char *sent(void) {
    static char out[1024];
    uint8_t blob[RF_NP_ENTRIES][RF_NP_BLOB_MAX + 32];
    int len[RF_NP_ENTRIES] = {0};
    out[0] = '\0';
    size_t ol = 0;
    pthread_mutex_lock(&s_lock);
    for (int i = 0; i < s_nframes && i < MAX_FRAMES; i++) {
        const uint8_t *p = s_frames[i].payload;
        if (s_frames[i].msg_type != RF_MSG_NOW_PLAYING) continue;
        int e = p[1];
        if (p[4] == 0) {
            ol += (size_t)snprintf(out + ol, sizeof(out) - ol, "%se%d:-", ol ? " " : "", e);
            continue;
        }
        memcpy(blob[e] + p[3] * RF_NP_CHUNK_DATA, p + 5, RF_NP_CHUNK_DATA);
        len[e] = (p[3] + 1) * RF_NP_CHUNK_DATA;
        if (p[3] + 1 == p[4]) {
            char title[64] = {0};
            memcpy(title, blob[e] + 5, blob[e][4]);
            ol += (size_t)snprintf(out + ol, sizeof(out) - ol, "%se%d:%u/%u/%s", ol ? " " : "", e, blob[e][0], blob[e][1], title);
        }
    }
    pthread_mutex_unlock(&s_lock);
    (void)len;
    return out;
}

static const char k_ids[4][32] = { "101", "102", "103", "104" };

int main(void) {
    int fd = mkstemp(s_file);
    if (fd >= 0) close(fd);
    if (!mkdtemp(s_dir)) return 1;
    rf_nowplaying_set_files(s_file, s_dir);

    printf("[-] The pick\n");
    rf_np_entry_t e[RF_NP_ENTRIES];
    const char *text = "999\t1\t50\t0\tNot ours\tX\n"
                       "103\t3\t-1\t-1\tIdle one\t\n"
                       "102\t2\t40\t1\tPaused one\tB\n"
                       "104\t0\t-1\t-1\tA title alone\t\n"
                       "101\t1\t35\t0\tSo What\tMiles Davis\n";
    int n = rf_nowplaying_pick(text, k_ids, 4, e);
    CHECK(n == 3 && e[0].dev_idx == 0 && e[1].dev_idx == 1 && e[2].dev_idx == 2,
          "playing, paused, then the first of the rest; a device not in the config left out (%d)", n);
    CHECK(e[0].playing == RF_NP_PLAYING && e[0].volume == 35 && e[0].muted == 0 && strcmp(e[0].artist, "Miles Davis") == 0 &&
          e[2].volume == RF_NP_NONE && e[2].muted == RF_NP_NONE, "the fields");
    char longer[400];
    snprintf(longer, sizeof(longer), "101\t1\t1\t0\t%s\t\n",
             "ąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąąą");
    n = rf_nowplaying_pick(longer, k_ids, 4, e);
    CHECK(n == 1 && strlen(e[0].title) == 62, "a title past 63 bytes is cut on a character (%zu)", strlen(e[0].title));
    uint8_t blob[RF_NP_BLOB_MAX];
    rf_np_entry_t big = { .dev_idx = 1 };
    memset(big.title, 'a', 63);
    memset(big.artist, 'b', 63);
    CHECK(rf_nowplaying_blob(&big, blob) == RF_NP_BLOB_MAX, "the longest blob is RF_NP_BLOB_MAX bytes");

    printf("[-] Sent to a remote\n");
    g_paired_remotes[0].active = true;
    g_remote_versions[0].config_version = 7;
    g_remote_versions[0].caps3 = RF_CAP3_NOW_PLAYING;
    write_file(text);
    rf_nowplaying_set_devices(1, 7, k_ids, 4);
    rf_nowplaying_poll();
    int frames = settle();
    CHECK(strcmp(sent(), "e0:0/1/So What e1:1/2/Paused one e2:2/3/Idle one") == 0, "three entries (%s, %d frames)", sent(), frames);
    clear_frames();
    rf_nowplaying_poll();
    CHECK(settle() == 0, "nothing changed: nothing sent");
    write_file("101\t2\t35\t0\tSo What\tMiles Davis\n");
    rf_nowplaying_poll();
    settle();
    CHECK(strcmp(sent(), "e0:0/2/So What e1:- e2:-") == 0, "paused, the others gone (%s)", sent());

    printf("[-] Asleep, restarted, another config, no capability\n");
    clear_frames();
    s_no_ack = 1;
    write_file("101\t1\t35\t0\tFreddie Freeloader\tMiles Davis\n");
    rf_nowplaying_poll();
    settle();
    s_no_ack = 0;
    clear_frames();
    rf_nowplaying_remote_heard(1, 0);
    settle();
    CHECK(strcmp(sent(), "e0:0/1/Freddie Freeloader") == 0, "not acknowledged: again when heard (%s)", sent());
    clear_frames();
    rf_nowplaying_remote_heard(1, 1);
    settle();
    CHECK(strcmp(sent(), "e0:0/1/Freddie Freeloader") == 0, "a restart: all of it again (%s)", sent());
    clear_frames();
    g_remote_versions[0].config_version = 8;
    write_file("101\t1\t35\t0\tBlue in Green\tMiles Davis\n");
    rf_nowplaying_poll();
    CHECK(settle() == 0, "the remote holds another config: nothing until a push");
    g_remote_versions[0].config_version = 7;
    g_remote_versions[0].caps3 = 0;
    rf_nowplaying_remote_heard(1, 0);
    CHECK(settle() == 0, "a remote without RF_CAP3_NOW_PLAYING: nothing");
    g_remote_versions[0].caps3 = RF_CAP3_NOW_PLAYING;

    printf("[-] A Hub restart\n");
    clear_frames();
    rf_nowplaying_set_files(s_file, s_dir); /* everything in RAM forgotten */
    rf_nowplaying_poll();
    settle();
    CHECK(strcmp(sent(), "e0:0/1/Blue in Green") == 0, "the device list from flash (%s)", sent());

    char path[128];
    snprintf(path, sizeof(path), "%s/rf_np_devices_1.txt", s_dir);
    unlink(path);
    rmdir(s_dir);
    unlink(s_file);
    if (failures) {
        printf("test_rf_nowplaying: %d FAILED\n", failures);
        return 1;
    }
    printf("test_rf_nowplaying: all passed\n");
    return 0;
}
