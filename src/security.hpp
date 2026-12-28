#pragma once
#include "link.hpp"

namespace slate {
struct Credentials {
    std::string user, password;
    ~Credentials() { wipe(password); }
};
// The server turned the login down. The text comes from the server if it gave a reason.
struct Denied : std::runtime_error {
    bool tooMany;
    Denied(const std::string& why, bool many) : runtime_error(why), tooMany(many) {}
};

class Guard {
  public:
    virtual ~Guard() = default;
    // Fills in what is missing. False means that the user cancelled.
    virtual bool credentials(Credentials&, bool user, bool password) = 0;
    // Whether this server is the one the user expects.
    virtual bool trust(const Proof&) = 0;
    // Whether this much protection is enough: whether others can read the session, and
    // whether the server proved who it is. Comes once, before anything secret leaves.
    virtual bool enough(bool encrypted, bool proven) = 0;
    virtual void log(const std::string&) = 0;
};

enum class Protection { Automatic, Required, Off };

struct Session {
    int minor = 8;         // Of the protocol version, 3.x.
    std::string method;    // How the login worked.
    std::string cipher;    // Empty without encryption.
    bool verified = false; // Whether the server proved who it is.
    bool extended = false; // TightVNC lists its capabilities after ServerInit.
};
// Agrees on a version, protects the connection and signs in.
Session authenticate(Link&, Reader&, Guard&, Credentials&, const std::string& host, Protection);
} // namespace slate
