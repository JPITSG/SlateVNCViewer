// Adapted from K1 Max Manager, copyright (c) 2026 JP IT. See licenses/k1-max-manager.txt.
#include "update_ui.hpp"
#include "store.hpp"
#include "system.hpp"
#include <thread>

namespace slate::update {
namespace {
constexpr wchar_t automaticValue[] = L"AutoCheckForUpdates", reopenValue[] = L"ReopenAfterUpdate",
                  ignoredValue[] = L"IgnoredUpdateVersion", markerName[] = L"Local\\SlateVNCViewer.Updating";
constexpr ULONGLONG hour = 60 * 60 * 1000;
constexpr int wide = 584, footerHeight = 60;
RECT workArea(HWND window) {
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &info);
    return info.rcWork;
}
} // namespace

bool underway() {
    return bool(Handle(OpenMutexW(SYNCHRONIZE, FALSE, markerName)));
}

bool Dialog::init(HWND window, bool restored) {
    owner = window;
    caption = L"App updates";
    automatic = setting(automaticValue, 1) != 0;
    reopen = setting(reopenValue, DWORD(0)) != 0;
    ignored = setting(ignoredValue);
    bool result = false;
    const bool updated = finish(result);
    // The version that has just failed must not be offered again right away.
    if (updated || restored) next = GetTickCount64() + hour;
    if (updated && result) {
        available = current.text();
        status(L"Slate VNC Viewer was updated", L"The new version started successfully.", Tone::Good);
        pending = true;
    }
    return updated;
}

void Dialog::shutdown() {
    open = false;
    owner = nullptr;
    // The thread ends by itself. Nobody has to wait for the network.
    if (checking()) request->cancel = true;
    worker = {};
    request.reset();
    pending = usable = newer = blocked = unreadFailure = false;
}

void Dialog::setCaption(const Text& label) {
    if (caption == label) return;
    caption = label;
    if (owner) InvalidateRect(owner, nullptr, FALSE);
}

void Dialog::status(Text title, Text detail, Tone style) {
    heading = std::move(title);
    message = std::move(detail);
    advice.clear();
    tone = style;
    refresh();
}

void Dialog::fail(Problem problem) {
    heading = std::move(problem.title);
    message = std::move(problem.reason);
    advice = std::move(problem.action);
    tone = Tone::Danger;
    refresh();
}

// Read-only. The installer and its helpers repeat the checks.
void Dialog::inspect(bool manual) {
    const auto plan = checkInstallation();
    blocked = plan.error != ERROR_SUCCESS;
    if (blocked) {
        auto problem = installProblem(plan.error);
        if (plan.userError) problem.reason = installProblem(plan.userError).reason + L" " + problem.reason;
        return fail(std::move(problem));
    }
    const Text access =
        plan.mode == InstallMode::User
            ? L"Slate VNC Viewer can update under your account without administrator approval."
        : plan.mode == InstallMode::PersonalAdministrator
            ? L"Approve the update in Windows with this same administrator account."
            : L"Installing an update requires Windows administrator approval.";
    if (manual)
        status(L"Local installation checks passed",
               access + (usable ? L" The download is ready." : L" Click Check now to check GitHub."),
               Tone::Good);
    else
        status(newer ? L"A Slate VNC Viewer update is ready" : L"Slate VNC Viewer is up to date",
               access + L" Restarting keeps your saved connections and settings.",
               newer ? Tone::Normal : Tone::Good);
}

void Dialog::start(bool automaticCheck) {
    if (checking() || applying) return;
    next = GetTickCount64() + hour;
    usable = newer = blocked = unreadFailure = false;
    available.clear();
    request = std::make_shared<Request>();
    request->automatic = automaticCheck;
    request->ignored = ignored;
    try {
        std::packaged_task<void()> task([work = request] { update::check(*work); });
        auto result = task.get_future();
        std::thread(std::move(task)).detach();
        worker = std::move(result);
    } catch (const std::exception&) {
        request.reset();
        unreadFailure = automaticCheck;
        setCaption(automaticCheck ? L"Check failed" : L"App updates");
        return fail(
            {L"Could not start the update check",
             L"Slate VNC Viewer could not start the background download task.",
             L"Wait a moment and click Check now. If the problem persists, restart Slate VNC Viewer."});
    }
    setCaption(L"Checking…");
    status(L"Checking GitHub…", L"Looking for a signed Slate VNC Viewer release.");
}

void Dialog::cancel() {
    if (!checking() || request->cancel.exchange(true)) return;
    setCaption(L"Stopping…");
    status(caption, L"Discarding the download.");
}

void Dialog::finished() {
    worker.get();
    setCaption(L"App updates");
    if (request->cancel) {
        status(L"Check cancelled", L"The download was discarded.");
        // It gave way to a session, so it starts again after that.
        if (request->automatic && host.connected()) next = 0;
    } else if (request->error) {
        if (request->available.size) available = request->available.version.text();
        unreadFailure = request->automatic;
        if (unreadFailure) setCaption(L"Check failed");
        fail(std::move(request->error));
    } else {
        const auto version = request->available.version;
        available = version.text();
        newer = version > current;
        usable = !request->package.empty();
        pending = usable && request->automatic;
        if (usable)
            inspect(false);
        else if (!request->automatic)
            status(L"This copy is newer", L"Slate VNC Viewer cannot install an older release.");
        else
            refresh();
    }
    if (!usable) request.reset();
}

void Dialog::poll() {
    if (checking()) {
        if (worker.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
            finished();
        else if (request->automatic && host.connected())
            cancel(); // A session needs the line for itself.
        else if (const int percent = request->progress; percent >= 0 && !request->cancel) {
            // All of it is here at 100 %, and what is left is the check itself.
            const Text count = std::to_wstring(percent) + L"%",
                       now = percent < 100 ? L"Checking " + count : L"Checking…";
            if (caption == now) return;
            setCaption(now);
            status(L"Checking (" + count + L")…",
                   L"Downloading Slate VNC Viewer and checking it against the signed release.");
        }
    } else if (automatic && !hwnd && !pending && GetTickCount64() >= next && !host.connected())
        start(true);
    if (pending && !hwnd && !host.connected() && host.quiet()) show();
}

void Dialog::click() {
    if (hwnd) return toFront(hwnd);
    if (checking()) return cancel();
    if (unreadFailure) {
        unreadFailure = false;
        setCaption(L"App updates");
    } else if (!pending)
        start(false);
    show();
}

void Dialog::show() {
    pending = false;
    hot = pressed = focus = footer = 0;
    const RECT work = workArea(owner); // It has to start out with the scaling of this display.
    if (!create({L"SlateVNC.Updates",
                 L"Slate VNC Viewer · App updates",
                 WS_POPUP | WS_SYSMENU,
                 0,
                 owner,
                 {work.left, work.top, work.left + 1, work.top + 1}}))
        return;
    fit();
    ready = open = true;
    EnableWindow(owner, FALSE);
    reveal(hwnd, SW_SHOW, [this] { present(); });
    SetForegroundWindow(hwnd);
    SetFocus(hwnd);
    loop([this] { return open && hwnd; });
    if (owner) EnableWindow(owner, TRUE);
    if (hwnd) DestroyWindow(hwnd);
    if (!owner) return;
    if (applying) return host.restart();
    SetForegroundWindow(owner);
    if (checking())
        cancel();
    else
        request.reset();
    usable = newer = blocked = false;
}

void Dialog::action(int id) {
    if (applying) return;
    const auto keep = [this](const wchar_t* name, bool& option, const wchar_t* title, const wchar_t* still) {
        if (!setSetting(name, DWORD(!option)))
            return fail({title, L"Windows could not save the setting for this account.",
                         L"Check your account permissions. " + Text(still)});
        option = !option;
        redraw();
    };
    if (id == Exit || id == CloseButton)
        open = false;
    else if (id == CheckNow) {
        if (checking())
            cancel();
        else
            start(false);
    } else if (id == Inspect && !checking())
        inspect(true);
    else if (id == CopyDetails && !advice.empty()) {
        Text details = L"Slate VNC Viewer " + current.text();
        if (!available.empty()) details += L" (available " + available + L")";
        details += L"\r\n" + heading + L"\r\n" + message + L"\r\n" + advice;
        copy = setText(owner, details) ? L"Copied" : L"Retry copy";
        redraw();
    } else if (id == Automatic)
        keep(automaticValue, automatic, L"Could not save automatic update settings",
             L"You can still check for updates manually.");
    else if (id == Reopen && installable())
        keep(reopenValue, reopen, L"Could not save the reopen setting", L"You can still install the update.");
    else if (id == Ignore && installable() && newer) {
        if (!setSetting(ignoredValue, available))
            return fail({L"Could not ignore this release",
                         L"Windows could not save your preference for this account.",
                         L"Check your account permissions. This release may appear again."});
        ignored = available;
        open = false;
    } else if (id == Apply && installable() && request && !checking()) {
        if (host.connected()) return fail(installProblem(sessionsOpen));
        applying = true;
        marker = Handle(CreateMutexW(nullptr, FALSE, markerName));
        status(L"Preparing restart…", L"Checking the downloaded file before replacing Slate VNC Viewer.");
        host.hold(true);
        const auto result = install(hwnd, request->package, reopen);
        if (!result) {
            open = false;
            return;
        }
        applying = false;
        marker.reset();
        host.hold(false);
        if (result == ERROR_CANCELLED)
            return status(L"Update cancelled",
                          L"Windows approval was cancelled. Your current copy is unchanged.");
        fail(installProblem(result));
    }
}

// Gives the window the height that its text needs. Returns whether that painted it, too.
bool Dialog::fit() {
    const int optionsHeight = installable() ? 77 : 55;
    HDC dc = GetDC(hwnd);
    Draw g{dc, fonts, palette()};
    const int bottom = 147 + g.paragraph(24, 147, wide - 48, message, Body);
    actionTop = bottom + 16;
    optionsTop = advice.empty() ? std::max(191, bottom + 8)
                                : actionTop + 25 + g.paragraph(24, 0, wide - 48, advice, Body) + 20;
    ReleaseDC(hwnd, dc);
    const int before = std::exchange(footer, optionsTop + (advice.empty() ? 77 : optionsHeight));
    RECT now{};
    GetWindowRect(hwnd, &now);
    const int w = px(wide), h = px(footer + footerHeight);
    if (before && now.right - now.left == w && now.bottom - now.top == h) return false;
    // Center it once, then keep the top in place when the height changes.
    const HWND anchorWindow = before ? hwnd : owner;
    RECT anchor{};
    GetWindowRect(anchorWindow, &anchor);
    const RECT work = workArea(anchorWindow);
    if (!before && IsIconic(owner)) anchor = work;
    const int x = std::clamp(int(anchor.left + anchor.right - w) / 2, int(work.left),
                             std::max(int(work.left), int(work.right) - w));
    const int y = std::clamp(before ? int(anchor.top) : int(anchor.top + anchor.bottom - h) / 2,
                             int(work.top), std::max(int(work.top), int(work.bottom) - h));
    SetWindowPos(hwnd, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    return true;
}

void Dialog::refresh() {
    copy = L"Copy details";
    if (hwnd && ready && !fit()) present();
}

void Dialog::paint(Draw& g) {
    const auto& t = g.t;
    g.box({0, 0, width, height}, 0, t.base, t.edge);
    g.label({24, 9, 465, 28}, L"App updates", Heading, t.text);
    button(g, {.id = CloseButton, .area = {width - 47, 1, 46, bar - 2}, .icon = Close, .enabled = !applying});
    g.line(1, bar - 1, width - 2, t.line);
    g.label({24, 62, 186, 18}, L"Installed Slate VNC Viewer", Small, t.subtle);
    g.label({224, 62, 178, 18}, L"Available on GitHub", Small, t.subtle);
    g.label({24, 83, 186, 28}, current.text(), Heading, t.text);
    g.label({224, 83, 178, 28}, available.empty() ? L"—" : available, Heading, t.text);
    button(g, {.id = Inspect,
               .area = {416, 68, 144, 32},
               .text = L"Check installation",
               .look = Look::Border,
               .enabled = !applying && !checking()});
    g.label({24, 122, width - 48, 21}, heading, Strong, toneColor(t, tone));
    g.paragraph(24, 147, width - 48, message, Body, t.subtle);
    if (!advice.empty()) {
        g.label({24, actionTop, width - 48, 21}, L"What to do", Strong, t.text);
        g.paragraph(24, actionTop + 25, width - 48, advice, Body, t.subtle);
        button(g, {.id = CopyDetails,
                   .area = {432, optionsTop, 128, 32},
                   .icon = Copy,
                   .text = copy,
                   .look = Look::Border});
    }
    check(g, Automatic, {24, optionsTop, 396, 32}, L"Check automatically at startup and every hour",
          automatic, !applying);
    if (installable())
        check(g, Reopen, {24, optionsTop + 32, 445, 32}, L"Reopen App updates after restart", reopen,
              !applying);

    g.box({1, footer, width - 2, height - footer - 1}, 0, t.panel);
    g.line(1, footer, width - 2, t.line);
    const int y = footer + 14;
    const bool stopping = checking() && request->cancel;
    button(g, {.id = CheckNow,
               .area = {20, y, 118, 32},
               .icon = checking() ? Stop : Refresh,
               .text = stopping     ? L"Stopping…"
                       : checking() ? L"Stop check"
                                    : L"Check now",
               .look = Look::Border,
               .enabled = !applying && !stopping,
               .ink = checking() ? t.red : CLR_INVALID});
    if (installable() && newer)
        button(g, {.id = Ignore,
                   .area = {146, y, 134, 32},
                   .text = L"Ignore this version",
                   .look = Look::Border,
                   .enabled = !applying});
    button(g, {.id = Exit,
               .area = {installable() ? 288 : 464, y, installable() ? 88 : 100, 32},
               .text = L"Close",
               .look = Look::Border,
               .enabled = !applying});
    if (installable())
        button(g, {.id = Apply,
                   .area = {384, y, 180, 32},
                   .icon = Download,
                   .text = newer ? L"Install and restart" : L"Reinstall and restart",
                   .look = Look::Primary,
                   .enabled = !applying});
}

LRESULT Dialog::handle(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CLOSE:
        action(Exit);
        return 0;
    case WM_GETMINMAXINFO: // It has the height of its text.
        return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_DPICHANGED:
        Shell::handle(msg, wp, lp);
        refresh();
        return 0;
    }
    return Shell::handle(msg, wp, lp);
}
} // namespace slate::update
