#include "studio.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <map>
#include <thread>

#include "commands.hpp"
#include "ml_advisor.hpp"
#include "report.hpp"
#include "solver.hpp"

namespace mg {

using namespace std::chrono;
using sys::Clock;

const char *const STUDIO_VERSION_STR = STUDIO_VERSION;

static double elapsed_s(Clock::time_point t) { return duration<double>(Clock::now() - t).count(); }
static void sleep_s(double s) { std::this_thread::sleep_for(duration<double>(s)); }
static Value strings(const std::vector<std::string> &v) {
    Array a;
    for (auto &s : v) a.push_back(s);
    return Value(a);
}
static Value opt_str(const std::optional<std::string> &s) { return s ? Value(*s) : Value(); }

// Do not forward a provider key through the host SSH link.
static std::vector<std::string> secret_env = {"OPENAI_API_KEY"};

// ---------------------------------------------------------------- arguments

[[noreturn]] void usage() {
    std::cerr << "SSH options: --identity <path> --known-hosts <path>\n"
                 "Transport: ssh to --host, or --local when mango-host runs on the target itself.\n"
                 "API: --http <addr> (default 127.0.0.1:7340). Any other address needs MANGO_TOKEN or --token-file.\n";
    std::cerr << "usage:\n"
                 "  mango-host live --host <ip> [--user root] [--port 22] [--target-profile qemu|bare-metal] [--ctl <path>] [--record <name>] [--sessions <dir>]\n"
                 "                     [--no-optimizer] [--dry-run] [--interval <s>] [--reserve-mib <n>]\n"
                 "                     [--solver-deadline-ms <n>] [--retry-s <s>] [--http <addr>] [--duration <s>] [--local] [--token-file <path>]\n"
                 "  mango-host battery --host <ip> [--only a,b] [--modes managed,baseline] [--repeat 1..100] [--seconds <s>] [--battery <file>]\n"
                 "  mango-host replay <session> [--speed <x>] [--optimizer] [--http <addr>]\n"
                 "  mango-host optimize <session> [--every <s>]\n"
                 "  mango-host bench [--json]\n"
                 "  mango-host forecast-bench <session>... [--json]\n"
                 "  mango-host plms <memgov.conf> [--session <dir>]\n"
                 "  mango-host report <session>... [--json]\n"
                 "  mango-host sdv-report <run>... [--json]\n"
                 "  mango-host verify <scenario-session>... [--json]\n"
                 "  mango-host verify-evidence <campaign.zip|dir>\n"
                 "  mango-host capacity <sweep-dir>... [--scenario ram-contract] [--reference static] [--target adaptive] [--json]\n"
                 ;
    std::exit(2);
}

template <class T> static T parse_or_usage(const std::string &s);
template <> double parse_or_usage<double>(const std::string &s) {
    auto v = parse_f64(s);
    if (!v) usage();
    return *v;
}
template <> uint64_t parse_or_usage<uint64_t>(const std::string &s) {
    auto v = parse_u64(s);
    if (!v) usage();
    return *v;
}

Args parse_args_from(const std::vector<std::string> &raw) {
    Args a;
    a.cmd = raw.size() > 1 ? raw[1] : "";
    a.host = sys::getenv_str("MEMGOV_HOST");
    auto tp = sys::getenv_str("MEMGOV_TARGET_PROFILE");
    if (tp && !tp->empty()) a.target_profile = tp;
    a.raw = raw;
    static const char *own_args[] = {"report", "verify", "capacity", "forecast-bench", "sdv-report", "verify-evidence"};
    for (auto c : own_args)
        if (a.cmd == c) return a;  // these take several paths and flags; they read `raw`
    bool explicit_optimizer = false;
    for (size_t i = 2; i < raw.size(); i++) {
        const std::string &k = raw[i];
        auto val = [&]() -> std::string {
            if (++i >= raw.size()) usage();
            return raw[i];
        };
        if (k == "--host") a.host = val();
        else if (k == "--user") a.user = val();
        else if (k == "--port") {
            uint64_t p = parse_or_usage<uint64_t>(val());
            if (p > 65535) usage();
            a.port = (uint16_t)p;
        } else if (k == "--target-profile") a.target_profile = val();
        else if (k == "--identity") a.identity = val();
        else if (k == "--known-hosts") a.known_hosts = val();
        else if (k == "--ctl") a.ctl = val();
        else if (k == "--record") a.record = val();
        else if (k == "--sessions") a.sessions = val();
        else if (k == "--no-optimizer") a.optimizer = false;
        else if (k == "--optimizer") explicit_optimizer = true;
        else if (k == "--dry-run") a.dry_run = true;
        else if (k == "--interval") a.interval_s = parse_or_usage<double>(val());
        else if (k == "--reserve-mib") a.reserve_mib = parse_or_usage<double>(val());
        else if (k == "--http") a.http = val();
        else if (k == "--duration") a.duration_s = parse_or_usage<double>(val());
        else if (k == "--local") a.local = true;
        else if (k == "--token-file") {
            std::string text;
            if (!sys::read_file(sys::fs::u8path(val()), text)) usage();
            a.token = trim(text);
        }
        else if (k == "--speed") a.speed = parse_or_usage<double>(val());
        else if (k == "--every") a.every_s = parse_or_usage<double>(val());
        else if (k == "--session") a.session = val();
        else if (k == "--solver-deadline-ms") a.solver_deadline_ms = parse_or_usage<uint64_t>(val());
        else if (k == "--retry-s") a.retry_s = parse_or_usage<double>(val());
        else if (k == "--battery") a.battery = val();
        else if (k == "--only") {
            a.only.clear();
            for (auto &s : split(val(), ','))
                if (!trim(s).empty()) a.only.push_back(trim(s));
        } else if (k == "--modes") {
            std::vector<std::string> m;
            for (auto &s : split(val(), ',')) m.push_back(trim(s));
            a.modes = m;
        } else if (k == "--repeat" && a.cmd == "battery") {
            auto n = parse_u64(val());
            if (!n || *n < 1 || *n > 100) usage();
            a.repeats = (size_t)*n;
        } else if (k == "--json") a.json = true;
        else if (k == "--seconds") {
            auto s = parse_f64(val());
            if (!s || !std::isfinite(*s) || *s < 1.0) usage();
            a.seconds = *s;
        } else if (!starts_with(k, "--") && !a.pos) a.pos = k;
        else usage();
    }
    if (a.cmd == "replay") a.optimizer = explicit_optimizer;
    if (!a.token) {
        auto t = sys::getenv_str("MANGO_TOKEN");
        if (t && !trim(*t).empty()) a.token = trim(*t);
    }
    return a;
}

// ---------------------------------------------------------------- shared state

void Shared::ingest(const std::string &line) {
    auto v = Value::parse(line);
    if (!v || !v->is_object()) return;
    if ((*v)["type"] == "sample") {
        std::lock_guard<std::mutex> g(latest_m);
        latest_sample_at = Clock::now();
    }
    {
        std::lock_guard<std::mutex> g(store_m);
        store.push(line, *v);
    }
    bool failed = false;
    {
        std::lock_guard<std::mutex> g(recorder_m);
        if (recorder && !recorder->write(line, *v)) failed = true;
    }
    if (failed) {
        std::lock_guard<std::mutex> g(store_m);
        store.status.last_error = "recording failed: cannot write the session files";
    }
}

void Shared::host_record(const Value &v) { ingest(v.dump()); }

uint64_t Shared::t_ns() {
    std::lock_guard<std::mutex> g(store_m);
    return store.latest_t_ns();
}

Status Shared::send_line(const std::string &line, bool quiet) {
    Status sent = ok_status();
    {
        std::lock_guard<std::mutex> g(cmd_m);
        if (!cmd) sent = Status::err("no live link (replay mode or disconnected)");
        else if (!cmd->send(line)) sent = Status::err("link closed");
    }
    if (!quiet)
        host_record(obj({{"type", "command"}, {"t_ns", (unsigned long long)t_ns()}, {"line", line}, {"sent", (bool)sent},
                         {"error", sent ? Value() : Value(sent.error())}}));
    return sent;
}

bool Shared::studio_hung() {
    std::lock_guard<std::mutex> g(faults.m);
    return faults.studio_hang_until && Clock::now() < *faults.studio_hang_until;
}

Value Shared::dashboard_status() {
    std::lock_guard<std::mutex> lock(job_m);
    Value out = job;
    out["active"] = job_active;
    out["stopping"] = cancel_job.load() && job_active;
    out["can_run"] = args && args->cmd == "live" && host.has_value() && !args->record && !args->duration_s;
    out["command"] = args ? args->cmd : "";
    return out;
}

Value Shared::control_json() {
    Value ladder, last;
    {
        std::lock_guard<std::mutex> g(ctl_m);
        ladder = ctl.ladder.to_json(elapsed_s(ctl.started));
        last = ctl.last;
    }
    Value hang;
    {
        std::lock_guard<std::mutex> g(faults.m);
        if (faults.studio_hang_until) {
            double s = duration<double>(*faults.studio_hang_until - Clock::now()).count();
            if (s > 0.0) hang = Value(std::round(s * 10.0) / 10.0);
        }
    }
    return obj({{"ladder", ladder},
                {"faults", obj({{"solver_hang", faults.solver_hang.load()}, {"solver_error", faults.solver_error.load()}, {"studio_hang_s", hang}})},
                {"planning", optimizer_on.load()}, {"dry_run", dry_run.load()}, {"scenario_running", scenario_running.load()},
                {"dashboard", dashboard_status()}, {"solver_engine", SOLVER_ENGINE}, {"last", last}});
}

std::shared_ptr<Shared> new_shared(StoreStatus status, std::shared_ptr<const Args> a, Value battery) {
    auto s = std::make_shared<Shared>(std::move(status));
    s->ctl.ladder = Ladder(Level::Solver, a->retry_s);
    s->ctl.started = s->ctl.last_progress = Clock::now();
    s->optimizer_on = a->optimizer;
    s->dry_run = a->dry_run;
    s->host = a->host;
    s->battery = std::move(battery);
    s->args = std::move(a);
    return s;
}

std::optional<std::string> git_commit() {
    auto r = sys::run({"git", "rev-parse", "HEAD"});
    if (!r.started || r.code != 0) return std::nullopt;
    return trim(r.out);
}

std::vector<std::string> ssh_command(const Args &a, const std::string &user, const std::string &host, const std::string &remote) {
    // mango-host on the target itself: run the command here, no network hop.
    if (a.local) return {"sh", "-c", remote};
    std::vector<std::string> c{"ssh"};
    auto cfg = sys::getenv_str("MEMGOV_SSH_CONFIG");
    if (cfg && !cfg->empty()) {
        c.push_back("-F");
        c.push_back(*cfg);
    }
    for (const char *x : {"-T", "-o", "BatchMode=yes", "-o", "ConnectTimeout=5", "-o", "ServerAliveInterval=5", "-o", "ServerAliveCountMax=3", "-o",
                          "MACs=hmac-sha2-512", "-o", "LogLevel=ERROR"})
        c.push_back(x);
    if (a.identity) c.insert(c.end(), {"-i", *a.identity, "-o", "IdentitiesOnly=yes"});
    if (a.known_hosts)
        c.insert(c.end(), {"-o", "UserKnownHostsFile=\"" + replace_all(*a.known_hosts, "\\", "/") + "\"", "-o", "StrictHostKeyChecking=yes"});
    if (a.port != 22) c.insert(c.end(), {"-p", std::to_string(a.port)});
    c.push_back(user + "@" + host);
    c.push_back(remote);
    return c;
}

static sys::SpawnOptions ssh_options(sys::Stdio in) {
    sys::SpawnOptions o;
    o.in = in;
    o.out = sys::Stdio::Piped;
    o.err = sys::Stdio::Piped;
    o.env_remove = secret_env;
    return o;
}

static std::string exit_text(int code) {
#ifdef _WIN32
    return sfmt("exit code: %d", code);
#else
    return sfmt("exit status: %d", code);
#endif
}

Result<std::string> ssh_run(const Args &a, const std::string &user, const std::string &host, const std::string &remote, double timeout_s) {
    using R = Result<std::string>;
    std::string error;
    auto child = sys::Child::spawn(ssh_command(a, user, host, remote), ssh_options(sys::Stdio::Null), &error);
    if (!child) return R::err("cannot start ssh: " + error);
    auto out = std::make_shared<std::string>(), err = std::make_shared<std::string>();
    std::shared_ptr<sys::Pipe> po = child->take_stdout(), pe = child->take_stderr();
    std::thread t_out([po, out] {
        char buf[8192];
        size_t n;
        while ((n = po->read(buf, sizeof buf)) > 0) out->append(buf, n);
    });
    std::thread t_err([pe, err] {
        char buf[8192];
        size_t n;
        while ((n = pe->read(buf, sizeof buf)) > 0) err->append(buf, n);
    });
    auto t0 = Clock::now();
    std::optional<int> status;
    while (!(status = child->try_wait())) {
        if (elapsed_s(t0) > timeout_s) {
            child->kill();
            child->wait();
            t_out.join();
            t_err.join();
            return R::err(sfmt("ssh %s@%s timed out after %llu s: %s", user.c_str(), host.c_str(), (unsigned long long)timeout_s, remote.c_str()));
        }
        sleep_s(0.05);
    }
    t_out.join();
    t_err.join();
    std::string output = *out + *err;
    if (*status == 0) return output;
    return R::err("ssh " + user + "@" + host + ": " + exit_text(*status) + ": " + trim(output));
}

Settings settings(const Args &a, const Observation &obs) { return Settings{30, obs.reserve(a.reserve_mib * MIB)}; }

const char *lease_holder(const Args &) { return "studio"; }

// ---------------------------------------------------------------- the link to memgov

// Keeps the SSH link up: reads NDJSON from mangoctl, writes commands to it, reconnects. After a
// reconnect it asks for the last 256 records and drops the ones it already has, so a restarted
// memgov's start event (with mango-guard's note) is never missed.
static void link_loop(std::shared_ptr<Shared> shared, std::string host) {
    auto a = shared->args;
    bool first = true;
    while (!shared->stop) {
        std::string remote = a->ctl + " stream " + (first ? "0" : "256") + " --commands";
        first = false;
        std::string error;
        auto child = sys::Child::spawn(ssh_command(*a, a->user, host, remote), ssh_options(sys::Stdio::Piped), &error);
        if (!child) {
            {
                std::lock_guard<std::mutex> g(shared->store_m);
                shared->store.status.last_error = "cannot start ssh: " + error;
            }
            sleep_s(3);
            continue;
        }
        auto q = std::make_shared<sys::LineQueue>();
        std::shared_ptr<sys::Pipe> in = child->take_stdin();
        std::thread([q, in] {
            std::string line;
            while (q->recv(line))
                if (!in->write_all(line + "\n")) break;
            q->close_consumer();
        }).detach();
        auto out = std::make_shared<sys::LineReader>(child->take_stdout());
        auto err = std::make_shared<sys::LineReader>(child->take_stderr());
        std::thread([shared, err] {
            std::string line;
            while (err->next(line))
                if (!trim(line).empty()) {
                    std::lock_guard<std::mutex> g(shared->store_m);
                    shared->store.status.last_error = line;
                }
        }).detach();
        {
            std::lock_guard<std::mutex> g(shared->child_m);
            shared->child = std::move(child);
        }
        {
            std::lock_guard<std::mutex> g(shared->cmd_m);
            shared->cmd = q;
        }
        {
            std::lock_guard<std::mutex> g(shared->store_m);
            shared->store.status.connected = true;
        }
        std::string line;
        while (out->next(line)) {
            if (auto v = Value::parse(line)) {
                if ((*v)["type"] == "hello") {
                    int64_t pid = (*v)["memgov_pid"].i64_or(0);
                    if (shared->link_pid.exchange(pid) != pid) shared->link_seq = 0;  // another memgov: take its whole backlog
                } else if (auto seq = (*v)["seq"].as_u64(); seq && v->get("seq")) {
                    if (*seq <= shared->link_seq) continue;  // already seen before the reconnect
                    shared->link_seq = *seq;
                }
            }
            shared->ingest(line);
        }
        {
            std::lock_guard<std::mutex> g(shared->store_m);
            shared->store.status.connected = false;
        }
        {
            std::lock_guard<std::mutex> g(shared->cmd_m);
            if (shared->cmd) shared->cmd->close();
            shared->cmd.reset();
        }
        {
            std::unique_ptr<sys::Child> c;
            {
                std::lock_guard<std::mutex> g(shared->child_m);
                c = std::move(shared->child);
            }
            if (c) {
                c->kill();
                c->wait();
            }
        }
        shared->host_record(obj({{"type", "link"}, {"t_ns", (unsigned long long)shared->t_ns()}, {"state", "down"}}));
        // What happened on the target? mango-guard keeps a status line in RAM.
        if (auto r = ssh_run(*a, "root", host, "cat /dev/shmem/mango-guard.status 2>/dev/null", 6)) {
            for (auto &l : split(r.value(), '\n')) {
                std::string ln = l;
                if (!ln.empty() && ln.back() == '\r') ln.pop_back();
                if (starts_with(ln, "{\"type\":\"guard\"")) {
                    shared->ingest(ln);
                    break;
                }
            }
        }
        if (!shared->stop) sleep_s(2);
    }
}

// ---------------------------------------------------------------- planning

static Result<Outcome> run_solver(const std::shared_ptr<Shared> &shared, const Observation &obs) {
    bool hang = shared->faults.solver_hang, error = shared->faults.solver_error;
    auto deadline = milliseconds(shared->args->solver_deadline_ms);
    double reserve = settings(*shared->args, obs).reserve_bytes;
    std::shared_ptr<Shared> faults = shared;
    return run_with_deadline<Outcome>(deadline, [obs, hang, error, reserve, faults]() -> Result<Outcome> {
        if (hang) {
            // injected fault: the solver does not answer while the fault stands (at most 30 s);
            // clearing it ends the hung call, as a solver that recovers would
            auto t0 = Clock::now();
            while (faults->faults.solver_hang && elapsed_s(t0) < 30.0) sleep_s(0.1);
        }
        if (error) return Result<Outcome>::err("injected fault: solver error");
        Settings s{30, reserve};
        auto t = Clock::now();
        Outcome grid = optimize(obs, s);
        uint64_t grid_us = (uint64_t)duration_cast<microseconds>(Clock::now() - t).count();
        auto out = solve(obs, s, SolverConfig{}, &grid.best);
        if (!out) return out;
        if (auto safety = validate(obs, out.value().models, out.value().best); !safety) return Result<Outcome>::err(safety.error());
        out.value().stats["grid"] = obj({{"best", grid.best.to_json()}, {"predicted", grid.best_result.to_json()},
                                         {"candidates", (unsigned long long)grid.candidates}, {"elapsed_us", (unsigned long long)grid_us}});
        return out;
    });
}

static void control_event(Shared &shared, const char *event, Level from, Level to, const std::string &reason) {
    shared.host_record(obj({{"type", "control"}, {"t_ns", (unsigned long long)shared.t_ns()}, {"event", event}, {"from", level_name(from)},
                            {"to", level_name(to)}, {"level", level_name(to)}, {"label", level_label(to)}, {"reason", reason}}));
}

bool same_policy_basis(const Value &before, const Value &after, const std::vector<Proposal> &props) {
    auto a = before["governor_start_ns"].u64_or(0), b = after["governor_start_ns"].u64_or(0);
    auto ta = before["t_ns"].u64_or(0), tb = after["t_ns"].u64_or(0);
    if (!a || a != b || !ta || tb < ta || tb - ta >= 2000000000ull) return false;
    if (before["tiers"] != after["tiers"] || after["level"] == "critical") return false;
    auto find_proc = [](const Value &sample, int64_t pid) -> const Value * {
        auto ps = sample["procs"].as_array();
        if (ps) for (auto &p : *ps) if (p["pid"].as_i64() == std::optional<int64_t>(pid)) return &p;
        return nullptr;
    };
    for (auto &proposal : props) {
        if (!starts_with(proposal.target, "pid:")) continue;
        auto pid = parse_i64(proposal.target.substr(4));
        if (!pid) return false;
        auto p = find_proc(before, *pid), q = find_proc(after, *pid);
        if (!p || !q || !(*p)["start_ns"].u64_or(0)) return false;
        for (auto field : {"start_ns", "class", "protected", "cap", "cap_reason"})
            if ((*p)[field] != (*q)[field]) return false;
        if ((*q)["protected"] != 0 || ((*q)["class"] != "normal" && (*q)["class"] != "background")) return false;
    }
    return true;
}

std::optional<Value> cycle(const std::shared_ptr<Shared> &shared, Guards &guards, Clock::time_point started) {
    std::vector<Value> samples;
    std::optional<Value> start;
    {
        std::lock_guard<std::mutex> g(shared->store_m);
        samples.assign(shared->store.samples.begin(), shared->store.samples.end());
        start = shared->store.start_event;
    }
    if (samples.size() < 6) return std::nullopt;  // need a few seconds of history
    std::vector<const Value *> refs;
    for (auto &s : samples) refs.push_back(&s);
    auto obs_opt = observe(refs, start ? &*start : nullptr, 60.0);
    if (!obs_opt) return std::nullopt;
    const Observation &obs = *obs_opt;
    const Args &a = *shared->args;
    bool live = a.cmd == "live" || a.cmd == "battery";
    bool dry = shared->dry_run || !live;
    double now_s = elapsed_s(started);
    auto t0 = Clock::now();

    // Run the active level first, so a timed-out recovery probe above never delays detecting a
    // failure at the active rung (for example solver-hang during a fallback drill).
    std::optional<Outcome> outcome;
    bool active_fell = false;
    while (!outcome) {
        Level active;
        {
            std::lock_guard<std::mutex> g(shared->ctl_m);
            active = shared->ctl.ladder.active;
        }
        Result<Outcome> r = Result<Outcome>::err("");
        if (active == Level::Solver) r = run_solver(shared, obs);
        else break;
        if (r) outcome = std::move(r.value());
        else {
            active_fell = true;
            std::pair<Level, Level> ft;
            {
                std::lock_guard<std::mutex> g(shared->ctl_m);
                ft = shared->ctl.ladder.fail(now_s, r.error());
            }
            control_event(*shared, "fallback", ft.first, ft.second, r.error());
            if (ft.second == Level::Rules && live && !dry)
                shared->send_line(sfmt("lease 0 holder=%s mode=%s", lease_holder(a), level_name(ft.first)), false);
        }
    }
    // Probe the level above when due, provided the active level did not just fall back.
    if (!active_fell) {
        std::optional<Level> probe;
        {
            std::lock_guard<std::mutex> g(shared->ctl_m);
            probe = shared->ctl.ladder.probe_due(now_s);
        }
        if (probe) {
            Level up = *probe;
            auto r = run_solver(shared, obs);
            if (r) {
                std::pair<Level, Level> ft;
                {
                    std::lock_guard<std::mutex> g(shared->ctl_m);
                    ft = shared->ctl.ladder.recover(now_s, up);
                }
                control_event(*shared, "recovered", ft.first, ft.second, std::string(level_label(up)) + " answered again");
                outcome = std::move(r.value());
            } else {
                {
                    std::lock_guard<std::mutex> g(shared->ctl_m);
                    shared->ctl.ladder.probe_failed(now_s, r.error());
                }
                shared->host_record(obj({{"type", "control"}, {"t_ns", (unsigned long long)shared->t_ns()}, {"event", "probe_failed"},
                                         {"level", level_name(up)}, {"reason", r.error()}}));
            }
        }
    }
    Level level;
    uint64_t elapsed_us = (uint64_t)duration_cast<microseconds>(Clock::now() - t0).count();
    {
        std::lock_guard<std::mutex> g(shared->ctl_m);
        level = shared->ctl.ladder.active;
        shared->ctl.last_progress = Clock::now();
        Value solve_ms;
        if (outcome) {
            auto x = outcome->stats["solve_ms"].as_f64();
            if (!x) x = outcome->stats["milp"]["solve_ms"].as_f64();
            if (x) solve_ms = Value(*x);
        }
        shared->ctl.last = obj({{"level", level_name(level)}, {"elapsed_us", (unsigned long long)elapsed_us},
                                {"planner", outcome ? Value(outcome->planner) : Value()}, {"solve_ms", solve_ms}});
    }
    if (!outcome) {
        shared->host_record(obj({{"type", "control"}, {"t_ns", (unsigned long long)obs.t_ns}, {"event", "status"}, {"level", level_name(level)},
                                 {"label", level_label(level)}}));
        return std::nullopt;
    }
    const Outcome &out = *outcome;
    // Serialize sends with Planning off, so its lease release follows all earlier planner
    // commands and no in-flight solve can install a new cap afterward.
    std::lock_guard<std::mutex> action(shared->planning_action);
    if (live && !shared->optimizer_on) return std::nullopt;
    std::vector<Proposal> props = proposals(obs, out);
    if (live && !dry && !props.empty()) {
        // Never act on an old governor or a reused PID, and do not race local ownership changes.
        std::optional<Value> recent;
        bool fresh;
        {
            std::lock_guard<std::mutex> g(shared->latest_m);
            fresh = shared->latest_sample_at && Clock::now() - *shared->latest_sample_at < seconds(2);
        }
        {
            std::lock_guard<std::mutex> g(shared->store_m);
            if (!shared->store.samples.empty()) recent = shared->store.samples.back();
        }
        if (!fresh || !recent || !same_policy_basis(samples.back(), *recent, props)) {
            shared->host_record(obj({{"type", "control"}, {"event", "stale_plan"}, {"t_ns", (unsigned long long)obs.t_ns},
                                      {"reason", "policy basis changed or telemetry stale"}}));
            return std::nullopt;
        }
    }
    auto verdicts = guards.check(obs, props, now_s);
    Array listed;
    for (size_t i = 0; i < props.size() && i < verdicts.size(); i++) {
        const Proposal &p = props[i];
        std::string verdict;
        if (verdicts[i].send && dry) verdict = "dry-run: not sent";
        else if (verdicts[i].send) {
            auto r = shared->send_command(p.command + " source=solver reason=" + p.reason);
            verdict = r ? "sent" : "not sent: " + r.error();
        } else verdict = "rejected by host guard: " + verdicts[i].reason;
        listed.push_back(obj({{"target", p.target}, {"command", p.command}, {"reason", p.reason}, {"verdict", verdict}}));
    }
    Settings s = settings(a, obs);
    Array ms;
    for (auto &m : out.models) ms.push_back(m.to_json());
    Value rec = obj({{"type", "optimizer"}, {"t_ns", (unsigned long long)obs.t_ns}, {"level", level_name(level)}, {"planner", out.planner},
                     {"elapsed_us", (unsigned long long)elapsed_us}, {"candidates", (unsigned long long)out.candidates}, {"horizon_s", s.horizon_s},
                     {"reserve", (unsigned long long)s.reserve_bytes}, {"current", out.current.to_json()}, {"best", out.best.to_json()},
                     {"predicted", obj({{"current", out.current_result.to_json()}, {"best", out.best_result.to_json()}})}, {"stats", out.stats},
                     {"models", Value(ms)}, {"proposals", Value(listed)}, {"dry_run", dry}});
    shared->host_record(rec);
    return rec;
}

void reset_ladder(Shared &shared) {
    std::lock_guard<std::mutex> g(shared.ctl_m);
    shared.ctl.ladder = Ladder(shared.ctl.ladder.top, shared.args->retry_s);
}

Result<std::string> apply_fault(Shared &shared, const std::string &spec) {
    using R = Result<std::string>;
    auto words = split_ws(spec);
    std::string kind = words.empty() ? "" : words[0];
    R r = R::err("");
    if (kind == "solver-hang") {
        shared.faults.solver_hang = true;
        r = R(std::string("the solver stops answering"));
    } else if (kind == "solver-error") {
        shared.faults.solver_error = true;
        r = R(std::string("the solver returns an error"));
    } else if (kind == "studio-hang") {
        std::optional<double> v = words.size() > 1 ? parse_f64(words[1]) : std::nullopt;
        double s = std::clamp(v.value_or(10.0), 1.0, 120.0);
        {
            std::lock_guard<std::mutex> g(shared.faults.m);
            shared.faults.studio_hang_until = Clock::now() + duration_cast<Clock::duration>(duration<double>(s));
        }
        r = R("controller and lease heartbeat stopped for " + fmt_display(s) + " s (simulated studio hang)");
    } else if (kind == "memgov-hang" || kind == "memgov-kill") {
        bool hang = kind == "memgov-hang";
        auto sent = shared.send_command(hang ? "fault hang-memgov" : "fault kill-memgov");
        r = sent ? R(std::string(hang ? "SIGSTOP to the MANGO manager; mango-guard should recover" : "SIGKILL to the MANGO manager; mango-guard should recover"))
                 : R::err(sent.error());
    } else if (kind == "clear") {
        shared.faults.solver_hang = false;
        shared.faults.solver_error = false;
        {
            std::lock_guard<std::mutex> g(shared.faults.m);
            shared.faults.studio_hang_until.reset();
        }
        r = R(std::string("faults cleared; levels come back at their next probe"));
    } else r = R::err("unknown fault \"" + spec + "\"");
    shared.host_record(obj({{"type", "fault"}, {"t_ns", (unsigned long long)shared.t_ns()}, {"fault", spec}, {"ok", (bool)r},
                            {"result", r ? r.value() : r.error()}}));
    return r;
}

// ---------------------------------------------------------------- commands

// The API listens on loopback without a token. Any other address needs one: the API can change the
// limits of every process on the target.
static std::thread start_ui(const std::shared_ptr<Shared> &shared, const std::string &addr) {
    if (!http::is_loopback(addr) && !shared->args->token) {
        std::cerr << "mango-host: --http " << addr << " is not a loopback address; set MANGO_TOKEN or --token-file so that the API requires a token\n";
        std::exit(2);
    }
    std::string error;
    auto listener = http::bind(addr, &error);
    if (!listener) {
        // Recording and planning keep working without the API.
        std::cerr << "mango-host: cannot serve the API on " << addr << " or the next 49 ports: " << error << "\n";
        return std::thread([] {
            while (true) sleep_s(3600);
        });
    }
    std::string bound = listener->local_addr();
    std::thread t(http::serve, std::shared_ptr<sys::Listener>(std::move(listener)), shared);
    std::cout << "mango-host: API at http://" << bound << "/" << (shared->args->token ? " (token required)" : "") << "\n" << std::flush;
    return t;
}

static void spawn_controller(const std::shared_ptr<Shared> &shared) {
    std::thread([s = shared] {
        Guards guards;
        Clock::time_point started;
        {
            std::lock_guard<std::mutex> g(s->ctl_m);
            started = s->ctl.started;
        }
        while (!s->stop) {
            sleep_s(std::max(s->args->interval_s, 1.0));
            while (s->studio_hung()) sleep_s(0.1);  // simulated hang: no planning, no heartbeat
            if (s->optimizer_on) cycle(s, guards, started);
        }
    }).detach();
    if (shared->args->cmd == "replay") return;
    std::thread([s = shared] {
        while (!s->stop) {
            sleep_s(1);
            if (s->studio_hung() || s->dry_run || !s->optimizer_on) continue;
            bool holds, fresh;
            const char *mode;
            {
                std::lock_guard<std::mutex> g(s->ctl_m);
                holds = s->ctl.ladder.holds_lease();
                mode = level_name(s->ctl.ladder.active);
                fresh = elapsed_s(s->ctl.last_progress) < s->args->interval_s * 3.0 + 5.0;
            }
            std::lock_guard<std::mutex> action(s->planning_action);
            if (holds && fresh && s->optimizer_on) s->send_line(sfmt("lease 3000 holder=%s mode=%s", lease_holder(*s->args), mode), true);
        }
    }).detach();
}

static void finish(Shared &shared, const Value &extra) {
    shared.stop = true;
    {
        std::unique_ptr<sys::Child> c;
        {
            std::lock_guard<std::mutex> g(shared.child_m);
            c = std::move(shared.child);
        }
        if (c) {
            c->kill();
            c->wait();
        }
    }
    std::lock_guard<std::mutex> g(shared.recorder_m);
    if (shared.recorder) {
        if (shared.recorder->finish(extra)) std::cout << "mango-host: session saved in " << sys::path_str(shared.recorder->dir) << "\n" << std::flush;
        else std::cerr << "mango-host: could not finish the session\n";
    }
}

static Value load_battery(const Args &a) {
    auto b = scenario::load(a.battery);
    if (!b) {
        std::cerr << "mango-host: " << b.error() << "\n";
        std::exit(2);
    }
    return b.value();
}

static std::pair<std::shared_ptr<Shared>, std::string> start_live(std::shared_ptr<const Args> a) {
    if (!a->host && !a->local) {
        std::cerr << "mango-host: --host is required (or set MEMGOV_HOST), or use --local on the target itself\n";
        std::exit(2);
    }
    std::string host = a->local ? "local" : *a->host;
    std::string target = a->local ? "local" : a->user + "@" + host + ":" + std::to_string(a->port);
    StoreStatus status;
    status.mode = "live";
    status.target = target;
    status.optimizer = a->optimizer;
    status.dry_run = a->dry_run;
    auto shared = new_shared(status, a, load_battery(*a));
    if (a->record) {
        Value meta = obj({{"tool", "mango-host"}, {"version", STUDIO_VERSION_STR}, {"mode", "live"}, {"target", target}, {"mangoctl", a->ctl},
                          {"created_utc", utc_stamp(sys::now_unix())}, {"args", strings(a->raw)}, {"git_commit", opt_str(git_commit())},
                          {"target_profile", opt_str(a->target_profile)},
                          {"planning", obj({{"enabled", a->optimizer}, {"interval_s", a->interval_s}, {"horizon_s", 30}, {"reserve_mib", a->reserve_mib},
                                            {"dry_run", a->dry_run}, {"solver", SOLVER_ENGINE}})}});
        std::string error;
        auto r = Recorder::create(sys::fs::u8path(a->sessions), *a->record, meta, &error);
        if (!r) {
            std::cerr << "mango-host: cannot create the session: " << error << "\n";
            std::exit(1);
        }
        std::cout << "mango-host: recording to " << sys::path_str(r->dir) << "\n" << std::flush;
        {
            std::lock_guard<std::mutex> g(shared->store_m);
            shared->store.status.recording = sys::path_str(r->dir);
        }
        std::lock_guard<std::mutex> g(shared->recorder_m);
        shared->recorder = std::move(r);
    }
    std::thread(link_loop, shared, host).detach();
    spawn_controller(shared);
    return {shared, host};
}

static int live(std::shared_ptr<const Args> a) {
    auto [shared, host] = start_live(a);
    (void)host;
    std::thread ui = start_ui(shared, a->http);
    if (a->duration_s) {
        sleep_s(*a->duration_s);
        size_t n;
        {
            std::lock_guard<std::mutex> g(shared->store_m);
            n = shared->store.len();
        }
        finish(*shared, obj({{"stopped", "duration"}, {"duration_s", *a->duration_s}, {"records_seen", (unsigned long long)n}}));
        std::cout << std::flush;
        std::_Exit(0);
    }
    ui.join();
    return 0;
}

// Runs the scenario battery on the target with the live view open, then prints the results.
static int battery(std::shared_ptr<const Args> a) {
    if (a->local) {
        std::cerr << "mango-host: battery drives the scenarios over ssh; run it from a PC, not with --local\n";
        std::exit(2);
    }
    Value definitions = load_battery(*a);
    std::vector<const Value *> list;
    for (auto &s : definitions["scenarios"].items()) {
        bool selected = a->only.empty() && s["demo_only"] != true;
        for (auto &o : a->only)
            if (s["name"] == o) selected = true;
        if (selected) list.push_back(&s);
    }
    bool unknown = false;
    for (auto &n : a->only)
        if (!scenario::find(definitions, n)) unknown = true;
    if (list.empty() || unknown) {
        std::cerr << "mango-host: unknown or empty scenario selection: " << join(a->only, ",") << "\n";
        std::exit(2);
    }
    std::vector<std::pair<const Value *, std::vector<std::pair<size_t, std::string>>>> sched;
    for (auto sc : list) {
        Value effective = *sc;
        if (a->seconds) effective["seconds"] = Value(*a->seconds);
        auto jobs = experiment::schedule(effective, a->modes, a->repeats);
        if (!jobs) {
            std::cerr << jobs.error() << "\n";
            std::exit(2);
        }
        sched.push_back({sc, jobs.value()});
    }
    bool isolated = false;
    for (auto sc : list) if ((*sc)["demo_only"] == true) isolated = true;
    if (isolated) {
        if (list.size() != 1 || !a->host) {
            std::cerr << "Demo scenarios must be run alone on a dedicated target\n";
            return 2;
        }
        auto idle = ssh_run(*a, "root", *a->host, "test ! -e /dev/memgov && echo COCKPIT_IDLE", 10);
        if (!idle || !contains(idle.value(), "COCKPIT_IDLE")) {
            std::cerr << "Demo scenarios require an idle target; existing governor left untouched\n";
            return 2;
        }
    }
    auto [shared, host] = start_live(a);
    std::thread ui = start_ui(shared, a->http);
    ui.detach();
    std::vector<Value> results;
    for (auto &[scp, jobs] : sched) {
        for (auto &[round, mode] : jobs) {
            Value sc = *scp;
            if (sc["alternate_starts"] == true && round % 2 == 0) {
                Array *ws = sc["workloads"].as_array_mut();
                std::vector<uint64_t> delays;
                for (auto it = ws->rbegin(); it != ws->rend(); ++it) delays.push_back((*it)["start_s"].u64_or(0));
                for (size_t i = 0; i < ws->size(); i++) (*ws)[i]["start_s"] = Value((unsigned long long)delays[i]);
            }
            std::cout << "mango-host: round " << round << "/" << a->repeats << ": scenario " << sc["name"].str_or("") << " (" << mode
                      << "): " << sc["title"].str_or("") << "\n"
                      << std::flush;
            auto r = scenario::run(shared, *a, host, shared->battery, sc, mode);
            if (r) {
                Value v = r.value();
                v["round"] = Value((unsigned long long)round);
                v["paired_spec"] = sc["paired"];
                const char *verdict = v["judged"] != true ? "recorded" : v["pass"] == true ? "PASS" : "FAIL";
                std::cout << "  -> " << verdict << " (" << v["session"].str_or("") << ")\n";
                results.push_back(v);
            } else {
                std::cout << "  -> ERROR: " << r.error() << "\n";
                results.push_back(obj({{"name", sc["name"]}, {"mode", mode}, {"round", (unsigned long long)round}, {"error", r.error()}, {"pass", false},
                                       {"paired_spec", sc["paired"]}}));
            }
            std::cout << std::flush;
            sleep_s(2);
        }
    }
    auto pairs = experiment::paired(results);
    std::string md = scenario::markdown(results);
    for (auto &r : results) {
        const Value &ram = r["summary"]["ota_ram"];
        if (!ram.is_object()) continue;
        md += sfmt("\nOTA round %s: whole %s B / streamed %s B = %.2fx private RAM, %.2f%% saved.\n", r["round"].dump().c_str(),
                   ram["whole"]["private_bytes"].dump().c_str(), ram["stream"]["private_bytes"].dump().c_str(), ram["private_factor"].f64_or(0),
                   ram["saved_percent"].f64_or(0));
    }
    md += experiment::markdown(pairs);
    std::cout << "\n" << md << "\n";
    sys::fs::path dir = sys::fs::u8path(a->sessions) / (utc_stamp(sys::now_unix()) + "-battery");
    bool saved = true;
    {
        std::error_code ec;
        sys::fs::create_directories(dir, ec);
        Array slim;
        for (auto &r : results)
            slim.push_back(obj({{"name", r["name"]}, {"mode", r["mode"]}, {"judged", r["judged"]}, {"round", r["round"]}, {"pass", r["pass"]},
                                {"error", r.get("error") ? *r.get("error") : Value()}, {"total_bytes", r["summary"]["total_bytes"]},
                                {"ram_scale", r["ram_scale"]}, {"results", r["results"]}, {"session", r["session"]}}));
        Array pa(pairs.begin(), pairs.end());
        saved = !ec && sys::write_file(dir / "battery.md", md) && sys::write_file(dir / "battery.json", Value(slim).pretty()) &&
                sys::write_file(dir / "paired.json", Value(pa).pretty());
        if (saved) std::cout << "mango-host: battery results in " << sys::path_str(dir) << "\n";
        else std::cerr << "failed to save battery results in " << sys::path_str(dir) << "\n";
    }
    auto names = scenario::all_names(shared->battery);
    if (!isolated) ssh_run(*a, "root", host,
            "for p in mango-guard mango-rm " + join(names, " ") + "; do slay -s TERM $p >/dev/null 2>&1; done; sleep 1; rm -f /dev/shmem/memgov.state", 30);
    finish(*shared, obj({{"stopped", "battery"}}));
    bool failed = false;
    for (auto &r : results)
        if (r["pass"] != true) failed = true;
    for (auto &g : pairs)
        if (g["pass"] == false) failed = true;
    std::cout << std::flush;
    std::_Exit(failed || !saved ? 1 : 0);
}

static std::vector<std::string> read_stream_or_exit(const std::string &dir) {
    std::vector<std::string> lines;
    std::string err;
    if (!read_stream(dir, lines, &err)) {
        std::cerr << "mango-host: cannot read " << dir << ": " << err << "\n";
        std::exit(1);
    }
    return lines;
}

static int replay(std::shared_ptr<const Args> a) {
    if (!a->pos) usage();
    std::string dir = *a->pos;
    auto lines = read_stream_or_exit(dir);
    StoreStatus status;
    status.mode = "replay";
    status.target = dir;
    status.optimizer = a->optimizer;
    auto shared = new_shared(status, a, load_battery(*a));
    double speed = std::max(a->speed, 0.01);
    std::thread([shared, lines, speed] {
        uint64_t last_t = 0;
        for (auto &line : lines) {
            auto v = Value::parse(line);
            uint64_t t = v ? (*v)["t_ns"].u64_or(0) : 0;
            if (t > last_t && last_t > 0) sleep_s(std::min((double)(t - last_t) / 1e9 / speed, 2.0));
            if (t > last_t) last_t = t;
            shared->ingest(line);
        }
        std::lock_guard<std::mutex> g(shared->store_m);
        shared->store.status.replay_done = true;
    }).detach();
    if (a->optimizer) spawn_controller(shared);
    std::thread ui = start_ui(shared, a->http);
    if (a->duration_s) {
        sleep_s(*a->duration_s);
        std::cout << std::flush;
        std::_Exit(0);
    }
    ui.join();
    return 0;
}

// Runs the planners over a recording, as if live, and prints one line per cycle.
static int optimize_offline(std::shared_ptr<const Args> a) {
    if (!a->pos) usage();
    auto lines = read_stream_or_exit(*a->pos);
    StoreStatus status;
    status.mode = "offline";
    auto shared = new_shared(status, a, load_battery(*a));
    Guards guards;
    uint64_t next_t = 0, first_t = 0;
    size_t cycles = 0;
    for (auto &line : lines) {
        auto v = Value::parse(line);
        if (!v) continue;
        const Value &type = (*v)["type"];
        if (type == "optimizer" || type == "command" || type == "control" || type == "fault") continue;  // re-decide, do not reuse
        {
            std::lock_guard<std::mutex> g(shared->store_m);
            shared->store.push(line, *v);
        }
        if (type != "sample") continue;
        uint64_t t = (*v)["t_ns"].u64_or(0);
        if (first_t == 0) {
            first_t = t;
            next_t = t + (uint64_t)(a->every_s * 1e9);
        }
        if (t < next_t) continue;
        next_t = t + (uint64_t)(a->every_s * 1e9);
        auto started = Clock::now() - duration_cast<Clock::duration>(duration<double>((double)(t - first_t) / 1e9));
        auto rec = cycle(shared, guards, started);
        if (!rec) continue;
        cycles++;
        const Value &p = (*rec)["predicted"];
        std::vector<std::string> props;
        for (auto &x : (*rec)["proposals"].items()) props.push_back(x["command"].str_or("") + " [" + x["verdict"].str_or("") + "]");
        auto ms = (*rec)["stats"]["solve_ms"].as_f64();
        std::cout << sfmt("t=%7.1fs %s | tiers %s/%s -> %s/%s caps %s | min_free %llu -> %llu MiB | cost %s -> %s | %s%s\n", (double)(t - first_t) / 1e9,
                          (*rec)["planner"].str_or("").c_str(), (*rec)["current"]["tier_normal"].dump().c_str(),
                          (*rec)["current"]["tier_background"].dump().c_str(), (*rec)["best"]["tier_normal"].dump().c_str(),
                          (*rec)["best"]["tier_background"].dump().c_str(), (*rec)["best"]["caps"].dump().c_str(),
                          (unsigned long long)(p["current"]["min_free"].u64_or(0) >> 20), (unsigned long long)(p["best"]["min_free"].u64_or(0) >> 20),
                          p["current"]["cost"].dump().c_str(), p["best"]["cost"].dump().c_str(), ms ? ("MILP " + fmt_display(*ms) + " ms").c_str() : "",
                          props.empty() ? "" : (" | " + join(props, "; ")).c_str());
    }
    std::cout << cycles << " planning cycles\n";
    return 0;
}

static std::optional<uint64_t> parse_size_bytes(const std::string &in) {
    std::string s = trim(in);
    if (s.empty()) return std::nullopt;
    char last = s.back();
    uint64_t mult = 1024ull * 1024;  // bare integers on `rule=...:budget=N` are MiB (memgov_policy.h)
    std::string num = s.substr(0, s.size() - 1);
    if (last == 'b' || last == 'B') mult = 1;
    else if (last == 'k' || last == 'K') mult = 1024;
    else if (last == 'm' || last == 'M') mult = 1024ull * 1024;
    else if (last == 'g' || last == 'G') mult = 1024ull * 1024 * 1024;
    else num = s;
    auto v = parse_u64(num);
    if (!v || (*v != 0 && mult > UINT64_MAX / *v)) return std::nullopt;
    return *v * mult;
}

// PLMS `rlimits` lines for every rule of a memgov config, with tiers from the config or from the
// last sample of a session (the tuned values).
static int plms(const Args &a) {
    if (!a.pos) usage();
    std::string text;
    if (!sys::read_file(sys::fs::u8path(*a.pos), text)) {
        std::cerr << "mango-host: cannot read " << *a.pos << "\n";
        std::exit(1);
    }
    std::map<std::string, uint64_t> tiers{{"normal", 900}, {"background", 750}};
    struct Rule {
        std::string pattern, cls;
        bool killable;
        std::optional<uint64_t> budget;
    };
    std::vector<Rule> rules;
    for (auto &raw_line : split(text, '\n')) {
        std::string line = trim(split(raw_line, '#')[0]);
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = trim(line.substr(0, eq)), v = line.substr(eq + 1);
        if (k == "rule") {
            auto parts = split(trim(v), ':');
            if (parts.size() < 2) continue;
            Rule r{parts[0], parts[1], false, std::nullopt};
            for (size_t i = 2; i < parts.size(); i++) {
                if (parts[i] == "killable") r.killable = true;
                else if (starts_with(parts[i], "budget=")) r.budget = parse_size_bytes(parts[i].substr(7));
            }
            rules.push_back(r);
        } else if (k == "tier.normal") tiers["normal"] = parse_u64(trim(v)).value_or(900);
        else if (k == "tier.background") tiers["background"] = parse_u64(trim(v)).value_or(750);
    }
    std::string source = *a.pos;
    if (a.session) {
        std::vector<std::string> lines;
        std::string err;
        if (read_stream(*a.session, lines, &err)) {
            std::optional<Value> last;
            for (auto it = lines.rbegin(); it != lines.rend() && !last; ++it)
                if (auto v = Value::parse(*it); v && (*v)["type"] == "sample") last = v;
            if (last) {
                for (const char *c : {"normal", "background"})
                    if (auto t = (*last)["tiers"][c].as_u64()) tiers[c] = *t;
                source = *a.pos + " with tiers tuned in " + *a.session;
            } else
                std::cerr << "mango-host: warning: session " << *a.session << " contains no sample records; using config tiers\n";
        } else
            std::cerr << "mango-host: warning: cannot read session " << *a.session << ": " << err << "; using config tiers\n";
    }
    std::cout << "# PLMS launch limits generated by mango-host from " << source << "\n";
    std::cout << "# Paste each rlimits line into the task block that starts the matching program.\n";
    std::cout << "# RLIMIT_FREEMEM is in tenths of a percent of total RAM; RLIMIT_DATA is in bytes.\n";
    for (auto &r : rules) {
        std::vector<std::string> rl;
        if (r.cls == "normal" || r.cls == "background") rl.push_back(sfmt("\"FREEMEM:%llu\"", (unsigned long long)tiers[r.cls]));
        if (r.budget) rl.push_back(sfmt("\"DATA:%llu\"", (unsigned long long)*r.budget));
        std::string budget_note = r.budget ? sfmt(", budget=%llu bytes", (unsigned long long)*r.budget) : "";
        if (rl.empty()) std::cout << "\n# " << r.pattern << ": class " << r.cls << ": no FREEMEM tier or DATA budget (inherits unlimited)\n";
        else {
            std::cout << "\n# " << r.pattern << ": class " << r.cls << (r.killable ? ", killable" : "") << budget_note << "\n";
            std::cout << "rlimits = [" << join(rl, ", ") << "]\n";
        }
    }
    return 0;
}

static std::vector<std::string> paths_after_command(const Args &a) {
    std::vector<std::string> dirs;
    for (size_t i = 2; i < a.raw.size(); i++)
        if (a.raw[i] != "--json") dirs.push_back(a.raw[i]);
    if (dirs.empty()) usage();
    for (auto &d : dirs)
        if (starts_with(d, "--")) usage();
    return dirs;
}

int run_studio(const std::vector<std::string> &raw) {
    // Retired tactical advisor flags/commands must fail before a connection or process starts.
    if (raw.size() > 1 && (raw[1] == "advisor-ml" || raw[1] == "advisor-mock" ||
                           raw[1] == "advisor-api" || raw[1] == "advisor-openai")) {
        std::cerr << "Tactical advisors retired; use the strategic supervisor for incident analysis.\n";
        return 2;
    }
    for (size_t i = 2; i < raw.size(); ++i)
        if (raw[i] == "--advisor" || raw[i] == "--advisor-command" || raw[i] == "--advisor-deadline-ms") {
            std::cerr << "Tactical advisor options retired; MANGO Host uses MILP.\n";
            return 2;
        }
    auto a = std::make_shared<const Args>(parse_args_from(raw));
    const std::string &cmd = a->cmd;
    bool as_json = std::find(a->raw.begin(), a->raw.end(), "--json") != a->raw.end();
    if (cmd == "live") return live(a);
    if (cmd == "battery") return battery(a);
    if (cmd == "replay") return replay(a);
    if (cmd == "optimize") return optimize_offline(a);
    if (cmd == "bench") {
        auto r = bench::run();
        if (a->json) std::cout << Value(Array(r.begin(), r.end())).pretty() << "\n";
        else bench::print(r);
        for (auto &c : r)
            for (auto &row : c["rows"].items())
                if (row.get("error")) return 1;
        return 0;
    }
    if (cmd == "plms") return plms(*a);
    if (cmd == "forecast-bench") return forecast_bench(paths_after_command(*a), as_json) ? 0 : 1;
    if (cmd == "capacity") return capacity::command(a->raw);
    if (cmd == "sdv-report") return sdv::command(a->raw);
    if (cmd == "verify-evidence") return evidence::command(a->raw);
    if (cmd == "report") return print_report(paths_after_command(*a), as_json) ? 0 : 1;
    if (cmd == "verify") {
        std::vector<Value> rows;
        for (auto &d : paths_after_command(*a)) {
            auto r = scenario::verify(d);
            rows.push_back(r ? r.value() : obj({{"name", d}, {"session", d}, {"error", r.error()}, {"pass", false}}));
        }
        if (as_json) std::cout << Value(Array(rows.begin(), rows.end())).pretty() << "\n";
        else std::cout << scenario::markdown(rows);
        for (auto &r : rows)
            if (r["pass"] != true) return 1;
        return 0;
    }
    usage();
}

} // namespace mg
