/*
 * fleet-sync - the telematics unit's log upload at a stop: a supplier component that does not know
 * memgov. When the van stops it authenticates with the fleet back end (--auth-ms), collects the
 * CAN log of the last leg (candump text, generated deterministically per --leg), compresses it with
 * liblzma at --preset (the xz library shipped with QNX; QNX's xz documentation lists 674 MiB of
 * compressor memory for -9) and uploads it (--uplink-mbps).
 *
 * It allocates the way such a component does: the log buffer, then the encoder (all of its memory at
 * initialisation), then the output. If the encoder cannot get its memory (LZMA_MEM_ERROR) it frees
 * everything and retries after --retry-ms until --deadline-s; an upload not done by then is lost for
 * this stop. Same bytes in, same bytes out: the CRC of the compressed stream is printed so every run
 * can be checked to have done the same work.
 *
 * Usage: fleet-sync --leg N [--auth-ms 2000] [--log-mib 24] [--preset 9] [--retry-ms 2000]
 *                   [--deadline-s 30] [--uplink-mbps 20]
 * Prints one JSON line at the end.
 */
#include <lzma.h>

#include "sdv.h"

static uint32_t crc32_of(const uint8_t *p, size_t n) {
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < n; ++i) {
        c ^= p[i];
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
    }
    return ~c;
}

/* A leg's CAN log in candump format: engine, chassis and body frames whose signals change slowly,
 * with sensor noise, the way a real vehicle bus log does. */
static size_t make_log(char *buf, size_t cap, unsigned leg, unsigned log_seconds) {
    static const struct { const char *bus; unsigned id; unsigned period_ms; } msg[] = {
        { "can0", 0x0CF00400, 10 },  /* engine speed, torque */
        { "can0", 0x18FEF100, 100 }, /* vehicle speed */
        { "can0", 0x18FEEE00, 1000 },/* temperatures */
        { "can1", 0x0C000003, 10 },  /* steering angle */
        { "can1", 0x18F0010B, 20 },  /* brakes */
        { "can1", 0x18FEBF0B, 50 },  /* wheel speeds */
        { "can2", 0x18FF5500, 100 }, /* battery management */
        { "can2", 0x18FF5600, 100 },
    };
    uint64_t rng = 0x5eed0000ull + leg, t_us = 1765000000ull * 1000000ull + (uint64_t)leg * 3600000000ull;
    size_t n = 0;
    double speed = 0, rpm = 800, steer = 0, soc = 80;
    for (uint64_t ms = 0; n + 96 < cap && (!log_seconds || ms < (uint64_t)log_seconds * 1000); ++ms) {
        if (ms % 10 == 0) {
            speed += ((double)(sdv_xs(&rng) % 2001) - 1000.0) / 20000.0;
            if (speed < 0) speed = 0;
            if (speed > 90) speed = 90;
            rpm = 800 + speed * 32 + (double)(sdv_xs(&rng) % 40);
            steer += ((double)(sdv_xs(&rng) % 201) - 100.0) / 400.0;
            soc -= 0.00001;
        }
        for (unsigned m = 0; m < sizeof msg / sizeof msg[0]; ++m) {
            if (ms % msg[m].period_ms) continue;
            unsigned b[8];
            switch (m) {
            case 0: b[0] = 0xF0; b[1] = 0x7D; b[2] = 0x7D + (unsigned)(speed / 4); b[3] = (unsigned)rpm * 8 & 0xff; b[4] = (unsigned)rpm * 8 >> 8 & 0xff; b[5] = 0xFF; b[6] = 0xF0; b[7] = 0x7D; break;
            case 1: b[0] = 0xFF; b[1] = (unsigned)(speed * 256) & 0xff; b[2] = (unsigned)(speed * 256) >> 8 & 0xff; b[3] = 0x00; b[4] = 0x00; b[5] = 0x00; b[6] = 0xFF; b[7] = 0xFF; break;
            case 3: b[0] = (unsigned)(steer * 64 + 32768) & 0xff; b[1] = (unsigned)(steer * 64 + 32768) >> 8 & 0xff; b[2] = (unsigned)(sdv_xs(&rng) & 3); b[3] = 0; b[4] = 0; b[5] = 0; b[6] = 0; b[7] = 0x1F; break;
            case 6: b[0] = (unsigned)(soc * 2.5) & 0xff; b[1] = 0x64; b[2] = (unsigned)(sdv_xs(&rng) % 6) + 0x40; b[3] = 0x0C; b[4] = 0x8A; b[5] = 0; b[6] = 0; b[7] = 0; break;
            default: for (int k = 0; k < 8; ++k) b[k] = (unsigned)((speed * (k + 1)) + (double)(sdv_xs(&rng) % 3)) & 0xff; break;
            }
            uint64_t t = t_us + ms * 1000 + (sdv_xs(&rng) % 300);
            int w = snprintf(buf + n, cap - n, "(%llu.%06llu) %s %08X#%02X%02X%02X%02X%02X%02X%02X%02X\n", (unsigned long long)(t / 1000000),
                             (unsigned long long)(t % 1000000), msg[m].bus, msg[m].id, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
            if (w <= 0 || (size_t)w >= cap - n) return n;
            n += (size_t)w;
        }
    }
    return n;
}

static int upload_leg(const char *name, unsigned leg, unsigned auth_ms, unsigned log_mib, unsigned preset,
                      unsigned retry_ms, unsigned deadline_s, unsigned uplink_mbps, unsigned log_seconds, uint64_t hard_deadline) {
    uint64_t t0 = sdv_now(), deadline = t0 + (uint64_t)deadline_s * SDV_S;
    if (hard_deadline) deadline = hard_deadline;
    uint64_t encoder_mem = lzma_easy_encoder_memusage(preset);
    printf("%s: leg %u, log %u MiB, preset %u (encoder needs %llu bytes)\n", name, leg, log_mib, preset, (unsigned long long)encoder_mem);
    fflush(stdout);
    struct timespec auth = { auth_ms / 1000, (long)(auth_ms % 1000) * 1000000L };
    if (hard_deadline) {
        uint64_t now = sdv_now(), auth_end = now + (uint64_t)auth_ms * SDV_MS;
        if (now < deadline) sdv_sleep_until(auth_end < deadline ? auth_end : deadline);
    } else nanosleep(&auth, NULL);

    size_t cap = (size_t)log_mib * SDV_MIB, in_n = 0, out_cap = cap / 2 + 65536, out_n = 0;
    unsigned attempts = 0, mem_errors = 0, other_errors = 0, done = 0;
    uint64_t t_first_try = sdv_now(), t_start_ok = 0, t_done = 0, compress_ns = 0;
    uint32_t crc = 0;
    while (sdv_running && !done && sdv_now() < deadline) {
        attempts++;
        char *in = malloc(cap);
        uint8_t *out = in ? malloc(out_cap) : NULL;
        lzma_stream strm = LZMA_STREAM_INIT;
        lzma_ret r = LZMA_MEM_ERROR;
        if (in && out) {
            memset(out, 0, out_cap);
            in_n = make_log(in, cap, leg, log_seconds);
            r = lzma_easy_encoder(&strm, preset, LZMA_CHECK_CRC64);
        }
        if (r == LZMA_OK) {
            t_start_ok = sdv_now();
            strm.next_in = (const uint8_t *)in;
            strm.avail_in = in_n;
            strm.next_out = out;
            strm.avail_out = out_cap;
            lzma_ret c = LZMA_OK;
            if (!hard_deadline) {
                while (c == LZMA_OK && sdv_running) c = lzma_code(&strm, LZMA_FINISH);
            } else {
                // Feed the real encoder incrementally so a slow stop cannot silently
                // block every later stop. This is a deadline check, not hard RT.
                for (size_t off = 0; off < in_n && c == LZMA_OK; ) {
                    size_t n = in_n - off < 32768 ? in_n - off : 32768;
                    strm.next_in = (const uint8_t *)in + off;
                    strm.avail_in = n;
                    while (strm.avail_in && c == LZMA_OK && sdv_running && sdv_now() < deadline)
                        c = lzma_code(&strm, LZMA_RUN);
                    if (strm.avail_in || !sdv_running || sdv_now() >= deadline) { c = LZMA_BUF_ERROR; break; }
                    off += n;
                }
                while (c == LZMA_OK && sdv_running && sdv_now() < deadline)
                    c = lzma_code(&strm, LZMA_FINISH);
                if (sdv_now() >= deadline || !sdv_running) c = LZMA_BUF_ERROR;
            }
            compress_ns = sdv_now() - t_start_ok;
            if (c == LZMA_STREAM_END) {
                out_n = out_cap - strm.avail_out;
                crc = crc32_of(out, out_n);
                done = 1;
            } else if (c == LZMA_MEM_ERROR) mem_errors++;
            else other_errors++;
        } else if (r == LZMA_MEM_ERROR || !in || !out) mem_errors++;
        else other_errors++;
        lzma_end(&strm);
        free(out);
        free(in);
        if (!done && sdv_running) {
            printf("@@F t_ns=%llu attempt=%u failed=%s\n", (unsigned long long)sdv_now(), attempts, r == LZMA_MEM_ERROR || !in || !out ? "mem" : "other");
            fflush(stdout);
            struct timespec ts = { retry_ms / 1000, (long)(retry_ms % 1000) * 1000000L };
            if (hard_deadline) {
                uint64_t wake = sdv_now() + (uint64_t)retry_ms * SDV_MS;
                if (sdv_now() < deadline) sdv_sleep_until(wake < deadline ? wake : deadline);
            } else nanosleep(&ts, NULL);
        }
    }
    if (done) {
        uint64_t up_ns = (uint64_t)out_n * 1000ull / uplink_mbps;           /* bytes at MB/s */
        struct timespec ts = { (time_t)(up_ns / SDV_S), (long)(up_ns % SDV_S) };
        if (hard_deadline) {
            uint64_t now = sdv_now();
            if (now >= deadline || up_ns > deadline - now) done = 0;
            else {
                sdv_sleep_until(now + up_ns);
                if (!sdv_running || sdv_now() > deadline) done = 0;
            }
        } else nanosleep(&ts, NULL);
        t_done = sdv_now();
    }
    printf("{\"service\":\"%s\",\"leg\":%u,\"uploaded\":%s,\"attempts\":%u,\"mem_errors\":%u,\"other_errors\":%u,\"encoder_bytes\":%llu,"
           "\"log_bytes\":%zu,\"compressed_bytes\":%zu,\"crc32\":%u,\"wait_ms\":%llu,\"compress_ms\":%llu,\"total_ms\":%llu}\n",
           name, leg, done ? "true" : "false", attempts, mem_errors, other_errors, (unsigned long long)encoder_mem, in_n, out_n, crc,
           (unsigned long long)((t_start_ok ? t_start_ok : sdv_now()) - t_first_try) / SDV_MS, (unsigned long long)(compress_ns / SDV_MS),
           (unsigned long long)(((t_done ? t_done : sdv_now()) - t0) / SDV_MS));
    fflush(stdout);
    return done ? 0 : 1;
}

int main(int argc, char **argv) {
    unsigned leg = 0, auth_ms = 2000, log_mib = 24, preset = 9, retry_ms = 2000, deadline_s = 30, uplink_mbps = 20;
    unsigned cycles = 0, cycle_s = 80, first_s = 40, heavy_every = 0, log_seconds = 0;
    if (argc % 2 == 0) return 2;
    for (int i = 1; i + 1 < argc; i += 2) {
        const char *k = argv[i], *v = argv[i + 1];
        if (!strcmp(k, "--leg")) leg = (unsigned)atoi(v);
        else if (!strcmp(k, "--auth-ms")) auth_ms = (unsigned)atoi(v);
        else if (!strcmp(k, "--log-mib")) log_mib = (unsigned)atoi(v);
        else if (!strcmp(k, "--preset")) preset = (unsigned)atoi(v);
        else if (!strcmp(k, "--retry-ms")) retry_ms = (unsigned)atoi(v);
        else if (!strcmp(k, "--deadline-s")) deadline_s = (unsigned)atoi(v);
        else if (!strcmp(k, "--uplink-mbps")) uplink_mbps = (unsigned)atoi(v);
        else if (!strcmp(k, "--cycles")) cycles = (unsigned)atoi(v);
        else if (!strcmp(k, "--cycle-s")) cycle_s = (unsigned)atoi(v);
        else if (!strcmp(k, "--first-s")) first_s = (unsigned)atoi(v);
        else if (!strcmp(k, "--heavy-every")) heavy_every = (unsigned)atoi(v);
        else if (!strcmp(k, "--log-seconds")) log_seconds = (unsigned)atoi(v);
        else { fprintf(stderr, "fleet-sync: unknown option %s\n", k); return 2; }
    }
    if (!log_mib || log_mib > 1024 || preset > 9 || !uplink_mbps || log_seconds > 3600 || cycles > 40 || !cycle_s || cycle_s > 3600 || first_s >= cycle_s || (cycles && deadline_s > cycle_s - first_s)) { fprintf(stderr, "fleet-sync: invalid arguments\n"); return 2; }
    signal(SIGTERM, sdv_on_stop);
    signal(SIGINT, sdv_on_stop);
    const char *name = sdv_basename(argv[0]);
    if (!cycles) return upload_leg(name, leg, auth_ms, log_mib, preset, retry_ms, deadline_s, uplink_mbps, log_seconds, 0);
    uint64_t start = sdv_now();
    unsigned attempts = 0, successful = 0;
    for (unsigned i = 0; i < cycles && sdv_running; ++i) {
        uint64_t at = start + ((uint64_t)i * cycle_s + first_s) * SDV_S;
        while (sdv_running && sdv_now() < at) {
            uint64_t now = sdv_now(), wake = now + 100 * SDV_MS;
            sdv_sleep_until(wake < at ? wake : at);
        }
        if (!sdv_running) break;
        int heavy = heavy_every && (i + 1) % heavy_every == 0;
        unsigned use_preset = heavy ? 9 : preset;
        unsigned duration = heavy ? log_seconds * 3 : log_seconds;
        attempts++;
        if (!upload_leg(name, leg + i, auth_ms, log_mib, use_preset, retry_ms, deadline_s, uplink_mbps,
                        duration, at + (uint64_t)deadline_s * SDV_S)) successful++;
    }
    printf("{\"service\":\"%s\",\"periodic\":true,\"stops\":%u,\"successful\":%u}\n", name, attempts, successful);
    fflush(stdout);
    return attempts == cycles && successful == attempts ? 0 : 1;
}
