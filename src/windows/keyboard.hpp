#pragma once
#include "platform.hpp"
#include <map>
#include <set>

namespace slate {
// Turns keys pressed on this PC into the ones that VNC knows.
class Keyboard {
  public:
    using Send = std::function<void(bool down, std::uint32_t keysym, std::uint32_t scanCode)>;
    static constexpr UINT grabbed = WM_APP + 30; // A key that Windows would have kept for itself.
    explicit Keyboard(Send send) : send(std::move(send)) {}
    ~Keyboard() { grab(nullptr); }
    // Handles a keyboard message. Windows should see it too if this returns false.
    bool message(UINT, WPARAM, LPARAM);
    // Counts a keyboard message. A grabbed key overtakes keys that Windows still keeps in
    // line. Returns true while some of them have to come first.
    bool early(const MSG&);
    // Passes on the Windows key, Alt+Tab and the like as well, or no longer without a window.
    void grab(HWND);
    bool typesWithAltGr(UINT vk) const; // Whether AltGr is down and turns this key into a character.
    void release();                     // Every key that is still down.
    void press(std::initializer_list<std::uint32_t> keysyms); // Together.
    void type(const Text&);
    // Whether the server takes scan codes, and which lock keys are on there or -1.
    void follow(bool scanCodes, int locks);
    void matchLocks();

  private:
    struct Sent {
        std::uint32_t name, code;
    };
    Send send;
    std::map<UINT, Sent> held; // What each key on this keyboard sent.
    std::set<UINT> taken;      // Keys that Windows did not get.
    HWND window{};
    HHOOK hook{};
    std::uint32_t passed{}, arrived{}; // Keys that Windows did get, and those that came back.
    wchar_t accent{};                  // A dead key that waits for its letter.
    wchar_t half{};                    // The first part of a character that arrives in two.
    bool scanCodes{}, thirdLevel{};
    int locks = -1, corrected = -1;
    ULONGLONG correctedAt{};
    DWORD controlAt{}; // When the left Ctrl key went down.
    bool simulated{};  // Windows pressed that key itself, as a part of AltGr.
    HKL layout{};
    bool altGr{}; // Whether that layout has this key.
    bool key(UINT vk, UINT scan, bool extended, bool down, bool repeated);
    bool hasAltGr();
    std::uint32_t translate(UINT vk, UINT scan, bool extended);
    std::uint32_t character(UINT vk, UINT scan);
    void tap(std::uint32_t keysym, std::uint32_t scan = 0);
    bool take(const KBDLLHOOKSTRUCT&, bool down);
    static LRESULT CALLBACK filter(int, WPARAM, LPARAM);
};
} // namespace slate
