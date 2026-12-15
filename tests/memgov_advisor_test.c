/* Advisor checks of memgov-supervisor: the answer contract, the rule safety gate, the API providers
 * (Responses and Chat Completions, endpoint and key checks) and, on QNX, the provider processes.
 * Provider answers are fixtures, never real AI, and no network is used: on QNX a link named curl to
 * this program stands in for curl. Its scratch files go next to the program. */
#define main supervisor_program_main
#include "../src/supervisor/memgov_supervisor.c"
#undef main

#ifdef _WIN32
static void set_env(const char *k, const char *v) { _putenv_s(k, v ? v : ""); }
#else
static void set_env(const char *k, const char *v) { if (v) setenv(k, v, 1); else unsetenv(k); }
static char here[PATH_MAX], self[PATH_MAX], pidfile[PATH_MAX], fakebin[PATH_MAX];
static void use_provider(const char *mode) { snprintf(cfg.ai_command, sizeof cfg.ai_command, "%s --provider %s", self, mode); }
#endif

static unsigned checks;
static char scratch[PATH_MAX];
static const char *answer = "{\"hypothesis\":\"Test fixture, not model output\",\"cause\":\"unexplained\","
    "\"confidence\":70,\"probes\":[],\"rules\":[\"when level >= low then note cooldown 60\"]}";

static void check(int ok, const char *what) {
    printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) exit(1);
    ++checks;
}

/* Simulate responses from the agent without a live transport or wall-clock waits. */
static void solver_ack_checks(void) {
    char refused[] = "{\"type\":\"ack\",\"re\":11,\"ok\":false,\"applied\":false}";
    char uncertain[] = "{\"type\":\"ack\",\"re\":11,\"ok\":false}";
    char applied[] = "{\"type\":\"ack\",\"re\":11,\"ok\":true,\"applied\":true}";
    req_t command = {.used=1, .kind=RQ_COMMAND, .aux=CMD_SOLVER, .seq=11};
    solver_changed_ms = 100;
    reqs[0] = command;
    on_line(applied);
    check(solver_changed_ms == 100, "confirmed solver change preserves holdoff");
    reqs[0] = command;
    on_line(uncertain);
    check(solver_changed_ms == 100, "uncertain delivery preserves solver holdoff");
    reqs[0] = command;
    reqs[0].aux = CMD_RECLAIM;
    on_line(refused);
    check(solver_changed_ms == 100, "reclaim refusal cannot cancel solver holdoff");
    reqs[0] = command;
    on_line(refused);
    check(!solver_changed_ms, "explicit solver refusal permits fresh recomputation");
}

static void strategic_memory_checks(void) {
    char path[300];
    kb_path(path, sizeof path, "sup-ai.kb");
    // Scratch KB only. Simulate a process restart by clearing the in-memory ring.
    const char *entry = "{\"ok\":true,\"fingerprint\":\"test-failure\",\"hypothesis\":\"unverified fixture\"}";
    ailog_add(entry);
    for (int k = 0; k < 64; ++k) { free(ailog[k]); ailog[k] = NULL; }
    nailog = ailog_head = 0;
    ailog_load();
    check(nailog == 1 && !strcmp(ailog[0], entry), "strategic diagnosis persists and reloads after restart");
    for (int k = 0; k < 64; ++k) { free(ailog[k]); ailog[k] = NULL; }
    nailog = ailog_head = 0;
    // An invalid checksum cannot seed strategic memory.
    FILE *f = fopen(path, "wb");
    check(f != NULL, "open scratch memory file for corruption test");
    fputs("memgov-supervisor ai 1\n{}\ncrc32 00000000\n", f);
    fclose(f);
    ailog_load();
    check(nailog == 0, "corrupt strategic memory is ignored");
    remove(path);
}

static void strategic_feedback_checks(void) {
    const char *body = "when level >= low then note cooldown 77";
    cand_t *c = ai_candidate(body);
    check(c && c == ai_candidate(body), "same AI rule reuses its persistent candidate identity");
    c->tp = 3; c->fa = 1; c->quiet = 5; c->followed = 2;
    char saved_id[MGR_ID];
    snprintf(saved_id, sizeof saved_id, "%s", c->id);
    kb_save();
    /* The candidate KB is the durable source of measurements. Exercise its reader,
     * not just the transient in-memory fields. */
    memset(cands, 0, sizeof cands);
    ncands = 0;
    kb_load();
    c = cand_find(saved_id);
    check(c && c->tp == 3 && c->fa == 1 && c->quiet == 5 && c->followed == 2,
          "rule measurements survive reload of the checked candidate knowledge file");
    char record[512], out[1024]; mw_buf w;
    snprintf(record, sizeof record, "{\"rules\":[{\"id\":\"%s\",\"version\":%u,\"body\":\"%s\"}]}", c->id, c->version, body);
    mj_doc d; mj_tok tok[64];
    check(mj_parse(&d, record, strlen(record), tok, 64) > 0, "parse historical diagnosis");
    mw_init(&w, out, sizeof out);
    ai_rule_feedback(&w, &d);
    check(!w.overflow && strstr(out, "\"shadow_incident_followed\":3") && strstr(out, "\"active_quiet\":5"),
          "historical diagnosis retrieves measured rule outcomes");
    c->version++;
    mw_init(&w, out, sizeof out);
    ai_rule_feedback(&w, &d);
    check(!strcmp(out, "[]"), "changed version cannot inherit old outcome attribution");
    c->version--;
    snprintf(c->body, sizeof c->body, "different rule");
    mw_init(&w, out, sizeof out);
    ai_rule_feedback(&w, &d);
    check(!strcmp(out, "[]"), "changed body cannot inherit old outcome attribution");
    snprintf(c->body, sizeof c->body, "%s", body);
    snprintf(record, sizeof record, "{\"rules\":[{\"id\":\"%s\",\"body\":\"%s\"}]}", c->id, body);
    check(mj_parse(&d, record, strlen(record), tok, 64) > 0, "parse legacy diagnosis without rule version");
    mw_init(&w, out, sizeof out);
    ai_rule_feedback(&w, &d);
    check(!strcmp(out, "[]"), "legacy diagnosis cannot claim measured outcomes without version evidence");
    ncands--;
}

static int valid(const char *json) {
    mj_tok t[1024];
    mj_doc d;
    return mj_parse(&d, json, strlen(json), t, 1024) > 0 && ai_validate_answer(&d);
}

/* A Chat Completions reply around one content string. */
static void chat_reply(char *out, size_t n, const char *finish, const char *refusal, const char *content) {
    mw_buf w;
    mw_init(&w, out, n);
    mw(&w, "{\"id\":\"fixture\",\"choices\":[{\"index\":0,\"finish_reason\":\"%s\",\"message\":{\"role\":\"assistant\",\"refusal\":", finish);
    if (refusal) mw_str(&w, refusal); else mw(&w, "null");
    mw(&w, ",\"content\":");
    if (content) mw_str(&w, content); else mw(&w, "null");
    mw(&w, "}}]}");
}

static void contract_checks(void) {
    check(valid(answer), "advisor accepts the bounded response contract");
    const char *bad[] = {
        "{}",
        "{\"hypothesis\":\"x\",\"cause\":\"unexplained\",\"confidence\":true,\"probes\":[],\"rules\":[]}",
        "{\"hypothesis\":\"x\",\"cause\":\"unexplained\",\"confidence\":70.5,\"probes\":[],\"rules\":[]}",
        "{\"hypothesis\":\"x\",\"cause\":\"unexplained\",\"confidence\":7e1,\"probes\":[],\"rules\":[]}",
        "{\"hypothesis\":\"x\",\"cause\":\"unexplained\",\"confidence\":101,\"probes\":[],\"rules\":[]}",
        "{\"hypothesis\":\"x\",\"cause\":\"unexplained\",\"confidence\":70,\"probes\":null,\"rules\":[]}",
        "{\"hypothesis\":\"x\",\"cause\":\"unexplained\",\"confidence\":70,\"probes\":[],\"rules\":{}}",
        "{\"hypothesis\":\"x\",\"cause\":\"unexplained\",\"confidence\":70,\"probes\":[],\"rules\":[1]}",
        "{\"hypothesis\":\"x\",\"cause\":\"unexplained\",\"confidence\":70,\"probes\":[],\"rules\":[\"a\",\"b\",\"c\"]}",
        "{\"hypothesis\":\"x\",\"cause\":\"unexplained\",\"confidence\":70,\"confidence\":80,\"rules\":[]}",
        "{\"hypothesis\":\"x\",\"cause\":\"unexplained\",\"confidence\":70,\"probes\":[],\"rules\":[],\"command\":\"anything\"}",
        "{\"hypothesis\":\"x\",\"cause\":\"made_up\",\"confidence\":70,\"probes\":[],\"rules\":[]}",
        "{\"hypothesis\":\"x\",\"cause\":\"unexplained\",\"confidence\":70,\"probes\":[{\"probe\":\"shell\",\"glob\":\"*\",\"seconds\":1}],\"rules\":[]}",
        "{\"hypothesis\":\"x\",\"cause\":\"unexplained\",\"confidence\":70,\"probes\":[{\"probe\":\"heap\",\"glob\":\"app;command\",\"seconds\":1}],\"rules\":[]}",
        "{\"hypothesis\":\"x\",\"cause\":\"unexplained\",\"confidence\":70,\"probes\":[{\"probe\":\"heap\",\"glob\":\"app\",\"seconds\":41}],\"rules\":[]}",
        "{\"hypothesis\":\"x\",\"cause\":\"unexplained\",\"confidence\":70,\"probes\":[],\"rules\":[\"when\\u0000hidden\"]}",
        "{\"hypothesis\":\"x\",\"cause\":\"unexplained\",\"confidence\":70,\"probes\":[{\"probe\":\"heap\",\"glob\":\"app\\u0080\",\"seconds\":1}],\"rules\":[]}",
        "{\"hypothesis\":\"\\q\",\"cause\":\"unexplained\",\"confidence\":70,\"probes\":[],\"rules\":[]}"
    };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; ++i) check(!valid(bad[i]), "invalid advisor document rejected before actions");

    char error[96], reply[4096];
    char *result = openai_extract("{\"status\":\"incomplete\",\"output\":[]}", error, sizeof error);
    check(!result, "incomplete Responses reply rejected");
    result = openai_extract("{\"status\":\"completed\",\"output\":[{\"type\":\"message\",\"content\":[{\"type\":\"refusal\"}]}]}", error, sizeof error);
    check(!result, "Responses refusal rejected");
    chat_reply(reply, sizeof reply, "stop", NULL, answer);
    result = chat_extract(reply, error, sizeof error);
    check(result && valid(result), "Chat Completions answer extracted"); free(result);
    chat_reply(reply, sizeof reply, "length", NULL, answer);
    check(!chat_extract(reply, error, sizeof error), "truncated Chat Completions answer rejected");
    chat_reply(reply, sizeof reply, "stop", "I cannot help with that", NULL);
    check(!chat_extract(reply, error, sizeof error), "Chat Completions refusal rejected");
    check(!chat_extract("{\"choices\":[{\"finish_reason\":\"stop\",\"message\":{\"content\":\"{}\"}},"
                        "{\"finish_reason\":\"stop\",\"message\":{\"content\":\"{}\"}}]}", error, sizeof error),
          "two Chat Completions answers rejected");
    check(!chat_extract("{\"choices\":[{\"finish_reason\":\"stop\",\"message\":{\"content\":[1]}}]}", error, sizeof error),
          "non-text Chat Completions content rejected");

    note_seen("critical-app", MG_CRITICAL, 0);
    note_seen("protected-app", MG_NORMAL, 1);
    note_seen("unmanaged-app", MG_UNMANAGED, 0);
    const char *unsafe[] = {"when level >= low then freeze(critical-app)", "when level >= low then freeze(protected-app)",
                            "when level >= low then freeze(unmanaged-app)", "when level >= low then run(shell)"};
    for (size_t i = 0; i < sizeof unsafe / sizeof *unsafe; ++i) {
        cand_t candidate = {0};
        snprintf(candidate.id, sizeof candidate.id, "unsafe");
        snprintf(candidate.body, sizeof candidate.body, "%s", unsafe[i]);
        candidate.version = 1; candidate.origin = MGR_O_AI;
        check(!verify_candidate(&candidate), "AI cannot bypass rule grammar or protected targets");
    }
    cand_t *safe = cand_add("safe-ai", MGR_O_AI, "when level >= low then note cooldown 60", 1);
    check(safe && safe->state == C_SHADOW, "valid AI rule starts in shadow mode");
    promote_check(safe);
    check(safe->state == C_SHADOW, "AI rule cannot activate without measured shadow evidence");
    safe->tp = 1; safe->fa = 0; promote_check(safe);
    check(safe->state == C_SHADOW, "one measured hit is insufficient for an AI rule");
    safe->tp = 4; safe->fa = 1; promote_check(safe);
    check(safe->state == C_SHADOW, "false alarm blocks AI rule promotion");
    safe->fa = 0; promote_check(safe);
    check(safe->state == C_ACTIVE, "AI rule promotes only after its stricter evidence floor");
    cand_t *mined = cand_add("safe-miner", MGR_O_MINER, "when level >= low then note cooldown 61", 1);
    check(mined && mined->state == C_SHADOW, "mined rule begins in shadow");
    mined->tp = 1; promote_check(mined);
    check(mined->state == C_ACTIVE, "deterministic mining retains configured promotion threshold");
}

/* Endpoint, model and key checks: all fail before any process is started. */
static void endpoint_checks(void) {
    check(ai_url_kind("https://api.openai.com/v1") == 1 && ai_url_kind("https://generativelanguage.googleapis.com/v1beta/openai") == 1,
          "https endpoints of any provider accepted");
    check(ai_url_kind("http://localhost:11434/v1") == 2 && ai_url_kind("http://127.0.0.1:8000/v1") == 2 && ai_url_kind("http://[::1]:1234/v1") == 2,
          "plain http accepted only to this machine (local model servers)");
    const char *refused[] = {"http://example.com/v1", "http://localhost.example.com/v1", "http://localhost:80@example.com/v1",
                             "https://api.example.com/v1\"\nurl = \"https://elsewhere", "https:///v1", "ftp://localhost/v1", ""};
    int none = 1;
    for (size_t i = 0; i < sizeof refused / sizeof *refused; ++i) none &= ai_url_kind(refused[i]) == 0;
    check(none, "remote http, user info, quotes, newlines and other schemes refused");

    char error[96], request[8192];
    snprintf(request, sizeof request, "{\"input\":\"Test fixture\",\"schema\":%s}", ai_schema());
    set_env("OPENAI_MODEL", NULL);
    check(!strcmp(ai_model_name(), AI_OPENAI_MODEL), "OpenAI's endpoint defaults to the archived campaigns' model");
    snprintf(cfg.ai_base_url, sizeof cfg.ai_base_url, "http://127.0.0.1:11434/v1");
    snprintf(cfg.ai_key_env, sizeof cfg.ai_key_env, "%s", "");
    char *result = provider_api(request, error, sizeof error);
    check(!result && strstr(error, "ai.model"), "another endpoint needs an explicit model");
    snprintf(cfg.ai_base_url, sizeof cfg.ai_base_url, "%s", AI_OPENAI_BASE);
    snprintf(cfg.ai_key_env, sizeof cfg.ai_key_env, "MEMGOV_TEST_AI_KEY");
    set_env("MEMGOV_TEST_AI_KEY", NULL);
    result = provider_api(request, error, sizeof error);
    check(!result && strstr(error, "MEMGOV_TEST_AI_KEY is not set"), "missing key named by ai.key_env produces a bounded error");
    set_env("MEMGOV_TEST_AI_KEY", "invalid\rkey");
    result = provider_api(request, error, sizeof error);
    check(!result && strstr(error, "invalid"), "API header injection rejected");
    set_env("MEMGOV_TEST_AI_KEY", NULL);
    snprintf(cfg.ai_key_env, sizeof cfg.ai_key_env, "OPENAI_API_KEY");
}

#ifndef _WIN32
static int fixture(const char *mode) {
    if (!strcmp(mode, "silent")) {
        FILE *f = fopen(pidfile, "w");
        if (f) { fprintf(f, "%ld", (long)getpid()); fclose(f); }
        signal(SIGTERM, SIG_IGN);
        for (;;) mgu_sleep_ms(100);
    }
    char input[4096];
    size_t used = fread(input, 1, sizeof input - 1, stdin);
    input[used] = 0;
    if (!strcmp(mode, "bad")) puts("{\"confidence\":true}");
    else if (!strcmp(mode, "flood")) { for (int i = 0; i < 1100000; ++i) putchar('x'); }
    else if (!strcmp(mode, "curl")) {
        /* The config curl reads on stdin: the endpoint, and the key only when one is configured. */
        char output[4096];
        if (strstr(input, "url = \"https://api.openai.com/v1/responses\"") && strstr(input, "Bearer fixture-key")) {
            mw_buf w;
            mw_init(&w, output, sizeof output);
            mw(&w, "{\"status\":\"completed\",\"output\":[{\"type\":\"message\",\"content\":[{\"type\":\"output_text\",\"text\":");
            mw_str(&w, answer);
            mw(&w, "}]}]}");
        } else if (strstr(input, "url = \"http://127.0.0.1:11434/v1/chat/completions\"") && !strstr(input, "Authorization")) {
            chat_reply(output, sizeof output, "stop", NULL, answer);
        } else return 2;
        printf("%s\n@@http 200\n", output);
    } else puts(answer);
    return 0;
}

static void process_checks(void) {
    char error[96], pidtext[32];
    char fakecurl[PATH_MAX + 8];
    snprintf(fakecurl, sizeof fakecurl, "%s/curl", fakebin);
    mkdir(fakebin, 0700);
    unlink(fakecurl);
    check(access(self, X_OK) == 0 && symlink(self, fakecurl) == 0, "test runs from its directory with a stand-in curl");

    cfg.ai_timeout_s = 1; /* Shorter only in this native unit test. */
    use_provider("good");
    char *result = provider_command("{}", error, sizeof error);
    check(result && valid(result), "local provider completes a native C exchange"); free(result);
    use_provider("silent");
    char *large = malloc(262144); memset(large, 'x', 262143); large[262143] = 0;
    uint64_t start = mgu_now_ms();
    result = provider_command(large, error, sizeof error); free(large);
    check(!result && strstr(error, "timeout") && mgu_now_ms() - start < 4500, "unread stdin cannot hang the QNX advisor worker");
    check(mgu_read_file(pidfile, pidtext, sizeof pidtext) > 0 && kill((pid_t)strtol(pidtext, NULL, 10), 0) != 0,
          "timed-out provider is reaped");
    use_provider("flood");
    result = provider_command("{}", error, sizeof error);
    check(!result, "oversized output rejected");
    use_provider("good");
    result = provider_command("{}", error, sizeof error);
    check(result && valid(result), "provider can recover after timeout"); free(result);

    unlink(pidfile);
    cfg.ai_timeout_s = 30;
    snprintf(cfg.ai_provider, sizeof cfg.ai_provider, "command");
    use_provider("silent");
    ai_init();
    ai_gate("{}", 123, "shutdown-fixture", "unexplained", 0, 1, 1);
    start = mgu_now_ms();
    while (access(pidfile, F_OK) != 0 && mgu_now_ms() - start < 3000) mgu_sleep_ms(20);
    check(mgu_read_file(pidfile, pidtext, sizeof pidtext) > 0, "asynchronous provider starts independently");
    start = mgu_now_ms();
    ai_shutdown();
    check(mgu_now_ms() - start < 4500 && kill((pid_t)strtol(pidtext, NULL, 10), 0) != 0,
          "shutdown cancels and reaps a running provider");
    stop_flag = 0;
    cfg.ai_timeout_s = 5;

    char path[PATH_MAX + 32], request[8192], request_file[PATH_MAX + 32];
    snprintf(path, sizeof path, "%s:/bin:/usr/bin", fakebin);
    set_env("PATH", path);
    snprintf(request, sizeof request, "{\"input\":\"Test fixture\",\"schema\":%s}", ai_schema());
    snprintf(request_file, sizeof request_file, "%s/ai-request.json", scratch);
    set_env("OPENAI_API_KEY", "fixture-key");
    result = provider_api(request, error, sizeof error);
    check(result && valid(result), "Responses API exchange with OpenAI's defaults (mocked curl, no network)"); free(result);
    check(access(request_file, F_OK) != 0, "temporary API request removed");
    set_env("OPENAI_API_KEY", NULL);
    snprintf(cfg.ai_api, sizeof cfg.ai_api, "chat");
    snprintf(cfg.ai_base_url, sizeof cfg.ai_base_url, "http://127.0.0.1:11434/v1");
    snprintf(cfg.ai_key_env, sizeof cfg.ai_key_env, "%s", "");
    snprintf(cfg.ai_model, sizeof cfg.ai_model, "local-model");
    result = provider_api(request, error, sizeof error);
    check(result && valid(result), "Chat Completions exchange with a keyless local server (mocked curl, no network)"); free(result);
    check(access(request_file, F_OK) != 0, "temporary API request removed after the chat exchange");
    unlink(fakecurl); rmdir(fakebin); unlink(pidfile);
}
#endif

int main(int argc, char **argv) {
#ifndef _WIN32
    /* The provider fixtures are started by the supervisor through sh, possibly in another directory. */
    const char *inherited = getenv("MEMGOV_ADVISOR_TEST_PIDFILE");
    if (inherited) snprintf(pidfile, sizeof pidfile, "%s", inherited);
    if (argc == 3 && !strcmp(argv[1], "--provider")) return fixture(argv[2]);
    if (!strcmp(argv[0], "curl") || strstr(argv[0], "/curl")) return fixture("curl");
    if (!realpath(argv[0], self)) { fprintf(stderr, "run this test by its path\n"); return 2; }
    snprintf(here, sizeof here, "%s", self);
    *strrchr(here, '/') = 0;
    snprintf(pidfile, sizeof pidfile, "%s/advisor-provider.pid", here);
    setenv("MEMGOV_ADVISOR_TEST_PIDFILE", pidfile, 1);
    signal(SIGPIPE, SIG_IGN);
    snprintf(fakebin, sizeof fakebin, "%s/advisor-bin", here);
    snprintf(scratch, sizeof scratch, "%s/advisor-unit", here);
#else
    (void)argc; (void)argv;
    char exe[MAX_PATH] = ".";   /* the knowledge base goes next to the test program, not into the caller's directory */
    char *slash = GetModuleFileNameA(NULL, exe, sizeof exe) ? strrchr(exe, '\\') : NULL;
    if (slash) *slash = 0; else snprintf(exe, sizeof exe, ".");
    snprintf(scratch, sizeof scratch, "%s\\advisor-unit", exe);
#endif
    setvbuf(stdout, NULL, _IOLBF, 0);
    cfg_defaults();
    snprintf(cfg.kb_dir, sizeof cfg.kb_dir, "%s", scratch);
#ifdef _WIN32
    _mkdir(cfg.kb_dir);
#else
    mkdir(cfg.kb_dir, 0700);
#endif
    contract_checks();
    check(valid("{\"hypothesis\":\"x\",\"cause\":\"unexplained\",\"confidence\":70,\"probes\":[],\"rules\":[],\"improvements\":[\"inspect heap evidence\"]}"),
          "strategic improvements are accepted as bounded advice");
    check(!valid("{\"hypothesis\":\"x\",\"cause\":\"unexplained\",\"confidence\":70,\"probes\":[],\"rules\":[],\"improvements\":[1]}"),
          "invalid strategic improvement is rejected");
    check(!valid("{\"hypothesis\":\"x\",\"cause\":\"unexplained\",\"confidence\":70,\"probes\":[],\"rules\":[],\"improvements\":[\"a\",\"b\",\"c\",\"d\"]}"),
          "strategic improvements cannot exceed the bounded count");
    strategic_memory_checks();
    strategic_feedback_checks();
    solver_ack_checks();
    endpoint_checks();
#ifndef _WIN32
    process_checks();
#endif
    printf("MEMGOV_ADVISOR_TEST_PASS checks=%u\n", checks);
    return 0;
}
