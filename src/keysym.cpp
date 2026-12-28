#include "keysym.hpp"
#include <algorithm>
#include <iterator>

namespace slate {
namespace {
struct Pair {
    std::uint16_t character, symbol;
};
constexpr Pair table[]{
#include "keysym_table.inc"
};
} // namespace
std::uint32_t keysym(std::uint32_t c) {
    // Control characters and halves of a character that UTF-16 splits have no name.
    if (c < 32 || (c >= 127 && c < 160) || (c >= 0xd800 && c < 0xe000) || c > 0x10ffff) return 0;
    if (c < 256) return c;
    const auto* it = std::lower_bound(std::begin(table), std::end(table), c,
                                      [](const Pair& p, std::uint32_t value) { return p.character < value; });
    if (it != std::end(table) && it->character == c) return it->symbol;
    return 0x01000000 | c;
}
std::uint32_t deadKeysym(std::uint32_t accent) {
    constexpr struct {
        std::uint32_t accent, symbol;
    } dead[]{{'`', 0xfe50},   {0xb4, 0xfe51},  {'\'', 0xfe51},   {'^', 0xfe52},   {'~', 0xfe53},
             {0xaf, 0xfe54},  {0x2d8, 0xfe55}, {0x2d9, 0xfe56},  {0xa8, 0xfe57},  {'"', 0xfe57},
             {0xb0, 0xfe58},  {0x2da, 0xfe58}, {0x2dd, 0xfe59},  {0x2c7, 0xfe5a}, {0xb8, 0xfe5b},
             {0x2db, 0xfe5c}, {0x37a, 0xfe5d}, {0x309b, 0xfe5e}, {0x309c, 0xfe5f}};
    for (auto& d : dead)
        if (d.accent == accent) return d.symbol;
    return 0;
}
} // namespace slate
