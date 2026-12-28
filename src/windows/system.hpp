#pragma once
#include "platform.hpp"
#include <optional>

namespace slate {
bool setText(HWND, const Text&);
// Text with \n line ends, up to this many characters. Leaves out what this window put there.
std::optional<std::string> clipboardText(HWND, size_t most);
bool setPicture(HWND, HBITMAP); // Also hands over the bitmap if it succeeds.
bool systemDark();
// Whether Windows trusts these certificates for the host.
bool certified(const std::vector<Bytes>& chain, const std::string& host);
Bytes protect(const std::string&);
std::string unprotect(const Bytes&);
// Asks Windows to run this process at full speed while a session is open.
void hurry(bool on);
Text pictureFolder();
Text errorText(DWORD);
Text program(); // The path of this app.
} // namespace slate
