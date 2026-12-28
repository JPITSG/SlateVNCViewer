// A viewer without a window for the tests. It prints what happens and follows commands
// from standard input: "save FILE", "key SYM SCANCODE", "move X Y BUTTONS", "copy TEXT", "resize W H",
// "wait MS", "stats", "hide", "show", "refresh", "repaint", "quality N ENCODING", "power N" and "quit".
#include "client.hpp"
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#ifdef __GLIBC__
#include <malloc.h>
#include <unistd.h>
#endif
using namespace slate;

#ifdef __GLIBC__
// Memory that the viewer gives back must not hold the password any more.
static std::string secret;
void* operator new(size_t n) {
    if (void* p = std::malloc(n)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept {
    if (p && !secret.empty() && memmem(p, malloc_usable_size(p), secret.data(), secret.size()) &&
        ::write(1, "leftover password\n", 18) < 0)
        std::abort();
    std::free(p);
}
void operator delete(void* p, size_t) noexcept {
    operator delete(p);
}
#endif

struct Probe final : Viewer {
    std::mutex guard;
    Framebuffer copy;
    std::uint64_t changed = 0;
    bool trusting = true, quiet = false;
    Credentials saved;
    void say(const std::string& s) {
        std::lock_guard lock(guard);
        std::cout << s << std::endl;
    }
    bool credentials(Credentials& c, bool user, bool password) override {
        say(std::string("ask") + (user ? " user" : "") + (password ? " password" : ""));
        if (saved.password.empty()) return false;
        if (c.user.empty()) c.user = saved.user;
        c.password = saved.password;
        return true;
    }
    bool trust(const Proof& p) override {
        say("proof " + p.pin + " " + std::to_string(p.chain.size()) + " " + p.subject);
        return trusting;
    }
    bool enough(bool encrypted, bool proven) override {
        say(std::string("way ") + (encrypted ? "encrypted" : "open") + (proven ? " proven" : ""));
        return trusting;
    }
    void log(const std::string& s) override { say("log " + s); }
    void connected(const Session& s, const std::string& name) override {
        say("connected 3." + std::to_string(s.minor) + " | " + s.method + " | " + s.cipher + " | " + name);
    }
    void renamed(const std::string& name) override { say("name " + name); }
    void resized(int w, int h) override {
        {
            std::lock_guard lock(guard);
            copy.resize(w, h);
        }
        say("size " + std::to_string(w) + " " + std::to_string(h));
    }
    void updated(const Framebuffer& f, std::span<const Rect> list) override {
        std::lock_guard lock(guard);
        store(f, list);
        ++changed;
        if (!quiet) std::cout << "update " << list.size() << std::endl;
    }
    void prepared(const Framebuffer& f, std::span<const Rect> list) override {
        std::lock_guard lock(guard);
        store(f, list);
        if (!quiet) std::cout << "prepared " << list.size() << std::endl;
    }
    void store(const Framebuffer& f, std::span<const Rect> list) {
        for (auto& r : list)
            for (int y = r.y; y < r.bottom(); ++y)
                std::copy_n(f.at(r.x, y), r.w, copy.at(r.x, y));
    }
    void cursor(const CursorShape& c) override {
        std::ostringstream out;
        out << "cursor " << c.w << " " << c.h << " " << c.x << " " << c.y << std::hex << std::setfill('0');
        for (size_t i = 0; i < std::min<size_t>(4, c.pixels.size()); ++i)
            out << " " << std::setw(8) << (c.pixels[i] >> 24 ? c.pixels[i] : 0);
        say(out.str());
    }
    void pointerMoved(int x, int y) override {
        say("pointer " + std::to_string(x) + " " + std::to_string(y));
    }
    void copied(const std::string& s) override { say("clipboard " + s); }
    void bell() override { say("bell"); }
    void abilities() override { say("abilities"); }
    void save(const std::string& file) {
        std::lock_guard lock(guard);
        std::ofstream out(file, std::ios::binary);
        out << "P6 " << copy.width() << " " << copy.height() << " 255\n";
        std::string row(size_t(copy.width()) * 3, 0);
        for (int y = 0; y < copy.height(); ++y) {
            for (int x = 0; x < copy.width(); ++x) {
                const Pixel p = *copy.at(x, y);
                row[size_t(x) * 3] = char(p >> 16);
                row[size_t(x) * 3 + 1] = char(p >> 8);
                row[size_t(x) * 3 + 2] = char(p);
            }
            out.write(row.data(), std::streamsize(row.size()));
        }
        out.close();
        // Before another update, so the order of the lines says what is in the picture.
        std::cout << "saved" << std::endl;
    }
};

int main(int argc, char** argv) {
    Settings s;
    Probe probe;
    int listen = 0;
    bool stay = false; // Like a window that shows why the session ended.
    if (argc < 2) return 2;
    if (std::string(argv[1]) == "--listen")
        listen = std::atoi(argv[2]);
    else if (!parse(argv[1], s.address))
        return 2;
    for (int i = listen ? 3 : 2; i < argc; ++i) {
        std::string a = argv[i], value = a.substr(std::min(a.size(), a.find('=') + 1));
        if (a.rfind("user=", 0) == 0) s.login.user = value;
        if (a.rfind("password=", 0) == 0) s.login.password = value;
        if (a.rfind("ask=", 0) == 0) probe.saved.password = value;
        if (a.rfind("encoding=", 0) == 0) s.encoding = std::atoi(value.c_str());
        if (a.rfind("quality=", 0) == 0) s.quality = Quality(std::atoi(value.c_str()));
        if (a.rfind("colors=", 0) == 0) s.colors = Colors(std::atoi(value.c_str()));
        if (a.rfind("protection=", 0) == 0) s.protection = Protection(std::atoi(value.c_str()));
        if (a == "distrust") probe.trusting = false;
        if (a == "quiet") probe.quiet = true;
        if (a == "stay") stay = true;
        if (a == "viewonly") s.viewOnly = true;
        wipe(a);
        wipe(value);
    }
#ifdef __GLIBC__
    secret = s.login.password.empty() ? probe.saved.password : s.login.password;
#endif
    Client client(probe, s);
    std::atomic<int> result{0};
    std::thread network([&] {
        try {
            if (listen) {
                Listener listener(listen);
                probe.say("listening");
                auto socket = listener.accept(20000);
                if (!socket) throw Closed("Nobody connected");
                client.run(std::move(*socket));
            } else
                client.run();
        } catch (const Denied& e) {
            probe.say(std::string("denied ") + e.what());
            result = 3;
        } catch (const std::exception& e) {
            probe.say(std::string("ended ") + e.what());
            result = 4;
        }
        if (result && !stay) std::_Exit(result);
    });
    for (std::string line; std::getline(std::cin, line);) {
        std::istringstream words(line);
        std::string command;
        words >> command;
        if (command == "quit") break;
        if (command == "save") {
            std::string file;
            words >> file;
            probe.save(file);
        }
        if (command == "key" || command == "press" || command == "release") {
            std::uint32_t sym = 0, scan = 0;
            words >> sym >> scan;
            if (command != "release") client.key(true, sym, scan);
            if (command != "press") client.key(false, sym, scan);
        }
        if (command == "move") {
            int x = 0, y = 0;
            unsigned buttons = 0;
            words >> x >> y >> buttons;
            client.pointer(x, y, buttons);
        }
        if (command == "copy" && !client.copy(line.size() > 5 ? line.substr(5) : "")) probe.say("too long");
        if (command == "resize") {
            int w = 0, h = 0;
            words >> w >> h;
            client.resize(w, h);
        }
        if (command == "wait") {
            int ms = 0;
            words >> ms;
            std::this_thread::sleep_for(std::chrono::milliseconds(ms));
            probe.say("waited");
        }
        if (command == "hide") client.show(false);
        if (command == "show") client.show(true);
        if (command == "refresh") client.refresh();
        if (command == "repaint") client.repaint();
        if (command == "quality") {
            int q = 0, e = -1;
            words >> q >> e;
            client.prefer(Quality(q), e);
        }
        if (command == "power") {
            int action = 0;
            words >> action;
            client.power(Client::Power(action));
        }
        if (command == "stats") {
            const auto t = client.statistics();
            std::ostringstream out;
            out << "stats updates=" << t.updates << " rectangles=" << t.rectangles
                << " received=" << t.received << " latency=" << t.latency << " decode=" << t.decode
                << " encoding=" << encodingName(t.encoding) << " pushed=" << t.pushed
                << " bandwidth=" << t.bandwidth << " locks=" << client.serverLocks();
            probe.say(out.str());
        }
    }
    client.cancel();
    network.join();
    std::cout.flush();
    std::_Exit(0);
}
