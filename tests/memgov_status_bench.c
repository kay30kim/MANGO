/* Diagnostic only. One open descriptor, no stream parsing or SSH in the timed region. */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include "../src/memgov/memgov_api.h"

enum { N = 10000 };
static uint64_t latency[N];

static uint64_t mono_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

static int compare(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

int main(void) {
    int fd = open(MEMGOV_PATH, O_RDONLY);
    if (fd < 0) { perror(MEMGOV_PATH); return 1; }
    memgov_status_t s;
    for (int i = -100; i < N; ++i) {
        uint64_t start = mono_ns();
        int error = devctl(fd, DCMD_MEMGOV_STATUS, &s, sizeof s, NULL);
        uint64_t elapsed = mono_ns() - start;
        if (error || s.version != MEMGOV_API_VERSION) {
            fprintf(stderr, "status failed at %d (error %d)\n", i, error);
            close(fd);
            return 1;
        }
        if (i >= 0) latency[i] = elapsed;
    }
    close(fd);
    qsort(latency, N, sizeof latency[0], compare);
    printf("status n=%d p50_ns=%llu p99_ns=%llu max_ns=%llu lease=%u\n", N,
           (unsigned long long)latency[N/2-1], (unsigned long long)latency[99*N/100-1],
           (unsigned long long)latency[N-1], s.lease_active);
    return 0;
}
