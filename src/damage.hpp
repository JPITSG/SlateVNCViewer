#pragma once
#include "geometry.hpp"

namespace slate {
// The parts of the screen that changed. A few stay as they are. More of them snap to a
// grid, so a busy update never takes longer to track and to show than it did to decode.
class Damage {
    static constexpr int cellW = 64, cellH = 16, side = 32768, words = side / cellW / 64;
    std::vector<Rect> list;
    std::vector<std::uint64_t> grid;    // A bit for each cell.
    int top = side / cellH, bottom = 0; // The lines of the grid in use.
    bool coarse = false;
    Rect around; // Everything.
    void mark(const Rect&);
    void collect();

  public:
    static constexpr size_t exact = 32;
    void add(Rect);
    void clear();
    bool empty() const { return around.empty(); }
    // They never overlap in a way that costs more than a separate copy would.
    std::span<const Rect> rects();
};
} // namespace slate
