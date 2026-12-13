#include "advisor.hpp"

#include <cmath>
#include <iostream>
#include <set>
#include <thread>

namespace mg {

Advisor::Advisor(const std::string &s) : spec(s) {
    std::string exe = sys::current_exe();
    if (s == "ml") {
        command = {exe, "advisor-ml"};
        label = "Adaptive ML advisor (online Hedge forecaster + per-program signatures)";
    } else if (s == "mock") {
        command = {exe, "advisor-mock"};
        label = "mock advisor (grid heuristic standing in for the AI model)";
    } else {
        command = split_ws(s);
        label = "external advisor: " + s;
    }
}

std::unique_ptr<Advisor> Advisor::from_command(std::vector<std::string> cmd) {
    std::unique_ptr<Advisor> a(new Advisor());
    a->spec = "external";
    a->command = std::move(cmd);
    a->label = "external AI advisor (manual requests)";
    return a;
}

Advisor::~Advisor() { stop(); }

Status Advisor::spawn() {
    if (command.empty()) return Status::err("empty advisor command");
    sys::SpawnOptions o;
    o.in = sys::Stdio::Piped;
    o.out = sys::Stdio::Piped;
    o.err = sys::Stdio::Null;
    std::string error;
    auto c = sys::Child::spawn(command, o, &error);
    if (!c) return Status::err("cannot start the advisor: " + error);
    auto out = std::make_shared<sys::LineReader>(c->take_stdout());
    auto q = std::make_shared<sys::LineQueue>();
    std::thread([out, q] {
        std::string line;
        while (out->next(line))
            if (!q->send(line)) break;
        q->close();
    }).detach();
    stdin_ = c->take_stdin();
    child_ = std::move(c);
    rx_ = q;
    if (hang) {
        auto r = send(obj({{"type", "fault"}, {"kind", "hang"}}));
        if (!r) return r;
    }
    return ok_status();
}

Status Advisor::send(const Value &v) {
    if (!stdin_) return Status::err("advisor not running");
    if (!stdin_->write_all(v.dump() + "\n")) return Status::err("advisor input closed: the pipe is closed");
    return ok_status();
}

void Advisor::stop() {
    if (child_) {
        child_->kill();
        child_->wait();
        child_.reset();
    }
    stdin_.reset();
    if (rx_) rx_->close_consumer();
    rx_.reset();
}

void Advisor::set_hang(bool h) {
    hang = h;
    if (h && child_) send(obj({{"type", "fault"}, {"kind", "hang"}}));
}

Result<Answer> Advisor::ask(const Value &observation, std::chrono::milliseconds deadline) {
    if (!child_) {
        auto s = spawn();
        if (!s) {
            stop();
            return Result<Answer>::err(s.error());
        }
    }
    auto r = [&]() -> Result<Answer> {
        auto s = send(observation);
        if (!s) return Result<Answer>::err(s.error());
        if (!rx_) return Result<Answer>::err("advisor not running");
        std::string line;
        int got = rx_->recv_for(line, deadline);
        if (got == 0) return Result<Answer>::err(sfmt("advisor gave no answer within %lld ms", (long long)deadline.count()));
        if (got < 0) return Result<Answer>::err("advisor exited");
        std::string e;
        auto v = Value::parse(line, &e);
        if (!v) return Result<Answer>::err("advisor answer is not JSON: " + e);
        return parse_answer(*v);
    }();
    if (!r) stop();
    return r;
}

Result<Answer> parse_answer(const Value &v) {
    if (v["type"] == "error") {
        std::string reason = v["reason"].str_or("advisor_failed");
        bool safe = !reason.empty() && reason.size() <= 80;
        for (char c : reason)
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) safe = false;
        return Result<Answer>::err(safe ? reason : "advisor_failed");
    }
    const Value &p = v["plan"];
    bool tiers_ok = true;
    for (const char *k : {"tier_normal", "tier_background"}) {
        auto n = p[k].as_u64();
        if (!n || *n > 1000) tiers_ok = false;
    }
    if (v["type"] != "plan" || !tiers_ok) return Result<Answer>::err("invalid_advisor_plan");
    const Array *caps = p["caps"].as_array();
    if (!caps) return Result<Answer>::err("invalid_advisor_caps");
    std::set<int64_t> ids;
    bool bad = caps->size() > 4;
    for (size_t i = 0; !bad && i < caps->size(); i++) {
        const Value &c = (*caps)[i];
        auto pid = c["pid"].as_i64();
        if (!(pid && *pid > 0 && ids.insert(*pid).second) || !c["cap"].as_u64()) bad = true;
    }
    if (bad) return Result<Answer>::err("invalid_advisor_caps");
    const Value *pv = v.get("plan");
    auto plan = pv ? Plan::from_json(*pv) : std::nullopt;
    if (!plan) return Result<Answer>::err("advisor answer has no valid plan");
    return Answer{*plan, v["explanation"].str_or("")};
}

Value observation_message(const Observation &obs, const std::vector<Model> &ms, const Settings &cfg) {
    Array models;
    for (auto &m : ms) models.push_back(m.to_json());
    return obj({
        {"type", "observation"}, {"t_ns", (unsigned long long)obs.t_ns}, {"total", (unsigned long long)obs.total}, {"free", (unsigned long long)obs.free},
        {"tiers", obj({{"normal", obs.tier_normal}, {"background", obs.tier_background}})},
        {"bounds", obj({{"normal", arr({obs.bounds_normal.first, obs.bounds_normal.second})},
                        {"background", arr({obs.bounds_background.first, obs.bounds_background.second})}})},
        {"reserve", (unsigned long long)cfg.reserve_bytes}, {"horizon_s", cfg.horizon_s},
        {"weights", obj({{"critical", W_CRITICAL}, {"normal", W_NORMAL}, {"background", W_BACKGROUND}, {"reserve", W_RESERVE},
                         {"change", W_CHANGE}, {"slack", W_SLACK}, {"budget_fraction", W_BUDGET}})},
        {"models", Value(models)},
        {"rules", "caps only for normal/background processes without a leak or pressure cap from memgov; tiers within bounds; critical processes are never capped"},
    });
}

Status validate(const Observation &obs, const std::vector<Model> &ms, const Plan &plan) {
    auto inside = [](uint32_t t, Bounds b) { return t >= b.first && t <= b.second; };
    if (!inside(plan.tier_normal, obs.bounds_normal) || !inside(plan.tier_background, obs.bounds_background))
        return Status::err(sfmt("tiers %u/%u outside their bounds", plan.tier_normal, plan.tier_background));
    for (auto &pc : plan.caps) {
        const Model *m = nullptr;
        for (auto &x : ms)
            if (x.pid == pc.first) { m = &x; break; }
        if (!m) return Status::err(sfmt("pid %lld is not a managed process", (long long)pc.first));
        if (!m->cappable()) return Status::err(sfmt("%s (%s) may not be capped by a planner", m->name.c_str(), class_name(m->cls)));
        if (pc.second > 0 && (double)pc.second < 4.0 * MIB)
            return Status::err(sfmt("cap %llu for %s is below 4 MiB", (unsigned long long)pc.second, m->name.c_str()));
        if (pc.second > 0 && (double)pc.second < m->current)
            return Status::err(sfmt("cap %llu for %s is below current usage (%llu) \xE2\x80\x94 QNX RLIMIT_DATA does not reclaim held memory",
                                    (unsigned long long)pc.second, m->name.c_str(), (unsigned long long)m->current));
    }
    return ok_status();
}

Observation observation_from_message(const Value &v) {
    auto b = [&](const char *k, Bounds d) -> Bounds {
        const Value &a = v["bounds"][k];
        auto lo = a[0].as_u64(), hi = a[1].as_u64();
        if (!a.is_array() || !lo || !hi) return d;
        return {(uint32_t)*lo, (uint32_t)*hi};
    };
    Observation o;
    o.t_ns = v["t_ns"].u64_or(0);
    o.total = v["total"].u64_or(0);
    o.free = v["free"].u64_or(0);
    o.tier_normal = (uint32_t)v["tiers"]["normal"].u64_or(900);
    o.tier_background = (uint32_t)v["tiers"]["background"].u64_or(750);
    o.bounds_normal = b("normal", {850, 950});
    o.bounds_background = b("background", {600, 850});
    return o;
}

int run_mock() {
    bool hang = false;
    std::string line;
    while (std::getline(std::cin, line)) {
        auto v = Value::parse(line);
        if (!v) continue;
        if ((*v)["type"] == "fault") hang = (*v)["kind"] == "hang";
        else if ((*v)["type"] == "observation" && !hang) {
            Observation obs = observation_from_message(*v);
            std::vector<Model> ms;
            for (auto &m : (*v)["models"].items())
                if (auto x = Model::from_json(m)) ms.push_back(*x);
            Settings cfg{(uint32_t)(*v)["horizon_s"].u64_or(30), (*v)["reserve"].f64_or(128.0 * MIB)};
            Outcome o = optimize_models(obs, ms, cfg);
            std::vector<std::string> growing;
            for (auto &m : o.models)
                if (m.cls != Class::Critical && m.slope > MIB) growing.push_back(sfmt("%s +%.0f MiB/s", m.name.c_str(), m.slope / MIB));
            std::string explanation = sfmt("mock advisor: %s growing; best of %zu tier/freeze combinations keeps %.0f MiB free (now %.0f MiB predicted)",
                                           growing.empty() ? "nothing" : join(growing, ", ").c_str(), o.candidates,
                                           std::round(o.best_result.min_free / MIB), std::round(o.current_result.min_free / MIB));
            std::cout << obj({{"type", "plan"}, {"plan", o.best.to_json()}, {"explanation", explanation}}).dump() << "\n" << std::flush;
        }
    }
    return 0;
}

} // namespace mg
