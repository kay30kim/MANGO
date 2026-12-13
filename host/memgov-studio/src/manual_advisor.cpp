#include "manual_advisor.hpp"

#include <algorithm>
#include <cmath>
#include <thread>

#include "advisor.hpp"
#include "studio.hpp"

namespace mg {

using namespace std::chrono;
using sys::Clock;

Value ManualAdvisor::to_json(bool configured) const {
    return obj({{"configured", configured}, {"pending", pending}, {"busy", busy}, {"requests", (unsigned long long)requests},
                {"status", status_.empty() ? "paused" : status_}, {"detail", detail}, {"automatic_requests", false},
                {"health_reporting_apps", (unsigned long long)health.size()}, {"guarding_applied_plan", trial.has_value()}});
}

void ManualAdvisor::status(const std::string &state, const std::string &d) {
    status_ = state;
    detail = d;
}

void ManualAdvisor::expire_readback() {
    if (sent && Clock::now() - sent->at > seconds(2)) {
        sent.reset();
        rollback_reason = "application_not_confirmed";
        status("unconfirmed", "Target readback deadline exceeded; no AI savings claimed");
    }
}

bool ManualAdvisor::healthy(const Value &s) const {
    const Array *procs = s["procs"].as_array();
    if (!procs) return false;
    std::vector<int64_t> ids;
    for (auto &p : *procs)
        if (p["protected"] == 0 && p["class"] != "unmanaged")
            if (auto pid = p["pid"].as_i64()) ids.push_back(*pid);
    if (ids.empty()) return false;
    for (int64_t pid : ids) {
        auto it = health.find(pid);
        if (it == health.end()) return false;
        const Health &h = it->second;
        if (!(Clock::now() - h.at < seconds(2) && h.count >= 5 && h.failures == 0 && h.rps_milli > 0)) return false;
    }
    return true;
}

namespace manual {

static bool fresh(Shared &shared) {
    std::lock_guard<std::mutex> g(shared.latest_m);
    return shared.latest_sample_at && Clock::now() - *shared.latest_sample_at < seconds(2);
}

static std::optional<Value> latest(Shared &shared) {
    std::lock_guard<std::mutex> g(shared.store_m);
    if (shared.store.samples.empty()) return std::nullopt;
    return shared.store.samples.back();
}

Result<Value> identity(const Value &sample, bool ownership) {
    auto governor = sample["governor_start_ns"].as_u64();
    if (!governor || *governor == 0) return Result<Value>::err("missing_governor_identity");
    const Array *procs = sample["procs"].as_array();
    if (!procs) return Result<Value>::err("missing_processes");
    Array processes;
    for (auto &p : *procs) {
        if (p["class"] == "unmanaged") continue;
        auto pid = p["pid"].as_i64();
        if (!pid || *pid <= 0) return Result<Value>::err("missing_process_identity");
        auto start = p["start_ns"].as_u64();
        if (!start || *start == 0) return Result<Value>::err("missing_process_identity");
        Value item = obj({{"pid", (long long)*pid}, {"start_ns", (unsigned long long)*start}, {"name", p["name"]}, {"class", p["class"]},
                          {"protected", p["protected"]}});
        if (ownership) {
            item["cap"] = p["cap"];
            item["cap_reason"] = p["cap_reason"];
        }
        processes.push_back(std::move(item));
    }
    if (processes.empty()) return Result<Value>::err("no_managed_applications");
    std::stable_sort(processes.begin(), processes.end(), [](const Value &a, const Value &b) { return *a["pid"].as_i64() < *b["pid"].as_i64(); });
    return obj({{"governor", (unsigned long long)*governor}, {"processes", Value(processes)}});
}

Status request(Shared &shared) {
    std::lock_guard<std::mutex> action(shared.planning_action);
    if (shared.args->cmd != "live") return Status::err("AI requests require a live session");
    if (shared.scenario_running) return Status::err("Finish the scenario before asking AI for the manually started apps");
    if (!shared.optimizer_on) return Status::err("Turn Planning on before asking AI");
    if (!shared.args->advisor_command) return Status::err("No external AI command configured");
    if (!fresh(shared)) return Status::err("Wait for fresh QNX telemetry");
    auto sample = latest(shared);
    if (!sample) return Status::err("No sample");
    auto id = identity(*sample, true);
    if (!id) return Status::err(id.error());
    {
        std::lock_guard<std::mutex> g(shared.manual_m);
        ManualAdvisor &m = shared.manual;
        if ((*sample)["level"] == "critical" || !m.healthy(*sample))
            return Status::err("Wait for five fresh, successful health reports from every managed app");
        m.expire_readback();
        if (m.trial) return Status::err("Cancel the active AI trial before asking again; its policy will be released");
        if (m.pending || m.busy || m.answer || m.validated || m.sent) return Status::err("An AI request is already pending");
        m.pending = true;
        m.generation++;
        m.status("queued", "One request; no automatic retry");
    }
    // The external worker never occupies the fallback ladder, whose automatic recovery probes
    // remain limited to the free solver.
    std::lock_guard<std::mutex> g(shared.ctl_m);
    shared.ctl.advisor.reset();
    shared.ctl.ladder = Ladder(Level::Solver, shared.args->retry_s);
    return ok_status();
}

void cancel(Shared &shared) {
    std::lock_guard<std::mutex> g(shared.manual_m);
    ManualAdvisor &m = shared.manual;
    m.generation++;
    m.pending = false;
    m.answer.reset();
    m.validated.reset();
    m.sent.reset();
    m.trial.reset();
    m.rollback_reason.reset();
    m.status("paused", "Late answers are discarded; no automatic requests");
}

void withdraw(Shared &shared) {
    bool applied;
    {
        std::lock_guard<std::mutex> g(shared.manual_m);
        applied = shared.manual.trial || shared.manual.sent;
    }
    cancel(shared);
    if (applied) shared.send_line("lease 0 holder=ai-live mode=solver", true);
}

bool improves(double candidate, double solver) {
    return std::isfinite(candidate) && std::isfinite(solver) && solver - candidate >= std::max(std::fabs(solver) * 0.05, 10.0);
}

bool service_preserved(const SimResult &c, const SimResult &b) {
    if (!(c.min_free + 1.0 >= b.min_free)) return false;
    for (int i = 0; i < 3; i++)
        if (c.deficit_mib_s[i] > b.deficit_mib_s[i] + 1e-6 || c.budget_mib_s[i] > b.budget_mib_s[i] + 1e-6) return false;
    return true;
}

void cycle(Shared &shared, const Observation &obs, const Value &sample, Outcome &baseline) {
    if (!shared.args->advisor_command) return;
    auto current_sample = latest(shared);
    if (!current_sample) return;
    if (!shared.optimizer_on) return;
    std::optional<ManualAdvisor::Answer> answer;
    {
        std::lock_guard<std::mutex> g(shared.manual_m);
        shared.manual.expire_readback();
        answer.swap(shared.manual.answer);
    }
    if (answer) {
        auto accepted = [&]() -> Result<Outcome> {
            uint64_t cur_t = (*current_sample)["t_ns"].u64_or(0);
            if (!fresh(shared) || Clock::now() - answer->started > milliseconds(shared.args->advisor_deadline_ms) ||
                (cur_t > obs.t_ns ? cur_t - obs.t_ns : 0) >= 2000000000ull)
                return Result<Outcome>::err("stale_observation");
            auto a = identity(sample, true);
            if (!a) return Result<Outcome>::err(a.error());
            auto b = identity(*current_sample, true);
            if (a.value() != answer->identity) return Result<Outcome>::err("process_identity_or_ownership_changed");
            if (!b) return Result<Outcome>::err(b.error());
            if (b.value() != answer->identity) return Result<Outcome>::err("process_identity_or_ownership_changed");
            if (!answer->result) return Result<Outcome>::err(answer->result.error());
            const Plan &plan = answer->result.value().first;
            const std::string &explanation = answer->result.value().second;
            Settings st = settings(*shared.args, obs);
            std::vector<Model> ms = models(obs);
            auto v = validate(obs, ms, plan);
            if (!v) return Result<Outcome>::err(v.error());
            // The target's atomic preflight also checks current usage and identity.
            auto c = command(*current_sample, plan, (uint64_t)st.reserve_bytes, 1);
            if (!c) return Result<Outcome>::err(c.error());
            Plan current = Plan::keep(obs.tier_normal, obs.tier_background);
            SimResult predicted = simulate(obs, ms, plan, st, current);
            if (!improves(predicted.cost, baseline.best_result.cost)) return Result<Outcome>::err("no_meaningful_improvement");
            if (!service_preserved(predicted, baseline.best_result)) return Result<Outcome>::err("worse_predicted_service_or_reserve");
            if (predicted.min_free < st.reserve_bytes) return Result<Outcome>::err("predicted_reserve_violation");
            Outcome o;
            o.current = current;
            o.best = plan;
            o.current_result = baseline.current_result;
            o.best_result = predicted;
            o.models = ms;
            o.candidates = 1;
            o.planner = "advisor-external";
            o.stats = obj({{"explanation", explanation}, {"advisor_ms", answer->elapsed_ms}, {"advisor_kind", "external"},
                           {"solver_check", obj({{"solver_cost", baseline.best_result.cost}, {"overruled", false}})}, {"milp", baseline.stats}});
            return o;
        }();
        if (accepted) {
            std::lock_guard<std::mutex> g(shared.manual_m);
            if (shared.manual.generation == answer->generation && shared.optimizer_on) {
                baseline = accepted.value();
                shared.manual.validated = std::make_pair(answer->generation, answer->identity);
                shared.manual.status("validated", "Forecast improves on the current solver; awaiting target checks");
            }
        } else {
            bool record = false;
            {
                std::lock_guard<std::mutex> g(shared.manual_m);
                if (shared.manual.generation == answer->generation) {
                    shared.manual.status("rejected", accepted.error());
                    record = true;
                }
            }
            if (record) shared.host_record(obj({{"type", "manual_advisor"}, {"t_ns", (unsigned long long)obs.t_ns}, {"event", "rejected"}, {"reason", accepted.error()}}));
        }
    }
    uint64_t generation;
    Value id;
    {
        std::lock_guard<std::mutex> g(shared.manual_m);
        ManualAdvisor &m = shared.manual;
        if (!m.pending || !shared.optimizer_on || !fresh(shared) || baseline.planner == "advisor-external") return;
        if ((*current_sample)["level"] == "critical" || !m.healthy(*current_sample)) {
            m.pending = false;
            m.status("rejected", "health_missing_or_unhealthy");
            return;
        }
        auto r = identity(sample, true);
        if (!r) {
            m.pending = false;
            m.status("rejected", r.error());
            return;
        }
        id = r.value();
        generation = m.generation;
        m.pending = false;
        m.busy = true;
        m.requests++;
        m.status("requesting", "Solver remains active while one AI request runs");
    }
    Settings st = settings(*shared.args, obs);
    Value message = observation_message(obs, models(obs), st);
    message["solver_plan"] = baseline.best.to_json();
    message["solver_cost"] = Value(baseline.best_result.cost);
    std::shared_ptr<const Args> args = shared.args;
    std::shared_ptr<Shared> sp = shared.shared_from_this();
    std::thread([sp, args, message, generation, id] {
        auto started = Clock::now();
        auto advisor = Advisor::from_command(*args->advisor_command);
        auto result = advisor->ask(message, milliseconds(args->advisor_deadline_ms));
        advisor.reset();
        double elapsed_ms = duration<double, std::milli>(Clock::now() - started).count();
        std::lock_guard<std::mutex> g(sp->manual_m);
        sp->manual.busy = false;
        if (sp->manual.generation == generation && sp->optimizer_on && !sp->stop) {
            sp->manual.answer = ManualAdvisor::Answer{generation, result, id, started, elapsed_ms};
            sp->manual.status("received", "Rechecking against fresh QNX state and solver");
        }
    }).detach();
}

Result<std::string> command(const Value &sample, const Plan &plan, uint64_t reserve, uint64_t request_id) {
    using R = Result<std::string>;
    if (sample["dry_run"] != false || plan.caps.size() > 4) return R::err("invalid_live_plan");
    auto id = identity(sample, false);
    if (!id) return R::err(id.error());
    auto t = sample["t_ns"].as_u64();
    if (!t) return R::err("missing_sample_time");
    auto gov = sample["governor_start_ns"].as_u64();
    if (!gov) return R::err("missing_governor_identity");
    auto tn = sample["tiers"]["normal"].as_u64(), tb = sample["tiers"]["background"].as_u64();
    if (!tn || !tb) return R::err("missing_tiers");
    std::string line = sfmt("live-plan %llu %llu %llu %llu %llu %llu %u %u", (unsigned long long)request_id, (unsigned long long)*t,
                            (unsigned long long)*gov, (unsigned long long)reserve, (unsigned long long)*tn, (unsigned long long)*tb,
                            plan.tier_normal, plan.tier_background);
    const Array *procs = sample["procs"].as_array();
    if (!procs) return R::err("missing_procs");
    for (auto &pc : plan.caps) {
        const Value *p = nullptr;
        for (auto &x : *procs)
            if (x["pid"].as_i64() == std::optional<int64_t>(pc.first)) { p = &x; break; }
        if (!p) return R::err("process_gone");
        int cls;
        if ((*p)["class"] == "normal") cls = 1;
        else if ((*p)["class"] == "background") cls = 2;
        else return R::err("protected_process");
        if ((*p)["protected"].i64_or(1) != 0 || ((*p)["cap"].u64_or(0) > 0 && (*p)["cap_reason"] != "remote"))
            return R::err("rule_owned_or_protected_process");
        if (pc.second > 0) {
            auto priv = (*p)["private"].as_u64();
            if (!priv) return R::err("missing_private_memory");
            if (pc.second < *priv) return R::err("cap_below_current_usage");
        }
        auto start = (*p)["start_ns"].as_u64();
        if (!start) return R::err("missing_process_identity");
        line += sfmt(" %lld:%llu:%llu:%llu:%d", (long long)pc.first, (unsigned long long)*start, (unsigned long long)(*p)["cap"].u64_or(0),
                     (unsigned long long)pc.second, cls);
    }
    return line;
}

std::string apply(Shared &shared, const Observation &obs, const Outcome &out, bool dry) {
    if (dry) {
        std::lock_guard<std::mutex> g(shared.manual_m);
        shared.manual.validated.reset();
        shared.manual.status("preview", "Validated proposal only; dry-run sends nothing");
        return "dry-run: not sent";
    }
    auto sample = latest(shared);
    if (!sample) return "not sent: no sample";
    std::string line;
    {
        std::lock_guard<std::mutex> g(shared.manual_m);
        ManualAdvisor &m = shared.manual;
        if (!m.validated) return "not sent: request cancelled";
        auto [generation, validated_identity] = *m.validated;
        m.validated.reset();
        uint64_t st = (*sample)["t_ns"].u64_or(0);
        auto now_id = identity(*sample, true);
        if (generation != m.generation || !shared.optimizer_on || !fresh(shared) || (st > obs.t_ns ? st - obs.t_ns : 0) >= 2000000000ull ||
            !now_id || now_id.value() != validated_identity) {
            m.status("rejected", "Planning paused, stale sample, or process ownership changed");
            return "not sent: current-state validation failed";
        }
        uint64_t reserve = (uint64_t)settings(*shared.args, obs).reserve_bytes;
        if (!m.healthy(*sample) || (*sample)["level"] == "critical" || (*sample)["free"].u64_or(0) < reserve) {
            m.status("rejected", "health_missing_or_memory_below_safety_floor");
            return "not sent: health or memory guard failed";
        }
        uint64_t request_id = 1000000 + m.requests;
        auto c = command(*sample, out.best, reserve, request_id);
        if (!c) {
            m.status("rejected", c.error());
            return "not sent: " + c.error();
        }
        line = c.value();
        auto trial_id = identity(*sample, false);
        auto sample_ns = (*sample)["t_ns"].as_u64();
        if (!trial_id || !sample_ns) {
            m.status("rejected", "missing_process_identity");
            return "not sent: missing process identity";
        }
        m.trial = ManualAdvisor::Trial{trial_id.value(), reserve, m.health, {}};
        m.sent = ManualAdvisor::Sent{request_id, trial_id.value(), out.best, Clock::now(), false, false, *sample_ns};
        m.status("sent", "Awaiting target reply and matching enforcement sample");
    }
    auto r = shared.send_command(line);
    if (r) return "sent; target confirmation pending";
    std::lock_guard<std::mutex> g(shared.manual_m);
    shared.manual.sent.reset();
    shared.manual.trial.reset();
    shared.manual.status("failed", r.error());
    return "not sent: " + r.error();
}

void observe(Shared &shared, const Value &record) {
    std::lock_guard<std::mutex> g(shared.manual_m);
    ManualAdvisor &m = shared.manual;
    if (record["type"] == "sample") {
        auto at = [](const Value *s, int64_t pid) -> std::optional<Value> {
            if (!s) return std::nullopt;
            const Array *ps = (*s)["procs"].as_array();
            if (!ps) return std::nullopt;
            for (auto &p : *ps)
                if (p["pid"].as_i64() == std::optional<int64_t>(pid)) return arr({(*s)["governor_start_ns"], p["start_ns"], p["name"], p["class"]});
            return std::nullopt;
        };
        const Value *previous = m.sample ? &*m.sample : nullptr;
        for (auto it = m.health.begin(); it != m.health.end();) {
            auto before = at(previous, it->first);
            if (before && before == at(&record, it->first)) ++it;
            else it = m.health.erase(it);
        }
        m.sample = record;
    }
    if (record["type"] == "event" && record["kind"] == "report" && record["items"]["health"] == 1) {
        const Value &h = record["items"];
        auto pid = record["pid"].as_i64();
        auto requests = h["requests"].as_u64(), failures = h["failures"].as_u64(), p99 = h["p99_us"].as_u64(), rps = h["rps_milli"].as_u64();
        if (pid && requests && failures && p99 && rps) {
            bool known = false;
            if (m.sample)
                for (auto &p : (*m.sample)["procs"].items())
                    if (p["pid"].as_i64() == pid) known = true;
            auto old = m.health.find(*pid);
            if (known && (old == m.health.end() || *requests > old->second.requests)) {
                uint64_t count = old == m.health.end() ? 1 : old->second.count + 1;
                m.health[*pid] = ManualAdvisor::Health{*requests, *failures, *p99, *rps, count, Clock::now()};
                if (m.trial) {
                    auto b = m.trial->health.find(*pid);
                    if (b != m.trial->health.end()) {
                        const auto &base = b->second;
                        bool bad = (double)*p99 > std::max((double)base.p99_us * 1.25, (double)base.p99_us + 500.0) ||
                                   (double)*rps < (double)base.rps_milli * 0.8;
                        uint32_t &windows = m.trial->bad_windows[*pid];
                        windows = bad ? windows + 1 : 0;
                        if (*failures > base.failures) m.rollback_reason = "request_failures";
                        else if (windows >= 3) m.rollback_reason = "latency_or_throughput_regression";
                    }
                }
            }
        }
    }
    if (record["type"] == "decision" && record["rejected"] != true && record["error"].as_str() && !record["error"].as_str()->empty() && m.trial)
        m.rollback_reason = "target_enforcement_failed";
    if (!m.sent) return;
    ManualAdvisor::Sent &sent = *m.sent;
    if (Clock::now() - sent.at > seconds(2)) {
        m.sent.reset();
        m.rollback_reason = "application_not_confirmed";
        m.status("unconfirmed", "Target readback deadline exceeded; no AI savings claimed");
        return;
    }
    if (record["type"] == "reply" && record["request_id"].as_u64() == std::optional<uint64_t>(sent.request_id)) {
        if (record["result"] != 0 || record["applied"] != true) {
            m.sent.reset();
            m.trial.reset();
            m.status("rejected", "Target rejected stale or inadmissible plan");
            return;
        }
        sent.acknowledged = true;
    }
    if (record["type"] == "sample") {
        auto id = identity(record, false);
        bool caps_ok = false;
        if (const Array *ps = record["procs"].as_array()) {
            caps_ok = true;
            for (auto &pc : sent.plan.caps) {
                bool found = false;
                for (auto &p : *ps)
                    if (p["pid"].as_i64() == std::optional<int64_t>(pc.first) && p["cap"].as_u64() == std::optional<uint64_t>(pc.second)) found = true;
                if (!found) caps_ok = false;
            }
        }
        sent.matched = id && id.value() == sent.identity && record["t_ns"].u64_or(0) > sent.sample_ns && record["control"]["lease"] == true &&
                       record["control"]["holder"] == "ai-live" && record["tiers"]["normal"].as_u64() == std::optional<uint64_t>(sent.plan.tier_normal) &&
                       record["tiers"]["background"].as_u64() == std::optional<uint64_t>(sent.plan.tier_background) && caps_ok;
    }
    if (sent.acknowledged && sent.matched) {
        m.sent.reset();
        m.status("confirmed", "Target policy readback confirmed; memory benefit is not yet measured");
    }
}

void monitor(Shared &shared) {
    std::optional<std::string> reason;
    uint64_t generation;
    {
        std::lock_guard<std::mutex> g(shared.manual_m);
        ManualAdvisor &m = shared.manual;
        m.expire_readback();
        reason.swap(m.rollback_reason);
        if (m.trial) {
            if (!fresh(shared)) reason = "telemetry_stale";
            else if (m.sample) {
                const Value &s = *m.sample;
                auto id = identity(s, false);
                if (!m.healthy(s)) reason = "health_stale_or_failed";
                else if (s["level"] == "critical" || s["free"].u64_or(0) < m.trial->reserve) reason = "memory_below_safety_floor";
                else if (!id || id.value() != m.trial->identity) reason = "process_identity_changed";
            }
        }
        generation = m.generation;
    }
    if (!reason) return;
    std::lock_guard<std::mutex> action(shared.planning_action);
    {
        std::lock_guard<std::mutex> g(shared.manual_m);
        if (shared.manual.generation != generation) return;
    }
    shared.optimizer_on = false;
    cancel(shared);
    {
        std::lock_guard<std::mutex> g(shared.manual_m);
        shared.manual.status("rollback_requested", *reason + "; lease release requested, target recovery not yet confirmed");
    }
    shared.send_line("lease 0 holder=ai-live mode=solver", true);
    shared.host_record(obj({{"type", "manual_advisor"}, {"t_ns", (unsigned long long)shared.t_ns()}, {"event", "rollback_requested"}, {"reason", *reason}}));
}

} // namespace manual
} // namespace mg
