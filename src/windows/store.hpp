#pragma once
#include "platform.hpp"

namespace slate {
// A saved connection.
struct Profile {
    Text id; // Empty for one that is not saved.
    Text name, address, user, gateway;
    Bytes password; // Encrypted for this Windows account.
    bool viewOnly = false, shared = true, clipboard = true, fullScreen = false, everyDisplay = false;
    bool systemKeys = false; // Sends Alt+Tab and the like from a window too.
    bool follow = false;     // Resizes the remote screen with the window.
    bool reconnect = true;
    int scale = 0; // In percent, or 0 to fit the window.
    Protection protection = Protection::Automatic;
    Quality quality = Quality::Automatic;
    Colors colors = Colors::Full;
    std::int32_t encoding = -1;
    std::uint64_t used = 0; // When it last connected, in FILETIME units.
    int encrypted = -1;     // Whether that connection was. -1 if it never connected.
    RECT place{};           // Of the session window.
    bool maximized = false;
    std::size_t rank = 0; // In the order of the user, or 0.

    Text title() const { return name.empty() ? address : name; }
    bool standard() const; // Whether every choice is still the usual one.
};
// In the order of the user with new ones on top. Without such an order, the last used one is first.
std::vector<Profile> loadProfiles();
bool arrange(const std::vector<Profile>&); // Keeps this order, or none if it is empty.
bool arranged();                           // Whether there is an order of the user.
bool save(Profile&);
// Changes a saved connection without touching what another window changed.
bool updateProfile(const Text& id, const std::function<void(Profile&)>&);
void erase(const Profile&);

// The keys of servers that the user trusts, by address.
std::string trustedKey(const Text& server);
bool trustKey(const Text& server, const std::string& pin);

DWORD setting(const wchar_t* name, DWORD fallback);
Text setting(const wchar_t* name); // Empty if there is none.
bool setSetting(const wchar_t* name, DWORD value);
bool setSetting(const wchar_t* name, const Text& value);
} // namespace slate
