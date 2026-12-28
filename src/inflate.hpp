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
    // Expands input to exactly this many bytes and consumes all of the input.
    void exact(View in, Byte* out, size_t size);
    // Expands everything that the input holds, up to the limit. Returns how many
    // bytes that is. The buffer only ever grows, so nothing gets cleared twice.
    size_t all(View in, Bytes& out, size_t limit);
};
Bytes deflate(View in); // A complete stream of its own.
} // namespace slate
