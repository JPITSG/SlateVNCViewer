#include "link.hpp"
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <chrono>

namespace slate {
struct Link::Tls {
    SSL_CTX* context = nullptr;
    SSL* ssl = nullptr;
    BIO_METHOD* method = nullptr;
    bool ended = false;
    Link* link = nullptr;

    ~Tls() {
        if (ssl) SSL_free(ssl);
        if (context) SSL_CTX_free(context);
        if (method) BIO_meth_free(method);
    }
    int fetch(BIO* bio, char* to, int max) {
        BIO_clear_retry_flags(bio);
        if (link->begin == link->end) {
            const int n = ended ? 0 : link->more();
            if (n < 0) BIO_set_retry_read(bio);
            ended = !n;
            if (n <= 0) return n;
        }
        const size_t n = std::min(size_t(max), link->end - link->begin);
        std::memcpy(to, link->ahead.get() + link->begin, n);
        link->begin += n;
        return int(n);
    }
    void create(Link* owner, bool anonymous, const std::string& host) {
        link = owner;
        OPENSSL_init_ssl(OPENSSL_INIT_NO_LOAD_CONFIG, nullptr);
        context = SSL_CTX_new(TLS_client_method());
        method = BIO_meth_new(BIO_TYPE_SOURCE_SINK | BIO_get_new_index(), "link");
        if (!context || !method) throw std::bad_alloc();
        BIO_meth_set_create(method, [](BIO* b) {
            BIO_set_init(b, 1);
            return 1;
        });
        BIO_meth_set_read(method, [](BIO* b, char* to, int max) {
            return static_cast<Tls*>(BIO_get_data(b))->fetch(b, to, max);
        });
        BIO_meth_set_write(method, [](BIO* b, const char* from, int n) {
            BIO_clear_retry_flags(b);
            static_cast<Tls*>(BIO_get_data(b))->link->push({reinterpret_cast<const Byte*>(from), size_t(n)});
            return n;
        });
        BIO_meth_set_ctrl(method,
                          [](BIO*, int command, long, void*) -> long { return command == BIO_CTRL_FLUSH; });
        // The app checks certificates itself, because most VNC servers sign their own.
        SSL_CTX_set_verify(context, SSL_VERIFY_NONE, nullptr);
        SSL_CTX_set_mode(context, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
        SSL_CTX_set_min_proto_version(context, TLS1_2_VERSION);
        bool ready;
        if (anonymous) {
            // TLS 1.3 has no anonymous key exchange.
            ready = SSL_CTX_set_max_proto_version(context, TLS1_2_VERSION) &&
                    SSL_CTX_set_cipher_list(context, "ADH+AESGCM:AECDH+AES:ADH+AES:@SECLEVEL=0");
        } else
            ready =
                SSL_CTX_set_cipher_list(context, "ECDHE+AESGCM:DHE+AESGCM:ECDHE+CHACHA20:ECDHE+AES:DHE+AES:"
                                                 "RSA+AESGCM:RSA+AES:!aNULL:@SECLEVEL=1");
        ssl = SSL_new(context);
        BIO* bio = BIO_new(method);
        if (!ready || !ssl || !bio) throw std::bad_alloc();
        BIO_set_data(bio, this);
        SSL_set_bio(ssl, bio, bio);
        if (host.find(':') == host.npos && host.find_first_not_of("0123456789.") != host.npos)
            SSL_set_tlsext_host_name(ssl, host.c_str());
        SSL_set_connect_state(ssl);
    }
};

Link::Link(Socket s) : socket(std::move(s)) {}
Link::~Link() = default;

void Link::fail(const char* why) {
    const char* none = nullptr;
    failure.compare_exchange_strong(none, why);
    socket.wake();
}
void Link::push(View data) {
    if (failure) return;
    // Skip the queue while it is empty, which is nearly always.
    while (out.empty() && !data.empty()) {
        const int n = socket.send(data.data(), data.size());
        if (!n) return fail("The connection was lost");
        if (n < 0) break;
        bytesOut += std::uint64_t(n);
        data = data.subspan(size_t(n));
    }
    if (data.empty()) return;
    if (out.size() > 64 << 20) return fail("The server stopped reading");
    out.insert(out.end(), data.begin(), data.end());
    full = true;
    socket.wake(); // The reading thread sends the rest once there is room.
}
void Link::flush() {
    while (sent < out.size()) {
        const int n = socket.send(out.data() + sent, out.size() - sent);
        if (!n) return fail("The connection was lost");
        if (n < 0) return;
        bytesOut += std::uint64_t(n);
        sent += size_t(n);
    }
    out.clear();
    sent = 0;
    full = false;
}
void Link::write(View data) {
    std::lock_guard lock(guard);
    if (stopping || failure || data.empty()) return;
    if (tls) {
        while (!data.empty()) {
            ERR_clear_error();
            const int n = SSL_write(tls->ssl, data.data(), int(data.size()));
            if (n <= 0) return fail("The encrypted connection failed");
            data = data.subspan(size_t(n));
        }
    } else if (sealed) {
        while (!data.empty()) {
            const size_t n = std::min<size_t>(data.size(), 8192);
            Bytes message(2 + n + Eax::tagSize);
            message[0] = Byte(n >> 8);
            message[1] = Byte(n);
            sealed->write.seal({message.data(), 2}, data.first(n), message.data() + 2);
            push(message);
            data = data.subspan(n);
        }
    } else
        push(data);
}

int Link::more() {
    // Whatever is left is the start of a message, so this moves little.
    if (begin) std::memmove(ahead.get(), ahead.get() + begin, end - begin);
    end -= begin;
    begin = 0;
    const int n = socket.receive(ahead.get() + end, capacity - end);
    if (n <= 0) return n;
    bytesIn += std::uint64_t(n);
    end += size_t(n);
    return n;
}
int Link::receiveSealed(Byte* to, size_t max) {
    Sealed& s = *sealed;
    while (s.used == s.plain.size()) {
        const View data{ahead.get() + begin, end - begin};
        const size_t size = data.size() < 2 ? 0 : size_t(data[0] << 8 | data[1]);
        if (data.size() < 2 + size + Eax::tagSize) {
            if (const int n = more(); n <= 0) return n;
            continue;
        }
        // Straight to where it has to go, if it fits.
        const bool fits = size <= max;
        s.plain.resize(fits ? 0 : size);
        s.used = 0;
        if (!s.read.open(data.first(2), data.subspan(2, size + Eax::tagSize), fits ? to : s.plain.data()))
            throw Closed("The encrypted connection was tampered with");
        begin += 2 + size + Eax::tagSize;
        if (fits && size) return int(size);
    }
    const size_t n = std::min(max, s.plain.size() - s.used);
    std::memcpy(to, s.plain.data() + s.used, n);
    s.used += n;
    return int(n);
}
int Link::receive(Byte* to, size_t max) {
    if (tls) {
        std::lock_guard lock(guard);
        ERR_clear_error();
        const int n = SSL_read(tls->ssl, to, int(std::min<size_t>(max, 1 << 30)));
        if (n > 0) return n;
        switch (SSL_get_error(tls->ssl, n)) {
        case SSL_ERROR_WANT_READ:
        case SSL_ERROR_WANT_WRITE:
            return -1;
        case SSL_ERROR_ZERO_RETURN:
        case SSL_ERROR_SYSCALL:
            return 0;
        }
        throw Closed("The encrypted connection failed");
    }
    if (sealed) return receiveSealed(to, max);
    if (begin != end) {
        // What came after the last encrypted message.
        const size_t n = std::min(max, end - begin);
        std::memcpy(to, ahead.get() + begin, n);
        begin += n;
        return int(n);
    }
    const int n = socket.receive(to, max);
    if (n > 0) bytesIn += std::uint64_t(n);
    return n;
}
// Sends what did not fit before. Returns whether some of it still has to wait.
bool Link::catchUp() {
    if (!full) return false;
    {
        std::lock_guard lock(guard);
        flush();
        if (full) return true;
    }
    if (drained) drained();
    return false;
}
// Sleeps until something happens.
void Link::pump(int timeout) {
    const bool sending = catchUp();
    if (stopping) throw Closed("Disconnected");
    if (failure) throw Closed(failure);
    if (pause) pause();
    if (!socket.wait(sending, timeout) && idle) idle();
}
size_t Link::read(Byte* to, size_t max) {
    for (;;) {
        if (stopping) throw Closed("Disconnected");
        // Also while there always is more to read, or input would wait for a break.
        catchUp();
        const int n = receive(to, max);
        if (n > 0) return size_t(n);
        if (n == 0) throw Closed("The server closed the connection");
        pump(patience);
    }
}
void Link::cancel() {
    stopping = true;
    socket.wake();
}

void Link::startTls(bool anonymous, const std::string& host) {
    {
        std::lock_guard lock(guard);
        auto next = std::make_unique<Tls>();
        next->create(this, anonymous, host);
        tls = std::move(next);
    }
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + std::chrono::seconds(20);
    for (;;) {
        {
            std::lock_guard lock(guard);
            ERR_clear_error();
            const int n = SSL_do_handshake(tls->ssl);
            if (n == 1) return;
            const int error = SSL_get_error(tls->ssl, n);
            if (error != SSL_ERROR_WANT_READ && error != SSL_ERROR_WANT_WRITE) {
                const char* why = ERR_reason_error_string(ERR_peek_last_error());
                throw Closed(std::string("The server and this viewer could not agree on encryption") +
                             (why ? std::string(" (") + why + ")" : ""));
            }
        }
        if (Clock::now() > deadline) throw Closed("The server did not finish setting up encryption");
        pump(1000);
    }
}
std::string Link::cipher() const {
    if (!tls) return {};
    return std::string(SSL_get_version(tls->ssl)) + " · " + SSL_get_cipher_name(tls->ssl);
}
Proof Link::proof() const {
    Proof result;
    STACK_OF(X509)* chain = tls ? SSL_get_peer_cert_chain(tls->ssl) : nullptr;
    for (int i = 0; chain && i < sk_X509_num(chain); ++i) {
        X509* certificate = sk_X509_value(chain, i);
        Byte* der = nullptr;
        if (const int n = i2d_X509(certificate, &der); n > 0) {
            result.chain.emplace_back(der, der + n);
            OPENSSL_free(der);
        }
        if (i) continue;
        der = nullptr;
        if (const int n = i2d_X509_PUBKEY(X509_get_X509_PUBKEY(certificate), &der); n > 0) {
            result.pin = base64(sha256({View(der, size_t(n))}));
            OPENSSL_free(der);
        }
        char name[256]{};
        if (X509_NAME_get_text_by_NID(X509_get_subject_name(certificate), NID_commonName, name,
                                      sizeof(name)) > 0)
            result.subject = name;
    }
    return result;
}
void Link::startSealed(View readKey, View writeKey, View early) {
    if (early.size() > capacity) throw Violation("The server sent too much before the login");
    std::copy(early.begin(), early.end(), ahead.get());
    begin = 0;
    end = early.size();
    std::lock_guard lock(guard);
    sealed.reset(new Sealed{Eax(readKey), Eax(writeKey), {}});
}
void Link::stopSealed() {
    std::lock_guard lock(guard);
    sealed.reset();
}
} // namespace slate
