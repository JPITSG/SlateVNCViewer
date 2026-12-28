#pragma once
#include "store.hpp"

namespace slate::app {
// What happened, for the activity list. From any thread.
struct Event {
    SYSTEMTIME time;
    Text text;
};
void record(const Text&);
std::vector<Event> history();
void clearHistory();
// The window that shows the list and the saved connections.
void watch(HWND);
void changed(); // Tells it to look again.
constexpr UINT changedEvent = WM_APP + 2;
} // namespace slate::app
