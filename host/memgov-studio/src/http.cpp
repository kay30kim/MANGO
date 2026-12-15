// Minimal HTTP/1.1 server for the mango-host API (mango-host is its UI client). One thread per
// connection, Connection: close. With a token configured, every /api request must carry
// "Authorization: Bearer <token>"; without one the API is loopback-only and checks the Origin.
//   GET  /                       {"service":"mango-host",...} (no token needed: a liveness probe)
//   GET  /api/info               host version, mode and target
//   GET  /api/records?after=N    {"next":M,"status":{...},"records":[...raw NDJSON records...]}
//   POST /api/command            body: "set-tier ..." or "set-proc ..." (sent with source=manual)
//   POST /api/optimizer          body: "on" or "off" (planning on the host)
//   POST /api/fault              body: solver-hang | solver-error | studio-hang <s> |
//                                      memgov-hang | memgov-kill | clear
//   POST /api/advisor            retired (410 Gone)
//   GET  /api/scenarios          the preloaded scenario battery
//   POST /api/scenario           "<name> <mode|compare> [seconds]" on a dedicated live target
//   POST /api/scenario/stop      cancel the current browser job (including a pending second leg)
//   GET  /api/bench              the planners on the preloaded synthetic cases
#include <algorithm>
#include <cctype>
#include <thread>

#include "commands.hpp"
#include "httpx.hpp"
#include "studio.hpp"

namespace mg {
namespace http {

std::unique_ptr<sys::Listener> bind(const std::string &addr, std::string *error) { return sys::Listener::bind(addr, error); }

// Compares in constant time so that response timing does not reveal the token.
static bool token_ok(const std::string &head, const std::string &token) {
    auto h = header(head, "authorization", true);
    const std::string prefix = "Bearer ";
    if (!h || h->size() <= prefix.size() || h->compare(0, prefix.size(), prefix) != 0) return false;
    std::string given = h->substr(prefix.size());
    unsigned diff = (unsigned)(given.size() ^ token.size());
    for (size_t i = 0; i < given.size(); i++) diff |= (unsigned char)given[i] ^ (unsigned char)token[i % std::max<size_t>(token.size(), 1)];
    return diff == 0;
}

static void respond(sys::Socket &s, const char *code, const char *ctype, const std::string &body) {
    s.write_all(sfmt("HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n", code, ctype,
                     body.size()) +
                body);
}

static std::string err_json(const std::string &e) { return "{\"ok\":false,\"error\":" + quote(e) + "}"; }

static std::optional<std::string> query_param(const std::string &query, const std::string &key) {
    for (auto &kv : split(query, '&')) {
        size_t eq = kv.find('=');
        if (eq != std::string::npos && kv.substr(0, eq) == key) return kv.substr(eq + 1);
    }
    return std::nullopt;
}

static void handle(std::unique_ptr<sys::Socket> sp, std::shared_ptr<Shared> shared) {
    sys::Socket &s = *sp;
    s.set_timeouts(5, 10);
    std::string buf;
    char chunk[4096];
    size_t header_end;
    while (true) {
        long n = s.read(chunk, sizeof chunk);
        if (n <= 0) return;
        buf.append(chunk, (size_t)n);
        size_t p = buf.find("\r\n\r\n");
        if (p != std::string::npos) {
            header_end = p + 4;
            break;
        }
        if (buf.size() > 65536) return respond(s, "431 Request Header Fields Too Large", "text/plain", "too large");
    }
    std::string head = buf.substr(0, header_end);
    auto ls = head_lines(head);
    auto req = split_ws(ls.empty() ? "" : ls[0]);
    std::string method = req.size() > 0 ? req[0] : "", target = req.size() > 1 ? req[1] : "/";
    size_t qm = target.find('?');
    std::string path = qm == std::string::npos ? target : target.substr(0, qm), query = qm == std::string::npos ? "" : target.substr(qm + 1);
    size_t length = 0;
    if (auto cl = header(head, "content-length", true))
        if (auto v = parse_u64(*cl)) length = (size_t)std::min<uint64_t>(*v, 8192);
    std::string body = buf.substr(header_end);
    while (body.size() < length) {
        long n = s.read(chunk, sizeof chunk);
        if (n <= 0) break;
        body.append(chunk, (size_t)n);
    }
    body = trim(body.substr(0, std::min(body.size(), length)));
    const char *J = "application/json";
    const bool api = path.compare(0, 5, "/api/") == 0;
    if (shared->args->token) {
        if (api && !token_ok(head, *shared->args->token))
            return respond(s, "401 Unauthorized", J, "{\"ok\":false,\"error\":\"missing or wrong bearer token\"}");
    } else if (method == "POST" && !same_origin(head))
        return respond(s, "403 Forbidden", J, "{\"ok\":false,\"error\":\"cross-origin requests are forbidden\"}");

    if (method == "GET" && (path == "/" || path == "/index.html"))
        return respond(s, "200 OK", J, sfmt("{\"service\":\"mango-host\",\"version\":%s}", quote(STUDIO_VERSION_STR).c_str()));
    if (method == "GET" && path == "/api/info") {
        std::string out;
        {
            std::lock_guard<std::mutex> g(shared->store_m);
            const StoreStatus &st = shared->store.status;
            out = sfmt("{\"service\":\"mango-host\",\"version\":%s,\"mode\":%s,\"target\":%s,\"transport\":%s}", quote(STUDIO_VERSION_STR).c_str(),
                       quote(st.mode).c_str(), quote(st.target).c_str(), quote(shared->args->local ? "local" : "ssh").c_str());
        }
        return respond(s, "200 OK", J, out);
    }
    if (method == "GET" && path == "/api/records") {
        size_t after = 0;
        if (auto q = query_param(query, "after"))
            if (auto v = parse_u64(*q)) after = (size_t)*v;
        Value control = shared->control_json();
        std::string out;
        {
            std::lock_guard<std::mutex> g(shared->store_m);
            size_t next;
            auto recs = shared->store.after(after, 4000, next);
            const StoreStatus &st = shared->store.status;
            out = sfmt("{\"next\":%zu,\"status\":{\"mode\":%s,\"connected\":%s,\"target\":%s,\"recording\":%s,\"optimizer\":%s,\"dry_run\":%s,"
                       "\"last_error\":%s,\"replay_done\":%s,\"control\":",
                       next, quote(st.mode).c_str(), st.connected ? "true" : "false", quote(st.target).c_str(),
                       st.recording ? quote(*st.recording).c_str() : "null", shared->optimizer_on ? "true" : "false",
                       shared->dry_run ? "true" : "false", st.last_error ? quote(*st.last_error).c_str() : "null", st.replay_done ? "true" : "false");
            out += control.dump() + "},\"records\":[";
            for (size_t i = 0; i < recs.size(); i++) {
                if (i) out += ',';
                out += recs[i];
            }
            out += "]}";
        }
        return respond(s, "200 OK", J, out);
    }
    if (method == "POST" && (path == "/api/command" || path == "/api/optimizer" || path == "/api/fault") &&
        shared->dashboard_status()["active"] == true)
        return respond(s, "409 Conflict", J, err_json("Manual changes are locked during a dashboard test"));
    if (method == "POST" && path == "/api/command") {
        bool ok_shape = (starts_with(body, "set-tier ") || starts_with(body, "set-proc ")) && !contains(body, "\n") && !contains(body, "\r");
        if (!ok_shape) return respond(s, "400 Bad Request", J, "{\"ok\":false,\"error\":\"expected set-tier or set-proc\"}");
        std::string line = contains(body, "source=") ? body : body + " source=manual";
        auto r = shared->send_command(line);
        return r ? respond(s, "200 OK", J, "{\"ok\":true}") : respond(s, "409 Conflict", J, err_json(r.error()));
    }
    if (method == "POST" && path == "/api/optimizer") {
        if (body != "on" && body != "off") return respond(s, "400 Bad Request", J, "{\"ok\":false,\"error\":\"expected on or off\"}");
        bool on = body == "on";
        {
            std::lock_guard<std::mutex> action(shared->planning_action);
            shared->optimizer_on = on;
            if (!on) {
                shared->send_line(sfmt("lease 0 holder=%s mode=solver", lease_holder(*shared->args)), true);
            }
        }
        return respond(s, "200 OK", J, sfmt("{\"ok\":true,\"optimizer\":%s}", on ? "true" : "false"));
    }
    if (method == "POST" && path == "/api/fault") {
        auto r = apply_fault(*shared, body);
        return r ? respond(s, "200 OK", J, "{\"ok\":true,\"message\":" + quote(r.value()) + "}") : respond(s, "409 Conflict", J, err_json(r.error()));
    }
    if (method == "POST" && path == "/api/advisor")
        return respond(s, "410 Gone", J, err_json("Tactical advisor retired; use the strategic supervisor"));
    if (method == "GET" && path == "/api/scenarios") return respond(s, "200 OK", J, shared->battery.dump());
    if (method == "GET" && path == "/api/bench") {
        auto r = bench::run();
        return respond(s, "200 OK", J, Value(Array(r.begin(), r.end())).dump());
    }
    if (method == "POST" && path == "/api/scenario/stop") {
        bool active;
        {
            std::lock_guard<std::mutex> lock(shared->job_m);
            active = shared->job_active;
            if (active) shared->cancel_job = true;
        }
        if (!active) return respond(s, "409 Conflict", J, err_json("No browser test is running"));
        return respond(s, "202 Accepted", J, "{\"ok\":true}");
    }
    if (method == "POST" && path == "/api/scenario") {
        auto words = split_ws(body);
        std::string name = words.size() > 0 ? words[0] : "", mode = words.size() > 1 ? words[1] : "managed";
        const Value *sc = scenario::find(shared->battery, name);
        if (!sc) return respond(s, "404 Not Found", J, "{\"ok\":false,\"error\":\"no such scenario\"}");
        if (shared->dashboard_status()["can_run"] != true)
            return respond(s, "409 Conflict", J, err_json("Start Studio live without --record or --duration"));
        Value scv = *sc;
        if (words.size() > 3 || (words.size() == 3 &&
            (name != "cockpit-live" || (words[2] != "160" && words[2] != "480"))))
            return respond(s, "400 Bad Request", J, err_json("Invalid scenario duration"));
        if (words.size() == 3) scv["seconds"] = words[2] == "160" ? 160 : 480;
        std::vector<std::string> legs{mode};
        if (mode == "compare") {
            if (scv["ab"] != true && name != "ota-budget")
                return respond(s, "400 Bad Request", J, err_json("This scenario has no paired OFF/ON test"));
            legs = {"baseline", "managed"};
        }
        for (const auto &leg : legs) {
            if (scv["modes"].is_array()) {
                const auto &modes = scv["modes"].items();
                if (std::none_of(modes.begin(), modes.end(), [&](const Value &v) { return v == leg; }))
                    return respond(s, "400 Bad Request", J, err_json("Mode not available for " + name));
            }
            auto spec = scenario::mode_spec(scv, leg);
            if (!spec) return respond(s, "400 Bad Request", J, err_json(spec.error()));
        }
        {
            std::lock_guard<std::mutex> lock(shared->job_m);
            if (shared->job_active) return respond(s, "409 Conflict", J, err_json("Another test is already running"));
            shared->job_active = true;
            shared->cancel_job = false;
            shared->job = obj({{"name", name}, {"mode", mode}, {"seconds", scv["seconds"]},
                               {"leg", legs.front()}, {"results", Value::array()}});
        }
        std::thread([shared, scv, legs] {
            std::string error;
            for (auto &leg : legs) {
                {
                    std::lock_guard<std::mutex> lock(shared->job_m);
                    if (shared->cancel_job) break;
                    shared->job["leg"] = leg;
                }
                auto run = scenario::run(shared, *shared->args, *shared->host, shared->battery, scv, leg);
                if (!run) { error = run.error(); break; }
                auto &r = run.value();
                const Value &summary = r["summary"];
                Value metrics = Value::object();
                for (const auto *key : {"mean_used_bytes", "peak_used_bytes", "total_bytes", "cluster_frames_lost_to_memory",
                                        "decision_latency_p50_ns", "cluster_frames_late", "sdv", "time_unobserved_ns",
                                        "nav_cache_released_bytes", "caps_by_process", "time_critical_ns", "peak_private",
                                        "idle_return_bytes", "failed_allocations", "min_free_bytes", "duration_ns", "observed_dry_run"})
                    metrics[key] = summary[key];
                std::lock_guard<std::mutex> lock(shared->job_m);
                shared->job["results"].as_array_mut()->push_back(obj({
                    {"mode", leg}, {"session", r["session"]}, {"pass", r["pass"]},
                    {"judged", r["judged"]}, {"summary", metrics}}));
            }
            std::lock_guard<std::mutex> lock(shared->job_m);
            if (!error.empty()) shared->job["error"] = error;
            shared->job["cancelled"] = shared->cancel_job.load();
            shared->job_active = false;
        }).detach();
        return respond(s, "202 Accepted", J, "{\"ok\":true}");
    }
    respond(s, "404 Not Found", "text/plain", "not found");
}

void serve(std::shared_ptr<sys::Listener> listener, std::shared_ptr<Shared> shared) {
    while (true) {
        auto s = listener->accept();
        if (!s) continue;
        std::thread(handle, std::move(s), shared).detach();
    }
}

} // namespace http
} // namespace mg
