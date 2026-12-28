#include "scale.hpp"
#include <cstring>
#if defined(__x86_64__) || defined(_M_X64)
#define SLATE_X64
#include <emmintrin.h>
#endif

namespace slate {
namespace {
// The rows or columns of the picture that a row or column of the result covers.
struct Mix {
    int first, count;
    size_t weights;
};
struct Mixes {
    std::vector<Mix> list;
    std::vector<std::uint16_t> weights; // Always an even number for each, which add up to "one".

    Mixes(int from, int to, int begin, int end, int one) {
        list.reserve(size_t(end - begin));
        for (int i = begin; i < end; ++i) {
            // With this unit, pixels of both sides start and end at whole numbers.
            const std::int64_t start = std::int64_t(i) * from, stop = start + from;
            Mix m{int(start / to), 0, weights.size()};
            int before = 0;
            for (std::int64_t at = std::int64_t(m.first) * to; at < stop; at += to, ++m.count) {
                const int sum = int(((std::min(stop, at + to) - start) * one + from / 2) / from);
                weights.push_back(std::uint16_t(sum - before));
                before = sum;
            }
            if (m.count % 2) weights.push_back(0);
            list.push_back(m);
        }
    }
};
// The sums of the rows have 15 bits, and those of the columns 29.
constexpr int rowOne = 1 << 15, columnOne = 1 << 14, shift = 21, half = 1 << (shift - 1);

void add(const Byte* in, std::uint16_t* sums, int count, int weight) {
    int i = 0;
#ifdef SLATE_X64
    const __m128i zero = _mm_setzero_si128(), by = _mm_set1_epi16(short(weight));
    for (; i + 16 <= count; i += 16) {
        const __m128i bytes = _mm_loadu_si128(reinterpret_cast<const __m128i*>(in + i));
        auto* to = reinterpret_cast<__m128i*>(sums + i);
        const __m128i low = _mm_mulhi_epu16(_mm_unpacklo_epi8(zero, bytes), by),
                      high = _mm_mulhi_epu16(_mm_unpackhi_epi8(zero, bytes), by);
        _mm_storeu_si128(to, _mm_add_epi16(_mm_loadu_si128(to), low));
        _mm_storeu_si128(to + 1, _mm_add_epi16(_mm_loadu_si128(to + 1), high));
    }
#endif
    for (; i < count; ++i)
        sums[i] = std::uint16_t(sums[i] + (in[i] * weight >> 8));
}
Pixel blend(const std::uint16_t* sums, const std::uint16_t* weights, int count) {
#ifdef SLATE_X64
    __m128i sum = _mm_set1_epi32(half);
    for (int k = 0; k < count; k += 2) {
        const __m128i two = _mm_loadu_si128(reinterpret_cast<const __m128i*>(sums + k * 4));
        int pair;
        std::memcpy(&pair, weights + k, sizeof(pair));
        sum = _mm_add_epi32(
            sum, _mm_madd_epi16(_mm_unpacklo_epi16(two, _mm_srli_si128(two, 8)), _mm_set1_epi32(pair)));
    }
    sum = _mm_srai_epi32(sum, shift);
    sum = _mm_packs_epi32(sum, sum);
    return Pixel(_mm_cvtsi128_si32(_mm_packus_epi16(sum, sum)));
#else
    int sum[4]{half, half, half, half};
    for (int k = 0; k < count; ++k)
        for (int i = 0; i < 4; ++i)
            sum[i] += sums[k * 4 + i] * weights[k];
    return Pixel(sum[0] >> shift) | Pixel(sum[1] >> shift) << 8 | Pixel(sum[2] >> shift) << 16 |
           Pixel(sum[3] >> shift) << 24;
#endif
}
} // namespace

void scale(const Pixel* from, int w, int h, Pixel* to, int rowLength, const Rect& target, const Rect& part) {
    if (part.empty()) return;
    const Mixes rows(h, target.h, part.y - target.y, part.bottom() - target.y, rowOne),
        columns(w, target.w, part.x - target.x, part.right() - target.x, columnOne);
    const int left = columns.list.front().first,
              used = columns.list.back().first + columns.list.back().count - left;
    std::vector<std::uint16_t> sums;
    const Mix* before = nullptr;
    Pixel* out = to + std::ptrdiff_t(part.y) * rowLength + part.x;
    for (auto& m : rows.list) {
        if (before && before->first == m.first && before->count == 1 && m.count == 1)
            std::memcpy(out, out - rowLength, size_t(part.w) * 4);
        else {
            // One pixel more, because blend() reads two at once.
            sums.assign(size_t(used + 1) * 4, 0);
            for (int k = 0; k < m.count; ++k)
                add(reinterpret_cast<const Byte*>(from + std::ptrdiff_t(m.first + k) * w + left), sums.data(),
                    used * 4, rows.weights[m.weights + size_t(k)]);
            for (int x = 0; x < part.w; ++x) {
                const Mix& c = columns.list[size_t(x)];
                out[x] = blend(sums.data() + (c.first - left) * 4, &columns.weights[c.weights], c.count);
            }
        }
        before = &m;
        out += rowLength;
    }
}
} // namespace slate
