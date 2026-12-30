#pragma once
#include "handle.hpp"
#include "shell.hpp"
#include "update.hpp"
#include <future>

namespace slate::update {
// The main window, which owns the dialog and the title bar button.
class Host {
  public:
    virtual bool connected() const = 0; // Whether a session is open or still closing.
    virtual bool quiet() const = 0;     // Whether an offer would not get in the way.
    virtual void hold(bool on) = 0;     // Lets no server connect during the installation.
    virtual void restart() = 0;         // Closes the app for the new version.

  protected:
    ~Host() = default;
};
// Checks for updates, offers them and installs them.
class Dialog final : public Shell {
    enum { CheckNow = FirstId, Inspect, CopyDetails, Automatic, Reopen, Ignore, Apply, Exit };
    Host& host;
    HWND owner{};
    std::shared_ptr<Request> request;
    std::future<void> worker;
    Handle marker; // Tells other starts of the app that it is about to be replaced.
    ULONGLONG next{};
    bool automatic = true, pending = false, usable = false, newer = false, reopen = false, applying = false;
    bool blocked = false, unreadFailure = false, open = false;
    int footer{}, actionTop{}, optionsTop{};
    Text ignored, available, heading, message, advice, caption, copy;
    Tone tone{};
    void setCaption(const Text& label);
    void refresh();
    void status(Text title, Text detail, Tone style = Tone::Normal);
    void fail(Problem problem);
    void inspect(bool manual);
    void cancel();
    void start(bool automaticCheck);
    void finished();
    void show();
    bool fit();
    bool installable() const { return usable && !blocked; }
    void paint(Draw&) override;
    void action(int id) override;
    void enter() override { action(Exit); }
    void escape() override { action(Exit); }
    LRESULT handle(UINT, WPARAM, LPARAM) override;
    SIZE smallest() const override { return {584, 440}; }

  public:
    explicit Dialog(Host& app) : host(app) {}
    // Belongs to this window from now on. Returns whether this version has just replaced another one.
    bool init(HWND window, bool restored);
    void shutdown(); // When that window closes.
    void poll();     // To be called twice a second.
    void click();
    bool checking() const { return worker.valid(); }
    bool installing() const { return applying; }
    const Text& label() const { return caption; } // What replaces the version in the title bar, if anything.
    static constexpr const wchar_t* widestLabel = L"Checking 99%"; // Keeps the button from resizing.
};
bool underway(); // Whether another process is about to replace this program.
} // namespace slate::update
