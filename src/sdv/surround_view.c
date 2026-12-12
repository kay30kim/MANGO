/*
 * surround-view - the van's parking view: four 2-megapixel fisheye cameras stitched into a top view,
 * with obstacle detection. Critical: FMVSS 111 (49 CFR 571.111, S5.5.3) requires the rear image
 * within 2.0 s of the start of a backing event (reverse selected).
 *
 * Memory, from the frame formats (exact bytes in the report):
 *   capture   4 cameras x --buffers NV12 frames of 1920 x 1080 (1.5 bytes/pixel, 3,110,400 B each)
 *   dewarp    4 lookup tables, one int16 (x, y) source per top-view pixel (1280 x 720)
 *   output    3 RGBA top-view frames of 1280 x 720 (triple buffering)
 *   detect    --model-mib of detection weights and --act-mib of activations
 *   idle      --idle-mib of calibration data, held for the whole run
 * Everything but the idle part is needed only while reversing. Policies (--mode):
 *   static         allocated once at start and kept (the conventional reservation)
 *   uncoordinated  allocated at reverse, retried every 20 ms if RAM is short, freed when parked
 *   memgov         asks memgov for the bytes first (it may make room), then allocates; freed when parked
 * In every mode a failed allocation is retried until it succeeds or the manoeuvre ends: a critical
 * process does not give up.
 *
 * Every frame (30 fps while reversing) writes the four camera frames, stitches the top view through
 * the lookup tables and, every third frame, runs the detector over its weights. Time to first frame
 * is measured from the scheduled reverse time to the first stitched frame.
 *
 * Usage: surround-view --mode static|uncoordinated|memgov [drive options] [--buffers 6] [--model-mib 80]
 *                      [--act-mib 64] [--idle-mib 32] [--fps 30] [--seed N]
 * Prints "@@V ..." per manoeuvre and once per second, and one JSON line at the end.
 */
#include <pthread.h>
#include <sched.h>

#include "sdv.h"

#define CAMS 4
#define CAM_W 1920
#define CAM_H 1080
#define CAM_BYTES ((size_t)CAM_W * CAM_H * 3 / 2)
#define TOP_W 1280
#define TOP_H 720
#define LUT_BYTES ((size_t)TOP_W * TOP_H * 2 * sizeof(int16_t))
#define OUT_BYTES ((size_t)TOP_W * TOP_H * 4)
#define MAX_BUF 16
#define MAX_MAN 64

typedef struct { void *p; size_t n; } block_t;

static unsigned nbuf = 6;
static size_t model_bytes, act_bytes;
static block_t cam[CAMS][MAX_BUF], lut[CAMS], out[3], model, act;
static int have_buffers;

static size_t active_bytes(void) { return (size_t)CAMS * nbuf * CAM_BYTES + CAMS * LUT_BYTES + 3 * OUT_BYTES + model_bytes + act_bytes; }

static void free_all(void) {
    for (int c = 0; c < CAMS; ++c) {
        for (unsigned b = 0; b < nbuf; ++b) { sdv_unmap(cam[c][b].p, cam[c][b].n); cam[c][b].p = NULL; }
        sdv_unmap(lut[c].p, lut[c].n); lut[c].p = NULL;
    }
    for (int k = 0; k < 3; ++k) { sdv_unmap(out[k].p, out[k].n); out[k].p = NULL; }
    sdv_unmap(model.p, model.n); model.p = NULL;
    sdv_unmap(act.p, act.n); act.p = NULL;
    have_buffers = 0;
}

static int map_block(block_t *b, size_t n) { b->n = n; b->p = sdv_map(n); return b->p != NULL; }

/* All or nothing: a partial set is given back so that a retry starts clean. */
static int alloc_all(uint64_t seed) {
    int ok = 1;
    for (int c = 0; c < CAMS && ok; ++c) {
        for (unsigned b = 0; b < nbuf && ok; ++b) ok = map_block(&cam[c][b], CAM_BYTES);
        if (ok) ok = map_block(&lut[c], LUT_BYTES);
    }
    for (int k = 0; k < 3 && ok; ++k) ok = map_block(&out[k], OUT_BYTES);
    if (ok) ok = map_block(&model, model_bytes);
    if (ok) ok = map_block(&act, act_bytes);
    if (!ok) { free_all(); return 0; }
    /* calibration: a fisheye-like mapping from each top-view pixel to a camera pixel */
    for (int c = 0; c < CAMS; ++c) {
        int16_t *l = lut[c].p;
        for (int y = 0; y < TOP_H; ++y)
            for (int x = 0; x < TOP_W; ++x) {
                double dx = (x - TOP_W / 2) / (double)TOP_W, dy = (y - TOP_H / 2) / (double)TOP_H, r2 = dx * dx + dy * dy;
                double k = 1.0 / (1.0 + 0.9 * r2);
                int sx = (int)(CAM_W / 2 + dx * k * CAM_W * 0.95), sy = (int)(CAM_H / 2 + dy * k * CAM_H * 0.95);
                l[2 * ((size_t)y * TOP_W + x)] = (int16_t)(sx < 0 ? 0 : sx >= CAM_W ? CAM_W - 1 : sx);
                l[2 * ((size_t)y * TOP_W + x) + 1] = (int16_t)(sy < 0 ? 0 : sy >= CAM_H ? CAM_H - 1 : sy);
            }
    }
    sdv_fill(model.p, model.n, seed);
    memset(act.p, 0, act.n);
    for (int k = 0; k < 3; ++k) memset(out[k].p, 0, out[k].n);
    have_buffers = 1;
    return 1;
}

static uint64_t checksum;

/* One frame: capture (write the four NV12 frames), stitch (each top-view pixel from its camera's
 * luma through the lookup table), and every third frame the detector (a pass over the weights that
 * writes activations). Returns nothing; the checksum proves the work was done. */
static void frame(uint64_t n) {
    unsigned slot = (unsigned)(n % nbuf);
    for (int c = 0; c < CAMS; ++c) {
        uint64_t *w = cam[c][slot].p, v = 0x0101010101010101ull * (uint64_t)((n + (uint64_t)c * 7) & 0xff);
        for (size_t k = 0; k < CAM_BYTES / 8; ++k) w[k] = v ^ k;
    }
    uint32_t *o = out[n % 3].p;
    for (int y = 0; y < TOP_H; y += 2) {
        int c = y < TOP_H / 2 ? 0 : 1;
        for (int x = 0; x < TOP_W; x += 2) {
            int cc = c * 2 + (x >= TOP_W / 2);
            const int16_t *l = (const int16_t *)lut[cc].p + 2 * ((size_t)y * TOP_W + x);
            const uint8_t *src = cam[cc][slot].p;
            uint8_t luma = src[(size_t)l[1] * CAM_W + (size_t)l[0]];
            o[(size_t)y * TOP_W + x] = 0xff000000u | luma * 0x010101u;
        }
    }
    checksum += o[(size_t)(TOP_H / 2) * TOP_W + TOP_W / 2];
    if (n % 3 == 0) {
        const uint64_t *wt = model.p;
        uint64_t *a = act.p, acc = 0;
        size_t na = act.n / 8;
        for (size_t k = 0; k < model.n / 8; k += 8) { acc += wt[k] ^ (acc >> 3); if ((k & 4095) == 0) a[(k / 8) % na] = acc; }
        checksum += acc;
    }
}

typedef struct {
    int cycle;
    int64_t ttff_ms;            /* reverse -> first frame; -1 if no frame in the manoeuvre */
    uint32_t admit_wait_ms, alloc_fails, frames, late;
    int admitted;
} man_t;

int main(int argc, char **argv) {
    sdv_drive d;
    sdv_drive_defaults(&d);
    int mode = -1;
    unsigned fps = 30, model_mib = 80, act_mib = 64, idle_mib = 32;
    unsigned long long seed = 5;
    for (int i = 1; i + 1 < argc; i += 2) {
        const char *k = argv[i], *v = argv[i + 1];
        if (sdv_drive_arg(&d, k, v)) continue;
        if (!strcmp(k, "--mode")) mode = sdv_mode_parse(v);
        else if (!strcmp(k, "--buffers")) nbuf = (unsigned)atoi(v);
        else if (!strcmp(k, "--model-mib")) model_mib = (unsigned)atoi(v);
        else if (!strcmp(k, "--act-mib")) act_mib = (unsigned)atoi(v);
        else if (!strcmp(k, "--idle-mib")) idle_mib = (unsigned)atoi(v);
        else if (!strcmp(k, "--fps")) fps = (unsigned)atoi(v);
        else if (!strcmp(k, "--seed")) seed = strtoull(v, NULL, 10);
        else { fprintf(stderr, "surround-view: unknown option %s\n", k); return 2; }
    }
    if (mode < 0 || !nbuf || nbuf > MAX_BUF || !fps || fps > 60 || d.cycles > MAX_MAN || d.reverse_s + d.park_s > d.cycle_s) {
        fprintf(stderr, "usage: surround-view --mode static|uncoordinated|memgov [--cycle-s N --cycles N --reverse-s S --park-s S] [--buffers N]\n");
        return 2;
    }
    signal(SIGTERM, sdv_on_stop);
    signal(SIGINT, sdv_on_stop);
    struct sched_param sp = { .sched_priority = 18 };
    pthread_setschedparam(pthread_self(), SCHED_RR, &sp);
    model_bytes = (size_t)model_mib * SDV_MIB;
    act_bytes = (size_t)act_mib * SDV_MIB;
    const char *name = sdv_basename(argv[0]);
    sdv_coop co;
    sdv_coop_init(&co, mode, name);
    void *idle = sdv_map((size_t)idle_mib * SDV_MIB);
    if (idle) sdv_fill(idle, (size_t)idle_mib * SDV_MIB, seed + 1);
    printf("%s: mode %s, active set %zu bytes (cameras %zu, luts %zu, output %zu, model %zu, activations %zu), idle %u MiB, memgov %s\n", name,
           sdv_mode_names[mode], active_bytes(), (size_t)CAMS * nbuf * CAM_BYTES, CAMS * LUT_BYTES, 3 * OUT_BYTES, model_bytes, act_bytes, idle_mib,
           co.connected ? "connected" : "not used");
    fflush(stdout);
    int static_ok = 1;
    if (mode == SDV_STATIC) static_ok = alloc_all(seed);

    static man_t man[MAX_MAN];
    unsigned nman = 0;
    uint64_t frames_total = 0, late_total = 0, fails_total = 0, report_at = d.t0 + SDV_S, end = sdv_drive_end(&d);
    const uint64_t period = SDV_S / fps;
    while (sdv_running && sdv_now() < end) {
        double off;
        int cyc = sdv_cycle(&d, sdv_now(), &off);
        if (cyc >= (int)d.cycles) break;
        if (off >= d.reverse_s && off < d.reverse_s + d.park_s && nman < MAX_MAN && (nman == 0 || man[nman - 1].cycle != cyc)) {
            /* a backing event starts */
            man_t *m = &man[nman++];
            memset(m, 0, sizeof *m);
            m->cycle = cyc;
            m->ttff_ms = -1;
            uint64_t t_rev = sdv_at(&d, cyc, d.reverse_s), t_end = sdv_at(&d, cyc, d.reverse_s + d.park_s);
            if (!have_buffers) {
                uint64_t g;
                uint32_t w;
                m->admitted = sdv_admit(&co, active_bytes(), active_bytes(), 1500, (unsigned)(d.park_s * 1000) + 2000, &g, &w);
                m->admit_wait_ms = w;
                while (sdv_running && !alloc_all(seed + (uint64_t)cyc) && sdv_now() < t_end) {
                    m->alloc_fails++;
                    fails_total++;
                    struct timespec ts = { 0, 20 * 1000000L };
                    nanosleep(&ts, NULL);
                }
            }
            uint64_t next = sdv_now(), n = 0;
            while (sdv_running && have_buffers && sdv_now() < t_end) {
                uint64_t a = sdv_now();
                frame(frames_total + n);
                uint64_t b = sdv_now();
                if (n == 0) m->ttff_ms = (int64_t)((b - t_rev) / SDV_MS);
                if (b - a > period) { m->late++; late_total++; }
                n++;
                next += period;
                if (next < b) next = b;
                sdv_sleep_until(next);
            }
            m->frames = (uint32_t)n;
            frames_total += n;
            if (mode != SDV_STATIC) { free_all(); sdv_give_back(&co); }
            printf("@@V t_ns=%llu cycle=%d ttff_ms=%lld fmvss_ok=%d admit_wait_ms=%u alloc_fails=%u frames=%u late=%u\n", (unsigned long long)sdv_now(), cyc,
                   (long long)m->ttff_ms, m->ttff_ms >= 0 && m->ttff_ms <= 2000, m->admit_wait_ms, m->alloc_fails, m->frames, m->late);
            fflush(stdout);
            continue;
        }
        if (sdv_now() >= report_at) {
            const char *keys[] = { "frames", "alloc_fail", "late" };
            int64_t vals[] = { (int64_t)frames_total, (int64_t)fails_total, (int64_t)late_total };
            if (co.connected) memgov_report(&co.mg, 0, 3, keys, vals);
            report_at += SDV_S;
        }
        sdv_wait(&co, 20, NULL, NULL, 0);
    }
    unsigned ok = 0, nttff = 0;
    uint32_t ttff[MAX_MAN];
    int64_t worst = -1;
    for (unsigned k = 0; k < nman; ++k) {
        if (man[k].ttff_ms >= 0 && man[k].ttff_ms <= 2000) ok++;
        if (man[k].ttff_ms >= 0) ttff[nttff++] = (uint32_t)man[k].ttff_ms;
        if (man[k].ttff_ms < 0 || man[k].ttff_ms > worst) worst = man[k].ttff_ms < 0 ? 1000000 : man[k].ttff_ms;
    }
    printf("{\"service\":\"%s\",\"mode\":\"%s\",\"manoeuvres\":%u,\"fmvss_ok\":%u,\"ttff_p50_ms\":%u,\"ttff_max_ms\":%lld,\"frames\":%llu,\"late\":%llu,"
           "\"alloc_fails\":%llu,\"static_ok\":%d,\"active_bytes\":%zu,\"checksum\":%llu,\"ttff_ms\":[",
           name, sdv_mode_names[mode], nman, ok, sdv_pct(ttff, nttff, 0.5), (long long)worst, (unsigned long long)frames_total,
           (unsigned long long)late_total, (unsigned long long)fails_total, static_ok, active_bytes(), (unsigned long long)checksum);
    for (unsigned k = 0; k < nman; ++k) printf("%s%lld", k ? "," : "", (long long)man[k].ttff_ms);
    printf("],\"admit_wait_ms\":[");
    for (unsigned k = 0; k < nman; ++k) printf("%s%u", k ? "," : "", man[k].admit_wait_ms);
    printf("],");
    sdv_coop_json(&co, stdout);
    printf("}\n");
    fflush(stdout);
    free_all();
    sdv_unmap(idle, (size_t)idle_mib * SDV_MIB);
    if (co.connected) memgov_disconnect(&co.mg);
    return 0;
}
