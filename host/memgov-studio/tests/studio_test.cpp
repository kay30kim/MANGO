// Unit tests of memgov-studio (run: studio_test [name-filter]). The archived sessions under
// docs/sessions are part of the test data: the tests re-judge them from their raw evidence.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <iostream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <thread>

#include "advisor.hpp"
#include "commands.hpp"
#include "control.hpp"
#include "ml_advisor.hpp"
#include "optimizer.hpp"
#include "report.hpp"
#include "session.hpp"
#include "solver.hpp"
#include "studio.hpp"

using namespace mg;
using namespace std::chrono;
namespace fs = sys::fs;

// ---------------------------------------------------------------- a minimal harness

struct Failure {
    std::string what;
};
struct TestCase {
    const char *name;
    void (*fn)();
};
static std::vector<TestCase> &registry() {
    static std::vector<TestCase> r;
    return r;
}
struct Reg {
    Reg(const char *n, void (*f)()) { registry().push_back({n, f}); }
};
#define TEST(name)                                \
    static void name();                           \
    static Reg reg_##name(#name, name);           \
    static void name()
#define CHECK(cond)                                                                          \
    do {                                                                                     \
        if (!(cond)) throw Failure{sfmt("%s:%d: CHECK(%s)", __FILE__, __LINE__, #cond)};     \
    } while (0)
#define CHECK_MSG(cond, msg)                                                                                              \
    do {                                                                                                                  \
        if (!(cond)) throw Failure{sfmt("%s:%d: CHECK(%s): %s", __FILE__, __LINE__, #cond, std::string(msg).c_str())};   \
    } while (0)

static Value J(const std::string &text) {
    std::string e;
    auto v = Value::parse(text, &e);
    if (!v) throw Failure{"bad test JSON: " + e};
    return *v;
}
static std::string repo(const std::string &rel) { return std::string(STUDIO_SOURCE_DIR) + "/../../" + rel; }
static fs::path temp_dir(const char *tag) {
    std::random_device rd;
    fs::path d = fs::temp_directory_path() / sfmt("memgov-%s-%08x", tag, (unsigned)rd());
    std::error_code ec;
    fs::remove_all(d, ec);
    fs::create_directories(d);
    return d;
}
static std::string ndjson(const std::vector<Value> &lines) {
    std::string s;
    for (auto &l : lines) s += l.dump() + "\n";
    return s;
}

// ---------------------------------------------------------------- optimizer

using Series = std::vector<std::pair<double, double>>;
static ProcObs proc_(int64_t pid, const std::string &name, Class cls, const Series &series) {
    ProcObs p;
    p.pid = pid;
    p.name = name;
    p.cls = cls;
    for (auto &[t, m] : series) p.series.push_back({t, (uint64_t)(m * MIB)});
    return p;
}
static Observation obs(double free_mib, uint32_t tn, uint32_t tb, std::vector<ProcObs> procs) {
    Observation o;
    o.total = (uint64_t)(1024.0 * MIB);
    o.free = (uint64_t)(free_mib * MIB);
    o.tier_normal = tn;
    o.tier_background = tb;
    o.procs = std::move(procs);
    return o;
}
static Series flat(double mib) {
    Series s;
    for (int i = 0; i < 20; i++) s.push_back({i * 0.5, mib});
    return s;
}
static Series leak(double start, double rate_per_s) {
    Series s;
    for (int i = 0; i < 20; i++) s.push_back({i * 0.5, start + rate_per_s * 0.5 * i});
    return s;
}
static Model model(int64_t pid, const std::string &name, Class c, double cur, double slope, double peak, double cap, const std::string &reason, bool freezable) {
    Model m;
    m.pid = pid;
    m.name = name;
    m.cls = c;
    m.current = cur;
    m.slope = slope;
    m.peak = peak;
    m.cap = cap;
    m.cap_reason = reason;
    m.freezable = freezable;
    return m;
}

TEST(quiet_system_relaxes_tiers_to_their_maximum) {
    auto o = obs(800, 900, 750, {proc_(1, "cluster", Class::Critical, flat(6)), proc_(2, "nav-cache", Class::Normal, flat(1)),
                                 proc_(3, "media-indexer", Class::Background, flat(20))});
    auto out = optimize(o, Settings{});
    CHECK(out.best.tier_normal == 950 && out.best.tier_background == 850);
    CHECK(out.best.caps.empty());
    CHECK((out.best_result.deficit_mib_s == std::array<double, 3>{0, 0, 0}));
}

TEST(growing_background_process_is_contained_to_keep_the_reserve) {
    Series lk;
    for (int i = 0; i < 20; i++) lk.push_back({i * 0.5, 50.0 + 10.0 * i});
    auto o = obs(724, 900, 750, {proc_(1, "cluster", Class::Critical, flat(6)), proc_(3, "media-indexer", Class::Background, lk)});
    auto out = optimize(o, Settings{});
    CHECK(out.best_result.min_free >= 128.0 * MIB);
    CHECK(out.best.tier_background <= 850);
    CHECK(!proposals(o, out).empty());
}

TEST(recurring_normal_peak_lowers_the_normal_tier_when_background_holds_a_lot) {
    Series s;
    for (int i = 0; i < 32; i++) s.push_back({i * 0.5, (i / 8) % 2 == 0 ? 161.0 : 1.0});
    auto o = obs(1024.0 - 200.0 - 560.0 - 1.0 - 6.0, 950, 850,
                 {proc_(1, "cluster", Class::Critical, flat(6)), proc_(2, "nav-cache", Class::Normal, s), proc_(4, "ota-update", Class::Background, flat(560))});
    auto out = optimize(o, Settings{});
    CHECK(out.current_result.min_free < 128.0 * MIB);
    CHECK(out.best.tier_normal < 950);
    CHECK(out.best_result.min_free > out.current_result.min_free);
}

TEST(freezes_come_first_then_tightening_then_relaxing_then_removals) {
    auto o = obs(600, 900, 750, {});
    Outcome out;
    out.current = Plan::keep(900, 750);
    out.best = Plan{875, 850, {{7, 0}, {9, (uint64_t)(41.0 * MIB)}}};
    out.current_result.cost = 1000.0;
    out.best_result.cost = 10.0;
    out.candidates = 1;
    out.models = {model(9, "media-indexer", Class::Background, 40 * MIB, 20 * MIB, 40 * MIB, 0, "none", true),
                  model(7, "browser", Class::Background, 90 * MIB, 0, 90 * MIB, 120 * MIB, "remote", false)};
    out.planner = "grid";
    auto p = proposals(o, out);
    std::vector<std::string> targets;
    for (auto &x : p) targets.push_back(x.target);
    CHECK((targets == std::vector<std::string>{"pid:9", "tier:normal", "tier:background", "pid:7"}));
    CHECK(contains(p[0].reason, "freeze at 40 MiB"));
    CHECK(p[3].command == "set-proc 7 cap=none");
}

TEST(critical_demand_is_never_traded_away) {
    Series crit;
    for (int i = 0; i < 20; i++) crit.push_back({i * 0.5, 100.0 + 4.0 * i});
    auto o = obs(300, 950, 850, {proc_(1, "cluster", Class::Critical, crit), proc_(4, "ota-update", Class::Background, flat(400))});
    CHECK(optimize(o, Settings{}).best_result.deficit_mib_s[0] == 0.0);
}

TEST(guards_reject_protected_critical_out_of_bounds_rule_caps_and_repeats) {
    auto leaker = proc_(5, "plugin-host", Class::Background, flat(80));
    leaker.cap = (uint64_t)(81.0 * MIB);
    leaker.cap_reason = "leak";
    auto o = obs(800, 900, 750, {proc_(1, "cluster", Class::Critical, flat(6)), proc_(3, "media-indexer", Class::Background, flat(20)), leaker});
    Guards g;
    std::vector<Proposal> props{{"pid:1", "set-proc 1 cap=1000", ""},           {"tier:background", "set-tier background 500", ""},
                                {"tier:normal", "set-tier normal 925", ""},     {"pid:3", "set-proc 3 cap=30000000", ""},
                                {"pid:9", "set-proc 9 cap=30000000", ""},       {"pid:5", "set-proc 5 cap=none", ""}};
    auto v = g.check(o, props, 100.0);
    CHECK(!v[0].send && !v[1].send && v[2].send && v[3].send && !v[4].send);
    CHECK(!v[5].send && contains(v[5].reason, "leak cap"));
    CHECK(!g.check(o, {props[2]}, 105.0)[0].send);  // cooldown
    CHECK(g.check(o, {props[2]}, 120.0)[0].send);
}

TEST(a_cache_fill_is_not_a_trend_but_a_leak_is) {
    std::vector<std::pair<double, uint64_t>> step, lk, slow;
    for (int i = 0; i < 20; i++) {
        step.push_back({i * 0.5, i < 17 ? (uint64_t)MIB : (uint64_t)(161.0 * MIB)});
        lk.push_back({i * 0.5, (uint64_t)((10.0 + 10.0 * i) * MIB)});
        slow.push_back({i * 0.5, (uint64_t)((200.0 + 2.5 * i) * MIB)});
    }
    CHECK(slope(step, 10.0) == 0.0);
    CHECK(std::fabs(slope(lk, 10.0) / MIB - 20.0) < 0.5);
    CHECK(std::fabs(slope(slow, 10.0) / MIB - 5.0) < 0.2);
}

TEST(a_process_held_at_its_cap_keeps_its_trend) {
    Series s;
    for (int i = 0; i < 32; i++) s.push_back({i * 0.5, std::min(250.0 + 5.0 * i * 0.5, 300.0)});
    auto p = proc_(7, "hmi-app", Class::Normal, s);
    p.cap = (uint64_t)(300.0 * MIB);
    p.cap_reason = "remote";
    auto o = obs(300, 900, 750, {p});
    Model m = models(o)[0];
    CHECK(m.pinned());
    CHECK(std::fabs(m.slope / MIB - 5.0) < 0.3);
    Observation o2 = o;
    o2.crit_exit_pct = 15.0;
    CHECK(std::fabs(o2.reserve(128.0 * MIB) / MIB - (1024.0 * 0.15 + 16.0)) < 0.01);
    CHECK(o.reserve(128.0 * MIB) == 128.0 * MIB);
}

TEST(plans_and_models_round_trip_through_json) {
    Plan p{925, 700, {{3, 1ull << 26}, {4, 0}}};
    CHECK(Plan::from_json(p.to_json()) == p);
    auto back = Model::from_json(model(9, "x", Class::Background, 4 * MIB, 2 * MIB, 5 * MIB, 0, "none", true).to_json());
    CHECK(back && back->pid == 9 && back->cls == Class::Background && back->current == 4 * MIB && back->slope == 2 * MIB && back->freezable);
}

TEST(observe_parses_memgov_samples) {
    Value a = J(R"({"type":"sample","t_ns":1000000000,"total":1073741824,"free":536870912,"tiers":{"normal":900,"background":750},"dry_run":false,
        "procs":[{"pid":7,"name":"media-indexer","class":"background","private":10485760,"cap":0,"tier":750,"leak":0,"protected":0}]})");
    Value b = J(R"({"type":"sample","t_ns":1500000000,"total":1073741824,"free":526385152,"tiers":{"normal":900,"background":750},"dry_run":false,
        "procs":[{"pid":7,"name":"media-indexer","class":"background","private":20971520,"cap":20000000,"cap_reason":"leak","tier":750,"leak":1,"protected":0}]})");
    Value start = J(R"({"type":"event","kind":"start","config":{"tier_bounds":{"normal":[860,940],"background":[610,840]}}})");
    auto o = observe({&a, &b}, &start, 60.0);
    CHECK(o && o->free == 526385152 && o->bounds_normal == Bounds(860, 940));
    CHECK((o->procs[0].series == std::vector<std::pair<double, uint64_t>>{{0.0, 10485760}, {0.5, 20971520}}));
    CHECK(o->procs[0].cls == Class::Background && o->procs[0].cap_reason == "leak");
}

TEST(cap_below_current_never_fabricates_instant_reclaim) {
    auto o = obs(400, 900, 750, {proc_(2, "hog", Class::Background, flat(300))});
    auto ms = models(o);
    Plan cur = Plan::keep(900, 750);
    auto base = simulate(o, ms, cur, Settings{}, cur);
    Plan bogus{900, 750, {{2, (uint64_t)(16.0 * MIB)}}};
    CHECK(std::fabs(simulate(o, ms, bogus, Settings{}, cur).min_free - base.min_free) < 1.0);
    std::vector<std::vector<double>> wants{std::vector<double>(30, 300.0 * MIB)};
    CHECK(std::fabs(simulate_trajectories(o, ms, wants, bogus, Settings{}, cur).min_free - base.min_free) < 1.0);
}

// ---------------------------------------------------------------- control

TEST(failures_walk_down_one_level_at_a_time) {
    Ladder l(Level::Advisor, 20.0);
    CHECK(l.holds_lease());
    CHECK((l.fail(1, "advisor timeout") == std::make_pair(Level::Advisor, Level::Solver)));
    CHECK(l.holds_lease());
    CHECK((l.fail(2, "solver timeout") == std::make_pair(Level::Solver, Level::Rules)));
    CHECK(!l.holds_lease());
    CHECK((l.fail(3, "again") == std::make_pair(Level::Rules, Level::Rules)));  // never below rules
}

TEST(probes_climb_back_one_level_and_back_off_when_they_fail) {
    Ladder l(Level::Advisor, 20.0);
    l.fail(0, "a");
    l.fail(1, "b");
    CHECK(!l.probe_due(20));
    CHECK(l.probe_due(21) == Level::Solver);
    l.probe_failed(21, "still hung");
    CHECK(!l.probe_due(60));  // waits 40 s now
    CHECK(l.probe_due(61) == Level::Solver);
    CHECK((l.recover(61, Level::Solver) == std::make_pair(Level::Rules, Level::Solver)));
    CHECK(!l.probe_due(80));
    CHECK(l.probe_due(81) == Level::Advisor);
    l.recover(81, Level::Advisor);
    CHECK(!l.probe_due(1000));  // at the top: nothing to probe
}

TEST(without_an_advisor_the_solver_is_the_top) {
    Ladder l(Level::Solver, 10.0);
    l.fail(0, "x");
    CHECK(l.probe_due(10) == Level::Solver);
    l.recover(10, Level::Solver);
    CHECK(!l.probe_due(100));
}

TEST(deadline_turns_hangs_exceptions_and_errors_into_reasons) {
    auto ok = run_with_deadline<int>(milliseconds(500), [] { return Result<int>(7); });
    CHECK(ok && ok.value() == 7);
    auto hang = run_with_deadline<int>(milliseconds(50), [] {
        std::this_thread::sleep_for(milliseconds(400));
        return Result<int>(1);
    });
    CHECK(!hang && contains(hang.error(), "no answer within 50 ms"));
    auto boom = run_with_deadline<int>(milliseconds(500), []() -> Result<int> { throw std::runtime_error("bad model"); });
    CHECK(!boom && contains(boom.error(), "panicked: bad model"));
    auto err = run_with_deadline<int>(milliseconds(500), [] { return Result<int>::err("infeasible"); });
    CHECK(!err && err.error() == "infeasible");
    for (int i = 0; i < 100 && PLANNERS.in_flight > 0; i++) std::this_thread::sleep_for(milliseconds(10));
}

TEST(hung_planners_cannot_pile_up_threads) {
    static Limiter L(2);
    auto hang = [] {
        return run_limited<int>(L, milliseconds(10), [] {
            std::this_thread::sleep_for(milliseconds(300));
            return Result<int>(1);
        });
    };
    CHECK(contains(hang().error(), "no answer"));
    CHECK(contains(hang().error(), "no answer"));
    CHECK(L.in_flight == 2);
    auto refused = run_limited<int>(L, milliseconds(500), [] { return Result<int>(2); });
    CHECK_MSG(!refused && contains(refused.error(), "still running"), "a third thread is not started");
    for (int i = 0; i < 100 && L.in_flight > 0; i++) std::this_thread::sleep_for(milliseconds(10));
    CHECK_MSG(L.in_flight == 0, "the hung threads ended and gave their slots back");
    auto r = run_limited<int>(L, milliseconds(500), [] { return Result<int>(3); });
    CHECK(r && r.value() == 3 && L.in_flight == 0);
}

// ---------------------------------------------------------------- advisors

TEST(adapter_errors_are_safe_and_malformed_plans_cannot_be_truncated) {
    CHECK(parse_answer(J(R"({"type":"error","reason":"api_timeout"})")).error() == "api_timeout");
    CHECK(parse_answer(J(R"({"type":"error","reason":"secret value"})")).error() == "advisor_failed");
    CHECK(!parse_answer(J(R"({"type":"plan","plan":{"tier_normal":4294968196,"tier_background":750,"caps":[]}})")));
    CHECK(!parse_answer(J(R"({"type":"plan","plan":{"tier_normal":900,"tier_background":750,"caps":[{"pid":7,"cap":"bad"}]}})")));
}

TEST(validation_refuses_what_planners_may_not_touch) {
    auto o = obs(600, 900, 750, {proc_(1, "cluster", Class::Critical, flat(6)), proc_(2, "browser", Class::Background, flat(50))});
    auto ms = models(o);
    auto v = [&](Plan p) { return validate(o, ms, p); };
    CHECK(v(Plan{900, 700, {{2, (uint64_t)(60.0 * MIB)}}}));
    CHECK(contains(v(Plan{990, 700, {}}).error(), "bounds"));
    CHECK(contains(v(Plan{900, 700, {{1, (uint64_t)(60.0 * MIB)}}}).error(), "may not be capped"));
    CHECK(contains(v(Plan{900, 700, {{99, 1}}}).error(), "not a managed"));
    CHECK(contains(v(Plan{900, 700, {{2, (uint64_t)(10.0 * MIB)}}}).error(), "below current usage"));
}

TEST(observation_message_carries_models_and_weights) {
    auto o = obs(600, 900, 750, {proc_(2, "browser", Class::Background, flat(50))});
    Value m = observation_message(o, models(o), Settings{});
    CHECK(m["models"][0]["name"] == "browser");
    CHECK(m["weights"]["reserve"] == W_RESERVE);
    CHECK(m["bounds"]["background"][1] == 850);
}

static Series ramp(double start_mib, double rate_mib_s) {
    Series s;
    for (int i = 0; i < 20; i++) s.push_back({i * 0.5, start_mib + rate_mib_s * (i * 0.5)});
    return s;
}

TEST(hedge_shifts_weight_away_from_overshooting_linear_expert) {
    MlForecaster f;
    Trajectories comb;
    std::vector<double> drops;
    for (uint64_t sec = 0; sec < 25; sec++) {
        auto o = obs(500, 900, 750, {proc_(2, "browser", Class::Background, ramp(100, 15))});
        o.t_ns = sec * 1000000000ull;
        f.step(o, models(o), Settings{}, comb, drops);
    }
    CHECK(f.updates >= 10);
    CHECK_MSG(f.weights[1] > f.weights[0], "damped_profile should outweigh linear_ramp when free RAM stays flat");
}

TEST(system_drawdown_detects_unmodeled_shm_drain) {
    MlForecaster f;
    double last_drop = 0.0;
    for (uint64_t sec = 0; sec < 15; sec++) {
        auto o = obs(500.0 - 20.0 * (double)sec, 900, 750, {proc_(1, "cluster", Class::Critical, flat(16))});
        o.t_ns = sec * 1000000000ull;
        Trajectories comb;
        std::vector<double> drops;
        f.step(o, models(o), Settings{}, comb, drops);
        last_drop = drops.empty() ? 0.0 : drops.back();
    }
    CHECK(last_drop > 30.0 * MIB);
}

TEST(profile_bank_records_oscillation_drops_and_peaks) {
    ProfileBank bank;
    Model m1 = model(7, "map-tiles", Class::Normal, 200 * MIB, 10 * MIB, 200 * MIB, 0, "none", false);
    Model m2 = m1;
    m2.current = 50 * MIB;
    m2.slope = 0;
    bank.update(1.0, {m1});
    bank.update(2.0, {m2});
    auto p = bank.get("map-tiles");
    CHECK(p && p->drops == 1 && std::fabs(p->seen_peak - 200 * MIB) < 1.0);
}

TEST(ml_propose_returns_valid_plan_and_explanation) {
    MlForecaster f;
    auto o = obs(400, 900, 750, {proc_(1, "cluster", Class::Critical, flat(16)), proc_(2, "media-indexer", Class::Background, ramp(60, 20))});
    auto ms = models(o);
    auto [plan, cur, best, expl] = f.propose(o, ms, Settings{});
    (void)cur;
    (void)best;
    CHECK(validate(o, ms, plan));
    CHECK(contains(expl, "Adaptive ML"));
}

static Value studio_request() {
    Value m = J(R"({"type":"observation","t_ns":1000000000,"total":536870912,"free":268435456,"tiers":{"normal":900,"background":750},
        "bounds":{"normal":[850,950],"background":[600,850]},"reserve":134217728,"horizon_s":30,
        "weights":{"critical":1000,"normal":10,"background":1,"reserve":50,"change":2,"slack":0.05,"budget_fraction":0.05},
        "models":[{"pid":101,"name":"renderer","class":"critical","current":16777216,"slope_bps":0,"peak":16777216,"cap":0,"cap_reason":"none"},
                  {"pid":202,"name":"cache","class":"normal","current":33554432,"slope_bps":1048576,"peak":33554432,"cap":0,"cap_reason":"none"}],
        "rules":"data only","solver_plan":{"tier_normal":900,"tier_background":750,"caps":[]},"solver_cost":7.5})");
    return m;
}

TEST(openai_contract_accepts_the_studio_observation_and_rejects_unsafe_plans) {
    CHECK(openai::sha256_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(openai::sha256_hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    // the Studio's own observation (with its "slack" weight) is a valid request
    auto o = obs(600, 900, 750, {proc_(2, "browser", Class::Background, flat(50))});
    Value real = observation_message(o, models(o), Settings{});
    real["solver_plan"] = Plan::keep(900, 750).to_json();
    real["solver_cost"] = Value(1.5);
    CHECK_MSG(openai::check_request(real), openai::check_request(real).error());
    CHECK(openai::check_request(studio_request()));
    auto broken = [](const std::function<void(Value &)> &f) {
        Value m = studio_request();
        f(m);
        return openai::check_request(m);
    };
    CHECK(!broken([](Value &m) { m["solver_plan"]["caps"] = J(R"([{"pid":101,"cap":8388608}])"); }));  // critical
    CHECK(!broken([](Value &m) { m["solver_plan"]["caps"] = J(R"([{"pid":202,"cap":1024}])"); }));     // below 4 MiB
    CHECK(!broken([](Value &m) { m["solver_plan"]["tier_normal"] = Value(990); }));                    // out of bounds
    CHECK(!broken([](Value &m) { m["solver_plan"]["tier_normal"] = Value(900.0); }));                  // not an integer
    CHECK(!broken([](Value &m) { m["models"].as_array_mut()->at(1)["cap"] = Value(5000000); m["models"].as_array_mut()->at(1)["cap_reason"] = Value("leak");
                                 m["solver_plan"]["caps"] = J(R"([{"pid":202,"cap":8388608}])"); }));  // memgov's cap
    CHECK(!broken([](Value &m) { m["weights"]["extra"] = Value(1); }));
    CHECK(!broken([](Value &m) { m["models"].as_array_mut()->at(1)["pid"] = Value(101); }));  // duplicate PID
}

// One HTTP exchange on a local socket: the advisor's real curl request in, a canned API reply out.
struct FakeApi {
    std::string request_line, headers, body;
};
static void serve_once(sys::Listener &listener, FakeApi &seen, const std::function<std::string(const Value &)> &reply) {
    auto s = listener.accept();
    if (!s) return;
    s->set_timeouts(10, 10);
    std::string data;
    char buf[8192];
    size_t head_end = std::string::npos, length = 0;
    bool continued = false;
    for (;;) {
        if (head_end == std::string::npos && (head_end = data.find("\r\n\r\n")) != std::string::npos) {
            seen.headers = data.substr(0, head_end);
            std::string lower = seen.headers;
            for (auto &c : lower) c = (char)tolower((unsigned char)c);
            size_t at = lower.find("content-length:");
            if (at != std::string::npos) length = std::stoul(lower.substr(at + 15));
            if (lower.find("expect: 100-continue") != std::string::npos && !continued) {
                s->write_all("HTTP/1.1 100 Continue\r\n\r\n");
                continued = true;
            }
        }
        if (head_end != std::string::npos && data.size() >= head_end + 4 + length) break;
        long n = s->read(buf, sizeof buf);
        if (n <= 0) return;
        data.append(buf, (size_t)n);
    }
    seen.request_line = data.substr(0, data.find("\r\n"));
    seen.body = data.substr(head_end + 4, length);
    auto body = Value::parse(seen.body);
    std::string answer = reply(body ? *body : Value());
    s->write_all("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(answer.size()) +
                 "\r\nConnection: close\r\n\r\n" + answer);
}

// The candidate a well-behaved model returns: the solver plan, with the request's id and digest.
static Value keep_solver_plan(const Value &request) {
    return obj({{"schema_version", 1}, {"type", "advisor_candidate"}, {"request_id", request["request_id"]},
                {"snapshot_sha256", request["snapshot_sha256"]}, {"plan", request["solver_plan"]}, {"explanation", "Keep the solver plan."}});
}

TEST(api_advisor_speaks_chat_completions_and_responses_to_any_endpoint) {
    std::string error;
    auto listener = sys::Listener::bind("127.0.0.1:18731", &error);
    CHECK_MSG(listener != nullptr, error);
    if (!listener) return;
    std::string base = "http://" + listener->local_addr() + "/v1";
    std::string line = studio_request().dump() + "\n";

    // Chat Completions to a keyless local server (Ollama, vLLM, LM Studio...)
    FakeApi chat;
    std::thread server([&] {
        serve_once(*listener, chat, [](const Value &body) {
            auto request = Value::parse(body["messages"].items().at(1)["content"].str_or(""));
            Value content = request ? keep_solver_plan(*request) : Value();
            return obj({{"id", "chatcmpl-fixture"}, {"model", body["model"]},
                        {"choices", arr({obj({{"index", 0}, {"finish_reason", "stop"},
                                              {"message", obj({{"role", "assistant"}, {"refusal", Value()}, {"content", content.dump()}})}})})},
                        {"usage", obj({{"prompt_tokens", 10}, {"completion_tokens", 5}, {"total_tokens", 15}})}}).dump();
        });
    });
    std::istringstream in(line);
    std::ostringstream out;
    int code = openai::run({"studio", "advisor-api", "--api", "chat", "--base-url", base, "--model", "local-model", "--key-env", ""}, in, out);
    server.join();
    auto result = Value::parse(out.str());
    CHECK(code == 0);
    CHECK_MSG(result && (*result)["type"] == "plan", out.str());
    CHECK(starts_with(chat.request_line, "POST /v1/chat/completions "));
    CHECK(chat.headers.find("Authorization") == std::string::npos);  // --key-env '': no key is sent
    auto sent = Value::parse(chat.body);
    CHECK(sent && (*sent)["model"] == "local-model" && (*sent)["response_format"]["type"] == "json_schema");
    CHECK(result && (*result)["api"]["provider"] == listener->local_addr() && (*result)["api"]["usage"]["total_tokens"].u64_or(0) == 15);

    // The Responses API with a key taken from the variable named by --key-env
#ifdef _WIN32
    _putenv_s("MEMGOV_TEST_AI_KEY", "fixture-key");
#else
    setenv("MEMGOV_TEST_AI_KEY", "fixture-key", 1);
#endif
    FakeApi responses;
    std::thread server2([&] {
        serve_once(*listener, responses, [](const Value &body) {
            auto request = Value::parse(body["input"].str_or(""));
            Value content = request ? keep_solver_plan(*request) : Value();
            return obj({{"id", "resp-fixture"}, {"status", "completed"}, {"model", body["model"]},
                        {"output", arr({obj({{"type", "message"}, {"content", arr({obj({{"type", "output_text"}, {"text", content.dump()}})})}})})}}).dump();
        });
    });
    std::istringstream in2(line);
    std::ostringstream out2;
    code = openai::run({"studio", "advisor-api", "--base-url", base, "--model", "some-model", "--key-env", "MEMGOV_TEST_AI_KEY"}, in2, out2);
    server2.join();
#ifdef _WIN32
    _putenv_s("MEMGOV_TEST_AI_KEY", "");
#else
    unsetenv("MEMGOV_TEST_AI_KEY");
#endif
    result = Value::parse(out2.str());
    CHECK_MSG(code == 0 && result && (*result)["type"] == "plan", out2.str());
    CHECK(starts_with(responses.request_line, "POST /v1/responses "));
    CHECK(responses.headers.find("Bearer fixture-key") != std::string::npos);
    CHECK(out2.str().find("fixture-key") == std::string::npos);  // the key never comes back out

    // A refused or truncated chat answer is a rejection, never a plan
    FakeApi refused;
    std::thread server3([&] {
        serve_once(*listener, refused, [](const Value &) {
            return obj({{"choices", arr({obj({{"finish_reason", "stop"}, {"message", obj({{"refusal", "no"}, {"content", Value()}})}})})}}).dump();
        });
    });
    std::istringstream in3(line);
    std::ostringstream out3;
    openai::run({"studio", "advisor-api", "--api", "chat", "--base-url", base, "--model", "local-model", "--key-env", ""}, in3, out3);
    server3.join();
    result = Value::parse(out3.str());
    CHECK_MSG(result && (*result)["type"] == "error", out3.str());
}

// ---------------------------------------------------------------- solver

static std::pair<Outcome, Outcome> solve_with_grid(const Observation &o, const Settings &s) {
    Outcome grid = optimize(o, s);
    auto milp = solve(o, s, SolverConfig{}, &grid.best);
    if (!milp) throw Failure{milp.error()};
    return {grid, milp.value()};
}

TEST(quiet_system_changes_nothing_but_loosens_tiers) {
    auto o = obs(800, 900, 750, {proc_(1, "cluster", Class::Critical, flat(6)), proc_(2, "nav-cache", Class::Normal, flat(1)),
                                 proc_(3, "media-indexer", Class::Background, flat(20))});
    auto out = solve(o, Settings{}, SolverConfig{}, nullptr);
    CHECK(out && out.value().best.caps.empty());
    CHECK(out.value().best.tier_normal == 950 && out.value().best.tier_background == 850);
    CHECK(out.value().stats["status"] == "optimal");
}

TEST(a_leak_gets_a_budget_and_the_reserve_holds) {
    auto o = obs(724, 900, 750, {proc_(1, "cluster", Class::Critical, flat(6)), proc_(3, "media-indexer", Class::Background, leak(50, 20))});
    auto out = solve(o, Settings{}, SolverConfig{}, nullptr);
    CHECK(out);
    CHECK(out.value().best_result.min_free >= 128.0 * MIB);
    CHECK(out.value().best_result.deficit_mib_s[0] == 0.0);
    CHECK(out.value().best_result.cost < out.value().current_result.cost);
}

static Observation spike_case() {
    Series spike;
    for (int i = 0; i < 32; i++) spike.push_back({i * 0.5, (i / 8) % 2 == 0 ? 121.0 : 1.0});
    return obs(1024.0 - 300.0 - 40.0 - 60.0 - 1.0 - 6.0, 900, 750,
               {proc_(1, "cluster", Class::Critical, flat(6)), proc_(2, "nav-cache", Class::Normal, spike),
                proc_(3, "media-indexer", Class::Background, leak(40, 12)), proc_(4, "telemetry-logger", Class::Background, leak(60, 6))});
}

TEST(milp_is_never_worse_than_the_grid_it_starts_from) {
    auto [grid, milp] = solve_with_grid(spike_case(), Settings{});
    CHECK(milp.best_result.cost <= grid.best_result.cost + 1e-6);
}

TEST(a_leak_held_at_its_budget_keeps_the_budget) {
    Series s;
    for (int i = 0; i < 32; i++) s.push_back({i * 0.5, std::min(600.0 + 5.0 * i * 0.5, 644.0)});
    auto p = proc_(7, "hmi-app", Class::Normal, s);
    p.cap = (uint64_t)(643.75 * MIB);
    p.cap_reason = "remote";
    auto o = obs(1024.0 - 220.0 - 48.0 - 644.0, 950, 850, {proc_(1, "cluster", Class::Critical, flat(1)), proc_(2, "camera-pipeline", Class::Critical, flat(48)), p});
    o.crit_exit_pct = 15.0;
    auto out = solve(o, Settings{30, o.reserve(128.0 * MIB)}, SolverConfig{}, nullptr);
    CHECK(out && out.value().best.cap_for(7) != std::optional<uint64_t>(0));
}

TEST(never_caps_critical_or_rule_capped_processes) {
    auto ruled = proc_(5, "plugin-host", Class::Background, leak(80, 10));
    ruled.cap = (uint64_t)(81.0 * MIB);
    ruled.cap_reason = "leak";
    auto o = obs(300, 900, 750, {proc_(1, "cluster", Class::Critical, leak(100, 8)), ruled, proc_(4, "ota-update", Class::Background, flat(400))});
    auto out = solve(o, Settings{}, SolverConfig{}, nullptr);
    CHECK(out && !out.value().best.cap_for(1) && !out.value().best.cap_for(5));
}

TEST(milp_objective_tracks_the_simulation) {
    auto o = obs(724, 900, 750, {proc_(1, "cluster", Class::Critical, flat(6)), proc_(3, "media-indexer", Class::Background, leak(50, 20)),
                                 proc_(2, "nav-cache", Class::Normal, flat(30))});
    Settings s;
    SolverConfig fine_cfg;
    fine_cfg.step_s = 1;
    // At full resolution (1 s points) the MILP models the simulation closely.
    auto fine = solve(o, s, fine_cfg, nullptr).value();
    double sim = simulate(o, fine.models, fine.best, s, fine.current).cost, objective = fine.stats["objective"].f64_or(NAN);
    CHECK(std::fabs(objective - sim) <= 0.1 * std::max(sim, 10.0) + 5.0);
    // The default 3 s points trade accuracy for speed; the simulation still scores the plan.
    auto coarse = solve(o, s, SolverConfig{}, nullptr).value();
    sim = simulate(o, coarse.models, coarse.best, s, coarse.current).cost;
    objective = coarse.stats["objective"].f64_or(NAN);
    CHECK(std::fabs(objective - sim) <= 0.35 * std::max(sim, 10.0) + 5.0);
}

TEST(forty_processes_solve_within_the_time_limit_and_never_lose_to_the_warm_start) {
    std::vector<ProcObs> procs{proc_(1, "cluster", Class::Critical, flat(6))};
    for (int i = 0; i < 40; i++)
        procs.push_back(proc_(100 + i, sfmt("app-%d", i), i % 3 == 0 ? Class::Normal : Class::Background, leak(4.0 + i % 7, (i % 4) * 0.6)));
    auto o = obs(1024.0 - 520.0, 900, 750, procs);
    SolverConfig sc;
    Outcome grid = optimize(o, Settings{});
    auto t = steady_clock::now();
    auto out = solve(o, Settings{}, sc, &grid.best);
    CHECK(duration<double>(steady_clock::now() - t).count() < sc.time_limit_s + 1.0);
    CHECK(out && out.value().stats["decided"] == 40);
    CHECK(out.value().best_result.cost <= grid.best_result.cost + 1e-6);
}

TEST(milp_never_loses_to_the_grid_on_the_preloaded_cases) {
    for (auto &c : bench::run()) {
        const Value &rows = c["rows"];
        auto grid = rows[1]["cost"].as_f64(), milp = rows[2]["cost"].as_f64();
        CHECK_MSG(grid && milp && *milp <= *grid, c["case"].dump() + ": " + rows[2].dump());
        CHECK(rows[2]["critical_deficit_mib_s"].f64_or(1e9) <= rows[1]["critical_deficit_mib_s"].f64_or(0));
    }
}

// The cases themselves do not depend on the solver: the current policy and the grid score exactly as
// they did in the archived bench (docs/sessions/bench.md). In forty-apps the processes hold more than
// the RAM left, so free RAM starts at 0 (a negative double cast to an integer would be undefined).
TEST(preloaded_cases_score_as_archived) {
    const std::map<std::string, std::pair<double, double>> archived{
        {"quiet", {7.5, 4.0}},           {"fast-leak", {4167.5, 2323.5}},  {"slow-leak", {7.5, 4.0}},
        {"leak-and-ota", {129307.5, 122353.5}}, {"two-growers", {4992.5, 1851.0}}, {"spike-full-bg", {0.0, 0.0}},
        {"twelve-apps", {59541.0, 30641.8}}, {"forty-apps", {261478.5, 259665.3}}};
    size_t seen = 0;
    for (auto &c : bench::run()) {
        auto want = archived.find(c["case"].str_or(""));
        if (want == archived.end()) continue;
        seen++;
        const Value &rows = c["rows"];
        auto near = [](std::optional<double> v, double x) { return v && std::fabs(*v - x) < 0.05; };
        CHECK_MSG(near(rows[0]["cost"].as_f64(), want->second.first) && near(rows[1]["cost"].as_f64(), want->second.second),
                  c["case"].dump() + ": " + rows[0]["cost"].dump() + " / " + rows[1]["cost"].dump());
    }
    CHECK(seen == archived.size());
}

// ---------------------------------------------------------------- the manual (paid) external advisor

static Value mk_sample() {
    return J(R"({"type":"sample","governor_start_ns":5,"t_ns":100,"dry_run":false,"level":"ok","free":536870912,"total":1073741824,
        "control":{"lease":true,"holder":"ai-live"},"tiers":{"normal":900,"background":750},
        "procs":[{"pid":7,"start_ns":10,"name":"cache","class":"normal","protected":0,"cap":0,"cap_reason":"none","private":4194304}]})");
}
static std::shared_ptr<Shared> mk_shared() {
    auto a = std::make_shared<const Args>(parse_args_from({"studio", "live", "--advisor-command", R"(["unused-external-command"])"}));
    auto s = new_shared(StoreStatus{}, a, Value::object());
    manual::observe(*s, mk_sample()); // archived advisor harness only
    s->ingest(mk_sample().dump());
    return s;
}
static void healthy(Shared &s) {
    for (int requests = 1; requests <= 5; requests++) {
        auto rec = obj({{"type", "event"}, {"kind", "report"}, {"pid", 7},
                        {"items", obj({{"health", 1}, {"requests", requests}, {"failures", 0}, {"p99_us", 100}, {"rps_milli", 10000}})}});
        manual::observe(s, rec); // archived advisor harness only
        s.ingest(rec.dump());
    }
}
static void pending(Shared &s) {
    std::lock_guard<std::mutex> g(s.manual_m);
    s.manual.sent = ManualAdvisor::Sent{9, manual::identity(mk_sample(), false).value(), Plan::keep(900, 750), sys::Clock::now(), false, false, 100};
}
static std::string manual_status(Shared &s) {
    std::lock_guard<std::mutex> g(s.manual_m);
    return s.manual.status_;
}

TEST(explicit_request_is_gated_and_never_automatically_queued) {
    auto s = mk_shared();
    CHECK(!s->manual.pending);
    CHECK(!manual::request(*s));
    healthy(*s);
    s->optimizer_on = false;
    CHECK(contains(manual::request(*s).error(), "Planning"));
    s->optimizer_on = true;
    CHECK(manual::request(*s));
    CHECK(!manual::request(*s));
    uint64_t generation = s->manual.generation;
    manual::cancel(*s);
    CHECK(!s->manual.pending && s->manual.requests == 0 && s->manual.generation > generation);
}

TEST(legacy_scenarios_cannot_trigger_a_paid_request) {
    auto s = mk_shared();
    healthy(*s);
    s->scenario_running = true;
    CHECK(contains(manual::request(*s).error(), "scenario"));
    CHECK(!s->manual.pending && s->manual.requests == 0);
}

TEST(pid_reuse_and_stale_health_block_a_new_request) {
    auto s = mk_shared();
    healthy(*s);
    s->manual.health.at(7).at = sys::Clock::now() - seconds(3);
    CHECK(!manual::request(*s));
    Value next = mk_sample();
    next["procs"].as_array_mut()->at(0)["start_ns"] = Value(11);
    manual::observe(*s, next);
    s->ingest(next.dump());
    CHECK(s->manual.health.empty());
    CHECK(!manual::request(*s));
}

TEST(confirmation_requires_new_matching_sample_and_reply_in_either_order) {
    for (bool sample_first : {false, true}) {
        auto s = mk_shared();
        pending(*s);
        Value ack = J(R"({"type":"reply","cmd":"live-plan","request_id":9,"result":0,"applied":true})");
        Value next = mk_sample();
        next["t_ns"] = Value(101);
        manual::observe(*s, sample_first ? next : ack);
        CHECK(manual_status(*s) != "confirmed");
        manual::observe(*s, sample_first ? ack : next);
        CHECK(manual_status(*s) == "confirmed");
    }
    auto s = mk_shared();
    pending(*s);
    manual::observe(*s, J(R"({"type":"reply","request_id":9,"result":0,"applied":true})"));
    Value reused = mk_sample();
    reused["t_ns"] = Value(101);
    reused["procs"].as_array_mut()->at(0)["start_ns"] = Value(11);
    manual::observe(*s, reused);
    CHECK(manual_status(*s) != "confirmed");
    manual::observe(*s, mk_sample());
    CHECK(manual_status(*s) != "confirmed");
}

TEST(unhealthy_trial_releases_lease_and_stops_planning) {
    auto s = mk_shared();
    healthy(*s);
    auto q = std::make_shared<sys::LineQueue>();
    s->cmd = q;
    s->manual.trial = ManualAdvisor::Trial{manual::identity(mk_sample(), false).value(), 128ull << 20, s->manual.health, {}};
    s->manual.health.at(7).failures = 1;
    manual::monitor(*s);
    CHECK(!s->optimizer_on);
    CHECK(q->try_recv() == std::optional<std::string>("lease 0 holder=ai-live mode=solver"));
    CHECK(manual_status(*s) == "rollback_requested");
}

TEST(replacing_a_trial_requires_explicit_policy_withdrawal) {
    auto s = mk_shared();
    healthy(*s);
    auto q = std::make_shared<sys::LineQueue>();
    s->cmd = q;
    s->manual.trial = ManualAdvisor::Trial{manual::identity(mk_sample(), false).value(), 128ull << 20, s->manual.health, {}};
    CHECK(contains(manual::request(*s).error(), "Cancel"));
    {
        std::lock_guard<std::mutex> action(s->planning_action);
        manual::withdraw(*s);
    }
    CHECK(q->try_recv() == std::optional<std::string>("lease 0 holder=ai-live mode=solver"));
    CHECK(!s->manual.trial);
    CHECK(manual::request(*s));
}

TEST(cheaper_forecast_cannot_trade_away_class_service) {
    SimResult baseline;
    baseline.cost = 100.0;
    baseline.min_free = 1000.0;
    SimResult candidate = baseline;
    candidate.cost = 50.0;
    CHECK(manual::service_preserved(candidate, baseline));
    candidate.budget_mib_s[2] = 1.0;
    CHECK(!manual::service_preserved(candidate, baseline));
    candidate.budget_mib_s[2] = 0.0;
    candidate.min_free = 900.0;
    CHECK(!manual::service_preserved(candidate, baseline));
}

TEST(ties_and_tiny_forecast_changes_are_rejected) {
    CHECK(!manual::improves(0.0, 0.0));
    CHECK(!manual::improves(95.0, 100.0));
    CHECK(manual::improves(80.0, 100.0));
}

TEST(identity_includes_start_time_and_ownership) {
    Value before = mk_sample(), after = before;
    after["procs"].as_array_mut()->at(0)["start_ns"] = Value(11);
    CHECK(manual::identity(before, true).value() != manual::identity(after, true).value());
    after = before;
    after["procs"].as_array_mut()->at(0)["cap_reason"] = Value("pressure");
    CHECK(manual::identity(before, true).value() != manual::identity(after, true).value());
}

TEST(atomic_plan_keeps_identity_and_rejects_rule_caps_or_underflow) {
    Value s = mk_sample();
    Plan p = Plan::keep(900, 750);
    p.caps.push_back({7, 4194304});
    CHECK(ends_with(manual::command(s, p, 134217728, 1).value(), "7:10:0:4194304:1"));
    p.caps[0].second = 1;
    CHECK(!manual::command(s, p, 1, 1));
    p.caps[0].second = 4194304;
    s["procs"].as_array_mut()->at(0)["cap"] = Value(5000000);
    s["procs"].as_array_mut()->at(0)["cap_reason"] = Value("pressure");
    CHECK(!manual::command(s, p, 1, 1));
}

// ---------------------------------------------------------------- studio: arguments, SSH, HTTP

TEST(ssh_keeps_port_identity_and_pinned_host_file_as_arguments) {
    Args a = parse_args_from({"studio", "live", "--port", "2232", "--identity", "C:/manual keys/id_ed25519", "--known-hosts", "C:/manual keys/known_hosts"});
    auto c = ssh_command(a, "root", "127.0.0.1", "/tmp/manual/memgovctl stream --commands");
    auto pair = [&](const char *x, const char *y) {
        for (size_t i = 0; i + 1 < c.size(); i++)
            if (c[i] == x && c[i + 1] == y) return true;
        return false;
    };
    auto has = [&](const std::string &x) { return std::find(c.begin(), c.end(), x) != c.end(); };
    CHECK(pair("-i", "C:/manual keys/id_ed25519"));
    CHECK(pair("-p", "2232"));
    CHECK(has("UserKnownHostsFile=\"C:/manual keys/known_hosts\""));
    CHECK(has("StrictHostKeyChecking=yes") && !has("StrictHostKeyChecking=no"));
}

TEST(tactical_advisor_commands_are_retired_before_any_connection) {
    CHECK(run_studio({"studio", "advisor-api"}) == 2);
    CHECK(run_studio({"studio", "advisor-openai"}) == 2);
    CHECK(run_studio({"studio", "advisor-ml"}) == 2);
    CHECK(run_studio({"studio", "advisor-mock"}) == 2);
    CHECK(run_studio({"studio", "live", "--host", "invalid", "--advisor", "ml"}) == 2);
    CHECK(run_studio({"studio", "live", "--advisor-command", "[]"} ) == 2);
    auto a = std::make_shared<const Args>(parse_args_from({"studio", "live"}));
    auto s = new_shared(StoreStatus{}, a, Value::object());
    CHECK(s->ctl.ladder.active == Level::Solver);
    CHECK(!apply_fault(*s, "advisor-hang"));
    CHECK(!s->ctl.advisor);
}

TEST(external_command_preserves_spaces_and_stays_off_the_probe_ladder) {
    Args a = parse_args_from({"studio", "live", "--advisor-command", R"(["C:/Program Files/memgov/memgov-studio.exe","advisor-openai","--out","C:/my sessions/ai"])"});
    CHECK(a.advisor_command && (*a.advisor_command)[0] == "C:/Program Files/memgov/memgov-studio.exe" && (*a.advisor_command)[3] == "C:/my sessions/ai");
    CHECK(a.advisor_deadline_ms == 30000);
    CHECK(std::string(lease_holder(a)) == "ai-live");
    auto s = new_shared(StoreStatus{}, std::make_shared<const Args>(a), Value::object());
    CHECK(!s->ctl.advisor);
    Value c = s->control_json();
    CHECK(c["external_advisor"]["requests"] == 0);
    CHECK(c["external_advisor"]["status"] == "paused");
}

TEST(paid_actions_require_same_origin_and_json) {
    CHECK(http::same_origin("POST / HTTP/1.1\r\nHost: 127.0.0.1:8765\r\nOrigin: http://127.0.0.1:8765\r\n"));
    CHECK(!http::same_origin("POST / HTTP/1.1\r\nHost: 127.0.0.1:8765\r\nOrigin: https://attacker.example\r\n"));
    CHECK(!http::same_origin("POST / HTTP/1.1\r\nHost: 127.0.0.1:8765\r\nOrigin: null\r\n"));
    CHECK(!http::same_origin("POST / HTTP/1.1\r\nHost: rebound.example:8765\r\nOrigin: http://rebound.example:8765\r\n"));
    CHECK(!http::advisor_action("POST / HTTP/1.1\r\nContent-Type: text/plain\r\n", "once"));
    CHECK(http::advisor_action("POST / HTTP/1.1\r\nContent-Type: application/json\r\n", R"({"action":"once"})").value() == "once");
}

// ---------------------------------------------------------------- sessions and reports

TEST(utc_stamp_matches_known_dates) {
    CHECK(utc_stamp(0) == "19700101-000000");
    CHECK(utc_stamp(1798502400) == "20261229-000000");
    CHECK(utc_stamp(951782400 + 3723) == "20000229-010203");  // leap day
}

TEST(records_stream_and_exact_csv) {
    fs::path base = temp_dir("studio-test");
    std::string err;
    auto r = Recorder::create(base, "unit test", obj({{"tool", "test"}}), &err);
    CHECK_MSG(r, err);
    std::string line = R"({"type":"sample","seq":5,"t_ns":123456789012,"total":1073278976,"free":885141504,"level":"ok","dry_run":false,"tiers":{"normal":900,"background":750},"memgov":{"cpu_ns":42,"private":3047424},"procs":[{"pid":7,"name":"a,b","class":"background","private":10485761,"cap":0,"tier":750,"leak":0,"protected":0}]})";
    CHECK(r->write(line, J(line)));
    CHECK(r->finish(Value::object()));
    std::string sys_csv, procs;
    CHECK(sys::read_file(r->dir / "system.csv", sys_csv) && ends_with(sys_csv, "123456789012,5,1073278976,885141504,ok,0,900,750,42,3047424\n"));
    CHECK(sys::read_file(r->dir / "processes.csv", procs) && contains(procs, "123456789012,5,7,\"a,b\",background,10485761,0,750,0,0\n"));
    std::vector<std::string> back;
    CHECK(read_stream(sys::path_str(r->dir), back, &err) && back == std::vector<std::string>{line});
    CHECK(ends_with(base_name(sys::path_str(r->dir)), "-unit-test"));
    std::error_code ec;
    fs::remove_all(base, ec);
}

TEST(keeps_exact_lines_and_pages_by_index) {
    Store s{StoreStatus{}};
    for (int i = 0; i < 5; i++) {
        std::string line = sfmt("{\"type\":\"sample\",\"seq\":%d,\"t_ns\":%d}\n", i, 1000 + i);
        s.push(line, J(line));
    }
    size_t next = 0;
    auto recs = s.after(2, 2, next);
    CHECK((recs == std::vector<std::string>{"{\"type\":\"sample\",\"seq\":2,\"t_ns\":1002}", "{\"type\":\"sample\",\"seq\":3,\"t_ns\":1003}"}));
    CHECK(next == 4 && s.latest_t_ns() == 1004 && s.samples.size() == 5);
    auto rest = s.after(next, 100, next);
    CHECK(rest.size() == 1 && next == 5);
}

TEST(nearest_rank_percentiles) {
    std::vector<uint64_t> v{10, 20, 30, 40, 50, 60, 70, 80, 90, 100};
    CHECK(detail::pct(v, 0.5) == std::optional<uint64_t>(50));
    CHECK(detail::pct(v, 0.99) == std::optional<uint64_t>(100));
    CHECK(!detail::pct({}, 0.5));
}

TEST(platform_comes_from_memgov_and_legacy_sessions_read_not_recorded) {
    fs::path dir = temp_dir("report-platform");
    std::string d = sys::path_str(dir);
    Value sample = J(R"({"type":"sample","t_ns":1000000000,"total":1000,"free":600,"level":"ok","dry_run":false,"procs":[]})");
    sys::write_file(dir / "stream.ndjson", ndjson({J(R"({"type":"hello","interval_ms":500})"), sample}));
    sys::write_file(dir / "meta.json", R"({"tool":"memgov-studio","target":"root@192.168.56.101:22"})");
    auto s = summarize(d).value();
    CHECK(s["platform"]["detected"] == "not recorded" && s["target_profile"] == "not recorded");
    std::string probe_text;
    CHECK(sys::read_file(fs::u8path(repo("tests/fixtures/platform/live-qemu-tcg-epyc-2026-12-09.json")), probe_text));
    Value hello = obj({{"type", "hello"}, {"interval_ms", 500}, {"platform", J(probe_text)}});
    sys::write_file(dir / "stream.ndjson", ndjson({hello, sample}));
    sys::write_file(dir / "meta.json", R"({"tool":"memgov-studio","target_profile":"qemu"})");
    s = summarize(d).value();
    CHECK(s["platform"]["detected"] == "qemu" && s["platform"]["cpu"] == "AMD EPYC Processor" && s["target_profile"] == "qemu");
    CHECK(contains(s["platform"]["reasons"][0].str_or(""), "two independent sources"));
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST(reaction_latency_counts_only_kernel_triggers_and_cpu_adds_up_each_lifetime) {
    fs::path dir = temp_dir("report-test");
    auto sample = [](uint64_t t, uint64_t pid, uint64_t cpu, uint64_t free) {
        return obj({{"type", "sample"}, {"t_ns", (unsigned long long)t}, {"total", 1000}, {"free", (unsigned long long)free}, {"level", "ok"},
                    {"dry_run", false}, {"memgov", obj({{"pid", (unsigned long long)pid}, {"cpu_ns", (unsigned long long)cpu}, {"private", 1}})},
                    {"procs", J(R"([{"pid":7,"name":"a","class":"background","private":300,"protected":0},
                                    {"pid":8,"name":"b","class":"critical","private":100,"protected":0}])")}});
    };
    sys::write_file(dir / "stream.ndjson",
                    ndjson({J(R"({"type":"hello","interval_ms":500})"), sample(1000000000, 1, 100, 600), sample(1500000000, 1, 300, 500),
                            sample(2000000000, 2, 50, 450), sample(2500000000, 2, 90, 550),  // memgov restarted
                            J(R"({"type":"decision","t_ns":1,"trigger":"tick","action":"tier","latency_ns":9000000})"),
                            J(R"({"type":"decision","t_ns":2,"trigger":"free_trigger","action":"cap","latency_ns":40000})"),
                            J(R"({"type":"decision","t_ns":3,"trigger":"growth_trigger","action":"cap","latency_ns":60000})")}));
    auto s = summarize(sys::path_str(dir)).value();
    CHECK(s["reaction_decisions"] == 2 && s["reaction_latency_max_ns"] == 60000 && s["decision_latency_max_ns"] == 9000000);
    CHECK(s["memgov_cpu_ns"] == 240 && s["memgov_lifetimes"] == 2);
    CHECK(s["peak_used_bytes"] == 550 && s["peak_noncritical_private_bytes"] == 300);
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST(forecast_error_compares_the_prediction_with_the_window_that_followed) {
    fs::path dir = temp_dir("forecast-test");
    const uint64_t S = 1000000000ull;
    std::vector<Value> lines{J(R"({"type":"hello","interval_ms":500})")};
    for (uint64_t i = 0; i < 80; i++)
        lines.push_back(obj({{"type", "sample"}, {"t_ns", (unsigned long long)(S * i)}, {"total", 1000}, {"free", i == 20 ? 300 : 500}, {"level", "ok"},
                             {"dry_run", false}, {"memgov", obj({{"pid", 1}, {"cpu_ns", (unsigned long long)i}})}, {"procs", Value::array()}}));
    // at t=10 s it predicted 400 free at worst; the next 30 s went down to 300 -> +100 optimistic
    lines.push_back(J(R"({"type":"optimizer","t_ns":10000000000,"horizon_s":30,"predicted":{"current":{"min_free":400},"best":{"min_free":450}},"proposals":[]})"));
    // at t=40 s a proposal was sent, so the best plan counts: 450 predicted vs 500 measured -> -50
    lines.push_back(J(R"({"type":"optimizer","t_ns":40000000000,"horizon_s":30,"predicted":{"current":{"min_free":100},"best":{"min_free":450}},"proposals":[{"verdict":"sent"}]})"));
    // too close to the end: skipped
    lines.push_back(J(R"({"type":"optimizer","t_ns":70000000000,"horizon_s":30,"predicted":{"current":{"min_free":1}},"proposals":[]})"));
    sys::write_file(dir / "stream.ndjson", ndjson(lines));
    auto s = summarize(sys::path_str(dir)).value();
    CHECK(s["forecast_checks"] == 2 && s["forecast_abs_error_median_bytes"] == 50 && s["forecast_abs_error_p90_bytes"] == 100);
    CHECK(s["forecast_bias_median_bytes"] == -50);
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST(incomplete_or_contradictory_counters_cannot_be_scored) {
    Value stream = J(R"({"frames":10, "alloc_fail":0, "late":1, "missed":1})");
    for (const char *log : {"@@C frames=10", "cluster: done frames=11 missed=0 alloc_fail=0 late=0", "cluster: done frames=11 missed=3 alloc_fail=0 late=3",
                            "cluster: done frames=11 missed=2 alloc_fail=0 late=1", "cluster: done frames=11 missed=0 alloc_fail=0"})
        CHECK_MSG(!detail::terminal_counters(log, stream), log);
}

TEST(recorded_cockpit_and_controller_restart_match_the_workload) {
    struct Row {
        const char *dir;
        int attempted, on_time, streamed;
    };
    for (Row r : {Row{"cockpit-baseline", 3570, 1742, 3570}, Row{"cockpit-managed", 3574, 3450, 3574}, Row{"fallback-drill-managed", 5250, 5065, 4214}}) {
        auto s = summarize(repo(std::string("docs/sessions/battery/") + r.dir)).value();
        CHECK_MSG(s["cluster_frames"] == r.attempted && s["cluster_frames_on_time"] == r.on_time && s["cluster_stream_frames"] == r.streamed, r.dir);
        CHECK(s["cluster_counter_source"] == "cluster.log");
    }
}

TEST(services_and_the_reclaim_ledger_are_read_and_checked) {
    fs::path dir = temp_dir("elastic-test");
    std::string d = sys::path_str(dir);
    auto line = [](const char *name, int req, const char *on) {
        return sfmt("@@S t_ns=1\n{\"service\":\"%s\",\"requests\":%d,\"expected_requests\":450,\"on_time\":%d,\"late\":0,\"on_time_percent\":%s,"
                    "\"checksum\":77,\"peak_cache_bytes\":201326592,\"p99_us\":900,\"max_us\":1200,\"alloc_fails\":0,\"grants\":6,\"denied\":0,"
                    "\"reclaims\":5,\"released_bytes\":100}\n",
                    name, req, req, on);
    };
    sys::write_file(dir / "map-tiles.log", line("map-tiles", 450, "100.0"));
    sys::write_file(dir / "media-thumbs.log", line("media-thumbs", 449, "98.5"));
    sys::write_file(dir / "cluster.log", "cluster: done frames=1\n");
    std::vector<Value> recs{J(R"({"type":"event","kind":"grant_request","id":1})"), J(R"({"type":"event","kind":"reclaim_request","id":1,"asked":100})"),
                            J(R"({"type":"event","kind":"reclaim_ack","id":1,"asked":100,"acked":100,"observed":90,"credited":90,"refused":false,"ms":1.5})"),
                            J(R"({"type":"event","kind":"reclaim_ack","id":2,"released":5,"stale":true})"),
                            J(R"({"type":"event","kind":"grant","id":1,"granted":90,"credited":90,"wait_ms":2})"),
                            J(R"({"type":"event","kind":"grant_denied","id":3})")};
    auto r = detail::elastic_summary(d, recs);
    CHECK_MSG(r, r.error());
    Value m(r.value());
    CHECK(m["tile_services"] == 2 && m["tile_services_incomplete"] == 1);  // media-thumbs served 449 of 450
    CHECK(m["tile_min_on_time_percent"] == 98.5 && m["tile_on_time_percent"]["map-tiles"] == 100.0);
    CHECK(m["reclaim_acks"] == 1 && m["reclaim_stale_acks"] == 1);  // the stale one is counted apart
    CHECK(m["reclaim_credited_bytes"] == 90 && m["reclaim_over_credit"] == 0);
    CHECK(m["grants_after_reclaim"] == 1 && m["grants_denied"] == 1);
    auto bad = detail::elastic_summary(d, {J(R"({"type":"event","kind":"reclaim_ack","id":1,"acked":50,"observed":90,"credited":60})")});
    CHECK(bad && Value(bad.value())["reclaim_over_credit"] == 1);
    sys::write_file(dir / "broken.log", "{\"service\":\"x\",\"requests\":1}\n");
    CHECK_MSG(!detail::elastic_summary(d, recs), "a service line without its counters is an error, not a zero");
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST(private_ratio_needs_equal_work_and_independent_pid_samples_inside_each_hold) {
    auto log = [](const char *strategy, int pid, int capacity) {
        return obj({{"strategy", strategy}, {"pid", pid}, {"bytes", 1048576}, {"crc32", 123}, {"buffer_bytes", capacity},
                    {"resident_from_ns", 10}, {"resident_until_ns", 20}, {"service_ns", 5}});
    };
    Value whole = log("whole", 1, 1048576), stream = log("stream", 2, 262144);
    auto s = [](int t, int priv) {
        return obj({{"t_ns", t}, {"total", 16777216}, {"free", 4194304},
                    {"procs", arr({obj({{"name", "ota-whole"}, {"class", "background"}, {"pid", 1}, {"private", 2097152}}),
                                   obj({{"name", "ota-stream"}, {"class", "background"}, {"pid", 2}, {"private", priv}})})}});
    };
    Value a = s(10, 524288), b = s(19, 524288), outside = s(20, 8388608);
    auto result = detail::ota_compare(whole, stream, {&a, &b, &outside});
    CHECK_MSG(result, result.error());
    CHECK(result.value()["private_factor"] == 4.0 && result.value()["saved_percent"] == 75.0 && result.value()["saved_bytes"] == 1572864);
    for (auto &[k, v] : std::vector<std::pair<std::string, Value>>{{"bytes", Value(1048575)}, {"crc32", Value(124)}, {"pid", Value(1)}, {"strategy", Value("whole")}}) {
        Value broken = stream;
        broken[k] = v;
        CHECK_MSG(!detail::ota_compare(whole, broken, {&a, &b, &outside}), k);
    }
    CHECK(!detail::ota_compare(whole, stream, {&a, &a, &outside}));
    Value zero = s(19, 0);
    CHECK(!detail::ota_compare(whole, stream, {&a, &zero}));
}

TEST(adaptive_arm_reports_its_limit_and_rejects_impossible_buffers) {
    auto log = [](unsigned long long capacity) {
        return obj({{"strategy", "adaptive"}, {"pid", 3}, {"bytes", 1048576}, {"crc32", 7}, {"buffer_bytes", capacity}, {"resident_from_ns", 10},
                    {"resident_until_ns", 20}, {"service_ns", 5}, {"memgov", "enforcing"}, {"limit_bytes", 2097152}});
    };
    auto s = [](int t, int priv) {
        return obj({{"t_ns", t}, {"total", 16777216}, {"free", 4194304},
                    {"procs", arr({obj({{"name", "ota-adaptive"}, {"class", "background"}, {"pid", 3}, {"private", priv}})})}});
    };
    Value a = s(11, 1300000), b = s(18, 1310000);
    auto arm = detail::ota_arm(log(655360), "adaptive", {&a, &b});
    CHECK_MSG(arm, arm.error());
    CHECK(arm.value()["private_bytes"] == 1310000 && arm.value()["limit_bytes"] == 2097152);
    CHECK(!detail::ota_arm(log(0), "adaptive", {&a, &b}));
    CHECK(!detail::ota_arm(log(2000000), "adaptive", {&a, &b}));  // larger than the image
}

// ---------------------------------------------------------------- scenarios, experiments, capacity

TEST(embedded_battery_parses_and_every_scenario_is_complete) {
    Value b = scenario::load(std::nullopt).value();
    CHECK(b["scenarios"].size() >= 7);
    for (auto &s : b["scenarios"].items()) {
        CHECK_MSG(s["name"].is_string() && s["title"].is_string() && s["seconds"].f64_or(0) > 0.0, s.dump());
        CHECK(s["workloads"].size() > 0 && s["expect"].size() > 0);
    }
    auto names = scenario::all_names(b);
    CHECK(std::find(names.begin(), names.end(), "camera-pipeline") != names.end());
}

TEST(ram_scaling_keeps_the_reference_vm_unchanged_and_scales_marked_sizes) {
    Value b = scenario::load(std::nullopt).value();
    const Value *cockpit = scenario::find(b, "cockpit");
    CHECK(cockpit);
    const uint64_t mib = 1048576;
    for (uint64_t total : {1023 * mib + 600 * 1024, 512 * mib, 1024 * mib}) CHECK(scenario::ram_scale(b, *cockpit, total) == 1.0);
    CHECK(scenario::scale_scenario(b, *cockpit, 1.0) == *cockpit);
    for (const char *name : {"ota-footprint", "ota-budget", "ram-contract"}) CHECK_MSG(scenario::ram_scale(b, *scenario::find(b, name), 7122 * mib) == 1.0, name);
    double k = scenario::ram_scale(b, *cockpit, 7122 * mib);  // the bare-metal AMD laptop
    CHECK(k == 6.95);
    Value s = scenario::scale_scenario(b, *cockpit, k);
    auto args = [&](const char *w) {
        std::vector<std::string> out;
        for (auto &x : s["workloads"].items())
            if (x["name"] == w)
                for (auto &a : x["args"].items()) out.push_back(a.str_or(""));
        return out;
    };
    CHECK((args("media-indexer") == std::vector<std::string>{"--rate-mib", "139", "--seconds", "{seconds}"}));
    CHECK((args("ota-update") == std::vector<std::string>{"--start-s", "25", "--burst-mib", "4170", "--hold-s", "20", "--seconds", "{seconds}"}));
    auto nav = args("nav-cache");
    CHECK((std::vector<std::string>(nav.begin(), nav.begin() + 4) == std::vector<std::string>{"--spike-mib", "1112", "--degraded-mib", "111"}));
    CHECK((args("cluster") == std::vector<std::string>{"--seconds", "{seconds}"}));  // the critical frame buffer keeps its size
    auto expect = [&](const char *m) {
        for (auto &e : s["expect"].items())
            if (e["metric"] == m) return e["value"];
        return Value();
    };
    CHECK(expect("min_free_bytes") == Value(466406605ull) && expect("cluster_frames_lost_to_memory") == Value(0));
    CHECK(s["ram_scale"] == 6.95);
    std::string cmd = scenario::scaled_config_command(b, "memgov-battery.conf", "ram-memgov-battery.conf", k).value();
    CHECK_MSG(contains(cmd, R"($1=="leak.growth_mib" { printf "%s=%.0f\n", $1, $2*6.95; s0=1; next })"), cmd);
    CHECK_MSG(contains(cmd, R"(if (!s0) printf "leak.growth_mib=%.0f\n", 32*6.95;)"), cmd);
    CHECK(ends_with(cmd, "memgov-battery.conf > ram-memgov-battery.conf && cat ram-memgov-battery.conf"));
}

TEST(lookup_and_evaluate_follow_dotted_paths) {
    Value s = J(R"({"cluster_frames_lost_to_memory": 0, "peak_private": {"browser": 128}, "caps_by_process": {"plugin-host": 2}, "failed_allocations": {}, "min_free_bytes": 100})");
    CHECK(scenario::lookup(s, "caps_by_process.plugin-host") == std::optional<double>(2.0));
    CHECK(scenario::lookup(s, "caps_by_process.browser") == std::optional<double>(0.0));  // missing inside a map: none happened
    CHECK(!scenario::lookup(s, "no_such_metric"));
    for (const char *key : {"failed_allocations.browser", "peak_private.absent", "caps_by_process.absent"})
        CHECK_MSG(!scenario::evaluate(s, {obj({{"metric", key}, {"op", "=="}, {"value", 0}})}).first, key);
    CHECK(!scenario::evaluate(s, {}).first);
    CHECK(!scenario::evaluate(s, {J(R"({"metric":"cluster_frames_lost_to_memory","op":"=="})")}).first);
    auto [pass, rows] = scenario::evaluate(s, {J(R"({"metric": "cluster_frames_lost_to_memory", "op": "==", "value": 0})"),
                                               J(R"({"metric": "min_free_bytes", "op": ">=", "value": 200})")});
    CHECK(!pass && rows[0]["pass"] == true && rows[1]["pass"] == false);
}

TEST(workload_commands_detach_and_substitute_seconds) {
    Value sc = J(R"({"seconds": 45, "workloads": [{"name": "browser", "args": ["--pattern", "randomwalk", "--seconds", "{seconds}"], "start_s": 5}]})");
    std::string c = scenario::workload_command(sc, Object{});
    CHECK_MSG(contains(c, "(nohup sh -c 'sleep 5; exec ./browser --pattern randomwalk --seconds 45' > /tmp/memgov-sc-browser.log 2>&1 < /dev/null &)"), c);
}

TEST(a_green_counter_requires_the_right_mode_workload_and_duration) {
    Value sc = J(R"({"seconds":60,"workloads":[{"name":"cluster"}],"expect":[{"metric":"cluster_frames_lost_to_memory","value":0}]})");
    Value good = J(R"({"samples":120,"duration_ns":60000000000, "observed_dry_run":false,"cluster_report_span_ns":58000000000,
        "cluster_counter_source":"cluster.log","peak_private":{"cluster":40},"cluster_frames_lost_to_memory":0})");
    CHECK(scenario::assess(sc, "managed", good).value().first);
    for (auto &[key, value] : std::vector<std::pair<std::string, Value>>{{"observed_dry_run", Value(true)},
                                                                       {"duration_ns", Value(100)},
                                                                       {"cluster_report_span_ns", Value(1000000000)},
                                                                       {"cluster_counter_source", Value("stream")},
                                                                       {"peak_private", Value::object()}}) {
        Value bad = good;
        bad[key] = value;
        CHECK_MSG(!scenario::assess(sc, "managed", bad), key);
    }
}

TEST(rejudges_every_archived_scenario_from_raw_evidence) {
    std::vector<fs::path> roots{fs::u8path(repo("docs/sessions/battery"))};
    for (auto &e : fs::directory_iterator(fs::u8path(repo("docs/sessions/ram"))))
        if (e.is_directory()) roots.push_back(e.path());
    int judged = 0;
    for (auto &root : roots)
        for (auto &e : fs::directory_iterator(root)) {
            if (!e.is_directory()) continue;
            auto r = scenario::verify(sys::path_str(e.path()));
            CHECK_MSG(r, sys::path_str(e.path()) + ": " + r.error());
            CHECK_MSG(r.value()["pass"] == true, r.value().dump());
            judged++;
        }
    CHECK_MSG(judged >= 21, sfmt("only %d archived sessions found", judged));
}

TEST(runs_every_mode_once_per_round_and_balances_start_position) {
    Value sc = J(R"({"ab":true})");
    auto jobs = experiment::schedule(sc, std::nullopt, 2).value();
    CHECK((jobs == std::vector<std::pair<size_t, std::string>>{{1, "baseline"}, {1, "managed"}, {2, "managed"}, {2, "baseline"}}));
    for (auto bad : std::vector<std::vector<std::string>>{{}, {"basline"}, {"managed", "managed"}}) CHECK(!experiment::schedule(sc, bad, 2));
}

TEST(pairs_within_scenario_and_round_even_after_failed_expectations) {
    auto run = [](const char *name, int round, const char *mode, std::optional<double> pct) {
        return obj({{"name", name}, {"round", round}, {"mode", mode}, {"pass", false}, {"summary", obj({{"cluster_on_time_percent", Value(pct)}})}});
    };
    std::vector<Value> results{run("a", 1, "baseline", 70.0), run("b", 1, "managed", 100.0), run("a", 1, "managed", 60.0), run("a", 2, "managed", 99.0),
                               run("a", 2, "baseline", std::nullopt), run("a", 3, "baseline", 30.0), run("a", 3, "managed", 50.0)};
    auto groups = experiment::paired(results);
    CHECK(groups.size() == 1);
    CHECK(groups[0]["complete"] == 2 && groups[0]["attempted"] == 3);
    CHECK(groups[0]["median_delta"] == 5.0 && groups[0]["min_delta"] == -10.0);
    CHECK(groups[0]["pass"].is_null());  // no criterion: reported, not judged
}

TEST(lower_is_better_metrics_give_a_reduction_factor_and_a_criterion) {
    Value spec = J(R"({"metric":"ota_adaptive.private_bytes","better":"lower","min_factor":3,"also":["ota_adaptive.service_ns"]})");
    auto run = [&](int round, const char *mode, std::optional<uint64_t> bytes) {
        Value ota = bytes ? obj({{"private_bytes", (unsigned long long)*bytes}, {"service_ns", (unsigned long long)(*bytes / 1000)}}) : Value();
        return obj({{"name", "ota-budget"}, {"round", round}, {"mode", mode}, {"paired_spec", spec}, {"summary", obj({{"ota_adaptive", ota}})}});
    };
    std::vector<Value> ok{run(1, "baseline", 9000000), run(1, "managed", 1500000), run(2, "managed", 1800000), run(2, "baseline", 9000000)};
    Value g = experiment::paired(ok)[0];
    CHECK(g["metric"] == "ota_adaptive.private_bytes" && g["min_factor"] == 5.0 && g["max_factor"] == 6.0);
    CHECK(g["min_delta"] == -7500000.0 && g["pass"] == true);
    CHECK(g["also"][0]["reference_median"] == 9000.0 && g["also"][0]["managed_median"] == 1650.0);
    // a round without a measurement fails the criterion even if the others are good
    CHECK(experiment::paired({ok[0], ok[1], run(2, "managed", std::nullopt), ok[3]})[0]["pass"] == false);
    // a factor below the criterion fails
    CHECK(experiment::paired({run(1, "baseline", 4000000), run(1, "managed", 2000000)})[0]["pass"] == false);
    // a malformed spec is a failure, not a silent pass
    std::vector<Value> bad{ok[0], ok[1]};
    bad[1]["paired_spec"] = J(R"({"metric":"x","better":"smaller"})");
    CHECK(experiment::paired(bad)[0]["pass"] == false);
    CHECK(contains(experiment::markdown(experiment::paired(ok)), "Factor median 5.50x (min 5.00x)"));
}

TEST(lowest_proven_capacity_and_saving_with_errors_kept_apart) {
    fs::path root = temp_dir("capacity-test");
    auto run = [](const char *mode, bool pass, const char *error) {
        Value r = obj({{"name", "ram-contract"}, {"mode", mode}, {"round", 1}, {"pass", pass}, {"total_bytes", Value()},
                       {"results", arr({obj({{"metric", "tile_on_time_percent.map-tiles"}, {"pass", pass}})})}});
        if (error) r["error"] = Value(error);
        return r;
    };
    auto write = [&](unsigned cap, std::vector<Value> rows) {
        fs::path d = root / sfmt("%u-mib", cap) / "20261130-battery";
        fs::create_directories(d);
        sys::write_file(root / sfmt("%u-mib", cap) / "vm.json", obj({{"configured_mib", cap}, {"qnx_total_bytes", (unsigned long long)cap * 1048576 - 400000}}).dump());
        sys::write_file(d / "battery.json", Value(Array(rows.begin(), rows.end())).dump());
    };
    write(1024, {run("static", true, nullptr), run("adaptive", true, nullptr), run("static", true, nullptr), run("adaptive", true, nullptr)});
    write(768, {run("static", true, nullptr), run("adaptive", true, nullptr)});
    write(640, {run("static", false, nullptr), run("adaptive", true, nullptr), run("adaptive", true, nullptr)});
    write(512, {run("static", false, nullptr), run("adaptive", true, nullptr), run("adaptive", false, "ssh timed out")});
    auto runs = capacity::collect({sys::path_str(root)}, "ram-contract").value();
    CHECK(runs.size() == 12);
    Value a = capacity::analyze(runs, "static", "adaptive");
    CHECK(a["minima"]["static"]["lowest_proven_mib"] == 768);
    CHECK_MSG(a["minima"]["adaptive"]["lowest_proven_mib"] == 640, "an infrastructure error leaves 512 MiB unproven");
    CHECK(a["cells"]["adaptive"]["512"]["errors"] == 1);
    CHECK(a["cells"]["static"]["640"]["failed_checks"][0] == "tile_on_time_percent.map-tiles");
    CHECK(std::fabs(a["saving_percent"].f64_or(0) - 16.666) < 0.01);
    std::string md = capacity::markdown(a);
    CHECK_MSG(contains(md, "| 640 MiB | FAIL 0/1 (tile_on_time_percent.map-tiles) | PASS 2/2 |"), md);
    CHECK_MSG(contains(md, "16.7% less guest RAM"), md);
    std::error_code ec;
    fs::remove_all(root, ec);
}

TEST(sdv_report_reproduces_the_archived_summary) {
    // Every number of the delivery-van experiment comes from this analysis of the compressed stream.
    fs::path run = fs::u8path(repo("docs/sessions/sdv/sdv-20261212-150411-rules"));
    auto v = sdv::analyse(run);
    CHECK_MSG(v, v.error());
    std::string text;
    CHECK(sys::read_file(run / "summary.json", text));
    Value archived = J(text);
    for (const char *ptr : {"/memory/samples", "/memory/pressure_episodes", "/memory/free_min_mib", "/memgov/grants", "/memgov/background_freezes",
                            "/surround_view/fmvss_ok", "/assistant/questions", "/cluster/missed", "/total_bytes"}) {
        const Value *a = v.value().pointer(ptr), *b = archived.pointer(ptr);
        CHECK_MSG(a && b && *a == *b, std::string(ptr) + ": " + (a ? a->dump() : "-") + " vs " + (b ? b->dump() : "-"));
    }
}

// ---------------------------------------------------------------- evidence

TEST(evidence_arithmetic_matches_python) {
    // Reference values from CPython 3.14: statistics.mean (exact, rounded once) and sum (Neumaier).
    struct Case {
        std::vector<double> v;
        double mean, sum;
    } cases[] = {
        {{0.1, 0.2, 0.3}, 0.2, 0.6},
        {{1e+16, 1.0, -1e+16}, 0.3333333333333333, 1.0},
        {{21.790178866958037, 19.5, 0.1, 0.001}, 10.347794716739509, 41.391178866958036},
        {{3.0, 3.0, 4.0}, 3.3333333333333335, 10.0},
        {{-2.5, 0.1, 7.25, 1e-300}, 1.2125, 4.85},
    };
    for (auto &c : cases) {
        CHECK_MSG(evidence::python_mean(c.v) == c.mean, fmt_f64(evidence::python_mean(c.v)) + " vs " + fmt_f64(c.mean));
        CHECK_MSG(evidence::python_sum(c.v) == c.sum, fmt_f64(evidence::python_sum(c.v)) + " vs " + fmt_f64(c.sum));
    }
}

TEST(verify_evidence_replays_an_archived_campaign) {
    auto r = evidence::verify(fs::u8path(repo("docs/evidence/multi-benchmark/20261207-233235-4d05d6.zip")));
    CHECK_MSG(r, r.error());
    CHECK(r.value().find("Evidence agrees: 10 completed jobs replayed; 12 API summaries checked.") == 0);
    CHECK(r.value().find("Manifest: verified 129 files.") != std::string::npos);
    CHECK(!evidence::verify(fs::u8path(repo("docs/evidence/multi-benchmark/README.md"))));
}

// ---------------------------------------------------------------- main

int main(int argc, char **argv) {
    std::string filter = argc > 1 ? argv[1] : "";
    int passed = 0, failed = 0;
    for (auto &t : registry()) {
        if (!filter.empty() && std::string(t.name).find(filter) == std::string::npos) continue;
        try {
            t.fn();
            passed++;
            std::cout << "ok   " << t.name << "\n";
        } catch (const Failure &f) {
            failed++;
            std::cout << "FAIL " << t.name << ": " << f.what << "\n";
        } catch (const std::exception &e) {
            failed++;
            std::cout << "FAIL " << t.name << ": exception: " << e.what() << "\n";
        }
    }
    std::cout << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
