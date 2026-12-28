#pragma once
#include "damage.hpp"
#include "decoder.hpp"
#include "pace.hpp"
#include "security.hpp"
#include <chrono>
#include <set>

namespace slate {
enum class Quality { Automatic, Lossless, High, Medium, Low };
enum class Colors { Full, Thousands, Few };

struct Settings {
    Address address;
    Credentials login;
    Protection protection = Protection::Automatic;
    bool shared = true, viewOnly = false, clipboard = true;
    Quality quality = Quality::Automatic;
    Colors colors = Colors::Full;
    std::int32_t encoding = -1; // The preferred one, or -1 for automatic.
};

struct CursorShape {
    int w = 0, h = 0, x = 0, y = 0; // Size and hot spot.
    std::vector<Pixel> pixels;      // Straight ARGB.
};
struct Screen {
    std::uint32_t id;
    Rect area;
    std::uint32_t flags;
};
struct Statistics {
    std::uint64_t received = 0, sent = 0, updates = 0, rectangles = 0, pixels = 0;
    double latency = -1;  // Milliseconds for a message to the server and back.
    double decode = 0;    // Milliseconds from the start of an update to the screen, lately.
    double bandwidth = 0; // Megabits per second while the network was the limit.
    std::int32_t encoding = Raw;
    bool pushed = false; // The server sends updates without being asked for each.
};

// What the client reports. Every call comes from the thread inside run().
class Viewer : public Guard {
  public:
    virtual void connected(const Session&, const std::string& name) = 0;
    virtual void renamed(const std::string& name) = 0;
    virtual void resized(int width, int height) = 0;
    // Shows the changed parts. The image stays untouched until this returns.
    virtual void updated(const Framebuffer&, std::span<const Rect> changed) = 0;
    // Parts of a large update that are ready before the rest. updated() shows them later.
    virtual void prepared(const Framebuffer&, std::span<const Rect> changed) = 0;
    virtual void cursor(const CursorShape&) = 0;
    virtual void pointerMoved(int x, int y) = 0;      // By the server or another viewer.
    virtual void copied(const std::string& text) = 0; // UTF-8 with \n line ends.
    virtual void bell() = 0;
    virtual void abilities() = 0; // canResize() or canRestart() changed.
};

// One connection to a server. Everything but run() works from any thread and never waits.
class Client {
    using Clock = std::chrono::steady_clock;
    Viewer& viewer;
    Settings settings;
    std::unique_ptr<Link> link;
    std::unique_ptr<Reader> in;
    Framebuffer screen;
    std::unique_ptr<Decoder> decoder;
    Damage damage;             // What the viewer does not have yet.
    std::int64_t unseen = 0;   // About how many pixels that is.
    bool ready = false;        // It has parts that it does not show yet.
    std::atomic<bool> again{}; // It lost everything.
    Format format, serverFormat;
    std::atomic<bool> stop{}, active{}, hidden{};

    // What the server supports, as far as it has said.
    std::atomic<bool> fences{}, resizable{}, scanCodes{}, moreButtons{}, restartable{}, powering{};
    std::atomic<std::uint32_t> clipboardFlags{}, clipboardLimit{};
    std::atomic<int> locks{-1}; // Scroll, Num and Caps Lock at the server, or -1 if unknown.
    std::atomic<bool> streaming{}, canStream{};
    std::atomic<int> stopped{}; // Confirmations still to come after turning streaming off.
    std::atomic<int> width{}, height{};
    std::set<std::uint32_t> named; // Keys that went down without a scan code. Only for key().

    Mutex guard; // For the following, which the user interface changes.
    std::vector<Screen> screens;
    // Text that the server may ask for.
    std::shared_ptr<const std::string> outgoing = std::make_shared<const std::string>();
    unsigned buttons = 0;
    int pointerX = 0, pointerY = 0;
    bool pointerWaits = false; // For the network, which is behind.
    Quality quality{};
    std::int32_t preferred = -1;

    int jpeg = 8, level = 2; // What automatic quality settled on.
    Clock::time_point updateStarted{}, lastShown{}, nextPing{};
    Pace pace;
    bool between = false; // Waiting for a message, not for the rest of one.
    std::uint64_t updateBytes = 0;
    double bandwidth = 0;
    std::atomic<double> latency{-1}, decodeTime{}, bandwidthShown{};
    std::atomic<std::uint64_t> updates{}, rectangles{}, pixelCount{};
    std::atomic<std::int32_t> lastEncoding{Raw};

    void initialize(const Session&);
    void loop();
    void timers();
    void ask();
    void update();
    void changed(const Rect&);
    void prepare();
    void present();
    void tune(std::uint64_t bytes, double seconds);
    void encodings(Packet&);
    void request(Packet&, bool incremental);
    void stream(Packet&, bool on);
    void resizeTo(int width, int height);
    void screenLayout(const Rect&);
    void plainCursor(const Rect&, bool bitmap);
    void alphaCursor(const Rect&);
    void vmwareCursor(const Rect&);
    void fence();
    void serverText();
    void skipText(size_t size); // It is too long, or nobody wants it.
    void extendedText(std::uint32_t size);
    bool provideText(Packet&, const std::string&); // False if it is too long.
    void ping();
    void settlePointer();
    void sendPointer();

  public:
    Client(Viewer&, Settings);
    ~Client();
    // Connects and handles everything the server sends until the connection ends,
    // which it reports by throwing Closed, Denied or Violation.
    void run();
    void run(Socket); // For a server that connected to this PC.
    void cancel();

    // Buttons are a bit each: left, middle, right, wheel up, down, left, right, back, forward.
    void pointer(int x, int y, unsigned buttons);
    void key(bool down, std::uint32_t keysym, std::uint32_t scanCode);
    int serverLocks() const { return locks; }
    bool usesScanCodes() const { return scanCodes; }
    // Offers text to the server. Returns false if it is too long for that.
    bool copy(const std::string& text);
    static constexpr size_t maxText = 16 << 20;
    void refresh();          // Asks the server for everything.
    void repaint();          // Hands over the whole image again, without the server.
    void show(bool visible); // Pauses updates while nobody can see them.
    void prefer(Quality, std::int32_t encoding);
    bool canResize() const { return resizable; }
    void resize(int width, int height);
    bool canRestart() const { return restartable; }
    enum class Power { ShutDown = 2, Restart = 3, Reset = 4 };
    void power(Power);
    Statistics statistics() const;
};
} // namespace slate
