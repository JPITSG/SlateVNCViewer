#pragma once
#include "inflate.hpp"
#include "pixels.hpp"
#include "reader.hpp"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <exception>
#include <mutex>
#include <thread>

namespace slate {
enum Encoding : std::int32_t {
    Raw = 0,
    CopyRect = 1,
    RRE = 2,
    CoRRE = 4,
    Hextile = 5,
    Zlib = 6,
    Tight = 7,
    TRLE = 15,
    ZRLE = 16
};
const char* encodingName(std::int32_t);

// Reads rectangles from the connection and draws them. Independent rectangles
// decode in parallel. Those that share a compression stream or touch the same
// pixels keep their order, so the result always matches the sequence sent.
class Decoder {
    struct Job;
    struct Tools; // What each thread keeps for itself.
    Reader& in;
    Framebuffer& screen;
    Converter pixels;
    Inflater streams[6]; // Four for Tight, then ZRLE and Zlib.
    std::mutex guard;
    std::condition_variable work, progress;
    std::deque<std::unique_ptr<Job>> queue; // In the order they arrived.
    std::vector<std::unique_ptr<Job>> spare;
    std::exception_ptr failure;
    std::atomic<std::uint64_t> busy{};
    std::unique_ptr<Tools> own;
    std::vector<std::thread> workers;
    bool closing = false;
    size_t waitingBytes = 0;

    std::unique_ptr<Job> fresh(const Rect&, int kind);
    void submit(std::unique_ptr<Job>, bool last);
    Job* next();
    bool help(std::unique_lock<std::mutex>&, Tools&);
    void run(Job&, Tools&);
    void loop();
    void raw(const Rect&, bool last);
    void tight(const Rect&, bool last);
    void rre(const Rect&, bool compact);
    void hextile(const Rect&);
    size_t compactLength();

  public:
    Decoder(Reader&, Framebuffer&, unsigned threads);
    ~Decoder();
    void format(const Format&); // Between updates only.
    const Converter& converter() const { return pixels; }
    // Reads one rectangle. "last" means that no other follows in this update.
    void rectangle(const Rect&, std::int32_t encoding, bool last);
    // Waits until every rectangle read so far is on the screen.
    void finish();
    std::uint64_t busyNanoseconds() const { return busy.load(std::memory_order_relaxed); }
};
} // namespace slate
