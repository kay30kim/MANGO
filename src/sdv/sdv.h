/*
 * sdv.h - shared code for the software-defined-vehicle (SDV) cockpit workloads (src/sdv/).
 *
 * The workloads model the processes of a delivery van's cockpit computer during a drive with
 * repeated stops (docs/sdv-experiment.md). Every one of them does real work with the memory it
 * holds (renders, stitches, decodes, runs inference over weights, compresses), and every one runs
 * under one of three memory policies, chosen with --mode:
 *
 *   static         conventional partitioning: each subsystem gets a fixed size, sized so that the
 *                  sum of all peaks fits in RAM; no memgov interaction
 *   uncoordinated  the same elastic sizes memgov would allow, but every process manages itself
 *                  (allocate when needed, keep what it got); no memgov interaction
 *   memgov         cooperative: admission (DCMD_MEMGOV_REQUEST) before large allocations,
 *                  reclaimable memory declared, released on request (verified by memgov), trimmed on
 *                  pressure warnings
 *
 * The drive is a sequence of cycles of --cycle-s seconds that start when the process starts
 * (the scenario script starts all resident workloads together). Offsets inside a cycle:
 *   [0, drive_s)        driving: the map renders around the moving van
 *   arrive_s            the van arrives at the stop; fleet-sync is started by the scenario script
 *   reverse_s           reverse gear: the surround view must show an image within 2.0 s (FMVSS 111)
 *   reverse_s + park_s  parked
 *
 * Portable C11 plus the QNX calls in libmemgov.h. All sizes are exact bytes in the reports.
 */
#ifndef SDV_H
#define SDV_H

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/mman.h>

#include "../libmemgov/libmemgov.h"

#define SDV_MIB (1024ull * 1024ull)
#define SDV_S 1000000000ull
#define SDV_MS 1000000ull

enum { SDV_STATIC, SDV_UNCOORD, SDV_MEMGOV };
static const char *const sdv_mode_names[3] __attribute__((unused)) = { "static", "uncoordinated", "memgov" };

static volatile sig_atomic_t sdv_running = 1;
static void sdv_on_stop(int sig) { (void)sig; sdv_running = 0; }

static inline uint64_t sdv_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * SDV_S + (uint64_t)ts.tv_nsec;
}

static inline void sdv_sleep_until(uint64_t t) {
    struct timespec ts = { (time_t)(t / SDV_S), (long)(t % SDV_S) };
    clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
}

static inline uint64_t sdv_xs(uint64_t *s) {
    uint64_t x = *s;
    x ^= x << 13; x ^= x >> 7; x ^= x << 17;
    return *s = x;
}

static inline void sdv_spin_us(unsigned us) {
    uint64_t end = sdv_now() + (uint64_t)us * 1000ull;
    while (sdv_now() < end) { }
}

static inline int sdv_mode_parse(const char *s) {
    for (int i = 0; i < 3; ++i) if (!strcmp(s, sdv_mode_names[i])) return i;
    if (!strcmp(s, "uncoord")) return SDV_UNCOORD;
    return -1;
}

/* Anonymous private mapping. On QNX 8.0 the pages are wired when mapped (MAP_LAZY is ignored), so
 * the memory is physically taken here; munmap gives it back at once. */
static inline void *sdv_map(size_t bytes) {
    void *p = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, NOFD, 0);
    return p == MAP_FAILED ? NULL : p;
}

static inline void sdv_unmap(void *p, size_t bytes) { if (p) munmap(p, bytes); }

/* Fills a buffer with deterministic content (every page written). */
static inline uint64_t sdv_fill(void *p, size_t bytes, uint64_t seed) {
    uint64_t s = seed * 0x9e3779b97f4a7c15ull + 1, *w = p, h = 0;
    for (size_t k = 0; k < bytes / 8; ++k) { w[k] = sdv_xs(&s); }
    for (size_t k = 0; k < bytes / 8; k += 512) h ^= w[k];
    return h;
}

/* ---------- drive clock ---------- */

typedef struct {
    uint64_t t0;            /* process start: cycle 0 begins here */
    unsigned cycle_s, cycles;
    double drive_s, arrive_s, reverse_s, park_s;
} sdv_drive;

static inline void sdv_drive_defaults(sdv_drive *d) {
    d->t0 = sdv_now();
    d->cycle_s = 80;
    d->cycles = 6;
    d->drive_s = 40;
    d->arrive_s = 40;
    d->reverse_s = 43;
    d->park_s = 15;
}

/* Parses the drive options shared by every workload. Returns 1 if the option was one of them. */
static inline int sdv_drive_arg(sdv_drive *d, const char *k, const char *v) {
    if (!strcmp(k, "--cycle-s")) d->cycle_s = (unsigned)atoi(v);
    else if (!strcmp(k, "--cycles")) d->cycles = (unsigned)atoi(v);
    else if (!strcmp(k, "--drive-s")) d->drive_s = atof(v);
    else if (!strcmp(k, "--arrive-s")) d->arrive_s = atof(v);
    else if (!strcmp(k, "--reverse-s")) d->reverse_s = atof(v);
    else if (!strcmp(k, "--park-s")) d->park_s = atof(v);
    else return 0;
    return 1;
}

static inline uint64_t sdv_drive_end(const sdv_drive *d) { return d->t0 + (uint64_t)d->cycles * d->cycle_s * SDV_S; }

/* Cycle index at t (-1 before, cycles after the end) and the offset into it in seconds. */
static inline int sdv_cycle(const sdv_drive *d, uint64_t t, double *off) {
    if (t < d->t0) { if (off) *off = 0; return -1; }
    uint64_t dt = t - d->t0, c = dt / ((uint64_t)d->cycle_s * SDV_S);
    if (off) *off = (double)(dt - c * d->cycle_s * SDV_S) / 1e9;
    return c >= d->cycles ? (int)d->cycles : (int)c;
}

static inline uint64_t sdv_at(const sdv_drive *d, int cycle, double off_s) {
    return d->t0 + (uint64_t)cycle * d->cycle_s * SDV_S + (uint64_t)(off_s * 1e9);
}

/* ---------- memgov cooperation ---------- */

typedef struct {
    int mode, connected;
    memgov_client_t mg;
    uint64_t declared;          /* reclaimable bytes last declared */
    /* counters for the final report */
    uint64_t admits, admit_denied, admit_bytes, admit_credited, admit_wait_ms_total, admit_wait_ms_max;
    uint64_t reclaim_asks, reclaim_released, reclaim_refused, trims, trimmed;
} sdv_coop;

static inline void sdv_coop_init(sdv_coop *c, int mode, const char *name) {
    memset(c, 0, sizeof *c);
    c->mode = mode;
    c->mg.fd = c->mg.chid = c->mg.coid = -1;
    if (mode == SDV_MEMGOV) c->connected = memgov_connect(&c->mg, name) == 0;
}

/* Admission before a large allocation. In memgov mode it asks memgov and waits (at most about
 * timeout_ms) while memgov makes room; returns 1 if granted. Otherwise it returns 1 at once: the
 * process allocates on its own. *wait_ms gets the time memgov held the request. */
static inline int sdv_admit(sdv_coop *c, uint64_t want, uint64_t min, unsigned timeout_ms, unsigned hold_ms, uint64_t *granted, uint32_t *wait_ms) {
    if (granted) *granted = want;
    if (wait_ms) *wait_ms = 0;
    if (c->mode != SDV_MEMGOV || !c->connected) return 1;
    memgov_grant_t g;
    memset(&g, 0, sizeof g);
    c->admits++;
    int ok = memgov_request(want, min, timeout_ms, hold_ms, &g) == 0;
    if (wait_ms) *wait_ms = g.wait_ms;
    c->admit_wait_ms_total += g.wait_ms;
    if (g.wait_ms > c->admit_wait_ms_max) c->admit_wait_ms_max = g.wait_ms;
    c->admit_credited += g.reclaimed_bytes;
    if (!ok) { c->admit_denied++; if (granted) *granted = 0; return 0; }
    c->admit_bytes += g.granted_bytes;
    if (granted) *granted = g.granted_bytes;
    return 1;
}

static inline void sdv_give_back(sdv_coop *c) {
    if (c->mode != SDV_MEMGOV || !c->connected) return;
    memgov_grant_t g;
    memgov_request(0, 0, 10, 0, &g);
}

static inline void sdv_declare(sdv_coop *c, uint64_t bytes) {
    if (c->mode != SDV_MEMGOV || !c->connected || bytes == c->declared) return;
    if (memgov_set_reclaimable(&c->mg, bytes) == 0) c->declared = bytes;
}

/* release(ctx, bytes, why): free up to `bytes` (why 0 = memgov asked, 1 = pressure warning);
 * returns the bytes really unmapped. */
typedef uint64_t (*sdv_release_fn)(void *ctx, uint64_t bytes, int why);

/* Waits up to ms for memgov (in memgov mode) and handles what arrives: a reclaim request is
 * answered with what `release` freed (or refused when it frees nothing); a LOW or CRITICAL warning
 * lets the process trim (trim_level: the lowest level it reacts to, 0 = never). Otherwise sleeps. */
static inline void sdv_wait(sdv_coop *c, unsigned ms, sdv_release_fn release, void *ctx, int trim_level) {
    if (c->mode != SDV_MEMGOV || !c->connected) {
        struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
        if (ms) nanosleep(&ts, NULL);
        return;
    }
    int ev = memgov_wait(&c->mg, ms);
    if (ev == MEMGOV_EVENT_RECLAIM) {
        memgov_reclaim_t rq;
        if (memgov_reclaim_info(&c->mg, &rq) == 0 && rq.id) {
            c->reclaim_asks++;
            uint64_t freed = release ? release(ctx, rq.bytes, 0) : 0;
            if (freed) { c->reclaim_released += freed; memgov_reclaim_ack(&c->mg, rq.id, freed, 0); }
            else { c->reclaim_refused++; memgov_reclaim_ack(&c->mg, rq.id, 0, 1); }
            c->declared = UINT64_MAX;       /* re-declare on the next tick */
        }
    } else if (ev >= 0 && trim_level && ev >= trim_level && release) {
        uint64_t freed = release(ctx, UINT64_MAX, 1);
        if (freed) {
            c->trims++;
            c->trimmed += freed;
            memgov_report(&c->mg, freed, 0, NULL, NULL);
            c->declared = UINT64_MAX;
        }
    }
}

static inline void sdv_coop_json(const sdv_coop *c, FILE *f) {
    fprintf(f, "\"memgov_connected\":%s,\"admits\":%llu,\"admit_denied\":%llu,\"admit_granted_bytes\":%llu,\"admit_credited_bytes\":%llu,"
               "\"admit_wait_ms_total\":%llu,\"admit_wait_ms_max\":%llu,\"reclaim_asks\":%llu,\"reclaim_released_bytes\":%llu,"
               "\"reclaim_refused\":%llu,\"trims\":%llu,\"trimmed_bytes\":%llu",
            c->connected ? "true" : "false", (unsigned long long)c->admits, (unsigned long long)c->admit_denied,
            (unsigned long long)c->admit_bytes, (unsigned long long)c->admit_credited, (unsigned long long)c->admit_wait_ms_total,
            (unsigned long long)c->admit_wait_ms_max, (unsigned long long)c->reclaim_asks, (unsigned long long)c->reclaim_released,
            (unsigned long long)c->reclaim_refused, (unsigned long long)c->trims, (unsigned long long)c->trimmed);
}

/* ---------- small helpers ---------- */

static inline int sdv_cmp_u32(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

static inline uint32_t sdv_pct(uint32_t *v, unsigned n, double p) {
    if (!n) return 0;
    qsort(v, n, sizeof v[0], sdv_cmp_u32);
    unsigned k = (unsigned)(p * (n - 1) + 0.5);
    return v[k < n ? k : n - 1];
}

static inline const char *sdv_basename(const char *argv0) {
    const char *n = strrchr(argv0, '/');
    return n ? n + 1 : argv0;
}

#endif
