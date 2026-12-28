#pragma once
#include "geometry.hpp"
#include <array>
#include <memory>

namespace slate {
// How the server writes pixels. The native format needs no conversion.
struct Format {
    int bits = 32, depth = 24;
    bool big = false, color = true;
    unsigned red = 255, green = 255, blue = 255;
    int rs = 16, gs = 8, bs = 0;
    bool operator==(const Format&) const = default;
    int size() const { return bits / 8; }
    // Tight, TRLE and ZRLE leave out the unused byte of 32-bit pixels.
    bool compact() const {
        return bits == 32 && depth <= 24 && color && red < 256 && green < 256 && blue < 256;
    }
    static Format native() { return {}; }
    static Format high() { return {16, 16, false, true, 31, 63, 31, 11, 5, 0}; }
    static Format low() { return {8, 8, false, true, 7, 7, 3, 0, 3, 6}; }
};

// The remote screen in memory. Rows are contiguous and aligned for SIMD.
class Framebuffer {
    struct Free {
        void operator()(Pixel* p) const { ::operator delete[](p, std::align_val_t(64)); }
    };
    std::unique_ptr<Pixel[], Free> data;
    int w = 0, h = 0;

  public:
    static constexpr int maxSide = 32767;
    static constexpr std::int64_t maxArea = 256ll << 20;
    static bool allowed(int width, int height) {
        return width >= 0 && height >= 0 && width <= maxSide && height <= maxSide &&
               std::int64_t(width) * height <= maxArea;
    }
    // Keeps the part of the old image that still fits.
    void resize(int width, int height);
    int width() const { return w; }
    int height() const { return h; }
    Rect bounds() const { return {0, 0, w, h}; }
    Pixel* at(int x, int y) { return data.get() + size_t(y) * size_t(w) + x; }
    const Pixel* at(int x, int y) const { return data.get() + size_t(y) * size_t(w) + x; }
    void fill(const Rect&, Pixel);
    void copy(const Rect& to, int fromX, int fromY); // The areas may overlap.
};

// Turns pixels from the server into native ones.
class Converter {
    Format format;
    std::shared_ptr<const std::array<Pixel, 65536>> table;

  public:
    explicit Converter(const Format& = {});
    const Format& from() const { return format; }
    int size() const { return format.size(); }
    int compactSize() const { return format.compact() ? 3 : size(); }
    bool native() const { return !table; }
    Pixel pixel(const Byte* in) const;
    void line(const Byte* in, Pixel* out, int count) const;
    // CPIXEL, as TRLE and ZRLE use it.
    Pixel compact(const Byte* in) const {
        return native() ? Pixel(in[0] | in[1] << 8 | in[2] << 16) : pixel(in);
    }
    void compactLine(const Byte* in, Pixel* out, int count) const;
    // TPIXEL, as Tight uses it. The bytes of a color arrive in the opposite order.
    Pixel tight(const Byte* in) const {
        return native() ? Pixel(in[2] | in[1] << 8 | in[0] << 16) : pixel(in);
    }
    void tightLine(const Byte* in, Pixel* out, int count) const;
};

// Rows of palette entries, one bit for each pixel.
void expandBits(const Byte* in, Pixel* out, int count, Pixel zero, Pixel one);
// The same with 2, 4 or 8 bits. Up to 16 colors fit into vector registers.
class Palette {
    const Pixel* colors;
    bool small;
    alignas(16) Byte channels[3][16]; // Blue, green and red.

  public:
    Palette(const Pixel* colors, int count); // The colors have to stay in place.
    void row(const Byte* in, Pixel* out, int count, int bits) const;
};
// Reverses Tight's gradient filter for a whole rectangle of three-byte pixels.
void ungradient(const Byte* in, Framebuffer& out, const Rect&);
void ungradient(const Byte* in, Framebuffer& out, const Rect&, const Converter&);
} // namespace slate
