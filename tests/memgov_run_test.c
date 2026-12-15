/* Real QNX lifecycle checks of memgov-run (the standalone runtime). Run as root on an idle QNX test
 * target from the directory holding memgov-run and its programs (scripts\test-memgov.ps1 does both). */
#include <signal.h>
#include <spawn.h>
#include <sys/neutrino.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include "../src/common/mg_util.h"
#include "../src/memgov/memgov_api.h"
#include "../src/memgov/memgov_proc.h"

extern char **environ;
static pid_t runtime = -1;
static int detached_running;
static int control(const char *command);
static int capped_to(struct rlimit l, unsigned long long cap);
static void at(char *out, const char *base, const char *name);
static unsigned checks;
/* Programs and configs come from the working directory; the data directory has a space and a quote. */
static char bin[PATH_MAX], data[PATH_MAX], other_data[PATH_MAX], sock[PATH_MAX], keep[PATH_MAX], ruleset[PATH_MAX];
static char ai_log[PATH_MAX], sup_log[PATH_MAX], run_exe[PATH_MAX], memgov_exe[PATH_MAX], workload_exe[PATH_MAX];
static char advisor_exe[PATH_MAX], policy[PATH_MAX], sup[PATH_MAX];
static const char *run_log = "/dev/shmem/launcher.log";
static char text[65536];

static int wait_code(pid_t pid, unsigned ms) {
    uint64_t until = mgu_now_ms() + ms;
    do {
        int status;
        pid_t got = waitpid(pid, &status, WNOHANG);
        if (got == pid) return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
        if (got < 0 && errno != EINTR) return -1;
        mgu_sleep_ms(50);
    } while (mgu_now_ms() < until);
    return -1;
}
static const char *shm_files[] = { "launcher.log", "help.log", "bad.log", "missing.log", "duplicate.log", "work.log",
    "test-policy.conf", "bad-supervisor.conf", "foreign.state", "foreign.log", "foreign-refused.log", "advisor-policy.conf",
    "advisor-replay.ndjson", "advisor.conf", "solver-policy.conf", "solver.conf" };
static void emergency_stop(void) {
    if (runtime > 0) { kill(runtime, SIGTERM); wait_code(runtime, 15000); }
    if (detached_running) control("stop");
    for (size_t i = 0; i < sizeof shm_files / sizeof *shm_files; ++i) {
        char path[64]; snprintf(path, sizeof path, "/dev/shmem/%s", shm_files[i]); unlink(path);
    }
}
static void check(int ok, const char *name) {
    printf("%s: %s\n", ok ? "PASS" : "FAIL", name);
    fflush(stdout);
    if (!ok) {
        if (mgu_read_file(run_log, text, sizeof text) >= 0) puts(text);
        exit(1);
    }
    ++checks;
}
static int contains(const char *path, const char *needle) {
    return mgu_read_file(path, text, sizeof text) >= 0 && strstr(text, needle) != NULL;
}
static void write_text(const char *path, const char *value) {
    FILE *f = fopen(path, "w");
    if (!f) { perror(path); exit(1); }
    fputs(value, f);
    fclose(f);
}
static pid_t launch(char **args, const char *log) {
    posix_spawn_file_actions_t files;
    posix_spawnattr_t attr;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&files, 1, log, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    posix_spawn_file_actions_adddup2(&files, 1, 2);
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&attr, 0);
    pid_t pid = -1;
    int error = posix_spawn(&pid, args[0], &files, &attr, args, environ);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&files);
    if (error) { fprintf(stderr, "test spawn: %s\n", strerror(error)); exit(1); }
    return pid;
}
static int read_status(memgov_status_t *s) {
    uint64_t ns = 200000000;
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &ns, NULL);
    int fd = open(MEMGOV_PATH, O_RDONLY);
    if (fd < 0) return 0;
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &ns, NULL);
    int error = devctl(fd, DCMD_MEMGOV_STATUS, s, sizeof *s, NULL);
    close(fd);
    return error == EOK;
}
static int wait_running(int old_pid, int lease) {
    uint64_t until = mgu_now_ms() + 18000;
    do {
        memgov_status_t s = {0};
        if (read_status(&s) && !s.dry_run && s.pid != old_pid &&
            (!lease || (s.lease_active && !strcmp(s.lease_holder, "local"))) && contains(run_log, "memgov-run: ready;")) return 1;
        mgu_sleep_ms(100);
    } while (mgu_now_ms() < until);
    return 0;
}
static pid_t service_pid(const char *name) {
    if (mgu_read_file(run_log, text, sizeof text) < 0) return -1;
    char marker[80];
    snprintf(marker, sizeof marker, "started %s pid=", name);
    char *p = NULL, *next = text;
    while ((next = strstr(next, marker))) { p = next; next += strlen(marker); }
    return p ? (pid_t)strtol(p + strlen(marker), NULL, 10) : -1;
}
static void start_runtime(const char *policy_file, const char *sup_file) {
    char *args[] = {run_exe, "--foreground", "-d", data, "-c", (char *)policy_file, "-s", (char *)sup_file, NULL};
    runtime = launch(args, run_log);
}

static int control(const char *command) {
    char *args[] = {run_exe, (char *)command, NULL};
    return wait_code(launch(args, "/dev/shmem/control.log"), 50000);
}

static void detached_case(void) {
    const char *previous_log = run_log;
    char detached[PATH_MAX], log[PATH_MAX], saved[PATH_MAX], socket[PATH_MAX];
    at(detached, data, "detached"); at(log, detached, "memgov-run.log");
    at(saved, detached, "kb/keep.txt"); at(socket, detached, "agent.sock");
    run_log = log;
    const char *policy = "/dev/shmem/detached-policy.conf", *sup = "/dev/shmem/detached-supervisor.conf";
    write_text(policy, "rule=memgov-run-test:normal:budget=64\n");
    write_text(sup, "ai.provider=none\nsolver=0\nplan=0\nminer=0\n");
    check(control("status") == 1 && contains("/dev/shmem/control.log", "not running"), "status reports a stopped launcher");
    check(control("stop") == 0 && control("restart") == 1, "stop is idempotent and restart requires a running launcher");
    struct rlimit original, limit;
    check(getrlimit(RLIMIT_DATA, &original) == 0, "capture limit before detached startup");
    char *args[] = {run_exe, "-c", (char *)policy, "-s", (char *)sup, "-d", detached, NULL};
    detached_running = 1;
    check(wait_code(launch(args, "/dev/shmem/detach-start.log"), 25000) == 0 && wait_running(0, 1),
          "default startup returns only after the detached services are ready");
    check(control("status") == 0 && contains("/dev/shmem/control.log", "running pid="), "status finds the daemon without its config paths");
    long daemon = 0;
    sscanf(text, "memgov-run: running pid=%ld", &daemon);
    check(daemon > 0 && getsid((pid_t)daemon) == daemon && getpgid((pid_t)daemon) == daemon,
          "daemon has its own session and process group after the caller exits");
    check(kill((pid_t)daemon, SIGHUP) == 0, "deliver terminal hangup to detached launcher");
    mgu_sleep_ms(700);
    check(control("status") == 0 && wait_running(0, 1), "terminal hangup leaves detached control running");
    check(getrlimit(RLIMIT_DATA, &limit) == 0 && capped_to(limit, 64ull * 1024 * 1024), "detached runtime enforces its chosen policy");
    write_text(saved, "keep across restart\n");
    memgov_status_t before = {0}, after = {0};
    check(read_status(&before), "read controller before command restart");
    check(control("restart") == 0 && read_status(&after) && after.pid != before.pid && after.lease_active,
          "restart acknowledges a fresh controller with an active local lease");
    check(getrlimit(RLIMIT_DATA, &limit) == 0 && capped_to(limit, 64ull * 1024 * 1024) &&
          contains(saved, "keep across restart"), "restart retains config paths and persistent knowledge");
    pid_t agent_pid = service_pid("memgov-agent");
    check(agent_pid > 0 && kill(agent_pid, SIGKILL) == 0, "inject detached agent failure");
    uint64_t until = mgu_now_ms() + 8000;
    while (!contains(run_log, "degraded;") && mgu_now_ms() < until) mgu_sleep_ms(100);
    check(control("status") == 1 && contains("/dev/shmem/control.log", "degraded"), "status exposes degraded service health");
    check(control("restart") == 0 && control("status") == 0, "restart restores a degraded stack");
    unlink(policy);
    check(control("stop") == 0, "stop works even if the startup config was removed");
    detached_running = 0;
    check(access(MEMGOV_PATH, F_OK) != 0 && access("/dev/name/local/memgov-run", F_OK) != 0 &&
          access(socket, F_OK) != 0, "stop acknowledges after services and registration are removed");
    check(getrlimit(RLIMIT_DATA, &limit) == 0 && limit.rlim_cur == original.rlim_cur && limit.rlim_max == original.rlim_max,
          "command stop restores the exact original process limit");
    write_text(policy, "rule=memgov-run-test:normal:budget=64\n");
    write_text(sup, "unknown-setting=1\n");
    check(wait_code(launch(args, "/dev/shmem/detach-failed.log"), 25000) == 1 && access(MEMGOV_PATH, F_OK) != 0,
          "detached startup failure is returned to its caller after cleanup");
    write_text(sup, "ai.provider=none\nsolver=0\nplan=0\nminer=0\n");
    detached_running = 1;
    check(wait_code(launch(args, "/dev/shmem/detach-start.log"), 25000) == 0, "start detached stack after startup failure");
    write_text(sup, "unknown-setting=1\n");
    check(control("restart") == 1 && access(MEMGOV_PATH, F_OK) != 0 && access("/dev/name/local/memgov-run", F_OK) != 0,
          "failed restart reports failure and leaves no partial controller");
    detached_running = 0;
    run_log = previous_log;
}
static void stop_runtime(int signal_number, int expected) {
    pid_t g = service_pid("memgov-guard"), a = service_pid("memgov-agent"), s = service_pid("memgov-supervisor");
    memgov_status_t before = {0};
    read_status(&before);
    kill(runtime, signal_number);
    int code = wait_code(runtime, 15000);
    if (code >= 0) runtime = -1;
    check(code == expected, "launcher exits with expected status");
    check(access(MEMGOV_PATH, F_OK) != 0, "memgov resource removed after stop");
    check(g > 0 && a > 0 && s > 0 && kill(g, 0) != 0 && kill(a, 0) != 0 && kill(s, 0) != 0 &&
          (!before.pid || kill(before.pid, 0) != 0), "no owned services left running");
    check(access(sock, F_OK) != 0, "owned agent socket removed");
}

static void advisor_case(const char *provider, const char *mode, const char *expected) {
    char config[PATH_MAX + 512], marker[64];
    snprintf(config, sizeof config, "ai.provider=%s\nai.replay=/dev/shmem/advisor-replay.ndjson\n"
             "ai.command=%s --provider %s\nai.timeout_s=5\n"
             "ai.cooldown_s=0\nai.rounds=1\nminer=0\nplan=0\npromote=0\n", provider, advisor_exe, mode);
    write_text("/dev/shmem/advisor.conf", config);
    start_runtime("/dev/shmem/advisor-policy.conf", "/dev/shmem/advisor.conf");
    check(wait_running(0, 1), "standalone starts with the configured advisor provider");
    mgu_sleep_ms(800);
    int fd = open(MEMGOV_PATH, O_RDONLY);
    memgov_request_msg_t request = {0};
    request.in.bytes = request.in.min_bytes = 32 * 1024 * 1024;
    request.in.timeout_ms = 100; request.in.hold_ms = 100;
    uint64_t ns = 2000000000ull;
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &ns, NULL);
    int error = fd < 0 ? -1 : devctl(fd, DCMD_MEMGOV_REQUEST, &request, sizeof request, NULL);
    if (fd >= 0) close(fd);
    check(error == EOK && request.out.result != 0, "real grant denial triggers advisor incident analysis");
    snprintf(marker, sizeof marker, "\"provider\":\"%s\"", provider);
    uint64_t until = mgu_now_ms() + 22000;
    int kept_control = 1, answered = 0;
    do {
        memgov_status_t status = {0};
        if (!read_status(&status) || !status.lease_active) kept_control = 0;
        answered = contains(ai_log, marker) && contains(ai_log, expected);
        if (answered) break;
        mgu_sleep_ms(100);
    } while (mgu_now_ms() < until);
    check(answered, "configured advisor produces the expected result or fallback");
    check(kept_control, "local control and lease renewal continue while the advisor waits");
    if (!strcmp(provider, "replay")) {
        until = mgu_now_ms() + 5000;
        while (!contains(ruleset, "shadow ai") && mgu_now_ms() < until) mgu_sleep_ms(100);
        check(contains(ruleset, "shadow ai"), "validated AI proposal reaches QNX in shadow mode");
    }
    stop_runtime(SIGTERM, 0);
}

/* memgov caps PRIVATE_MEM; RLIMIT_DATA does not count .bss and stacks, so the soft limit it sets is the
 * cap minus that gap (data_gap in its log): at most the cap, less than 8 MiB below it. */
static int capped_to(struct rlimit l, unsigned long long cap) {
    return l.rlim_cur != RLIM_INFINITY && l.rlim_cur <= cap && l.rlim_cur + 8ull * 1024 * 1024 > cap;
}

static int cap_command(int fd, memgov_command_t request) {
    memgov_command_msg_t m = {.in=request};
    uint64_t ns = 2000000000ull;
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &ns, NULL);
    int err = devctl(fd, DCMD_MEMGOV_COMMAND, &m, sizeof m, NULL);
    return err ? err : m.out.result;
}

/* Free RAM now, in MiB, from the kernel's page counters (0 if unreadable). */
static unsigned long long free_mib(void) {
    FILE *f = fopen("/proc/vm/stats", "r");
    char line[256];
    unsigned long long pages = 0;
    while (f && fgets(line, sizeof line, f)) if (!strncmp(line, "pages_free=", 11)) pages = strtoull(line + 11, NULL, 0);
    if (f) fclose(f);
    long page = sysconf(_SC_PAGESIZE);
    return page > 0 ? pages * (unsigned long long)page / (1024 * 1024) : 0;
}

static void solver_case(void) {
    struct rlimit original, limit;
    check(getrlimit(RLIMIT_DATA,&original) == 0,"capture limit before C solver test");
    write_text("/dev/shmem/solver-policy.conf", "rule=memgov-run-test:background\nleak.growth_mib=1024\n"
               "tier_min.normal=900\ntier_max.normal=900\ntier_min.background=750\ntier_max.background=750\n");
    /* The reserve sits 48 MiB under the RAM free now, so the 64 MiB this test grows by is a predicted
     * shortfall whatever the target's RAM (Kay's original guest had 256 MiB and a fixed 160 MiB). */
    unsigned long long avail = free_mib();
    char solver_conf[160];
    snprintf(solver_conf, sizeof solver_conf, "solver=1\nsolver.reserve_mib=%llu\nplan=0\nminer=0\nai.provider=none\n",
             avail > 64 + 48 ? avail - 48 : 64);
    write_text("/dev/shmem/solver.conf", solver_conf);
    start_runtime("/dev/shmem/solver-policy.conf","/dev/shmem/solver.conf");
    check(wait_running(0,1),"standalone C solver starts without the studio or an advisor");
    void *blocks[128] = {0}; int n = 0, capped = 0, kept_lease = 1;
    uint64_t until = mgu_now_ms()+22000;
    do {
        memgov_status_t status = {0};
        if (!read_status(&status) || !status.lease_active) kept_lease = 0;
        if (n < 128) {
            /* Leave room for a 500 ms telemetry tick within the solver's 1 MiB
             * headroom; faster growth can legitimately fail live preflight. */
            void *p = malloc(256*1024);
            if (p) { memset(p,0xa5,256*1024); blocks[n++] = p; }
        }
        capped = getrlimit(RLIMIT_DATA,&limit) == 0 && limit.rlim_cur != original.rlim_cur;
        if (capped) break;
        mgu_sleep_ms(180);
    } while (mgu_now_ms()<until);
    if (!capped && mgu_read_file(sup_log,text,sizeof text)>=0) puts(text);
    check(capped && contains(sup_log,"\"engine\":\"c-grid\"") && contains(sup_log,"\"op\":\"set_cap\""),
          "C solver contains real growth through the agent and QNX RLIMIT_DATA");
    check(kept_lease,"solver computation keeps lease renewal running");
    for (int i = 0; i < n; ++i) free(blocks[i]);

    /* Preempt the supervisor to exercise the governor's final checks directly. */
    int fd = open(MEMGOV_PATH,O_RDONLY);
    memgov_lease2_msg_t lease = {.in={.ms=60000,.priority=9,.holder="solver-test",.mode="test"}};
    check(fd>=0 && devctl(fd,DCMD_MEMGOV_LEASE2,&lease,sizeof lease,NULL)==0 && !lease.out.result,
          "fenced test controller preempts the solver");
    check(getrlimit(RLIMIT_DATA,&limit)==0 && limit.rlim_cur==original.rlim_cur,"preemption removes solver caps");
    memgov_status_t status = {0}; check(read_status(&status),"read fresh command timestamp");
    memgov_command_t cmd = {.epoch=lease.out.epoch,.nonce=lease.out.nonce,.basis_t_ns=status.t_ns,
        .ttl_ms=2000,.op=MEMGOV_OP_SET_CAP,.cls=MEMGOV_CLASS_BACKGROUND,.bytes=128ull*1024*1024,
        .cap={.pid=getpid(),.name_crc=mg_crc32("memgov-run-test",strlen("memgov-run-test")),.start_ns=mg_read_start_ns(getpid()),.expected_cap=0}};
    memgov_command_t bad = cmd; bad.epoch++;
    check(cap_command(fd,bad)==ESTALE,"cap command rejects an old fencing token");
    bad=cmd; bad.basis_t_ns=0;
    check(cap_command(fd,bad)==ESTALE,"cap command rejects stale telemetry");
    bad=cmd; bad.cap.start_ns++;
    check(cap_command(fd,bad)==ESTALE,"cap command rejects reused process identity");
    bad=cmd; bad.cap.name_crc++;
    check(cap_command(fd,bad)==ESTALE,"cap command rejects a changed executable");
    bad=cmd; bad.cap.expected_cap=1;
    check(cap_command(fd,bad)==ESTALE,"cap command rejects a changed policy");
    bad=cmd; bad.bytes=1;
    check(cap_command(fd,bad)==EINVAL,"cap command rejects a limit below current usage");
    bad=cmd; bad.cap.pid=service_pid("memgov-supervisor"); bad.cap.start_ns=mg_read_start_ns(bad.cap.pid);
    check(cap_command(fd,bad)==EPERM,"cap command leaves protected or unmanaged services alone");
    check(cap_command(fd,cmd)==0 && getrlimit(RLIMIT_DATA,&limit)==0 && capped_to(limit, 128ull*1024*1024),
          "fresh fenced command enforces the requested cap");
    memgov_lease2_msg_t release = {.in={.priority=9,.epoch=cmd.epoch,.nonce=cmd.nonce}};
    check(devctl(fd,DCMD_MEMGOV_LEASE2,&release,sizeof release,NULL)==0 && !release.out.result,
          "test controller releases its lease");
    close(fd);
    check(getrlimit(RLIMIT_DATA,&limit)==0 && limit.rlim_cur==original.rlim_cur,"lease release restores the exact original limit");
    stop_runtime(SIGTERM,0);
}

static void at(char *out, const char *dir, const char *name) {
    if ((size_t)snprintf(out, PATH_MAX, "%s/%s", dir, name) >= PATH_MAX) { fprintf(stderr, "path too long\n"); exit(2); }
}

int main(int argc, char **argv) {
    int solver_only = argc == 2 && !strcmp(argv[1], "--solver-only");
    if (argc != 1 && !solver_only) { fprintf(stderr, "usage: memgov-run-test [--solver-only] (as root, from the directory holding memgov-run)\n"); return 2; }
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (geteuid() != 0 || !getcwd(bin, sizeof bin)) { fprintf(stderr, "run as root from the deployed test directory\n"); return 2; }
    if (access(MEMGOV_PATH, F_OK) == 0 || access("/dev/name/local/memgov-run", F_OK) == 0) {
        fprintf(stderr, "stop the existing memgov runtime first\n"); return 2;
    }
    at(run_exe, bin, "memgov-run"); at(memgov_exe, bin, "memgov"); at(workload_exe, bin, "memory_workload");
    at(advisor_exe, bin, "memgov-advisor-test"); at(policy, bin, "memgov-standalone.conf"); at(sup, bin, "memgov-supervisor.conf");
    char name[64]; snprintf(name, sizeof name, "run test's %d", (int)getpid());
    at(data, bin, name); snprintf(name, sizeof name, "another-runtime-%d", (int)getpid()); at(other_data, bin, name);
    at(sock, data, "agent.sock"); at(keep, data, "kb/keep.txt"); at(ruleset, data, "kb/ruleset.mgr");
    at(ai_log, data, "supervisor-kb/sup-ai.kb"); at(sup_log, data, "memgov-supervisor.log");
    printf("Test data: %s\n", data);
    atexit(emergency_stop);
    if (solver_only) {
        solver_case();
        printf("SOLVER_TARGET_PASS checks=%u\n", checks);
        return 0;
    }
    char *help[] = {run_exe, "--help", NULL};
    check(wait_code(launch(help, "/dev/shmem/help.log"), 3000) == 0, "help without starting services");
    char *bad[] = {run_exe, "--unknown", NULL};
    check(wait_code(launch(bad, "/dev/shmem/bad.log"), 3000) == 2, "invalid CLI rejected");
    char *missing[] = {run_exe, "-c", "/does-not-exist", NULL};
    check(wait_code(launch(missing, "/dev/shmem/missing.log"), 3000) == 1 && access(MEMGOV_PATH, F_OK) != 0,
          "missing configuration leaves no controller");

    start_runtime(policy, sup);
    check(wait_running(0, 1), "offline local startup, including quoted data path");
    write_text(keep, "persistent knowledge marker\n");
    memgov_status_t first = {0}, after = {0};
    check(read_status(&first), "memgov is responding");
    uint64_t query_timeout = 200000000;
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY, NULL, &query_timeout, NULL);
    check(access("/dev/name/local/memgov-run", F_OK) == 0, "launcher registration is visible while running");
    char *duplicate[] = {run_exe, "-d", other_data, NULL};
    check(wait_code(launch(duplicate, "/dev/shmem/duplicate.log"), 4000) == 1, "duplicate launcher rejected across data directories");
    check(read_status(&after) && first.pid == after.pid && after.lease_active, "duplicate start leaves running controller intact");
    char *work[] = {workload_exe, "--mode", "cache", "--memgov", "--live-cache",
                   "--requests", "120", "--bytes", "262144", "--pool-blocks", "64", "--cache-bytes", "16777216", "--interval-ms", "10", NULL};
    check(wait_code(launch(work, "/dev/shmem/work.log"), 12000) == 0, "real managed workload completes");
    check(contains("/dev/shmem/work.log", "connected=1") && contains("/dev/shmem/work.log", "result_checksum=4010803200"),
          "workload follows memgov and preserves results");
    contains("/dev/shmem/work.log", "event=policy");
    char *capacity = strstr(text, "capacity_bytes=");
    check(capacity && strtoull(capacity + strlen("capacity_bytes="), NULL, 10) < 16777216,
          "local policy reduces the requested cache capacity");
    kill(first.pid, SIGKILL);
    check(wait_running(first.pid, 1), "guard restarts killed memgov and local supervisor reconnects");
    stop_runtime(SIGINT, 0);
    check(contains(keep, "persistent knowledge"), "knowledge survives shutdown");

    /* Apply a real limit to this test process, then check exact restoration. */
    struct rlimit original, limited, restored;
    check(getrlimit(RLIMIT_DATA, &original) == 0, "capture original data limit");
    write_text("/dev/shmem/test-policy.conf", "rule=memgov-run-test:normal:budget=64\n");
    start_runtime("/dev/shmem/test-policy.conf", sup);
    check(wait_running(0, 1), "restart with existing knowledge directory");
    check(getrlimit(RLIMIT_DATA, &limited) == 0 && capped_to(limited, 64ull * 1024 * 1024),
          "local policy enforces a real process memory limit");
    /* Silence is different from EOF. Keep the agent and its socket alive
     * past both the 3 s lease and the supervisor's 5 s receive timeout. */
    pid_t stalled = service_pid("memgov-agent");
    check(contains(sup_log, "\"command\":\"unix:") && read_status(&first) && first.lease_active,
          "local supervisor uses a direct socket and holds the lease");
    check(stalled > 0 && kill(stalled, SIGSTOP) == 0, "suspend agent with the connection open");
    mgu_sleep_ms(6500);
    int progressing = read_status(&after) && after.pid == first.pid && after.seq > first.seq && !after.lease_active;
    struct rlimit during;
    int protected = getrlimit(RLIMIT_DATA, &during) == 0 && during.rlim_cur == limited.rlim_cur &&
                    during.rlim_max == limited.rlim_max;
    check(kill(stalled, SIGCONT) == 0, "resume the same agent");
    check(progressing, "governor keeps sampling and expires the lease during agent silence");
    check(protected, "the local process limit survives lease expiry");
    check(contains(sup_log, "\"reason\":\"silent\"") && wait_running(0, 1) &&
          read_status(&after) && after.pid == first.pid && after.lease_active && !strcmp(after.lease_holder, "local"),
          "supervisor detects silence, reconnects and reacquires control without a governor restart");
    pid_t sup_pid = service_pid("memgov-supervisor");
    check(sup_pid > 0 && kill(sup_pid, SIGKILL) == 0, "inject supervisor crash");
    uint64_t until = mgu_now_ms() + 8000;
    do { mgu_sleep_ms(100); } while (!contains(run_log, "degraded;") && mgu_now_ms() < until);
    check(contains(run_log, "degraded;") && read_status(&after), "supervisor failure keeps memgov's basic policy running");
    stop_runtime(SIGTERM, 1);
    check(getrlimit(RLIMIT_DATA, &restored) == 0 && restored.rlim_cur == original.rlim_cur && restored.rlim_max == original.rlim_max,
          "shutdown restores the exact original memory limit");

    write_text("/dev/shmem/bad-supervisor.conf", "unknown-setting=1\n");
    start_runtime(policy, "/dev/shmem/bad-supervisor.conf");
    int code = wait_code(runtime, 15000);
    if (code >= 0) runtime = -1;
    check(code == 1 && access(MEMGOV_PATH, F_OK) != 0, "partial startup failure cleans up memgov");
    check(access(sock, F_OK) != 0, "partial startup failure cleans up agent socket");

    start_runtime("/dev/shmem/test-policy.conf", sup);
    check(wait_running(0, 1), "start after failed startup");
    pid_t guard_pid = service_pid("memgov-guard");
    check(guard_pid > 0 && kill(guard_pid, SIGKILL) == 0, "inject guard crash");
    code = wait_code(runtime, 15000);
    if (code >= 0) runtime = -1;
    check(code == 1 && access(MEMGOV_PATH, F_OK) != 0, "dead guard does not leave an orphan memgov");
    check(getrlimit(RLIMIT_DATA, &restored) == 0 && restored.rlim_cur == original.rlim_cur,
          "guard crash cleanup restores process limits");

    start_runtime(policy, sup);
    check(wait_running(0, 1), "start after guard crash");
    pid_t agent_pid = service_pid("memgov-agent");
    check(agent_pid > 0 && kill(agent_pid, SIGKILL) == 0, "inject agent crash");
    until = mgu_now_ms() + 8000;
    do { mgu_sleep_ms(100); } while (!contains(run_log, "degraded;") && mgu_now_ms() < until);
    check(contains(run_log, "degraded;") && read_status(&after), "agent failure keeps memgov's basic policy running");
    stop_runtime(SIGTERM, 1);

    char *foreign[] = {memgov_exe, "-c", policy, "-s", "/dev/shmem/foreign.state", NULL};
    runtime = launch(foreign, "/dev/shmem/foreign.log");
    until = mgu_now_ms() + 5000;
    do { mgu_sleep_ms(100); } while (!read_status(&first) && mgu_now_ms() < until);
    check(read_status(&first) && first.pid == runtime, "start a separately owned memgov");
    check(wait_code(launch(duplicate, "/dev/shmem/foreign-refused.log"), 4000) == 1 && read_status(&after) && after.pid == first.pid,
          "launcher refuses to take over a separately owned memgov");
    kill(runtime, SIGTERM);
    code = wait_code(runtime, 8000);
    if (code >= 0) runtime = -1;
    check(code == 0, "separate owner can still stop its memgov");
    write_text(sock, "do not delete\n");
    start_runtime(policy, sup);
    code = wait_code(runtime, 4000);
    if (code >= 0) runtime = -1;
    check(code == 1 && contains(sock, "do not delete"), "existing socket path is preserved");
    unlink(sock);
    write_text("/dev/shmem/advisor-policy.conf", "rule=memgov-run-test:normal:budget=64\ngrant.reserve_pct=99\n");
    /* The incident is a grant denial at level ok, and the supervisor replays every proposal against the
     * recorded incidents, so the fixture proposes a rule whose conditions held around it. */
    write_text("/dev/shmem/advisor-replay.ndjson", "{\"fingerprint\":\"*\",\"round\":1,\"answer\":{"
               "\"hypothesis\":\"Test fixture, not model output\",\"cause\":\"unexplained\",\"confidence\":70,"
               "\"probes\":[],\"rules\":[\"when free_pct > 1 then note cooldown 60\"]}}\n");
    advisor_case("replay", "good", "\"ok\":true");
    advisor_case("command", "bad", "answer failed validation");
    advisor_case("command", "silent", "timeout");
    unsetenv("OPENAI_API_KEY");
    advisor_case("openai", "good", "OPENAI_API_KEY is not set");
    check(getrlimit(RLIMIT_DATA, &restored) == 0 && restored.rlim_cur == original.rlim_cur && restored.rlim_max == original.rlim_max,
          "advisor runs restore the original process memory limit");
    detached_case();
    solver_case();
    printf("STANDALONE_PASS checks=%u\n", checks);
    return 0;
}
