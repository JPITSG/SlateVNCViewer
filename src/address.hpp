#pragma once
#include <string>
#include <vector>

namespace slate {
// Where a server listens. Accepts what other viewers accept: "host", "host:1" for
// display 1, "host:5901" and "host::5901" for a port, "[::1]:5901" and "vnc://host".
struct Address {
    std::string host;
    int port = 5900;
    bool operator==(const Address&) const = default;
    std::string text() const; // Shows the port only if it is not the usual one.
};
bool parse(const std::string& text, Address&);

// What a .vnc file from RealVNC, TigerVNC, TightVNC or UltraVNC says.
struct ConnectionFile {
    Address address;
    std::string user, password;
    bool viewOnly = false, shared = true, fullScreen = false;
};
bool parseFile(const std::string& contents, ConnectionFile&);
} // namespace slate
