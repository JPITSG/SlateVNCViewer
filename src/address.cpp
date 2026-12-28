#include "address.hpp"
#include "crypto.hpp"
#include <algorithm>
#include <map>
#include <sstream>

namespace slate {
namespace {
std::string trim(const std::string& s) {
    const auto first = s.find_first_not_of(" \t\r\n"), last = s.find_last_not_of(" \t\r\n");
    return first == s.npos ? "" : s.substr(first, last - first + 1);
}
bool number(const std::string& s, int& out) {
    if (s.empty() || s.size() > 5 || s.find_first_not_of("0123456789") != s.npos) return false;
    out = std::stoi(s);
    return out <= 65535;
}
} // namespace

std::string Address::text() const {
    const bool v6 = host.find(':') != host.npos;
    if (port == 5900) return host;
    // Other viewers take a number below 100 for a display.
    return (v6 ? "[" + host + "]" : host) + (port < 100 ? "::" : ":") + std::to_string(port);
}
bool parse(const std::string& input, Address& out) {
    std::string s = trim(input);
    bool url = false;
    if (s.size() >= 6 && s.substr(0, 6) == "vnc://") {
        s = s.substr(6, s.find_first_of("/?", 6) - 6);
        if (const auto at = s.rfind('@'); at != s.npos) s = s.substr(at + 1);
        url = true;
    }
    if (s.empty() || s.find_first_of(" \t/\\\"<>|") != s.npos) return false;
    std::string host = s, rest;
    if (s[0] == '[') {
        const auto end = s.find(']');
        if (end == s.npos) return false;
        host = s.substr(1, end - 1);
        rest = s.substr(end + 1);
        if (!rest.empty() && rest[0] != ':') return false;
    } else if (const auto colon = s.find(':'); colon != s.npos) {
        // More than one separate colon can only be an IPv6 address without a port.
        const bool twice = s.compare(colon, 2, "::") == 0;
        if (s.find(':', colon + (twice ? 2 : 1)) == s.npos && !(twice && colon == 0)) {
            host = s.substr(0, colon);
            rest = s.substr(colon);
        }
    }
    Address result{host, 5900};
    if (!rest.empty()) {
        const bool twice = rest.size() > 1 && rest[1] == ':';
        int n = 0;
        if (!number(rest.substr(twice ? 2 : 1), n)) return false;
        result.port = twice || url || n >= 100 ? n : 5900 + n;
    }
    if (result.host.empty() || result.port < 1) return false;
    out = result;
    return true;
}

bool parseFile(const std::string& contents, ConnectionFile& out) {
    std::map<std::string, std::string> values;
    std::istringstream lines(contents);
    for (std::string line; std::getline(lines, line);) {
        const auto equals = line.find('=');
        if (equals == line.npos) continue;
        std::string name = trim(line.substr(0, equals));
        std::transform(name.begin(), name.end(), name.begin(),
                       [](unsigned char c) { return char(tolower(c)); });
        std::string value = trim(line.substr(equals + 1));
        if (value.size() > 1 && value.front() == '"' && value.back() == '"')
            value = value.substr(1, value.size() - 2);
        values.emplace(name, value);
    }
    auto first = [&](std::initializer_list<const char*> names) -> std::string {
        for (auto name : names)
            if (const auto it = values.find(name); it != values.end() && !it->second.empty())
                return it->second;
        return {};
    };
    auto flag = [&](std::initializer_list<const char*> names, bool standard) {
        const auto v = first(names);
        return v.empty() ? standard : v == "1" || v == "true" || v == "True" || v == "yes" || v == "on";
    };
    ConnectionFile file;
    if (!parse(first({"host", "servername"}), file.address)) return false;
    // TightVNC and UltraVNC keep the port on a line of its own.
    if (int port = 0; number(first({"port"}), port) && port > 0) file.address.port = port;
    file.user = first({"username", "user"});
    file.password = revealPassword(first({"password"}));
    file.viewOnly = flag({"viewonly"}, false);
    file.shared = flag({"shared"}, true);
    file.fullScreen = flag({"fullscreen"}, false);
    out = std::move(file);
    return true;
}
} // namespace slate
