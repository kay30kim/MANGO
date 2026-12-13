// memgov-studio: host viewer, recorder, policy solver and fallback controller for memgov on QNX 8.0.
//
// Live mode keeps one SSH session open running `memgovctl stream --commands`: telemetry arrives as
// NDJSON on its stdout, policy commands and the control-lease heartbeat go to its stdin. Planning
// runs on the host on a fallback ladder (control.hpp): AI advisor -> MILP solver -> memgov's own
// rules -> plain QNX (memgov-guard on the target). Nothing a planner proposes is applied without
// the host guards and memgov's own guards.
#pragma once
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "advisor.hpp"
#include "control.hpp"
#include "manual_advisor.hpp"
#include "optimizer.hpp"
#include "session.hpp"
#include "sys.hpp"

namespace mg {

extern const char *const STUDIO_VERSION_STR;

struct Args {
    std::string cmd;
    std::optional<std::string> pos, host;
    std::string user = "root";
    uint16_t port = 22;
    // the target the caller asked for (qemu, bare-metal...); recorded next to what memgov detected
    std::optional<std::string> target_profile;
    std::optional<std::string> identity, known_hosts;
    std::string ctl = "/data/home/root/memgov/memgovctl";
    std::optional<std::string> record;
    std::string sessions = "sessions";
    bool optimizer = true, dry_run = false;
    double interval_s = 5.0, reserve_mib = 128.0;
    std::string http = "127.0.0.1:7340";
    std::optional<double> duration_s;
    bool open = false;
    double speed = 1.0, every_s = 5.0;
    std::optional<std::string> session;
    std::optional<std::string> advisor;
    std::optional<std::vector<std::string>> advisor_command;
    uint64_t advisor_deadline_ms = 2000, solver_deadline_ms = 1500;
    double retry_s = 10.0;
    std::optional<std::string> battery;
    std::vector<std::string> only;
    std::optional<std::vector<std::string>> modes;
    size_t repeats = 1;
    std::optional<double> seconds;  // battery: run every scenario for this long instead of its own duration
    bool json = false;
    std::vector<std::string> raw;
};

[[noreturn]] void usage();
Args parse_args_from(const std::vector<std::string> &raw);

// Fault injection for demos and tests (POST /api/fault, scenario "faults").
struct Faults {
    std::atomic<bool> solver_hang{false}, solver_error{false};
    std::mutex m;
    std::optional<sys::Clock::time_point> studio_hang_until;
};

struct Controller {
    Ladder ladder;
    std::unique_ptr<Advisor> advisor;
    sys::Clock::time_point last_progress, started;
    Value last = Value::object();  // the last cycle's planner timings, for the UI
};

struct Shared : std::enable_shared_from_this<Shared> {
    std::mutex store_m;
    Store store;
    std::mutex recorder_m;
    std::unique_ptr<Recorder> recorder;
    std::mutex cmd_m;
    std::shared_ptr<sys::LineQueue> cmd;
    std::atomic<bool> optimizer_on{true}, dry_run{false}, stop{false}, scenario_running{false};
    std::mutex child_m;
    std::unique_ptr<sys::Child> child;
    std::mutex ctl_m;
    Controller ctl;
    Faults faults;
    std::shared_ptr<const Args> args;
    std::optional<std::string> host;
    Value battery;
    std::mutex manual_m;
    ManualAdvisor manual;
    std::mutex planning_action;
    std::mutex latest_m;
    std::optional<sys::Clock::time_point> latest_sample_at;
    std::atomic<int64_t> link_pid{0};
    std::atomic<uint64_t> link_seq{0};

    explicit Shared(StoreStatus st) : store(std::move(st)) {}
    // Stores and records one NDJSON line. Lines that are not JSON objects are ignored.
    void ingest(const std::string &line);
    void host_record(const Value &v);
    uint64_t t_ns();
    // Sends a command line to memgovctl. `quiet` lines (lease renewals) are not recorded.
    Status send_line(const std::string &line, bool quiet);
    Status send_command(const std::string &line) { return send_line(line, false); }
    bool studio_hung();
    Value control_json();  // status for the UI (merged into /api/records)
};

std::shared_ptr<Shared> new_shared(StoreStatus status, std::shared_ptr<const Args> a, Value battery);
std::optional<std::string> git_commit();
// The ssh argv for the target (MEMGOV_SSH_CONFIG names an OpenSSH config file).
std::vector<std::string> ssh_command(const Args &a, const std::string &user, const std::string &host, const std::string &remote);
// Bounds each remote command and propagates a failed transport or remote exit status.
Result<std::string> ssh_run(const Args &a, const std::string &user, const std::string &host, const std::string &remote, double timeout_s);
Settings settings(const Args &a, const Observation &obs);
const char *lease_holder(const Args &a);
// Turns the advisor slot on ("ml", "mock") or back to what the command line asked for (nullopt).
void set_advisor(Shared &shared, const std::optional<std::string> &spec, bool reset);
void reset_ladder(Shared &shared);
// Fault injection: advisor-hang, solver-hang, solver-error, studio-hang [s], memgov-hang,
// memgov-kill, clear.
Result<std::string> apply_fault(Shared &shared, const std::string &spec);
// One planning cycle on the ladder: the optimizer record, if a planner produced a plan.
std::optional<Value> cycle(const std::shared_ptr<Shared> &shared, Guards &guards, sys::Clock::time_point started);

int run_studio(const std::vector<std::string> &raw);

} // namespace mg
