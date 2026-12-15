#include "ui.hpp"

#include <iostream>
#include <thread>

#include "httpx.hpp"
#include "util.hpp"

namespace mg {
namespace ui {

std::string host_address(const std::string &url, std::string *error) {
    const std::string scheme = "http://";
    if (url.compare(0, scheme.size(), scheme) != 0) {
        if (error) *error = "the host URL must start with http:// (use an ssh tunnel for a remote host): " + url;
        return "";
    }
    std::string rest = url.substr(scheme.size());
    while (!rest.empty() && rest.back() == '/') rest.pop_back();
    if (rest.empty() || rest.find('/') != std::string::npos || rest.rfind(':') == std::string::npos) {
        if (error) *error = "expected http://host:port, got " + url;
        return "";
    }
    return rest;
}

std::optional<std::string> forward(const Config &c, const std::string &method, const std::string &target, const std::string &body,
                                   const std::string &content_type, std::string *error) {
    std::string addr = host_address(c.host_url, error);
    if (addr.empty()) return std::nullopt;
    std::string err;
    auto s = sys::Socket::connect(addr, &err);
    if (!s) {
        if (error) *error = "mango-host unreachable at " + addr + ": " + err;
        return std::nullopt;
    }
    s->set_timeouts(15, 10);
    std::string req = method + " " + target + " HTTP/1.1\r\nHost: " + addr + "\r\nConnection: close\r\n";
    if (c.token) req += "Authorization: Bearer " + *c.token + "\r\n";
    if (!content_type.empty()) req += "Content-Type: " + content_type + "\r\n";
    req += sfmt("Content-Length: %zu\r\n\r\n", body.size()) + body;
    if (!s->write_all(req)) {
        if (error) *error = "cannot send to mango-host at " + addr;
        return std::nullopt;
    }
    std::string out;
    char buf[16384];
    while (true) {
        long n = s->read(buf, sizeof buf);
        if (n <= 0) break;
        out.append(buf, (size_t)n);
        if (out.size() > (64u << 20)) break;
    }
    if (out.compare(0, 5, "HTTP/") != 0) {
        if (error) *error = "mango-host at " + addr + " sent no HTTP response";
        return std::nullopt;
    }
    return out;
}

// Studio does not link the JSON library: error messages only need string escaping.
static std::string quote(const std::string &t) {
    std::string o = "\"";
    for (unsigned char ch : t) {
        if (ch == '"' || ch == '\\') o += (char)'\\', o += (char)ch;
        else if (ch < 0x20) o += sfmt("\\u%04x", ch);
        else o += (char)ch;
    }
    return o + "\"";
}

static void respond(sys::Socket &s, const char *code, const char *ctype, const std::string &body) {
    s.write_all(sfmt("HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n", code, ctype,
                     body.size()) +
                body);
}

void handle(sys::Socket &s, const Config &c) {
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
    auto ls = http::head_lines(head);
    auto req = split_ws(ls.empty() ? "" : ls[0]);
    std::string method = req.size() > 0 ? req[0] : "", target = req.size() > 1 ? req[1] : "/";
    size_t qm = target.find('?');
    std::string path = qm == std::string::npos ? target : target.substr(0, qm);
    size_t length = 0;
    if (auto cl = http::header(head, "content-length", true))
        if (auto v = parse_u64(*cl)) length = (size_t)std::min<uint64_t>(*v, 8192);
    std::string body = buf.substr(header_end);
    while (body.size() < length) {
        long n = s.read(chunk, sizeof chunk);
        if (n <= 0) break;
        body.append(chunk, (size_t)n);
    }
    body = trim(body.substr(0, std::min(body.size(), length)));
    // The browser talks to this loopback server only; the token never leaves this process.
    if (!http::same_origin(head))
        return respond(s, "403 Forbidden", "application/json", "{\"ok\":false,\"error\":\"cross-origin requests are forbidden\"}");
    if (method == "GET" && (path == "/" || path == "/index.html")) return respond(s, "200 OK", "text/html; charset=utf-8", c.page);
    if ((method != "GET" && method != "POST") || path.compare(0, 5, "/api/") != 0) return respond(s, "404 Not Found", "text/plain", "not found");
    std::string error;
    auto ct = http::header(head, "content-type", true);
    auto out = forward(c, method, target, body, ct ? *ct : "", &error);
    if (!out) return respond(s, "502 Bad Gateway", "application/json", "{\"ok\":false,\"error\":" + quote(error) + "}");
    s.write_all(*out);
}

bool parse_args(const std::vector<std::string> &raw, Config &c, std::string *error) {
    if (error) error->clear();
    if (auto t = sys::getenv_str("MANGO_TOKEN"); t && !trim(*t).empty()) c.token = trim(*t);
    if (auto u = sys::getenv_str("MANGO_HOST_URL"); u && !u->empty()) c.host_url = *u;
    for (size_t i = 1; i < raw.size(); i++) {
        const std::string &k = raw[i];
        auto val = [&]() -> std::string {
            if (++i >= raw.size()) {
                if (error) *error = k + " needs a value";
                return "";
            }
            return raw[i];
        };
        if (k == "--host-url") c.host_url = val();
        else if (k == "--http") c.listen = val();
        else if (k == "--open") c.open = true;
        else if (k == "--token-file") {
            std::string text;
            if (!sys::read_file(sys::fs::u8path(val()), text)) {
                if (error) *error = "cannot read the token file";
                return false;
            }
            c.token = trim(text);
        } else {
            if (error) *error = "unknown option " + k;
            return false;
        }
        if (error && !error->empty()) return false;
    }
    std::string e;
    if (host_address(c.host_url, &e).empty()) {
        if (error) *error = e;
        return false;
    }
    if (!http::is_loopback(c.listen)) {
        if (error) *error = "the UI is served on loopback only (it holds the token): " + c.listen;
        return false;
    }
    return true;
}

int run(const std::vector<std::string> &raw, const std::string &page) {
    Config c;
    c.page = page;
    std::string error;
    if (!parse_args(raw, c, &error)) {
        std::cerr << "mango-studio: " << error << "\n"
                  << "usage: mango-studio [--host-url http://127.0.0.1:7340] [--token-file <path>] [--http 127.0.0.1:7341] [--open]\n"
                  << "       MANGO_HOST_URL and MANGO_TOKEN set the same defaults.\n";
        return 2;
    }
    auto listener = sys::Listener::bind(c.listen, &error);
    if (!listener) {
        std::cerr << "mango-studio: cannot serve the UI on " << c.listen << ": " << error << "\n";
        return 1;
    }
    std::string bound = listener->local_addr();
    std::cout << "mango-studio: UI at http://" << bound << "/  ->  mango-host at " << c.host_url << "\n" << std::flush;
    // Say early whether the host is there; the UI keeps retrying either way.
    std::string probe_error;
    if (auto r = forward(c, "GET", "/api/info", "", "", &probe_error)) {
        if (r->compare(0, 12, "HTTP/1.1 401") == 0) std::cerr << "mango-studio: warning: mango-host rejected the token (set MANGO_TOKEN or --token-file)\n";
    } else
        std::cerr << "mango-studio: warning: " << probe_error << " (the UI will connect when the host is up)\n";
    if (c.open) sys::open_browser("http://" + bound + "/");
    std::shared_ptr<sys::Listener> l(std::move(listener));
    while (true) {
        auto s = l->accept();
        if (!s) continue;
        std::thread([sp = std::shared_ptr<sys::Socket>(std::move(s)), c] { handle(*sp, c); }).detach();
    }
}

} // namespace ui
} // namespace mg
