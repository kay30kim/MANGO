/*
 * assistant - the cabin's on-device voice assistant: speech recognition followed by a small language
 * model, both run locally (no network), the pattern of the in-vehicle small-language-model work by
 * BMW, Mercedes-Benz and Arm. Default sizes come from published figures:
 *   ASR   --asr-mib 370  (whisper.cpp "base": about 388 MB of runtime memory)
 *   LLM   --llm-mib 608  (TinyLlama 1.1B in q4_K_M: a 637 MB model file)
 *   KV    --kv-mib 64    (attention cache and runtime buffers)
 * The model is loaded from flash before it can answer (--flash-mbps) and must be loaded whole.
 *
 * At the cycle offsets in --ask-at (seconds, comma separated) the driver asks something. Answering
 * runs the recognizer over the weights (--asr-passes) and the language model once per token
 * (--tokens): every token reads every weight, as CPU inference of a quantized model does. Time to
 * first token is measured from the scheduled question; a question that cannot get its model loaded
 * within --give-up-ms fails. Policies (--mode):
 *   static         the model is loaded at start and stays (its partition is reserved anyway)
 *   uncoordinated  loaded on demand, kept until --unload-s of idle, then unloaded (hygiene)
 *   memgov         loaded on demand after admission (memgov may make room); kept warm while idle and
 *                  declared reclaimable after --reclaimable-s of idle; unloaded when memgov asks for it
 *                  or on a CRITICAL warning
 *
 * Usage: assistant --mode static|uncoordinated|memgov [drive options] [--ask-at 20,70] [--tokens 24]
 */
#include "sdv.h"

#define CHUNK (16 * SDV_MIB)
#define MAXCH 512
#define MAXQ 256

static void *chunk[MAXCH];
static unsigned nchunk, asr_chunks;
static int loaded;
static uint64_t model_bytes;

static void unload(void) {
    for (unsigned k = 0; k < nchunk; ++k) { sdv_unmap(chunk[k], CHUNK); chunk[k] = NULL; }
    loaded = 0;
}

/* Loads every chunk at the flash rate; all or nothing. */
static int load(unsigned flash_mbps, uint64_t seed) {
    uint64_t t = sdv_now(), per_chunk_ns = (uint64_t)CHUNK * 1000ull / flash_mbps;     /* bytes at MB/s, in ns */
    for (unsigned k = 0; k < nchunk; ++k) {
        chunk[k] = sdv_map(CHUNK);
        if (!chunk[k]) { unload(); return 0; }
        sdv_fill(chunk[k], CHUNK, seed + k);
        t += per_chunk_ns;
        if (sdv_now() < t) sdv_sleep_until(t);
    }
    loaded = 1;
    return 1;
}

/* One pass over a range of chunks: every cache line read. */
static uint64_t pass(unsigned from, unsigned to, uint64_t acc) {
    for (unsigned k = from; k < to; ++k) {
        const uint64_t *w = chunk[k];
        for (size_t i = 0; i < CHUNK / 8; i += 8) acc = (acc ^ w[i]) * 0x100000001b3ull;
    }
    return acc;
}

static uint64_t on_release(void *ctx, uint64_t bytes, int why) {
    (void)bytes;
    int idle = *(int *)ctx;
    if (!loaded || (why == 1 && !idle)) return 0;
    unload();
    return model_bytes;
}

typedef struct { int cycle; double at; int cold, failed; uint32_t admit_wait_ms, load_ms, ttft_ms, total_ms; } q_t;

int main(int argc, char **argv) {
    sdv_drive d;
    sdv_drive_defaults(&d);
    int mode = -1;
    unsigned asr_mib = 370, llm_mib = 608, kv_mib = 64, flash_mbps = 800, tokens = 24, asr_passes = 4, unload_s = 60, reclaimable_s = 30, give_up_ms = 5000;
    unsigned long long seed = 3;
    double ask[16] = { 20, 70 };
    int nask = 2;
    for (int i = 1; i + 1 < argc; i += 2) {
        const char *k = argv[i], *v = argv[i + 1];
        if (sdv_drive_arg(&d, k, v)) continue;
        if (!strcmp(k, "--mode")) mode = sdv_mode_parse(v);
        else if (!strcmp(k, "--asr-mib")) asr_mib = (unsigned)atoi(v);
        else if (!strcmp(k, "--llm-mib")) llm_mib = (unsigned)atoi(v);
        else if (!strcmp(k, "--kv-mib")) kv_mib = (unsigned)atoi(v);
        else if (!strcmp(k, "--flash-mbps")) flash_mbps = (unsigned)atoi(v);
        else if (!strcmp(k, "--tokens")) tokens = (unsigned)atoi(v);
        else if (!strcmp(k, "--asr-passes")) asr_passes = (unsigned)atoi(v);
        else if (!strcmp(k, "--unload-s")) unload_s = (unsigned)atoi(v);
        else if (!strcmp(k, "--reclaimable-s")) reclaimable_s = (unsigned)atoi(v);
        else if (!strcmp(k, "--give-up-ms")) give_up_ms = (unsigned)atoi(v);
        else if (!strcmp(k, "--seed")) seed = strtoull(v, NULL, 10);
        else if (!strcmp(k, "--ask-at")) {
            nask = 0;
            for (const char *p = v; *p && nask < 16; ) { ask[nask++] = atof(p); const char *c = strchr(p, ','); if (!c) break; p = c + 1; }
        } else { fprintf(stderr, "assistant: unknown option %s\n", k); return 2; }
    }
    nchunk = (unsigned)(((uint64_t)(asr_mib + llm_mib + kv_mib) * SDV_MIB + CHUNK - 1) / CHUNK);
    asr_chunks = (unsigned)(((uint64_t)asr_mib * SDV_MIB + CHUNK - 1) / CHUNK);
    unsigned llm_end = asr_chunks + (unsigned)(((uint64_t)llm_mib * SDV_MIB + CHUNK - 1) / CHUNK);
    if (mode < 0 || nchunk > MAXCH || llm_end > nchunk || !flash_mbps || !tokens) {
        fprintf(stderr, "usage: assistant --mode static|uncoordinated|memgov [options] (see the source)\n");
        return 2;
    }
    model_bytes = (uint64_t)nchunk * CHUNK;
    signal(SIGTERM, sdv_on_stop);
    signal(SIGINT, sdv_on_stop);
    const char *name = sdv_basename(argv[0]);
    sdv_coop co;
    sdv_coop_init(&co, mode, name);
    printf("%s: mode %s, model %llu bytes (%u chunks: asr %u, llm to %u), flash %u MB/s, memgov %s\n", name, sdv_mode_names[mode],
           (unsigned long long)model_bytes, nchunk, asr_chunks, llm_end, flash_mbps, co.connected ? "connected" : "not used");
    fflush(stdout);
    int static_ok = 1;
    if (mode == SDV_STATIC) static_ok = load(flash_mbps, seed);

    static q_t q[MAXQ];
    unsigned nq = 0;
    uint64_t acc = 0, last_used = sdv_now(), loads = 0, unloads_idle = 0, report_at = d.t0 + SDV_S, end = sdv_drive_end(&d);
    uint64_t loaded_ns = 0, last_tick = sdv_now();
    int idle = 1;
    while (sdv_running && sdv_now() < end) {
        uint64_t now = sdv_now();
        if (loaded) loaded_ns += now - last_tick;
        last_tick = now;
        double off;
        int cyc = sdv_cycle(&d, now, &off);
        if (cyc >= (int)d.cycles) break;
        for (int a = 0; a < nask && nq < MAXQ; ++a) {
            uint64_t t_q = sdv_at(&d, cyc, ask[a]);
            int done = 0;
            for (unsigned j = 0; j < nq; ++j) if (q[j].cycle == cyc && q[j].at == ask[a]) done = 1;
            if (done || now < t_q || now > t_q + 2 * SDV_S) continue;
            q_t *r = &q[nq++];
            memset(r, 0, sizeof *r);
            r->cycle = cyc;
            r->at = ask[a];
            idle = 0;
            sdv_declare(&co, 0);
            if (!loaded) {
                r->cold = 1;
                uint32_t w;
                uint64_t g;
                sdv_admit(&co, model_bytes, model_bytes, 3000, 10000, &g, &w);
                r->admit_wait_ms = w;
                uint64_t a0 = sdv_now();
                while (sdv_running && !load(flash_mbps, seed) && sdv_now() < t_q + (uint64_t)give_up_ms * SDV_MS) {
                    struct timespec ts = { 0, 100 * 1000000L };
                    nanosleep(&ts, NULL);
                }
                r->load_ms = (uint32_t)((sdv_now() - a0) / SDV_MS);
                if (loaded) loads++;
                sdv_give_back(&co);
            }
            if (!loaded) {
                r->failed = 1;
                r->ttft_ms = r->total_ms = (uint32_t)((sdv_now() - t_q) / SDV_MS);
            } else {
                for (unsigned p = 0; p < asr_passes; ++p) acc = pass(0, asr_chunks, acc);
                acc = pass(asr_chunks, llm_end, acc);                     /* prompt */
                for (unsigned t = 0; t < tokens; ++t) {
                    acc = pass(asr_chunks, llm_end, acc);
                    ((uint64_t *)chunk[nchunk - 1])[t % (CHUNK / 8)] = acc;  /* KV cache */
                    if (t == 0) r->ttft_ms = (uint32_t)((sdv_now() - t_q) / SDV_MS);
                }
                r->total_ms = (uint32_t)((sdv_now() - t_q) / SDV_MS);
            }
            last_used = sdv_now();
            idle = 1;
            printf("@@A t_ns=%llu cycle=%d at=%.1f cold=%d failed=%d admit_wait_ms=%u load_ms=%u ttft_ms=%u total_ms=%u\n", (unsigned long long)sdv_now(), cyc,
                   r->at, r->cold, r->failed, r->admit_wait_ms, r->load_ms, r->ttft_ms, r->total_ms);
            fflush(stdout);
        }
        now = sdv_now();
        if (loaded && mode == SDV_UNCOORD && now - last_used > (uint64_t)unload_s * SDV_S) { unload(); unloads_idle++; }
        if (now >= report_at) {
            sdv_declare(&co, loaded && idle && now - last_used > (uint64_t)reclaimable_s * SDV_S ? model_bytes : 0);
            if (co.connected) {
                const char *keys[] = { "held_bytes", "loaded" };
                int64_t vals[] = { loaded ? (int64_t)model_bytes : 0, loaded };
                memgov_report(&co.mg, 0, 2, keys, vals);
            }
            printf("@@A t_ns=%llu cycle=%d loaded=%d\n", (unsigned long long)now, cyc, loaded);
            fflush(stdout);
            report_at += SDV_S;
        }
        sdv_wait(&co, 50, on_release, &idle, mode == SDV_MEMGOV ? MEMGOV_LEVEL_CRITICAL : 0);
    }
    unsigned cold = 0, failed = 0, n = 0;
    uint32_t ttft[MAXQ];
    for (unsigned j = 0; j < nq; ++j) { cold += (unsigned)q[j].cold; failed += (unsigned)q[j].failed; if (!q[j].failed) ttft[n++] = q[j].ttft_ms; }
    uint32_t p50 = sdv_pct(ttft, n, 0.5), p95 = sdv_pct(ttft, n, 0.95), mx = n ? ttft[n - 1] : 0;
    printf("{\"service\":\"%s\",\"mode\":\"%s\",\"questions\":%u,\"cold\":%u,\"failed\":%u,\"ttft_p50_ms\":%u,\"ttft_p95_ms\":%u,\"ttft_max_ms\":%u,"
           "\"loads\":%llu,\"idle_unloads\":%llu,\"model_bytes\":%llu,\"loaded_seconds\":%.1f,\"static_ok\":%d,\"checksum\":%llu,\"ttft_ms\":[",
           name, sdv_mode_names[mode], nq, cold, failed, p50, p95, mx, (unsigned long long)loads, (unsigned long long)unloads_idle,
           (unsigned long long)model_bytes, (double)loaded_ns / 1e9, static_ok, (unsigned long long)acc);
    for (unsigned j = 0; j < nq; ++j) printf("%s%u", j ? "," : "", q[j].failed ? 0 : q[j].ttft_ms);
    printf("],\"cold_list\":[");
    for (unsigned j = 0; j < nq; ++j) printf("%s%d", j ? "," : "", q[j].cold);
    printf("],");
    sdv_coop_json(&co, stdout);
    printf("}\n");
    fflush(stdout);
    unload();
    if (co.connected) memgov_disconnect(&co.mg);
    return 0;
}
