#define CERT_CHAIN_PARA_HAS_EXTRA_FIELDS
#include "system.hpp"
#include <dwmapi.h>
#include <shlobj.h>
#include <wincrypt.h>
#include <mmsystem.h>
#include <cstring>

namespace slate {
Text widen(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    Text out(size_t(n), 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), out.data(), n);
    return out;
}
std::string narrow(const Text& s) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size_t(n), 0);
    WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), out.data(), n, nullptr, nullptr);
    return out;
}

namespace {
bool openClipboard(HWND owner, bool* busy = nullptr) {
    for (int tries = busy ? 1 : 5;; Sleep(5)) {
        if (OpenClipboard(owner)) return true;
        if (!--tries) break;
    }
    if (busy) *busy = true;
    return false;
}
bool isDark(const wchar_t* path, const wchar_t* name) {
    DWORD value = 1, size = sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER, path, name, RRF_RT_REG_DWORD, nullptr, &value, &size) ==
               ERROR_SUCCESS &&
           !value;
}
struct Blob {
    DATA_BLOB blob{};
    ~Blob() {
        if (!blob.pbData) return;
        SecureZeroMemory(blob.pbData, blob.cbData);
        LocalFree(blob.pbData);
    }
};
} // namespace
bool setText(HWND owner, const Text& value, bool* busy) {
    if (!openClipboard(owner, busy)) return false;
    bool copied = false;
    const size_t size = (value.size() + 1) * sizeof(wchar_t);
    HGLOBAL data = GlobalAlloc(GMEM_MOVEABLE, size);
    if (data) {
        if (auto p = GlobalLock(data)) {
            std::memcpy(p, value.c_str(), size);
            GlobalUnlock(data);
            copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, data);
        }
        if (!copied) GlobalFree(data);
    }
    CloseClipboard();
    return copied;
}
std::optional<std::string> clipboardText(HWND owner, size_t most, bool* busy) {
    if ((owner && GetClipboardOwner() == owner) || !IsClipboardFormatAvailable(CF_UNICODETEXT) ||
        !openClipboard(owner, busy))
        return {};
    std::optional<std::string> result;
    auto data = GetClipboardData(CF_UNICODETEXT);
    if (auto p = data ? static_cast<const wchar_t*>(GlobalLock(data)) : nullptr) {
        Text text;
        for (size_t i = 0, size = GlobalSize(data) / 2; i < size && p[i] && text.size() < most; ++i)
            if (p[i] != L'\r') text.push_back(p[i]);
        GlobalUnlock(data);
        result = narrow(text);
    }
    CloseClipboard();
    return result;
}
bool setPicture(HWND owner, HBITMAP picture) {
    if (!picture || !openClipboard(owner)) return false;
    const bool copied = EmptyClipboard() && SetClipboardData(CF_BITMAP, picture);
    CloseClipboard();
    return copied;
}
bool systemDark() {
    return isDark(L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme");
}

bool certified(const std::vector<Bytes>& chain, const std::string& host) {
    if (chain.empty() || host.empty()) return false;
    HCERTSTORE others = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, nullptr);
    if (!others) return false;
    for (size_t i = 1; i < chain.size(); ++i)
        CertAddEncodedCertificateToStore(others, X509_ASN_ENCODING, chain[i].data(), DWORD(chain[i].size()),
                                         CERT_STORE_ADD_ALWAYS, nullptr);
    bool good = false;
    if (auto own = CertCreateCertificateContext(X509_ASN_ENCODING, chain[0].data(), DWORD(chain[0].size()))) {
        char purpose[] = szOID_PKIX_KP_SERVER_AUTH;
        LPSTR purposes[] = {purpose};
        CERT_CHAIN_PARA want{};
        want.cbSize = sizeof(want);
        want.RequestedUsage.dwType = USAGE_MATCH_TYPE_OR;
        want.RequestedUsage.Usage.cUsageIdentifier = 1;
        want.RequestedUsage.Usage.rgpszUsageIdentifier = purposes;
        // Windows may look for missing certificates on the Internet, which takes long on an
        // isolated network. One that signed itself has nothing to look for.
        want.dwUrlRetrievalTimeout = 3000;
        const bool alone =
            CertCompareCertificateName(X509_ASN_ENCODING, &own->pCertInfo->Subject, &own->pCertInfo->Issuer);
        const DWORD flags =
            alone ? CERT_CHAIN_CACHE_ONLY_URL_RETRIEVAL | CERT_CHAIN_DISABLE_AUTH_ROOT_AUTO_UPDATE : 0;
        PCCERT_CHAIN_CONTEXT found{};
        if (CertGetCertificateChain(nullptr, own, nullptr, others, &want, flags, nullptr, &found)) {
            Text name = widen(host);
            SSL_EXTRA_CERT_CHAIN_POLICY_PARA server{};
            server.cbSize = sizeof(server);
            server.dwAuthType = AUTHTYPE_SERVER;
            server.pwszServerName = name.data();
            CERT_CHAIN_POLICY_PARA rules{};
            rules.cbSize = sizeof(rules);
            rules.pvExtraPolicyPara = &server;
            CERT_CHAIN_POLICY_STATUS status{};
            status.cbSize = sizeof(status);
            good = !found->TrustStatus.dwErrorStatus &&
                   CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, found, &rules, &status) &&
                   !status.dwError;
            CertFreeCertificateChain(found);
        }
        CertFreeCertificateContext(own);
    }
    CertCloseStore(others, 0);
    return good;
}

Bytes protect(const std::string& secret) {
    DATA_BLOB plain{DWORD(secret.size()), reinterpret_cast<BYTE*>(const_cast<char*>(secret.data()))};
    Blob out;
    if (secret.empty() || !CryptProtectData(&plain, L"Slate VNC Viewer", nullptr, nullptr, nullptr,
                                            CRYPTPROTECT_UI_FORBIDDEN, &out.blob))
        return {};
    return {out.blob.pbData, out.blob.pbData + out.blob.cbData};
}
std::string unprotect(const Bytes& data) {
    DATA_BLOB in{DWORD(data.size()), const_cast<BYTE*>(data.data())};
    Blob out;
    if (data.empty() ||
        !CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out.blob))
        return {};
    return {reinterpret_cast<char*>(out.blob.pbData), out.blob.cbData};
}

void hurry(bool on) {
    // One session can start at the moment the last one ends, and the later call has to win.
    static Mutex guard;
    static int sessions = 0;
    std::lock_guard lock(guard);
    sessions += on ? 1 : -1;
    if (sessions != (on ? 1 : 0)) return;
    struct {
        ULONG version, control, state;
    } throttling{1, on ? 1u | 4u : 0u, 0}; // Neither slow down nor ignore the timer resolution.
    using Fn = BOOL(WINAPI*)(HANDLE, int, void*, DWORD);
    if (auto set = procedure<Fn>(L"kernel32.dll", "SetProcessInformation"))
        set(GetCurrentProcess(), 4, &throttling, sizeof(throttling));
    if (on)
        timeBeginPeriod(1);
    else
        timeEndPeriod(1);
    SetPriorityClass(GetCurrentProcess(), on ? ABOVE_NORMAL_PRIORITY_CLASS : NORMAL_PRIORITY_CLASS);
}
Text pictureFolder() {
    wchar_t path[MAX_PATH]{};
    for (int kind : {CSIDL_MYPICTURES, CSIDL_PERSONAL, CSIDL_DESKTOPDIRECTORY})
        if (SUCCEEDED(SHGetFolderPathW(nullptr, kind, nullptr, SHGFP_TYPE_CURRENT, path)) && *path)
            return path;
    return L".";
}
Text errorText(DWORD error) {
    wchar_t text[512]{};
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error, 0,
                             text, 512, nullptr);
    while (n && (text[n - 1] <= L' ' || text[n - 1] == L'.'))
        text[--n] = 0;
    return n ? text : L"Windows error " + std::to_wstring(error);
}
Text program() {
    Text path(32768, 0);
    path.resize(GetModuleFileNameW(nullptr, path.data(), DWORD(path.size())));
    return path;
}
} // namespace slate
