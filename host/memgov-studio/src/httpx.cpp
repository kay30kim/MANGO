#include "httpx.hpp"

#include <algorithm>
#include <cctype>

#include "util.hpp"

namespace mg {
namespace http {

bool ieq(const std::string &a, const std::string &b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return tolower((unsigned char)x) == tolower((unsigned char)y); });
}

std::vector<std::string> head_lines(const std::string &head) {
    std::vector<std::string> out;
    for (auto &l : split(head, '\n')) {
        std::string s = l;
        if (!s.empty() && s.back() == '\r') s.pop_back();
        out.push_back(s);
    }
    if (!out.empty() && out.back().empty()) out.pop_back();
    return out;
}

std::optional<std::string> header(const std::string &head, const char *name, bool trim_key) {
    auto ls = head_lines(head);
    for (size_t i = 1; i < ls.size(); i++) {
        size_t c = ls[i].find(':');
        if (c == std::string::npos) continue;
        std::string k = ls[i].substr(0, c);
        if (trim_key) k = trim(k);
        if (ieq(k, name)) return trim(ls[i].substr(c + 1));
    }
    return std::nullopt;
}

bool same_origin(const std::string &head) {
    auto host = header(head, "host"), origin = header(head, "origin");
    bool local = false;
    if (host) {
        size_t c = host->rfind(':');
        std::string name = c == std::string::npos ? *host : host->substr(0, c);
        local = name == "127.0.0.1" || name == "localhost" || name == "[::1]";
    }
    if (!local) return false;  // reject DNS rebinding to the local listener
    if (host && origin) return ieq(*origin, "http://" + *host);
    return host.has_value();  // local CLI clients do not send Origin
}

bool is_loopback(const std::string &addr) {
    size_t c = addr.rfind(':');
    std::string h = c == std::string::npos ? addr : addr.substr(0, c);
    return h == "127.0.0.1" || h == "localhost" || h == "[::1]" || h == "::1";
}

} // namespace http
} // namespace mg
