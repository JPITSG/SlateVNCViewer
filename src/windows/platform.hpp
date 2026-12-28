#pragma once
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include "client.hpp"
#include <functional>
#include <string>
#include <utility>

namespace slate {
using Text = std::wstring;
Text widen(const std::string& utf8);
std::string narrow(const Text&);
inline HMODULE module() {
    return GetModuleHandleW(nullptr);
}
template <class F> F procedure(const wchar_t* library, const char* name) {
    HMODULE m = GetModuleHandleW(library);
    if (!m) m = LoadLibraryExW(library, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return m ? reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(m, name))) : nullptr;
}

struct Handle {
    HANDLE value;
    explicit Handle(HANDLE h = nullptr) : value(h) {}
    Handle(Handle&& other) noexcept : value(std::exchange(other.value, nullptr)) {}
    Handle& operator=(Handle&& other) noexcept {
        reset(std::exchange(other.value, nullptr));
        return *this;
    }
    ~Handle() { reset(); }
    explicit operator bool() const { return value && value != INVALID_HANDLE_VALUE; }
    void reset(HANDLE h = nullptr) {
        if (*this) CloseHandle(value);
        value = h;
    }
};
// A COM interface pointer.
template <class T> class Com {
    T* p{};

  public:
    Com() = default;
    Com(Com&& other) noexcept : p(std::exchange(other.p, nullptr)) {}
    Com& operator=(Com&& other) noexcept {
        std::swap(p, other.p);
        return *this;
    }
    ~Com() { reset(); }
    void reset() {
        if (auto old = std::exchange(p, nullptr)) old->Release();
    }
    T* get() const { return p; }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
    T** out() {
        reset();
        return &p;
    }
    T* const* list() const { return &p; }
    template <class U> Com<U> as() const {
        Com<U> other;
        if (p) p->QueryInterface(__uuidof(U), reinterpret_cast<void**>(other.out()));
        return other;
    }
};
} // namespace slate
