#include "keyboard.hpp"
#include "keysym.hpp"
#include <algorithm>

namespace slate {
namespace {
thread_local Keyboard* listener{};
bool pressed(int vk) {
    return GetKeyState(vk) < 0;
}
// Keys with a meaning of their own. The second name is for the extended key, which
// is the one outside the number pad, except for Enter.
struct Special {
    BYTE vk;
    std::uint32_t plain, extended;
};
constexpr Special specials[] = {
    {VK_BACK, key::BackSpace, key::BackSpace},
    {VK_TAB, key::Tab, key::Tab},
    {VK_CLEAR, key::PadBegin, key::PadBegin},
    {VK_RETURN, key::Return, key::PadEnter},
    {VK_CONTROL, key::LeftControl, key::RightControl},
    {VK_MENU, key::LeftAlt, key::RightAlt},
    {VK_PAUSE, key::Pause, key::Pause},
    {VK_CANCEL, key::Break, key::Break},
    {VK_CAPITAL, key::CapsLock, key::CapsLock},
    {VK_ESCAPE, key::Escape, key::Escape},
    {VK_CONVERT, key::Henkan, key::Henkan},
    {VK_NONCONVERT, key::Muhenkan, key::Muhenkan},
    {VK_PRIOR, key::PadPageUp, key::PageUp},
    {VK_NEXT, key::PadPageDown, key::PageDown},
    {VK_END, key::PadEnd, key::End},
    {VK_HOME, key::PadHome, key::Home},
    {VK_LEFT, key::PadLeft, key::Left},
    {VK_UP, key::PadUp, key::Up},
    {VK_RIGHT, key::PadRight, key::Right},
    {VK_DOWN, key::PadDown, key::Down},
    {VK_INSERT, key::PadInsert, key::Insert},
    {VK_DELETE, key::PadDelete, key::Delete},
    {VK_SELECT, key::Select, key::Select},
    {VK_PRINT, key::Print, key::Print},
    {VK_EXECUTE, key::Execute, key::Execute},
    {VK_SNAPSHOT, key::Print, key::Print},
    {VK_HELP, key::Help, key::Help},
    {VK_LWIN, key::LeftSuper, key::LeftSuper},
    {VK_RWIN, key::RightSuper, key::RightSuper},
    {VK_APPS, key::Menu, key::Menu},
    {VK_MULTIPLY, key::PadMultiply, key::PadMultiply},
    {VK_ADD, key::PadAdd, key::PadAdd},
    {VK_SUBTRACT, key::PadSubtract, key::PadSubtract},
    {VK_DIVIDE, key::PadDivide, key::PadDivide},
    {VK_NUMLOCK, key::NumLock, key::NumLock},
    {VK_SCROLL, key::ScrollLock, key::ScrollLock},
    {VK_BROWSER_BACK, 0x1008ff26, 0x1008ff26},
    {VK_BROWSER_FORWARD, 0x1008ff27, 0x1008ff27},
    {VK_BROWSER_REFRESH, 0x1008ff29, 0x1008ff29},
    {VK_BROWSER_SEARCH, 0x1008ff1b, 0x1008ff1b},
    {VK_BROWSER_HOME, 0x1008ff18, 0x1008ff18},
};
// Codes for the keys that the menu sends.
constexpr std::pair<std::uint32_t, std::uint32_t> codes[] = {{key::LeftControl, 0x1d},
                                                             {key::LeftAlt, 0x38},
                                                             {key::LeftShift, 0x2a},
                                                             {key::LeftSuper, 0xdb},
                                                             {key::Delete, 0xd3},
                                                             {key::Escape, 0x01},
                                                             {key::Tab, 0x0f},
                                                             {key::Print, 0xb7},
                                                             {key::F1 + 3, 0x3e},
                                                             {'l', 0x26},
                                                             {'r', 0x13},
                                                             {'d', 0x20}};

// Accents as dead keys produce them, and the marks that combine with a letter.
constexpr wchar_t accents[][2] = {
    {L'`', 0x300},      {L'\u00b4', 0x301}, {L'\'', 0x301},     {L'^', 0x302},      {L'~', 0x303},
    {L'\u00af', 0x304}, {L'\u02d8', 0x306}, {L'\u02d9', 0x307}, {L'\u00a8', 0x308}, {L'"', 0x308},
    {L'\u00b0', 0x30a}, {L'\u02da', 0x30a}, {L'\u02dd', 0x30b}, {L'\u02c7', 0x30c}, {L'\u00b8', 0x327},
    {L',', 0x327},      {L'\u02db', 0x328}, {L'\u0384', 0x301}, {L'\u0385', 0x344}};
wchar_t combine(wchar_t accent, wchar_t letter) {
    if (letter == L' ') return accent;
    for (auto& a : accents)
        if (a[0] == accent) {
            const wchar_t pair[] = {letter, a[1], 0};
            wchar_t out[8]{};
            // Three characters include the end, so this found a single letter.
            if (FoldStringW(MAP_PRECOMPOSED, pair, -1, out, 8) == 2 && out[0] != letter) return out[0];
            return 0;
        }
    return 0;
}
// The number that an original PC keyboard sends, with the top bit for extended keys.
std::uint32_t scanCode(UINT vk, UINT scan, bool extended) {
    if (vk == VK_PAUSE) return 0xc6;
    if (vk == VK_NUMLOCK) return 0x45;
    if (vk == VK_SNAPSHOT) return 0xb7;
    if (vk == VK_SHIFT) extended = false;
    return scan ? (scan & 0x7f) | (extended ? 0x80 : 0) : 0;
}
// What a key types. A dead key returns -1, a key with nothing at this level 0.
int characters(UINT vk, UINT scan, bool shift, bool third, wchar_t (&out)[8]) {
    BYTE state[256]{};
    if (shift) state[VK_SHIFT] = 0x80;
    if (third) state[VK_CONTROL] = state[VK_LCONTROL] = state[VK_MENU] = state[VK_RMENU] = 0x80;
    if (GetKeyState(VK_CAPITAL) & 1) state[VK_CAPITAL] = 1;
    // The flag keeps Windows from remembering dead keys itself.
    return ToUnicodeEx(vk, scan, state, out, 8, 4, GetKeyboardLayout(0));
}
int localLocks() {
    return (GetKeyState(VK_NUMLOCK) & 1 ? 2 : 0) | (GetKeyState(VK_CAPITAL) & 1 ? 4 : 0);
}
} // namespace

bool Keyboard::early(const MSG& m) {
    if (m.message == grabbed) return std::int32_t(std::uint32_t(m.lParam >> 32) - arrived) > 0;
    if (m.message == WM_KEYDOWN || m.message == WM_KEYUP || m.message == WM_SYSKEYDOWN ||
        m.message == WM_SYSKEYUP)
        ++arrived;
    return false;
}
bool Keyboard::message(UINT msg, WPARAM wp, LPARAM lp) {
    const UINT vk = UINT(wp);
    if (msg == grabbed) {
        arrived = std::uint32_t(lp >> 32);
        return key(vk, UINT(lp & 0xff), lp & 0x100, !(lp & 0x200), lp & 0x400);
    }
    if (msg == WM_CHAR) {
        // From an on-screen keyboard or a program that types text.
        const auto c = wchar_t(wp);
        const wchar_t first = std::exchange(half, 0);
        if (IS_HIGH_SURROGATE(c))
            half = c;
        else if (first)
            type({first, c});
        else if (c == L'\b' || c == 27)
            tap(c == 27 ? key::Escape : key::BackSpace);
        else
            type(Text(1, c == L'\r' ? L'\n' : c));
        return true;
    }
    const bool down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
    // Volume and media keys belong to this PC.
    if (vk >= VK_VOLUME_MUTE && vk <= VK_LAUNCH_APP2) return false;
    if (vk == VK_PACKET) {
        MSG packet{window, msg, wp, lp, 0, {}};
        packet.hwnd = GetFocus();
        if (down) TranslateMessage(&packet);
        return true;
    }
    return key(vk, UINT(lp >> 16 & 0xff), lp & 1 << 24, down, lp & 1 << 30);
}

bool Keyboard::key(UINT vk, UINT scan, bool extended, bool down, bool repeated) {
    const UINT code = scan ? scan | (extended ? 0x100u : 0) : 0x200 | vk;
    auto it = held.find(code);
    if (!down) {
        // Windows only reports this key when it is released.
        if (vk == VK_SNAPSHOT && it == held.end()) tap(key::Print, 0xb7);
        if (it != held.end()) {
            if (it->second) send(false, it->second, scanCode(vk, scan, extended));
            if (it->second == key::Level3Shift) thirdLevel = false;
            held.erase(it);
        }
        // It also leaves out one of both Shift keys.
        if (vk == VK_SHIFT)
            for (UINT shift : {0x2au, 0x36u})
                if (auto other = held.find(shift);
                    other != held.end() && GetAsyncKeyState(shift == 0x2a ? VK_LSHIFT : VK_RSHIFT) >= 0) {
                    send(false, other->second, shift);
                    held.erase(other);
                }
        return true;
    }
    if (it != held.end()) {
        if (repeated) {
            if (it->second) send(true, it->second, scanCode(vk, scan, extended));
            return true;
        }
        if (it->second) send(false, it->second, scanCode(vk, scan, extended));
        held.erase(it);
    }
    if (vk == VK_CONTROL && !extended) {
        // AltGr arrives as Ctrl and Alt at the same moment. The server only gets AltGr.
        if (thirdLevel || simulated) return true;
        MSG next{};
        if (PeekMessageW(&next, nullptr, WM_KEYFIRST, WM_KEYLAST, PM_NOREMOVE) && next.wParam == VK_MENU &&
            next.lParam & 1 << 24 && (next.message == WM_KEYDOWN || next.message == WM_SYSKEYDOWN) &&
            next.time == DWORD(GetMessageTime())) {
            thirdLevel = true;
            return true;
        }
        controlAt = DWORD(GetMessageTime());
    }
    if (vk == VK_MENU && extended && !thirdLevel && (std::exchange(simulated, false) || hasAltGr())) {
        // If some program hooks the keyboard, Alt can come after its Ctrl has left already.
        if (auto control = held.find(0x1d);
            control != held.end() && DWORD(GetMessageTime()) - controlAt < 50) {
            send(false, control->second, control->first);
            held.erase(control);
        }
        thirdLevel = true;
    }
    std::uint32_t name = translate(vk, scan, extended);
    if (vk == VK_MENU && extended && thirdLevel) name = key::Level3Shift;
    if (vk == VK_CAPITAL || vk == VK_NUMLOCK)
        corrected = -1;
    else if (vk != VK_SHIFT && vk != VK_CONTROL && vk != VK_MENU)
        matchLocks();
    held[code] = name;
    if (name) send(true, name, scanCode(vk, scan, extended));
    return true;
}

bool Keyboard::hasAltGr() {
    if (const HKL now = GetKeyboardLayout(0); layout != now) {
        layout = now;
        altGr = false;
        wchar_t text[8]{};
        // Letters, digits and signs.
        for (UINT vk = '0'; vk <= VK_OEM_102 && !altGr; ++vk)
            if (vk <= 'Z' || vk >= VK_OEM_1) altGr = characters(vk, 0, false, true, text) != 0;
    }
    return altGr;
}
bool Keyboard::typesWithAltGr(UINT vk) const {
    wchar_t text[8]{};
    return thirdLevel && characters(vk, 0, pressed(VK_SHIFT), true, text);
}
std::uint32_t Keyboard::translate(UINT vk, UINT scan, bool extended) {
    if (vk == VK_SHIFT) return scan == 0x36 ? key::RightShift : key::LeftShift;
    if (vk >= VK_F1 && vk <= VK_F24) return key::F1 + (vk - VK_F1);
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return key::Pad0 + (vk - VK_NUMPAD0);
    for (auto& s : specials)
        if (s.vk == vk) return extended ? s.extended : s.plain;
    const auto language = LOWORD(GetKeyboardLayout(0));
    if (vk == VK_KANA) return language == 0x412 ? key::Hangul : key::Kana;
    if (vk == VK_KANJI) return language == 0x412 ? key::Hanja : key::Hankaku;
    if (vk == 0xf3 || vk == 0xf4) return key::Hankaku;
    if (vk == VK_DECIMAL || vk == VK_SEPARATOR) {
        const auto sign = MapVirtualKeyW(vk, MAPVK_VK_TO_CHAR);
        return sign == ',' ? key::PadSeparator : key::PadDecimal;
    }
    return character(vk, scan);
}

std::uint32_t Keyboard::character(UINT vk, UINT scan) {
    wchar_t text[8]{};
    const bool shift = pressed(VK_SHIFT);
    int n = characters(vk, scan, shift, thirdLevel, text);
    // Leave a level out if it has nothing there, so a shortcut still arrives as its letter.
    if (!n && thirdLevel) n = characters(vk, scan, shift, false, text);
    if (!n && shift) n = characters(vk, scan, false, false, text);
    if (!n) return 0;
    if (n < 0) {
        const wchar_t dead = text[0];
        if (scanCodes) return deadKeysym(std::uint32_t(dead));
        if (accent) tap(keysym(accent)); // Twice in a row shows the accent itself.
        accent = accent == dead ? 0 : dead;
        return accent ? 0 : keysym(dead);
    }
    std::uint32_t c = text[0];
    if (n >= 2 && IS_SURROGATE_PAIR(text[0], text[1]))
        c = 0x10000 + ((c - 0xd800) << 10) + (text[1] - 0xdc00u);
    else if (n >= 2)
        for (int i = 0; i + 1 < n; ++i) {
            tap(keysym(text[i]));
            c = text[i + 1];
        }
    if (const wchar_t mark = std::exchange(accent, 0)) {
        if (const wchar_t both = combine(mark, wchar_t(c)))
            c = both;
        else
            tap(keysym(mark));
    }
    return keysym(c);
}

void Keyboard::tap(std::uint32_t name, std::uint32_t scan) {
    if (!name) return;
    send(true, name, scan);
    send(false, name, scan);
}
void Keyboard::release() {
    for (auto& [code, name] : held)
        if (name) send(false, name, code < 0x200 ? (code & 0x7f) | (code & 0x100 ? 0x80 : 0) : 0);
    held.clear();
    accent = 0;
    thirdLevel = simulated = false;
}
void Keyboard::press(std::initializer_list<std::uint32_t> names) {
    release();
    const auto code = [](std::uint32_t name) {
        for (auto& c : codes)
            if (c.first == name) return c.second;
        return std::uint32_t(0);
    };
    for (auto name : names)
        send(true, name, code(name));
    for (auto i = names.size(); i--;)
        send(false, names.begin()[i], code(names.begin()[i]));
}
void Keyboard::type(const Text& text) {
    for (size_t i = 0; i < text.size(); ++i) {
        std::uint32_t c = text[i];
        if (c == L'\r') continue;
        if (i + 1 < text.size() && IS_SURROGATE_PAIR(text[i], text[i + 1]))
            c = 0x10000 + ((c - 0xd800) << 10) + (text[++i] - 0xdc00u);
        tap(c == L'\n' ? std::uint32_t(key::Return) : c == L'\t' ? std::uint32_t(key::Tab) : keysym(c));
    }
}

void Keyboard::follow(bool codesToo, int now) {
    scanCodes = codesToo;
    locks = now;
}
// The lock keys may be in another state at the server, which then types something else.
void Keyboard::matchLocks() {
    if (locks < 0) return;
    const int wrong = (locks ^ localLocks()) & 6;
    // Wait for the answer to the last correction, and do not insist.
    if (!wrong || (corrected == locks && GetTickCount64() - correctedAt < 2000)) return;
    corrected = locks;
    correctedAt = GetTickCount64();
    if (wrong & 2) tap(key::NumLock, 0x45);
    if (wrong & 4) tap(key::CapsLock, 0x3a);
}

void Keyboard::grab(HWND h) {
    window = h;
    if (h && !hook) {
        listener = this;
        passed = arrived = 0;
        hook = SetWindowsHookExW(WH_KEYBOARD_LL, filter, module(), 0);
    } else if (!h && hook) {
        UnhookWindowsHookEx(std::exchange(hook, nullptr));
        listener = nullptr;
        taken.clear();
    }
}
bool Keyboard::take(const KBDLLHOOKSTRUCT& k, bool down) {
    const bool repeated = taken.count(k.vkCode) != 0;
    bool mine = repeated;
    if (down && !mine) {
        const bool alt = k.flags & LLKHF_ALTDOWN, control = GetAsyncKeyState(VK_CONTROL) < 0;
        mine = k.vkCode == VK_LWIN || k.vkCode == VK_RWIN || k.vkCode == VK_SNAPSHOT ||
               (k.vkCode == VK_TAB && alt) || (k.vkCode == VK_ESCAPE && (alt || control));
        if (mine) taken.insert(k.vkCode);
    }
    if (!mine) return false;
    if (!down) taken.erase(k.vkCode);
    PostMessageW(window, grabbed, k.vkCode,
                 LPARAM(std::uint64_t(passed) << 32 | (k.scanCode & 0xff) |
                        (k.flags & LLKHF_EXTENDED ? 0x100 : 0) | (down ? 0 : 0x200) |
                        (repeated ? 0x400 : 0)));
    return true;
}
LRESULT CALLBACK Keyboard::filter(int code, WPARAM wp, LPARAM lp) {
    const bool mine = code == HC_ACTION && listener && GetForegroundWindow() == listener->window;
    if (mine) {
        const auto& k = *reinterpret_cast<KBDLLHOOKSTRUCT*>(lp);
        const bool down = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
        if (listener->take(k, down)) return 1;
        if (k.vkCode == VK_LCONTROL && down) listener->simulated = k.scanCode == 0x21d;
    }
    const LRESULT kept = CallNextHookEx(nullptr, code, wp, lp);
    if (mine && !kept && listener) ++listener->passed;
    return kept;
}
} // namespace slate
