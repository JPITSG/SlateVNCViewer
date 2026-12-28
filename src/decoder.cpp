#include "decoder.hpp"
#include <turbojpeg.h>
#include <chrono>
#include <utility>

namespace slate {
namespace {
using Clock = std::chrono::steady_clock;
constexpr int zrleStream = 4, zlibStream = 5;
// Rectangles this small finish sooner on the network thread than on another one.
constexpr std::int64_t smallArea = 96 * 96;
constexpr size_t maxQueue = 64, maxWaiting = 48 << 20;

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
    enum { Waiting, Running, Done } state = Waiting;
    Kind kind{};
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
    while (threads--)
        workers.emplace_back([this] { loop(); });
}
Decoder::~Decoder() {
    {
        std::lock_guard lock(guard);
        closing = true;
    }
    work.notify_all();
    for (auto& t : workers)
        t.join();
}
void Decoder::format(const Format& f) {
    finish();
    pixels = Converter(f);
}

std::unique_ptr<Decoder::Job> Decoder::fresh(const Rect& area, int kind) {
    std::unique_ptr<Job> job;
    {
        std::lock_guard lock(guard);
        if (!spare.empty()) {
            job = std::move(spare.back());
            spare.pop_back();
        }
    }
    if (!job) job = std::make_unique<Job>();
    job->state = Job::Waiting;
    job->kind = Job::Kind(kind);
    job->area = area;
    job->source = {};
    job->streams = job->resets = 0;
    job->stream = -1;
    job->size = 0;
    job->data.clear();
    return job;
}
// Finds a job that nothing before it holds up. Call it with the lock held.
Decoder::Job* Decoder::next() {
    for (size_t i = 0; i < queue.size(); ++i) {
        if (queue[i]->state != Job::Waiting) continue;
        bool free = true;
        for (size_t j = 0; j < i && free; ++j)
            free = queue[j]->state == Job::Done || !queue[j]->blocks(*queue[i]);
        if (free) return queue[i].get();
    }
    return nullptr;
}
// Runs one job if there is any. Leaves the lock held.
bool Decoder::help(std::unique_lock<std::mutex>& lock, Tools& tools) {
    Job* job = next();
    if (!job) return false;
    job->state = Job::Running;
    const bool failed = failure != nullptr; // Only empty the queue from then on.
    lock.unlock();
    std::exception_ptr error;
    if (!failed) try {
            run(*job, tools);
        } catch (...) {
            error = std::current_exception();
        }
    lock.lock();
    if (error && !failure) failure = error;
    job->state = Job::Done;
    waitingBytes -= job->data.size();
    while (!queue.empty() && queue.front()->state == Job::Done) {
        if (spare.size() < maxQueue) spare.push_back(std::move(queue.front()));
        queue.pop_front();
    }
    progress.notify_all();
    // Finishing this one may have cleared the way for several others.
    if (queue.size() > 1) work.notify_all();
    return true;
}
void Decoder::loop() {
    Tools tools;
    std::unique_lock lock(guard);
    while (!closing)
        if (!help(lock, tools)) work.wait(lock);
}
void Decoder::submit(std::unique_ptr<Job> job, bool last) {
    std::unique_lock lock(guard);
    if (queue.empty() && !failure && (last || job->area.area() <= smallArea || workers.empty())) {
        lock.unlock();
        run(*job, *own);
        lock.lock();
        spare.push_back(std::move(job));
        return;
    }
    waitingBytes += job->data.size();
    queue.push_back(std::move(job));
    if (!last) work.notify_one(); // This thread takes on the last one itself.
    while (queue.size() >= maxQueue || waitingBytes > maxWaiting)
        if (!help(lock, *own)) progress.wait(lock);
}
void Decoder::finish() {
    std::unique_lock lock(guard);
    while (!queue.empty())
        if (!help(lock, *own)) progress.wait(lock);
    if (failure) std::rethrow_exception(std::exchange(failure, nullptr));
}

void Decoder::run(Job& job, Tools& tools) {
    const auto started = Clock::now();
    const Rect& r = job.area;
    for (int i = 0; i < 4; ++i)
        if (job.resets & (1u << i)) streams[i].reset();
    const Byte* data = job.data.data();
    if (job.kind == Job::Tiles) {
        const size_t limit = size_t(r.area()) * 6 + 64 * 1024;
        const size_t size = streams[zrleStream].all(job.data, tools.scratch, limit);
        Cursor cursor({tools.scratch.data(), size});
        tiles(cursor, screen, pixels, r, 64, false);
    } else if (job.stream >= 0) {
        // One spare vector at the end, because rows load whole vectors at a time.
        if (tools.scratch.size() < job.size + 32) tools.scratch.resize(job.size + 32);
        streams[job.stream].exact(job.data, tools.scratch.data(), job.size);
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
    const auto spent = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - started).count();
    busy.fetch_add(std::uint64_t(spent), std::memory_order_relaxed);
}

void Decoder::rectangle(const Rect& r, std::int32_t encoding, bool last) {
    if (!screen.bounds().contains(r)) throw Violation("The server sent a rectangle outside the screen");
    if (encoding == CopyRect) {
        const int x = int(in.u16()), y = int(in.u16());
        auto job = fresh(r, Job::Copy);
        job->source = {x, y, r.w, r.h};
        if (!screen.bounds().contains(job->source))
            throw Violation("The server copied from outside the screen");
        if (!r.empty()) submit(std::move(job), last);
        return;
    }
    switch (encoding) {
    case Raw:
        return raw(r, last);
    case Tight:
        return tight(r, last);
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
        auto job = fresh(r, encoding == ZRLE ? Job::Tiles : Job::Plain);
        job->stream = encoding == ZRLE ? zrleStream : zlibStream;
        job->streams = 1u << job->stream;
        job->size = size_t(r.area()) * size_t(pixels.size());
        in.read(job->data, size);
        return submit(std::move(job), last);
    }
    }
    throw Violation("The server used an encoding that was not offered");
}

void Decoder::raw(const Rect& r, bool last) {
    if (r.empty()) return;
    const size_t row = size_t(r.w) * size_t(pixels.size());
    bool free;
    {
        std::lock_guard lock(guard);
        free = std::none_of(queue.begin(), queue.end(), [&](auto& job) {
            return job->state != Job::Done && (overlap(job->area, r) || overlap(job->source, r));
        });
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
    auto job = fresh(r, Job::Plain);
    in.read(job->data, row * size_t(r.h));
    submit(std::move(job), last);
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
void Decoder::tight(const Rect& r, bool last) {
    const Byte control = in.u8();
    const int kind = control >> 4;
    const size_t size = size_t(pixels.compactSize());
    auto job = fresh(r, Job::TightPlain);
    job->resets = job->streams = control & 15u;
    if (kind == 8) {
        job->kind = Job::Fill;
        job->palette[0] = pixels.tight(in.take(size));
        return submit(std::move(job), last);
    }
    if (kind == 9) {
        job->kind = Job::Jpeg;
        in.read(job->data, compactLength());
        return submit(std::move(job), last);
    }
    if (kind > 7) throw Violation("The server sent an unknown Tight rectangle");
    size_t row = size_t(r.w) * size;
    if (kind & 4) {
        const Byte filter = in.u8();
        if (filter == 1) {
            const int colors = in.u8() + 1;
            const Byte* p = in.take(size_t(colors) * size);
            for (int i = 0; i < colors; ++i)
                job->palette[i] = pixels.tight(p + size_t(i) * size);
            std::fill(job->palette + colors, job->palette + 256, 0);
            job->kind = colors <= 2 ? Job::Bits : Job::Indexed;
            row = colors <= 2 ? size_t(r.w + 7) / 8 : size_t(r.w);
        } else if (filter == 2)
            job->kind = Job::Gradient;
        else if (filter)
            throw Violation("The server sent an unknown Tight filter");
    }
    job->size = row * size_t(r.h);
    if (job->size < 12)
        in.read(job->data, job->size); // Too short to compress.
    else {
        job->stream = kind & 3;
        job->streams |= 1u << job->stream;
        in.read(job->data, compactLength());
    }
    submit(std::move(job), last);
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
