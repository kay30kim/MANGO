/*
 * nav-maps - the navigation map renderer's tile cache: decoded vector map tiles around the moving
 * van, the way divided-map loaders such as Autoware's map_loader (differential loading of grid
 * cells around the vehicle) or a navigation engine's routing-tile cache keep them.
 *
 * The city is a --grid x --grid of map cells. Each drive cycle the van drives a Manhattan path from
 * its current stop to the next one (deterministic, --seed) during --drive-s. Two consumers read tiles:
 *   display  --rate times per second: the 3 x 3 detail tiles around the van, the overview tile (one
 *            per 4 x 4 cells) and three look-ahead tiles; parked, the 3 x 3 once per second
 *   routing  every --reroute-s while driving, the route optimizer re-plans the next --lookahead legs
 *            (traffic-aware re-routing of a multi-stop delivery route): it reads every tile in a
 *            corridor of +/- --corridor cells around both Manhattan alternatives of each leg
 * A tile is --tile-kib of decoded geometry. Routing work is done in slices of at most 20 ms between
 * display frames; its latency is the wall time from the start of a re-plan to its end.
 *
 * A tile in the cache costs a read of each of its pages; a missing tile is read from flash and
 * decoded again (--miss-us of CPU plus writing the tile) and cached if there is room, else the least
 * recently used tile is evicted. The answers never depend on the cache (the checksum is the same in
 * every mode): only the CPU spent on decoding and the frame time change. Policies (--mode):
 *   static         a fixed cache of --static-mib (the conventional partition)
 *   uncoordinated  grows up to --max-mib whenever it needs room, keeps what it has
 *   memgov         grows up to --max-mib only into free RAM above memgov's reserve (--floor-pct of
 *                  total, the value of grant.reserve_pct), each step admitted by memgov
 *                  (DCMD_MEMGOV_REQUEST); declares every tile not drawn in the last 5 s reclaimable,
 *                  above --hot-mib; releases least recently used tiles when memgov asks and trims to
 *                  the hot set on LOW warnings
 *
 * Usage: nav-maps --mode static|uncoordinated|memgov [drive options] [--grid 48] [--tile-kib 2048]
 *                 [--static-mib N] [--max-mib N] [--hot-mib 128] [--floor-pct N] [--grow-mib 64]
 *                 [--rate 10] [--miss-us 3000] [--frame-ms 100] [--reroute-s 5] [--lookahead 3]
 *                 [--corridor 2] [--seed N]
 */
#include "sdv.h"

#define MAXG 96
#define MAXK (MAXG * MAXG + (MAXG / 4) * (MAXG / 4))
#define MAXPATH 4096

static size_t tile_bytes;
static unsigned G = 48;
static void *tile[MAXK];
static int prev_[MAXK], next_[MAXK];     /* LRU list: head = most recent */
static uint64_t last_use[MAXK];
static int head = -1, tail = -1;
static uint64_t held, capacity, peak_held, hot_floor;
static uint64_t hits, misses, evictions, alloc_fails, miss_ns, released_total;
static unsigned miss_us = 3000;
static unsigned char *scratch;

static void lru_unlink(int k) {
    if (prev_[k] >= 0) next_[prev_[k]] = next_[k]; else head = next_[k];
    if (next_[k] >= 0) prev_[next_[k]] = prev_[k]; else tail = prev_[k];
    prev_[k] = next_[k] = -1;
}

static void lru_front(int k) {
    prev_[k] = -1;
    next_[k] = head;
    if (head >= 0) prev_[head] = k;
    head = k;
    if (tail < 0) tail = k;
}

static void drop(int k) {
    lru_unlink(k);
    sdv_unmap(tile[k], tile_bytes);
    tile[k] = NULL;
    held -= tile_bytes;
}

static uint64_t make_tile(unsigned char *dst, int key) {
    return sdv_fill(dst, tile_bytes, (uint64_t)key + 1000003ull);
}

static uint64_t digest(const unsigned char *t) {
    const uint64_t *w = (const uint64_t *)t;
    uint64_t h = 1469598103934665603ull;
    for (size_t k = 0; k < tile_bytes / 8; k += 512) { h ^= w[k]; h *= 1099511628211ull; }
    return h;
}

/* Releases least recently used tiles not drawn in the last 5 s, down to the hot floor. */
static uint64_t release_cold(uint64_t bytes, uint64_t now) {
    uint64_t freed = 0;
    while (tail >= 0 && freed < bytes && held - tile_bytes >= hot_floor && now - last_use[tail] > 5 * SDV_S) {
        drop(tail);
        freed += tile_bytes;
    }
    return freed;
}

static uint64_t cold_bytes(uint64_t now) {
    uint64_t c = 0;
    for (int k = tail; k >= 0 && now - last_use[k] > 5 * SDV_S; k = prev_[k]) c += tile_bytes;
    uint64_t room = held > hot_floor ? held - hot_floor : 0;
    return c < room ? c : room;
}

typedef struct { int mode; sdv_coop *co; uint64_t max, grow, floor_bytes; uint64_t next_try; uint64_t total; } grow_t;

static uint64_t on_release(void *ctx, uint64_t bytes, int why) {
    (void)ctx;
    uint64_t now = sdv_now(), f = release_cold(bytes, now);
    if (why == 0) released_total += f;
    if (capacity > held) capacity = held;
    return f;
}

/* Room for one more tile: grow (policy permitting) or evict the least recently used tile. */
static int make_room(grow_t *gr, uint64_t now) {
    if (held + tile_bytes <= capacity) return 1;
    if (gr->mode == SDV_UNCOORD && capacity < gr->max) { capacity = held + tile_bytes; return 1; }
    if (gr->mode == SDV_MEMGOV && capacity < gr->max && now >= gr->next_try) {
        memgov_status_t s;
        int fd = gr->co->connected ? gr->co->mg.fd : -1;
        uint64_t want = gr->grow < gr->max - capacity ? gr->grow : gr->max - capacity, granted = 0;
        if (fd != -1 && devctl(fd, DCMD_MEMGOV_STATUS, &s, sizeof s, NULL) == EOK && s.level == MEMGOV_LEVEL_OK &&
            s.free_bytes > gr->floor_bytes + want && sdv_admit(gr->co, want, tile_bytes, 10, 2000, &granted, NULL) && granted >= tile_bytes) {
            capacity += granted - granted % tile_bytes;
            return 1;
        }
        gr->next_try = now + SDV_S;     /* no room above the reserve now: try again in a second */
    }
    if (tail < 0) return 0;
    drop(tail);
    evictions++;
    return 1;
}

static uint64_t access_tile(int key, grow_t *gr, uint64_t now) {
    if (tile[key]) {
        hits++;
        lru_unlink(key);
        lru_front(key);
        last_use[key] = now;
        return digest(tile[key]);
    }
    misses++;
    uint64_t a = sdv_now();
    unsigned char *dst = scratch;
    if (make_room(gr, now)) {
        void *p = sdv_map(tile_bytes);
        if (p) {
            tile[key] = p;
            held += tile_bytes;
            if (held > peak_held) peak_held = held;
            lru_front(key);
            last_use[key] = now;
            dst = p;
        } else {
            alloc_fails++;
            if (capacity > held) capacity = held;     /* RAM is short: stop growing */
        }
    }
    make_tile(dst, key);
    sdv_spin_us(miss_us);
    uint64_t h = digest(dst);
    miss_ns += sdv_now() - a;
    return h;
}

/* ---------- the route ---------- */

#define MAXSTOP 256
static int path[MAXPATH][2];
static int stop_x[MAXSTOP], stop_y[MAXSTOP];

/* Manhattan path from (x0,y0) to (x1,y1) into out (x first or y first). Returns its length. */
static int manhattan(int x0, int y0, int x1, int y1, int xfirst, int (*out)[2], int cap) {
    int n = 0, x = x0, y = y0;
    if (n < cap) { out[n][0] = x; out[n][1] = y; n++; }
    for (int pass = 0; pass < 2; ++pass) {
        int alongx = (pass == 0) == (xfirst != 0);
        while (alongx ? x != x1 : y != y1) {
            if (alongx) x += x1 > x ? 1 : -1; else y += y1 > y ? 1 : -1;
            if (n < cap) { out[n][0] = x; out[n][1] = y; n++; }
        }
    }
    return n;
}

static int key_detail(int x, int y) { return y * (int)G + x; }
static int key_overview(int x, int y) { return (int)(G * G) + (y / 4) * (int)(G / 4) + x / 4; }

static int clampg(int v) { return v < 0 ? 0 : v >= (int)G ? (int)G - 1 : v; }

/* The tiles a re-plan reads: every cell within `width` of either Manhattan alternative of each of
 * the next `look` legs, starting from the van's position. Sorted by key, each once. */
static int corridor[MAXG * MAXG];
static unsigned char in_corr[MAXG * MAXG];
static int make_corridor(int px, int py, int cyc, int look, int width) {
    static int alt[MAXPATH][2];
    memset(in_corr, 0, sizeof in_corr);
    int ax = px, ay = py;
    for (int l = 0; l < look; ++l) {
        int bx = stop_x[cyc + 1 + l], by = stop_y[cyc + 1 + l];
        for (int xf = 0; xf < 2; ++xf) {
            int n = manhattan(ax, ay, bx, by, xf, alt, MAXPATH);
            for (int i = 0; i < n; ++i)
                for (int dd = -width; dd <= width; ++dd) {
                    in_corr[key_detail(clampg(alt[i][0] + dd), alt[i][1])] = 1;
                    in_corr[key_detail(alt[i][0], clampg(alt[i][1] + dd))] = 1;
                }
        }
        ax = bx; ay = by;
    }
    int n = 0;
    for (int k = 0; k < (int)(G * G); ++k) if (in_corr[k]) corridor[n++] = k;
    return n;
}

int main(int argc, char **argv) {
    sdv_drive d;
    sdv_drive_defaults(&d);
    int mode = -1;
    unsigned tile_kib = 2048, static_mib = 1024, max_mib = 2048, hot_mib = 128, floor_pct = 0, grow_mib = 64, rate = 10, frame_ms = 100;
    unsigned reroute_s = 5, lookahead = 3, width = 2;
    unsigned long long seed = 7;
    G = 64;
    for (int i = 1; i + 1 < argc; i += 2) {
        const char *k = argv[i], *v = argv[i + 1];
        if (sdv_drive_arg(&d, k, v)) continue;
        if (!strcmp(k, "--mode")) mode = sdv_mode_parse(v);
        else if (!strcmp(k, "--grid")) G = (unsigned)atoi(v);
        else if (!strcmp(k, "--tile-kib")) tile_kib = (unsigned)atoi(v);
        else if (!strcmp(k, "--static-mib")) static_mib = (unsigned)atoi(v);
        else if (!strcmp(k, "--max-mib")) max_mib = (unsigned)atoi(v);
        else if (!strcmp(k, "--hot-mib")) hot_mib = (unsigned)atoi(v);
        else if (!strcmp(k, "--floor-pct")) floor_pct = (unsigned)atoi(v);
        else if (!strcmp(k, "--grow-mib")) grow_mib = (unsigned)atoi(v);
        else if (!strcmp(k, "--rate")) rate = (unsigned)atoi(v);
        else if (!strcmp(k, "--miss-us")) miss_us = (unsigned)atoi(v);
        else if (!strcmp(k, "--frame-ms")) frame_ms = (unsigned)atoi(v);
        else if (!strcmp(k, "--reroute-s")) reroute_s = (unsigned)atoi(v);
        else if (!strcmp(k, "--lookahead")) lookahead = (unsigned)atoi(v);
        else if (!strcmp(k, "--corridor")) width = (unsigned)atoi(v);
        else if (!strcmp(k, "--seed")) seed = strtoull(v, NULL, 10);
        else { fprintf(stderr, "nav-maps: unknown option %s\n", k); return 2; }
    }
    if (mode < 0 || G < 16 || G > MAXG || G % 4 || !tile_kib || tile_kib > 16384 || !rate || rate > 50 || d.drive_s > d.cycle_s ||
        !reroute_s || !lookahead || lookahead > 8 || width > 8 || d.cycles + lookahead + 2 > MAXSTOP) {
        fprintf(stderr, "usage: nav-maps --mode static|uncoordinated|memgov [options] (see the source)\n");
        return 2;
    }
    signal(SIGTERM, sdv_on_stop);
    signal(SIGINT, sdv_on_stop);
    for (int k = 0; k < MAXK; ++k) prev_[k] = next_[k] = -1;
    tile_bytes = (size_t)tile_kib * 1024;
    scratch = malloc(tile_bytes);
    if (!scratch) return 1;
    const char *name = sdv_basename(argv[0]);
    sdv_coop co;
    sdv_coop_init(&co, mode, name);
    grow_t gr = { mode, &co, (uint64_t)max_mib * SDV_MIB, (uint64_t)grow_mib * SDV_MIB, 0, 0, 0 };
    memgov_status_t st0;
    if (co.connected && devctl(co.mg.fd, DCMD_MEMGOV_STATUS, &st0, sizeof st0, NULL) == EOK) gr.floor_bytes = st0.total_bytes / 100 * floor_pct;
    capacity = mode == SDV_STATIC ? (uint64_t)static_mib * SDV_MIB : mode == SDV_UNCOORD ? tile_bytes : (uint64_t)hot_mib * SDV_MIB;
    hot_floor = (uint64_t)hot_mib * SDV_MIB;

    /* the delivery route: deterministic stops, each at least a third of the city from the last */
    uint64_t rng = seed * 0x2545f4914f6cdd1dull + 1;
    stop_x[0] = stop_y[0] = (int)G / 2;
    for (unsigned k = 1; k < d.cycles + lookahead + 2; ++k) {
        int nx, ny;
        do {
            nx = 4 + (int)(sdv_xs(&rng) % (G - 8));
            ny = 4 + (int)(sdv_xs(&rng) % (G - 8));
        } while (abs(nx - stop_x[k - 1]) + abs(ny - stop_y[k - 1]) < (int)G / 3);
        stop_x[k] = nx; stop_y[k] = ny;
    }
    printf("%s: mode %s, t0_ns %llu, grid %u, tile %u KiB, capacity %llu, max %u MiB, floor %llu bytes, reroute %u s, lookahead %u, corridor %u, memgov %s\n",
           name, sdv_mode_names[mode], (unsigned long long)d.t0, G, tile_kib, (unsigned long long)capacity, max_mib, (unsigned long long)gr.floor_bytes,
           reroute_s, lookahead, width, co.connected ? "connected" : "not used");
    fflush(stdout);

    uint64_t checksum = 0, accesses = 0, frames = 0, late_frames = 0, drive_hits = 0, drive_misses = 0, route_hits = 0, route_misses = 0;
    uint64_t held_sum = 0, held_samples = 0, report_at = d.t0 + SDV_S, end = sdv_drive_end(&d);
    static uint32_t frame_us[200000], route_ms[4096];
    unsigned nframe = 0, nroute = 0;
    int cur_cycle = -1, plen = 0, ncorr = 0, ci = 0;
    uint64_t route_start = 0;
    unsigned route_k = 0;                /* re-plans of this leg started so far */
    const uint64_t gap = SDV_S / rate;
    uint64_t next = d.t0;
    while (sdv_running && sdv_now() < end) {
        uint64_t now = sdv_now();
        double off;
        int cyc = sdv_cycle(&d, now, &off);
        if (cyc >= (int)d.cycles) break;
        if (cyc != cur_cycle) {
            plen = manhattan(stop_x[cyc], stop_y[cyc], stop_x[cyc + 1], stop_y[cyc + 1], cyc % 2 == 0, path, MAXPATH);
            cur_cycle = cyc;
            route_k = 0;
        }
        int driving = off < d.drive_s;
        int pi = driving ? (int)(off / d.drive_s * (plen - 1)) : plen - 1;
        int px = path[pi][0], py = path[pi][1];
        if (now >= next) {
            uint64_t a = sdv_now(), h0 = hits, m0 = misses;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) { checksum += access_tile(key_detail(clampg(px + dx), clampg(py + dy)), &gr, now); accesses++; }
            checksum += access_tile(key_overview(px, py), &gr, now);
            accesses++;
            if (driving)
                for (int la = 2; la <= 4; ++la) {
                    int q = pi + la < plen ? pi + la : plen - 1;
                    checksum += access_tile(key_detail(path[q][0], path[q][1]), &gr, now);
                    accesses++;
                }
            uint64_t b = sdv_now(), us = (b - a) / 1000;
            if (nframe < sizeof frame_us / sizeof frame_us[0]) frame_us[nframe++] = (uint32_t)us;
            if (us > (uint64_t)frame_ms * 1000) late_frames++;
            frames++;
            if (driving) { drive_hits += hits - h0; drive_misses += misses - m0; }
            next += driving ? gap : SDV_S;
            if (next < sdv_now()) next = sdv_now();
        }
        /* routing: re-plans are due every reroute_s of the drive, from the van's position at that time;
         * one that is due while another still runs waits for it (every run does the same re-plans).
         * Work is done in 20 ms slices between display frames. */
        if (ci >= ncorr && (double)(route_k * reroute_s) < d.drive_s && now >= sdv_at(&d, cyc, (double)(route_k * reroute_s))) {
            double at = (double)(route_k * reroute_s);
            int qi = (int)(at / d.drive_s * (plen - 1));
            ncorr = make_corridor(path[qi][0], path[qi][1], cyc, (int)lookahead, (int)width);
            ci = 0;
            route_start = sdv_at(&d, cyc, at);
            route_k++;
        }
        if (ci < ncorr) {
            uint64_t slice_end = sdv_now() + 20 * SDV_MS;
            while (ci < ncorr && sdv_now() < slice_end) {
                uint64_t h0 = hits;
                checksum += access_tile(corridor[ci++], &gr, sdv_now());
                accesses++;
                if (hits > h0) route_hits++; else route_misses++;
            }
            if (ci >= ncorr && nroute < sizeof route_ms / sizeof route_ms[0]) route_ms[nroute++] = (uint32_t)((sdv_now() - route_start) / SDV_MS);
        }
        if (sdv_now() >= report_at) {
            uint64_t cold = cold_bytes(sdv_now());
            sdv_declare(&co, mode == SDV_MEMGOV ? cold : 0);
            held_sum += held;
            held_samples++;
            printf("@@N t_ns=%llu cycle=%d driving=%d cache_bytes=%llu capacity=%llu reclaimable=%llu hits=%llu misses=%llu route_hits=%llu route_misses=%llu "
                   "evictions=%llu alloc_fails=%llu\n",
                   (unsigned long long)sdv_now(), cyc, driving, (unsigned long long)held, (unsigned long long)capacity, (unsigned long long)cold,
                   (unsigned long long)hits, (unsigned long long)misses, (unsigned long long)route_hits, (unsigned long long)route_misses,
                   (unsigned long long)evictions, (unsigned long long)alloc_fails);
            fflush(stdout);
            if (co.connected) {
                const char *keys[] = { "cache_bytes", "hits", "misses", "held_bytes" };
                int64_t vals[] = { (int64_t)held, (int64_t)hits, (int64_t)misses, (int64_t)held };
                memgov_report(&co.mg, 0, 4, keys, vals);
            }
            report_at += SDV_S;
        }
        uint64_t n2 = sdv_now();
        unsigned wait = ci < ncorr ? 0 : next > n2 ? (unsigned)((next - n2) / SDV_MS) : 0;
        if (wait > 20) wait = 20;
        sdv_wait(&co, wait, on_release, NULL, mode == SDV_MEMGOV ? MEMGOV_LEVEL_LOW : 0);
    }
    uint32_t p50 = sdv_pct(frame_us, nframe, 0.5), p99 = sdv_pct(frame_us, nframe, 0.99);
    uint32_t r50 = sdv_pct(route_ms, nroute, 0.5), r95 = sdv_pct(route_ms, nroute, 0.95), rmax = nroute ? route_ms[nroute - 1] : 0;
    printf("{\"service\":\"%s\",\"mode\":\"%s\",\"accesses\":%llu,\"hits\":%llu,\"misses\":%llu,\"hit_percent\":%.2f,\"route_hits\":%llu,\"route_misses\":%llu,"
           "\"route_hit_percent\":%.2f,\"replans\":%u,\"replan_p50_ms\":%u,\"replan_p95_ms\":%u,\"replan_max_ms\":%u,\"display_hits\":%llu,"
           "\"display_misses\":%llu,\"decode_ms\":%llu,\"frames\":%llu,\"late_frames\":%llu,\"frame_p50_us\":%u,\"frame_p99_us\":%u,"
           "\"evictions\":%llu,\"alloc_fails\":%llu,\"peak_cache_bytes\":%llu,\"mean_cache_bytes\":%llu,\"released_on_request_bytes\":%llu,\"checksum\":%llu,",
           name, sdv_mode_names[mode], (unsigned long long)accesses, (unsigned long long)hits, (unsigned long long)misses,
           accesses ? 100.0 * (double)hits / (double)accesses : 0.0, (unsigned long long)route_hits, (unsigned long long)route_misses,
           route_hits + route_misses ? 100.0 * (double)route_hits / (double)(route_hits + route_misses) : 0.0, nroute, r50, r95, rmax,
           (unsigned long long)drive_hits, (unsigned long long)drive_misses, (unsigned long long)(miss_ns / SDV_MS),
           (unsigned long long)frames, (unsigned long long)late_frames, p50, p99, (unsigned long long)evictions, (unsigned long long)alloc_fails,
           (unsigned long long)peak_held, (unsigned long long)(held_samples ? held_sum / held_samples : 0), (unsigned long long)released_total,
           (unsigned long long)checksum);
    sdv_coop_json(&co, stdout);
    printf("}\n");
    fflush(stdout);
    for (int k = 0; k < MAXK; ++k) if (tile[k]) drop(k);
    free(scratch);
    if (co.connected) memgov_disconnect(&co.mg);
    return 0;
}
