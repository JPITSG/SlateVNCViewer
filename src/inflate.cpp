#include "inflate.hpp"
#include "reader.hpp"
#include <zlib.h>

namespace slate {
struct Inflater::State {
    z_stream z{};
    State() {
        if (inflateInit(&z) != Z_OK) throw std::bad_alloc();
        inflateValidate(&z, 0); // The checksum would come at the end of the stream, which never ends.
    }
    ~State() { inflateEnd(&z); }
};
Inflater::Inflater() = default;
Inflater::~Inflater() = default;
void Inflater::reset() {
    if (state) inflateReset(&state->z);
}
void Inflater::feed(View in) {
    if (!state) state = std::make_unique<State>();
    state->z.next_in = const_cast<Byte*>(in.data());
    state->z.avail_in = uInt(in.size());
}
size_t Inflater::expand(Byte* out, size_t size) {
    z_stream& z = state->z;
    z.next_out = out;
    z.avail_out = uInt(size);
    while (z.avail_out) {
        const int result = inflate(&z, Z_SYNC_FLUSH);
        if (result == Z_STREAM_END || result == Z_BUF_ERROR) break;
        if (result != Z_OK) throw Violation("The server sent damaged compressed data");
        if (!z.avail_in) break;
    }
    return size - z.avail_out;
}
void Inflater::rest() {
    z_stream& z = state->z;
    Byte spare[256];
    for (int left = 256; z.avail_in; --left) {
        if (!left) throw Violation("The server sent too much compressed data");
        z.next_out = spare;
        z.avail_out = sizeof(spare);
        const uInt before = z.avail_in;
        if (inflate(&z, Z_SYNC_FLUSH) != Z_OK || z.avail_in == before) break;
    }
    z.avail_in = 0;
}
void Inflater::exact(View in, Byte* out, size_t size) {
    feed(in);
    if (expand(out, size) != size) throw Violation("The server sent damaged compressed data");
    rest();
}
size_t Inflater::all(View in, Bytes& out, size_t limit) {
    feed(in);
    if (out.size() < 64 * 1024) out.resize(64 * 1024);
    for (size_t used = 0;;) {
        const size_t room = out.size() - used, n = expand(out.data() + used, room);
        used += n;
        if (n < room || used > limit) return used;
        out.resize(out.size() * 2);
    }
}
Bytes deflate(View in) {
    uLongf size = compressBound(uLong(in.size()));
    Bytes out(size);
    if (compress2(out.data(), &size, in.data(), uLong(in.size()), 6) != Z_OK) throw std::bad_alloc();
    out.resize(size);
    return out;
}
} // namespace slate
