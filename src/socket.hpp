#pragma once
#include "address.hpp"
#include "geometry.hpp"
#include <atomic>
#include <memory>
#include <string>

namespace slate {
// A TCP connection tuned for small messages that must not wait. It never blocks
// except in wait().
class Socket {
    struct State;
    std::unique_ptr<State> state;
    explicit Socket(std::unique_ptr<State>);
    friend class Listener;

  public:
    Socket(Socket&&) noexcept;
    Socket& operator=(Socket&&) noexcept;
    ~Socket();
    // Tries every address of the host, starting the next one before the last gives up.
    static Socket connect(const Address&, const std::atomic<bool>& stop, int timeout = 15000);
    int receive(Byte*, size_t);    // 0 at the end, -1 if there is nothing yet.
    int send(const Byte*, size_t); // -1 if there is no room yet, 0 if the connection is lost.
    // Waits for data, for room to send if asked, or for wake(). False after the
    // timeout in milliseconds, -1 for none.
    bool wait(bool sending, int timeout);
    void wake();   // From any thread.
    void finish(); // Tells the other side that this was all, even while a thread still sends.
    std::string peer() const;
    double roundTrip() const; // What TCP measured, in milliseconds, or a negative number.
};
int freePort(); // One that this PC does not use at the moment, or 0.
// Waits for servers that connect to the viewer.
class Listener {
    struct State;
    std::unique_ptr<State> state;

  public:
    explicit Listener(int port);
    ~Listener();
    // Waits a moment. Returns nothing if nobody connected.
    std::unique_ptr<Socket> accept(int timeout);
};
} // namespace slate
