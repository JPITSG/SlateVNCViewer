// Measures the viewer without its window against a running server:
// slate_bench ADDRESS [password=TEXT] [user=TEXT] [rounds=N]
// Every round asks for the whole screen again. "Picture" is the time from asking until the
// last pixel is decoded, so it includes the server. "Viewer" is the part spent in the viewer.
#include "client.hpp"
#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <thread>
using namespace slate;
using Clock = std::chrono::steady_clock;

struct Bench final : Viewer {
    std::mutex guard;
    std::condition_variable shown;
    Credentials login;
    std::int64_t area = 0, missing = 0;
    bool ready = false;
    bool credentials(Credentials& c, bool, bool) override {
        c = login;
        return true;
    }
    bool trust(const Proof&) override { return true; }
    bool enough(bool, bool) override { return true; }
    void log(const std::string&) override {}
    void connected(const Session&, const std::string&) override {}
    void renamed(const std::string&) override {}
    void resized(int w, int h) override {
        std::lock_guard lock(guard);
        area = std::int64_t(w) * h;
    }
    void updated(const Framebuffer& f, std::span<const Rect> changed) override {
        prepared(f, changed);
        std::lock_guard lock(guard);
        ready = true;
        shown.notify_all();
    }
    void prepared(const Framebuffer&, std::span<const Rect> changed) override {
        std::lock_guard lock(guard);
        for (auto& r : changed)
            missing -= std::int64_t(r.w) * r.h;
    }
    void cursor(const CursorShape&) override {}
    void pointerMoved(int, int) override {}
    void copied(const std::string&) override {}
    void bell() override {}
    void abilities() override {}
};

int main(int argc, char** argv) {
    Settings s;
    Bench bench;
    int rounds = 40;
    if (argc < 2 || !parse(argv[1], s.address)) return 2;
    for (int i = 2; i < argc; ++i) {
        const std::string a = argv[i], value = a.substr(std::min(a.size(), a.find('=') + 1));
        if (a.rfind("password=", 0) == 0) bench.login.password = value;
        if (a.rfind("user=", 0) == 0) bench.login.user = value;
        if (a.rfind("rounds=", 0) == 0) rounds = std::max(1, std::atoi(value.c_str()));
    }
    const struct {
        const char* name;
        std::int32_t encoding;
        Quality quality;
    } ways[] = {{"Tight, JPEG", Tight, Quality::High},   {"Tight, lossless", Tight, Quality::Lossless},
                {"ZRLE", ZRLE, Quality::Lossless},       {"Zlib", Zlib, Quality::Lossless},
                {"Hextile", Hextile, Quality::Lossless}, {"Raw", Raw, Quality::Lossless}};
    std::printf("%-16s %10s %10s %10s %10s\n", "", "Picture", "Slowest", "Viewer", "Size");
    for (auto& way : ways) {
        s.encoding = way.encoding;
        s.quality = way.quality;
        bench.ready = false;
        Client client(bench, s);
        std::string problem;
        std::thread network([&] {
            try {
                client.run();
            } catch (const std::exception& e) {
                std::lock_guard lock(bench.guard);
                problem = e.what();
            }
            bench.shown.notify_all();
        });
        std::vector<double> times;
        double viewer = 0;
        std::uint64_t bytes = 0;
        std::unique_lock lock(bench.guard);
        bench.shown.wait_for(lock, std::chrono::seconds(10), [&] { return bench.ready || !problem.empty(); });
        lock.unlock();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        lock.lock();
        for (int i = 0; i < rounds && bench.ready && problem.empty(); ++i) {
            const auto before = client.statistics();
            bench.missing = bench.area;
            const auto start = Clock::now();
            lock.unlock();
            client.refresh();
            lock.lock();
            if (!bench.shown.wait_for(lock, std::chrono::seconds(5),
                                      [&] { return bench.missing <= 0 || !problem.empty(); }))
                problem = "The server did not send the whole screen";
            times.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
            const auto after = client.statistics();
            viewer += after.decode;
            bytes += after.received - before.received;
        }
        lock.unlock();
        client.cancel();
        network.join();
        if (times.empty()) {
            std::printf("%-16s %s\n", way.name, problem.empty() ? "No picture" : problem.c_str());
            continue;
        }
        std::sort(times.begin(), times.end());
        std::printf("%-16s %7.2f ms %7.2f ms %7.2f ms %7.0f KB\n", way.name, times[times.size() / 2],
                    times.back(), viewer / double(times.size()), double(bytes) / double(times.size()) / 1000);
    }
}
