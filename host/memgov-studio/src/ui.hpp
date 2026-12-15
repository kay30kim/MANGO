// mango-studio: the web UI, and nothing else. It serves the page and relays /api/* to a mango-host,
// adding the bearer token, so the browser never holds the token and every request stays same-origin.
#pragma once
#include <optional>
#include <string>
#include <vector>

#include "sys.hpp"

namespace mg {
namespace ui {

struct Config {
    std::string host_url = "http://127.0.0.1:7340";  // the mango-host API
    std::string listen = "127.0.0.1:7341";           // where the UI is served (loopback only)
    std::optional<std::string> token;
    bool open = false;
    std::string page;  // the UI document
};

// "http://host:port[/]" -> "host:port"; empty and *error on anything else (https is not supported).
std::string host_address(const std::string &url, std::string *error);

// Sends one request to the host and returns its raw HTTP response. `forward_headers` are extra
// header lines ("Content-Type: ...") copied from the browser request.
std::optional<std::string> forward(const Config &c, const std::string &method, const std::string &target, const std::string &body,
                                   const std::string &content_type, std::string *error);

// Serves one connection: GET / is the page, /api/* is relayed, the rest is 404.
void handle(sys::Socket &s, const Config &c);

// Parses the mango-studio command line; false and *error on a bad one.
bool parse_args(const std::vector<std::string> &raw, Config &c, std::string *error);

int run(const std::vector<std::string> &raw, const std::string &page);

} // namespace ui
} // namespace mg
