#pragma once
#include "crypto.hpp"
#include "reader.hpp"
#include "socket.hpp"
#include "sync.hpp"
#include <functional>
#include <optional>

namespace slate {
// What a server's certificate or key says about it.
struct Proof {
    std::vector<Bytes> chain; // DER certificates, the server's own first. Empty for RSA-AES.
    std::string pin;          // SHA-256 of the public key in Base64.
    std::string subject;
};

// The connection as the protocol sees it, with or without encryption. One thread
// reads. Any thread may write, and the data leaves right away if there is room.
class Link final : public Source {
    struct Tls;
    Socket socket;
    std::atomic<bool> stopping{}, full{};
    std::atomic<const char*> failure{}; // Why nothing can be sent any more.
    Mutex guard;                        // For everything below.
    Bytes out;                          // What did not fit yet.
    size_t sent = 0;
    std::unique_ptr<Tls> tls;
    struct Sealed {
        Eax read, write;
        Bytes plain; // The contents of a message that did not fit where they had to go.
        size_t used = 0;
    };
    std::unique_ptr<Sealed> sealed;
    std::atomic<std::uint64_t> bytesIn{}, bytesOut{};
    // Whole reads from the network, before decryption. Only the reading thread uses this.
    // It holds any message of RSA-AES.
    static constexpr size_t capacity = 128 * 1024;
    std::unique_ptr<Byte[]> ahead{new Byte[capacity]};
    size_t begin = 0, end = 0;

    // None of these throw, because the TLS library calls them. The reading thread
    // reports a failure once there is nothing left to read.
    void push(View);
    void flush();
    void fail(const char* why);
    bool catchUp();
    // Like Socket's. The first reads ahead, the others return data after decryption.
    int more();
    int receive(Byte*, size_t);
    int receiveSealed(Byte*, size_t);
    void pump(int timeout);

  public:
    explicit Link(Socket);
    ~Link();
    size_t read(Byte*, size_t) override;
    void check() override {
        if (stopping) throw Closed("Disconnected");
    }
    void write(View);
    // Ends reading and writing from any thread.
    void cancel();
    bool cancelled() const { return stopping; }
    // Whether earlier messages still wait for the network.
    bool congested() const { return full; }
    // Reading calls "pause" before it waits, and "idle" when that takes longer than
    // this many milliseconds. It calls "drained" when nothing is congested any more.
    int patience = -1;
    std::function<void()> pause, idle, drained;
    Socket& raw() { return socket; }
    std::uint64_t received() const { return bytesIn; }
    std::uint64_t transmitted() const { return bytesOut; }

    // Continues with TLS. Anonymous connections hide the traffic but prove nothing.
    void startTls(bool anonymous, const std::string& host);
    std::string cipher() const;
    Proof proof() const;
    // Continues with RSA-AES, or without it again. Some of it may have arrived already.
    void startSealed(View readKey, View writeKey, View early);
    void stopSealed();
};
} // namespace slate
