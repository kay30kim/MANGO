// HTTP/1.1 header helpers shared by mango-host (the API server) and mango-studio (the UI proxy).
#pragma once
#include <optional>
#include <string>
#include <vector>

namespace mg {
namespace http {

bool ieq(const std::string &a, const std::string &b);
// The lines of a request head, without CR.
std::vector<std::string> head_lines(const std::string &head);
std::optional<std::string> header(const std::string &head, const char *name, bool trim_key = false);
// A browser request that came from this page: Host is a loopback name (no DNS rebinding) and
// Origin, when present, names the same host. Requests without Origin (CLI clients) pass.
bool same_origin(const std::string &head);
// host:port whose host is 127.0.0.1, localhost or ::1.
bool is_loopback(const std::string &addr);

} // namespace http
} // namespace mg
