#include "store.hpp"
#include <objbase.h>
#include <tuple>

namespace slate {
namespace {
constexpr wchar_t root[] = L"Software\\SlateVNCViewer", servers[] = L"Software\\SlateVNCViewer\\Servers",
                  connections[] = L"Software\\SlateVNCViewer\\Connections",
                  order[] = L"Order"; // Every id between backslashes, which no id contains.
struct Registry {
    HKEY key{};
    Registry(const Text& path, bool write) {
        if (write)
            RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr,
                            &key, nullptr);
        else
            RegOpenKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, KEY_READ, &key);
    }
    Registry(const Registry&) = delete;
    ~Registry() {
        if (key) RegCloseKey(key);
    }
    Text text(const wchar_t* name) const {
        DWORD size = 0;
        if (RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, nullptr, &size) || size < 2) return {};
        Text s(size / 2, 0);
        if (RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, s.data(), &size)) return {};
        s.resize(wcslen(s.c_str()));
        return s;
    }
    Bytes data(const wchar_t* name) const {
        DWORD size = 0;
        if (RegGetValueW(key, nullptr, name, RRF_RT_REG_BINARY, nullptr, nullptr, &size)) return {};
        Bytes b(size);
        if (RegGetValueW(key, nullptr, name, RRF_RT_REG_BINARY, nullptr, b.data(), &size)) return {};
        b.resize(size);
        return b;
    }
    DWORD number(const wchar_t* name, DWORD fallback) const {
        DWORD value = 0, size = sizeof(value);
        return RegGetValueW(key, nullptr, name, RRF_RT_REG_DWORD, nullptr, &value, &size) ? fallback : value;
    }
    bool set(const wchar_t* name, DWORD type, const void* p, size_t size) const {
        return key && !RegSetValueExW(key, name, 0, type, static_cast<const BYTE*>(p), DWORD(size));
    }
    bool set(const wchar_t* name, const Text& s) const {
        return set(name, REG_SZ, s.c_str(), (s.size() + 1) * sizeof(wchar_t));
    }
    bool set(const wchar_t* name, DWORD n) const { return set(name, REG_DWORD, &n, sizeof(n)); }
};
enum : DWORD {
    ViewOnly = 1,
    Exclusive = 2,
    NoClipboard = 4,
    FullScreen = 8,
    EveryDisplay = 16,
    SystemKeys = 32,
    Follow = 64,
    NoReconnect = 128,
    Maximized = 256
};
template <class E> E choice(DWORD value, E last) {
    return value <= DWORD(last) ? E(value) : E(0);
}
Text path(const Text& id) {
    return Text(connections) + L"\\" + id;
}
bool write(Profile& p) {
    if (p.id.empty()) {
        GUID unique{};
        if (FAILED(CoCreateGuid(&unique))) return false;
        wchar_t text[40]{};
        StringFromGUID2(unique, text, 40);
        p.id = text;
        if (const Text now = setting(order); !now.empty()) setSetting(order, L"\\" + p.id + now);
    }
    Registry r(path(p.id), true);
    const std::pair<bool, DWORD> options[] = {
        {p.viewOnly, ViewOnly},     {!p.shared, Exclusive},         {!p.clipboard, NoClipboard},
        {p.fullScreen, FullScreen}, {p.everyDisplay, EveryDisplay}, {p.systemKeys, SystemKeys},
        {p.follow, Follow},         {!p.reconnect, NoReconnect},    {p.maximized, Maximized}};
    DWORD on = 0;
    for (auto& [set, flag] : options)
        if (set) on |= flag;
    return r.set(L"Name", p.name) && r.set(L"Address", p.address) && r.set(L"User", p.user) &&
           r.set(L"Gateway", p.gateway) &&
           r.set(L"Password", REG_BINARY, p.password.data(), p.password.size()) && r.set(L"Options", on) &&
           r.set(L"Scale", DWORD(p.scale)) && r.set(L"Encryption", DWORD(p.protection)) &&
           r.set(L"Quality", DWORD(p.quality)) && r.set(L"Colors", DWORD(p.colors)) &&
           r.set(L"Encoding", DWORD(p.encoding)) && r.set(L"Encrypted", DWORD(p.encrypted)) &&
           r.set(L"Used", REG_BINARY, &p.used, sizeof(p.used)) &&
           r.set(L"Window", REG_BINARY, &p.place, sizeof(p.place));
}
// The main window and the sessions change connections, each from a thread of its own.
Mutex changing;
} // namespace

std::vector<Profile> loadProfiles() {
    std::vector<Profile> all;
    Registry list(connections, false);
    if (!list.key) return all;
    const Text own = setting(order);
    for (DWORD i = 0;; ++i) {
        wchar_t id[256]{};
        DWORD length = 256;
        if (RegEnumKeyExW(list.key, i, id, &length, nullptr, nullptr, nullptr, nullptr)) break;
        Registry r(path(id), false);
        Profile p;
        p.id = id;
        p.name = r.text(L"Name");
        p.address = r.text(L"Address");
        if (p.address.empty()) continue;
        p.user = r.text(L"User");
        p.gateway = r.text(L"Gateway");
        p.password = r.data(L"Password");
        const DWORD on = r.number(L"Options", 0);
        p.viewOnly = on & ViewOnly;
        p.shared = !(on & Exclusive);
        p.clipboard = !(on & NoClipboard);
        p.fullScreen = on & FullScreen;
        p.everyDisplay = on & EveryDisplay;
        p.systemKeys = on & SystemKeys;
        p.follow = on & Follow;
        p.reconnect = !(on & NoReconnect);
        p.maximized = on & Maximized;
        p.scale = std::clamp(int(r.number(L"Scale", 0)), 0, 800);
        p.protection = choice(r.number(L"Encryption", 0), Protection::Off);
        p.quality = choice(r.number(L"Quality", 0), Quality::Low);
        p.colors = choice(r.number(L"Colors", 0), Colors::Few);
        p.encoding = std::int32_t(r.number(L"Encoding", DWORD(-1)));
        p.encrypted = int(r.number(L"Encrypted", DWORD(-1)));
        if (const auto b = r.data(L"Used"); b.size() == sizeof(p.used))
            std::copy_n(b.data(), b.size(), reinterpret_cast<Byte*>(&p.used));
        if (const auto b = r.data(L"Window"); b.size() == sizeof(RECT))
            std::copy_n(b.data(), b.size(), reinterpret_cast<Byte*>(&p.place));
        p.rank = own.find(L"\\" + p.id + L"\\") + 1; // 0 for one that is not in there.
        all.push_back(std::move(p));
    }
    std::stable_sort(all.begin(), all.end(),
                     [](auto& a, auto& b) { return std::tie(a.rank, b.used) < std::tie(b.rank, a.used); });
    return all;
}
bool arrange(const std::vector<Profile>& all) {
    std::lock_guard lock(changing);
    Text now;
    for (auto& p : all)
        now += L"\\" + p.id;
    return setSetting(order, now.empty() ? now : now + L"\\");
}
bool arranged() {
    return !setting(order).empty();
}
bool Profile::standard() const {
    const auto choices = [](const Profile& p) {
        return std::tie(p.viewOnly, p.shared, p.clipboard, p.fullScreen, p.everyDisplay, p.systemKeys,
                        p.follow, p.reconnect, p.scale, p.protection, p.quality, p.colors, p.encoding);
    };
    return choices(*this) == choices(Profile());
}
bool save(Profile& p) {
    std::lock_guard lock(changing);
    return write(p);
}
bool updateProfile(const Text& id, const std::function<void(Profile&)>& edit) {
    std::lock_guard lock(changing);
    for (auto& p : loadProfiles())
        if (p.id == id) {
            edit(p);
            return write(p);
        }
    return false;
}
void erase(const Profile& p) {
    std::lock_guard lock(changing);
    if (!p.id.empty()) RegDeleteTreeW(HKEY_CURRENT_USER, path(p.id).c_str());
}

std::string trustedKey(const Text& server) {
    return narrow(Registry(servers, false).text(server.c_str()));
}
bool trustKey(const Text& server, const std::string& pin) {
    return Registry(servers, true).set(server.c_str(), widen(pin));
}
DWORD setting(const wchar_t* name, DWORD fallback) {
    return Registry(root, false).number(name, fallback);
}
Text setting(const wchar_t* name) {
    return Registry(root, false).text(name);
}
bool setSetting(const wchar_t* name, DWORD value) {
    return Registry(root, true).set(name, value);
}
bool setSetting(const wchar_t* name, const Text& value) {
    return Registry(root, true).set(name, value);
}
} // namespace slate
