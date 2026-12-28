#include "decoder.hpp"
#include <turbojpeg.h>
#include <chrono>
#include <utility>
#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif

namespace slate {
namespace {
using Clock = std::chrono::steady_clock;
constexpr int zrleStream = 4, zlibStream = 5;
// Rectangles this small finish sooner on the reading thread than on another one, even
// while that one is awake and has nothing to do.
constexpr std::int64_t smallEffort = 96 * 96, tinyEffort = 32 * 32;
constexpr size_t maxWaiting = 48 << 20;
// Waking a thread takes about as long as decoding a rectangle, so it looks around for
// this long before it sleeps.
constexpr auto patience = std::chrono::microseconds(60);

inline void relax() {
#if defined(__x86_64__) || defined(_M_X64)
    _mm_pause();
#else
    std::this_thread::yield();
#endif
}
template <class Test> bool poll(const Test& test) {
    const auto end = Clock::now() + patience;
    do {
        for (int i = 0; i < 16; ++i) {
            if (test()) return true;
            relax();
        }
    } while (Clock::now() < end);
    return test();
}

// The same interface as Reader, for data in memory.
class Cursor {
    const Byte *p, *end;

  public:
    explicit Cursor(View v) : p(v.data()), end(v.data() + v.size()) {}
    const Byte* take(size_t n) {
        if (size_t(end - p) < n) throw Violation("The server sent an incomplete rectangle");
        const Byte* at = p;
        p += n;
        return at;
    }
    Byte u8() { return *take(1); }
};

// Fills pixels in reading order within one tile.
class Runs {
    Framebuffer& screen;
    const Rect& tile;
    int x = 0, y = 0;

  public:
    Runs(Framebuffer& s, const Rect& t) : screen(s), tile(t) {}
    bool more() const { return y < tile.h; }
    void add(Pixel color, int length) {
        while (length > 0) {
            if (!more()) throw Violation("The server sent a run that is too long");
            const int n = std::min(length, tile.w - x);
            std::fill_n(screen.at(tile.x + x, tile.y + y), n, color);
            length -= n;
            x += n;
            if (x == tile.w) {
                x = 0;
                ++y;
            }
        }
    }
};
template <typename Input> int runLength(Input& in) {
    int length = 1;
    for (;;) {
        const Byte b = in.u8();
        length += b;
        if (b != 255) return length;
        if (length > (1 << 24)) throw Violation("The server sent a run that is too long");
    }
}

// ZRLE and TRLE share the way they write tiles. Only TRLE can use the last palette again.
template <typename Input>
void tiles(Input& in, Framebuffer& screen, const Converter& pixels, const Rect& area, int side, bool reuse) {
    const size_t size = size_t(pixels.compactSize());
    Pixel palette[128]{};
    int colors = 0;
    auto readPalette = [&](int count) {
        const Byte* p = in.take(size_t(count) * size);
        for (int i = 0; i < count; ++i)
            palette[i] = pixels.compact(p + size_t(i) * size);
        colors = count;
    };
    for (int y = area.y; y < area.bottom(); y += side)
        for (int x = area.x; x < area.right(); x += side) {
            const Rect tile{x, y, std::min(side, area.right() - x), std::min(side, area.bottom() - y)};
            int kind = in.u8();
            if (kind == 0) {
                for (int row = 0; row < tile.h; ++row)
                    pixels.compactLine(in.take(size_t(tile.w) * size), screen.at(x, y + row), tile.w);
                continue;
            }
            if (kind == 1) {
                palette[0] = pixels.compact(in.take(size));
                colors = 1;
                screen.fill(tile, palette[0]);
                continue;
            }
            if (kind == 128) {
                for (Runs runs(screen, tile); runs.more();) {
                    const Pixel color = pixels.compact(in.take(size));
                    runs.add(color, runLength(in));
                }
                continue;
            }
            const bool packed = kind < 128, last = kind == 127 || kind == 129;
            if (last ? !reuse || !colors : packed && kind > 16)
                throw Violation("The server sent an unknown tile type");
            if (!last) readPalette(packed ? kind : kind - 128);
            if (packed) {
                const int bits = colors <= 2 ? 1 : colors <= 4 ? 2 : 4;
                const size_t stride = size_t(tile.w * bits + 7) / 8;
                for (int row = 0; row < tile.h; ++row) {
                    const Byte* p = in.take(stride);
                    Pixel* to = screen.at(x, y + row);
                    if (bits == 1)
                        expandBits(p, to, tile.w, palette[0], palette[1]);
                    else if (bits == 2)
                        for (int i = 0; i < tile.w; ++i)
                            to[i] = palette[p[i / 4] >> (6 - i % 4 * 2) & 3];
                    else
                        for (int i = 0; i < tile.w; ++i)
                            to[i] = palette[p[i / 2] >> (4 - i % 2 * 4) & 15];
                }
                continue;
            }
            for (Runs runs(screen, tile); runs.more();) {
                const Byte index = in.u8();
                runs.add(palette[index & 127], index & 128 ? runLength(in) : 1);
            }
        }
}
} // namespace

const char* encodingName(std::int32_t e) {
    switch (e) {
    case Raw:
        return "Raw";
    case CopyRect:
        return "CopyRect";
    case RRE:
        return "RRE";
    case CoRRE:
        return "CoRRE";
    case Hextile:
        return "Hextile";
    case Zlib:
        return "Zlib";
    case Tight:
        return "Tight";
    case TRLE:
        return "TRLE";
    case ZRLE:
        return "ZRLE";
    }
    return "Unknown";
}

struct Decoder::Job {
    enum Kind { Plain, Copy, Fill, TightPlain, Bits, Indexed, Gradient, Jpeg, Tiles };
    Kind kind{};
    bool started = false;
    Rect area, source;    // What it draws, and what a copy reads.
    unsigned streams = 0; // A bit for each compression stream it uses or resets.
    unsigned resets = 0;
    int stream = -1; // Where its data comes from, if that is compressed.
    size_t size = 0; // Of the data once expanded.
    Bytes data;
    Pixel palette[256]{};
    bool blocks(const Job& later) const {
        return (streams & later.streams) || overlap(area, later.area) || overlap(area, later.source) ||
               overlap(source, later.area);
    }
    // Roughly how many pixels it takes to decode.
    std::int64_t effort() const { return kind == Fill || kind == Copy ? area.area() / 4 : area.area(); }
};
struct Decoder::Tools {
    tjhandle jpeg = nullptr;
    Bytes scratch;
    ~Tools() {
        if (jpeg) tj3Destroy(jpeg);
    }
};

Decoder::Decoder(Reader& r, Framebuffer& f, unsigned threads)
    : in(r), screen(f), own(std::make_unique<Tools>()) {
    spare.reserve(room + 1);
    while (threads--)
        workers.emplace_back([this] { loop(); });
}
Decoder::~Decoder() {
    {
        std::lock_guard lock(guard);
        closing = true;
        ++news;
    }
    work.notify_all();
    for (auto& t : workers)
        t.join();
}
void Decoder::format(const Format& f) {
    finish();
    pixels = Converter(f);
}

// Nobody else sees this one before submit().
Decoder::Job& Decoder::fresh(const Rect& area, int kind) {
    if (!blank) blank = std::make_unique<Job>();
    Job& job = *blank;
    job.kind = Job::Kind(kind);
    job.started = false;
    job.area = area;
    job.source = {};
    job.streams = job.resets = 0;
    job.stream = -1;
    job.size = 0;
    job.data.clear();
    return job;
}
// Takes the one that fresh() returned.
void Decoder::submit(Job& job, bool final) {
    // With nothing else open, the streams and the screen belong to this thread.
    if (!open.load(std::memory_order_acquire) && !failure &&
        (final || job.effort() <= smallEffort || workers.empty()))
        return run(job, *own, false);
    std::unique_lock lock(guard);
    const bool free = unblocked(job, last);
    if (free && !failure && job.effort() <= tinyEffort) {
        lock.unlock();
        return run(job, *own, false);
    }
    waitingBytes += job.data.size();
    queue[last++ % room] = std::move(blank);
    if (!spare.empty()) {
        blank = std::move(spare.back());
        spare.pop_back();
    }
    open.fetch_add(1, std::memory_order_relaxed);
    active.store(true, std::memory_order_relaxed);
    // This thread takes on the final one itself.
    const bool wake = free && !final && call();
    if (!full()) lock.unlock();
    if (wake) work.notify_one();
    if (lock) await(lock, false);
}
void Decoder::finish() {
    if (open.load(std::memory_order_acquire)) {
        std::unique_lock lock(guard);
        await(lock, true);
    }
    active.store(false, std::memory_order_relaxed);
    if (failure) std::rethrow_exception(std::exchange(failure, nullptr));
}

// The following need the lock.
bool Decoder::full() const {
    return last - first.load(std::memory_order_relaxed) == room || waitingBytes > maxWaiting;
}
bool Decoder::unblocked(const Job& job, size_t before) const {
    for (size_t i = first.load(std::memory_order_relaxed); i != before; ++i) {
        const Job* earlier = queue[i % room].get();
        if (earlier && earlier->blocks(job)) return false;
    }
    return true;
}
// Finds a job that nothing before it holds up. Returns "last" if there is none.
size_t Decoder::next() const {
    for (size_t i = first.load(std::memory_order_relaxed); i != last; ++i) {
        const Job* job = queue[i % room].get();
        if (job && !job->started && unblocked(*job, i)) return i;
    }
    return last;
}
// Finds a thread for a job that can start. Returns true if that one needs a wake-up.
bool Decoder::call() {
    if (polling) {
        news.fetch_add(1, std::memory_order_release);
        return false;
    }
    if (!asleep) return false;
    --asleep;
    ++called;
    return true;
}
// Does the same if there is one. So each thread wakes the next as long as there is more to do.
bool Decoder::pass() {
    return (asleep || polling) && next() != last && call();
}
// Runs a job without the lock.
void Decoder::help(std::unique_lock<Mutex>& lock, size_t index, Tools& tools) {
    auto& place = queue[index % room];
    Job& job = *place;
    job.started = true;
    const bool failed = failure != nullptr; // Only empty the queue from then on.
    const bool wake = pass();
    lock.unlock();
    if (wake) work.notify_one();
    std::exception_ptr error;
    if (!failed) try {
            run(job, tools, true);
        } catch (...) {
            error = std::current_exception();
        }
    lock.lock();
    if (error && !failure) failure = error;
    waitingBytes -= job.data.size();
    spare.push_back(std::move(place));
    size_t oldest = first.load(std::memory_order_relaxed);
    while (oldest != last && !queue[oldest % room])
        ++oldest;
    first.store(oldest, std::memory_order_release);
    const bool done = open.fetch_sub(1, std::memory_order_release) == 1;
    if (awaited == Everything ? done : awaited == Room && !full()) {
        awaited = Nothing;
        progress.notify_one();
    }
}
// Lets the next rectangle continue with the compression stream while this one is painted.
void Decoder::release(Job& job) {
    bool wake;
    {
        std::lock_guard lock(guard);
        job.streams = 0;
        wake = pass();
    }
    if (wake) work.notify_one();
}
// The reading thread helps until there is room, or until everything is done.
void Decoder::await(std::unique_lock<Mutex>& lock, bool everything) {
    const auto reached = [&] { return everything ? !open.load(std::memory_order_acquire) : !full(); };
    while (!reached()) {
        if (const size_t i = next(); i != last) {
            help(lock, i, *own);
            continue;
        }
        const unsigned seen = news.load(std::memory_order_relaxed);
        ++polling;
        lock.unlock();
        poll([&] {
            return news.load(std::memory_order_acquire) != seen ||
                   (everything ? !open.load(std::memory_order_acquire)
                               : last - first.load(std::memory_order_acquire) < room);
        });
        lock.lock();
        --polling;
        if (reached() || next() != last) continue;
        awaited = everything ? Everything : Room;
        while (awaited != Nothing)
            progress.wait(lock);
    }
    // Someone else has to take what this thread cleared the way for.
    if (pass()) work.notify_one();
}
void Decoder::loop() {
    Tools tools;
    std::unique_lock lock(guard);
    while (!closing) {
        if (const size_t i = next(); i != last) {
            help(lock, i, tools);
            continue;
        }
        // While an update arrives, the next job is likely to be close.
        if (active.load(std::memory_order_relaxed) && polling < 2) {
            const unsigned seen = news.load(std::memory_order_relaxed);
            ++polling;
            lock.unlock();
            poll([&] {
                return news.load(std::memory_order_acquire) != seen ||
                       !active.load(std::memory_order_relaxed);
            });
            lock.lock();
            --polling;
            if (news.load(std::memory_order_relaxed) != seen) continue;
        }
        ++asleep;
        while (!called && !closing)
            work.wait(lock);
        if (called) --called;
    }
}

void Decoder::run(Job& job, Tools& tools, bool shared) {
    const Rect& r = job.area;
    for (int i = 0; i < 4; ++i)
        if (job.resets & (1u << i)) streams[i].reset();
    const Byte* data = job.data.data();
    if (job.kind == Job::Tiles) {
        const size_t limit = size_t(r.area()) * 6 + 64 * 1024;
        const size_t size = streams[zrleStream].all(job.data, tools.scratch, limit);
        if (shared) release(job);
        Cursor cursor({tools.scratch.data(), size});
        tiles(cursor, screen, pixels, r, 64, false);
    } else if (job.stream >= 0) {
        // One spare vector at the end, because rows load whole vectors at a time.
        if (tools.scratch.size() < job.size + 32) tools.scratch.resize(job.size + 32);
        streams[job.stream].exact(job.data, tools.scratch.data(), job.size);
        if (shared) release(job);
        data = tools.scratch.data();
    }
    const size_t w = size_t(r.w);
    switch (job.kind) {
    case Job::Plain:
        for (int y = 0; y < r.h; ++y)
            pixels.line(data + size_t(y) * w * size_t(pixels.size()), screen.at(r.x, r.y + y), r.w);
        break;
    case Job::Copy:
        screen.copy(r, job.source.x, job.source.y);
        break;
    case Job::Fill:
        screen.fill(r, job.palette[0]);
        break;
    case Job::TightPlain:
        for (int y = 0; y < r.h; ++y)
            pixels.tightLine(data + size_t(y) * w * size_t(pixels.compactSize()), screen.at(r.x, r.y + y),
                             r.w);
        break;
    case Job::Bits:
        for (int y = 0; y < r.h; ++y)
            expandBits(data + size_t(y) * ((w + 7) / 8), screen.at(r.x, r.y + y), r.w, job.palette[0],
                       job.palette[1]);
        break;
    case Job::Indexed:
        for (int y = 0; y < r.h; ++y)
            expandBytes(data + size_t(y) * w, screen.at(r.x, r.y + y), r.w, job.palette);
        break;
    case Job::Gradient:
        ungradient(data, screen, r, pixels);
        break;
    case Job::Jpeg:
        if (!tools.jpeg) {
            tools.jpeg = tj3Init(TJINIT_DECOMPRESS);
            if (!tools.jpeg) throw std::bad_alloc();
        }
        if (tj3DecompressHeader(tools.jpeg, data, job.data.size()) ||
            tj3Get(tools.jpeg, TJPARAM_JPEGWIDTH) != r.w || tj3Get(tools.jpeg, TJPARAM_JPEGHEIGHT) != r.h)
            throw Violation("The server sent a damaged JPEG image");
        // A warning still leaves a usable image.
        if (tj3Decompress8(tools.jpeg, data, job.data.size(), reinterpret_cast<Byte*>(screen.at(r.x, r.y)),
                           screen.width() * 4, TJPF_BGRX) &&
            tj3GetErrorCode(tools.jpeg) == TJERR_FATAL)
            throw Violation("The server sent a damaged JPEG image");
        break;
    case Job::Tiles:
        break;
    }
}

void Decoder::rectangle(const Rect& r, std::int32_t encoding, bool final) {
    if (!screen.bounds().contains(r)) throw Violation("The server sent a rectangle outside the screen");
    if (encoding == CopyRect) {
        const int x = int(in.u16()), y = int(in.u16());
        Job& job = fresh(r, Job::Copy);
        job.source = {x, y, r.w, r.h};
        if (!screen.bounds().contains(job.source))
            throw Violation("The server copied from outside the screen");
        if (!r.empty()) submit(job, final);
        return;
    }
    switch (encoding) {
    case Raw:
        return raw(r, final);
    case Tight:
        return tight(r, final);
    case Hextile:
        finish();
        return hextile(r);
    case RRE:
    case CoRRE:
        finish();
        return rre(r, encoding == CoRRE);
    case TRLE:
        finish();
        return tiles(in, screen, pixels, r, 16, true);
    case ZRLE:
    case Zlib: {
        const std::uint32_t size = in.u32();
        if (size > size_t(r.area()) * 8 + 64 * 1024)
            throw Violation("The server sent too much compressed data");
        Job& job = fresh(r, encoding == ZRLE ? Job::Tiles : Job::Plain);
        job.stream = encoding == ZRLE ? zrleStream : zlibStream;
        job.streams = 1u << job.stream;
        job.size = size_t(r.area()) * size_t(pixels.size());
        in.read(job.data, size);
        return submit(job, final);
    }
    }
    throw Violation("The server used an encoding that was not offered");
}

void Decoder::raw(const Rect& r, bool final) {
    if (r.empty()) return;
    const size_t row = size_t(r.w) * size_t(pixels.size());
    Job& job = fresh(r, Job::Plain);
    bool free = !open.load(std::memory_order_acquire);
    if (!free) {
        std::lock_guard lock(guard);
        free = unblocked(job, last);
    }
    if (free && pixels.native()) {
        // From the network straight to the screen.
        if (r.w == screen.width())
            in.read(reinterpret_cast<Byte*>(screen.at(0, r.y)), row * size_t(r.h));
        else
            for (int y = 0; y < r.h; ++y)
                in.read(reinterpret_cast<Byte*>(screen.at(r.x, r.y + y)), row);
        return;
    }
    in.read(job.data, row * size_t(r.h));
    submit(job, final);
}

size_t Decoder::compactLength() {
    size_t n = 0;
    for (int shift = 0; shift < 21; shift += 7) {
        const Byte b = in.u8();
        n |= size_t(shift == 14 ? b : b & 127) << shift;
        if (!(b & 128)) break;
    }
    return n;
}
void Decoder::tight(const Rect& r, bool final) {
    const Byte control = in.u8();
    const int kind = control >> 4;
    const size_t size = size_t(pixels.compactSize());
    Job& job = fresh(r, Job::TightPlain);
    job.resets = job.streams = control & 15u;
    if (kind == 8) {
        job.kind = Job::Fill;
        job.palette[0] = pixels.tight(in.take(size));
        return submit(job, final);
    }
    if (kind == 9) {
        job.kind = Job::Jpeg;
        in.read(job.data, compactLength());
        return submit(job, final);
    }
    if (kind > 7) throw Violation("The server sent an unknown Tight rectangle");
    size_t row = size_t(r.w) * size;
    if (kind & 4) {
        const Byte filter = in.u8();
        if (filter == 1) {
            const int colors = in.u8() + 1;
            const Byte* p = in.take(size_t(colors) * size);
            for (int i = 0; i < colors; ++i)
                job.palette[i] = pixels.tight(p + size_t(i) * size);
            std::fill(job.palette + colors, job.palette + 256, 0);
            job.kind = colors <= 2 ? Job::Bits : Job::Indexed;
            row = colors <= 2 ? size_t(r.w + 7) / 8 : size_t(r.w);
        } else if (filter == 2)
            job.kind = Job::Gradient;
        else if (filter)
            throw Violation("The server sent an unknown Tight filter");
    }
    job.size = row * size_t(r.h);
    if (job.size < 12)
        in.read(job.data, job.size); // Too short to compress.
    else {
        job.stream = kind & 3;
        job.streams |= 1u << job.stream;
        in.read(job.data, compactLength());
    }
    submit(job, final);
}

void Decoder::rre(const Rect& r, bool compact) {
    const std::uint32_t count = in.u32();
    const size_t size = size_t(pixels.size());
    screen.fill(r, pixels.pixel(in.take(size)));
    for (std::uint32_t i = 0; i < count; ++i) {
        const Byte* p = in.take(size + (compact ? 4 : 8));
        const Pixel color = pixels.pixel(p);
        p += size;
        const Rect part = compact
                              ? Rect{p[0], p[1], p[2], p[3]}
                              : Rect{p[0] << 8 | p[1], p[2] << 8 | p[3], p[4] << 8 | p[5], p[6] << 8 | p[7]};
        const Rect to{r.x + part.x, r.y + part.y, part.w, part.h};
        if (!r.contains(to)) throw Violation("The server sent a rectangle outside the screen");
        screen.fill(to, color);
    }
}
void Decoder::hextile(const Rect& r) {
    const size_t size = size_t(pixels.size());
    Pixel background = 0, foreground = 0;
    for (int y = r.y; y < r.bottom(); y += 16)
        for (int x = r.x; x < r.right(); x += 16) {
            const Rect tile{x, y, std::min(16, r.right() - x), std::min(16, r.bottom() - y)};
            const Byte kind = in.u8();
            if (kind & 1) {
                for (int row = 0; row < tile.h; ++row)
                    pixels.line(in.take(size_t(tile.w) * size), screen.at(x, y + row), tile.w);
                continue;
            }
            if (kind & 2) background = pixels.pixel(in.take(size));
            if (kind & 4) foreground = pixels.pixel(in.take(size));
            screen.fill(tile, background);
            if (!(kind & 8)) continue;
            const int count = in.u8();
            const bool colored = kind & 16;
            const size_t step = 2 + (colored ? size : 0);
            const Byte* p = in.take(size_t(count) * step);
            for (int i = 0; i < count; ++i, p += step) {
                const Byte* place = p + (colored ? size : 0);
                const Rect part{x + (place[0] >> 4), y + (place[0] & 15), (place[1] >> 4) + 1,
                                (place[1] & 15) + 1};
                if (!tile.contains(part)) throw Violation("The server sent a rectangle outside the screen");
                screen.fill(part, colored ? pixels.pixel(p) : foreground);
            }
        }
}
} // namespace slate
