#include "shell.hpp"
#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>
#include <atomic>
#include <set>

namespace slate {
namespace {
constexpr UINT themeEvent = WM_APP + 1;
constexpr UINT_PTR tipTimer = 90;
std::atomic<bool> nightMode{};
Mutex windowsGuard;
std::set<HWND>& windows() {
    static std::set<HWND> all;
    return all;
}
WNDPROC plainEdit{};
Text textOf(HWND h) {
    Text s(size_t(GetWindowTextLengthW(h)) + 1, 0);
    s.resize(size_t(GetWindowTextW(h, s.data(), int(s.size()))));
    return s;
}
// Adds a hint to an empty text field.
LRESULT CALLBACK editProcedure(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCDESTROY) RemovePropW(h, L"hint");
    const auto result = CallWindowProcW(plainEdit, h, msg, wp, lp);
    if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS) InvalidateRect(h, nullptr, TRUE);
    if ((msg == WM_PAINT || msg == WM_PRINTCLIENT) && !GetWindowTextLengthW(h))
        if (auto hint = static_cast<const wchar_t*>(GetPropW(h, L"hint")); hint && *hint) {
            HDC dc = msg == WM_PAINT ? GetDC(h) : HDC(wp);
            auto old = SelectObject(dc, HFONT(SendMessageW(h, WM_GETFONT, 0, 0)));
            RECT r{};
            GetClientRect(h, &r);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, palette().muted);
            DrawTextW(dc, hint, -1, &r, DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
            SelectObject(dc, old);
            if (msg == WM_PAINT) ReleaseDC(h, dc);
        }
    return result;
}
int fitDpi(int dpi, const RECT& work, SIZE smallest) {
    if (!smallest.cx) return dpi;
    return std::min({dpi, int(work.right - work.left) * 96 / int(smallest.cx + 10),
                     int(work.bottom - work.top) * 96 / int(smallest.cy + 10)});
}
RECT workArea(HMONITOR monitor) {
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    GetMonitorInfoW(monitor, &info);
    return info.rcWork;
}
// Windows takes a window that covers a whole display for a full screen, and then a taskbar that
// hides itself does not come up anymore. So a maximized window leaves out its edge.
void spareTaskbar(const RECT& window, RECT& inside) {
    APPBARDATA bar{};
    bar.cbSize = sizeof(bar);
    if (!(SHAppBarMessage(ABM_GETSTATE, &bar) & ABS_AUTOHIDE)) return;
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    GetMonitorInfoW(MonitorFromRect(&window, MONITOR_DEFAULTTONEAREST), &info);
    const auto taken = [&](UINT edge) {
        bar.uEdge = edge;
        bar.rc = info.rcMonitor;
        return SHAppBarMessage(ABM_GETAUTOHIDEBAREX, &bar) ? 2 : 0;
    };
    inside.left += taken(ABE_LEFT);
    inside.top += taken(ABE_TOP);
    inside.right -= taken(ABE_RIGHT);
    inside.bottom -= taken(ABE_BOTTOM);
}
// Shows one line below a control.
class Tip final : public Shell {
    Text text;
    void paint(Draw& g) override {
        g.box({0, 0, width, height}, 0, g.t.button, g.t.button);
        g.label({0, 0, width, height}, text, Small, g.t.onButton, DT_CENTER);
    }
    void action(int) override {}
    LRESULT handle(UINT msg, WPARAM wp, LPARAM lp) override {
        if (msg == WM_NCHITTEST) return HTTRANSPARENT;
        if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
        return Shell::handle(msg, wp, lp);
    }

  public:
    Tip(HWND owner, const RECT& anchor, const Text& value) : text(value) {
        const Shell* shell = from(owner);
        const int dpi = shell ? shell->dpi() : dpiFor(owner);
        fonts.reset(dpi);
        HDC dc = GetDC(nullptr);
        Draw g{dc, fonts, palette()};
        const int w = px(g.width(text, Small) + 18), h = px(26);
        ReleaseDC(nullptr, dc);
        const RECT work = workArea(MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST));
        int x = std::clamp(int(anchor.left + anchor.right - w) / 2, int(work.left) + px(4),
                           std::max(int(work.left) + px(4), int(work.right) - w - px(4)));
        int y = anchor.bottom + px(6);
        if (y + h > work.bottom) y = anchor.top - h - px(6);
        if (!create({L"SlateVNC.Tip",
                     text,
                     WS_POPUP,
                     WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                     owner,
                     {x, y, x + w, y + h}}))
            return;
        fonts.reset(dpi);
        ready = true;
        reveal(hwnd, SW_SHOWNOACTIVATE, [this] { present(); });
    }
};
} // namespace

bool night() {
    return nightMode;
}
void setNight(bool on) {
    nightMode = on;
    std::lock_guard lock(windowsGuard);
    for (HWND h : windows())
        PostMessageW(h, themeEvent, 0, 0);
}
Color toneColor(const Theme& t, Tone tone) {
    return tone == Tone::Good      ? t.green
           : tone == Tone::Caution ? t.amber
           : tone == Tone::Danger  ? t.red
                                   : t.text;
}

Shell::~Shell() {
    if (hwnd) DestroyWindow(hwnd);
    if (background) DeleteObject(background);
}
Shell* Shell::from(HWND h) {
    if (h) h = GetAncestor(h, GA_ROOT);
    DWORD process{};
    if (!h || GetWindowThreadProcessId(h, &process) != GetCurrentThreadId()) return nullptr;
    return WNDPROC(GetWindowLongPtrW(h, GWLP_WNDPROC)) == procedure
               ? reinterpret_cast<Shell*>(GetWindowLongPtrW(h, GWLP_USERDATA))
               : nullptr;
}
void Shell::loop(const std::function<bool()>& running) {
    MSG msg{};
    while (running()) {
        const int got = GetMessageW(&msg, nullptr, 0, 0);
        if (got <= 0) {
            if (!got) PostQuitMessage(int(msg.wParam)); // For the loop around this one.
            return;
        }
        if (auto shell = from(msg.hwnd); shell && shell->translate(msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}
bool Shell::create(const Frame& f) {
    WNDCLASSW cls{};
    cls.lpfnWndProc = procedure;
    cls.hInstance = module();
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.lpszClassName = f.name;
    cls.hIcon = LoadIconW(module(), MAKEINTRESOURCEW(101));
    if (f.style & WS_THICKFRAME)
        cls.style = CS_DBLCLKS; // Without it, Windows reports no double clicks.
    else if (f.style & WS_POPUP)
        cls.style = CS_DROPSHADOW;
    if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    const RECT& r = f.place;
    if (!CreateWindowExW(f.extended, f.name, f.title.c_str(), f.style, r.left, r.top, r.right - r.left,
                         r.bottom - r.top, f.owner, nullptr, module(), this))
        return false;
    // Take over the whole frame before anybody sees the usual one.
    if (f.style & WS_THICKFRAME)
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                     SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    dress();
    scale(dpiFor(hwnd));
    return true;
}
void Shell::scale(int dpi) {
    fonts.reset(fitDpi(dpi, workArea(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST)), smallest()));
    for (auto& f : fields)
        SendMessageW(f.window, WM_SETFONT, WPARAM(fonts.font[slate::Field]), FALSE);
    redraw();
}
void Shell::dress() {
    BOOL enabled = night();
    if (FAILED(DwmSetWindowAttribute(hwnd, 20, &enabled, sizeof(enabled))))
        DwmSetWindowAttribute(hwnd, 19, &enabled, sizeof(enabled));
    Color border = palette().edge;
    DwmSetWindowAttribute(hwnd, 34, &border, sizeof(border));
    const auto style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    if (style & WS_POPUP && !(style & WS_THICKFRAME)) {
        const DWORD corners = 3; // Small ones, where Windows has them.
        DwmSetWindowAttribute(hwnd, 33, &corners, sizeof(corners));
    }
    if (background) DeleteObject(background);
    background = CreateSolidBrush(palette().base);
}

HWND Shell::addField(int id, int limit, const wchar_t* hint, DWORD style) {
    HWND h = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL | style, 0, 0, 1, 1, hwnd,
                             HMENU(INT_PTR(id)), module(), nullptr);
    plainEdit = WNDPROC(SetWindowLongPtrW(h, GWLP_WNDPROC, LONG_PTR(editProcedure)));
    SendMessageW(h, EM_SETLIMITTEXT, WPARAM(limit), 0);
    SendMessageW(h, WM_SETFONT, WPARAM(fonts.font[slate::Field]), FALSE);
    SetPropW(h, L"hint", HANDLE(hint));
    fields.push_back({id, h, {}, false, true});
    return h;
}
HWND Shell::fieldWindow(int id) const {
    for (auto& f : fields)
        if (f.id == id) return f.window;
    return nullptr;
}
Text Shell::value(int id) const {
    HWND h = fieldWindow(id);
    return h ? textOf(h) : Text();
}
std::string Shell::secret(int id) const {
    Text typed = value(id);
    std::string out = narrow(typed);
    wipe(typed);
    return out;
}
void Shell::setValue(int id, const Text& text) {
    HWND h = fieldWindow(id);
    if (!h || textOf(h) == text) return;
    SetWindowTextW(h, text.c_str());
    SendMessageW(h, EM_EMPTYUNDOBUFFER, 0, 0);
}
RECT Shell::screenArea(int id) const {
    RECT r{};
    for (auto& h : hits)
        if (h.id == id) r = {px(h.area.x), px(h.area.y), px(h.area.right()), px(h.area.bottom())};
    MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&r), 2);
    return r;
}
int Shell::at(int x, int y) const {
    for (auto it = hits.rbegin(); it != hits.rend(); ++it)
        if (it->area.contains(dip(x), dip(y))) return it->id;
    return Nothing;
}

void Shell::button(Draw& g, const Button& b) {
    const auto& t = g.t;
    const bool caption = captionId(b.id), over = b.enabled && (hot == b.id || pressed == b.id),
               focused = focus == b.id && GetFocus() == hwnd, strong = b.look == Look::Primary,
               framed = b.look == Look::Border || b.look == Look::Danger;
    Color fill = strong && b.enabled ? t.button
                 : over || b.on      ? t.hover
                 : framed || strong  ? t.base
                                     : CLR_INVALID;
    Color ink = !b.enabled               ? t.muted
                : strong                 ? t.onButton
                : b.look == Look::Danger ? t.red
                : b.ink != CLR_INVALID   ? b.ink
                                         : t.text;
    if (b.id == CloseButton && over) {
        fill = RGB(202, 40, 44);
        ink = RGB(255, 255, 255);
    } else if (pressed == b.id && over)
        fill = strong ? t.subtle : t.edge;
    else if (strong && over)
        fill = night() ? RGB(217, 217, 222) : RGB(56, 56, 62);
    const bool edge = framed || (strong && !b.enabled);
    if (fill != CLR_INVALID || focused)
        g.box(b.area, caption ? 0 : 7, fill == CLR_INVALID ? t.base : fill,
              focused ? t.focus
              : edge  ? t.edge
                      : CLR_INVALID);
    const int size = b.icon == None ? 0 : strong ? 17 : 16, gap = b.text.empty() || !size ? 0 : 7;
    const int left = b.area.x + (b.area.w - size - gap - std::max(b.room, g.width(b.text, b.font))) / 2;
    g.icon(b.icon, left, b.area.y + (b.area.h - size) / 2, size, ink);
    if (!b.text.empty())
        g.label({left + size + gap, b.area.y, b.area.right() - left - size - gap, b.area.h}, b.text, b.font,
                ink);
    if (b.enabled) hit(b.area, b.id, b.tip);
}
void Shell::check(Draw& g, int id, Rect r, const Text& label, bool on, bool enabled, const Text& tip) {
    const auto& t = g.t;
    Color ink = enabled ? t.text : t.muted;
    Color edge = enabled && (focus == id || hot == id) ? t.focus : on ? ink : t.edge;
    const int y = r.y + (r.h - 16) / 2;
    g.box({r.x, y, 16, 16}, 4, on ? ink : t.base, edge);
    if (on) g.icon(Check, r.x + 1, y + 1, 14, t.base);
    g.label({r.x + 24, r.y, r.w - 24, r.h}, label, Small, ink);
    if (enabled) hit({r.x, r.y, std::min(r.w, 24 + g.width(label, Small) + 8), r.h}, id, tip);
}
void Shell::field(Draw& g, int id, Rect r, const Text& title, int inset, bool enabled) {
    if (!title.empty()) g.label({r.x, r.y - 25, r.w, 20}, title, Small, g.t.subtle);
    HWND h = fieldWindow(id);
    g.box(r, 7, g.t.base, GetFocus() == h ? g.t.focus : g.t.edge);
    for (auto& f : fields)
        if (f.id == id) {
            f.area = {r.x + 10, r.y + 8, r.w - 19 - inset, 19};
            f.wanted = true;
            f.enabled = enabled;
        }
    if (enabled) hit(r, id);
}
void Shell::windowButtons(Draw& g) {
    button(g, {.id = MinButton, .area = {width - 138, 0, 46, bar - 1}, .icon = Minimize});
    button(
        g,
        {.id = MaxButton, .area = {width - 92, 0, 46, bar - 1}, .icon = IsZoomed(hwnd) ? Restore : Maximize});
    button(g, {.id = CloseButton, .area = {width - 46, 0, 46, bar - 1}, .icon = Close});
}

// Moves the text fields to where paint() wants them. Says whether that changed anything.
bool Shell::place() {
    bool moved = false;
    for (auto& f : fields) {
        const bool shown = (GetWindowLongPtrW(f.window, GWL_STYLE) & WS_VISIBLE) != 0;
        if (bool(IsWindowEnabled(f.window)) != f.enabled) EnableWindow(f.window, f.enabled);
        if (!f.wanted) {
            if (!shown) continue;
            if (GetFocus() == f.window) SetFocus(hwnd);
            SetWindowPos(f.window, nullptr, 0, 0, 0, 0,
                         SWP_HIDEWINDOW | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE |
                             SWP_NOREDRAW);
            moved = true;
            continue;
        }
        const int x = px(f.area.x), y = px(f.area.y), w = px(f.area.w), h = px(f.area.h);
        RECT now{};
        GetWindowRect(f.window, &now);
        MapWindowPoints(nullptr, hwnd, reinterpret_cast<POINT*>(&now), 2);
        if (shown && now.left == x && now.top == y && now.right == x + w && now.bottom == y + h) continue;
        SetWindowPos(f.window, nullptr, x, y, w, h,
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW | SWP_NOCOPYBITS | SWP_SHOWWINDOW);
        moved = true;
    }
    return moved;
}
bool Shell::measure(RECT& client) {
    GetClientRect(hwnd, &client);
    if (!ready || !client.right || !client.bottom) return false;
    width = dip(client.right);
    height = dip(client.bottom);
    client.bottom = paintedHeight(client.bottom);
    return client.bottom > 0;
}
void Shell::print(HDC dc, const RECT& client) {
    FillRect(dc, &client, background);
    hits.clear();
    for (auto& f : fields)
        f.wanted = false;
    Draw draw{dc, fonts, palette()};
    paint(draw);
}
void Shell::present() {
    RECT client{};
    if (!hwnd || !measure(client)) return;
    HWND active = GetFocus();
    HideCaret(active);
    compose(hwnd, client.right, client.bottom, [&](HDC dc) {
        print(dc, client);
        place();
        for (auto& f : fields) {
            if (!f.wanted) continue;
            const int saved = SaveDC(dc);
            SetViewportOrgEx(dc, px(f.area.x), px(f.area.y), nullptr);
            IntersectClipRect(dc, 0, 0, px(f.area.w), px(f.area.h));
            SendMessageW(f.window, WM_PRINTCLIENT, WPARAM(dc), PRF_CLIENT);
            RestoreDC(dc, saved);
        }
    });
    // The fields also track what they painted themselves.
    for (auto& f : fields)
        if (f.wanted) RedrawWindow(f.window, nullptr, nullptr, RDW_INVALIDATE | RDW_NOERASE | RDW_UPDATENOW);
    ShowCaret(active);
}
void Shell::render() {
    RECT client{};
    const bool visible = measure(client);
    bool moved = false;
    PAINTSTRUCT ps{};
    HDC front = BeginPaint(hwnd, &ps);
    if (visible) {
        HDC dc = CreateCompatibleDC(front);
        HBITMAP image = CreateCompatibleBitmap(front, client.right, client.bottom);
        auto old = SelectObject(dc, image);
        SetBkMode(dc, TRANSPARENT);
        print(dc, client);
        moved = place();
        if (!moved) BitBlt(front, 0, 0, client.right, client.bottom, dc, 0, 0, SRCCOPY);
        SelectObject(dc, old);
        DeleteObject(image);
        DeleteDC(dc);
    }
    EndPaint(hwnd, &ps);
    if (moved) present();
}
void Shell::explain(int id) {
    hideTip();
    tipFor = id;
    if (id) SetTimer(hwnd, tipTimer, 450, nullptr);
}
void Shell::showTip() {
    KillTimer(hwnd, tipTimer);
    if (!tipFor || pressed || tipWindow) return;
    for (auto& h : hits)
        if (h.id == tipFor && !h.tip.empty()) {
            auto tip = new Tip(hwnd, screenArea(tipFor), h.tip);
            tipWindow = tip->hwnd;
            if (!tipWindow) delete tip;
            return;
        }
}
void Shell::hideTip() {
    KillTimer(hwnd, tipTimer);
    HWND h = std::exchange(tipWindow, nullptr);
    if (Shell* tip = from(h)) delete tip;
}

void Shell::tab(bool back) {
    std::vector<int> order;
    for (auto& h : hits)
        if (!captionId(h.id) && (order.empty() || order.back() != h.id)) order.push_back(h.id);
    if (order.empty()) return;
    int current = focus;
    for (auto& f : fields)
        if (GetFocus() == f.window) current = f.id;
    auto it = std::find(order.begin(), order.end(), current);
    const int count = int(order.size());
    const int index = it == order.end() ? (back ? count - 1 : 0)
                                        : (int(it - order.begin()) + (back ? -1 : 1) + count) % count;
    focus = order[size_t(index)];
    if (HWND f = fieldWindow(focus)) {
        SetFocus(f);
        SendMessageW(f, EM_SETSEL, 0, -1);
    } else
        SetFocus(hwnd);
    redraw();
}
bool Shell::control() {
    return GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) >= 0;
}
int Shell::steps(int& sum, int delta) {
    if ((sum > 0) != (delta > 0)) sum = 0;
    sum += delta;
    const int whole = sum / WHEEL_DELTA;
    sum -= whole * WHEEL_DELTA;
    return whole;
}
bool Shell::translate(MSG& msg) {
    if (msg.message != WM_KEYDOWN) return false;
    const HWND owner = GetFocus();
    if (msg.wParam == 'A' && control() && owner != hwnd) {
        SendMessageW(owner, EM_SETSEL, 0, -1);
        return true;
    }
    if (msg.wParam == VK_TAB) {
        tab(GetKeyState(VK_SHIFT) < 0);
        return true;
    }
    if (msg.wParam == VK_ESCAPE) {
        escape();
        return true;
    }
    if (msg.wParam == VK_RETURN || (msg.wParam == VK_SPACE && owner == hwnd)) {
        if (msg.lParam & (1L << 30)) return true;
        if (owner == hwnd && focus) {
            // The control can have disappeared since then, or be of no use at the moment.
            if (std::any_of(hits.begin(), hits.end(), [this](const Hit& h) { return h.id == focus; }))
                action(focus);
        } else if (msg.wParam == VK_RETURN)
            enter();
        return true;
    }
    return false;
}

LRESULT Shell::handle(UINT msg, WPARAM wp, LPARAM lp) {
    const bool framed = GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_THICKFRAME;
    switch (msg) {
    case WM_NCCALCSIZE: {
        if (!framed) break;
        auto* r = wp ? &reinterpret_cast<NCCALCSIZE_PARAMS*>(lp)->rgrc[0] : reinterpret_cast<RECT*>(lp);
        RECT original = *r;
        auto result = DefWindowProcW(hwnd, msg, wp, lp);
        r->top = original.top;
        if (IsZoomed(hwnd)) {
            r->top += r->left - original.left;
            spareTaskbar(original, *r);
        }
        return result;
    }
    case WM_NCHITTEST: {
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd, &pt);
        RECT r{};
        GetClientRect(hwnd, &r);
        if (!PtInRect(&r, pt)) break;
        if (framed && !IsZoomed(hwnd) && pt.y < px(4))
            return pt.x < px(9) ? HTTOPLEFT : pt.x >= r.right - px(9) ? HTTOPRIGHT : HTTOP;
        if (pt.y < px(bar) && !at(pt.x, pt.y)) return HTCAPTION;
        return HTCLIENT;
    }
    case WM_GETMINMAXINFO: {
        const SIZE least = smallest();
        if (!least.cx) break;
        reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize = {px(least.cx), px(least.cy)};
        return 0;
    }
    case WM_DPICHANGED: {
        auto* r = reinterpret_cast<RECT*>(lp);
        if (ready) scale(HIWORD(wp));
        SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case themeEvent:
        dress();
        if (IsWindowVisible(hwnd)) present();
        return 0;
    case WM_SIZE:
        hideTip();
        // Paint now, before Windows shows the new size with the old contents.
        if (wp != SIZE_MINIMIZED && IsWindowVisible(hwnd)) present();
        return 0;
    case WM_PAINT:
        render();
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
        SetTextColor(HDC(wp), IsWindowEnabled(HWND(lp)) ? palette().text : palette().muted);
        SetBkColor(HDC(wp), palette().base);
        return LRESULT(background);
    case WM_COMMAND:
        if (HIWORD(wp) == EN_CHANGE && ready) edited(LOWORD(wp));
        if (HIWORD(wp) == EN_SETFOCUS) focus = LOWORD(wp);
        if (HIWORD(wp) == EN_SETFOCUS || HIWORD(wp) == EN_KILLFOCUS) redraw();
        break;
    case WM_MOUSEMOVE: {
        const int id = at(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (id != hot) {
            hot = id;
            explain(id);
            redraw();
        }
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
        TrackMouseEvent(&track);
        return 0;
    }
    case WM_MOUSELEAVE:
        hot = 0;
        hideTip();
        redraw();
        return 0;
    case WM_TIMER:
        if (wp == tipTimer) showTip();
        return 0;
    case WM_MOUSEACTIVATE:
        if (!activates()) return MA_NOACTIVATE;
        break;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: // Two quick clicks on a button are still two.
        hideTip();
        if (activates()) SetFocus(hwnd);
        focus = 0;
        pressed = at(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (HWND f = fieldWindow(pressed)) {
            SetFocus(f);
            pressed = 0;
        }
        if (pressed) SetCapture(hwnd);
        redraw();
        return 0;
    case WM_CAPTURECHANGED:
        pressed = 0;
        redraw();
        return 0;
    case WM_LBUTTONUP: {
        const int id = pressed;
        pressed = 0;
        ReleaseCapture();
        redraw();
        if (id && id == at(GET_X_LPARAM(lp), GET_Y_LPARAM(lp))) action(id);
        return 0;
    }
    case WM_CANCELMODE:
    case WM_DESTROY:
        hideTip();
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
LRESULT CALLBACK Shell::procedure(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    auto shell = reinterpret_cast<Shell*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        shell = static_cast<Shell*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        shell->hwnd = h;
        SetWindowLongPtrW(h, GWLP_USERDATA, LONG_PTR(shell));
        std::lock_guard lock(windowsGuard);
        windows().insert(h);
    }
    if (!shell) return DefWindowProcW(h, msg, wp, lp);
    if (msg != WM_NCDESTROY) return shell->handle(msg, wp, lp);
    {
        std::lock_guard lock(windowsGuard);
        windows().erase(h);
    }
    SetWindowLongPtrW(h, GWLP_USERDATA, 0);
    shell->hwnd = nullptr;
    shell->ready = false;
    shell->tipWindow = nullptr;
    return DefWindowProcW(h, msg, wp, lp);
}

namespace {
class Menu final : public Shell {
    const std::vector<Item>& items;
    HWND owner;
    int chosen{};
    bool open = true;
    static int heightOf(const Item& i) {
        return i.kind == Item::Line ? 9 : i.kind == Item::Heading ? 26 : 30;
    }
    bool usable(int i) const { return items[size_t(i)].kind == Item::Command && items[size_t(i)].enabled; }

    void paint(Draw& g) override {
        const auto& t = g.t;
        g.box({0, 0, width, height}, 0, t.base, t.edge);
        int y = 5;
        for (int i = 0; i < int(items.size()); ++i) {
            const auto& item = items[size_t(i)];
            const int h = heightOf(item);
            if (item.kind == Item::Line)
                g.line(1, y + 4, width - 2, t.line);
            else if (item.kind == Item::Heading)
                g.label({14, y + 3, width - 28, h - 3}, item.text, Small, t.muted);
            else {
                const Rect row{5, y, width - 10, h};
                if (hot == FirstId + i) g.box(row, 6, t.hover);
                const Color ink = item.enabled ? t.text : t.muted;
                const Icon icon = item.checked ? Check : item.icon;
                g.icon(icon, 14, y + 7, 16, item.checked ? t.focus : ink);
                g.label({40, y, width - 60, h}, item.text, Body, ink);
                if (!item.keys.empty()) g.label({40, y, width - 56, h}, item.keys, Tag, t.muted, DT_RIGHT);
                if (item.enabled) hit(row, FirstId + i);
            }
            y += h;
        }
    }
    void action(int id) override {
        chosen = items[size_t(id - FirstId)].id;
        open = false;
    }
    void step(int by) {
        const int count = int(items.size());
        int i = hot ? hot - FirstId : by > 0 ? -1 : count;
        for (int tries = 0; tries < count; ++tries) {
            i = (i + by + count) % count;
            if (!usable(i)) continue;
            hot = FirstId + i;
            break;
        }
        redraw();
    }
    LRESULT handle(UINT msg, WPARAM wp, LPARAM lp) override {
        if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
        if (msg == WM_NCHITTEST) return HTCLIENT;
        // The keyboard stays with the window below.
        if (msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN) return 0;
        if (msg == WM_LBUTTONUP || msg == WM_RBUTTONUP) {
            if (const int id = at(GET_X_LPARAM(lp), GET_Y_LPARAM(lp))) action(id);
            return 0;
        }
        if (msg == WM_TIMER && wp == 1) {
            HWND front = GetForegroundWindow();
            if (!IsWindow(owner) || (front != owner && front != GetWindow(owner, GW_OWNER))) open = false;
            return 0;
        }
        return Shell::handle(msg, wp, lp);
    }

  public:
    Menu(HWND over, const RECT& anchor, bool alignRight, const std::vector<Item>& list)
        : items(list), owner(over) {
        const Shell* shell = from(over);
        fonts.reset(shell ? shell->dpi() : dpiFor(over));
        HDC dc = GetDC(nullptr);
        Draw g{dc, fonts, palette()};
        int w = 150, h = 10;
        for (auto& i : items) {
            w = std::max(w,
                         40 + g.width(i.text, Body) + 20 + (i.keys.empty() ? 0 : 26 + g.width(i.keys, Tag)));
            h += heightOf(i);
        }
        ReleaseDC(nullptr, dc);
        w = px(w);
        h = px(h);
        const RECT work = workArea(MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST));
        int x = alignRight ? anchor.right - w : anchor.left, y = anchor.bottom + px(4);
        if (y + h > work.bottom && anchor.top - h - px(4) >= work.top) y = anchor.top - h - px(4);
        x = std::clamp(x, int(work.left), std::max(int(work.left), int(work.right) - w));
        y = std::clamp(y, int(work.top), std::max(int(work.top), int(work.bottom) - h));
        const int dpi = fonts.dpi;
        if (!create({L"SlateVNC.Menu",
                     L"",
                     WS_POPUP,
                     WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                     over,
                     {x, y, x + w, y + h}}))
            return;
        fonts.reset(dpi);
        ready = true;
    }
    int run() {
        if (!hwnd) return 0;
        reveal(hwnd, SW_SHOWNOACTIVATE, [this] { present(); });
        SetTimer(hwnd, 1, 100, nullptr);
        MSG msg{};
        while (open && hwnd) {
            const int got = GetMessageW(&msg, nullptr, 0, 0);
            if (got <= 0) {
                if (!got) PostQuitMessage(int(msg.wParam));
                break;
            }
            if (msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN) {
                if (msg.wParam == VK_ESCAPE || msg.wParam == VK_MENU || msg.wParam == VK_F10)
                    open = false;
                else if (msg.wParam == VK_DOWN || msg.wParam == VK_TAB)
                    step(1);
                else if (msg.wParam == VK_UP)
                    step(-1);
                else if ((msg.wParam == VK_RETURN || msg.wParam == VK_SPACE) && hot &&
                         !(msg.lParam & (1L << 30)))
                    action(hot);
                continue;
            }
            if (msg.message == WM_KEYUP || msg.message == WM_SYSKEYUP || msg.message == WM_CHAR) continue;
            const bool click = msg.message == WM_LBUTTONDOWN || msg.message == WM_RBUTTONDOWN ||
                               msg.message == WM_MBUTTONDOWN || msg.message == WM_LBUTTONDBLCLK ||
                               msg.message == WM_RBUTTONDBLCLK || msg.message == WM_MBUTTONDBLCLK ||
                               msg.message == WM_NCLBUTTONDOWN || msg.message == WM_NCRBUTTONDOWN;
            if (click && msg.hwnd != hwnd) {
                open = false;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        return chosen;
    }
};

class Dialog final : public Shell {
    const Question& q;
    HWND owner;
    bool open = true;
    int answer = -1, footer{};
    static constexpr int wide = 520;
    enum { Secret = FirstId, FirstButton = 50 };

    void paint(Draw& g) override {
        const auto& t = g.t;
        g.box({0, 0, width, height}, 0, t.base, t.edge);
        DrawIconEx(g.dc, px(14), px(13), fonts.icon, px(18), px(18), 0, nullptr, DI_NORMAL);
        g.label({42, 0, width - 100, bar}, q.title, Strong, t.text);
        button(g, {.id = CloseButton, .area = {width - 47, 1, 46, bar - 2}, .icon = Close});
        g.line(1, bar - 1, width - 2, t.line);
        contents(g, true);
        g.box({1, footer, width - 2, height - footer - 1}, 0, t.panel);
        g.line(1, footer, width - 2, t.line);
        int x = width - 20;
        for (size_t i = 0; i < q.buttons.size(); ++i) {
            const int w = std::max(92, g.width(q.buttons[i], Medium) + 34);
            x -= w;
            const Look look = i                                                ? Look::Border
                              : q.tone == Tone::Danger && q.buttons.size() > 1 ? Look::Danger
                                                                               : Look::Primary;
            button(g, {.id = FirstButton + int(i),
                       .area = {x, footer + 13, w, 34},
                       .text = q.buttons[i],
                       .look = look});
            x -= 10;
        }
    }
    // Returns where it ends.
    int contents(Draw& g, bool show) {
        const auto& t = g.t;
        int y = bar + 22;
        const Color tone = q.tone == Tone::Normal ? t.text : toneColor(t, q.tone);
        if (show) {
            g.box({20, y, 36, 36}, 8, t.base, t.line);
            g.icon(q.icon, 29, y + 9, 18, tone);
        }
        const int left = 70, w = wide - left - 24;
        y += g.paragraph(left, y + (q.body.empty() ? 8 : 0), w, q.heading, Heading,
                         show ? t.text : CLR_INVALID) +
             6;
        if (!q.body.empty()) y += g.paragraph(left, y, w, q.body, Body, show ? t.subtle : CLR_INVALID) + 6;
        y = std::max(y, bar + 22 + 42);
        if (!q.rows.empty()) y += 6;
        int keys = 0;
        for (auto& row : q.rows)
            keys = std::max(keys, g.width(row.first, Mono));
        for (auto& row : q.rows) {
            if (show) g.label({left, y, keys + 4, 20}, row.first, Mono, t.text);
            y += std::max(23, g.paragraph(left + keys + 20, y + 3, w - keys - 20, row.second, Small,
                                          show ? t.subtle : CLR_INVALID) +
                                  6);
        }
        if (q.secret) {
            y += 6;
            if (show) field(g, Secret, {left, y, w, 33}, L"");
            y += 39;
        }
        return y + 16;
    }
    void action(int id) override {
        if (id >= FirstButton) answer = id - FirstButton;
        if (q.secret && answer == 0) *q.secret = value(Secret);
        open = false;
    }
    void enter() override { action(FirstButton); }
    void escape() override { open = false; }
    LRESULT handle(UINT msg, WPARAM wp, LPARAM lp) override {
        if (msg == WM_CLOSE) {
            open = false;
            return 0;
        }
        return Shell::handle(msg, wp, lp);
    }

  public:
    Dialog(HWND over, const Question& question) : q(question), owner(over) {
        const RECT screen = workArea(owner ? MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST)
                                           : MonitorFromPoint({}, MONITOR_DEFAULTTOPRIMARY));
        RECT around = screen;
        if (owner && !IsIconic(owner)) GetWindowRect(owner, &around);
        if (!create({L"SlateVNC.Dialog",
                     q.title,
                     WS_POPUP | WS_CLIPCHILDREN | WS_SYSMENU,
                     owner ? 0ul : DWORD(WS_EX_APPWINDOW | WS_EX_TOPMOST),
                     owner,
                     {screen.left, screen.top, screen.left + 1, screen.top + 1}}))
            return;
        HDC dc = GetDC(hwnd);
        if (q.secret) addField(Secret, 256, nullptr, q.visible ? 0 : ES_PASSWORD);
        Draw g{dc, fonts, palette()};
        footer = contents(g, false);
        ReleaseDC(hwnd, dc);
        const int w = px(wide), h = px(footer + 60);
        const int x = std::clamp(int(around.left + around.right - w) / 2, int(screen.left),
                                 std::max(int(screen.left), int(screen.right) - w));
        const int y = std::clamp(int(around.top + around.bottom - h) / 2, int(screen.top),
                                 std::max(int(screen.top), int(screen.bottom) - h));
        SetWindowPos(hwnd, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
        ready = true;
    }
    int run() {
        if (!hwnd) return -1;
        const bool blocked = owner && IsWindowEnabled(owner);
        if (blocked) EnableWindow(owner, FALSE);
        reveal(hwnd, SW_SHOW, [this] { present(); });
        SetForegroundWindow(hwnd);
        SetFocus(q.secret ? fieldWindow(Secret) : hwnd);
        loop([this] { return open && hwnd; });
        if (blocked) EnableWindow(owner, TRUE);
        if (hwnd) DestroyWindow(hwnd);
        if (owner) SetForegroundWindow(owner);
        return answer;
    }
};
} // namespace
int menu(HWND owner, const RECT& anchor, bool alignRight, const std::vector<Item>& items) {
    return Menu(owner, anchor, alignRight, items).run();
}
int ask(HWND owner, const Question& question) {
    return Dialog(owner, question).run();
}
void toFront(HWND h) {
    HWND active = GetLastActivePopup(h); // Restoring the window can change that.
    if (IsIconic(h)) ShowWindow(h, SW_RESTORE);
    SetForegroundWindow(active);
}
} // namespace slate
