#pragma once
#include "platform.hpp"
#include "socket.hpp"

namespace slate {
// Reaches a server through an SSH server, with the SSH client that is part of Windows.
class Tunnel {
    Handle process, job, errors;
    int port{};

  public:
    // The gateway is "host", "user@host" or "user@host:port".
    Tunnel(const Text& gateway, const Address& target);
    ~Tunnel();
    Socket connect(const std::atomic<bool>& stop);
};
// SSH starts this app to ask for a password or whether to trust a gateway. Returns
// false if this is not such a start.
bool answerSsh(int& code);
} // namespace slate
