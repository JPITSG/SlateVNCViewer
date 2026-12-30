#include "manager.hpp"
#include "app.hpp"
#include "session.hpp"
#include "system.hpp"
#include <commdlg.h>
#include <shellapi.h>
#include <windowsx.h>
#include <wtsapi32.h>

namespace slate {
namespace {
constexpr UINT incomingEvent = WM_APP + 20;
constexpr UINT_PTR updateTimer = 1, scrollTimer = 2;
constexpr wchar_t listenLater[] = L"ListenAfterUpdate";
Text number(int n) {
    return std::to_wstring(n);
}
Text stamp(const SYSTEMTIME& t, bool withSeconds) {
    wchar_t s[40]{};
    swprintf(s, 40, L"%04d-%02d-%02d %02d:%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
    if (withSeconds) swprintf(s + wcslen(s), 8, L":%02d", t.wSecond);
    return s;
}
Text lastUsed(std::uint64_t time) {
    if (!time) return L"Never";
    const FILETIME stamp_{DWORD(time), DWORD(time >> 32)};
    SYSTEMTIME utc{}, local{}, now{};
    FileTimeToSystemTime(&stamp_, &utc);
    SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local);
    GetLocalTime(&now);
    const Text s = stamp(local, false);
    const bool today = local.wYear == now.wYear && local.wMonth == now.wMonth && local.wDay == now.wDay;
    return today ? L"Today, " + s.substr(11) : s.substr(0, 10);
}
Text trimmed(Text s) {
    while (!s.empty() && iswspace(s.back()))
        s.pop_back();
    size_t start = 0;
    while (start < s.size() && iswspace(s[start]))
        ++start;
    return s.substr(start);
}
Text lower(Text s) {
    CharLowerBuffW(s.data(), DWORD(s.size()));
    return s;
}
bool matches(const Profile& p, const Text& words) {
    for (auto* text : {&p.name, &p.address, &p.user, &p.gateway})
        if (lower(*text).find(words) != Text::npos) return true;
    return false;
}
} // namespace

bool readFile(const Text& path, Profile& p, Credentials& login) {
    Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
    std::string contents(65536, 0);
    DWORD size = 0;
    if (!file || !ReadFile(file.value, contents.data(), DWORD(contents.size()), &size, nullptr)) return false;
    contents.resize(size);
    ConnectionFile found;
    const bool usable = parseFile(contents, found);
    wipe(contents);
    if (!usable) return false;
    const auto slash = path.find_last_of(L"\\/");
    p.name = path.substr(slash == Text::npos ? 0 : slash + 1);
    p.name.resize(std::min(p.name.size(), p.name.rfind(L'.')));
    p.address = widen(found.address.text());
    p.user = widen(found.user);
    p.viewOnly = found.viewOnly;
    p.shared = found.shared;
    p.fullScreen = found.fullScreen;
    login.user = found.user;
    login.password = found.password;
    wipe(found.password);
    return true;
}

bool Manager::open(bool restored) {
    if (hwnd) {
        toFront(hwnd);
        return true;
    }
    const int dpi = dpiFor(GetDesktopWindow());
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const int w = std::min(int(work.right - work.left), MulDiv(1096, dpi, 96)),
              h = std::min(int(work.bottom - work.top), MulDiv(808, dpi, 96));
    const int x = work.left + (work.right - work.left - w) / 2,
              y = work.top + (work.bottom - work.top - h) / 2;
    if (!create({L"SlateVNC.Viewer",
                 L"Slate VNC Viewer",
                 WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                 0,
                 nullptr,
                 {x, y, x + w, y + h}}))
        return false;
    fields.clear();
    addField(AddressField, 255, L"host, host:1 or host:5901");
    addField(NameField, 80, L"Optional");
    addField(UserField, 255, L"If needed");
    addField(PasswordField, 255, nullptr, ES_PASSWORD);
    addField(GatewayField, 255, L"user@host");
    addField(FilterField, 80, L"Search");
    for (int size : {ICON_BIG, ICON_SMALL})
        SendMessageW(hwnd, WM_SETICON, WPARAM(size), LPARAM(LoadIconW(module(), MAKEINTRESOURCEW(101))));
    DragAcceptFiles(hwnd, TRUE);
    all = loadProfiles();
    filter();
    edit(all.empty() ? Profile() : all.front());
    ready = true;
    reveal(hwnd, SW_SHOW, [this] { present(); });
    SetForegroundWindow(hwnd);
    SetFocus(all.empty() ? fieldWindow(AddressField) : hwnd);
    const bool updated = updates.init(hwnd, restored);
    if (updated)
        app::record(L"Version " SLATE_VERSION L" was installed");
    else if (restored)
        message(L"The update failed. The previous version is back.", true);
    if (const int port = int(setting(listenLater, 0))) {
        setSetting(listenLater, DWORD(0));
        if (updated || restored) listen(port);
    }
    WTSRegisterSessionNotification(hwnd, NOTIFY_FOR_THIS_SESSION);
    SetTimer(hwnd, updateTimer, 500, nullptr);
    return true;
}
bool Manager::connected() const {
    return activeSessions();
}
bool Manager::quiet() const {
    const bool editing = changes && !trimmed(value(AddressField)).empty();
    return !locked && !editing && drag.id.empty() && !IsIconic(hwnd) && IsWindowEnabled(hwnd);
}
void Manager::hold(bool on) {
    if (on) held = listening;
    if (held) listen(on ? 0 : held);
}
void Manager::restart() {
    if (held) setSetting(listenLater, DWORD(held));
    SendMessageW(hwnd, WM_CLOSE, 0, 0);
}
void Manager::message(const Text& text, bool error) {
    hint = text;
    failed = error;
    if (!text.empty() && error) app::record(text);
    redraw();
}
void Manager::filter() {
    const Text words = lower(trimmed(value(FilterField)));
    shown.clear();
    for (int i = 0; i < int(all.size()); ++i)
        if (matches(all[size_t(i)], words)) shown.push_back(i);
    firstRow = 0;
}
int Manager::rowOf(const Text& id) const {
    for (int i = 0; i < int(shown.size()); ++i)
        if (all[size_t(shown[size_t(i)])].id == id) return i;
    return -1;
}
int Manager::landing() const {
    return std::clamp(firstRow, 0, lastTop()) +
           std::clamp((drag.y - drag.grip + 34 - 100) / 68, 0, visibleRows() - 1);
}
void Manager::follow() {
    drag.moved |= landing() != rowOf(drag.id);
    redraw();
}
void Manager::drop() {
    const int from = rowOf(drag.id), to = landing();
    if (from < 0 || from == to) return;
    // Next to the one that had this place. The search may hide others in between.
    const Text neighbor = all[size_t(shown[size_t(to)])].id;
    const auto find = [this](const Text& id) {
        return std::find_if(all.begin(), all.end(), [&](const Profile& p) { return p.id == id; });
    };
    const auto it = find(drag.id);
    const Profile moving = *it;
    all.erase(it);
    all.insert(find(neighbor) + (to > from), moving);
    reorder(all);
}
void Manager::reorder(const std::vector<Profile>& wanted) {
    const bool kept = arrange(wanted);
    reload();
    redraw();
    if (!kept) message(L"Windows could not save this order.", true);
}
// The connection of a row or of its button. It can be gone by the time that somebody clicks there.
const Profile* Manager::behind(int id) const {
    const int index = id - (id >= RowConnect ? RowConnect : Row);
    return index >= 0 && index < int(shown.size()) ? &all[size_t(shown[size_t(index)])] : nullptr;
}
// The registry may have changed because of a session.
void Manager::reload() {
    const Profile* there = behind(focus);
    const Text focused = there ? there->id : Text();
    all = loadProfiles();
    const int before = firstRow;
    filter();
    firstRow = before;
    // The focus stays with its connection, wherever that is now.
    if (const int kind = focus >= RowConnect ? RowConnect : Row; focus >= Row) {
        const int row = rowOf(focused);
        focus = row < 0 ? 0 : kind + row;
    }
    for (auto& p : all)
        if (p.id == draft.id && !draft.id.empty()) {
            draft.used = p.used;
            draft.encrypted = p.encrypted;
            draft.place = p.place;
            draft.maximized = p.maximized;
            // A session was just told whether to remember the password.
            if (draft.password != p.password) {
                draft.password = p.password;
                remember = !p.password.empty();
            }
            // Show choices from the session here too, unless they were changed here as well.
            if (!changes) edit(p);
        }
}
void Manager::refresh() {
    if (!hwnd) return;
    reload();
    redraw();
}
void Manager::edit(const Profile& p) {
    loading = true;
    draft = p;
    setValue(AddressField, p.address);
    setValue(NameField, p.name);
    setValue(UserField, p.user);
    setValue(GatewayField, p.gateway);
    SetWindowTextW(fieldWindow(PasswordField), L"");
    SendMessageW(fieldWindow(PasswordField), EM_EMPTYUNDOBUFFER, 0, 0);
    remember = !p.password.empty();
    changes = false;
    loading = false;
    reveals(false);
    message(L"");
}
void Manager::edited(int id) {
    if (loading) return;
    if (id == FilterField) {
        filter();
        // The fields follow to the first match, which is what the Return key then opens.
        if (listed())
            showRow();
        else if (!changes)
            select(1);
    } else {
        changes = true;
        hint.clear();
        failed = false;
    }
    redraw();
}
void Manager::reveals(bool on) {
    revealed = on;
    HWND h = fieldWindow(PasswordField);
    SendMessageW(h, EM_SETPASSWORDCHAR, on ? 0 : 0x25cf, 0);
    InvalidateRect(h, nullptr, TRUE);
    redraw();
}
bool Manager::collect() {
    Address parsed;
    const Text address = trimmed(value(AddressField));
    if (address.empty()) {
        message(L"Enter the address of a VNC server.", true);
        SetFocus(fieldWindow(AddressField));
        return false;
    }
    if (!parse(narrow(address), parsed) || parsed.host.empty()) {
        message(L"This address is not valid. Use host, host:1 for display 1 or host:5901 for a port.", true);
        SetFocus(fieldWindow(AddressField));
        return false;
    }
    draft.address = address;
    draft.name = trimmed(value(NameField));
    draft.user = trimmed(value(UserField));
    draft.gateway = trimmed(value(GatewayField));
    return true;
}
bool Manager::store() {
    std::string typed = secret(PasswordField);
    if (!remember)
        draft.password.clear();
    else if (!typed.empty())
        draft.password = protect(typed);
    wipe(typed);
    // Typing the address of a saved connection means that connection, unless this one gets another name.
    if (draft.id.empty())
        for (auto& p : all)
            if (p.address == draft.address && p.user == draft.user && p.gateway == draft.gateway &&
                (draft.name.empty() || p.name.empty() || p.name == draft.name)) {
                Profile merged = draft.standard() ? p : draft;
                merged.id = p.id;
                merged.name = draft.name.empty() ? p.name : draft.name;
                merged.password = draft.password.empty() ? p.password : draft.password;
                merged.used = p.used;
                merged.encrypted = p.encrypted;
                merged.place = p.place;
                merged.maximized = p.maximized;
                draft = merged;
                break;
            }
    if (!save(draft)) {
        message(L"Windows could not save this connection.", true);
        return false;
    }
    changes = false;
    reload();
    showRow();
    return true;
}
void Manager::connect(Profile p) {
    Credentials login;
    if (p.id == draft.id || p.id.empty()) {
        if (!collect()) return;
        login.password = secret(PasswordField);
        login.user = narrow(draft.user);
        if (!store()) return;
        draft.viewOnly = draft.viewOnly || p.viewOnly;
        const bool full = p.fullScreen;
        const Profile saved = draft;
        edit(saved);
        p = saved;
        p.fullScreen = p.fullScreen || full;
    }
    if (raiseSession(p.id)) return;
    message(L"");
    openSession(p, login);
}
void Manager::enter() {
    // In the search field, it must not open something that was not found.
    if (GetFocus() == fieldWindow(FilterField) && !listed()) return select(1);
    connect(draft);
}
void Manager::remove() {
    if (draft.id.empty()) return edit({});
    if (ask(hwnd, {.title = L"Slate VNC Viewer",
                   .heading = L"Delete " + draft.title() + L"?",
                   .body = L"This removes the connection with its settings and password from this PC.",
                   .icon = Trash,
                   .tone = Tone::Danger,
                   .buttons = {L"Delete", L"Cancel"}}) != 0)
        return;
    erase(draft);
    app::record(L"Deleted " + draft.title());
    draft = {};
    reload();
    edit(all.empty() ? Profile() : all.front());
    showRow();
}
void Manager::select(int by) {
    if (shown.empty()) return;
    int now = rowOf(draft.id);
    if (now < 0 && by < 0) now = int(shown.size());
    now = std::clamp(now + by, 0, int(shown.size()) - 1);
    edit(all[size_t(shown[size_t(now)])]);
    showRow();
}
// Scrolls to the connection being edited.
void Manager::showRow() {
    if (const int row = rowOf(draft.id); row >= 0)
        firstRow = std::clamp(firstRow, std::max(0, row - maxRows + 1), row);
}
void Manager::rowMenu(const Profile p, POINT at) {
    edit(p);
    enum { Open = 1, Watch, Full, Copied, Duplicate, Delete, Recent };
    const int chosen =
        menu(hwnd, {at.x, at.y - px(4), at.x, at.y - px(4)}, false,
             {{.id = Open, .text = L"Connect", .icon = Start, .keys = L"Enter"},
              {.id = Watch, .text = L"Connect and only watch", .icon = Eye},
              {.id = Full, .text = L"Connect in full screen", .icon = Expand},
              {.kind = Item::Line},
              {.id = Copied, .text = L"Copy the address", .icon = slate::Copy},
              {.id = Duplicate, .text = L"Duplicate", .icon = Plus},
              {.id = Delete, .text = L"Delete…", .icon = Trash, .keys = L"Del"},
              {.kind = Item::Line},
              {.id = Recent, .text = L"Sort by last use", .icon = Down, .enabled = arranged()}});
    if (chosen == Open) connect(p);
    if (chosen == Watch || chosen == Full) {
        // Only for this time.
        Profile once = p;
        once.viewOnly |= chosen == Watch;
        once.fullScreen |= chosen == Full;
        if (!raiseSession(p.id)) openSession(once);
    }
    if (chosen == Copied) setText(hwnd, p.address);
    if (chosen == Duplicate) {
        Profile twin = p;
        twin.id.clear();
        twin.name = p.title() + L" copy";
        twin.used = 0;
        twin.encrypted = -1;
        if (save(twin)) {
            reload();
            edit(twin);
            showRow();
        }
    }
    if (chosen == Delete) remove();
    if (chosen == Recent) {
        reorder({});
        showRow();
    }
}
void Manager::encryptionMenu() {
    Address a;
    std::vector<Item> items{{.text = L"Encryption", .kind = Item::Heading}};
    const wchar_t* names[] = {L"Automatic, when the server supports it", L"Required", L"Off"};
    for (int i = 0; i < 3; ++i)
        items.push_back({.id = i + 1, .text = names[i], .checked = int(draft.protection) == i});
    Text key;
    if (parse(narrow(value(AddressField)), a) && !a.host.empty()) {
        const Text via = trimmed(value(GatewayField));
        key = (via.empty() ? L"" : via + L" > ") + widen(a.host) + L":" + number(a.port);
    }
    const auto known = key.empty() ? std::string() : trustedKey(key);
    items.push_back({.kind = Item::Line});
    items.push_back(
        {.id = 4, .text = L"Forget the key of this server", .icon = Key, .enabled = !known.empty()});
    const int chosen = menu(hwnd, screenArea(EncryptionButton), true, items);
    if (chosen == 4) {
        trustKey(key, "");
        message(L"The viewer no longer knows the key of this server.");
    } else if (chosen) {
        draft.protection = Protection(chosen - 1);
        edited(EncryptionButton);
    }
}
void Manager::qualityMenu() {
    if (const int chosen = menu(hwnd, screenArea(QualityButton), true, pictureChoices(draft))) {
        choosePicture(draft, chosen);
        edited(QualityButton);
    }
}
void Manager::load(const Text& path) {
    Profile p;
    Credentials login;
    if (!readFile(path, p, login)) return message(L"This file does not describe a VNC connection.", true);
    p.password = protect(login.password);
    if (!save(p)) return message(L"Windows could not save this connection.", true);
    app::record(L"Imported " + p.title());
    reload();
    edit(p);
    showRow();
}
void Manager::import() {
    wchar_t path[32768]{};
    OPENFILENAMEW o{};
    o.lStructSize = sizeof(o);
    o.hwndOwner = hwnd;
    o.lpstrFilter = L"VNC connections (*.vnc)\0*.vnc\0All files\0*.*\0";
    o.lpstrFile = path;
    o.nMaxFile = 32768;
    o.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&o)) load(path);
}
void Manager::listen(int port) {
    listener = {};
    listening = 0;
    if (!port) return redraw();
    try {
        auto socket = std::make_shared<Listener>(port);
        listening = port;
        app::record(L"Waiting for servers that connect to port " + number(port));
        listener = std::jthread([this, socket](std::stop_token stop) {
            while (!stop.stop_requested())
                try {
                    if (auto one = socket->accept(250)) {
                        // The window takes it over, unless it is gone or has too much to do.
                        auto parcel = std::make_unique<std::shared_ptr<Socket>>(std::move(one));
                        if (PostMessageW(hwnd, incomingEvent, 0, LPARAM(parcel.get()))) parcel.release();
                    }
                } catch (const std::exception&) {
                    Sleep(200);
                }
        });
    } catch (const std::exception& e) {
        message(widen(e.what()) + L".", true);
    }
    redraw();
}
void Manager::help() {
    ask(hwnd,
        {.title = L"Slate VNC Viewer " SLATE_VERSION,
         .heading = L"See and use another computer",
         .body =
             L"Enter the address of a VNC server and click Connect. That also saves the connection in "
             L"the list. Double-click it there next time. Drag connections to put them in your own order.\n\n"
             L"Encryption protects the connection if the server supports it. The first time, compare "
             L"the key with the one that the server shows. On other networks, use a VPN or an SSH "
             L"gateway.\n\nWhile you are connected, these keys belong to the viewer:",
         .icon = Help,
         .rows = {{L"Ctrl+Alt+Enter", L"Full screen. Move the pointer to the top for the controls."},
                  {L"Ctrl+Alt+End", L"Send Ctrl+Alt+Del"},
                  {L"Ctrl+Alt+Shift+K", L"More keys to send"},
                  {L"Ctrl+Alt+Shift+V", L"Turn view only on or off"},
                  {L"Ctrl+Alt+Shift+S", L"Save a picture"},
                  {L"Ctrl+Alt+Shift+R", L"Refresh the picture"},
                  {L"Ctrl+Alt+Shift+I", L"Connection details"},
                  {L"Ctrl+Alt+Shift+M", L"Minimize"},
                  {L"Ctrl+Alt+Shift+D", L"Disconnect"}}});
}

void Manager::action(int id) {
    if (id >= Row) {
        const Profile* p = behind(id);
        if (!p) return;
        if (id < RowConnect) return edit(*p);
        if (raiseSession(p->id)) return;
        if (p->id != draft.id) edit(*p);
        return connect(draft);
    }
    const auto flip = [&](bool& option) {
        option = !option;
        edited(id);
    };
    switch (id) {
    case MinButton:
        ShowWindow(hwnd, SW_MINIMIZE);
        break;
    case MaxButton:
        ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE);
        break;
    case CloseButton:
        close();
        break;
    case AppUpdates:
        updates.click();
        break;
    case ListenButton: {
        if (listening) {
            listen(0);
            app::record(L"No longer waiting for servers");
            break;
        }
        const int port = int(setting(L"ListenPort", 5500));
        listen(port);
        if (listening) message(L"A server can now connect to port " + number(port) + L" on this PC.");
        break;
    }
    case HelpButton:
        help();
        break;
    case ThemeButton:
        setSetting(L"Dark", !night());
        setNight(!night());
        break;
    case ScrollUp:
        --firstRow;
        redraw();
        break;
    case ScrollDown:
        ++firstRow;
        redraw();
        break;
    case NewButton:
        edit({});
        SetFocus(fieldWindow(AddressField));
        break;
    case ImportButton:
        import();
        break;
    case DeleteButton:
        remove();
        break;
    case RevealPassword:
        reveals(!revealed);
        break;
    case EncryptionButton:
        encryptionMenu();
        break;
    case QualityButton:
        qualityMenu();
        break;
    case Remember:
        flip(remember);
        break;
    case ViewOnly:
        flip(draft.viewOnly);
        break;
    case Shared:
        flip(draft.shared);
        break;
    case Clipboard:
        flip(draft.clipboard);
        break;
    case FullScreen:
        flip(draft.fullScreen);
        break;
    case SystemKeys:
        flip(draft.systemKeys);
        break;
    case Follow:
        flip(draft.follow);
        break;
    case Reconnect:
        flip(draft.reconnect);
        break;
    case EveryDisplay:
        flip(draft.everyDisplay);
        break;
    case CopyLog: {
        Text text;
        for (auto& e : app::history())
            text += stamp(e.time, true) + L"  " + e.text + L"\r\n";
        setText(hwnd, text);
        break;
    }
    case ClearLog:
        app::clearHistory();
        logOffset = 0;
        redraw();
        break;
    case SaveButton:
        if (collect() && store()) {
            edit(Profile(draft));
            message(L"Saved " + draft.title() + L".");
        }
        break;
    case ConnectButton:
        connect(draft);
        break;
    }
}
bool Manager::translate(MSG& m) {
    if (m.message == WM_KEYDOWN && drag.lifted) {
        if (m.wParam == VK_ESCAPE) ReleaseCapture();
        return true;
    }
    if (m.message == WM_KEYDOWN) {
        hideTip();
        if (m.wParam == VK_TAB) {
            Shell::translate(m);
            explain(GetFocus() == hwnd ? focus : 0);
            return true;
        }
        const bool here = GetFocus() == hwnd, filtering = GetFocus() == fieldWindow(FilterField);
        switch (m.wParam) {
        case VK_UP:
        case VK_DOWN:
            if (!here && !filtering) break;
            focus = 0;
            select(m.wParam == VK_UP ? -1 : 1);
            return true;
        case VK_DELETE:
            if (!here) break;
            remove();
            return true;
        case VK_F1:
            help();
            return true;
        case 'N':
        case 'S':
        case 'F':
            if (!control()) break;
            if (m.wParam == 'F')
                SetFocus(fieldWindow(FilterField));
            else
                action(m.wParam == 'N' ? NewButton : SaveButton);
            return true;
        }
    }
    return Shell::translate(m);
}
LRESULT Manager::handle(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case incomingEvent: {
        std::unique_ptr<std::shared_ptr<Socket>> socket(reinterpret_cast<std::shared_ptr<Socket>*>(lp));
        Profile p;
        p.name = widen((*socket)->peer());
        app::record(p.name + L" connected to this PC");
        openSession(p, {}, *socket);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        Shell::handle(msg, wp, lp);
        drag = {};
        const Profile* there = behind(pressed);
        if (!there || pressed >= RowConnect) return 0;
        drag.id = there->id;
        drag.y = dip(GET_Y_LPARAM(lp));
        drag.grip = drag.y - 100 - 68 * (pressed - Row - firstRow);
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (drag.id.empty()) break;
        if (!(wp & MK_LBUTTON)) {
            ReleaseCapture();
            break;
        }
        const int y = dip(GET_Y_LPARAM(lp));
        if (!drag.lifted) {
            if (std::abs(y - drag.y) < 5 || shown.size() < 2) break;
            drag.lifted = true;
            hot = 0;
            SetTimer(hwnd, scrollTimer, 150, nullptr);
        }
        drag.y = y;
        follow();
        return 0;
    }
    case WM_LBUTTONUP:
        // One that never left its place was a click with an unsteady hand.
        if (!drag.moved) break;
        drop();
        ReleaseCapture();
        return 0;
    case WM_CAPTURECHANGED:
        KillTimer(hwnd, scrollTimer);
        drag = {};
        break;
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONUP: {
        if (!drag.id.empty()) return 0;
        const int id = at(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        const Profile* there = behind(id);
        if (!there || id >= RowConnect) break;
        if (msg == WM_RBUTTONUP) {
            POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ClientToScreen(hwnd, &p);
            rowMenu(*there, p);
        } else
            action(RowConnect + id - Row);
        return 0;
    }
    case WM_MOUSEWHEEL: {
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd, &p);
        const int count = steps(wheel, GET_WHEEL_DELTA_WPARAM(wp));
        if (!count) return 0;
        if (drag.lifted) {
            firstRow -= count;
            follow();
            return 0;
        }
        if (dip(p.y) < 146 + maxRows * 68)
            firstRow -= count;
        else
            logOffset += 3 * count;
        redraw();
        return 0;
    }
    case WM_DROPFILES: {
        wchar_t path[32768]{};
        const UINT count = DragQueryFileW(HDROP(wp), 0xffffffff, nullptr, 0);
        for (UINT i = 0; i < count; ++i)
            if (DragQueryFileW(HDROP(wp), i, path, 32768)) load(path);
        DragFinish(HDROP(wp));
        return 0;
    }
    case WM_TIMER:
        if (wp == scrollTimer) { // While a row is held above or below the list.
            const int by = drag.y < 100 ? -1 : drag.y >= 100 + 68 * visibleRows() ? 1 : 0;
            if (!by) return 0;
            firstRow = std::clamp(firstRow + by, 0, lastTop());
            follow();
            return 0;
        }
        if (wp != updateTimer) break;
        updates.poll();
        return 0;
    case WM_WTSSESSION_CHANGE:
        if (wp == WTS_SESSION_LOCK || wp == WTS_CONSOLE_DISCONNECT || wp == WTS_REMOTE_DISCONNECT)
            locked = true;
        else if (wp == WTS_SESSION_UNLOCK || wp == WTS_CONSOLE_CONNECT || wp == WTS_REMOTE_CONNECT)
            locked = false;
        return 0;
    case WM_MOVE:
    case WM_KILLFOCUS: // The tip of the focused control does not end with the pointer.
        hideTip();
        break;
    case WM_CLOSE:
        listen(0);
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        WTSUnRegisterSessionNotification(hwnd);
        updates.shutdown();
        break;
    }
    return Shell::handle(msg, wp, lp);
}

void Manager::paint(Draw& g) {
    const auto& t = g.t;
    const int w = width, h = height;
    maxRows = std::max(1, (h - 566) / 68);
    DrawIconEx(g.dc, px(14), px(13), fonts.icon, px(18), px(18), 0, nullptr, DI_NORMAL);
    const Text name = L"Slate VNC Viewer";
    const int nameWidth = g.width(name, Strong), left = 50 + nameWidth;
    g.label({42, 0, nameWidth + 1, bar}, name, Strong, t.text);
    // The version opens App updates. A check takes its place without moving the icon or anything else.
    const Text& check = updates.label();
    const int widest = g.width(update::Dialog::widestLabel, Medium),
              room = check.empty() ? g.width(SLATE_VERSION, Tag) : widest;
    button(g, {.id = AppUpdates,
               .area = {left, 9, 41 + room, 26},
               .icon = updates.checking() ? Stop : Download,
               .text = check.empty() ? SLATE_VERSION : check,
               .look = Look::Border,
               .tip = updates.checking() ? L"App updates  ·  Stop the check"
                      : check.empty()    ? L"App updates  ·  Compare with the latest version on GitHub"
                                         : L"App updates  ·  See why the check failed",
               .ink = updates.checking() ? t.red
                      : check.empty()    ? t.subtle
                                         : CLR_INVALID,
               .room = room,
               .font = check.empty() ? Tag : Medium});
    paintStatus(g, 2 * (w / 2 - left - 41 - widest) - 16);
    button(g, {.id = ListenButton,
               .area = {w - 270, 6, 32, 32},
               .icon = Antenna,
               .tip = listening ? L"Listen  ·  Stop waiting for servers"
                                : L"Listen  ·  Wait for a server that connects to this PC",
               .ink = listening ? t.green : CLR_INVALID});
    g.rule(w - 230, 13, 18, t.edge);
    button(g, {.id = HelpButton, .area = {w - 221, 6, 32, 32}, .icon = Help, .tip = L"Help"});
    button(g, {.id = ThemeButton,
               .area = {w - 187, 6, 32, 32},
               .icon = night() ? Moon : Sun,
               .tip = night() ? L"Light appearance" : L"Dark appearance"});
    g.rule(w - 147, 13, 18, t.edge);
    windowButtons(g);
    g.line(0, bar - 1, w, t.line);

    const int bottom = 100 + 68 * visibleRows();
    paintTable(g, bottom);
    const int y = bottom + 60, mid = w * 54 / 100;
    paintConnection(g, {20, y, mid - 27, 212});
    paintSession(g, {mid + 7, y, w - mid - 27, 212});
    paintActivity(g, {20, y + 226, w - 40, h - 80 - y - 226});

    g.line(0, h - 62, w, t.line);
    Text note = hint;
    const Text address = trimmed(value(AddressField));
    if (note.empty())
        note = address.empty() ? L"Enter the address of a VNC server."
               : changes       ? L"Connecting saves these settings."
                               : L"Ready to connect  ·  " + address;
    g.icon(Info, 21, h - 39, 16, failed ? t.red : t.muted);
    g.label({46, h - 62, w - 330, 62}, note, Small, failed ? t.red : t.subtle);
    button(g, {.id = SaveButton,
               .area = {w - 256, h - 48, 88, 34},
               .text = L"Save",
               .look = Look::Border,
               .enabled = changes && !address.empty()});
    const bool open = sessionOpen(draft.id);
    button(g, {.id = ConnectButton,
               .area = {w - 158, h - 48, 138, 34},
               .icon = open ? Monitor : Start,
               .text = open ? L"Show" : L"Connect",
               .look = Look::Primary,
               .enabled = !address.empty()});
}

// In the middle of the title bar, whatever is beside it. "room" is all it can have in a small window.
void Manager::paintStatus(Draw& g, int room) {
    const auto& t = g.t;
    const int sessions = openSessions();
    const Text state = sessions ? number(sessions) + (sessions == 1 ? L" session" : L" sessions") : L"Ready",
               detail = listening ? L"Listening on " + number(listening) : L"Not listening";
    const int stateWidth = g.width(state, Medium) + 1, fixed = 15 + stateWidth + 25,
              full = g.width(detail, Mono) + 1, area = std::min(room, std::max(280, fixed + full + 32)),
              shown = std::clamp(area - fixed - 14, 0, full);
    g.box({(width - area) / 2, 8, area, 28}, 14, t.panel, t.line);
    int x = (width - fixed - shown) / 2;
    g.dot(x, 8, 28, Medium, sessions ? t.green : t.muted);
    x += 15;
    g.label({x, 8, stateWidth, 28}, state, Medium, t.text);
    x += stateWidth;
    g.rule(x + 12, 15, 14, t.edge);
    x += 25;
    g.label({x, 8, shown, 28}, detail, Mono, t.subtle);
}

void Manager::paintTable(Draw& g, int bottom) {
    const auto& t = g.t;
    const int w = width, rows = visibleRows(), count = int(shown.size());
    const int address = w * 36 / 100, security = w * 57 / 100, used = w * 72 / 100;
    firstRow = std::clamp(firstRow, 0, lastTop());
    g.box({20, 62, w - 40, bottom + 46 - 62}, 10, t.panel, t.line);
    g.label({37, 62, 200, 38}, L"Connection", Small, t.muted);
    g.label({address, 62, 160, 38}, L"Address", Small, t.muted);
    g.label({security, 62, 128, 38}, L"Security", Small, t.muted);
    g.label({used, 62, 80, 38}, L"Last used", Small, t.muted);
    if (count > rows) {
        g.label({w - 217, 62, 108, 38},
                number(firstRow + 1) + L"–" + number(firstRow + rows) + L" of " + number(count), Small,
                t.subtle, DT_RIGHT);
        button(g, {.id = ScrollUp, .area = {w - 98, 66, 30, 30}, .icon = Up, .enabled = firstRow > 0});
        button(g, {.id = ScrollDown,
                   .area = {w - 64, 66, 30, 30},
                   .icon = Down,
                   .enabled = firstRow + rows < count});
    }
    g.box({21, 100, w - 42, 68 * rows}, 0, t.base);
    if (!count)
        g.label({40, 100, w - 80, 68},
                all.empty() ? L"Connections appear here once you have used them" : L"No match", Body,
                t.subtle, DT_CENTER);
    // The others make room for the row that follows the pointer.
    const int from = drag.lifted ? rowOf(drag.id) : -1, to = from < 0 ? -1 : landing();
    for (int j = 0; j < rows && j < count; ++j) {
        int index = firstRow + j;
        const int y = 100 + 68 * j;
        if (from >= 0 && index == to) {
            g.box({21, y, w - 42, 68}, 0, t.panel);
            g.line(21, y, w - 42, t.line);
            continue;
        }
        if (from >= 0) {
            index -= index > to;
            index += index >= from;
        }
        paintRow(g, index, y, false);
    }
    if (from >= 0) paintRow(g, from, std::clamp(drag.y - drag.grip, 100, 100 + 68 * (rows - 1)), true);
    g.line(21, bottom, w - 42, t.line);
    int x = 30;
    const auto tool = [&](int id, Icon icon, const Text& text, bool enabled) {
        const int size = g.width(text, Medium) + 40;
        button(g,
               {.id = id, .area = {x, bottom + 8, size, 30}, .icon = icon, .text = text, .enabled = enabled});
        x += size + 4;
    };
    tool(NewButton, Plus, L"New", true);
    tool(ImportButton, Open, L"Import", true);
    tool(DeleteButton, Trash, L"Delete", !draft.id.empty());
    field(g, FilterField, {w - 257, bottom + 7, 220, 32}, L"", 22);
    g.icon(Search, w - 63, bottom + 15, 16, t.muted);
}

void Manager::paintRow(Draw& g, int index, int y, bool lifted) {
    const auto& t = g.t;
    const int w = width, address = w * 36 / 100, security = w * 57 / 100, used = w * 72 / 100;
    const auto& p = all[size_t(shown[size_t(index)])];
    const bool open = sessionOpen(p.id), chosen = p.id == draft.id && !draft.id.empty(),
               over = hot == Row + index;
    const Rect row{21, y, w - 42, 68};
    if (lifted)
        g.box({25, y, w - 50, 68}, 8, chosen ? t.hover : t.base, t.edge);
    else {
        if (chosen || over) g.box(row, 0, chosen ? t.hover : t.panel);
        if (chosen) g.box({21, y + 1, 3, 67}, 0, t.text);
        g.line(21, y, w - 42, t.line);
    }
    // Shows that it can be moved.
    if (lifted || (over && shown.size() > 1))
        for (int i = 0; i < 6; ++i)
            g.box({28 + i % 2 * 4, y + 28 + i / 2 * 5, 2, 2}, 0, t.muted);
    hit(row, Row + index);
    g.box({37, y + 16, 36, 36}, 8, open ? t.screenFill : t.base, open ? t.green : t.line);
    g.icon(Monitor, 46, y + 25, 18, open ? t.screenText : t.text);
    g.label({85, y + 11, address - 100, 23}, p.title(), Strong, t.text);
    Text about = p.viewOnly ? L"View only" : L"Keyboard and mouse";
    if (!p.gateway.empty()) about += L"  ·  Through " + p.gateway;
    if (!p.user.empty()) about = p.user + L"  ·  " + about;
    g.label({85, y + 34, address - 100, 22}, about, Small, t.muted);
    g.label({address, y, security - address - 12, 68}, p.address, Mono, t.text);
    const bool failedBefore = p.encrypted < 0;
    g.dot(security, y, 68, Medium, p.encrypted > 0 ? t.green : t.muted);
    g.label({security + 15, y, used - security - 24, 68},
            failedBefore      ? L"Not used yet"
            : p.encrypted > 0 ? L"Encrypted"
                              : L"Not encrypted",
            Medium, t.text);
    g.label({used, y, w - 156 - used, 68}, lastUsed(p.used), Small, t.subtle);
    button(g, {.id = RowConnect + index,
               .area = {w - 143, y + 19, 106, 30},
               .icon = open ? Monitor : Start,
               .text = open ? L"Show" : L"Connect",
               .look = Look::Border});
}

void Manager::paintConnection(Draw& g, const Rect& card) {
    const auto& t = g.t;
    const int left = card.x + 17, y = card.y, end = card.right() - 17, room = end - left;
    g.box(card, 10, t.base, t.line);
    g.label({left, y + 9, 159, 28}, L"Connection", Strong, t.text);
    const wchar_t* protections[] = {L"Automatic", L"Required", L"Off"};
    g.label({left + 100, y + 9, room - 240, 28}, L"Encryption", Small, t.muted, DT_RIGHT);
    button(g, {.id = EncryptionButton,
               .area = {end - 124, y + 9, 124, 28},
               .icon = Lock,
               .text = protections[int(draft.protection)],
               .look = Look::Border});
    // Both rows share three columns, and the address takes two of them.
    const int first = y + 69, second = y + 133, gap = 12, third = (room - 2 * gap) / 3,
              middle = left + third + gap, last = middle + third + gap;
    field(g, AddressField, {left, first, last - gap - left, 33}, L"Address");
    field(g, NameField, {last, first, end - last, 33}, L"Name");
    field(g, UserField, {left, second, third, 33}, L"User name");
    const Rect secret{middle, second, third, 33};
    const bool typed = GetWindowTextLengthW(fieldWindow(PasswordField)) > 0;
    field(g, PasswordField, secret,
          !typed && !draft.password.empty() && remember ? L"Password  ·  saved" : L"Password", 26);
    button(g, {.id = RevealPassword,
               .area = {secret.right() - 32, secret.y + 2, 29, 29},
               .icon = revealed ? Hide : Eye,
               .enabled = typed,
               .tip = revealed ? L"Hide password" : L"Show password"});
    field(g, GatewayField, {last, second, end - last, 33}, L"SSH gateway");
    const Text label = L"Remember password";
    check(g, Remember, {left, y + 177, 160, 24}, label, remember);
    const int lock = std::max(middle - 2, left + 24 + g.width(label, Small) + 12);
    const Text advice = !trimmed(value(GatewayField)).empty() ? L"SSH protects the way to the gateway."
                        : draft.protection == Protection::Required
                            ? L"Only connects if the server can encrypt."
                        : draft.protection == Protection::Off ? L"Avoids encryption. Use a trusted network."
                                                              : L"Encrypts whenever the server can.";
    g.icon(Lock, lock, y + 181, 15, draft.protection == Protection::Off ? t.muted : t.green);
    g.label({lock + 21, y + 173, end - lock - 21, 31}, advice, Small, t.subtle);
}
void Manager::paintSession(Draw& g, const Rect& card) {
    const auto& t = g.t;
    const int left = card.x + 17, y = card.y, end = card.right() - 17, second = left + (end - left) / 2;
    g.box(card, 10, t.base, t.line);
    g.label({left, y + 9, 70, 28}, L"Session", Strong, t.text);
    const wchar_t* qualities[] = {L"Automatic", L"Lossless", L"High", L"Medium", L"Low"};
    g.label({left + 80, y + 9, end - left - 220, 28}, L"Quality", Small, t.muted, DT_RIGHT);
    button(g, {.id = QualityButton,
               .area = {end - 124, y + 9, 124, 28},
               .icon = Picture,
               .text = qualities[int(draft.quality)],
               .look = Look::Border});
    const struct {
        int id;
        const wchar_t *label, *tip;
        bool on;
    } options[] = {
        {ViewOnly, L"View only", L"Watch without sending keyboard and mouse input", draft.viewOnly},
        {Shared, L"Shared session", L"Leave other viewers connected", draft.shared},
        {Clipboard, L"Text clipboard", L"Copy text between both computers", draft.clipboard},
        {Reconnect, L"Reconnect when lost", L"Try again after the connection drops", draft.reconnect},
        {FullScreen, L"Start in full screen", nullptr, draft.fullScreen},
        {EveryDisplay, L"Use every display", L"A full screen covers all displays of this PC",
         draft.everyDisplay},
        {Follow, L"Match window size", L"Resize the remote screen with the window, if the server can",
         draft.follow},
        {SystemKeys, L"Always send Alt+Tab", L"Send Alt+Tab, the Windows key and the like from a window too",
         draft.systemKeys}};
    for (int i = 0; i < 8; ++i) {
        const auto& o = options[i];
        const int x = i % 2 ? second : left;
        check(g, o.id, {x, y + 52 + i / 2 * 38, (i % 2 ? end : second - 4) - x, 24}, o.label, o.on, true,
              o.tip ? o.tip : L"");
    }
}
void Manager::paintActivity(Draw& g, const Rect& card) {
    const auto& t = g.t;
    const auto history = app::history();
    const int y = card.y, right = card.right() - 17;
    g.box(card, 10, t.panel, t.line);
    g.box({card.x + 1, y + 1, card.w - 2, 40}, 9, t.base);
    g.box({card.x + 1, y + 22, card.w - 2, 19}, 0, t.base);
    g.label({37, y, 76, 41}, L"Activity", Strong, t.text);
    // The second icon lines up with the right edge of the texts below.
    button(g, {.id = CopyLog,
               .area = {card.right() - 75, y + 5, 32, 31},
               .icon = Copy,
               .enabled = !history.empty(),
               .tip = L"Copy the activity log"});
    button(g, {.id = ClearLog,
               .area = {card.right() - 41, y + 5, 32, 31},
               .icon = Trash,
               .enabled = !history.empty(),
               .tip = L"Clear the activity log"});
    g.line(card.x + 1, y + 41, card.w - 2, t.line);
    // Split the space left over by whole rows evenly above and below them.
    const int rowHeight = 19, space = card.h - 43, rows = std::max(1, (space - 12) / rowHeight);
    const int top = y + 42 + (space - rowHeight * rows) / 2,
              text = 37 + g.width(L"0000-00-00 00:00:00", Mono) + 18;
    logOffset = std::clamp(logOffset, 0, std::max(0, int(history.size()) - rows));
    const int start = std::max(0, int(history.size()) - logOffset - rows);
    for (int i = 0; i < rows && start + i < int(history.size()); ++i) {
        const auto& e = history[size_t(start + i)];
        const int line = top + rowHeight * i;
        g.label({37, line, text - 37, rowHeight}, stamp(e.time, true), Mono, t.muted);
        g.label({text, line, right - text, rowHeight}, e.text, Mono, t.subtle);
    }
}
} // namespace slate
