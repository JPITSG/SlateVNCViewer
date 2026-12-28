#pragma once
#include "geometry.hpp"
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

namespace slate {
// The connection ended, or the user ended it.
struct Closed : std::runtime_error {
    using runtime_error::runtime_error;
};
// The server sent something that breaks the protocol.
struct Violation : std::runtime_error {
    using runtime_error::runtime_error;
};

class Source {
  public:
    virtual ~Source() = default;
    // Waits for at least one byte. Throws Closed when there will not be any.
    virtual size_t read(Byte* to, size_t max) = 0;
    // Throws Closed when nobody needs what already arrived.
    virtual void check() {}
};

// Reads numbers and blocks. Large blocks go straight to where they are needed.
class Reader {
    Source& source;
    static constexpr size_t capacity = 256 * 1024;
    std::unique_ptr<Byte[]> buffer{new Byte[capacity]};
    size_t begin = 0, end = 0;
    std::uint64_t count = 0;
    void fill(size_t n) {
        if (capacity - begin < n) {
            std::memmove(buffer.get(), buffer.get() + begin, end - begin);
            end -= begin;
            begin = 0;
        }
        while (end - begin < n) {
            const size_t got = source.read(buffer.get() + end, capacity - end);
            end += got;
            count += got;
        }
    }

  public:
    explicit Reader(Source& s) : source(s) {}
    void check() { source.check(); }
    // Bytes that arrived already.
    size_t buffered() const { return end - begin; }
    std::uint64_t received() const { return count; }
    // The next bytes in one piece. The pointer is good until the next call.
    const Byte* take(size_t n) {
        if (begin == end) begin = end = 0;
        if (n > capacity) throw Violation("The server sent a field that is too long");
        if (end - begin < n) fill(n);
        const Byte* p = buffer.get() + begin;
        begin += n;
        return p;
    }
    // What arrived already, up to this many bytes. Waits for at least one.
    View some(size_t max) {
        if (begin == end) {
            begin = end = 0;
            fill(1);
        }
        const size_t n = std::min(max, end - begin);
        begin += n;
        return {buffer.get() + begin - n, n};
    }
    // Everything that arrived already, for someone else to read.
    View surrender() {
        const View rest{buffer.get() + begin, end - begin};
        begin = end;
        return rest;
    }
    Byte u8() { return *take(1); }
    unsigned u16() {
        const Byte* p = take(2);
        return unsigned(p[0] << 8 | p[1]);
    }
    std::uint32_t u32() {
        const Byte* p = take(4);
        return std::uint32_t(p[0]) << 24 | std::uint32_t(p[1]) << 16 | std::uint32_t(p[2]) << 8 | p[3];
    }
    std::int32_t s32() { return std::int32_t(u32()); }
    Rect rect() {
        const Byte* p = take(8);
        return {p[0] << 8 | p[1], p[2] << 8 | p[3], p[4] << 8 | p[5], p[6] << 8 | p[7]};
    }
    // The same for a block that goes elsewhere. Large ones skip the buffer.
    size_t part(Byte* to, size_t max) {
        if (begin == end && max >= 16 * 1024) {
            const size_t got = source.read(to, max);
            count += got;
            return got;
        }
        const View data = some(max);
        std::memcpy(to, data.data(), data.size());
        return data.size();
    }
    void read(Byte* to, size_t n) {
        for (size_t have = 0; have < n;)
            have += part(to + have, n - have);
    }
    void read(Bytes& to, size_t n) {
        to.resize(n);
        read(to.data(), n);
    }
    std::string text(size_t n) {
        std::string s(n, 0);
        read(reinterpret_cast<Byte*>(s.data()), n);
        return s;
    }
    void skip(size_t n) {
        while (n) {
            const size_t part = std::min(n, capacity);
            take(part);
            n -= part;
        }
    }
};

// Collects a message to send.
class Packet : public Bytes {
  public:
    Packet& u8(unsigned v) {
        push_back(Byte(v));
        return *this;
    }
    Packet& u16(unsigned v) { return u8(v >> 8).u8(v); }
    Packet& u32(std::uint32_t v) { return u16(v >> 16).u16(v & 0xffff); }
    Packet& bytes(View v) {
        insert(end(), v.begin(), v.end());
        return *this;
    }
    Packet& text(std::string_view s) { return bytes({reinterpret_cast<const Byte*>(s.data()), s.size()}); }
};
} // namespace slate
