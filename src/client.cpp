#include "client.hpp"
#include <bit>
#include <utility>

namespace slate {
namespace {
using namespace std::chrono_literals;
enum Pseudo : std::int32_t {
    XCursor = -240,
    RichCursor = -239,
    PointerPosition = -232,
    LastRect = -224,
    DesktopSize = -223,
    ScanCodeKeys = -258,
    LockState = -261,
    DesktopName = -307,
    ExtendedSize = -308,
    PowerControl = -309,
    Fences = -312,
    ContinuousUpdates = -313,
    AlphaCursor = -314,
    ExtendedButtons = -316,
    VmwareCursor = 0x574d5664,
    VmwareLocks = 0x574d5668,
    ExtendedClipboard = std::int32_t(0xc0a1e5ce)
};
constexpr std::uint32_t textFormat = 1, clipCaps = 1u << 24, clipRequest = 1u << 25, clipPeek = 1u << 26,
                        clipNotify = 1u << 27, clipProvide = 1u << 28;
// Common servers end the session if a message with text is longer than this.
constexpr size_t maxMessage = 1 << 20;
// Longer text only leaves when the server asks for it. Packing it takes a while, and
// this way it does not hold up the user interface.
constexpr size_t maxUnasked = 64 << 10;
constexpr std::uint32_t fenceRequest = 1u << 31;

std::string latinToUtf8(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (c == '\r') continue;
        if (c < 128)
            out += char(c);
        else {
            out += char(0xc0 | c >> 6);
            out += char(0x80 | (c & 63));
        }
    }
    return out;
}
std::string utf8ToLatin(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const auto c = static_cast<unsigned char>(s[i]);
        const size_t length = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
        if (length == 1)
            out += char(c);
        else if (length == 2 && c < 0xc4 && i + 1 < s.size())
            out += char((c & 3) << 6 | (s[i + 1] & 63));
        else
            out += '?';
        i += length;
    }
    return out;
}
std::uint32_t number(const Bytes& b) {
    return std::uint32_t(b[0]) << 24 | std::uint32_t(b[1]) << 16 | std::uint32_t(b[2]) << 8 | b[3];
}
double milliseconds(std::chrono::steady_clock::duration d) {
    return std::chrono::duration<double, std::milli>(d).count();
}
} // namespace

Client::Client(Viewer& v, Settings s)
    : viewer(v), settings(std::move(s)), quality(settings.quality), preferred(settings.encoding) {}
Client::~Client() = default;

void Client::cancel() {
    stop = true;
    std::lock_guard lock(guard);
    if (link) link->cancel();
}
void Client::run() {
    run(Socket::connect(settings.address, stop));
}
void Client::run(Socket socket) {
    {
        std::lock_guard lock(guard);
        link = std::make_unique<Link>(std::move(socket));
        if (stop) link->cancel();
    }
    struct End {
        Client& c;
        ~End() {
            c.active = false;
            // The window may show for hours why it ended. The server need not wait for that.
            c.link->raw().finish();
        }
    } end{*this};
    in = std::make_unique<Reader>(*link);
    const Session session =
        authenticate(*link, *in, viewer, settings.login, settings.address.host, settings.protection);
    wipe(settings.login.password); // Nothing needs it any more.
    initialize(session);
    loop();
}

void Client::initialize(const Session& session) {
    link->write(Packet().u8(settings.shared));
    width = int(in->u16());
    height = int(in->u16());
    if (!Framebuffer::allowed(width, height)) throw Violation("The remote screen is too large");
    const Byte* p = in->take(16);
    serverFormat = {p[0],
                    p[1],
                    p[2] != 0,
                    p[3] != 0,
                    unsigned(p[4] << 8 | p[5]),
                    unsigned(p[6] << 8 | p[7]),
                    unsigned(p[8] << 8 | p[9]),
                    p[10],
                    p[11],
                    p[12]};
    const std::uint32_t length = in->u32();
    if (length > 65536) throw Violation("The server sent a name that is too long");
    const std::string name = in->text(length);
    if (session.extended) {
        const unsigned server = in->u16(), client = in->u16(), kinds = in->u16();
        in->skip(2 + size_t(server + client + kinds) * 16);
    }
    screen.resize(width, height);
    format = settings.colors == Colors::Full        ? Format::native()
             : settings.colors == Colors::Thousands ? Format::high()
                                                    : Format::low();
    const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
    decoder = std::make_unique<Decoder>(*in, screen, std::clamp(cores / 2, 1u, 8u));
    decoder->format(format);

    // One write for everything, so the server can answer without another round trip.
    Packet out;
    if (format != serverFormat) {
        out.u32(0); // SetPixelFormat and padding.
        out.u8(unsigned(format.bits)).u8(unsigned(format.depth)).u8(format.big).u8(format.color);
        out.u16(format.red).u16(format.green).u16(format.blue);
        out.u8(unsigned(format.rs)).u8(unsigned(format.gs)).u8(unsigned(format.bs)).u8(0).u16(0);
    }
    encodings(out);
    request(out, false);
    active = true;
    link->write(out);
    viewer.connected(session, name);
    viewer.resized(width, height);
}

void Client::encodings(Packet& out) {
    Quality wanted;
    std::int32_t first;
    {
        std::lock_guard lock(guard);
        wanted = quality;
        first = preferred;
    }
    std::vector<std::int32_t> list{CopyRect};
    if (first >= 0) list.push_back(first);
    // Some servers prefer anything else to Raw, so it stands alone if the user wants it.
    if (first != Raw)
        for (std::int32_t e : {Tight, ZRLE, Zlib, Hextile, TRLE, CoRRE, RRE, Raw})
            if (e != first) list.push_back(e);
    list.insert(list.end(), {LastRect, AlphaCursor, VmwareCursor, RichCursor, XCursor, PointerPosition,
                             ExtendedSize, DesktopSize, DesktopName, Fences, ContinuousUpdates, ScanCodeKeys,
                             LockState, VmwareLocks, ExtendedButtons, PowerControl});
    if (settings.clipboard) list.push_back(ExtendedClipboard);
    const int fixed = wanted == Quality::High     ? 9
                      : wanted == Quality::Medium ? 6
                      : wanted == Quality::Low    ? 2
                                                  : jpeg;
    // Leaving out the JPEG quality keeps Tight lossless.
    if (wanted != Quality::Lossless && format.bits > 8) list.push_back(-32 + fixed);
    list.push_back(-256 + (wanted == Quality::Low ? 7 : wanted == Quality::Automatic ? level : 2));
    out.u8(2).u8(0).u16(unsigned(list.size()));
    for (auto e : list)
        out.u32(std::uint32_t(e));
}
void Client::request(Packet& out, bool incremental) {
    out.u8(3).u8(incremental).u16(0).u16(0).u16(unsigned(width)).u16(unsigned(height));
}
void Client::stream(Packet& out, bool on) {
    out.u8(150).u8(on).u16(0).u16(0).u16(unsigned(width)).u16(unsigned(height));
    streaming = on;
}

void Client::loop() {
    decoder->arrived = [this](const Rect& r) { changed(r); };
    link->pause = [this] {
        if (between && again) present();
        prepare();
    };
    link->drained = [this] { settlePointer(); };
    link->idle = [this] {
        changed({});
        timers();
    };
    for (;;) {
        between = true;
        timers();
        const int type = in->u8();
        between = false;
        link->patience = 60;
        switch (type) {
        case 0:
            update();
            break;
        case 1: // Colors for a palette, which this viewer never asks for.
            in->skip(3);
            in->skip(in->u16() * size_t(6));
            break;
        case 2:
            viewer.bell();
            break;
        case 3:
            serverText();
            break;
        case 150: {
            // The first one says that the server can send updates on its own.
            Packet out;
            if (!canStream.exchange(true)) {
                if (!hidden) stream(out, true);
            } else if (stopped)
                --stopped; // The answer to a request from show().
            else {
                streaming = false;
                if (!hidden) request(out, true);
            }
            link->write(out);
            break;
        }
        case 248:
            fence();
            break;
        case 250: {
            in->skip(1);
            in->skip(1);
            const auto answer = in->u8();
            if (answer == 1) {
                restartable = true;
                viewer.abilities();
            } else if (!answer && powering.exchange(false))
                viewer.log("The server refused to restart or shut down");
            break;
        }
        default:
            throw Violation("The server sent an unknown message (type " + std::to_string(type) + ")");
        }
    }
}
// What is due now, and how long reading may wait until something else is.
void Client::timers() {
    const auto now = Clock::now();
    if (fences && !hidden && now >= nextPing) ping();
    if (!between) return;
    if (streaming || hidden)
        pace = {};
    else if (pace.due(milliseconds(now.time_since_epoch())))
        ask();
    link->patience = pace.patience(milliseconds(now.time_since_epoch()), fences && !hidden ? 1000 : -1);
}
void Client::ask() {
    Packet out;
    request(out, true);
    link->write(out);
    pace.asked(milliseconds(Clock::now().time_since_epoch()));
}

void Client::update() {
    updateStarted = lastShown = Clock::now();
    updateBytes = in->received() - in->buffered();
    in->skip(1);
    const unsigned count = in->u16();
    // Ask for the next update before decoding this one, so the server never waits.
    if (!streaming && !hidden && pace.answered(milliseconds(updateStarted.time_since_epoch()))) ask();
    for (unsigned i = 0; i < count; ++i) {
        in->check(); // A few bytes can mean a lot of work, and thousands of them may have arrived.
        const Rect r = in->rect();
        const std::int32_t encoding = in->s32();
        if (encoding == LastRect) break;
        switch (encoding) {
        case RichCursor:
        case XCursor:
            plainCursor(r, encoding == XCursor);
            continue;
        case AlphaCursor:
            alphaCursor(r);
            continue;
        case VmwareCursor:
            vmwareCursor(r);
            continue;
        case PointerPosition:
            viewer.pointerMoved(r.x, r.y);
            continue;
        case DesktopSize:
            resizeTo(r.w, r.h);
            continue;
        case ExtendedSize:
            screenLayout(r);
            continue;
        case DesktopName: {
            const std::uint32_t length = in->u32();
            if (length > 65536) throw Violation("The server sent a name that is too long");
            viewer.renamed(in->text(length));
            continue;
        }
        case ScanCodeKeys:
            scanCodes = true;
            continue;
        case LockState:
            locks = in->u8() & 7;
            continue;
        case VmwareLocks:
            locks = int(in->u32() & 7);
            continue;
        case ExtendedButtons:
            moreButtons = true;
            continue;
        }
        changed(decoder->rectangle(r, encoding, i + 1 == count));
        if (encoding != CopyRect) lastEncoding = encoding;
        rectangles.fetch_add(1, std::memory_order_relaxed);
        pixelCount.fetch_add(std::uint64_t(r.area()), std::memory_order_relaxed);
    }
    const auto arrived = Clock::now();
    pace.took(milliseconds(arrived.time_since_epoch()), milliseconds(arrived - updateStarted));
    present();
    ++updates;
    const auto now = Clock::now();
    decodeTime = decodeTime * 0.9 + milliseconds(now - updateStarted) * 0.1;
    const std::uint64_t bytes = in->received() - in->buffered() - updateBytes;
    tune(bytes, std::chrono::duration<double>(arrived - updateStarted).count());
}
// A slow update appears piece by piece.
void Client::changed(const Rect& r) {
    damage.add(r);
    unseen += r.area();
    if ((ready || !damage.empty()) && Clock::now() - lastShown > 60ms) present();
}
// Hands over large parts while the rest is on its way, so there is less to do at the end.
void Client::prepare() {
    if (unseen < 128 * 1024 || !decoder->finished()) return;
    viewer.prepared(screen, damage.rects());
    damage.clear();
    unseen = 0;
    ready = true;
}
void Client::present() {
    decoder->finish();
    if (again.exchange(false)) damage.add({0, 0, screen.width(), screen.height()});
    if (damage.empty() && !ready) return;
    viewer.updated(screen, damage.rects());
    damage.clear();
    unseen = 0;
    ready = false;
    lastShown = Clock::now();
}
// Picks a JPEG quality that suits the network, unless the user chose one.
void Client::tune(std::uint64_t bytes, double seconds) {
    if (bytes < 32 * 1024 || seconds < 0.0005) return;
    const double now = double(bytes) * 8 / seconds / 1e6;
    bandwidth = bandwidth ? bandwidth * 0.75 + now * 0.25 : now;
    bandwidthShown = bandwidth;
    // Changing back needs a clear improvement, or the quality would flicker.
    auto pick = [&](double margin) {
        return bandwidth > 16 * margin ? 8 : bandwidth > 3 * margin ? 6 : bandwidth > 1 * margin ? 4 : 2;
    };
    const int low = pick(1), high = pick(1.5);
    const int next = low < jpeg ? low : high > jpeg ? high : jpeg;
    if (next == jpeg) return;
    const bool better = next > jpeg;
    jpeg = next;
    level = next >= 6 ? 2 : 6;
    {
        std::lock_guard lock(guard);
        if (quality != Quality::Automatic) return;
    }
    Packet out;
    encodings(out);
    if (better && !hidden) request(out, false);
    link->write(out);
}

void Client::resizeTo(int w, int h) {
    if (!Framebuffer::allowed(w, h)) throw Violation("The remote screen is too large");
    if (w == screen.width() && h == screen.height()) return;
    present();
    screen.resize(w, h);
    width = w;
    height = h;
    viewer.resized(w, h);
    Packet out;
    if (streaming) stream(out, true);
    request(out, false);
    link->write(out);
}
void Client::screenLayout(const Rect& r) {
    const int count = in->u8();
    in->skip(3);
    std::vector<Screen> list;
    for (int i = 0; i < count; ++i) {
        const std::uint32_t id = in->u32();
        const Rect area = in->rect();
        list.push_back({id, area, in->u32()});
    }
    const int reason = r.x, result = r.y;
    {
        std::lock_guard lock(guard);
        screens = std::move(list);
    }
    if (!resizable.exchange(true)) viewer.abilities();
    if (reason == 1 && result) {
        // The server keeps its size.
        const char* why = result == 1   ? "The server does not let viewers change its screen size"
                          : result == 2 ? "The server has no memory for that screen size"
                                        : "The server does not support that screen size";
        viewer.log(why);
        if (result == 1) {
            resizable = false;
            viewer.abilities();
        }
        return;
    }
    resizeTo(r.w, r.h);
}

void Client::plainCursor(const Rect& r, bool bitmap) {
    if (r.w > 1024 || r.h > 1024) throw Violation("The server sent a pointer that is too large");
    CursorShape shape{r.w, r.h, r.x, r.y, std::vector<Pixel>(size_t(r.area()))};
    const size_t stride = size_t(r.w + 7) / 8;
    if (!r.empty()) {
        if (bitmap) {
            const Byte* p = in->take(6);
            const Pixel front = Pixel(p[0] << 16 | p[1] << 8 | p[2]),
                        back = Pixel(p[3] << 16 | p[4] << 8 | p[5]);
            for (int y = 0; y < r.h; ++y)
                expandBits(in->take(stride), &shape.pixels[size_t(y * r.w)], r.w, back, front);
        } else {
            const Converter& c = decoder->converter();
            for (int y = 0; y < r.h; ++y)
                c.line(in->take(size_t(r.w * c.size())), &shape.pixels[size_t(y * r.w)], r.w);
        }
        for (int y = 0; y < r.h; ++y) {
            const Byte* mask = in->take(stride);
            for (int x = 0; x < r.w; ++x) {
                Pixel& pixel = shape.pixels[size_t(y * r.w + x)];
                pixel = mask[x / 8] >> (7 - x % 8) & 1 ? pixel | 0xff000000 : 0;
            }
        }
    }
    viewer.cursor(shape);
}
void Client::alphaCursor(const Rect& r) {
    if (r.w > 1024 || r.h > 1024) throw Violation("The server sent a pointer that is too large");
    if (in->s32() != Raw) throw Violation("The server sent an unknown kind of pointer");
    CursorShape shape{r.w, r.h, r.x, r.y, std::vector<Pixel>(size_t(r.area()))};
    for (auto& pixel : shape.pixels) {
        const Byte* p = in->take(4);
        const unsigned a = p[3];
        auto straight = [a](unsigned c) { return a ? std::min(255u, (c * 255 + a / 2) / a) : 0; };
        pixel = a << 24 | straight(p[0]) << 16 | straight(p[1]) << 8 | straight(p[2]);
    }
    viewer.cursor(shape);
}
void Client::vmwareCursor(const Rect& r) {
    if (r.w > 1024 || r.h > 1024) throw Violation("The server sent a pointer that is too large");
    const Byte kind = in->u8();
    if (kind > 1) throw Violation("The server sent an unknown kind of pointer");
    in->skip(1);
    CursorShape shape{r.w, r.h, r.x, r.y, std::vector<Pixel>(size_t(r.area()))};
    if (kind == 1) {
        for (auto& pixel : shape.pixels) {
            const Byte* p = in->take(4);
            pixel = Pixel(p[3]) << 24 | Pixel(p[0]) << 16 | Pixel(p[1]) << 8 | p[2];
        }
    } else if (!r.empty()) {
        const Converter& c = decoder->converter();
        std::vector<Pixel> keep(shape.pixels.size());
        for (int y = 0; y < r.h; ++y)
            c.line(in->take(size_t(r.w * c.size())), &keep[size_t(y * r.w)], r.w);
        for (int y = 0; y < r.h; ++y)
            c.line(in->take(size_t(r.w * c.size())), &shape.pixels[size_t(y * r.w)], r.w);
        for (size_t i = 0; i < keep.size(); ++i) {
            const Pixel mask = keep[i] & 0xffffff, color = shape.pixels[i] & 0xffffff;
            // Inverting pixels needs the screen below. Black is the closest color.
            shape.pixels[i] = mask == 0 ? 0xff000000 | color : color ? 0xff000000 : 0;
        }
    }
    viewer.cursor(shape);
}

void Client::fence() {
    in->skip(3);
    const std::uint32_t flags = in->u32();
    const unsigned size = in->u8();
    if (size > 64) throw Violation("The server sent a fence that is too long");
    const Byte* p = in->take(size);
    const Bytes payload(p, p + size);
    if (flags & fenceRequest) {
        fences = true;
        // Everything before the fence is on the screen, since updates finish in turn.
        Packet out;
        out.u32(248u << 24).u32(flags & 7).u8(size).bytes(payload);
        link->write(out);
        return;
    }
    if (size == 8) {
        std::int64_t sent;
        std::memcpy(&sent, payload.data(), 8);
        const std::int64_t now = Clock::now().time_since_epoch().count();
        if (sent <= 0 || sent > now) return; // No answer to a ping from here.
        const double took = milliseconds(Clock::duration(now - sent));
        // A delay behind a large update is over soon, so the number falls faster than it rises.
        const double share = latency < 0 ? 1 : took < latency ? 0.8 : 0.3;
        latency = latency * (1 - share) + took * share;
        nextPing = Clock::now() + 1s;
    }
}
void Client::ping() {
    nextPing = Clock::now() + 10s; // Unless the answer comes first.
    const auto now =
        std::bit_cast<std::array<Byte, 8>>(std::int64_t(Clock::now().time_since_epoch().count()));
    link->write(Packet().u32(248u << 24).u32(fenceRequest).u8(8).bytes(now));
}

void Client::serverText() {
    in->skip(3);
    const std::int32_t size = in->s32();
    if (size < 0) return extendedText(std::uint32_t(-std::int64_t(size)));
    if (size_t(size) > maxText || !settings.clipboard) return skipText(size_t(size));
    viewer.copied(latinToUtf8(in->text(size_t(size))));
}
void Client::skipText(size_t size) {
    in->skip(size);
    if (settings.clipboard) viewer.log("The text on the server's clipboard is too long");
}
void Client::extendedText(std::uint32_t size) {
    if (size < 4) throw Violation("The server sent a damaged clipboard");
    const std::uint32_t flags = in->u32();
    size -= 4;
    if (size > maxText) return skipText(size);
    Bytes data;
    in->read(data, size);
    if (!settings.clipboard) return;
    Packet out;
    auto header = [&](std::uint32_t bits) { out.u32(6u << 24).u32(std::uint32_t(-4)).u32(bits); };
    if (flags & clipCaps) {
        // Sizes follow for each format, text first.
        clipboardLimit = flags & textFormat && data.size() >= 4 ? number(data) : 0;
        clipboardFlags = flags;
        out.u32(6u << 24).u32(std::uint32_t(-8));
        out.u32(clipCaps | clipRequest | clipPeek | clipNotify | clipProvide | textFormat).u32(0);
    } else if (flags & clipNotify) {
        if (flags & textFormat) header(clipRequest | textFormat);
    } else if (flags & (clipRequest | clipPeek)) {
        std::shared_ptr<const std::string> text;
        {
            std::lock_guard lock(guard);
            text = outgoing;
        }
        if (flags & clipPeek)
            header(clipNotify | (text->empty() ? 0 : textFormat));
        else if (flags & textFormat && !settings.viewOnly && !provideText(out, *text))
            viewer.log("The text on the clipboard is too long for the server");
    } else if (flags & clipProvide && flags & textFormat) {
        Bytes text;
        const size_t most = maxText + 5; // With its length and the zero at the end.
        const size_t used = Inflater().all(data, text, most);
        if (used > most) return skipText(0);
        if (used < 4) throw Violation("The server sent a damaged clipboard");
        const size_t length = std::min<size_t>(number(text), used - 4);
        std::string s(text.begin() + 4, text.begin() + 4 + std::ptrdiff_t(length));
        s.resize(std::min(s.size(), s.find('\0')));
        std::erase(s, '\r');
        viewer.copied(s);
    }
    link->write(out);
}
bool Client::provideText(Packet& out, const std::string& text) {
    std::string windows;
    windows.reserve(text.size() + 64);
    for (char c : text) {
        if (c == '\n') windows += '\r';
        windows += c;
    }
    windows += '\0';
    Packet plain;
    plain.u32(std::uint32_t(windows.size())).text(windows);
    const Bytes packed = deflate(plain);
    if (packed.size() + 4 > maxMessage) return false;
    out.u32(6u << 24).u32(std::uint32_t(-std::int64_t(packed.size() + 4))).u32(clipProvide | textFormat);
    out.bytes(packed);
    return true;
}
bool Client::copy(const std::string& text) {
    if (!active || !settings.clipboard || settings.viewOnly) return true;
    if (text.size() > maxText) return false;
    Packet out;
    const std::uint32_t flags = clipboardFlags;
    const bool notify = flags & clipNotify;
    if (flags & clipProvide && text.size() * 2 <= clipboardLimit && (text.size() <= maxUnasked || !notify)) {
        if (!provideText(out, text)) return false;
    } else if (notify)
        out.u32(6u << 24).u32(std::uint32_t(-4)).u32(clipNotify | textFormat);
    else {
        const std::string latin = utf8ToLatin(text);
        if (latin.size() > maxMessage) return false;
        out.u32(6u << 24).u32(std::uint32_t(latin.size())).text(latin);
    }
    {
        auto next = std::make_shared<const std::string>(text);
        std::lock_guard lock(guard);
        outgoing.swap(next);
    }
    link->write(out);
    return true;
}

void Client::pointer(int x, int y, unsigned mask) {
    if (!active || settings.viewOnly) return;
    std::lock_guard lock(guard);
    pointerX = std::clamp(x, 0, 65535);
    pointerY = std::clamp(y, 0, 65535);
    // Only the latest position matters while the network is behind.
    pointerWaits = mask == buttons && link->congested();
    buttons = mask;
    if (!pointerWaits) sendPointer();
}
// The network caught up, so the position that waited can leave.
void Client::settlePointer() {
    std::lock_guard lock(guard);
    if (std::exchange(pointerWaits, false)) sendPointer();
}
// Needs the lock, so the positions leave in turn.
void Client::sendPointer() {
    const bool extra = moreButtons && buttons >> 7;
    Packet out;
    out.u8(5).u8((buttons & 127) | (extra ? 128 : 0)).u16(unsigned(pointerX)).u16(unsigned(pointerY));
    if (extra) out.u8(buttons >> 7);
    link->write(out);
}
void Client::key(bool down, std::uint32_t keysym, std::uint32_t scanCode) {
    if (!active || settings.viewOnly) return;
    Packet out;
    // The server may announce scan codes while a key is down, which still goes up as it went down.
    if (scanCodes && scanCode && !named.count(keysym)) {
        out.u8(255).u8(0).u16(down).u32(keysym).u32(scanCode);
    } else if (keysym) {
        out.u8(4).u8(down).u16(0).u32(keysym);
        if (down)
            named.insert(keysym);
        else
            named.erase(keysym);
    }
    link->write(out);
}
void Client::refresh() {
    if (!active) return;
    Packet out;
    request(out, false);
    link->write(out);
}
void Client::repaint() {
    again = true;
    if (active) link->raw().wake();
}
void Client::show(bool visible) {
    if (hidden.exchange(!visible) == !visible || !active) return;
    Packet out;
    if (visible) {
        if (canStream) stream(out, true);
        // One more request than needed does no harm.
        request(out, true);
    } else if (streaming) {
        ++stopped;
        stream(out, false);
    }
    link->write(out);
}
void Client::prefer(Quality q, std::int32_t encoding) {
    {
        std::lock_guard lock(guard);
        quality = q;
        preferred = encoding;
    }
    if (!active) return;
    Packet out;
    encodings(out);
    link->write(out);
    refresh();
}
void Client::resize(int w, int h) {
    if (!active || !resizable || settings.viewOnly) return;
    w = std::clamp(w, 64, 16384);
    h = std::clamp(h, 64, 16384);
    Screen one{0, {}, 0};
    {
        std::lock_guard lock(guard);
        if (!screens.empty()) one = screens.front();
    }
    Packet out;
    out.u8(251).u8(0).u16(unsigned(w)).u16(unsigned(h)).u8(1).u8(0);
    out.u32(one.id).u16(0).u16(0).u16(unsigned(w)).u16(unsigned(h)).u32(one.flags);
    link->write(out);
}
void Client::power(Power action) {
    if (!active || !restartable || settings.viewOnly) return;
    powering = true;
    link->write(Packet().u8(250).u8(0).u8(1).u8(unsigned(action)));
}
Statistics Client::statistics() const {
    Statistics s;
    if (!active) return s;
    s.received = link->received();
    s.sent = link->transmitted();
    s.updates = updates;
    s.rectangles = rectangles;
    s.pixels = pixelCount;
    s.latency = latency >= 0 ? latency.load() : link->raw().roundTrip();
    s.decode = decodeTime;
    s.bandwidth = bandwidthShown;
    s.encoding = lastEncoding;
    s.pushed = streaming;
    return s;
}
} // namespace slate
