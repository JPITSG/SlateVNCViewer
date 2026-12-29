#include "app.hpp"
#include "manager.hpp"
#include "session.hpp"
#include "system.hpp"
#include "tunnel.hpp"
#include "update_ui.hpp"
#include <objidl.h>
#include <gdiplus.h>
#include <shellapi.h>
#include <deque>

namespace slate {
namespace app {
namespace {
Mutex guard;
std::deque<Event> events;
HWND watcher{};
} // namespace
void record(const Text& text) {
    Event e{{}, text};
    GetLocalTime(&e.time);
    {
        std::lock_guard lock(guard);
        events.push_back(std::move(e));
        if (events.size() > 256) events.pop_front();
    }
    changed();
}
std::vector<Event> history() {
    std::lock_guard lock(guard);
    return {events.begin(), events.end()};
}
void clearHistory() {
    std::lock_guard lock(guard);
    events.clear();
}
void watch(HWND h) {
    std::lock_guard lock(guard);
    watcher = h;
}
void changed() {
    std::lock_guard lock(guard);
    if (watcher) PostMessageW(watcher, changedEvent, 0, 0);
}
} // namespace app

namespace {
constexpr wchar_t controllerClass[] = L"SlateVNC.Viewer.Controller";
// What the command line asks for.
struct Command {
    Profile profile;
    Credentials login;
    int listen = 0;
    bool connect = false, help = false;
    Text problem;
};
Command read(const Text& line) {
    Command c;
    int count = 0;
    auto words = CommandLineToArgvW((L"viewer " + line).c_str(), &count);
    // A saved connection comes first, so the options change it for this session wherever they stand.
    for (int i = 1; words && i + 1 < count; ++i)
        if (!wcscmp(words[i], L"--connection")) {
            c.problem = Text(L"There is no saved connection named ") + words[i + 1] + L".";
            for (auto& p : loadProfiles())
                if (!_wcsicmp(p.title().c_str(), words[i + 1])) {
                    c.profile = p;
                    c.connect = true;
                    c.problem.clear();
                    break;
                }
            break;
        }
    const bool saved = c.connect;
    // Behind the line follows the folder where it was typed, if that was another start of the app.
    const auto end = line.find(L'\0');
    const Text folder = end == Text::npos ? L"" : line.substr(end + 1) + L"\\";
    for (int i = 1; words && i < count; ++i) {
        const Text word = words[i];
        const auto next = [&]() -> Text {
            if (i + 1 < count) return words[++i];
            c.problem = word + L" needs a value.";
            return {};
        };
        // A misspelled value must not weaken what the user asked for.
        const auto choice = [&](const Text& value, std::span<const wchar_t* const> names) {
            for (size_t n = 0; n < names.size(); ++n)
                if (value == names[n]) return int(n);
            if (c.problem.empty()) c.problem = value + L" is not a value for " + word + L".";
            return 0;
        };
        auto& p = c.profile;
        if (word == L"--view-only")
            p.viewOnly = true;
        else if (word == L"--full-screen")
            p.fullScreen = true;
        else if (word == L"--exclusive")
            p.shared = false;
        else if (word == L"--user")
            p.user = next();
        else if (word == L"--gateway")
            p.gateway = next();
        else if (word == L"--connection")
            next();
        else if (word == L"--encryption") {
            const wchar_t* modes[] = {L"automatic", L"required", L"off"};
            p.protection = Protection(choice(next(), modes));
        } else if (word == L"--quality") {
            const wchar_t* levels[] = {L"automatic", L"lossless", L"high", L"medium", L"low"};
            p.quality = Quality(choice(next(), levels));
        } else if (word == L"--listen") {
            c.listen = i + 1 < count ? _wtoi(words[i + 1]) : 0;
            if (c.listen > 0 && c.listen < 65536)
                ++i;
            else
                c.listen = int(setting(L"ListenPort", 5500));
        } else if (word == L"--help" || word == L"/?")
            c.help = true;
        else if (word.rfind(L"--", 0) == 0)
            c.problem = L"There is no option " + word + L".";
        else if (saved)
            c.problem = L"Use a saved connection or " + word + L", not both.";
        else if (word.size() > 4 && !_wcsicmp(word.c_str() + word.size() - 4, L".vnc")) {
            const bool whole = word[0] == L'\\' || word[0] == L'/' || word[1] == L':';
            if (readFile(whole ? word : folder + word, p, c.login))
                c.connect = true;
            else
                c.problem = L"This file does not describe a VNC connection: " + word;
        } else {
            Address a;
            if (parse(narrow(word), a) && !a.host.empty()) {
                p.address = widen(a.text());
                c.connect = true;
            } else
                c.problem = L"This address is not valid: " + word;
        }
    }
    LocalFree(words);
    return c;
}

// Owns the manager and takes orders from further starts of the app.
class Controller {
    HWND hwnd{};
    Manager manager;
    int orders = 0; // From other starts, still to be carried out.
    void obey(const Text& line) {
        const Command c = read(line);
        if (!c.problem.empty() || c.help)
            ask(manager.hwnd, {.title = L"Slate VNC Viewer " SLATE_VERSION,
                               .heading = c.help ? L"Command line" : c.problem,
                               .body = L"SlateVNCViewer.exe [options] [address, vnc://address or .vnc file]",
                               .icon = c.help ? Info : Warning,
                               .tone = c.help ? Tone::Normal : Tone::Caution,
                               .rows = {{L"--connection NAME", L"Open a saved connection"},
                                        {L"--view-only", L"Only watch"},
                                        {L"--full-screen", L"Start in full screen"},
                                        {L"--exclusive", L"Disconnect other viewers"},
                                        {L"--user NAME", L"Sign in with this name"},
                                        {L"--gateway USER@HOST", L"Connect through an SSH server"},
                                        {L"--encryption MODE", L"automatic, required or off"},
                                        {L"--quality LEVEL", L"automatic, lossless, high, medium or low"},
                                        {L"--listen [PORT]", L"Wait for servers that connect to this PC"}}});
        else if (c.connect) {
            if (!raiseSession(c.profile.id)) openSession(c.profile, c.login);
            return;
        }
        manager.open();
        if (c.listen) manager.listen(c.listen);
    }
    static LRESULT CALLBACK procedure(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
        auto self = reinterpret_cast<Controller*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (msg == app::changedEvent && self) {
            // One look is enough for everything that happened so far.
            MSG more;
            while (PeekMessageW(&more, h, app::changedEvent, app::changedEvent, PM_REMOVE)) {
            }
            self->manager.refresh();
            return 0;
        }
        if (msg == WM_APP && self) {
            std::unique_ptr<Text> line(reinterpret_cast<Text*>(lp));
            --self->orders;
            self->obey(*line);
            return 0;
        }
        if (msg == WM_COPYDATA && self) {
            const auto& data = *reinterpret_cast<COPYDATASTRUCT*>(lp);
            if (data.cbData > 262144 || data.cbData % sizeof(wchar_t) || self->manager.updating())
                return FALSE;
            // The other process waits, so answer it first.
            auto line =
                std::make_unique<Text>(static_cast<wchar_t*>(data.lpData), data.cbData / sizeof(wchar_t));
            if (!PostMessageW(h, WM_APP, 0, LPARAM(line.get()))) return FALSE;
            line.release();
            ++self->orders;
            return TRUE;
        }
        return DefWindowProcW(h, msg, wp, lp);
    }

  public:
    static HWND find() { return FindWindowExW(HWND_MESSAGE, nullptr, controllerClass, nullptr); }
    // Asks the app that already runs. Fails if it does not answer, for example because it ends.
    static bool pass(HWND other, const Text& line) {
        DWORD process{};
        GetWindowThreadProcessId(other, &process);
        AllowSetForegroundWindow(process);
        Text order = line + L'\0', folder(32768, 0);
        folder.resize(GetCurrentDirectoryW(DWORD(folder.size()), folder.data()));
        order += folder;
        COPYDATASTRUCT data{0, DWORD(order.size() * sizeof(wchar_t)), order.data()};
        DWORD_PTR accepted{};
        return SendMessageTimeoutW(other, WM_COPYDATA, 0, LPARAM(&data), SMTO_ABORTIFHUNG, 5000, &accepted) &&
               accepted;
    }
    int run(const Text& line, bool updated = false, bool restored = false) {
        WNDCLASSW cls{};
        cls.lpfnWndProc = procedure;
        cls.hInstance = module();
        cls.lpszClassName = controllerClass;
        RegisterClassW(&cls);
        hwnd =
            CreateWindowExW(0, controllerClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, module(), nullptr);
        if (!hwnd) return 1;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, LONG_PTR(this));
        app::watch(hwnd);
        app::record(L"Slate VNC Viewer " SLATE_VERSION);
        if (updated)
            manager.open(restored);
        else
            obey(line);
        Shell::loop([this] { return manager.hwnd || activeSessions() || orders; });
        app::watch(nullptr);
        waitForSessions();
        DestroyWindow(hwnd);
        return 0;
    }
};
} // namespace
} // namespace slate

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR line, int) {
    using namespace slate;
    // Only load libraries from Windows itself, not from the folder of a download.
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    DWORD code{};
    if (update::command(line, code)) return int(code); // This start only helps with an update.
    const bool updated = !wcsncmp(line, L"--update-", 9),
               restored = updated && !wcscmp(line, L"--update-restored");
    Gdiplus::GdiplusStartupInput input;
    ULONG_PTR token{};
    if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok) return 1;
    setNight(setting(L"Dark", systemDark()) != 0);
    int result = 0;
    if (!answerSsh(result)) {
        Handle instance;
        HWND other{};
        // A new version has to show its window to be kept. It does not leave that to another start.
        for (int tries = 0; tries < 40 && !updated; ++tries) {
            instance = Handle(CreateMutexW(nullptr, FALSE, L"Local\\SlateVNCViewer"));
            if (!instance || GetLastError() != ERROR_ALREADY_EXISTS) break;
            // The other start may not have its window yet, or may be about to end.
            if (other = Controller::find(); other) break;
            instance.reset();
            Sleep(50);
        }
        if (updated) instance = Handle(CreateMutexW(nullptr, FALSE, L"Local\\SlateVNCViewer"));
        if (other && update::underway())
            ask(nullptr,
                {.title = L"Slate VNC Viewer",
                 .heading = L"An update is being installed",
                 .body = L"Slate VNC Viewer opens again by itself when it is done. Then try again."});
        else if (!other || !Controller::pass(other, line))
            result = Controller().run(line, updated, restored);
    }
    Gdiplus::GdiplusShutdown(token);
    return result;
}
