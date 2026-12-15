/*
 * End-to-end test of memgov-supervisor's AI modes (ai.mode = disabled, failure_triggered, event_driven,
 * unrestricted): which closed incidents are worth one external consultation. No API key, network or VM:
 * the supervisor answers from tests/fixtures/ai-replay.ndjson (ai.provider=replay), and its agent link
 * is this same program started with --agent, a deterministic mock memgov-agent that closes two incidents:
 *   1  LOW, recovered and diagnosed by the deterministic layer; novelty is not sufficient
 *   2  CRITICAL with a denied grant, novel
 * Expected gates (the ai_gate events in the supervisor log):
 *   disabled           1 no (mode_disabled)               2 no (mode_disabled)
 *   all enabled modes  1 no (resolved_or_no_failure)     2 yes (unresolved_failure)
 *
 *   gcc -std=gnu11 -Wall -Wextra -Werror tests/memgov_ai_modes_test.c -o t
 *   ./t .build/host/memgov-supervisor tests/fixtures/ai-replay.ndjson <work dir>
 * Prints MEMGOV_AI_MODES_TEST_PASS when every check passes.
 */
#include "../src/common/mg_json.h"
#include "../src/common/mg_util.h"
#ifdef _WIN32
#include <windows.h>
#define SLEEP_MS(ms) Sleep(ms)
#else
#include <time.h>
#define SLEEP_MS(ms) nanosleep(&(struct timespec){ 0, (ms) * 1000000L }, NULL)
#endif

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---------------------------------------------------------------- the mock agent */

static void send_line(const char *line) {
    fputs(line, stdout);
    fputc('\n', stdout);
    fflush(stdout);
}

static int agent(void) {
    static char line[65536];
    mj_tok tok[512];
    while (fgets(line, sizeof line, stdin)) {
        mj_doc d;
        if (mj_parse(&d, line, strcspn(line, "\r\n"), tok, 512) < 1) continue;
        long long seq = mj_int(&d, mj_get(&d, 0, "seq"), 0);
        int type = mj_get(&d, 0, "type");
        char out[4096];
        if (mj_eq(&d, type, "hello")) {
            snprintf(out, sizeof out,
                     "{\"v\":1,\"type\":\"ack\",\"re\":%lld,\"ok\":true,\"message\":\"ok\",\"target\":\"mock-qnx\",\"agent\":\"mock\",\"proto\":1,"
                     "\"session\":\"sess1\",\"caps\":[\"lease2\",\"command\",\"rules\",\"probe\",\"incident\"],"
                     "\"memgov\":{\"pid\":100,\"total\":4294967296,\"free\":1073741824,\"level\":\"ok\"},\"rules_version\":0}",
                     seq);
            send_line(out);
            send_line("{\"v\":1,\"type\":\"incident\",\"phase\":\"close\",\"incident\":{\"id\":1,\"wall\":\"2026-12-12T12:00:00Z\",\"trigger\":\"low\","
                 "\"peak_level\":\"low\",\"duration_ms\":25,\"free_before\":600000000,\"free_min\":220000000,\"total\":4294967296,\"decisions\":1,"
                 "\"caps\":0,\"terminations\":0,\"grants_denied\":0,\"recovered\":true,\"finding\":{\"cause\":\"demand_burst\",\"confidence\":85,"
                 "\"fingerprint\":\"demand_burst:nav-maps:low\",\"recurrence\":4,\"novel\":true,\"summary\":\"explained\"},"
                 "\"processes\":[{\"name\":\"map-updater\",\"at_min\":500000000,\"growth\":400000000,\"age_ms\":1500}]}}");
            SLEEP_MS(150);
            send_line("{\"v\":1,\"type\":\"incident\",\"phase\":\"close\",\"incident\":{\"id\":2,\"wall\":\"2026-12-12T12:00:05Z\",\"trigger\":\"critical\","
                 "\"peak_level\":\"critical\",\"duration_ms\":50,\"free_before\":600000000,\"free_min\":80000000,\"total\":4294967296,\"decisions\":2,"
                 "\"caps\":1,\"terminations\":0,\"grants_denied\":1,\"recovered\":false,\"finding\":{\"cause\":\"demand_burst\",\"confidence\":75,"
                 "\"fingerprint\":\"demand_burst:fleet-sync:critical\",\"recurrence\":1,\"novel\":true,\"summary\":\"critical burst\"},"
                 "\"processes\":[{\"name\":\"map-updater\",\"at_min\":900000000,\"growth\":700000000,\"age_ms\":1800}]}}");
        } else if (mj_eq(&d, type, "lease")) {
            snprintf(out, sizeof out, "{\"v\":1,\"type\":\"ack\",\"re\":%lld,\"ok\":true,\"outcome\":\"granted\",\"epoch\":1,\"message\":\"ok\"}", seq);
            send_line(out);
        } else if (mj_eq(&d, type, "probe")) {
            const char *probe = "null";
            int plen = 4, p = mj_get(&d, 0, "probe");
            if (p >= 0) mj_raw(&d, p, &probe, &plen);
            snprintf(out, sizeof out, "{\"v\":1,\"type\":\"ack\",\"re\":%lld,\"ok\":true,\"probe\":%.*s,\"data\":{}}", seq, plen, probe);
            send_line(out);
        } else if (mj_eq(&d, type, "rules") || mj_eq(&d, type, "ping") || mj_eq(&d, type, "bye")) {
            snprintf(out, sizeof out, "{\"v\":1,\"type\":\"ack\",\"re\":%lld,\"ok\":true,\"message\":\"ok\"}", seq);
            send_line(out);
        }
    }
    return 0;
}

/* ---------------------------------------------------------------- the supervisor under test */

typedef struct { int consult; char reason[64]; } gate;

/* Runs the supervisor for 2 s in one mode; returns the number of ai_gate events (up to 8), or -1. */
static int run_mode(const char *self, const char *supervisor, const char *replay, const char *work, const char *mode, gate *g) {
    char kb[512], log[512], cmd[4096];
    snprintf(kb, sizeof kb, "%s/kb-%s", work, mode);
    snprintf(log, sizeof log, "%s/supervisor-%s.ndjson", work, mode);
    remove(log);
#ifdef _WIN32
    /* cmd /c strips the outer quotes; the link command is one argument */
    snprintf(cmd, sizeof cmd,
             "\"\"%s\" \"kb_dir=%s\" \"log=%s\" \"link=\\\"%s\\\" --agent %s\" run_s=2 plan=0 miner=0 ai.provider=replay ai.mode=%s \"ai.replay=%s\" "
             "ai.rounds=1 ai.cooldown_s=0 > \"%s.out\"\"",
             supervisor, kb, log, self, mode, mode, replay, log);
#else
    snprintf(cmd, sizeof cmd,
             "'%s' 'kb_dir=%s' 'log=%s' 'link=%s --agent %s' run_s=2 plan=0 miner=0 ai.provider=replay ai.mode=%s 'ai.replay=%s' ai.rounds=1 ai.cooldown_s=0 > '%s.out'",
             supervisor, kb, log, self, mode, mode, replay, log);
#endif
    int rc = system(cmd);
    CHECK(rc == 0, "%s: the supervisor exited with %d", mode, rc);
    FILE *f = fopen(log, "rb");
    CHECK(f != NULL, "%s: no supervisor log %s", mode, log);
    if (!f) return -1;
    static char line[65536];
    mj_tok tok[1024];
    int n = 0;
    while (fgets(line, sizeof line, f)) {
        mj_doc d;
        if (mj_parse(&d, line, strcspn(line, "\r\n"), tok, 1024) < 1 || !mj_eq(&d, mj_get(&d, 0, "ev"), "ai_gate")) continue;
        if (n < 8) {
            g[n].consult = mj_bool(&d, mj_get(&d, 0, "consult"), -1);
            mj_str(&d, mj_get(&d, 0, "reason"), g[n].reason, sizeof g[n].reason);
        }
        n++;
    }
    fclose(f);
    if (strcmp(mode, "disabled")) {
        char path[768]; static char data[640 * 1024];
        snprintf(path, sizeof path, "%s/sup-ai.kb", kb);
        long length = mgu_kb_read(path, data, sizeof data);
        CHECK(length > 0 && strstr(data, "Inspect the recorded growth profile before changing the cache policy."),
              "%s: strategic improvement is persisted in the checked knowledge file", mode);
    }
    return n;
}

int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "--agent")) return agent();
    if (argc != 4) {
        fprintf(stderr, "usage: %s <memgov-supervisor> <ai-replay.ndjson> <work dir>\n", argv[0]);
        return 2;
    }
    /* the supervisor starts this program as its link: give it an absolute path */
    char self[1024];
#ifdef _WIN32
    DWORD len = GetModuleFileNameA(NULL, self, sizeof self);
    if (!len || len >= sizeof self) return 2;
#else
    if (!realpath(argv[0], self)) return 2;
#endif
    static const struct { const char *mode, *r1, *r2; int c1, c2; } cases[] = {
        { "disabled", "mode_disabled", "mode_disabled", 0, 0 },
        { "failure_triggered", "resolved_or_no_failure", "unresolved_failure", 0, 1 },
        { "event_driven", "resolved_or_no_failure", "unresolved_failure", 0, 1 },
        { "unrestricted", "resolved_or_no_failure", "unresolved_failure", 0, 1 },
    };
    for (size_t k = 0; k < sizeof cases / sizeof cases[0]; k++) {
        gate g[8];
        memset(g, 0, sizeof g);
        int n = run_mode(self, argv[1], argv[2], argv[3], cases[k].mode, g);
        CHECK(n == 2, "%s: %d ai_gate events, expected 2", cases[k].mode, n);
        if (n != 2) continue;
        CHECK(g[0].consult == cases[k].c1 && !strcmp(g[0].reason, cases[k].r1), "%s, incident 1: consult=%d reason=%s", cases[k].mode, g[0].consult, g[0].reason);
        CHECK(g[1].consult == cases[k].c2 && (!cases[k].r2 || !strcmp(g[1].reason, cases[k].r2)), "%s, incident 2: consult=%d reason=%s",
              cases[k].mode, g[1].consult, g[1].reason);
    }
    printf("%d checks, %d failed\n", checks, failures);
    if (failures) return 1;
    printf("MEMGOV_AI_MODES_TEST_PASS\n");
    return 0;
}
