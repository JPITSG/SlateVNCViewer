#include "session.hpp"
#include "app.hpp"
#include "decoder.hpp"
#include "keyboard.hpp"
#include "keysym.hpp"
#include "screen.hpp"
#include "shell.hpp"
#include "system.hpp"
#include "tunnel.hpp"
#include <objidl.h>
#include <gdiplus.h>
#include <imm.h>
#include <windowsx.h>
#include <cmath>
#include <map>

namespace slate {
namespace {
enum { QualityTo = 1100, ColorsTo = 1200, EncodingTo = 1300, EncodingEnd = 1400 }; // Menu choices.
Mutex sessionsGuard;
Condition sessionsChanged;
std::map<HWND, Text> sessions; // The saved connection of each window.
int running{};

Text decimal(double v, int digits) {
    wchar_t s[40]{};
    swprintf(s, 40, L"%.*f", digits, v);
    return s;
}
Text amount(double bytes) {
    return bytes < 1e6   ? decimal(bytes / 1e3, 0) + L" KB"
           : bytes < 1e9 ? decimal(bytes / 1e6, 1) + L" MB"
                         : decimal(bytes / 1e9, 2) + L" GB";
}
Text size(int w, int h) {
    return std::to_wstring(w) + L" × " + std::to_wstring(h);
}
// A cursor for this shape, scaled like the picture.
HCURSOR cursorOf(const CursorShape& s, double scale) {
    const int w = std::clamp(int(std::lround(s.w * scale)), 1, 256),
              h = std::clamp(int(std::lround(s.h * scale)), 1, 256);
    BITMAPV5HEADER head{};
    head.bV5Size = sizeof(head);
    head.bV5Width = w;
    head.bV5Height = -h;
    head.bV5Planes = 1;
    head.bV5BitCount = 32;
    head.bV5Compression = BI_BITFIELDS;
    head.bV5RedMask = 0xff0000;
    head.bV5GreenMask = 0xff00;
    head.bV5BlueMask = 0xff;
    head.bV5AlphaMask = 0xff000000;
    void* memory{};
    HBITMAP color =
        CreateDIBSection(nullptr, reinterpret_cast<BITMAPINFO*>(&head), DIB_RGB_COLORS, &memory, nullptr, 0);
    if (!color) return nullptr;
    auto out = static_cast<Pixel*>(memory);
    const double stepX = double(s.w) / w, stepY = double(s.h) / h;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            if (w == s.w && h == s.h) {
                *out++ = s.pixels[size_t(y) * size_t(w) + size_t(x)];
                continue;
            }
            // Average a few points around each pixel, weighted by how solid they are.
            double sum[4]{};
            for (int j = 0; j < 4; ++j)
                for (int i = 0; i < 4; ++i) {
                    const int px = std::min(s.w - 1, int((x + (i + 0.5) / 4) * stepX)),
                              py = std::min(s.h - 1, int((y + (j + 0.5) / 4) * stepY));
                    const Pixel c = s.pixels[size_t(py) * size_t(s.w) + size_t(px)];
                    const double a = c >> 24;
                    sum[0] += a;
                    sum[1] += a * (c >> 16 & 255);
                    sum[2] += a * (c >> 8 & 255);
                    sum[3] += a * (c & 255);
                }
            const auto part = [&](int i) { return sum[0] ? Pixel(sum[i] / sum[0] + 0.5) : 0; };
            *out++ = Pixel(sum[0] / 16 + 0.5) << 24 | part(1) << 16 | part(2) << 8 | part(3);
        }
    HBITMAP mask = CreateBitmap(w, h, 1, 1, nullptr);
    ICONINFO info{FALSE, DWORD(std::min(w - 1, int(s.x * scale))), DWORD(std::min(h - 1, int(s.y * scale))),
                  mask, color};
    HCURSOR cursor = CreateIconIndirect(&info);
    DeleteObject(mask);
    DeleteObject(color);
    return cursor;
}
// Shows where the pointer is while the server hides it.
CursorShape dotShape() {
    CursorShape s{7, 7, 3, 3, std::vector<Pixel>(49)};
    for (int y = 0; y < 7; ++y)
        for (int x = 0; x < 7; ++x) {
            const int d = (x - 3) * (x - 3) + (y - 3) * (y - 3);
            s.pixels[size_t(y * 7 + x)] = d <= 2 ? 0xff202024 : d <= 9 ? 0xd0ffffff : 0;
        }
    return s;
}

Text roundTrip(double ms) {
    if (ms < 0) return L"– ms";
    return ms < 0.1 ? L"<0.1 ms" : decimal(ms, ms < 10 ? 1 : 0) + L" ms";
}
// Whether a server gave only the usual answer to a wrong password.
bool vague(std::string why) {
    for (char& c : why)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    for (auto* usual : {"authentication fail", "password check failed", "did not accept this login"})
        if (why.find(usual) != std::string::npos) return true;
    return false;
}

class SessionWindow final : public Shell, Viewer {
    enum class State { Connecting, SignIn, Trust, Exposed, Live, Waiting, Failed };
    enum {
        Refuse = FirstId,
        Accept,
        RevealPassword,
        Remember,
        UserField,
        PasswordField,
        CopyKey,
        KeysButton,
        ViewButton,
        PictureButton,
        CameraButton,
        InfoButton,
        FullButton,
        // Choices in the menus.
        SendCad = 100,
        SendCtrlEsc,
        SendAltTab,
        SendAltF4,
        SendSuper,
        SendPrint,
        TypeClipboard,
        KeysWhenFull,
        KeysAlways,
        ShutDown,
        Restart,
        Reset,
        FollowWindow,
        EveryDisplay,
        ViewOnly,
        ShareClipboard,
        RefreshNow,
        UseGpu,
        SavePicture,
        CopyPicture,
        Disconnect,
        ScaleTo = 200
    };
    enum : UINT {
        promptEvent = WM_APP + 40,
        sizeEvent,
        firstEvent,
        cursorEvent,
        pointerEvent,
        clipboardEvent,
        bellEvent,
        nameEvent,
        abilityEvent,
        endEvent,
        remarkEvent, // Something did not work.
        surfaceEvent,
        pictureEvent
    };
    enum : UINT_PTR {
        tickTimer = 1,
        spinTimer,
        followTimer,
        panTimer,
        barTimer,
        typeTimer,
        hintTimer,
        clipboardTimer,
        restTimer
    };

    // The controls at the top of a full screen, or the numbers about the connection.
    class Overlay final : public Shell {
        SessionWindow& owner;
        const bool info;
        void paint(Draw& g) override {
            info ? owner.paintInfo(g, width, height) : owner.paintBar(*this, g, width);
        }
        void action(int id) override { owner.command(id, *this); }
        bool activates() const override { return false; }
        LRESULT handle(UINT msg, WPARAM wp, LPARAM lp) override {
            if (msg == WM_NCHITTEST) return HTCLIENT;
            return Shell::handle(msg, wp, lp);
        }

      public:
        Overlay(SessionWindow& w, bool info) : owner(w), info(info) {
            create({L"SlateVNC.Overlay", L"", WS_POPUP, WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, w.hwnd, {}});
        }
        void show(int x, int y, int w, int h, int dpi) {
            fonts.reset(dpi);
            ready = true;
            SetWindowPos(hwnd, HWND_TOP, x, y, w, h, SWP_NOACTIVATE);
            reveal(hwnd, SW_SHOWNOACTIVATE, [this] { present(); });
        }
        void hide() { ShowWindow(hwnd, SW_HIDE); }
        bool visible() const { return hwnd && IsWindowVisible(hwnd); }
    };

    Profile profile;
    Address address;
    std::shared_ptr<Socket> incoming;
    std::shared_ptr<Client> client;
    std::thread network;
    std::atomic<bool> finished{true}, leaving{};
    Surface surface{[this] { tell(surfaceEvent); }};
    Keyboard keyboard{[this](bool down, std::uint32_t name, std::uint32_t code) {
        if (client && !profile.viewOnly) client->key(down, name, code);
    }};
    HWND screen{}; // The child window with the remote screen.
    std::unique_ptr<Overlay> toolbar, info;

    // Between the network thread and this window.
    mutable Mutex talk;
    Condition answered;
    enum class Answer { None, Yes, No } answer = Answer::None;
    State question{};
    Credentials login;
    Proof proof;
    bool needUser{}, needPassword{}, keyChanged{}, hidden{}, prompting{}, slow{}; // Slow to answer.
    Session about;
    std::string remoteName, copiedText, remark;
    DWORD copiedAt{}; // The state of the clipboard on this PC when that text came.
    std::shared_ptr<const CursorShape> shape;
    int pointerX{}, pointerY{};
    bool denied{}, tooMany{};
    std::string ending;
    std::atomic<bool> established{}, first{};
    std::atomic<unsigned> told{}; // The events in the queue of the window, one bit for each kind.
    ULONGLONG rangAt{};

    // Reads, packs and writes pictures, so that mouse and keyboard do not wait for it.
    std::thread camera;
    std::atomic<bool> taking{};

    // Where the picture goes. Both threads arrange it, so a new size shows right away.
    Mutex sizes;
    int areaW{}, areaH{}, remoteW{}, remoteH{}, panX{}, panY{}, zoom{}; // In percent, or 0 to fit.
    Rect target;
    Color shade{};

    State state = State::Connecting;
    Text problem, hint, rate;
    Tone rateTone = Tone::Normal;
    bool full{}, busy{}, shown{}, fitted{}, revealed{}, remember{}, outdated{}, resting{}, gpu = true;
    WINDOWPLACEMENT before{};
    unsigned buttons{};
    int lastX = -1, lastY = -1, wheelX{}, wheelY{}, spin{}, retries{}, swallowed{};
    // Whether the server says where its pointer is, and whether that is news for this window.
    bool reported{}, located{};
    ULONGLONG movedAt{}, liveSince{}, retryAt{}, connectedAt{}, barUntil{}, blurredAt{}, sampledAt{},
        troubleAt{};
    Statistics previous;
    HCURSOR arrow{};
    CursorShape cursorNow = dotShape();
    double cursorScale{};
    DWORD clipboardSeen{}, clipboardMine{}; // Its last state, and the last one that this window made.
    Text typing;

    // Wakes the window, which then looks at the newest state. So one message of each kind is enough
    // until it gets there. More would come before mouse and keyboard, and could fill the queue.
    void tell(UINT event) {
        const unsigned bit = 1u << (event - promptEvent);
        if (!(told.fetch_or(bit) & bit) && !PostMessageW(hwnd, event, 0, 0)) told &= ~bit;
    }

    // --- Called from the network thread ---
    void connected(const Session& s, const std::string& name) override {
        std::lock_guard lock(talk);
        about = s;
        remoteName = name;
        established = true;
    }
    void renamed(const std::string& name) override {
        {
            std::lock_guard lock(talk);
            remoteName = name;
        }
        tell(nameEvent);
    }
    void resized(int w, int h) override {
        surface.resize(w, h);
        {
            std::lock_guard lock(sizes);
            remoteW = w;
            remoteH = h;
        }
        arrange();
        tell(sizeEvent);
    }
    void updated(const Framebuffer& f, std::span<const Rect> changed) override {
        surface.update(f, changed);
        if (!first.exchange(true)) tell(firstEvent);
    }
    void prepared(const Framebuffer& f, std::span<const Rect> changed) override {
        surface.prepare(f, changed);
    }
    void cursor(const CursorShape& s) override {
        auto next = std::make_shared<const CursorShape>(s);
        {
            std::lock_guard lock(talk);
            shape = std::move(next);
        }
        tell(cursorEvent);
    }
    void pointerMoved(int x, int y) override {
        {
            std::lock_guard lock(talk);
            pointerX = x;
            pointerY = y;
        }
        tell(pointerEvent);
    }
    void copied(const std::string& text) override {
        {
            std::lock_guard lock(talk);
            copiedText = text;
            copiedAt = GetClipboardSequenceNumber();
        }
        tell(clipboardEvent);
    }
    void bell() override {
        // A program that rings without a pause must not hold up anything else.
        const auto now = GetTickCount64();
        if (now - rangAt < 100) return;
        rangAt = now;
        tell(bellEvent);
    }
    void abilities() override { tell(abilityEvent); }
    void log(const std::string& text) override {
        note(widen(text));
        {
            std::lock_guard lock(talk);
            remark = text;
        }
        tell(remarkEvent);
    }
    bool credentials(Credentials& c, bool user, bool password) override {
        std::unique_lock lock(talk);
        needUser = user;
        needPassword = password;
        if (!askUser(State::SignIn, lock)) return false;
        c = login;
        return true;
    }
    bool trust(const Proof& p) override {
        const Text server = place();
        const auto known = trustedKey(server);
        if (known == p.pin) return true;
        if (certified(p.chain, address.host)) {
            note(L"Windows verified the certificate of the server");
            trustKey(server, p.pin); // So a later connection without it stands out.
            return true;
        }
        std::unique_lock lock(talk);
        proof = p;
        keyChanged = !known.empty();
        if (!askUser(State::Trust, lock)) return false;
        if (!trustKey(server, p.pin)) note(L"Windows could not remember the key of this server");
        note(L"Trusted the server key pin-sha256 " + widen(p.pin));
        return true;
    }
    // A server that hid the session or showed its key before should do so again.
    bool enough(bool encrypted, bool proven) override {
        if (profile.protection == Protection::Off) return true;
        const bool known = !trustedKey(place()).empty();
        if ((proven || !known) && (encrypted || profile.encrypted <= 0)) return true;
        std::unique_lock lock(talk);
        hidden = encrypted;
        return askUser(State::Exposed, lock);
    }
    // Waits for the user.
    bool askUser(State kind, std::unique_lock<Mutex>& lock) {
        answer = Answer::None;
        question = kind;
        prompting = true;
        const auto since = GetTickCount64();
        tell(promptEvent);
        answered.wait(lock, [this] { return answer != Answer::None || leaving; });
        prompting = false;
        // The server may have given up meanwhile.
        slow = GetTickCount64() - since > 3000;
        return answer == Answer::Yes && !leaving;
    }
    void work(std::shared_ptr<Client> c) {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        std::string why;
        bool refused = false, many = false;
        try {
            std::unique_ptr<Tunnel> tunnel;
            if (auto socket = std::exchange(incoming, nullptr))
                c->run(std::move(*socket));
            else if (!profile.gateway.empty()) {
                tunnel = std::make_unique<Tunnel>(profile.gateway, address);
                c->run(tunnel->connect(leaving));
            } else
                c->run();
        } catch (const Denied& e) {
            refused = true;
            many = e.tooMany;
            why = e.what();
        } catch (const std::exception& e) {
            why = e.what();
        }
        {
            std::lock_guard lock(talk);
            denied = refused;
            tooMany = many;
            ending = why;
        }
        finished = true;
        tell(endEvent);
    }

    // --- Called from both threads ---
    void note(const Text& text) const { app::record(profile.title() + L"  ·  " + text); }
    void arrange() {
        Surface::Layout l;
        {
            std::lock_guard lock(sizes);
            const double fit = remoteW && remoteH ? std::min(double(areaW) / remoteW, double(areaH) / remoteH)
                                                  : 1,
                         by = zoom ? zoom / 100.0 : fit;
            Rect r{0, 0, int(std::lround(remoteW * by)), int(std::lround(remoteH * by))};
            panX = std::clamp(panX, 0, std::max(0, r.w - areaW));
            panY = std::clamp(panY, 0, std::max(0, r.h - areaH));
            r.x = r.w <= areaW ? (areaW - r.w) / 2 : -panX;
            r.y = r.h <= areaH ? (areaH - r.h) / 2 : -panY;
            target = r;
            l = {areaW, areaH, r, shade};
        }
        surface.place(l);
    }

    // --- The connection ---
    // How the key of the server is remembered.
    Text place() const {
        return (profile.gateway.empty() ? L"" : profile.gateway + L" > ") + widen(address.host) + L":" +
               std::to_wstring(address.port);
    }
    void connect() {
        stopNetwork();
        finished = leaving = false;
        denied = tooMany = slow = false;
        established = first = false;
        Settings settings;
        settings.address = address;
        settings.login = login;
        settings.protection = profile.protection;
        settings.shared = profile.shared;
        settings.viewOnly = false; // This window decides, so it can change its mind.
        settings.clipboard = true;
        settings.quality = profile.quality;
        settings.colors = profile.colors;
        settings.encoding = profile.encoding;
        client = std::make_shared<Client>(static_cast<Viewer&>(*this), settings);
        connectedAt = GetTickCount64();
        change(State::Connecting);
        network = std::thread([this, c = client] { work(c); });
    }
    void stopNetwork() {
        if (!network.joinable()) return;
        {
            std::lock_guard lock(talk);
            leaving = true;
        }
        answered.notify_all();
        client->cancel();
        waitFor(finished, true);
        network.join();
    }
    // Drawing in this window can need an answer from it.
    static void waitFor(const std::atomic<bool>& flag, bool value) {
        while (flag != value) {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 1, QS_SENDMESSAGE);
            MSG msg;
            PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
        }
    }
    void ended() {
        if (!finished || !network.joinable()) return;
        network.join();
        leaveScreen();
        std::string why;
        bool refused, many, was;
        {
            std::lock_guard lock(talk);
            why = ending;
            refused = denied;
            many = tooMany;
            was = established;
        }
        problem = widen(why);
        if (!problem.empty() && problem.back() != L'.') problem += L'.';
        const bool lasted = was && liveSince && GetTickCount64() - liveSince > 10000;
        liveSince = 0;
        if (refused) {
            note(L"Sign-in failed. " + problem);
            wipe(login.password);
            if (many) return change(State::Failed);
            needPassword = true;
            needUser = !login.user.empty() || needUser;
            if (vague(why))
                problem =
                    needUser ? L"The user name or password is not correct." : L"The password is not correct.";
            // The new password replaces a saved one that no longer works.
            if (!outdated && !profile.password.empty()) outdated = remember = true;
            return change(State::SignIn);
        }
        note(problem);
        if (was) {
            if (lasted) retries = 0;
            if (profile.reconnect && !profile.address.empty()) return wait();
        } else if (slow) // The server hung up while the user was still deciding. It gets the answer now.
            return connect();
        else if (retries && profile.reconnect)
            return wait();
        change(State::Failed);
    }
    void wait() {
        static constexpr int pauses[] = {1, 2, 4, 8, 15, 30};
        retries = std::max(retries, 1);
        retryAt = GetTickCount64() + ULONGLONG(pauses[std::min(retries - 1, 5)]) * 1000;
        ++retries;
        change(State::Waiting);
    }
    void change(State next) {
        state = next;
        focus = 0;
        if (state == State::SignIn || state == State::Trust || state == State::Exposed) {
            FLASHWINFO flash{sizeof(flash), hwnd, FLASHW_TRAY | FLASHW_TIMERNOFG, 3, 0};
            if (GetForegroundWindow() != hwnd) FlashWindowEx(&flash);
        }
        if (state == State::SignIn) {
            setValue(UserField, widen(login.user));
            SetWindowTextW(fieldWindow(PasswordField), L"");
            reveals(false);
        }
        if (state == State::Connecting)
            SetTimer(hwnd, spinTimer, 33, nullptr);
        else
            KillTimer(hwnd, spinTimer);
        if (!shown) return;
        present();
        if (state == State::SignIn)
            SetFocus(fieldWindow(needUser && login.user.empty() ? UserField : PasswordField));
        else if (GetForegroundWindow() == hwnd)
            SetFocus(hwnd);
    }
    void reply(bool yes) {
        {
            std::lock_guard lock(talk);
            answer = yes ? Answer::Yes : Answer::No;
        }
        answered.notify_all();
        if (yes)
            change(State::Connecting);
        else
            close();
    }
    void accept() {
        switch (state) {
        case State::SignIn: {
            std::string password = secret(PasswordField);
            if (needPassword && password.empty() && login.password.empty()) {
                SetFocus(fieldWindow(PasswordField));
                return;
            }
            bool waiting;
            {
                std::lock_guard lock(talk);
                if (!password.empty()) login.password.swap(password);
                if (needUser) login.user = narrow(value(UserField));
                waiting = prompting;
            }
            wipe(password);
            SetWindowTextW(fieldWindow(PasswordField), L"");
            problem.clear();
            if (waiting)
                reply(true);
            else
                connect();
            break;
        }
        case State::Exposed:
            // From here on, this is a server that the viewer knows nothing about.
            if (!trustedKey(place()).empty()) trustKey(place(), "");
            profile.encrypted = 0;
            note(hidden ? L"Connecting without the key of the server" : L"Connecting without encryption");
            reply(true);
            break;
        case State::Trust:
            reply(true);
            break;
        case State::Waiting:
        case State::Failed:
            if (profile.address.empty())
                close();
            else
                connect();
            break;
        default:
            break;
        }
    }
    void goLive() {
        if (state == State::Live || !established || finished) return;
        problem.clear();
        Session s;
        std::string name;
        {
            std::lock_guard lock(talk);
            s = about;
            name = remoteName;
        }
        liveSince = GetTickCount64();
        profile.encrypted = !s.cipher.empty();
        FILETIME now{};
        GetSystemTimeAsFileTime(&now);
        profile.used = std::uint64_t(now.dwHighDateTime) << 32 | now.dwLowDateTime;
        update([this](Profile& p) {
            p.used = profile.used;
            p.encrypted = profile.encrypted;
            if (remember) {
                p.password = protect(login.password);
                if (needUser) p.user = widen(login.user);
            } else if (outdated)
                p.password.clear();
        });
        remember = outdated = false;
        note(L"Connected to " + (name.empty() ? L"the server" : widen(name)) + L"  ·  " +
             size(remoteW, remoteH) + L"  ·  " + widen(s.method) +
             (s.cipher.empty() ? L"  ·  Not encrypted" : L"  ·  " + widen(s.cipher)));
        previous = {};
        sampledAt = GetTickCount64();
        rate.clear();
        fitWindow();
        state = State::Live;
        focus = 0;
        clipboardSeen = 0;
        KillTimer(hwnd, spinTimer);
        client->show(!IsIconic(hwnd));
        layout();
        present();
        ShowWindow(screen, SW_SHOWNA);
        surface.refresh();
        titled();
        if (GetForegroundWindow() == hwnd) {
            SetFocus(hwnd);
            focused();
        }
        followSize();
        if (full) barUntil = GetTickCount64() + 2500;
    }
    void leaveScreen() {
        keyboard.release();
        keyboard.grab(nullptr);
        typing.clear();
        buttons = 0;
        if (toolbar) toolbar->hide();
        if (info) info->hide();
        rate.clear();
        reported = located = false;
        showPointer();
        ShowWindow(screen, SW_HIDE);
        layout();
    }
    void update(const std::function<void(Profile&)>& edit) {
        if (!profile.id.empty() && updateProfile(profile.id, edit)) app::changed();
    }

    // --- The window ---
    int top() const { return full && state == State::Live ? 0 : px(bar); }
    int paintedHeight(int h) const override { return state == State::Live ? top() : h; }
    SIZE smallest() const override { return {520, 380}; }
    void layout() {
        RECT r{};
        GetClientRect(hwnd, &r);
        const int y = top();
        if (r.right <= 0 || r.bottom <= y) return;
        {
            std::lock_guard lock(sizes);
            areaW = r.right;
            areaH = r.bottom - y;
            zoom = profile.scale;
            shade = palette().shade;
        }
        SetWindowPos(screen, nullptr, 0, y, r.right, r.bottom - y,
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
        arrange();
        if (std::abs(ratio() - cursorScale) > 0.001) showCursor();
    }
    double ratio() {
        std::lock_guard lock(sizes);
        return remoteW ? double(target.w) / remoteW : 1;
    }
    // Makes the window as large as the remote screen if there is room.
    void fitWindow() {
        if (std::exchange(fitted, true) || full || IsZoomed(hwnd) || IsIconic(hwnd)) return;
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        const RECT& work = mi.rcWork;
        RECT now{}, inner{};
        GetWindowRect(hwnd, &now);
        GetClientRect(hwnd, &inner);
        const int frameW = now.right - now.left - inner.right,
                  frameH = now.bottom - now.top - inner.bottom + px(bar);
        const int roomW = work.right - work.left - frameW, roomH = work.bottom - work.top - frameH;
        const double part = (profile.scale ? profile.scale : 100) / 100.0;
        double w = remoteW * part, h = remoteH * part;
        if (!profile.scale) {
            const double shrink = std::min({1.0, roomW / w, roomH / h});
            w *= shrink;
            h *= shrink;
        }
        const int width = std::max(std::min(int(std::lround(w)), roomW), px(520)) + frameW,
                  height = std::max(std::min(int(std::lround(h)), roomH), px(336)) + frameH;
        const int x = std::max(int(work.left),
                               std::min(int(now.left + now.right - width) / 2, int(work.right) - width)),
                  y = std::max(int(work.top),
                               std::min(int(now.top + now.bottom - height) / 2, int(work.bottom) - height));
        SetWindowPos(hwnd, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    void followSize() {
        if (state != State::Live || !profile.follow || !client->canResize() || IsIconic(hwnd)) return;
        const double by = profile.scale ? profile.scale / 100.0 : 1;
        int w, h;
        {
            std::lock_guard lock(sizes);
            w = int(areaW / by);
            h = int(areaH / by);
            if (w == remoteW && h == remoteH) return;
        }
        if (w >= 64 && h >= 64) client->resize(w, h);
    }
    RECT display() const {
        if (profile.everyDisplay) {
            const int x = GetSystemMetrics(SM_XVIRTUALSCREEN), y = GetSystemMetrics(SM_YVIRTUALSCREEN);
            return {x, y, x + GetSystemMetrics(SM_CXVIRTUALSCREEN), y + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
        }
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        return mi.rcMonitor;
    }
    void fillDisplay() {
        const RECT r = display();
        SetWindowPos(hwnd, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED);
    }
    void toggleFull() {
        full = !full;
        const auto style = DWORD(GetWindowLongPtrW(hwnd, GWL_STYLE));
        if (full) {
            before.length = sizeof(before);
            GetWindowPlacement(hwnd, &before);
            SetWindowLongPtrW(hwnd, GWL_STYLE, (style & ~DWORD(WS_OVERLAPPEDWINDOW)) | WS_POPUP);
            fillDisplay();
            SetTimer(hwnd, barTimer, 60, nullptr);
            barUntil = GetTickCount64() + 2500;
        } else {
            KillTimer(hwnd, barTimer);
            if (toolbar) toolbar->hide();
            SetWindowLongPtrW(hwnd, GWL_STYLE, (style & ~DWORD(WS_POPUP)) | WS_OVERLAPPEDWINDOW);
            SetWindowPlacement(hwnd, &before);
            SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED | SWP_NOACTIVATE);
        }
        if (info) info->hide();
        SetThreadExecutionState(full ? ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED
                                     : ES_CONTINUOUS);
        layout();
        present();
        grab();
        followSize();
    }
    // The bar at the top of a full screen follows the pointer.
    void watchBar() {
        if (!full || state != State::Live) return;
        POINT p{};
        GetCursorPos(&p);
        const auto now = GetTickCount64();
        const RECT r = display();
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        GetMonitorInfoW(MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST), &mi);
        const RECT place = profile.everyDisplay ? mi.rcMonitor : r;
        const int w = std::min(px(720), int(place.right - place.left)), h = px(bar);
        const int x = (place.left + place.right - w) / 2, y = place.top;
        const bool front = GetForegroundWindow() == hwnd, open = toolbar && toolbar->visible();
        const int reach = open ? h + px(16) : std::max(1, px(2));
        if (front && !buttons && p.y < y + reach && p.y >= y && p.x >= x - px(16) && p.x < x + w + px(16))
            barUntil = std::max(barUntil, now + (open ? 500 : 900));
        if (busy) barUntil = now + 300;
        const bool wanted = front && now < barUntil;
        if (wanted == open) return;
        if (!wanted) return toolbar->hide();
        if (!toolbar) toolbar = std::make_unique<Overlay>(*this, false);
        toolbar->show(x, y, w, h, fonts.dpi);
    }

    void titled() {
        std::string name;
        {
            std::lock_guard lock(talk);
            name = remoteName;
        }
        const Text title =
            profile.name.empty() && !name.empty() && state == State::Live ? widen(name) : profile.title();
        SetWindowTextW(hwnd, (title + L" - Slate VNC Viewer").c_str());
        redraw();
        if (toolbar) toolbar->redraw();
    }
    Text heading() const {
        Text t(256, 0);
        t.resize(size_t(GetWindowTextW(hwnd, t.data(), 256)));
        const auto end = t.rfind(L" - ");
        return end == Text::npos ? t : t.substr(0, end);
    }

    // Draws the buttons from right to left and returns where they end.
    int paintTools(Shell& on, Draw& g, int right) const {
        const struct {
            int id;
            Icon icon;
            const wchar_t* tip;
        } tools[] = {{FullButton, full ? Shrink : Expand, full ? L"Leave full screen" : L"Full screen"},
                     {InfoButton, Info, L"Connection details"},
                     {CameraButton, Camera, L"Take a picture"},
                     {PictureButton, Picture, L"Picture quality"},
                     {ViewButton, Monitor, L"View"},
                     {KeysButton, Keys, L"Send keys"}};
        for (auto& tool : tools) {
            right -= 34;
            on.button(g, {.id = tool.id,
                          .area = {right, 6, 32, 32},
                          .icon = tool.icon,
                          .tip = tool.tip,
                          .on = tool.id == InfoButton && info && info->visible()});
        }
        return right;
    }
    // Everything between the window icon and the buttons.
    void paintTitle(Draw& g, int left, int right) const {
        const auto& t = g.t;
        const Text title = heading(), place = profile.address;
        const bool live = state == State::Live;
        Text numbers = hint.empty() ? rate : hint;
        const Color tone = rateTone == Tone::Normal ? t.muted : toneColor(t, rateTone);
        int statusWidth = numbers.empty() ? 0 : g.width(numbers, Small) + (hint.empty() ? 18 : 4);
        const int wanted = std::min(g.width(title, Strong), 260);
        if (statusWidth && right - left - statusWidth < std::min(wanted, 90) + 30) {
            // Shorten the numbers to the most telling one.
            numbers = numbers.substr(0, numbers.find(L"  ·"));
            statusWidth = g.width(numbers, Small) + 18;
        }
        if (statusWidth && right - left - statusWidth > 90) {
            right -= statusWidth;
            g.label({right, 0, statusWidth, bar}, numbers, Small, t.subtle, DT_RIGHT);
            if (hint.empty()) g.dot(right + 3, 22, tone);
            right -= 16;
        }
        const int w = std::min(wanted, right - left);
        g.label({left, 0, w + 2, bar}, title, Strong, t.text);
        left += w + 10;
        if (live) {
            const bool safe = !about.cipher.empty();
            const Text tag = safe ? L"Encrypted" : L"Not encrypted";
            const int tagWidth = 28 + g.width(tag, Tag) + 8;
            if (left + tagWidth <= right) {
                g.box({left, 12, tagWidth, 20}, 5, safe ? t.screenFill : t.base,
                      safe ? t.screenFill : t.line);
                g.icon(Lock, left + 7, 16, 12, safe ? t.screenText : t.muted);
                g.label({left + 24, 12, tagWidth - 24, 20}, tag, Tag, safe ? t.screenText : t.muted);
                left += tagWidth + 10;
            } else if (left + 20 <= right) {
                g.icon(Lock, left, 15, 14, safe ? t.green : t.muted);
                left += 24;
            }
            if (profile.viewOnly && left + 76 <= right) {
                g.box({left, 12, 74, 20}, 5, t.base, t.line);
                g.label({left, 12, 74, 20}, L"View only", Tag, t.amber, DT_CENTER);
                left += 84;
            }
        }
        if (title != place && left + 60 < right) g.label({left, 0, right - left, bar}, place, Small, t.muted);
    }
    void paint(Draw& g) override {
        const auto& t = g.t;
        g.box({0, 0, width, bar}, 0, t.base);
        DrawIconEx(g.dc, px(14), px(13), fonts.icon, px(18), px(18), 0, nullptr, DI_NORMAL);
        windowButtons(g);
        int right = width - 146;
        if (state == State::Live) right = paintTools(*this, g, right) - 12;
        paintTitle(g, 42, right);
        g.line(0, bar - 1, width, t.line);
        if (state == State::Live) return;
        g.box({0, bar, width, height - bar}, 0, t.panel);
        const int w = std::min(468, width - 32), h = card(g, 0, 0, w, false);
        const int x = (width - w) / 2, y = std::max(bar + 12, bar + (height - bar - h) * 45 / 100);
        g.box({x, y, w, h}, 12, t.base, t.line);
        card(g, x, y, w, true);
    }
    // Draws what the user should know or decide, or only measures it.
    int card(Draw& g, int x, int y, int w, bool show) {
        const auto& t = g.t;
        const int start = y, left = x + 74, room = w - 74 - 24;
        Icon icon = Network;
        Text title, text, yes, no = L"Cancel";
        Tone tone = Tone::Normal;
        const Text name = profile.title();
        switch (state) {
        case State::Connecting:
            title = L"Connecting to " + name;
            text = profile.gateway.empty()
                       ? L"Looking for the server at " + profile.address + L"."
                       : L"Going through " + profile.gateway + L" to " + profile.address + L".";
            if (established) text = L"Waiting for the first picture.";
            break;
        case State::SignIn:
            icon = Key;
            title = L"Sign in to " + name;
            text = !problem.empty()          ? problem
                   : !login.password.empty() ? L"This server also asks for a user name."
                   : needUser                ? L"This server asks for a user name and password."
                                             : L"This server asks for a password.";
            if (!problem.empty()) tone = Tone::Danger;
            yes = L"Connect";
            break;
        case State::Trust:
            icon = keyChanged ? Warning : Shield;
            tone = keyChanged ? Tone::Danger : Tone::Normal;
            title = keyChanged ? L"The key of this server has changed" : L"Is this the right server?";
            text = keyChanged
                       ? L"This is normal after the server was set up again. It also happens when someone "
                         L"intercepts the connection. Continue only if you know why the key is different."
                       : L"The connection is encrypted, but this PC does not know " + name +
                             L" yet. Compare this key with the one that the server shows. A Slate VNC "
                             L"server lists it in Activity.";
            yes = keyChanged ? L"Trust the new key" : L"Trust and connect";
            break;
        case State::Exposed:
            icon = Warning;
            tone = Tone::Danger;
            title = hidden ? L"The server no longer shows its key" : L"The connection is not encrypted";
            text = hidden ? name + L" proved who it is before. Without its key, someone else could answer in "
                                   L"its place. Connect only if you know why this has changed."
                          : name + L" encrypted its connections before. Someone on the way may have turned "
                                   L"that off to see your password, keys and screen. Connect only if you "
                                   L"know why this has changed.";
            yes = L"Connect anyway";
            break;
        case State::Waiting: {
            icon = Unplug;
            tone = Tone::Caution;
            title = L"Connection lost";
            const auto now = GetTickCount64();
            const auto left = retryAt > now ? (retryAt - now + 999) / 1000 : 0;
            text = problem + L" Trying again in " + std::to_wstring(left) +
                   (left == 1 ? L" second." : L" seconds.");
            yes = L"Reconnect now";
            no = L"Close";
            break;
        }
        default:
            icon = Warning;
            tone = Tone::Danger;
            title = liveSince || established ? L"Disconnected" : L"Could not connect";
            if (established) tone = Tone::Normal, icon = Unplug;
            text = problem;
            yes = profile.address.empty() ? L"" : established ? L"Reconnect" : L"Try again";
            no = L"Close";
        }
        y += 24;
        if (show) {
            g.box({x + 22, y, 36, 36}, 8, t.base, t.line);
            if (state == State::Connecting)
                g.arc(x + 31, y + 9, 18, spin, 270, t.text);
            else
                g.icon(icon, x + 31, y + 9, 18, tone == Tone::Normal ? t.text : toneColor(t, tone));
        }
        y += g.paragraph(left, y, room, title, Heading, show ? t.text : CLR_INVALID) + 5;
        y += g.paragraph(left, y, room, text, Body,
                         !show                                            ? CLR_INVALID
                         : state == State::SignIn && tone == Tone::Danger ? t.red
                                                                          : t.subtle) +
             14;
        if (state == State::SignIn) {
            if (needUser) {
                if (show) field(g, UserField, {left, y + 24, room, 33}, L"User name");
                y += 67;
            }
            if (needPassword) {
                if (show) {
                    const Rect r{left, y + 24, room, 33};
                    field(g, PasswordField, r,
                          login.password.empty() ? L"Password" : L"Password  ·  already entered", 26);
                    button(g, {.id = RevealPassword,
                               .area = {r.right() - 32, r.y + 2, 29, 29},
                               .icon = revealed ? Hide : Eye,
                               .tip = revealed ? L"Hide password" : L"Show password"});
                }
                y += 67;
            }
            if (!profile.id.empty()) {
                if (show) check(g, Remember, {left, y, room, 24}, L"Remember on this PC", remember);
                y += 34;
            }
        } else if (state == State::Trust) {
            if (show) {
                g.box({left, y, room, 58}, 7, t.panel, t.line);
                g.label({left + 12, y + 7, room - 60, 20}, L"pin-sha256", Tag, t.muted);
                g.label({left + 12, y + 28, room - 20, 22}, widen(proof.pin), Mono, t.text);
                button(g, {.id = CopyKey,
                           .area = {left + room - 34, y + 3, 30, 26},
                           .icon = Copy,
                           .tip = L"Copy the key"});
            }
            y += 72;
        }
        if (show) {
            int right = x + w - 24;
            if (!yes.empty()) {
                const int b = g.width(yes, Medium) + 36;
                button(g, {.id = Accept,
                           .area = {right - b, y, b, 34},
                           .text = yes,
                           .look = risky() ? Look::Danger : Look::Primary});
                right -= b + 10;
            }
            const int b = g.width(no, Medium) + 36;
            button(g, {.id = Refuse, .area = {right - b, y, b, 34}, .text = no, .look = Look::Border});
        }
        return y + 34 + 22 - start;
    }
    void paintBar(Shell& on, Draw& g, int w) const {
        const auto& t = g.t;
        g.box({0, 0, w, bar}, 0, t.base, t.edge);
        DrawIconEx(g.dc, px(14), px(13), fonts.icon, px(18), px(18), 0, nullptr, DI_NORMAL);
        on.button(g, {.id = Disconnect, .area = {w - 40, 6, 34, 32}, .icon = Close, .tip = L"Disconnect"});
        on.button(g, {.id = MinButton, .area = {w - 76, 6, 34, 32}, .icon = Minimize, .tip = L"Minimize"});
        const int right = paintTools(on, g, w - 84);
        paintTitle(g, 42, right - 12);
    }
    std::vector<std::pair<Text, Text>> details() const {
        const auto s = client->statistics();
        std::lock_guard lock(talk);
        const auto shape = [&](Colors c) {
            return c == Colors::Full ? L"16.7 million" : c == Colors::Thousands ? L"65,536" : L"256";
        };
        std::vector<std::pair<Text, Text>> rows{
            {L"Server", widen(remoteName)},
            {L"Address", profile.address + (profile.gateway.empty() ? L"" : L" through " + profile.gateway)},
            {L"Screen", size(remoteW, remoteH) + L", " + shape(profile.colors) + L" colors"},
            {L"Protocol", L"RFB 3." + std::to_wstring(about.minor)},
            {L"Sign-in", widen(about.method)},
            {L"Encryption", about.cipher.empty() ? L"None" : widen(about.cipher)},
            {L"Encoding",
             widen(encodingName(s.encoding)) + (s.pushed ? L", sent as it changes" : L", on request")},
            {L"Round trip", s.latency < 0 ? L"Unknown" : roundTrip(s.latency)},
            {L"To the display", decimal(s.decode, 1) + L" ms after an update starts to arrive"},
            {L"Bandwidth",
             s.bandwidth > 0 ? decimal(s.bandwidth, 0) + L" Mbit/s measured" : L"Not measured yet"},
            {L"Traffic", amount(double(s.received)) + L" received, " + amount(double(s.sent)) + L" sent"},
            {L"Drawing", surface.accelerated() ? L"Direct3D" : L"GDI"}};
        if (rows[0].second.empty()) rows.erase(rows.begin());
        return rows;
    }
    void paintInfo(Draw& g, int w, int h) const {
        g.box({0, 0, w, h}, 0, g.t.base, g.t.edge);
        g.label({16, 10, w - 32, 24}, L"Connection details", Strong, g.t.text);
        int y = 40;
        for (auto& [name, text] : details()) {
            g.label({16, y, 104, 22}, name, Small, g.t.muted);
            g.label({122, y, w - 136, 22}, text, Small, g.t.text);
            y += 23;
        }
    }
    void toggleInfo(const Shell& from) {
        if (info && info->visible()) {
            info->hide();
            redraw();
            return;
        }
        const RECT r = from.screenArea(InfoButton);
        if (!info) info = std::make_unique<Overlay>(*this, true);
        const int w = px(436), h = px(48 + 23 * int(details().size()));
        RECT inside{};
        GetWindowRect(hwnd, &inside);
        const int x = std::clamp(int(r.right) - w, int(inside.left) + px(8),
                                 std::max(int(inside.left) + px(8), int(inside.right) - w - px(8)));
        info->show(x, r.bottom + px(8), w, h, fonts.dpi);
        redraw();
    }

    // --- Commands ---
    void action(int id) override { command(id, *this); }
    // Whether going on may be a mistake, so it takes more than the Return key.
    bool risky() const { return state == State::Exposed || (state == State::Trust && keyChanged); }
    void enter() override {
        if (state != State::Live && state != State::Connecting && !risky()) accept();
    }
    void escape() override {
        if (state != State::Live) close();
    }
    void command(int id, const Shell& from) {
        switch (id) {
        case MinButton:
            ShowWindow(hwnd, SW_MINIMIZE);
            break;
        case MaxButton:
            ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE);
            break;
        case CloseButton:
        case Refuse:
        case Disconnect:
            close();
            break;
        case Accept:
            accept();
            break;
        case RevealPassword:
            reveals(!revealed);
            break;
        case Remember:
            remember = !remember;
            redraw();
            break;
        case CopyKey:
            setText(hwnd, widen(proof.pin));
            break;
        case FullButton:
            toggleFull();
            break;
        case InfoButton:
            toggleInfo(from);
            break;
        case KeysButton:
        case ViewButton:
        case PictureButton:
        case CameraButton:
            openMenu(id, from);
            break;
        default:
            choose(id);
        }
    }
    void reveals(bool on) {
        revealed = on;
        HWND h = fieldWindow(PasswordField);
        SendMessageW(h, EM_SETPASSWORDCHAR, on ? 0 : 0x25cf, 0);
        InvalidateRect(h, nullptr, TRUE);
        redraw();
    }
    int choice(int id, const Shell& from, const std::vector<Item>& items) {
        keyboard.release();
        keyboard.grab(nullptr);
        busy = true;
        const int chosen = menu(hwnd, from.screenArea(id), true, items);
        busy = false;
        grab();
        return chosen;
    }
    void openMenu(int id, const Shell& from) {
        if (state != State::Live) return;
        std::vector<Item> items;
        const auto add = [&](int choice, const wchar_t* text, bool on = false, const wchar_t* keys = L"",
                             bool enabled = true, Icon icon = None) {
            items.push_back(
                {.id = choice, .text = text, .icon = icon, .keys = keys, .checked = on, .enabled = enabled});
        };
        const auto head = [&](const wchar_t* text) {
            items.push_back({.text = text, .kind = Item::Heading});
        };
        const auto line = [&] { items.push_back({.kind = Item::Line}); };
        const bool may = !profile.viewOnly;
        if (id == KeysButton) {
            add(SendCad, L"Ctrl+Alt+Del", false, L"Ctrl+Alt+End", may);
            add(SendCtrlEsc, L"Ctrl+Esc", false, L"", may);
            add(SendAltTab, L"Alt+Tab", false, L"", may);
            add(SendAltF4, L"Alt+F4", false, L"", may);
            add(SendSuper, L"Windows key", false, L"", may);
            add(SendPrint, L"Print Screen", false, L"", may);
            line();
            add(TypeClipboard, L"Type the text on the clipboard", false, L"", may, Paste);
            line();
            head(L"Alt+Tab, Windows key and the like");
            add(KeysWhenFull, L"Send them from a full screen", !profile.systemKeys);
            add(KeysAlways, L"Send them from a window too", profile.systemKeys);
            if (client->canRestart()) {
                line();
                head(L"Remote computer");
                add(ShutDown, L"Shut down…", false, L"", may, slate::Power);
                add(Restart, L"Restart…", false, L"", may);
                add(Reset, L"Reset…", false, L"", may);
            }
        } else if (id == ViewButton) {
            head(L"Size");
            add(ScaleTo, L"Fit the window", !profile.scale);
            for (int percent : {50, 75, 100, 125, 150, 200}) {
                items.push_back({.id = ScaleTo + percent,
                                 .text = std::to_wstring(percent) + L" %",
                                 .checked = profile.scale == percent});
            }
            add(FollowWindow, L"Resize the remote screen with the window", profile.follow, L"",
                client->canResize());
            line();
            add(FullButton, L"Full screen", full, L"Ctrl+Alt+Enter");
            if (GetSystemMetrics(SM_CMONITORS) > 1)
                add(EveryDisplay, L"Use every display", profile.everyDisplay);
            line();
            add(ViewOnly, L"View only", profile.viewOnly, L"Ctrl+Alt+Shift+V");
            add(ShareClipboard, L"Share the text clipboard", profile.clipboard);
            line();
            add(RefreshNow, L"Refresh the picture", false, L"Ctrl+Alt+Shift+R", true, slate::Refresh);
            add(UseGpu, L"Draw with the graphics card", gpu);
        } else if (id == PictureButton) {
            items = pictureChoices(profile);
        } else {
            add(SavePicture, L"Save as a PNG file", false, L"Ctrl+Alt+Shift+S");
            add(CopyPicture, L"Copy to the clipboard");
        }
        if (const int chosen = choice(id, from, items)) command(chosen, from);
    }
    void choose(int id) {
        if (state != State::Live) return;
        using namespace key;
        switch (id) {
        case SendCad:
            return keyboard.press({LeftControl, LeftAlt, Delete});
        case SendCtrlEsc:
            return keyboard.press({LeftControl, Escape});
        case SendAltTab:
            return keyboard.press({LeftAlt, Tab});
        case SendAltF4:
            return keyboard.press({LeftAlt, F1 + 3});
        case SendSuper:
            return keyboard.press({LeftSuper});
        case SendPrint:
            return keyboard.press({Print});
        case TypeClipboard:
            if (auto text = clipboardText(nullptr, 20000)) {
                typing = widen(*text);
                SetTimer(hwnd, typeTimer, 10, nullptr);
            } else
                tell(L"There is no text on the clipboard");
            return;
        case KeysWhenFull:
        case KeysAlways:
            profile.systemKeys = id == KeysAlways;
            update([&](Profile& p) { p.systemKeys = profile.systemKeys; });
            return grab();
        case ShutDown:
        case Restart:
        case Reset: {
            const wchar_t* words[] = {L"Shut down", L"Restart", L"Reset"};
            const Text word = words[id - ShutDown];
            busy = true;
            const int sure = ask(hwnd, {.title = L"Remote computer",
                                        .heading = word + L" " + profile.title() + L"?",
                                        .body = L"Everyone who uses that computer loses unsaved work.",
                                        .icon = slate::Power,
                                        .tone = Tone::Danger,
                                        .buttons = {word, L"Cancel"}});
            busy = false;
            if (!sure && state == State::Live) client->power(Client::Power(2 + id - ShutDown));
            return;
        }
        case FollowWindow:
            profile.follow = !profile.follow;
            update([&](Profile& p) { p.follow = profile.follow; });
            return followSize();
        case EveryDisplay:
            profile.everyDisplay = !profile.everyDisplay;
            update([&](Profile& p) { p.everyDisplay = profile.everyDisplay; });
            if (full)
                fillDisplay();
            else if (profile.everyDisplay)
                toggleFull();
            return;
        case ViewOnly:
            keyboard.release();
            letGo();
            profile.viewOnly = !profile.viewOnly;
            update([&](Profile& p) { p.viewOnly = profile.viewOnly; });
            tell(profile.viewOnly ? L"View only" : L"Keyboard and mouse are on");
            showCursor();
            if (profile.viewOnly && reported) {
                // Not every server also reports where this window moved the pointer.
                if (!std::exchange(located, true)) {
                    std::lock_guard lock(talk);
                    pointerX = std::max(lastX, 0);
                    pointerY = std::max(lastY, 0);
                }
                showPointer();
            }
            grab();
            return titled();
        case ShareClipboard:
            profile.clipboard = !profile.clipboard;
            update([&](Profile& p) { p.clipboard = profile.clipboard; });
            clipboardSeen = 0;
            return shareClipboard();
        case RefreshNow:
            return client->refresh();
        case UseGpu:
            gpu = !gpu;
            setSetting(L"GraphicsCard", gpu);
            return replaceScreen();
        case SavePicture:
        case CopyPicture:
            return takePicture(id == SavePicture);
        }
        if (const auto colors = profile.colors; choosePicture(profile, id)) {
            update([&](Profile& p) {
                p.quality = profile.quality;
                p.colors = profile.colors;
                p.encoding = profile.encoding;
            });
            if (colors == profile.colors) return client->prefer(profile.quality, profile.encoding);
            // What is on its way still has the old format, so start over.
            leaveScreen();
            connect();
        } else if (id >= ScaleTo) {
            profile.scale = id - ScaleTo;
            update([&](Profile& p) { p.scale = profile.scale; });
            layout();
            followSize();
        }
    }
    // Shortcuts for this window. Everything else goes to the server.
    bool shortcut(UINT vk) {
        const auto held = [](int k) { return GetKeyState(k) < 0; };
        // AltGr is Ctrl+Alt for Windows, and with Shift it types letters such as Ś or Í.
        if (!held(VK_CONTROL) || !held(VK_MENU) || keyboard.typesWithAltGr(vk)) return false;
        int id = 0;
        if (held(VK_SHIFT))
            id = vk == 'F'   ? FullButton
                 : vk == 'V' ? ViewOnly
                 : vk == 'R' ? RefreshNow
                 : vk == 'S' ? SavePicture
                 : vk == 'I' ? InfoButton
                 : vk == 'M' ? MinButton
                 : vk == 'K' ? KeysButton
                 : vk == 'D' ? Disconnect
                             : 0;
        else
            id = vk == VK_RETURN ? FullButton : vk == VK_END ? SendCad : 0;
        if (!id) return false;
        swallowed = int(vk);
        keyboard.release();
        command(id, toolbar && toolbar->visible() ? static_cast<const Shell&>(*toolbar) : *this);
        return true;
    }
    void tell(const Text& text) {
        hint = text;
        SetTimer(hwnd, hintTimer, 4000, nullptr);
        redraw();
        if (full) {
            barUntil = GetTickCount64() + 2500;
            if (toolbar) toolbar->redraw();
        }
    }

    // --- Pictures ---
    void takePicture(bool save) {
        if (taking.exchange(true)) return;
        if (camera.joinable()) camera.join();
        camera = std::thread([this, save, name = profile.title()] {
            const wchar_t* result = L"There is no picture yet";
            HBITMAP copied{};
            try {
                if (Framebuffer image; surface.copy(image)) {
                    result =
                        save ? L"Windows could not save the picture" : L"Windows could not copy the picture";
                    if (!save)
                        copied = bitmapOf(image);
                    else if (const Text path = pictureFile(name); writePicture(image, path)) {
                        note(L"Saved a picture to " + path);
                        result = L"Saved to Pictures\\Slate VNC";
                    } else
                        DeleteFileW(path.c_str());
                }
            } catch (const std::bad_alloc&) {
                result = L"There is not enough memory for the picture";
            }
            if (!PostMessageW(hwnd, pictureEvent, WPARAM(copied), LPARAM(result)) && copied)
                DeleteObject(copied);
            taking = false;
        });
    }
    // Reserves a name that no other picture has.
    static Text pictureFile(Text name) {
        const Text folder = pictureFolder() + L"\\Slate VNC\\";
        CreateDirectoryW(folder.c_str(), nullptr);
        SYSTEMTIME now{};
        GetLocalTime(&now);
        wchar_t time[40]{};
        swprintf(time, 40, L" %04d-%02d-%02d %02d-%02d-%02d", now.wYear, now.wMonth, now.wDay, now.wHour,
                 now.wMinute, now.wSecond);
        name.resize(std::min<size_t>(name.size(), 80));
        for (auto& c : name)
            if (c < 32 || wcschr(L"\\/:*?\"<>|", c)) c = L'-';
        const Text start = folder + name + time;
        Text path = start + L".png";
        for (int n = 2; n < 100; ++n) {
            if (Handle(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr)) ||
                GetLastError() != ERROR_FILE_EXISTS)
                break;
            path = start + L" (" + std::to_wstring(n) + L").png";
        }
        return path;
    }
    static bool writePicture(Framebuffer& image, const Text& path) {
        namespace G = Gdiplus;
        G::Bitmap bitmap(image.width(), image.height(), image.width() * 4, PixelFormat32bppRGB,
                         reinterpret_cast<BYTE*>(image.at(0, 0)));
        const CLSID png{0x557cf406, 0x1a04, 0x11d3, {0x9a, 0x73, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e}};
        return bitmap.Save(path.c_str(), &png, nullptr) == G::Ok;
    }
    static HBITMAP bitmapOf(const Framebuffer& image) {
        BITMAPINFO head{};
        head.bmiHeader = {
            sizeof(BITMAPINFOHEADER), image.width(), -image.height(), 1, 32, BI_RGB, 0, 0, 0, 0, 0};
        HDC dc = GetDC(nullptr);
        HBITMAP bitmap = CreateDIBitmap(dc, &head.bmiHeader, CBM_INIT, image.at(0, 0), &head, DIB_RGB_COLORS);
        ReleaseDC(nullptr, dc);
        return bitmap;
    }
    void pictureTaken(HBITMAP copied, const wchar_t* result) {
        if (!copied) return tell(result);
        if (setPicture(hwnd, copied)) return tell(L"Copied the picture");
        DeleteObject(copied);
        tell(L"Another program uses the clipboard");
    }

    // --- Clipboard ---
    void shareClipboard() {
        if (state != State::Live || !profile.clipboard || profile.viewOnly || GetForegroundWindow() != hwnd)
            return;
        const DWORD now = GetClipboardSequenceNumber();
        if (now && now == clipboardSeen) return;
        // One character too many is enough to see that there are too many.
        bool taken = false;
        const auto text = clipboardText(hwnd, Client::maxText + 1, &taken);
        if (taken) return clipboardLater();
        clipboardSeen = now;
        if (text && !text->empty() && !client->copy(*text))
            tell(L"The text on the clipboard is too long for the server");
    }
    void receiveClipboard() {
        // A session in the background must not replace what someone copies elsewhere.
        const bool mine = GetForegroundWindow() == hwnd || GetTickCount64() - blurredAt < 2000;
        if (!profile.clipboard || !mine) return;
        std::string text;
        DWORD then;
        {
            std::lock_guard lock(talk);
            text.swap(copiedText);
            then = copiedAt;
        }
        // What someone copied on this PC since then is newer.
        const DWORD now = GetClipboardSequenceNumber();
        if (text.empty() || (now != then && now != clipboardMine)) return;
        Text out;
        for (wchar_t c : widen(text)) {
            if (c == L'\n') out += L'\r';
            if (c) out += c;
        }
        bool taken = false;
        setText(hwnd, out, &taken);
        if (taken) {
            std::lock_guard lock(talk);
            if (copiedText.empty()) copiedText.swap(text);
            return clipboardLater();
        }
        clipboardSeen = clipboardMine = GetClipboardSequenceNumber();
    }
    // Another program has the clipboard open. Tries again soon, but no input waits for that.
    void clipboardLater() { SetTimer(hwnd, clipboardTimer, 15, nullptr); }

    // --- Keyboard and mouse ---
    void grab() {
        const bool on = state == State::Live && !busy && !profile.viewOnly && (full || profile.systemKeys) &&
                        GetFocus() == hwnd;
        keyboard.grab(on ? hwnd : nullptr);
    }
    void focused() {
        if (state != State::Live) return;
        keyboard.follow(client->usesScanCodes(), client->serverLocks());
        if (!profile.viewOnly) keyboard.matchLocks();
        grab();
        receiveClipboard();
        shareClipboard();
    }
    void letGo() {
        if (!buttons) return;
        buttons = 0;
        if (client) client->pointer(std::max(lastX, 0), std::max(lastY, 0), 0);
        if (GetCapture() == screen) ReleaseCapture();
    }
    bool translate(MSG& m) override {
        const bool typed = m.message >= WM_KEYFIRST && m.message <= WM_KEYLAST;
        if (state != State::Live || m.hwnd != hwnd || (!typed && m.message != Keyboard::grabbed))
            return state != State::Live && Shell::translate(m);
        for (MSG before; keyboard.early(m);) {
            // Without any in line, Windows used them for something else.
            if (!PeekMessageW(&before, hwnd, WM_KEYFIRST, WM_KEYLAST, PM_REMOVE)) break;
            if (!translate(before)) DispatchMessageW(&before);
        }
        const bool down = m.message == WM_KEYDOWN || m.message == WM_SYSKEYDOWN;
        const bool up = m.message == WM_KEYUP || m.message == WM_SYSKEYUP;
        if ((down || up) && int(m.wParam) == swallowed) {
            // A new press means that a menu or another window saw how the last one ended.
            const bool more = down && m.lParam & 1 << 30;
            if (!more) swallowed = 0;
            if (more || up) return true;
        }
        if (down && shortcut(UINT(m.wParam))) return true;
        if (typed && !down && !up && m.message != WM_CHAR) return true;
        if (down && !typing.empty()) typing.clear();
        keyboard.follow(client->usesScanCodes(), client->serverLocks());
        return keyboard.message(m.message, m.wParam, m.lParam) || m.message == Keyboard::grabbed;
    }
    // The pixel of the remote screen below this one.
    std::pair<int, int> remote(int x, int y) {
        std::lock_guard lock(sizes);
        if (target.empty()) return {0, 0};
        const auto map = [](int v, int from, int to) {
            return std::clamp(int(std::int64_t(v) * to / from), 0, std::max(0, to - 1));
        };
        return {map(std::max(0, x - target.x), target.w, remoteW),
                map(std::max(0, y - target.y), target.h, remoteH)};
    }
    void sendPointer(unsigned now) {
        buttons = now;
        movedAt = GetTickCount64();
        if (profile.viewOnly) return;
        client->pointer(lastX, lastY, now);
    }
    void moved(int x, int y) {
        const auto [rx, ry] = remote(x, y);
        if (rx == lastX && ry == lastY) return;
        lastX = rx;
        lastY = ry;
        sendPointer(buttons);
        if (!profile.viewOnly) {
            located = false; // The one on this PC is enough again.
            showPointer();
        }
        pan(x, y);
    }
    // Moves a picture that is larger than the window while the pointer is at an edge.
    void pan(int x, int y) {
        int dx = 0, dy = 0;
        {
            std::lock_guard lock(sizes);
            const int edge = std::min({px(28), areaW / 6, areaH / 6});
            const auto pull = [&](int at, int size) {
                return at < edge ? at - edge : at >= size - edge ? at - (size - edge) + 1 : 0;
            };
            if (target.w > areaW) dx = pull(x, areaW);
            if (target.h > areaH) dy = pull(y, areaH);
            const int wantX = std::clamp(panX + dx, 0, std::max(0, target.w - areaW)),
                      wantY = std::clamp(panY + dy, 0, std::max(0, target.h - areaH));
            if (wantX == panX && wantY == panY) {
                KillTimer(hwnd, panTimer);
                return;
            }
            panX = wantX;
            panY = wantY;
        }
        arrange();
        SetTimer(hwnd, panTimer, 15, nullptr);
    }
    void keepPanning() {
        POINT p{};
        GetCursorPos(&p);
        if (WindowFromPoint(p) != screen) {
            KillTimer(hwnd, panTimer);
            return;
        }
        ScreenToClient(screen, &p);
        const auto [rx, ry] = remote(p.x, p.y);
        if (rx != lastX || ry != lastY) {
            lastX = rx;
            lastY = ry;
            sendPointer(buttons);
        }
        pan(p.x, p.y);
    }
    void wheel(int delta, bool sideways) {
        if (lastX < 0) return; // The mouse was not over the picture yet.
        int& sum = sideways ? wheelX : wheelY;
        if ((sum > 0) != (delta > 0)) sum = 0;
        sum += delta;
        const unsigned up = sideways ? 64 : 8, down = sideways ? 32 : 16;
        for (; std::abs(sum) >= WHEEL_DELTA; sum -= sum > 0 ? WHEEL_DELTA : -WHEEL_DELTA) {
            const unsigned kept = buttons;
            sendPointer(kept | (sum > 0 ? up : down));
            sendPointer(kept);
        }
    }
    void showCursor() {
        std::shared_ptr<const CursorShape> now;
        {
            std::lock_guard lock(talk);
            now = shape;
        }
        cursorNow = now && now->w > 0 && now->h > 0 ? *now : dotShape();
        const bool visible =
            std::any_of(cursorNow.pixels.begin(), cursorNow.pixels.end(), [](Pixel p) { return p >> 24; });
        if (!visible) cursorNow = dotShape();
        cursorScale = ratio();
        // Close to the original size, sharp is better than exact.
        const double by = now && std::abs(cursorScale - 1) > 0.15 ? std::clamp(cursorScale, 0.5, 4.0) : 1;
        HCURSOR old = std::exchange(arrow, cursorOf(cursorNow, by));
        POINT p{};
        GetCursorPos(&p);
        if (WindowFromPoint(p) == screen) SetCursor(pointerShape());
        if (old) DestroyCursor(old);
    }
    HCURSOR pointerShape() const {
        return profile.viewOnly || !arrow ? LoadCursorW(nullptr, IDC_ARROW) : arrow;
    }
    // Someone else, or the server itself, moved the pointer.
    void movedElsewhere() {
        std::unique_lock lock(talk);
        const bool mine = (pointerX == lastX && pointerY == lastY) || GetTickCount64() - movedAt < 600;
        lock.unlock();
        reported = true;
        located = profile.viewOnly || !mine;
        showPointer();
    }
    void showPointer() {
        Surface::Pointer p;
        if (located) {
            std::lock_guard lock(talk);
            // A server that draws the pointer into its picture sends an empty shape.
            if (shape && shape->w > 0 && shape->h > 0) p = {shape, pointerX, pointerY};
        }
        surface.show(p);
    }

    void tick() {
        if (state == State::Connecting && established && GetTickCount64() - connectedAt > 2500) goLive();
        if (state == State::Waiting) {
            if (GetTickCount64() >= retryAt) return connect();
            redraw();
        }
        if (state != State::Live) return;
        const auto now = client->statistics();
        const auto at = GetTickCount64();
        const double seconds = double(at - sampledAt) / 1000;
        if (seconds < 0.9) return;
        const double updates = double(now.updates - std::min(previous.updates, now.updates)) / seconds,
                     bits = double(now.received - std::min(previous.received, now.received)) * 8 / seconds;
        previous = now;
        sampledAt = at;
        const Text next = roundTrip(now.latency) + L"  ·  " + decimal(updates, 0) + L" updates/s  ·  " +
                          decimal(bits / 1e6, bits < 1e7 ? 1 : 0) + L" Mbit/s";
        rateTone = now.latency < 0     ? Tone::Normal
                   : now.latency < 40  ? Tone::Good
                   : now.latency < 150 ? Tone::Caution
                                       : Tone::Danger;
        if (rate != next) {
            rate = next;
            redraw();
            if (toolbar && toolbar->visible()) toolbar->redraw();
        }
        if (info && info->visible()) info->redraw();
    }

    // What the network thread told this window.
    void hear(UINT event) {
        const unsigned bit = 1u << (event - promptEvent);
        if (resting || !(told & bit)) return;
        told &= ~bit;
        switch (event) {
        case promptEvent:
            if (prompting && state != question) {
                if (question == State::SignIn) problem.clear();
                change(question);
            }
            break;
        case sizeEvent:
            if (state == State::Connecting) fitWindow();
            layout();
            break;
        case firstEvent:
            goLive();
            break;
        case cursorEvent:
            showCursor();
            showPointer();
            break;
        case pointerEvent:
            movedElsewhere();
            break;
        case clipboardEvent:
            receiveClipboard();
            break;
        case bellEvent:
            MessageBeep(MB_OK);
            break;
        case nameEvent:
            titled();
            break;
        case abilityEvent:
            followSize();
            break;
        case remarkEvent: {
            std::unique_lock lock(talk);
            const Text text = widen(remark);
            lock.unlock();
            tell(text);
            break;
        }
        case endEvent:
            ended();
            break;
        case surfaceEvent: {
            // A graphics card can lose everything, for example when it gets a new driver. That is
            // worth another start. If it did not work at all or fails again soon, GDI takes over.
            const auto now = GetTickCount64();
            gpu = surface.accelerated() && now - std::exchange(troubleAt, now) > 30000;
            note(gpu ? L"The graphics card starts again" : L"Drawing without the graphics card");
            replaceScreen();
            break;
        }
        }
        // Windows hands out these messages before input, and timers after it. So if some input
        // waits, it comes first now, even if the server never pauses.
        if (HIWORD(GetQueueStatus(QS_MOUSE | QS_KEY)))
            resting = SetTimer(hwnd, restTimer, USER_TIMER_MINIMUM, nullptr);
    }

    LRESULT handle(UINT msg, WPARAM wp, LPARAM lp) override {
        if (msg >= promptEvent && msg < pictureEvent) {
            hear(msg);
            return 0;
        }
        switch (msg) {
        case pictureEvent:
            pictureTaken(HBITMAP(wp), reinterpret_cast<const wchar_t*>(lp));
            return 0;
        case WM_TIMER:
            if (wp == tickTimer) tick();
            if (wp == spinTimer) {
                spin = (spin + 12) % 360;
                redraw();
            }
            if (wp == followTimer) {
                KillTimer(hwnd, followTimer);
                followSize();
            }
            if (wp == panTimer) keepPanning();
            if (wp == barTimer) watchBar();
            if (wp == typeTimer) {
                // In small portions, so a slow server does not lose any.
                size_t n = std::min<size_t>(8, typing.size());
                if (n && n < typing.size() && IS_HIGH_SURROGATE(typing[n - 1])) ++n; // Its other half.
                if (state == State::Live) keyboard.type(typing.substr(0, n));
                typing.erase(0, n);
                if (typing.empty()) KillTimer(hwnd, typeTimer);
            }
            if (wp == restTimer) {
                KillTimer(hwnd, restTimer);
                resting = false;
                for (UINT event = promptEvent; event < pictureEvent; ++event)
                    hear(event);
            }
            if (wp == clipboardTimer) {
                KillTimer(hwnd, clipboardTimer);
                receiveClipboard();
                shareClipboard();
            }
            if (wp == hintTimer) {
                KillTimer(hwnd, hintTimer);
                hint.clear();
                redraw();
                if (toolbar) toolbar->redraw();
            }
            break;
        case WM_SIZE:
            if (client) client->show(wp != SIZE_MINIMIZED);
            if (wp == SIZE_MINIMIZED) break;
            if (info) info->hide();
            Shell::handle(msg, wp, lp);
            if (screen) layout();
            if (state == State::Live && profile.follow) SetTimer(hwnd, followTimer, 250, nullptr);
            return 0;
        case WM_MOVE:
            if (info) info->hide();
            break;
        case WM_DPICHANGED:
            if (full) {
                scale(HIWORD(wp));
                fillDisplay();
                return 0;
            }
            break;
        case WM_DISPLAYCHANGE:
            if (full) fillDisplay();
            break;
        case WM_SETFOCUS:
            focused();
            break;
        case WM_KILLFOCUS:
            keyboard.release();
            keyboard.grab(nullptr);
            letGo();
            blurredAt = GetTickCount64();
            break;
        case WM_ACTIVATE:
            if (LOWORD(wp) != WA_INACTIVE && state == State::Live) {
                SetFocus(hwnd);
                return 0;
            }
            break;
        case WM_CLIPBOARDUPDATE:
            shareClipboard();
            return 0;
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL:
            if (state == State::Live) wheel(GET_WHEEL_DELTA_WPARAM(wp), msg == WM_MOUSEHWHEEL);
            return 0;
        case WM_SYSCOMMAND:
            // Alt and Alt+Space belong to the server.
            if (state == State::Live && (wp & 0xfff0) == SC_KEYMENU) return 0;
            if ((wp & 0xfff0) == SC_SCREENSAVE && full) return 0;
            break;
        case WM_CLOSE:
            remember = false;
            keepPlace();
            DestroyWindow(hwnd);
            return 0;
        case WM_ENDSESSION:
            if (wp) DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY: {
            leave();
            std::lock_guard lock(sessionsGuard);
            sessions.erase(hwnd);
            break;
        }
        }
        return Shell::handle(msg, wp, lp);
    }
    LRESULT pointerMessage(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
        const auto press = [&](unsigned button, bool down) {
            moved(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            if (down) {
                if (GetFocus() != hwnd) SetFocus(hwnd);
                SetCapture(h);
            }
            sendPointer(down ? buttons | button : buttons & ~button);
            if (!buttons) ReleaseCapture();
            return 0;
        };
        switch (msg) {
        case WM_MOUSEMOVE:
            moved(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            return 0;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
            return press(1, true);
        case WM_LBUTTONUP:
            return press(1, false);
        case WM_MBUTTONDOWN:
        case WM_MBUTTONDBLCLK:
            return press(2, true);
        case WM_MBUTTONUP:
            return press(2, false);
        case WM_RBUTTONDOWN:
        case WM_RBUTTONDBLCLK:
            return press(4, true);
        case WM_RBUTTONUP:
            return press(4, false);
        case WM_XBUTTONDOWN:
        case WM_XBUTTONDBLCLK:
        case WM_XBUTTONUP:
            press(HIWORD(wp) == XBUTTON1 ? 128 : 256, msg != WM_XBUTTONUP);
            return TRUE;
        case WM_CAPTURECHANGED:
            if (HWND(lp) != h) letGo();
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lp) != HTCLIENT) break;
            SetCursor(pointerShape());
            return TRUE;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            ValidateRect(h, nullptr);
            surface.refresh();
            return 0;
        }
        return DefWindowProcW(h, msg, wp, lp);
    }
    static LRESULT CALLBACK screenProcedure(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_NCCREATE)
            SetWindowLongPtrW(h, GWLP_USERDATA,
                              LONG_PTR(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
        auto w = reinterpret_cast<SessionWindow*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        return w && w->screen == h ? w->pointerMessage(h, msg, wp, lp) : DefWindowProcW(h, msg, wp, lp);
    }
    void makeScreen() {
        WNDCLASSW cls{};
        cls.lpfnWndProc = screenProcedure;
        cls.hInstance = module();
        cls.lpszClassName = L"SlateVNC.Screen";
        RegisterClassW(&cls);
        screen = CreateWindowExW(0, cls.lpszClassName, L"", WS_CHILD | WS_CLIPSIBLINGS, 0, 0, 8, 8, hwnd,
                                 nullptr, module(), this);
        surface.attach(screen, gpu);
    }
    void replaceScreen() {
        surface.detach();
        HWND old = std::exchange(screen, nullptr);
        if (old) DestroyWindow(old);
        makeScreen();
        layout();
        if (state != State::Live) return;
        ShowWindow(screen, SW_SHOWNA);
        client->repaint();
    }
    void keepPlace() {
        WINDOWPLACEMENT now{};
        now.length = sizeof(now);
        if (full)
            now = before;
        else
            GetWindowPlacement(hwnd, &now);
        if (!fitted || now.showCmd == SW_SHOWMINIMIZED) return;
        update([&](Profile& p) {
            p.place = now.rcNormalPosition;
            p.maximized = now.showCmd == SW_SHOWMAXIMIZED;
        });
    }
    void leave() {
        note(L"Closed");
        keyboard.release();
        keyboard.grab(nullptr);
        RemoveClipboardFormatListener(hwnd);
        toolbar.reset();
        info.reset();
        stopNetwork();
        waitFor(taking, false);
        if (camera.joinable()) camera.join();
        surface.detach();
        client.reset();
    }

  public:
    SessionWindow(const Profile& p, Credentials signIn, std::shared_ptr<Socket> socket)
        : profile(p), incoming(std::move(socket)) {
        parse(narrow(p.address), address);
        if (incoming) {
            address.host = incoming->peer();
            address.port = 0;
        }
        login.user = signIn.user.empty() ? narrow(p.user) : signIn.user;
        login.password = signIn.password.empty() ? unprotect(p.password) : signIn.password;
        gpu = setting(L"GraphicsCard", 1) != 0;
    }
    ~SessionWindow() override {
        if (hwnd) DestroyWindow(hwnd);
        if (arrow) DestroyCursor(arrow);
    }
    void run() {
        const int dpi = dpiFor(GetDesktopWindow());
        RECT work{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        const int w = std::min(int(work.right - work.left), MulDiv(900, dpi, 96)),
                  h = std::min(int(work.bottom - work.top), MulDiv(600, dpi, 96));
        // Do not cover the window before exactly.
        const int offset = MulDiv(26 * ((openSessions()) % 6), dpi, 96);
        const int x = std::min(int(work.left + work.right - w) / 2 + offset, int(work.right) - w),
                  y = std::min(int(work.top + work.bottom - h) / 2 + offset, int(work.bottom) - h);
        if (!create({L"SlateVNC.Session",
                     profile.title() + L" - Slate VNC Viewer",
                     WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                     0,
                     nullptr,
                     {x, y, x + w, y + h}}))
            return;
        {
            std::lock_guard lock(sessionsGuard);
            sessions[hwnd] = profile.id;
        }
        ImmAssociateContext(hwnd, nullptr); // The remote computer has its own input methods.
        addField(UserField, 256);
        addField(PasswordField, 256, nullptr, ES_PASSWORD);
        for (int size : {ICON_BIG, ICON_SMALL})
            SendMessageW(hwnd, WM_SETICON, WPARAM(size), LPARAM(LoadIconW(module(), MAKEINTRESOURCEW(101))));
        showCursor();
        makeScreen();
        connect(); // While the window appears.
        if (profile.place.right > profile.place.left) {
            WINDOWPLACEMENT old{};
            old.length = sizeof(old);
            old.showCmd = SW_HIDE;
            old.rcNormalPosition = profile.place;
            SetWindowPlacement(hwnd, &old);
            fitted = true;
        }
        ready = shown = true;
        reveal(hwnd, profile.maximized ? SW_SHOWMAXIMIZED : SW_SHOW, [this] { present(); });
        SetForegroundWindow(hwnd);
        if (profile.fullScreen) toggleFull();
        AddClipboardFormatListener(hwnd);
        SetTimer(hwnd, tickTimer, 500, nullptr);
        app::changed();
        loop([this] { return hwnd != nullptr; });
    }
};
} // namespace

std::vector<Item> pictureChoices(const Profile& p) {
    std::vector<Item> items;
    const auto list = [&](const wchar_t* title, int base, int now,
                          std::initializer_list<const wchar_t*> names) {
        if (!items.empty()) items.push_back({.kind = Item::Line});
        items.push_back({.text = title, .kind = Item::Heading});
        for (auto name : names) {
            items.push_back({.id = base, .text = name, .checked = !now--});
            ++base;
        }
    };
    list(L"Quality", QualityTo, int(p.quality), {L"Automatic", L"Lossless", L"High", L"Medium", L"Low"});
    list(L"Colors", ColorsTo, int(p.colors), {L"16.7 million", L"65,536", L"256"});
    list(L"Preferred encoding", EncodingTo, p.encoding < 0 ? 0 : -1, {L"Automatic"});
    for (int e : {Tight, ZRLE, Hextile, Zlib, Raw})
        items.push_back(
            {.id = EncodingTo + 1 + e, .text = widen(encodingName(e)), .checked = p.encoding == e});
    return items;
}
bool choosePicture(Profile& p, int choice) {
    if (choice < QualityTo || choice >= EncodingEnd) return false;
    if (choice >= EncodingTo)
        p.encoding = choice - EncodingTo - 1;
    else if (choice >= ColorsTo)
        p.colors = Colors(choice - ColorsTo);
    else
        p.quality = Quality(choice - QualityTo);
    return true;
}
void openSession(const Profile& profile, Credentials login, std::shared_ptr<Socket> incoming) {
    {
        std::lock_guard lock(sessionsGuard);
        ++running;
    }
    // Each session has a thread for its window, so none of them holds up another.
    std::thread([=] {
        hurry(true);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        {
            SessionWindow window(profile, login, incoming);
            window.run();
        }
        hurry(false);
        {
            std::lock_guard lock(sessionsGuard);
            --running;
            sessionsChanged.notify_all();
        }
        app::changed();
    }).detach();
}
int openSessions() {
    std::lock_guard lock(sessionsGuard);
    return int(sessions.size());
}
bool activeSessions() {
    std::lock_guard lock(sessionsGuard);
    return running > 0;
}
bool sessionOpen(const Text& id) {
    std::lock_guard lock(sessionsGuard);
    return std::any_of(sessions.begin(), sessions.end(),
                       [&](auto& s) { return !id.empty() && s.second == id; });
}
bool raiseSession(const Text& id) {
    HWND found{};
    {
        std::lock_guard lock(sessionsGuard);
        for (auto& [h, of] : sessions)
            if (!id.empty() && of == id) found = h;
    }
    if (!found) return false;
    if (IsIconic(found)) ShowWindow(found, SW_RESTORE);
    // Windows may only let it blink in the taskbar. It still is the session to use.
    SetForegroundWindow(found);
    return true;
}
void closeSessions() {
    std::lock_guard lock(sessionsGuard);
    for (auto& [h, of] : sessions)
        PostMessageW(h, WM_CLOSE, 0, 0);
}
void waitForSessions() {
    std::unique_lock lock(sessionsGuard);
    sessionsChanged.wait(lock, [] { return !running; });
}
} // namespace slate
