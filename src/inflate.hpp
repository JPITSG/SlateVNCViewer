#pragma once
#include "geometry.hpp"
#include <memory>
#include <string>

namespace slate {
// One compression stream. It keeps its history from one rectangle to the next.
class Inflater {
    struct State;
    std::unique_ptr<State> state;

  public:
    Inflater();
    ~Inflater();
    void reset();
    // Piece by piece: the input has to stay in place until all of it is used.
    void feed(View in);
    // Returns how many bytes it wrote. Fewer than asked for means that it needs more input.
    size_t expand(Byte* out, size_t size);
    // Uses up the input. The end of a flushed block can follow the last pixel, and the
    // next rectangle continues after it.
    void rest();
    // Expands input to exactly this many bytes and consumes all of the input.
    void exact(View in, Byte* out, size_t size);
    // Expands everything that the input holds. Returns how many bytes that is, or stops at some
    // number above the limit. The buffer only ever grows, so nothing gets cleared twice.
    size_t all(View in, Bytes& out, size_t limit);
};
Bytes deflate(View in); // A complete stream of its own.
} // namespace slate
