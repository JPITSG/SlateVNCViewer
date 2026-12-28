#include "socket.hpp"
#include "reader.hpp"
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace slate {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
#ifdef _WIN32
using Handle = SOCKET;
constexpr Handle none = INVALID_SOCKET;
void closeSocket(Handle h) {
    closesocket(h);
}
int lastError() {
    return WSAGetLastError();
}
bool busy(int e) {
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
}
constexpr int bothWays = SD_BOTH, refused = WSAECONNREFUSED, timedOut = WSAETIMEDOUT,
              unreachable = WSAEHOSTUNREACH, noRoute = WSAENETUNREACH;
struct Startup {
    Startup() {
        WSADATA data;
        WSAStartup(MAKEWORD(2, 2), &data);
    }
};
void start() {
    static Startup once;
}
#else
using Handle = int;
constexpr Handle none = -1;
void closeSocket(Handle h) {
    close(h);
}
int lastError() {
    return errno;
}
bool busy(int e) {
    return e == EAGAIN || e == EWOULDBLOCK || e == EINPROGRESS || e == EINTR;
}
constexpr int bothWays = SHUT_RDWR, refused = ECONNREFUSED, timedOut = ETIMEDOUT, unreachable = EHOSTUNREACH,
              noRoute = ENETUNREACH;
void start() {
    static const auto old = signal(SIGPIPE, SIG_IGN);
    (void)old;
}
#endif
void option(Handle h, int level, int name, int value) {
    setsockopt(h, level, name, reinterpret_cast<const char*>(&value), sizeof(value));
}
// No call waits in it, and no program started from here inherits it. The SSH client
// would otherwise keep connections open that the viewer has closed.
void prepare(Handle h) {
#ifdef _WIN32
    u_long on = 1;
    ioctlsocket(h, FIONBIO, &on);
    SetHandleInformation(reinterpret_cast<HANDLE>(h), HANDLE_FLAG_INHERIT, 0);
#else
    fcntl(h, F_SETFL, fcntl(h, F_GETFL) | O_NONBLOCK);
    fcntl(h, F_SETFD, FD_CLOEXEC);
#endif
}
// An answer from the computer says more than an address family this one cannot use.
int weight(int error) {
    if (error == refused) return 3;
    if (error == timedOut) return 2;
    return error == unreachable || error == noRoute;
}
std::string reason(int error, const Address& to) {
    const std::string where = to.host + " port " + std::to_string(to.port);
    if (error == refused) return "Nothing answers at " + where + ". Check that the VNC server is running";
    if (error == timedOut) return "No answer from " + where + ". Check the address and the firewall";
    if (error == unreachable || error == noRoute) return "This PC has no route to " + to.host;
    return "Could not connect to " + where + " (error " + std::to_string(error) + ")";
}

// Looking up a name cannot be interrupted, so it gets a thread that may outlive the request.
struct Lookup {
    std::mutex guard;
    std::condition_variable ready;
    bool done = false;
    addrinfo* list = nullptr;
    ~Lookup() {
        if (list) freeaddrinfo(list);
    }
};
std::shared_ptr<Lookup> resolve(const Address& to, const std::atomic<bool>& stop) {
    auto lookup = std::make_shared<Lookup>();
    std::thread([lookup, to] {
        addrinfo hints{}, *list = nullptr;
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        const int failed = getaddrinfo(to.host.c_str(), std::to_string(to.port).c_str(), &hints, &list);
        std::lock_guard lock(lookup->guard);
        lookup->list = failed ? nullptr : list;
        lookup->done = true;
        lookup->ready.notify_all();
    }).detach();
    std::unique_lock lock(lookup->guard);
    while (!lookup->done) {
        if (stop) throw Closed("Cancelled");
        lookup->ready.wait_for(lock, 25ms);
    }
    if (!lookup->list) throw Closed("There is no computer named " + to.host + " on this network");
    return lookup;
}
std::string numeric(const sockaddr_storage& a, socklen_t size) {
    char host[NI_MAXHOST]{};
    if (getnameinfo(reinterpret_cast<const sockaddr*>(&a), size, host, sizeof(host), nullptr, 0,
                    NI_NUMERICHOST))
        return {};
    std::string text(host);
    return text.rfind("::ffff:", 0) == 0 ? text.substr(7) : text;
}
} // namespace

struct Socket::State {
    Handle handle;
#ifdef _WIN32
    WSAEVENT network = WSACreateEvent(), signal = CreateEventW(nullptr, FALSE, FALSE, nullptr);
#else
    int signal = eventfd(0, EFD_NONBLOCK);
#endif
    explicit State(Handle h) : handle(h) {
        prepare(h);
        option(h, IPPROTO_TCP, TCP_NODELAY, 1);
        option(h, SOL_SOCKET, SO_KEEPALIVE, 1);
#ifdef _WIN32
        DWORD returned{};
        // Notice a server that vanished within half a minute.
        tcp_keepalive alive{1, 10000, 2000};
        WSAIoctl(h, SIO_KEEPALIVE_VALS, &alive, sizeof(alive), nullptr, 0, &returned, nullptr, nullptr);
#ifdef SIO_TCP_SET_ACK_FREQUENCY
        // A server that uses Nagle holds the end of an update until this PC
        // acknowledges its start. Windows otherwise delays that by up to 40 ms.
        TCP_ACK_FREQUENCY_PARAMETERS frequency{1};
        WSAIoctl(h, SIO_TCP_SET_ACK_FREQUENCY, &frequency, sizeof(frequency), nullptr, 0, &returned, nullptr,
                 nullptr);
#endif
        WSAEventSelect(h, network, FD_READ | FD_WRITE | FD_CLOSE);
#else
        option(h, IPPROTO_TCP, TCP_KEEPIDLE, 10);
        option(h, IPPROTO_TCP, TCP_KEEPINTVL, 2);
        option(h, IPPROTO_TCP, TCP_KEEPCNT, 8);
        option(h, IPPROTO_TCP, TCP_QUICKACK, 1);
#endif
    }
    ~State() {
        closeSocket(handle);
#ifdef _WIN32
        WSACloseEvent(network);
        CloseHandle(signal);
#else
        close(signal);
#endif
    }
};
Socket::Socket(std::unique_ptr<State> s) : state(std::move(s)) {}
Socket::Socket(Socket&&) noexcept = default;
Socket& Socket::operator=(Socket&&) noexcept = default;
Socket::~Socket() = default;

Socket Socket::connect(const Address& to, const std::atomic<bool>& stop, int timeout) {
    start();
    const auto lookup = resolve(to, stop);
    struct Attempts {
        std::vector<Handle> open;
        ~Attempts() {
            for (Handle h : open)
                closeSocket(h);
        }
    } attempts;
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout);
    auto nextStart = Clock::now();
    const addrinfo* next = lookup->list;
    int error = 0;
    const auto failed = [&](int code) {
        if (!error || weight(code) > weight(error)) error = code;
    };
    while (Clock::now() < deadline) {
        if (stop) throw Closed("Cancelled");
        if (next && (attempts.open.empty() || Clock::now() >= nextStart)) {
            const addrinfo* a = next;
            next = next->ai_next;
            const Handle h = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
            if (h == none) {
                failed(lastError());
                continue;
            }
            attempts.open.push_back(h);
            prepare(h);
            nextStart = Clock::now() + 250ms;
            if (::connect(h, a->ai_addr, socklen_t(a->ai_addrlen)) && !busy(lastError())) {
                failed(lastError());
                closeSocket(h);
                attempts.open.pop_back();
                continue;
            }
        }
        if (attempts.open.empty()) {
            if (!next) break;
            continue;
        }
        fd_set writable, broken;
        FD_ZERO(&writable);
        FD_ZERO(&broken);
        Handle highest = 0;
        for (Handle h : attempts.open) {
            FD_SET(h, &writable);
            FD_SET(h, &broken);
            highest = std::max(highest, h);
        }
        timeval pause{0, 25000};
        if (select(int(highest + 1), nullptr, &writable, &broken, &pause) <= 0) continue;
        for (size_t i = 0; i < attempts.open.size();) {
            const Handle h = attempts.open[i];
            if (!FD_ISSET(h, &writable) && !FD_ISSET(h, &broken)) {
                ++i;
                continue;
            }
            int result = 0;
            socklen_t size = sizeof(result);
            getsockopt(h, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&result), &size);
            attempts.open.erase(attempts.open.begin() + std::ptrdiff_t(i));
            if (!result && FD_ISSET(h, &writable)) return Socket(std::make_unique<State>(h));
            closeSocket(h);
            failed(result ? result : refused);
            nextStart = Clock::now();
        }
    }
    if (!attempts.open.empty()) failed(timedOut);
    throw Closed(reason(error ? error : timedOut, to));
}

int Socket::receive(Byte* to, size_t max) {
    const auto n = recv(state->handle, reinterpret_cast<char*>(to), int(std::min<size_t>(max, 1 << 30)), 0);
    if (n >= 0) return int(n);
    if (busy(lastError())) return -1;
    return 0;
}
int Socket::send(const Byte* from, size_t size) {
    const auto n =
        ::send(state->handle, reinterpret_cast<const char*>(from), int(std::min<size_t>(size, 1 << 30)), 0);
    if (n >= 0) return int(n);
    return busy(lastError()) ? -1 : 0;
}
bool Socket::wait(bool sending, int timeout) {
#ifdef _WIN32
    (void)sending; // Windows reports room by itself once a send has failed.
    const HANDLE events[]{state->network, state->signal};
    const DWORD result = WaitForMultipleObjects(2, events, FALSE, timeout < 0 ? INFINITE : DWORD(timeout));
    if (result == WAIT_OBJECT_0) {
        WSANETWORKEVENTS happened;
        WSAEnumNetworkEvents(state->handle, state->network, &happened);
    }
    return result != WAIT_TIMEOUT;
#else
    pollfd events[]{{state->handle, short(POLLIN | (sending ? POLLOUT : 0)), 0}, {state->signal, POLLIN, 0}};
    const int n = poll(events, 2, timeout);
    if (events[1].revents) {
        std::uint64_t value;
        if (read(state->signal, &value, sizeof(value)) < 0) return true;
    }
    return n != 0;
#endif
}
void Socket::wake() {
#ifdef _WIN32
    SetEvent(state->signal);
#else
    const std::uint64_t one = 1;
    if (write(state->signal, &one, sizeof(one)) < 0) return;
#endif
}
void Socket::finish() {
    shutdown(state->handle, bothWays);
}
std::string Socket::peer() const {
    sockaddr_storage a{};
    socklen_t size = sizeof(a);
    return getpeername(state->handle, reinterpret_cast<sockaddr*>(&a), &size) ? "" : numeric(a, size);
}
double Socket::roundTrip() const {
#ifdef _WIN32
#ifdef SIO_TCP_INFO
    DWORD version = 0, returned = 0;
    TCP_INFO_v0 info{};
    if (!WSAIoctl(state->handle, SIO_TCP_INFO, &version, sizeof(version), &info, sizeof(info), &returned,
                  nullptr, nullptr) &&
        info.RttUs)
        return info.RttUs / 1000.0;
#endif
#else
    tcp_info info{};
    socklen_t size = sizeof(info);
    if (!getsockopt(state->handle, IPPROTO_TCP, TCP_INFO, &info, &size)) return info.tcpi_rtt / 1000.0;
#endif
    return -1;
}

int freePort() {
    start();
    const Handle h = socket(AF_INET, SOCK_STREAM, 0);
    if (h == none) return 0;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof(a);
    const bool found = !bind(h, reinterpret_cast<sockaddr*>(&a), size) &&
                       !getsockname(h, reinterpret_cast<sockaddr*>(&a), &size);
    closeSocket(h);
    return found ? ntohs(a.sin_port) : 0;
}

struct Listener::State {
    Handle handles[2]{none, none};
    ~State() {
        for (Handle h : handles)
            if (h != none) closeSocket(h);
    }
};
Listener::Listener(int port) : state(std::make_unique<State>()) {
    start();
    int error = 0;
    for (int i = 0; i < 2; ++i) {
        const Handle h = socket(i ? AF_INET6 : AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (h == none) continue;
#ifdef _WIN32
        option(h, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
#else
        option(h, SOL_SOCKET, SO_REUSEADDR, 1);
#endif
        sockaddr_storage a{};
        socklen_t size;
        if (i) {
            option(h, IPPROTO_IPV6, IPV6_V6ONLY, 1);
            auto& v6 = reinterpret_cast<sockaddr_in6&>(a);
            v6.sin6_family = AF_INET6;
            v6.sin6_port = htons(std::uint16_t(port));
            size = sizeof(v6);
        } else {
            auto& v4 = reinterpret_cast<sockaddr_in&>(a);
            v4.sin_family = AF_INET;
            v4.sin_port = htons(std::uint16_t(port));
            size = sizeof(v4);
        }
        if (bind(h, reinterpret_cast<sockaddr*>(&a), size) || listen(h, 8)) {
            error = lastError();
            closeSocket(h);
        } else {
            prepare(h);
            state->handles[i] = h;
        }
    }
    if (state->handles[0] == none && state->handles[1] == none)
        throw Closed("Another program uses port " + std::to_string(port) + " (error " +
                     std::to_string(error) + ")");
}
Listener::~Listener() = default;
std::unique_ptr<Socket> Listener::accept(int timeout) {
    fd_set readable;
    FD_ZERO(&readable);
    Handle highest = 0;
    for (Handle h : state->handles)
        if (h != none) {
            FD_SET(h, &readable);
            highest = std::max(highest, h);
        }
    timeval pause{timeout / 1000, timeout % 1000 * 1000};
    if (select(int(highest + 1), &readable, nullptr, nullptr, &pause) <= 0) return nullptr;
    for (Handle h : state->handles)
        if (h != none && FD_ISSET(h, &readable)) {
            const Handle client = ::accept(h, nullptr, nullptr);
            if (client != none)
                return std::unique_ptr<Socket>(new Socket(std::make_unique<Socket::State>(client)));
        }
    return nullptr;
}
} // namespace slate
