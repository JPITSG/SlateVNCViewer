#include "damage.hpp"
#include <bit>

namespace slate {
// Copying this many pixels takes about as long as starting one more copy.
constexpr std::int64_t cheap = 4096;

void Damage::add(Rect r) {
    if (r.empty()) return;
    around = unite(around, r);
    if (coarse) return mark(r);
    for (size_t i = 0; i < list.size();) {
        const Rect both = unite(list[i], r);
        if (both.area() > list[i].area() + r.area() + cheap) {
            ++i;
            continue;
        }
        // The larger rectangle can touch others in turn.
        r = both;
        list[i] = list.back();
        list.pop_back();
        i = 0;
    }
    list.push_back(r);
    if (list.size() <= exact) return;
    coarse = true;
    grid.resize(size_t(words) * (side / cellH));
    for (auto& part : list)
        mark(part);
}
void Damage::mark(const Rect& r) {
    const int left = r.x / cellW, right = (r.right() - 1) / cellW, from = r.y / cellH,
              to = (r.bottom() - 1) / cellH;
    for (int word = left / 64; word <= right / 64; ++word) {
        const int first = std::max(left - word * 64, 0), last = std::min(right - word * 64, 63);
        const std::uint64_t bits = ~0ull << first & ~0ull >> (63 - last);
        for (int y = from; y <= to; ++y)
            grid[size_t(y * words + word)] |= bits;
    }
    top = std::min(top, from);
    bottom = std::max(bottom, to + 1);
}
// Turns the cells into rectangles.
void Damage::collect() {
    list.clear();
    size_t above = 0; // The first rectangle that ends where the current line begins.
    for (int y = top; y < bottom; ++y) {
        const size_t start = list.size();
        for (int word = 0; word < words; ++word)
            for (std::uint64_t bits = grid[size_t(y * words + word)]; bits;) {
                const int first = std::countr_zero(bits), count = std::countr_one(bits >> first);
                bits = first + count == 64 ? 0 : bits >> (first + count) << (first + count);
                const int x = (word * 64 + first) * cellW, w = count * cellW;
                // One copy across a small gap is faster than two.
                if (list.size() > start && (x - list.back().right()) * cellH <= cheap)
                    list.back().w = x + w - list.back().x;
                else
                    list.push_back({x, y * cellH, w, cellH});
            }
        // The same cells as in the line above make its rectangles taller.
        const size_t count = list.size() - start;
        bool same = count == start - above;
        for (size_t i = 0; same && i < count; ++i)
            same = list[above + i].x == list[start + i].x && list[above + i].w == list[start + i].w;
        if (!same) {
            above = start;
            continue;
        }
        list.resize(start);
        for (size_t i = above; i < start; ++i)
            list[i].h += cellH;
    }
    for (auto& r : list)
        r = intersect(r, around);
}
std::span<const Rect> Damage::rects() {
    if (coarse) collect();
    return list;
}
void Damage::clear() {
    if (coarse) std::fill(grid.begin() + top * words, grid.begin() + bottom * words, 0);
    top = side / cellH;
    bottom = 0;
    coarse = false;
    around = {};
    list.clear();
}
} // namespace slate
