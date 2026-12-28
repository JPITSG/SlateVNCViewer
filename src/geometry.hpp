#pragma once
#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

namespace slate {
using Byte = std::uint8_t;
using Pixel = std::uint32_t; // 0x00RRGGBB. The top byte is undefined.
using Bytes = std::vector<Byte>;
using View = std::span<const Byte>;

struct Rect {
    int x = 0, y = 0, w = 0, h = 0;
    int right() const { return x + w; }
    int bottom() const { return y + h; }
    bool empty() const { return w <= 0 || h <= 0; }
    std::int64_t area() const { return empty() ? 0 : std::int64_t(w) * h; }
    bool contains(int px, int py) const { return px >= x && py >= y && px < right() && py < bottom(); }
    bool contains(const Rect& r) const {
        return r.x >= x && r.y >= y && r.right() <= right() && r.bottom() <= bottom();
    }
    bool operator==(const Rect&) const = default;
};
inline Rect intersect(const Rect& a, const Rect& b) {
    const int x = std::max(a.x, b.x), y = std::max(a.y, b.y);
    const Rect r{x, y, std::min(a.right(), b.right()) - x, std::min(a.bottom(), b.bottom()) - y};
    return r.empty() ? Rect{} : r;
}
inline bool overlap(const Rect& a, const Rect& b) {
    return !a.empty() && !b.empty() && a.x < b.right() && b.x < a.right() && a.y < b.bottom() &&
           b.y < a.bottom();
}
inline Rect unite(const Rect& a, const Rect& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    const int x = std::min(a.x, b.x), y = std::min(a.y, b.y);
    return {x, y, std::max(a.right(), b.right()) - x, std::max(a.bottom(), b.bottom()) - y};
}

// The parts of the screen that changed. Joins rectangles when that adds little,
// so a busy update never costs more to show than it did to decode.
class Damage {
    std::vector<Rect> list;

  public:
    static constexpr size_t limit = 32;
    void add(Rect r) {
        if (r.empty()) return;
        for (size_t i = 0; i < list.size(); ++i) {
            const Rect both = unite(list[i], r);
            if (both.area() > list[i].area() + r.area() + 1024) continue;
            // The larger rectangle can touch others in turn.
            r = both;
            list[i] = list.back();
            list.pop_back();
            i = size_t(-1);
        }
        list.push_back(r);
        if (list.size() <= limit) return;
        size_t first = 0, second = 1;
        std::int64_t least = INT64_MAX;
        for (size_t i = 0; i < list.size(); ++i)
            for (size_t j = i + 1; j < list.size(); ++j) {
                const auto extra = unite(list[i], list[j]).area() - list[i].area() - list[j].area();
                if (extra < least) {
                    least = extra;
                    first = i;
                    second = j;
                }
            }
        list[first] = unite(list[first], list[second]);
        list[second] = list.back();
        list.pop_back();
    }
    void clear() { list.clear(); }
    bool empty() const { return list.empty(); }
    std::span<const Rect> rects() const { return list; }
    Rect bounds() const {
        Rect all;
        for (auto& r : list)
            all = unite(all, r);
        return all;
    }
};
} // namespace slate
