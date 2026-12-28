#pragma once
#include "controls.hpp"
#include "damage.hpp"
#include <atomic>
#include <thread>

namespace slate {
// Shows the remote screen in a child window, with Direct3D if there is a graphics card
// and with GDI otherwise. The network thread copies each update to the graphics card
// and presents it itself, so a frame never waits for the user interface.
class Surface {
  public:
    struct Layout {
        int w = 0, h = 0; // Of the window.
        Rect target;      // Where the remote screen goes. May be larger than the window.
        Color shade = 0;  // Around it.
        bool operator==(const Layout&) const = default;
    };
    // The remote pointer, for as long as this PC does not show it.
    struct Pointer {
        std::shared_ptr<const CursorShape> shape;
        int x = 0, y = 0;
    };
    // The callback comes from any thread when the graphics card does not work out. The
    // window then has to be replaced, because Windows does not let GDI draw in it anymore.
    explicit Surface(std::function<void()> trouble);
    ~Surface();
    void attach(HWND, bool gpu);
    void detach();
    void place(const Layout&);
    void show(const Pointer&);
    void refresh(); // Never waits, so the window stays responsive.
    void resize(int width, int height);
    void update(const Framebuffer&, std::span<const Rect>);
    void prepare(const Framebuffer&, std::span<const Rect>); // Shows with the next update().
    bool copy(Framebuffer&);                                 // What is on the screen.
    bool accelerated() const { return method == 1; }

  private:
    struct Gpu;
    struct Gdi;
    std::function<void()> trouble;
    Mutex guard;     // For what draws.
    Mutex wishGuard; // For what to draw.
    HWND window{};
    std::unique_ptr<Gpu> gpu;
    std::unique_ptr<Gdi> gdi;
    std::jthread starter;
    Layout wished;
    Pointer pointer;
    int width = 0, height = 0; // Of the remote screen.
    Damage fresh;              // Copied, but not drawn.
    enum { Moved = 1, Everything = 2 };
    std::atomic<int> wanted{}, method{}; // The first says what to draw besides changes.
    std::atomic<bool> failed{}, starting{}, begun{};
    void start(bool useGpu);
    bool store(const Framebuffer&, std::span<const Rect>);
    void draw(std::span<const Rect> changed, bool all);
    void fit();
    void fail();
    void settle();
};
} // namespace slate
