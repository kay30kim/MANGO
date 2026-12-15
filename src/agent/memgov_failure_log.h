/* Bounded, typed incident log evidence. No file reads, commands, raw app text or credentials. */
#pragma once
#include "../common/mg_json.h"
#include <stdint.h>
#include <string.h>
#define MGF_EVENTS 8
typedef struct {
    uint64_t t_ns;
    int64_t pid, want, credited;
    char kind[24], error[24];
} mgf_entry;
typedef struct {
    mgf_entry items[MGF_EVENTS];
    unsigned count, head;
} mgf_log;
static inline int mgf_capture(mgf_log *log, const mj_doc *d, uint64_t t) {
    char type[24], kind[24], error[24];
    mj_str(d, mj_get(d, 0, "type"), type, sizeof type);
    error[0] = 0;
    if (!strcmp(type, "decision")) {
        if (!mj_bool(d, mj_get(d, 0, "rejected"), 0) &&
            !mj_eq(d, mj_get(d, 0, "action"), "terminate")) return 0;
        if (mj_bool(d, mj_get(d, 0, "dry_run"), 0)) return 0;
        mj_str(d, mj_get(d, 0, "action"), kind, sizeof kind);
        mj_str(d, mj_get(d, 0, "error"), error, sizeof error);
        /* Only known fields and fixed event types. Drop arbitrary strings. */
        if (strcmp(kind, "set_proc") && strcmp(kind, "set_tier") && strcmp(kind, "reclaim") &&
            strcmp(kind, "command") && strcmp(kind, "load_rules") && strcmp(kind, "live_plan") &&
            strcmp(kind, "terminate")) return 0;
        for (char *q = error; *q; q++)
            if (!((*q >= 'A' && *q <= 'Z') || (*q >= '0' && *q <= '9') || *q == '_')) { error[0] = 0; break; }
    } else if (!strcmp(type, "event")) {
        mj_str(d, mj_get(d, 0, "kind"), kind, sizeof kind);
        if (strcmp(kind, "grant_denied") && strcmp(kind, "contig_alloc_fail") &&
            strcmp(kind, "reclaim_ack")) return 0;
    } else return 0;
    mgf_entry *e = &log->items[log->head];
    memset(e, 0, sizeof *e);
    e->t_ns = t;
    e->pid = mj_int(d, mj_get(d, 0, "pid"), 0);
    e->want = mj_int(d, mj_get(d, 0, "want"), -1);
    if (e->want < 0) e->want = mj_int(d, mj_get(d, 0, "asked"), -1);
    e->credited = mj_int(d, mj_get(d, 0, "credited"), -1);
    snprintf(e->kind, sizeof e->kind, "%s", kind);
    snprintf(e->error, sizeof e->error, "%s", error);
    log->head = (log->head + 1) % MGF_EVENTS;
    if (log->count < MGF_EVENTS) log->count++;
    return 1;
}
static inline void mgf_json(const mgf_log *log, mw_buf *w) {
    mw(w, "[");
    for (unsigned k = 0; k < log->count; ++k) {
        const mgf_entry *e = &log->items[(log->head + MGF_EVENTS - log->count + k) % MGF_EVENTS];
        mw(w, "%s{\"t_ns\":%llu,\"kind\":", k ? "," : "", (unsigned long long)e->t_ns);
        mw_str(w, e->kind);
        mw(w, ",\"pid\":%lld,\"wanted_bytes\":%lld,\"credited_bytes\":%lld,\"error\":",
            (long long)e->pid, (long long)e->want, (long long)e->credited);
        mw_str(w, e->error);
        mw(w, "}");
    }
    mw(w, "]");
}
