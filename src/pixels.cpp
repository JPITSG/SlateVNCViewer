#include "pixels.hpp"
#include <cstring>
#include <new>
#if defined(__x86_64__) || defined(_M_X64)
#define SLATE_X64
#include <immintrin.h>
#ifdef _MSC_VER
#include <intrin.h>
#define TARGET(features)
#else
#define TARGET(features) __attribute__((target(features)))
#endif
#endif

namespace slate {
namespace {
#ifdef SLATE_X64
bool detectAvx2() {
#ifdef _MSC_VER
    int r[4]{};
    __cpuid(r, 1);
    const bool saves = (r[2] & (1 << 27)) && (r[2] & (1 << 28));
    __cpuidex(r, 7, 0);
    return saves && (_xgetbv(0) & 6) == 6 && (r[1] & (1 << 5));
#else
    return __builtin_cpu_supports("avx2");
#endif
}
bool detectSsse3() {
#ifdef _MSC_VER
    int r[4]{};
    __cpuid(r, 1);
    return r[2] & (1 << 9);
#else
    return __builtin_cpu_supports("ssse3");
#endif
}
const bool avx2 = detectAvx2(), ssse3 = detectSsse3();

// Three bytes per pixel to four. "reverse" swaps the first and the third.
TARGET("ssse3") int expand3(const Byte* in, Pixel* out, int count, bool reverse) {
    const __m128i order = reverse ? _mm_setr_epi8(2, 1, 0, -1, 5, 4, 3, -1, 8, 7, 6, -1, 11, 10, 9, -1)
                                  : _mm_setr_epi8(0, 1, 2, -1, 3, 4, 5, -1, 6, 7, 8, -1, 9, 10, 11, -1);
    int i = 0;
    // Each load reads four bytes past the pixels it uses.
    for (; i + 6 <= count; i += 4)
        _mm_storeu_si128(
            reinterpret_cast<__m128i*>(out + i),
            _mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(in + i * 3)), order));
    return i;
}
TARGET("avx2") int expand3Wide(const Byte* in, Pixel* out, int count, bool reverse) {
    const __m256i order = reverse ? _mm256_setr_epi8(2, 1, 0, -1, 5, 4, 3, -1, 8, 7, 6, -1, 11, 10, 9, -1, 2,
                                                     1, 0, -1, 5, 4, 3, -1, 8, 7, 6, -1, 11, 10, 9, -1)
                                  : _mm256_setr_epi8(0, 1, 2, -1, 3, 4, 5, -1, 6, 7, 8, -1, 9, 10, 11, -1, 0,
                                                     1, 2, -1, 3, 4, 5, -1, 6, 7, 8, -1, 9, 10, 11, -1);
    int i = 0;
    for (; i + 10 <= count; i += 8) {
        const Byte* p = in + i * 3;
        const __m256i both = _mm256_inserti128_si256(
            _mm256_castsi128_si256(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p))),
            _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + 12)), 1);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(out + i), _mm256_shuffle_epi8(both, order));
    }
    return i;
}
TARGET("avx2") int expandBitsWide(const Byte* in, Pixel* out, int count, Pixel zero, Pixel one) {
    const __m256i masks = _mm256_setr_epi32(128, 64, 32, 16, 8, 4, 2, 1);
    const __m256i off = _mm256_set1_epi32(int(zero)), on = _mm256_set1_epi32(int(one));
    int i = 0;
    for (; i + 8 <= count; i += 8) {
        const __m256i bits = _mm256_and_si256(_mm256_set1_epi32(in[i / 8]), masks);
        const __m256i set = _mm256_cmpeq_epi32(bits, masks);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(out + i), _mm256_blendv_epi8(off, on, set));
    }
    return i;
}
#endif
int expand(const Byte* in, Pixel* out, int count, bool reverse) {
#ifdef SLATE_X64
    if (avx2) return expand3Wide(in, out, count, reverse);
    if (ssse3) return expand3(in, out, count, reverse);
#else
    (void)in, (void)out, (void)count, (void)reverse;
#endif
    return 0;
}
} // namespace

void Framebuffer::resize(int width, int height) {
    if (width == w && height == h) return;
    const size_t size = size_t(width) * size_t(height);
    // Callers read a few bytes past the last pixel when they load whole vectors.
    std::unique_ptr<Pixel[], Free> next(
        static_cast<Pixel*>(::operator new[]((size + 16) * sizeof(Pixel), std::align_val_t(64))));
    std::memset(next.get(), 0, (size + 16) * sizeof(Pixel));
    for (int y = 0; y < std::min(h, height); ++y)
        std::memcpy(next.get() + size_t(y) * size_t(width), at(0, y),
                    size_t(std::min(w, width)) * sizeof(Pixel));
    data = std::move(next);
    w = width;
    h = height;
}
void Framebuffer::fill(const Rect& r, Pixel color) {
    for (int y = r.y; y < r.bottom(); ++y)
        std::fill_n(at(r.x, y), r.w, color);
}
void Framebuffer::copy(const Rect& to, int fromX, int fromY) {
    const size_t bytes = size_t(to.w) * sizeof(Pixel);
    if (fromY < to.y)
        for (int y = to.h - 1; y >= 0; --y)
            std::memmove(at(to.x, to.y + y), at(fromX, fromY + y), bytes);
    else
        for (int y = 0; y < to.h; ++y)
            std::memmove(at(to.x, to.y + y), at(fromX, fromY + y), bytes);
}

Converter::Converter(const Format& f) : format(f) {
    if (f == Format::native()) return;
    auto colors = std::make_shared<std::array<Pixel, 65536>>();
    const int count = f.bits == 8 ? 256 : 65536;
    auto scale = [](unsigned value, unsigned max) { return max ? (value * 255 + max / 2) / max : 0; };
    for (int i = 0; i < count; ++i) {
        const unsigned v = unsigned(i);
        (*colors)[size_t(i)] = scale(v >> f.rs & f.red, f.red) << 16 |
                               scale(v >> f.gs & f.green, f.green) << 8 | scale(v >> f.bs & f.blue, f.blue);
    }
    table = std::move(colors);
}
Pixel Converter::pixel(const Byte* in) const {
    if (native()) return Pixel(in[0] | in[1] << 8 | in[2] << 16);
    return (*table)[format.bits == 8 ? in[0] : size_t(in[0] | in[1] << 8)];
}
void Converter::line(const Byte* in, Pixel* out, int count) const {
    if (native()) {
        std::memcpy(out, in, size_t(count) * sizeof(Pixel));
        return;
    }
    if (format.bits == 8) return expandBytes(in, out, count, table->data());
    for (int i = 0; i < count; ++i)
        out[i] = (*table)[size_t(in[2 * i] | in[2 * i + 1] << 8)];
}
void Converter::compactLine(const Byte* in, Pixel* out, int count) const {
    if (!native()) return line(in, out, count);
    for (int i = expand(in, out, count, false); i < count; ++i)
        out[i] = compact(in + 3 * i);
}
void Converter::tightLine(const Byte* in, Pixel* out, int count) const {
    if (!native()) return line(in, out, count);
    for (int i = expand(in, out, count, true); i < count; ++i)
        out[i] = tight(in + 3 * i);
}

void expandBits(const Byte* in, Pixel* out, int count, Pixel zero, Pixel one) {
    int i = 0;
#ifdef SLATE_X64
    if (avx2) i = expandBitsWide(in, out, count, zero, one);
#endif
    const Pixel colors[2]{zero, one};
    for (; i < count; ++i)
        out[i] = colors[in[i / 8] >> (7 - i % 8) & 1];
}
void expandBytes(const Byte* in, Pixel* out, int count, const Pixel* palette) {
    int i = 0;
    for (; i + 4 <= count; i += 4) {
        const Pixel a = palette[in[i]], b = palette[in[i + 1]], c = palette[in[i + 2]],
                    d = palette[in[i + 3]];
        out[i] = a;
        out[i + 1] = b;
        out[i + 2] = c;
        out[i + 3] = d;
    }
    for (; i < count; ++i)
        out[i] = palette[in[i]];
}

void ungradient(const Byte* in, Framebuffer& out, const Rect& r) {
    // The row above and the pixel to the left start out black.
    std::vector<int> above(size_t(r.w + 1) * 3);
    for (int y = 0; y < r.h; ++y) {
        Pixel* to = out.at(r.x, r.y + y);
        int left[3]{}, corner[3]{};
        for (int x = 0; x < r.w; ++x) {
            int* up = above.data() + (x + 1) * 3;
            for (int c = 0; c < 3; ++c) {
                const int guess = std::clamp(left[c] + up[c] - corner[c], 0, 255);
                corner[c] = up[c];
                up[c] = left[c] = (guess + *in++) & 255;
            }
            to[x] = Pixel(left[0] << 16 | left[1] << 8 | left[2]);
        }
    }
}
void ungradient(const Byte* in, Framebuffer& out, const Rect& r, const Converter& converter) {
    if (converter.native()) return ungradient(in, out, r);
    const Format& f = converter.from();
    const int max[3]{int(f.red), int(f.green), int(f.blue)}, shift[3]{f.rs, f.gs, f.bs};
    std::vector<int> above(size_t(r.w + 1) * 3);
    for (int y = 0; y < r.h; ++y) {
        Pixel* to = out.at(r.x, r.y + y);
        int left[3]{}, corner[3]{};
        for (int x = 0; x < r.w; ++x, in += f.size()) {
            const int value = f.bits == 8 ? in[0] : in[0] | in[1] << 8;
            int* up = above.data() + (x + 1) * 3;
            int result = 0;
            for (int c = 0; c < 3; ++c) {
                const int guess = std::clamp(left[c] + up[c] - corner[c], 0, max[c]);
                corner[c] = up[c];
                up[c] = left[c] = (guess + (value >> shift[c])) & max[c];
                result |= left[c] << shift[c];
            }
            const Byte bytes[4]{Byte(result), Byte(result >> 8)};
            to[x] = converter.pixel(bytes);
        }
    }
}
} // namespace slate
