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
    Mutex guard; // For everything below.
    Bytes out;   // What did not fit yet.
    size_t sent = 0;
    std::unique_ptr<Tls> tls;
    struct Sealed {
        Eax read, write;
        Bytes in, plain; // One message, then its contents.
        size_t need = 0, have = 0, used = 0, size = 0;
    };
    std::unique_ptr<Sealed> sealed;
    std::atomic<std::uint64_t> bytesIn{}, bytesOut{};

    void push(View);
    void flush();
    int receive(Byte*, size_t); // Like Socket's, after decryption.
    int receiveSealed(Byte*, size_t);
    void pump(int timeout);

  public:
    explicit Link(Socket);
    ~Link();
    size_t read(Byte*, size_t) override;
    void write(View);
    // Ends reading and writing from any thread.
    void cancel();
    bool cancelled() const { return stopping; }
    // Whether earlier messages still wait for the network.
    bool congested() const { return full; }
    // Reading calls "pause" before it waits, and "idle" when that takes longer than
    // this many milliseconds.
    int patience = -1;
    std::function<void()> pause, idle;
    Socket& raw() { return socket; }
    std::uint64_t received() const { return bytesIn; }
    std::uint64_t transmitted() const { return bytesOut; }

    // Continues with TLS. Anonymous connections hide the traffic but prove nothing.
    void startTls(bool anonymous, const std::string& host);
    std::string cipher() const;
    Proof proof() const;
    // Continues with RSA-AES, or without it again.
    void startSealed(View readKey, View writeKey);
    void stopSealed();
};
} // namespace slate
