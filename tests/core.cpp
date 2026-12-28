#include "address.hpp"
#include "client.hpp"
#include "crypto.hpp"
#include "keysym.hpp"
#include "scale.hpp"
#include <iostream>
#include <random>
#include <turbojpeg.h>
#include <zlib.h>
using namespace slate;

static int failures = 0;
#define CHECK(condition)                                                                                     \
    do {                                                                                                     \
        if (!(condition)) {                                                                                  \
            std::cerr << __FILE__ << ":" << __LINE__ << ": " #condition << std::endl;                        \
            ++failures;                                                                                      \
        }                                                                                                    \
    } while (0)

// Hands out a recorded stream in small pieces, as a network might.
struct Recording : Source {
    Packet data;
    size_t at = 0;
    std::mt19937 random{7};
    size_t read(Byte* to, size_t max) override {
        if (at == data.size()) throw Closed("end");
        const size_t n = std::min({max, data.size() - at, size_t(1 + random() % 5000)});
        std::copy_n(data.begin() + std::ptrdiff_t(at), n, to);
        at += n;
        return n;
    }
};
// The server's half of one compression stream.
struct Deflater {
    z_stream z{};
    Deflater() { deflateInit(&z, 1); }
    ~Deflater() { deflateEnd(&z); }
    Bytes pack(View in) {
        Bytes out(deflateBound(&z, uLong(in.size())) + 64);
        z.next_in = const_cast<Byte*>(in.data());
        z.avail_in = uInt(in.size());
        z.next_out = out.data();
        z.avail_out = uInt(out.size());
        ::deflate(&z, Z_SYNC_FLUSH);
        out.resize(out.size() - z.avail_out);
        return out;
    }
};

static void testPixels() {
    std::mt19937 random(1);
    Bytes data(4096);
    for (auto& b : data)
        b = Byte(random());
    const Converter native;
    for (int n = 0; n < 70; ++n) {
        std::vector<Pixel> a(80, 0xaaaaaaaa), b(80, 0xaaaaaaaa), c(80, 0xaaaaaaaa), d(80, 0xaaaaaaaa);
        // The source ends right after the last pixel, so a sanitizer sees any read beyond it.
        const Bytes exact(data.begin(), data.begin() + n * 3);
        native.tightLine(exact.data(), a.data(), n);
        native.compactLine(exact.data(), b.data(), n);
        const Bytes bits(data.begin(), data.begin() + (n + 7) / 8);
        expandBits(bits.data(), c.data(), n, 5, 9);
        std::vector<Pixel> palette(256);
        for (auto& p : palette)
            p = random() & 0xffffff;
        const Bytes bytes(data.begin(), data.begin() + n);
        Palette(palette.data(), 256).row(bytes.data(), d.data(), n, 8);
        for (int i = 0; i < n; ++i) {
            const Byte* p = data.data() + i * 3;
            CHECK((a[size_t(i)] & 0xffffff) == Pixel(p[0] << 16 | p[1] << 8 | p[2]));
            CHECK((b[size_t(i)] & 0xffffff) == Pixel(p[2] << 16 | p[1] << 8 | p[0]));
            CHECK(c[size_t(i)] == (data[size_t(i / 8)] >> (7 - i % 8) & 1 ? 9u : 5u));
            CHECK(d[size_t(i)] == palette[data[size_t(i)]]);
        }
        // Few colors, with 2, 4 or 8 bits for each pixel.
        for (int depth = 2; depth <= 8; depth *= 2) {
            const int each = 8 / depth, colors = depth == 2 ? 4 : 16;
            Bytes few(data.begin(), data.begin() + (n * depth + 7) / 8);
            if (depth == 8)
                for (auto& b : few)
                    b &= 15;
            std::vector<Pixel> e(80, 0xaaaaaaaa);
            Palette(palette.data(), colors).row(few.data(), e.data(), n, depth);
            for (int i = 0; i < 80; ++i) {
                const int index =
                    i < n ? few[size_t(i / each)] >> ((each - 1 - i % each) * depth) & (colors - 1) : 0;
                CHECK(e[size_t(i)] == (i < n ? palette[size_t(index)] : 0xaaaaaaaa));
            }
        }
        // A rectangle of one color leaves its surroundings alone.
        Framebuffer screen;
        screen.resize(80, 3);
        screen.fill(screen.bounds(), 7);
        screen.fill({5, 1, n, 1}, 9);
        for (int y = 0; y < 3; ++y)
            for (int x = 0; x < 80; ++x)
                CHECK(*screen.at(x, y) == (y == 1 && x >= 5 && x < 5 + n ? 9u : 7u));
        for (size_t i = size_t(n); i < 80; ++i)
            CHECK(a[i] == 0xaaaaaaaa && b[i] == 0xaaaaaaaa && c[i] == 0xaaaaaaaa && d[i] == 0xaaaaaaaa);
    }
    const Converter high(Format::high()), low(Format::low());
    const Byte white[]{0xff, 0xff}, red[]{0x00, 0xf8}, tiny[]{0x07};
    CHECK(high.pixel(white) == 0xffffff && high.pixel(red) == 0xff0000 && low.pixel(tiny) == 0xff0000);
}

static void testScaling() {
    std::mt19937 random(9);
    const auto any = [&](int most) { return 1 + int(random() % unsigned(most)); };
    for (int round = 0; round < 200; ++round) {
        const int w = any(60), h = any(60), width = any(200), height = any(100);
        const bool flat = round % 5 == 0;
        std::vector<Pixel> picture(size_t(w * h)), whole(size_t(width * height), 7);
        for (auto& p : picture)
            p = flat ? 0xabcdef : random() & 0xffffff;
        const Rect all{0, 0, width, height}, target{any(100) - 50, any(60) - 30, any(250), any(130)},
            seen = intersect(all, target);
        scale(picture.data(), w, h, whole.data(), width, target, seen);
        // Every pixel is the average of what it covers.
        const double sx = double(w) / target.w, sy = double(h) / target.h;
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x) {
                const Pixel got = whole[size_t(y * width + x)];
                if (!seen.contains(x, y)) {
                    CHECK(got == 7);
                    continue;
                }
                const double left = (x - target.x) * sx, top = (y - target.y) * sy;
                double sum[3]{};
                for (int j = int(top); j < h && j < top + sy; ++j)
                    for (int i = int(left); i < w && i < left + sx; ++i) {
                        const double part = (std::min(left + sx, i + 1.0) - std::max(left, double(i))) *
                                            (std::min(top + sy, j + 1.0) - std::max(top, double(j)));
                        for (int c = 0; c < 3; ++c)
                            sum[c] += part * (picture[size_t(j * w + i)] >> c * 8 & 255);
                    }
                for (int c = 0; c < 3; ++c)
                    CHECK(std::abs(sum[c] / (sx * sy) - (got >> c * 8 & 255)) < 1);
                if (flat) CHECK(got == 0xabcdef);
            }
        // Parts fit the whole exactly and leave everything else alone.
        for (int i = 0; i < 10; ++i) {
            const Rect part = intersect(seen, {any(width) - 1, any(height) - 1, any(60), any(60)});
            std::vector<Pixel> alone(whole.size(), 7);
            scale(picture.data(), w, h, alone.data(), width, target, part);
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x) {
                    const size_t at = size_t(y * width + x);
                    CHECK(alone[at] == (part.contains(x, y) ? whole[at] : 7));
                }
        }
    }
}

static void testDamage() {
    std::mt19937 random(3);
    Damage damage;
    for (int round = 0; round < 300; ++round) {
        // Up to the edges of a screen that is wider than one word of the grid.
        const int width = 5000, height = 300, count = round % 3 ? 200 : 20;
        const int w = round % 2 ? 200 : 30, h = round % 5 ? 12 : 120;
        std::vector<char> want(size_t(width * height));
        std::int64_t area = 0;
        for (int i = 0; i < count; ++i) {
            Rect r{0, 0, 1 + int(random() % unsigned(w)), 1 + int(random() % unsigned(h))};
            r.x = int(random() % unsigned(width - r.w + 1));
            r.y = int(random() % unsigned(height - r.h + 1));
            damage.add(r);
            area += (r.w + 2 * 64) * (r.h + 2 * 16) + 4096; // Whole cells and a gap.
            for (int y = r.y; y < r.bottom(); ++y)
                std::fill_n(&want[size_t(y * width + r.x)], r.w, 1);
        }
        CHECK(!damage.empty());
        for (auto& r : damage.rects()) {
            area -= r.area();
            CHECK((Rect{0, 0, width, height}.contains(r)));
            for (int y = r.y; y < r.bottom(); ++y)
                std::fill_n(&want[size_t(y * width + r.x)], r.w, 0);
        }
        CHECK(std::count(want.begin(), want.end(), 1) == 0);
        CHECK(area >= 0);
        damage.clear();
        CHECK(damage.empty() && damage.rects().empty());
    }
    // The furthest corner that a screen can have.
    for (int i = 0; i < 40; ++i)
        damage.add({32766 - i * 700, 32766 - i * 700, 1, 1});
    CHECK(damage.rects().size() == 40);
    CHECK((damage.rects().back().right() == 32767 && damage.rects().back().bottom() == 32767));
}

// A server whose screen changes all the time, at the other end of a line. Returns how old
// the picture is on average, with one request at a time or as the viewer paces them.
struct Line {
    double trip, mbit, size, wait = 0; // Milliseconds, Mbit/s, bytes for each update, and the server's pause.
};
static double age(const Line& line, bool paced) {
    struct Update {
        double begin, end, stamp;
    };
    std::vector<double> requests;
    std::vector<Update> updates;
    size_t request = 0, update = 0;
    Pace pace;
    double free = 0, changed = 0, sent = -1, ready = 0, shown = 0, sum = 0;
    bool pending = false, arriving = false;
    auto ask = [&](double now) {
        requests.push_back(now + line.trip / 2);
        pace.asked(now);
    };
    ask(0);
    int count = 0;
    for (double now = 0; now < 8000; now += 0.25) {
        if (now - changed >= 16) changed = now;
        for (; request < requests.size() && requests[request] <= now; ++request)
            if (!std::exchange(pending, true)) ready = now + line.wait;
        if (pending && changed > sent && now >= ready) {
            const double start = std::max(now, free);
            free = start + line.size * 8 / (line.mbit * 1000);
            updates.push_back({start + line.trip / 2, free + line.trip / 2, changed});
            sent = changed;
            pending = false;
        }
        if (update < updates.size() && !arriving && updates[update].begin <= now) {
            arriving = true;
            if (pace.answered(now) || !paced) ask(now);
        }
        if (arriving && updates[update].end <= now) {
            arriving = false;
            pace.took(now, updates[update].end - updates[update].begin);
            shown = updates[update++].stamp;
        }
        if (paced && !arriving && pace.due(now)) ask(now);
        CHECK(pace.patience(now, 1000) >= 0 && pace.patience(now, 1000) <= 1000);
        if (now < 1000) continue;
        sum += now - shown;
        ++count;
    }
    return sum / count;
}
static void testPace() {
    // Far away, the picture gets much newer. Nearby and on a busy line, nothing changes.
    for (const Line& line :
         {Line{50, 100, 4000}, Line{100, 50, 4000}, Line{200, 50, 4000}, Line{100, 50, 4000, 45}})
        CHECK(age(line, true) < age(line, false) * 0.7);
    for (const Line& line :
         {Line{0.5, 1000, 50000}, Line{5, 100, 20000}, Line{50, 5, 40000}, Line{50, 1, 4000},
          Line{100, 1, 3000}, Line{30, 3, 100000}, Line{1, 1000, 20000, 45}})
        CHECK(age(line, true) < age(line, false) * 1.03);
}

static std::uint64_t checksum(const Framebuffer& screen) {
    std::uint64_t sum = 0;
    for (int y = 0; y < screen.height(); ++y)
        for (int x = 0; x < screen.width(); ++x)
            sum = sum * 1099511628211u + (*screen.at(x, y) & 0xffffff);
    return sum;
}

// Sends overlapping rectangles of every kind and compares the result with drawing them one by one.
static void testOrder(unsigned threads, unsigned seed, const Format& format) {
    constexpr int width = 700, height = 500;
    std::mt19937 random(seed);
    Recording wire;
    Framebuffer want, got;
    want.resize(width, height);
    got.resize(width, height);
    Deflater tight[4], zrle, zlib;
    struct Item {
        Rect r;
        std::int32_t encoding;
    };
    std::vector<Item> items;
    struct Update {
        size_t end;
        std::uint64_t sum;
    };
    std::vector<Update> updates;
    tjhandle jpeg = tj3Init(TJINIT_COMPRESS);
    tj3Set(jpeg, TJPARAM_QUALITY, 90);
    tj3Set(jpeg, TJPARAM_SUBSAMP, TJSAMP_444);
    tjhandle unjpeg = tj3Init(TJINIT_DECOMPRESS);
    auto length = [&](size_t n) {
        do {
            wire.data.u8(unsigned(n & 127) | (n > 127 ? 128 : 0));
            n >>= 7;
        } while (n);
    };
    const Converter converter(format);
    const unsigned max[]{format.red, format.green, format.blue};
    const int shift[]{format.rs, format.gs, format.bs};
    // A color in the format of the session, how it goes over the line, and what the viewer shows.
    auto reduce = [&](Pixel c) {
        unsigned value = 0;
        for (int n = 0; n < 3; ++n)
            value |= (c >> (16 - 8 * n) & 255) * (max[n] + 1) >> 8 << shift[n];
        return value;
    };
    auto put = [&](Packet& p, unsigned value) {
        for (int n = 0; n < std::min(3, format.size()); ++n)
            p.u8(value >> 8 * n);
    };
    auto bgr = [&](Packet& p, Pixel c) { put(p, reduce(c)); };
    auto rgb = [&](Packet& p, Pixel c) {
        converter.native() ? void(p.u8(c >> 16).u8(c >> 8).u8(c)) : bgr(p, c);
    };
    auto shown = [&](Pixel c) {
        const unsigned value = reduce(c);
        const Byte bytes[]{Byte(value), Byte(value >> 8), Byte(value >> 16), 0};
        return converter.pixel(bytes) & 0xffffff;
    };
    for (int i = 0; i < 600; ++i) {
        const int w = 1 + int(random() % (i % 5 ? 90 : 400)), h = 1 + int(random() % (i % 5 ? 60 : 300));
        const Rect r{int(random() % unsigned(width - w + 1)), int(random() % unsigned(height - h + 1)), w, h};
        const int kind = int(random() % 10);
        const Pixel base = random() & 0xffffff;
        auto color = [&](int x, int y) {
            return (base + Pixel(x / 3 * 0x010203) + Pixel(y / 2 * 0x030100)) & 0xffffff;
        };
        Packet plain;
        std::int32_t encoding = Tight;
        switch (kind) {
        case 0:
            encoding = Raw;
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    *want.at(r.x + x, r.y + y) = shown(color(x, y));
                    bgr(wire.data, color(x, y));
                    if (converter.native()) wire.data.u8(0);
                }
            break;
        case 1: {
            encoding = CopyRect;
            const int x = int(random() % unsigned(width - w + 1)),
                      y = int(random() % unsigned(height - h + 1));
            wire.data.u16(unsigned(x)).u16(unsigned(y));
            want.copy(r, x, y);
            break;
        }
        case 2: { // Tight, no filter, sometimes with a fresh stream.
            const unsigned stream = random() % 4;
            const bool reset = random() % 4 == 0;
            if (reset) deflateReset(&tight[stream].z);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    *want.at(r.x + x, r.y + y) = shown(color(x, y));
                    rgb(plain, color(x, y));
                }
            wire.data.u8(stream << 4 | (reset ? 1u << stream : 0));
            if (plain.size() < 12)
                wire.data.bytes(plain);
            else {
                const Bytes packed = tight[stream].pack(plain);
                length(packed.size());
                wire.data.bytes(packed);
            }
            break;
        }
        case 3:
            wire.data.u8(0x80);
            rgb(wire.data, base);
            want.fill(r, shown(base));
            break;
        case 4: { // Tight with two colors.
            const unsigned stream = random() % 4;
            wire.data.u8((stream | 4) << 4).u8(1).u8(1);
            rgb(wire.data, base);
            rgb(wire.data, ~base & 0xffffff);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; x += 8) {
                    unsigned bits = 0;
                    for (int n = 0; n < 8 && x + n < w; ++n)
                        if ((x + n + y) % 3 == 0) bits |= 128u >> n;
                    plain.u8(bits);
                }
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    *want.at(r.x + x, r.y + y) = shown((x + y) % 3 == 0 ? ~base & 0xffffff : base);
            if (plain.size() < 12)
                wire.data.bytes(plain);
            else {
                const Bytes packed = tight[stream].pack(plain);
                length(packed.size());
                wire.data.bytes(packed);
            }
            break;
        }
        case 5: { // Tight with the gradient filter.
            const unsigned stream = random() % 4;
            wire.data.u8((stream | 4) << 4).u8(2);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    unsigned value = 0;
                    for (int n = 0; n < 3; ++n) {
                        auto at = [&](int px, int py) {
                            return px < 0 || py < 0 ? 0 : int(reduce(color(px, py)) >> shift[n] & max[n]);
                        };
                        const int guess =
                            std::clamp(at(x - 1, y) + at(x, y - 1) - at(x - 1, y - 1), 0, int(max[n]));
                        value |= (unsigned(at(x, y) - guess) & max[n]) << shift[n];
                    }
                    converter.native() ? rgb(plain, value) : put(plain, value);
                    *want.at(r.x + x, r.y + y) = shown(color(x, y));
                }
            if (plain.size() < 12)
                wire.data.bytes(plain);
            else {
                const Bytes packed = tight[stream].pack(plain);
                length(packed.size());
                wire.data.bytes(packed);
            }
            break;
        }
        case 6: { // Tight with JPEG.
            std::vector<Pixel> pixels(size_t(w * h));
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    pixels[size_t(y * w + x)] = color(x, y);
            Byte* packed = nullptr;
            size_t size = 0;
            tj3Compress8(jpeg, reinterpret_cast<Byte*>(pixels.data()), w, 0, h, TJPF_BGRX, &packed, &size);
            wire.data.u8(0x90);
            length(size);
            wire.data.bytes({packed, size});
            tj3DecompressHeader(unjpeg, packed, size);
            tj3Decompress8(unjpeg, packed, size, reinterpret_cast<Byte*>(want.at(r.x, r.y)), width * 4,
                           TJPF_BGRX);
            tj3Free(packed);
            break;
        }
        case 9: { // Tight with up to 256 colors.
            const unsigned stream = random() % 4, colors = 3 + random() % 254;
            std::vector<Pixel> palette;
            wire.data.u8((stream | 4) << 4).u8(1).u8(colors - 1);
            for (unsigned n = 0; n < colors; ++n) {
                palette.push_back(random() & 0xffffff);
                rgb(wire.data, palette.back());
            }
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    const unsigned index = unsigned(x * 5 + y * 11) % colors;
                    plain.u8(index);
                    *want.at(r.x + x, r.y + y) = shown(palette[index]);
                }
            if (plain.size() < 12)
                wire.data.bytes(plain);
            else {
                const Bytes packed = tight[stream].pack(plain);
                length(packed.size());
                wire.data.bytes(packed);
            }
            break;
        }
        case 7: // ZRLE with every type of tile.
            encoding = ZRLE;
            for (int ty = 0; ty < h; ty += 64)
                for (int tx = 0; tx < w; tx += 64) {
                    const int tw = std::min(64, w - tx), th = std::min(64, h - ty);
                    const int type = int(random() % 5);
                    auto draw = [&](int x, int y, Pixel c) {
                        *want.at(r.x + tx + x, r.y + ty + y) = shown(c);
                    };
                    const int colors = type == 2 ? 2 + int(random() % 15) : 2 + int(random() % 120);
                    std::vector<Pixel> palette;
                    for (int n = 0; n < colors; ++n)
                        palette.push_back(random() & 0xffffff);
                    if (type == 0) {
                        plain.u8(0);
                        for (int y = 0; y < th; ++y)
                            for (int x = 0; x < tw; ++x) {
                                draw(x, y, color(x, y));
                                bgr(plain, color(x, y));
                            }
                    } else if (type == 1) {
                        plain.u8(1);
                        bgr(plain, base);
                        for (int y = 0; y < th; ++y)
                            for (int x = 0; x < tw; ++x)
                                draw(x, y, base);
                    } else if (type == 2) {
                        plain.u8(unsigned(colors));
                        for (Pixel c : palette)
                            bgr(plain, c);
                        const int bits = colors == 2 ? 1 : colors <= 4 ? 2 : 4;
                        for (int y = 0; y < th; ++y) {
                            unsigned value = 0;
                            int used = 0;
                            for (int x = 0; x < tw; ++x) {
                                const unsigned index = unsigned(x * 7 + y * 3) % unsigned(colors);
                                draw(x, y, palette[index]);
                                value = value << bits | index;
                                if ((used += bits) == 8) {
                                    plain.u8(value);
                                    value = 0;
                                    used = 0;
                                }
                            }
                            if (used) plain.u8(value << (8 - used));
                        }
                    } else {
                        plain.u8(type == 3 ? 128u : 128u + unsigned(colors));
                        if (type == 4)
                            for (Pixel c : palette)
                                bgr(plain, c);
                        for (int at = 0; at < tw * th;) {
                            const int run =
                                std::min(tw * th - at, random() % 3 ? 1 : 1 + int(random() % 900));
                            const unsigned index = random() % unsigned(colors);
                            if (type == 3)
                                bgr(plain, palette[index]);
                            else
                                plain.u8(index | (run > 1 ? 128 : 0));
                            if (type == 3 || run > 1) {
                                int left = run - 1;
                                for (; left >= 255; left -= 255)
                                    plain.u8(255);
                                plain.u8(unsigned(left));
                            }
                            for (int n = 0; n < run; ++n, ++at)
                                draw(at % tw, at / tw, palette[index]);
                        }
                    }
                }
            {
                const Bytes packed = zrle.pack(plain);
                wire.data.u32(std::uint32_t(packed.size())).bytes(packed);
            }
            break;
        case 8:
            encoding = Zlib;
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    *want.at(r.x + x, r.y + y) = shown(color(x, y));
                    bgr(plain, color(x, y));
                    if (converter.native()) plain.u8(0);
                }
            {
                const Bytes packed = zlib.pack(plain);
                wire.data.u32(std::uint32_t(packed.size())).bytes(packed);
            }
            break;
        }
        items.push_back({r, encoding});
        if (random() % 20 == 0) updates.push_back({items.size(), checksum(want)});
    }
    updates.push_back({items.size(), checksum(want)});
    tj3Destroy(jpeg);
    tj3Destroy(unjpeg);
    Reader reader(wire);
    Decoder decoder(reader, got, threads);
    decoder.format(format);
    size_t next = 0;
    int wrong = 0;
    for (const Update& update : updates) {
        // The server does not always say which one is the last.
        const bool known = random() % 4;
        for (; next < update.end; ++next)
            decoder.rectangle(items[next].r, items[next].encoding, known && next + 1 == update.end);
        decoder.finish();
        wrong += checksum(got) != update.sum;
    }
    CHECK(wrong == 0);
}

// Damaged data must end in an exception, never in a crash or a hang.
static void testDamagedData() {
    std::mt19937 random(5);
    int refused = 0;
    for (int round = 0; round < 3000; ++round) {
        Recording wire;
        for (int i = 0; i < 400; ++i)
            wire.data.u8(random() % 4 ? random() & 255 : 0);
        Framebuffer screen;
        screen.resize(100, 80);
        Reader reader(wire);
        Decoder decoder(reader, screen, round % 50 ? 0 : 2);
        const std::int32_t kinds[]{Raw, CopyRect, RRE, CoRRE, Hextile, Zlib, Tight, TRLE, ZRLE};
        try {
            for (int i = 0; i < 20; ++i) {
                const int w = int(random() % 101), h = int(random() % 81);
                decoder.rectangle({int(random() % unsigned(101 - w)), int(random() % unsigned(81 - h)), w, h},
                                  kinds[random() % 9], false);
            }
            decoder.finish();
        } catch (const std::exception&) {
            ++refused;
        }
    }
    CHECK(refused > 2500);
}

static void testAddress() {
    auto is = [](const char* text, const char* host, int port) {
        Address a;
        const bool ok = parse(text, a) && a.host == host && a.port == port;
        if (!ok) std::cerr << text << " -> " << a.host << " " << a.port << std::endl;
        return ok;
    };
    CHECK(is("pc", "pc", 5900) && is(" pc:1 ", "pc", 5901) && is("pc:5901", "pc", 5901));
    CHECK(is("pc::80", "pc", 80) && is("pc:80", "pc", 5980) && is("10.0.0.5::5900", "10.0.0.5", 5900));
    CHECK(is("[::1]:5905", "::1", 5905) && is("[fe80::1]::7", "fe80::1", 7) && is("::1", "::1", 5900));
    CHECK(is("fe80::1:2", "fe80::1:2", 5900) && is("vnc://user@pc:5902/", "pc", 5902) &&
          is("vnc://pc", "pc", 5900));
    Address a;
    for (const char* bad : {"", "  ", "pc:", "pc:x", "pc:99999", "pc::0", "[::1", "a b", "pc:1:"})
        if (parse(bad, a) && a.host.find(':') == a.host.npos) {
            std::cerr << "accepted " << bad << std::endl;
            CHECK(false);
        }
    for (const Address& each :
         {Address{"pc", 5900}, {"pc", 5901}, {"pc", 80}, {"::1", 5901}, {"::1", 5900}}) {
        CHECK(parse(each.text(), a) && a == each);
    }
    ConnectionFile f;
    CHECK(parseFile("[Connection]\r\nHost=pc:1\r\nPassword=db83cfd6f0a9f4b1\r\n[Options]\r\nViewOnly=1\r\n",
                    f));
    CHECK(f.address.port == 5901 && f.viewOnly && f.shared);
    CHECK(parseFile("[connection]\nhost=10.0.0.9\nport=5907\n", f) && f.address.port == 5907);
    CHECK(!parseFile("nothing", f));
}

static Bytes hex(const std::string& s) {
    Bytes out;
    for (size_t i = 0; i + 1 < s.size(); i += 2)
        out.push_back(Byte(std::stoi(s.substr(i, 2), nullptr, 16)));
    return out;
}
static void testCrypto() {
    const Bytes key = hex("233952DEE4D5ED5F9B9C6D6FF80FF478");
    Eax seal(key), open(key);
    for (size_t size : {0u, 1u, 15u, 16u, 17u, 1000u, 8192u}) {
        Bytes plain(size), sealed(size + 16), back(size);
        randomize(plain);
        const Bytes header{Byte(size >> 8), Byte(size)};
        seal.seal(header, plain, sealed.data());
        CHECK(open.open(header, sealed, back.data()) && back == plain);
    }
    Bytes sealed(20), back(4);
    seal.seal({}, Bytes(4), sealed.data());
    sealed[2] ^= 1;
    CHECK(!open.open({}, sealed, back.data()));
    CHECK(base64(sha256({})) == "47DEQpj8HBSa+/TImW+5JCeuQeRkm5NMpJWZG3hSuFU=");
    // Computed with another DES library and the bit-reversed key.
    const Bytes challenge = hex("000102030405060708090a0b0c0d0e0f");
    const auto a = vncResponse(challenge.data(), "password"),
               b = vncResponse(challenge.data(), "password-longer");
    CHECK(a == b && Bytes(a.begin(), a.end()) == hex("b866924125c8eebb9debc1db61c538e2"));
    CHECK(a != vncResponse(challenge.data(), "passwore"));
    const RsaKey rsa(1024);
    const Bytes text{1, 2, 3};
    CHECK(rsa.decrypt(rsaEncrypt(rsa.modulus(), rsa.exponent(), text)) == text);
}
static void testKeysyms() {
    CHECK(keysym('a') == 'a' && keysym(0xe9) == 0xe9 && keysym(0x20ac) == 0x20ac && keysym(0x430) == 0x6c1);
    CHECK(keysym(0x1f600) == 0x0101f600 && keysym(8) == 0 && deadKeysym(0xb4) == 0xfe51);
    CHECK(keysym(0xd83d) == 0 && keysym(0xdfff) == 0 && keysym(0xe000) == 0x0100e000 &&
          keysym(0x110000) == 0);
}

static void testConnecting() {
    const std::atomic<bool> stop{};
    const auto failure = [&](const Address& to) -> std::string {
        try {
            Socket::connect(to, stop);
        } catch (const Closed& e) {
            return e.what();
        }
        return "";
    };
    const int port = freePort();
    CHECK(failure({"127.0.0.1", port}) == "Nothing answers at 127.0.0.1 port " + std::to_string(port) +
                                              ". Check that the VNC server is running");
    Listener listener(port);
    CHECK(!listener.accept(1));
    CHECK(failure({"127.0.0.1", port}).empty());
    const auto caller = listener.accept(5000);
    CHECK(caller && caller->peer() == "127.0.0.1");
    std::string taken;
    try {
        Listener second(port);
    } catch (const Closed& e) {
        taken = e.what();
    }
    CHECK(taken.rfind("Another program uses port " + std::to_string(port), 0) == 0);
}

// A server that stops reading. Writing never waits, and reading says so in the end.
static void testStalledServer() {
    const int port = freePort();
    Listener listener(port);
    const std::atomic<bool> stop{};
    Link link(Socket::connect({"127.0.0.1", port}, stop));
    const auto server = listener.accept(5000);
    CHECK(server);
    if (!server) return;
    const Bytes block(1 << 20, 1), last{42};
    CHECK(!link.congested());
    for (int i = 0; i < 80; ++i)
        link.write(block);
    CHECK(link.congested());
    link.patience = 500;
    link.idle = [&] { link.cancel(); };
    // What the server had sent still arrives.
    CHECK(server->send(last.data(), 1) == 1);
    std::string why;
    Byte got = 0;
    try {
        CHECK(link.read(&got, 1) == 1 && got == 42);
        link.read(&got, 1);
    } catch (const Closed& e) {
        why = e.what();
    }
    CHECK(why == "The server stopped reading");
}

// Pass a number to decode that many different sets of random pictures.
int main(int count, char** arguments) {
    const unsigned rounds = count > 1 ? unsigned(std::max(1, std::atoi(arguments[1]))) : 1;
    testPixels();
    testScaling();
    testDamage();
    testPace();
    for (unsigned round = 0; round < rounds; ++round)
        for (const Format& format : {Format::native(), Format::high(), Format::low()})
            for (unsigned threads : {0u, 1u, 4u, 8u})
                testOrder(threads, threads + 11 + round * 100, format);
    testDamagedData();
    testAddress();
    testCrypto();
    testKeysyms();
    testConnecting();
    testStalledServer();
    std::cout << (failures ? "Failed" : "All unit tests passed") << std::endl;
    return failures != 0;
}
