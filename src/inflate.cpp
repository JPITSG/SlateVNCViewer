#include "inflate.hpp"
#include "reader.hpp"
#include <zlib.h>

namespace slate {
struct Inflater::State {
    z_stream z{};
    State() {
        if (inflateInit(&z) != Z_OK) throw std::bad_alloc();
    }
    ~State() { inflateEnd(&z); }
};
Inflater::Inflater() = default;
Inflater::~Inflater() = default;
void Inflater::reset() {
    if (state) inflateReset(&state->z);
}
void Inflater::exact(View in, Byte* out, size_t size) {
    if (!state) state = std::make_unique<State>();
    z_stream& z = state->z;
    z.next_in = const_cast<Byte*>(in.data());
    z.avail_in = uInt(in.size());
    z.next_out = out;
    z.avail_out = uInt(size);
    while (z.avail_out) {
        const int result = inflate(&z, Z_SYNC_FLUSH);
        if (result != Z_OK && !(result == Z_STREAM_END && !z.avail_out))
            throw Violation("The server sent damaged compressed data");
    }
    // The end of a flushed block can follow the last pixel. The next rectangle
    // continues after it.
    Byte spare[64];
    while (z.avail_in) {
        z.next_out = spare;
        z.avail_out = sizeof(spare);
        const uInt before = z.avail_in;
        if (inflate(&z, Z_SYNC_FLUSH) != Z_OK || z.avail_in == before) break;
    }
}
size_t Inflater::all(View in, Bytes& out, size_t limit) {
    if (!state) state = std::make_unique<State>();
    z_stream& z = state->z;
    z.next_in = const_cast<Byte*>(in.data());
    z.avail_in = uInt(in.size());
    size_t used = 0;
    if (out.size() < 64 * 1024) out.resize(64 * 1024);
    for (;;) {
        if (used == out.size()) {
            if (used >= limit) throw Violation("The server sent too much compressed data");
            out.resize(out.size() * 2);
        }
        z.next_out = out.data() + used;
        z.avail_out = uInt(out.size() - used);
        const int result = inflate(&z, Z_SYNC_FLUSH);
        used = out.size() - z.avail_out;
        if (result == Z_STREAM_END || (result == Z_BUF_ERROR && !z.avail_in)) break;
        if (result != Z_OK) throw Violation("The server sent damaged compressed data");
        if (!z.avail_in && z.avail_out) break;
    }
    return used;
}
Bytes deflate(View in) {
    uLongf size = compressBound(uLong(in.size()));
    Bytes out(size);
    if (compress2(out.data(), &size, in.data(), uLong(in.size()), 6) != Z_OK) throw std::bad_alloc();
    out.resize(size);
    return out;
}
} // namespace slate
