// Verifies, on a running QNX 8.0 target, the memory facts memgov's design depends on (run as root):
//   vmstat     /proc/<pid>/vmstat key names and units
//   freeze     what RLIMIT_DATA counts: a freeze cap computed from PROCMGR_VALUE_PRIVATE_MEM versus
//              one computed from as_stats.rlimit_data, in a process with a large .bss and thread stacks
//   shared     whether RLIMIT_DATA and RLIMIT_AS stop new shared-memory mappings and thread stacks,
//              and what ftruncate() of an unmapped shared-memory object costs
//   mapinfo    how DCMD_PROC_MAPINFO reports an anonymous shared-memory object
//   ability    what a governor that dropped to a non-root uid with an ability allowlist can still do
//   malloc     mallopt() options of QNX 8.0 and heap retention when one block pins the arena
//   discard    whether posix_madvise(POSIX_MADV_DISCARD_NP) returns memory
//   misc       _SC_RCT_MEM, rename() in /dev/shmem, size of /proc/vm/stats
//   cost       microseconds per call of each observation memgov makes
// Every check prints "RESULT <name>: ...". Limits are only set in forked children or restored before
// the next check; the probe never holds more than about 64 MiB.
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <devctl.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/procfs.h>
#include <sys/procmgr.h>
#include <sys/resource.h>
#include <sys/wait.h>

#define MIB (1024ull * 1024ull)
#define STACK_THREADS 8
#define STACK_SIZE (512u * 1024u)

static long page_size = 4096;
static char bss_blob[8 * 1024 * 1024];      /* an 8 MiB .bss, touched at start */

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* One "key=0x..." value (pages) from /proc/<pid>/vmstat or /proc/vm/stats, in bytes; -1 if absent. */
static long long read_key(const char *path, const char *key, int in_pages) {
    char buf[4096];
    int fd = open(path, O_RDONLY);
    if (fd == -1) return -1;
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = 0;
    size_t kl = strlen(key);
    for (char *line = buf; line && *line; ) {
        char *next = strchr(line, '\n');
        if (!strncmp(line, key, kl) && line[kl] == '=') {
            long long v = strtoll(line + kl + 1, NULL, 0);
            return in_pages ? v * page_size : v;
        }
        line = next ? next + 1 : NULL;
    }
    return -1;
}

static long long vmstat(pid_t pid, const char *key) {
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/vmstat", (int)pid);
    return read_key(path, key, 1);
}

static long long sys_free(void) { return read_key("/proc/vm/stats", "pages_free", 1); }

static long long private_mem(pid_t pid) {
    struct sigevent ev;
    SIGEV_NONE_INIT(&ev);
    int id = procmgr_value_notify_add(PROCMGR_VALUE_PRIVATE_MEM, pid, 0, &ev);
    if (id == -1 && MsgRegisterEvent(&ev, SYSMGR_COID) == 0) id = procmgr_value_notify_add(PROCMGR_VALUE_PRIVATE_MEM, pid, 0, &ev);
    if (id == -1) return -1;
    long long v = (long long)procmgr_value_current(id);
    procmgr_event_notify_delete(id);
    return v;
}

static void *map_anon(size_t size) {
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, NOFD, 0);
    if (p != MAP_FAILED) memset(p, 1, size);
    return p == MAP_FAILED ? NULL : p;
}

/* A new anonymous shared-memory object of size bytes, mapped and touched. NULL and errno on failure. */
static void *map_shm(size_t size, int *fd_out) {
    int fd = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
    if (fd == -1) return NULL;
    if (ftruncate(fd, (off_t)size) == -1) { int e = errno; close(fd); errno = e; return NULL; }
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) { int e = errno; close(fd); errno = e; return NULL; }
    memset(p, 2, size);
    if (fd_out) *fd_out = fd; else close(fd);
    return p;
}

static const char *outcome(int ok, int err) { return ok ? "succeeded" : strerror(err); }

static void set_limit(int res, rlim_t cur) {
    struct rlimit rl;
    getrlimit(res, &rl);
    rl.rlim_cur = cur;
    if (setrlimit(res, &rl) == -1) printf("RESULT setrlimit_failed: res=%d errno=%s\n", res, strerror(errno));
}

static void *idle_thread(void *arg) { (void)arg; volatile char pad[4096]; pad[0] = 1; (void)pad[0]; pause(); return NULL; }

/* A thread with a stack of the given size; 0 on success, else the error. */
static int start_thread(size_t stack, pthread_t *t) {
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, stack);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    int rc = pthread_create(t, &a, idle_thread, NULL);
    pthread_attr_destroy(&a);
    return rc;
}

static void check_vmstat(void) {
    pid_t me = getpid();
    long long before = vmstat(me, "as_stats.rlimit_data");
    void *p = map_anon(4 * MIB);
    long long after = vmstat(me, "as_stats.rlimit_data");
    printf("RESULT vmstat_keys: prefixed_rlimit_data=%s unprefixed_map_shared=%s\n",
           before >= 0 ? "present" : "absent", read_key("/proc/self/vmstat", "map_shared", 0) >= 0 ? "present" : "absent");
    printf("RESULT vmstat_units: rlimit_data_rise_for_4MiB_bytes=%lld (values are pages x %ld)\n", after - before, page_size);
    if (p) munmap(p, 4 * MIB);
}

/* What a freeze lets through, in a forked child with an 8 MiB .bss and 8 threads of 512 KiB stacks.
 * memgov freezes at PRIVATE_MEM + headroom; the alternative is as_stats.rlimit_data + headroom. */
static void check_freeze(void) {
    pid_t c = fork();
    if (c == 0) {
        memset(bss_blob, 3, sizeof bss_blob);
        pthread_t t;
        int started = 0;
        for (int i = 0; i < STACK_THREADS; ++i) if (start_thread(STACK_SIZE, &t) == 0) started++;
        usleep(20000);
        pid_t me = getpid();
        long long priv = private_mem(me), rd = vmstat(me, "as_stats.rlimit_data"), mp = vmstat(me, "as_stats.map_private");
        printf("RESULT freeze_accounting: threads=%d private_mem=%lld map_private=%lld rlimit_data=%lld gap_private_minus_rlimit_data=%lld\n",
               started, priv, mp, rd, priv - rd);
        set_limit(RLIMIT_DATA, (rlim_t)(priv + (long long)MIB));
        void *a = map_anon(8 * MIB); int ea = errno;
        void *b = a ? map_anon(4 * MIB) : NULL; int eb = errno;
        printf("RESULT freeze_cap_private_plus_1MiB: new_8MiB=%s then_4MiB=%s\n", outcome(a != NULL, ea), a ? outcome(b != NULL, eb) : "skipped");
        if (a) munmap(a, 8 * MIB);
        if (b) munmap(b, 4 * MIB);
        set_limit(RLIMIT_DATA, RLIM_INFINITY);
        rd = vmstat(me, "as_stats.rlimit_data");
        set_limit(RLIMIT_DATA, (rlim_t)(rd + (long long)MIB));
        void *s = map_anon(512 * 1024); int es = errno;
        void *d = map_anon(2 * MIB); int ed = errno;
        printf("RESULT freeze_cap_rlimit_data_plus_1MiB: new_512KiB=%s new_2MiB=%s\n", outcome(s != NULL, es), outcome(d != NULL, ed));
        fflush(stdout);
        _exit(0);
    }
    waitpid(c, NULL, 0);
}

/* Shared memory and thread stacks under RLIMIT_DATA and RLIMIT_AS, each in its own child. */
static void check_shared(void) {
    for (int mode = 0; mode < 3; ++mode) {
        pid_t c = fork();
        if (c == 0) {
            pid_t me = getpid();
            int held_fd = -1;
            unsigned char *held = map_shm(8 * MIB, &held_fd);
            long long rd = vmstat(me, "as_stats.rlimit_data"), ms = vmstat(me, "as_stats.map_size");
            const char *name = mode == 0 ? "data_cap" : mode == 1 ? "as_cap_above" : "as_cap_below";
            if (mode == 0) set_limit(RLIMIT_DATA, (rlim_t)(rd + (long long)MIB));
            else if (mode == 1) set_limit(RLIMIT_AS, (rlim_t)(ms + 4 * (long long)MIB));
            else set_limit(RLIMIT_AS, (rlim_t)(ms - (long long)MIB));
            int writable = 0;
            if (held) { held[0] = 9; held[8 * MIB - 1] = 9; writable = held[0] == 9; }
            void *shm = map_shm(8 * MIB, NULL); int e_shm = errno;
            void *priv = map_anon(8 * MIB); int e_priv = errno;
            pthread_t t;
            int e_thr = start_thread(2 * MIB, &t);
            long long f0 = sys_free();
            int fd = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
            int tr = fd == -1 ? -1 : ftruncate(fd, (off_t)(16 * MIB)); int e_tr = errno;
            long long f1 = sys_free(), ms1 = vmstat(me, "as_stats.map_size");
            printf("RESULT shared_%s: existing_shm_writable=%s new_shm_8MiB=%s new_private_8MiB=%s thread_2MiB_stack=%s "
                   "ftruncate_unmapped_16MiB=%s free_drop=%lld map_size_growth=%lld\n",
                   name, writable ? "yes" : "no", outcome(shm != NULL, e_shm), outcome(priv != NULL, e_priv),
                   e_thr == 0 ? "succeeded" : strerror(e_thr), outcome(tr == 0, e_tr), f0 - f1, ms1 - ms);
            fflush(stdout);
            _exit(0);
        }
        waitpid(c, NULL, 0);
    }
}

static int my_mapinfo(pid_t pid, procfs_mapinfo *maps, int cap) {
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/ctl", (int)pid);
    int fd = open(path, O_RDONLY), num = 0;
    if (fd == -1) return -1;
    int err = devctl(fd, DCMD_PROC_MAPINFO, maps, (size_t)cap * sizeof *maps, &num);
    close(fd);
    return err == EOK ? (num < cap ? num : cap) : -1;
}

static void check_mapinfo(void) {
    static procfs_mapinfo maps[512];
    int fd = -1;
    void *p = map_shm(16 * MIB, &fd);
    struct stat st;
    fstat(fd, &st);
    int n = my_mapinfo(getpid(), maps, 512), found = 0;
    for (int i = 0; i < n; ++i)
        if (maps[i].vaddr == (uintptr_t)p) {
            found = 1;
            printf("RESULT mapinfo_shm_anon: size=%llu map_shared=%s dev_ino_match_fstat=%s mappings=%d\n", (unsigned long long)maps[i].size,
                   (maps[i].flags & MAP_SHARED) ? "yes" : "no", (maps[i].dev == st.st_dev && maps[i].ino == st.st_ino) ? "yes" : "no", n);
        }
    if (!found) printf("RESULT mapinfo_shm_anon: mapping not found among %d\n", n);
    if (p) munmap(p, 16 * MIB);
    close(fd);
}

/* A root "victim" and a governor child that keeps only an allowlist of abilities, then setuid(1000). */
static void check_ability(void) {
    pid_t victim = fork();
    if (victim == 0) { pause(); _exit(0); }
    pid_t g = fork();
    if (g == 0) {
        unsigned keep = PROCMGR_ADN_NONROOT | PROCMGR_AOP_ALLOW | PROCMGR_AOP_LOCK;
        int rc = procmgr_ability(0,
            keep | PROCMGR_AID_RLIMIT_PEER, keep | PROCMGR_AID_RLIMIT, keep | PROCMGR_AID_SIGNAL, keep | PROCMGR_AID_PATHSPACE,
            keep | PROCMGR_AID_XPROCESS_QUERY, keep | PROCMGR_AID_EVENT, keep | PROCMGR_AID_PRIORITY, keep | PROCMGR_AID_PUBLIC_CHANNEL,
            PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AID_EOL);
        int e_ab = errno;
        int gid_rc = setgid(1000), uid_rc = setuid(1000);
        printf("RESULT ability_drop: procmgr_ability=%s setgid=%s setuid=%s uid=%d euid=%d\n", outcome(rc == 0, e_ab),
               outcome(gid_rc == 0, errno), outcome(uid_rc == 0, errno), (int)getuid(), (int)geteuid());
        struct rlimit rl;
        int g1 = prlimit(victim, RLIMIT_DATA, NULL, &rl); int e1 = errno;
        rlim_t old = rl.rlim_cur;
        rl.rlim_cur = 256 * MIB;
        int s1 = prlimit(victim, RLIMIT_DATA, &rl, NULL); int e2 = errno;
        rl.rlim_cur = old;
        int s2 = prlimit(victim, RLIMIT_DATA, &rl, NULL); int e3 = errno;
        struct rlimit as = { 512 * MIB, RLIM_INFINITY };
        int s3 = prlimit(victim, RLIMIT_AS, NULL, &rl) == 0 ? (as.rlim_max = rl.rlim_max, prlimit(victim, RLIMIT_AS, &as, NULL)) : -1; int e4 = errno;
        struct rlimit fm;
        int s4 = prlimit(victim, RLIMIT_FREEMEM, NULL, &fm) == 0 ? prlimit(victim, RLIMIT_FREEMEM, &fm, NULL) : -1; int e5 = errno;
        printf("RESULT ability_prlimit_root_peer: get_data=%s cap_data=%s restore_data=%s cap_as=%s set_freemem=%s\n",
               outcome(g1 == 0, e1), outcome(s1 == 0, e2), outcome(s2 == 0, e3), outcome(s3 == 0, e4), outcome(s4 == 0, e5));
        long long pv = private_mem(victim); int e6 = errno;
        char path[64];
        snprintf(path, sizeof path, "/proc/%d/ctl", (int)victim);
        int fd = open(path, O_RDONLY); int e7 = errno;
        procfs_info info;
        int pi = fd == -1 ? -1 : devctl(fd, DCMD_PROC_INFO, &info, sizeof info, NULL);
        if (fd != -1) close(fd);
        long long vm = vmstat(victim, "as_stats.rlimit_data");
        printf("RESULT ability_observe_root_peer: private_mem=%s proc_ctl_open=%s proc_info=%s vmstat=%s\n",
               outcome(pv >= 0, e6), outcome(fd != -1, e7), pi == EOK ? "succeeded" : fd == -1 ? "skipped" : strerror(pi), vm >= 0 ? "succeeded" : "failed");
        struct sigevent ev;
        SIGEV_NONE_INIT(&ev);
        MsgRegisterEvent(&ev, SYSMGR_COID);
        int ev_id = procmgr_event_notify_add(PROCMGR_EVENT_PROCESS_CREATE, &ev); int e8 = errno;
        int k0 = kill(victim, 0); int e9 = errno;
        pid_t f = fork(); int e10 = errno;
        if (f == 0) _exit(0);
        if (f > 0) waitpid(f, NULL, 0);
        printf("RESULT ability_actions: event_process_create=%s kill_0_root_peer=%s fork=%s\n",
               outcome(ev_id != -1, e8), outcome(k0 == 0, e9), outcome(f >= 0, e10));
        fflush(stdout);
        _exit(0);
    }
    waitpid(g, NULL, 0);
    kill(victim, SIGKILL);
    waitpid(victim, NULL, 0);
}

static void check_malloc(void) {
    int cache = mallopt(MALLOC_ARENA_CACHE_MAXSZ, 0);
    int trim = mallopt(M_TRIM_THRESHOLD, 128 * 1024);
    int mmap_thr = mallopt(M_MMAP_THRESHOLD, 256 * 1024);
    printf("RESULT mallopt_returns: MALLOC_ARENA_CACHE_MAXSZ=%d M_TRIM_THRESHOLD=%d M_MMAP_THRESHOLD=%d\n", cache, trim, mmap_thr);
    pid_t c = fork();     /* a fresh heap */
    if (c == 0) {
        enum { N = 16384, SZ = 1024 };
        static void *blocks[N];
        pid_t me = getpid();
        long long p0 = private_mem(me);
        for (int i = 0; i < N; ++i) { blocks[i] = malloc(SZ); if (blocks[i]) memset(blocks[i], 4, SZ); }
        long long p1 = private_mem(me);
        for (int i = 0; i < N - 1; ++i) free(blocks[i]);
        struct mallinfo mi = mallinfo();
        long long p2 = private_mem(me);
        free(blocks[N - 1]);
        long long p3 = private_mem(me);
        printf("RESULT heap_pinned_tail: allocated=%lld kept_after_freeing_%d_of_%d=%lld fordblks=%zu arena=%zu after_last_free=%lld\n",
               p1 - p0, N - 1, N, p2 - p0, mi.fordblks, mi.arena, p3 - p0);
        fflush(stdout);
        _exit(0);
    }
    waitpid(c, NULL, 0);
}

static void check_discard(void) {
    size_t size = 16 * MIB;
    unsigned char *p = map_anon(size);
    if (!p) { printf("RESULT madv_discard: mmap failed\n"); return; }
    pid_t me = getpid();
    long long p0 = private_mem(me), f0 = sys_free();
    int rc = posix_madvise(p, size, POSIX_MADV_DISCARD_NP);
    long long p1 = private_mem(me), f1 = sys_free();
    printf("RESULT madv_discard: rc=%d private_drop=%lld free_gain=%lld content_after=%d\n", rc, p0 - p1, f1 - f0, p[0]);
    munmap(p, size);
}

static void check_misc(void) {
    errno = 0;
    long rct = sysconf(_SC_RCT_MEM);
    printf("RESULT sc_rct_mem: %ld\n", rct);
    int fd = open("/dev/shmem/mgprobe.a", O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (fd != -1) { (void)!write(fd, "x", 1); close(fd); }
    int rr = rename("/dev/shmem/mgprobe.a", "/dev/shmem/mgprobe.b"); int er = errno;
    printf("RESULT shmem_rename: %s\n", outcome(rr == 0, er));
    unlink("/dev/shmem/mgprobe.a");
    unlink("/dev/shmem/mgprobe.b");
    char buf[16384];
    int vf = open("/proc/vm/stats", O_RDONLY);
    ssize_t n = vf == -1 ? -1 : read(vf, buf, sizeof buf);
    ssize_t again = vf == -1 ? -1 : read(vf, buf, sizeof buf);
    if (vf != -1) close(vf);
    printf("RESULT proc_vm_stats_size: first_read=%zd second_read=%zd\n", n, again);
}

static void check_cost(void) {
    pid_t peer = fork();
    if (peer == 0) { pause(); _exit(0); }
    struct sigevent ev;
    SIGEV_NONE_INIT(&ev);
    MsgRegisterEvent(&ev, SYSMGR_COID);
    int id = procmgr_value_notify_add(PROCMGR_VALUE_FREE_MEM, 0, 0, &ev);
    static procfs_mapinfo maps[512];
    volatile long long sink = 0;
    const int n = 200;
    uint64_t t0 = now_ns();
    for (int i = 0; i < n; ++i) sink += (long long)procmgr_value_current(id);
    uint64_t t1 = now_ns();
    for (int i = 0; i < n; ++i) sink += sys_free();
    uint64_t t2 = now_ns();
    for (int i = 0; i < n; ++i) sink += vmstat(peer, "as_stats.rlimit_data");
    uint64_t t3 = now_ns();
    for (int i = 0; i < n; ++i) sink += my_mapinfo(peer, maps, 512);
    uint64_t t4 = now_ns();
    for (int i = 0; i < n; ++i) {
        char path[64];
        snprintf(path, sizeof path, "/proc/%d/ctl", (int)peer);
        int fd = open(path, O_RDONLY);
        procfs_info info;
        if (fd != -1) { sink += devctl(fd, DCMD_PROC_INFO, &info, sizeof info, NULL); close(fd); }
    }
    uint64_t t5 = now_ns();
    static char page[4096];
    for (int i = 0; i < n; ++i) {
        int fd = open("/dev/shmem/mgprobe.state", O_WRONLY | O_CREAT, 0600);
        if (fd != -1) { sink += pwrite(fd, page, sizeof page, 0); close(fd); }
    }
    uint64_t t6 = now_ns();
    unlink("/dev/shmem/mgprobe.state");
    (void)sink;
    printf("RESULT cost_us: procmgr_value_current=%.2f proc_vm_stats=%.2f proc_pid_vmstat=%.2f mapinfo=%.2f proc_info=%.2f "
           "shmem_open_pwrite4k_close=%.2f\n", (t1 - t0) / 1e3 / n, (t2 - t1) / 1e3 / n, (t3 - t2) / 1e3 / n, (t4 - t3) / 1e3 / n,
           (t5 - t4) / 1e3 / n, (t6 - t5) / 1e3 / n);
    procmgr_event_notify_delete(id);
    kill(peer, SIGKILL);
    waitpid(peer, NULL, 0);
}

int main(int argc, char **argv) {
    page_size = sysconf(_SC_PAGESIZE);
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *only = argc > 1 ? argv[1] : "";
    printf("RESULT identity: pid=%d uid=%d page_size=%ld page_count=%lld\n", (int)getpid(), (int)getuid(), page_size,
           read_key("/proc/vm/stats", "page_count", 1));
    struct { const char *name; void (*fn)(void); } checks[] = {
        { "vmstat", check_vmstat }, { "freeze", check_freeze }, { "shared", check_shared }, { "mapinfo", check_mapinfo },
        { "ability", check_ability }, { "malloc", check_malloc }, { "discard", check_discard }, { "misc", check_misc },
        { "cost", check_cost },
    };
    for (size_t i = 0; i < sizeof checks / sizeof checks[0]; ++i)
        if (!*only || !strcmp(only, checks[i].name)) checks[i].fn();
    printf("RESULT done\n");
    return 0;
}
