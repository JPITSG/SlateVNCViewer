#pragma once
#include "inflate.hpp"
#include "pixels.hpp"
#include "reader.hpp"
#include "sync.hpp"
#include <atomic>
#include <exception>
#include <functional>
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
    struct Tools;                      // What each thread keeps for itself.
    static constexpr size_t room = 64; // How many rectangles can wait.
    Reader& in;
    Framebuffer& screen;
    Converter pixels;
    Inflater streams[6]; // Four for Tight, then ZRLE and Zlib.
    std::unique_ptr<Tools> own;
    std::unique_ptr<Byte[]> piece; // What follow() has expanded but not painted yet.
    size_t pieceSize = 0;

    std::unique_ptr<Job> blank; // The reading thread fills this one.
    Mutex guard;                // For everything down to "closing".
    Condition work, progress;
    std::unique_ptr<Job> queue[room]; // A ring in the order of arrival. Finished ones are gone.
    std::vector<std::unique_ptr<Job>> spare;
    size_t last = 0; // Where the next one goes. Only the reading thread adds any.
    size_t waitingBytes = 0;
    unsigned asleep = 0, called = 0, polling = 0;         // Threads that need a job.
    enum { Nothing, Room, Everything } awaited = Nothing; // Why the reading thread sleeps.
    std::exception_ptr failure;
    bool closing = false;
    std::atomic<size_t> first{};  // The oldest one that is not finished.
    std::atomic<size_t> open{};   // How many are not finished.
    std::atomic<unsigned> news{}; // Changes when a thread that polls should look again.
    std::atomic<bool> active{};   // Until finish() returns.
    std::vector<std::thread> workers;

    Job& fresh(const Rect&, int kind);
    bool now(const Job&, size_t missing, bool final);
    void submit(Job&, bool final);
    bool full() const;
    bool unblocked(const Job&, size_t before) const;
    size_t next() const;
    bool call();
    bool pass();
    void help(std::unique_lock<Mutex>&, size_t index, Tools&);
    void release(Job&);
    void await(std::unique_lock<Mutex>&, bool everything);
    void paint(const Job&, const Byte* data, int from, int count);
    void run(Job&, Tools&, bool shared);
    void follow(const Job&, size_t left);
    void loop();
    Rect compressed(Job&, size_t size, bool final);
    Rect raw(const Rect&);
    Rect tight(const Rect&, bool final);
    Rect rre(const Rect&, bool compact);
    Rect hextile(const Rect&);
    size_t compactLength();

  public:
    Decoder(Reader&, Framebuffer&, unsigned threads);
    ~Decoder();
    void format(const Format&); // Between updates only.
    const Converter& converter() const { return pixels; }
    // Reads one rectangle. "final" means that no other follows in this update. Returns
    // the part that is not on the screen before finish(), or that "arrived" did not get.
    Rect rectangle(const Rect&, std::int32_t encoding, bool final);
    // Gets each part of a rectangle that is on the screen while the rest still arrives.
    std::function<void(const Rect&)> arrived;
    // Waits until every rectangle read so far is on the screen.
    void finish();
    bool finished() const { return !open.load(std::memory_order_acquire); }
};
} // namespace slate
