/* Now playing on the remotes (RF_MSG_NOW_PLAYING): rf_nowplaying.h. */
#define _GNU_SOURCE
#include "rf_nowplaying.h"
#include "rf_spi.h"
#include "rf_state.h"
#include "device_state.h" /* DEVICE_STATE_NP_FILE */

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NP_FILE_MAX 32768                 /* 96 lines of at most about 220 bytes */
#define NP_DEVICES_DIR "/data/harmony"    /* rf_np_devices_<slot>.txt */

/* ── the file ── */

static void copy_field(char *out, size_t cap, const char *from, size_t len) {
    if (len >= cap) len = cap - 1;
    /* never cut a UTF-8 character: drop continuation bytes left at the cut */
    while (len > 0 && len < strlen(from) && ((unsigned char)from[len] & 0xC0) == 0x80) len--;
    memcpy(out, from, len);
    out[len] = '\0';
}

static int rank(uint8_t playing) {
    return playing == RF_NP_PLAYING ? 0 : playing == RF_NP_PAUSED ? 1 : 2;
}

int rf_nowplaying_pick(const char *text, const char ids[][32], int n_ids, rf_np_entry_t *out) {
    rf_np_entry_t found[RF_NP_DEVICES_MAX];
    int nf = 0;
    const char *p = text;
    while (p && *p && nf < RF_NP_DEVICES_MAX) {
        const char *end = strchr(p, '\n');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        /* "<device>\t<playing>\t<volume>\t<muted>\t<title>\t<artist>" */
        const char *f[6];
        size_t fl[6];
        int k = 0;
        const char *q = p;
        while (k < 6) {
            const char *tab = memchr(q, '\t', (size_t)((p + len) - q));
            f[k] = q;
            fl[k] = tab ? (size_t)(tab - q) : (size_t)((p + len) - q);
            k++;
            if (!tab) break;
            q = tab + 1;
        }
        if (k == 6) {
            for (int i = 0; i < n_ids && i < 256; i++) {
                if (strlen(ids[i]) != fl[0] || strncmp(ids[i], f[0], fl[0]) != 0) continue;
                rf_np_entry_t *e = &found[nf++];
                memset(e, 0, sizeof(*e));
                e->dev_idx = (uint8_t)i;
                long pl = strtol(f[1], NULL, 10), vol = strtol(f[2], NULL, 10), mu = strtol(f[3], NULL, 10);
                e->playing = pl >= 1 && pl <= 3 ? (uint8_t)pl : RF_NP_STOPPED;
                e->volume = vol >= 0 && vol <= 100 ? (uint8_t)vol : RF_NP_NONE;
                e->muted = mu == 0 || mu == 1 ? (uint8_t)mu : RF_NP_NONE;
                char tmp[256];
                copy_field(tmp, sizeof(tmp), f[4], fl[4]);
                copy_field(e->title, RF_NP_TEXT_MAX + 1, tmp, strlen(tmp));
                copy_field(tmp, sizeof(tmp), f[5], fl[5]);
                copy_field(e->artist, RF_NP_TEXT_MAX + 1, tmp, strlen(tmp));
                break;
            }
        }
        if (!end) break;
        p = end + 1;
    }
    int n = 0;
    for (int r = 0; r < 3 && n < RF_NP_ENTRIES; r++) {
        for (int i = 0; i < nf && n < RF_NP_ENTRIES; i++) {
            if (rank(found[i].playing) == r) out[n++] = found[i];
        }
    }
    return n;
}

/* ── per slot ── */

typedef struct {
    uint8_t len;               /* 0: the entry is cleared */
    uint8_t data[RF_NP_BLOB_MAX];
} np_blob_t;

typedef struct {
    char (*ids)[32];           /* the device ids of the config the remote holds; NULL: unknown */
    int n;
    uint8_t ver;
    unsigned gen;              /* new for every device list: a send for an older one is dropped */
    np_blob_t sent[RF_NP_ENTRIES]; /* what the remote acknowledged */
    uint8_t blob_gen[RF_NP_ENTRIES];
    int kick, inflight, loaded;
} slot_np_t;

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static const char *s_np_path = DEVICE_STATE_NP_FILE;
static const char *s_devices_dir = NP_DEVICES_DIR;
static char *s_text;
static slot_np_t s_slot[MAX_PAIRED_REMOTES + 1];

static void slot_clear_locked(slot_np_t *s) {
    unsigned gen = s->gen;
    free(s->ids);
    memset(s, 0, sizeof(*s));
    s->gen = gen + 1;
}

void rf_nowplaying_set_files(const char *np_file, const char *devices_dir) {
    pthread_mutex_lock(&s_lock);
    s_np_path = np_file ? np_file : DEVICE_STATE_NP_FILE;
    s_devices_dir = devices_dir ? devices_dir : NP_DEVICES_DIR;
    free(s_text);
    s_text = NULL;
    for (int i = 0; i <= MAX_PAIRED_REMOTES; i++) slot_clear_locked(&s_slot[i]);
    pthread_mutex_unlock(&s_lock);
}

static void devices_path(uint8_t slot, char *out, size_t len) {
    snprintf(out, len, "%s/rf_np_devices_%u.txt", s_devices_dir, (unsigned)slot);
}

/* "v<version>", then one device id a line (index order); written whole and renamed */
static void save_devices_locked(uint8_t slot, const slot_np_t *s) {
    char path[256], tmp[264];
    devices_path(slot, path, sizeof(path));
    if (!s->ids || s->n == 0) {
        unlink(path);
        return;
    }
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    int ok = fprintf(f, "v%u\n", (unsigned)s->ver) > 0;
    for (int i = 0; ok && i < s->n; i++) ok = fprintf(f, "%s\n", s->ids[i]) > 0;
    ok = (fclose(f) == 0) && ok;
    if (!ok || rename(tmp, path) != 0) unlink(tmp);
}

static void load_devices_locked(uint8_t slot, slot_np_t *s) {
    s->loaded = 1;
    char path[256];
    devices_path(slot, path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[64];
    unsigned ver = 0;
    char (*ids)[32] = (char (*)[32])calloc(RF_NP_DEVICES_MAX, 32);
    int n = 0;
    if (ids && fgets(line, sizeof(line), f) && sscanf(line, "v%u", &ver) == 1) {
        while (n < RF_NP_DEVICES_MAX && fgets(line, sizeof(line), f)) {
            line[strcspn(line, "\n")] = '\0';
            snprintf(ids[n++], 32, "%.31s", line);
        }
    }
    fclose(f);
    if (ids && n > 0 && ver == g_remote_versions[slot - 1].config_version) {
        s->ids = ids;
        s->n = n;
        s->ver = (uint8_t)ver;
        s->gen++;
        s->kick = 1;
        printf("[*] Now playing: %d devices of config v%u for slot %u from flash\n", n, ver, (unsigned)slot);
    } else {
        free(ids);
    }
}

void rf_nowplaying_set_devices(uint8_t slot, uint8_t ver, const char ids[][32], int n) {
    if (slot < 1 || slot > MAX_PAIRED_REMOTES) return;
    if (n > RF_NP_DEVICES_MAX) n = RF_NP_DEVICES_MAX;
    pthread_mutex_lock(&s_lock);
    slot_np_t *s = &s_slot[slot];
    slot_clear_locked(s); /* a new config shows nothing: every entry goes again */
    s->loaded = 1;
    s->ver = ver;
    if (n > 0 && (s->ids = (char (*)[32])calloc((size_t)n, 32)) != NULL) {
        for (int i = 0; i < n; i++) snprintf(s->ids[i], 32, "%s", ids[i]);
        s->n = n;
    }
    save_devices_locked(slot, s);
    s->kick = 1;
    pthread_mutex_unlock(&s_lock);
}

static int slot_shows(int slot) {
    return g_paired_remotes[slot - 1].active && (g_remote_versions[slot - 1].caps3 & RF_CAP3_NOW_PLAYING);
}

typedef struct {
    uint8_t slot, ver;
    unsigned gen;
    int n;
    uint8_t entry[RF_NP_ENTRIES], blob_gen[RF_NP_ENTRIES];
    np_blob_t blob[RF_NP_ENTRIES];
} send_job_t;

static int send_frame(uint8_t slot, const uint8_t *p) {
    rf_frame_t f;
    rf_build_frame(&f, slot, RF_MSG_NOW_PLAYING, ++g_tx_seq, RF_FLAG_ACK_REQ, p, 25);
    for (int attempt = 0; attempt < 3; attempt++) {
        if (rf_send_frame_acked(&f, 300) == 0) return 0;
    }
    return -1;
}

/* Every chunk of one entry; 0 once the remote acknowledged the last */
static int send_entry(const send_job_t *job, int k) {
    const np_blob_t *b = &job->blob[k];
    int chunks = (b->len + RF_NP_CHUNK_DATA - 1) / RF_NP_CHUNK_DATA;
    uint8_t p[25];
    for (int c = 0; c < (chunks ? chunks : 1); c++) {
        memset(p, 0, sizeof(p));
        p[0] = job->ver;
        p[1] = job->entry[k];
        p[2] = job->blob_gen[k];
        p[3] = (uint8_t)c;
        p[4] = (uint8_t)chunks;
        int off = c * RF_NP_CHUNK_DATA, take = b->len - off;
        if (take > RF_NP_CHUNK_DATA) take = RF_NP_CHUNK_DATA;
        if (take > 0) memcpy(p + 5, b->data + off, (size_t)take);
        if (send_frame(job->slot, p) != 0) return -1;
    }
    return 0;
}

static void *send_worker(void *arg) {
    send_job_t *job = (send_job_t *)arg;
    int done = 0;
    for (; done < job->n; done++) {
        if (send_entry(job, done) != 0) break;
        pthread_mutex_lock(&s_lock);
        slot_np_t *s = &s_slot[job->slot];
        if (s->gen == job->gen) s->sent[job->entry[done]] = job->blob[done];
        pthread_mutex_unlock(&s_lock);
    }
    printf("[*] Now playing to slot %u: %d of %d entries%s\n", (unsigned)job->slot, done, job->n,
           done == job->n ? "" : " (not acknowledged, again when the remote is heard)");
    pthread_mutex_lock(&s_lock);
    s_slot[job->slot].inflight = 0;
    pthread_mutex_unlock(&s_lock);
    free(job);
    return NULL;
}

static void dispatch_locked(void) {
    for (int slot = 1; slot <= MAX_PAIRED_REMOTES; slot++) {
        slot_np_t *s = &s_slot[slot];
        if (!s->kick || s->inflight) continue;
        if (!slot_shows(slot)) continue; /* kept kicked: sent once the remote says it can */
        if (!s->loaded) load_devices_locked((uint8_t)slot, s);
        s->kick = 0;
        if (!s->ids || !s->n) continue;
        if (s->ver != g_remote_versions[slot - 1].config_version) continue; /* a push will follow */
        rf_np_entry_t e[RF_NP_ENTRIES];
        int ne = rf_nowplaying_pick(s_text, (const char (*)[32])s->ids, s->n, e);
        send_job_t *job = NULL;
        for (int k = 0; k < RF_NP_ENTRIES; k++) {
            np_blob_t b = {0};
            if (k < ne) b.len = (uint8_t)rf_nowplaying_blob(&e[k], b.data);
            if (b.len == s->sent[k].len && memcmp(b.data, s->sent[k].data, b.len) == 0) continue;
            if (!job && !(job = (send_job_t *)calloc(1, sizeof(*job)))) break;
            s->blob_gen[k]++;
            job->entry[job->n] = (uint8_t)k;
            job->blob_gen[job->n] = s->blob_gen[k];
            job->blob[job->n] = b;
            job->n++;
        }
        if (!job) continue;
        job->slot = (uint8_t)slot;
        job->ver = s->ver;
        job->gen = s->gen;
        pthread_t th;
        if (rf_create_thread(&th, 64 * 1024, send_worker, job) == 0) {
            s->inflight = 1;
            pthread_detach(th);
        } else {
            free(job);
            s->kick = 1;
        }
    }
}

static char *read_np_file(void) {
    FILE *f = fopen(s_np_path, "r");
    if (!f) return NULL;
    char *buf = (char *)malloc(NP_FILE_MAX + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t n = fread(buf, 1, NP_FILE_MAX, f);
    fclose(f);
    buf[n] = '\0';
    return buf;
}

void rf_nowplaying_poll(void) {
    char *text = read_np_file();
    pthread_mutex_lock(&s_lock);
    int changed = (text == NULL) != (s_text == NULL) || (text && strcmp(text, s_text) != 0);
    if (changed) {
        free(s_text);
        s_text = text;
        text = NULL;
        for (int slot = 1; slot <= MAX_PAIRED_REMOTES; slot++) s_slot[slot].kick = 1;
    }
    dispatch_locked();
    pthread_mutex_unlock(&s_lock);
    free(text);
}

void rf_nowplaying_remote_heard(uint8_t slot, int restarted) {
    if (slot < 1 || slot > MAX_PAIRED_REMOTES) return;
    pthread_mutex_lock(&s_lock);
    slot_np_t *s = &s_slot[slot];
    if (restarted) memset(s->sent, 0, sizeof(s->sent)); /* a remote that started shows nothing */
    s->kick = 1;
    dispatch_locked();
    pthread_mutex_unlock(&s_lock);
}
