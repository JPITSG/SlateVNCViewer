#pragma once
#include <algorithm>
#include <cmath>
#include <utility>

namespace slate {
// Decides when to ask for updates if the server does not send them on its own. It answers
// each request at most once, so with one at a time the picture changes once per round trip.
// Over a long line, a few requests on the way make it as smooth as nearby. If the line is
// busy, more of them would only make the updates wait. All times are in milliseconds.
class Pace {
    static constexpr int most = 8;
    static constexpr double interval = 16, never = 1e18; // 60 updates a second are enough.
    double sent[most]{};                                 // Requests on their way, the oldest first.
    int open = 0;
    double next = never;                                // When to send another one.
    double before = never, lately = never, renewed = 0; // The quickest answers.
    double busy = 0; // Until when to assume that the line has no room for more.
    bool slow = false, late = false, held = false;

    double trip() const { return std::min(before, lately); }

  public:
    // An update begins. Returns whether to ask for the next one right away.
    bool answered(double now) {
        next = never;
        held = false;
        if (!open) return true;
        const double waited = now - sent[0];
        if (now - renewed > 5000) {
            before = lately;
            lately = never;
            renewed = now;
        }
        lately = std::min(lately, waited);
        late = waited > trip() * 1.5 + 30;
        // The server answers several requests at once if they arrive before anything changes.
        // While the line is busy, there always is something to send.
        int done = 1;
        while (!slow && done < open && sent[done] < now - trip() * 1.25 - interval)
            ++done;
        std::copy(sent + done, sent + open, sent);
        open -= done;
        held = slow && open;
        return !held; // Another one is on its way.
    }
    void asked(double now) {
        if (std::exchange(held, false)) open = 0; // The line fell quiet, so everything was answered.
        if (open == most) std::copy(sent + 1, sent + open--, sent);
        sent[open++] = now;
        const bool more = trip() < never && open < std::min<double>(most, trip() / interval);
        next = more && !slow && !late ? now + interval : never;
    }
    // The update is complete. Its data took this long to arrive.
    void took(double now, double time) {
        if (time > interval) busy = now + 500;
        slow = now < busy;
        // On a busy line, the answer to the other request follows at once.
        if (held)
            next = now + interval / 2;
        else if (slow)
            next = never;
    }
    bool due(double now) const { return now >= next; }
    // How long reading may wait for data until another request is due.
    int patience(double now, int longest) const {
        if (next == never) return longest;
        const int left = std::max(0, int(std::ceil(next - now)));
        return longest < 0 ? left : std::min(left, longest);
    }
};
} // namespace slate
