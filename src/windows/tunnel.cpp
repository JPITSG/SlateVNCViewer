#include "tunnel.hpp"
#include "reader.hpp"
#include "shell.hpp"
#include "system.hpp"
#include <shellapi.h>

namespace slate {
namespace {
constexpr wchar_t marker[] = L"SLATE_ASKPASS";
Text sshProgram() {
    wchar_t folder[MAX_PATH]{};
    for (const wchar_t* variable :
         {L"%SystemRoot%\\System32\\OpenSSH\\ssh.exe", L"%ProgramFiles%\\OpenSSH\\ssh.exe"})
        if (ExpandEnvironmentStringsW(variable, folder, MAX_PATH) &&
            GetFileAttributesW(folder) != INVALID_FILE_ATTRIBUTES)
            return folder;
    throw Closed("The SSH client is missing. Add \"OpenSSH Client\" to the optional features of Windows");
}
// The current variables with a few more.
Text environment(std::initializer_list<std::pair<const wchar_t*, Text>> more) {
    Text block;
    const auto all = GetEnvironmentStringsW();
    for (auto p = all; *p; p += wcslen(p) + 1) {
        bool replaced = false;
        for (auto& [name, value] : more)
            replaced |= !_wcsnicmp(p, name, wcslen(name)) && p[wcslen(name)] == L'=';
        if (!replaced) block.append(p, wcslen(p) + 1);
    }
    FreeEnvironmentStringsW(all);
    for (auto& [name, value] : more)
        block += Text(name) + L"=" + value + L'\0';
    return block + L'\0';
}
} // namespace

Tunnel::Tunnel(const Text& gateway, const Address& target) {
    Address via;
    std::string user, place = narrow(gateway);
    if (const auto sign = place.rfind('@'); sign != std::string::npos) {
        user = place.substr(0, sign);
        place.erase(0, sign + 1);
    }
    // For SSH, the number after the colon always is a port.
    if (const auto colon = place.rfind(':'); colon != std::string::npos && place.find(':') == colon)
        place.insert(colon, ":");
    // These go into a command line, where SSH must not take them for options. The name can have
    // spaces and a domain, as in corp\alice.
    if (!parse(place, via) || via.host.empty() || via.host[0] == '-' ||
        (place + target.host).find_first_of("\" \t\\\r\n") != std::string::npos ||
        (!user.empty() &&
         (user[0] == '-' || user.back() == '\\' || user.find_first_of("\"\t\r\n") != std::string::npos)))
        throw Closed("Enter the SSH gateway as user@host or user@host:port");
    if (place.find(':') == std::string::npos) via.port = 22;
    port = freePort();
    if (!port) throw Closed("Windows has no free port for the SSH tunnel");
    const auto bracket = [](const std::string& h) {
        return h.find(':') == std::string::npos ? h : "[" + h + "]";
    };
    std::string line = " -N -T -o LogLevel=ERROR -o ExitOnForwardFailure=yes -o ServerAliveInterval=15"
                       " -o ServerAliveCountMax=3 -o IPQoS=lowdelay -L 127.0.0.1:" +
                       std::to_string(port) + ":" + bracket(target.host) + ":" + std::to_string(target.port) +
                       " -p " + std::to_string(via.port) + (user.empty() ? "" : " -l \"" + user + "\"") +
                       " " + via.host;
    const Text exe = sshProgram();
    Text command = L"\"" + exe + L"\"" + widen(line);
    // SSH uses the helper if it has no console and thinks that there is a display.
    Text variables = environment({{L"SSH_ASKPASS", program()},
                                  {L"SSH_ASKPASS_REQUIRE", L"force"},
                                  {L"DISPLAY", L"slate:0"},
                                  {marker, L"1"}});
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    Handle writer,
        nothing(CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            &inherit, OPEN_EXISTING, 0, nullptr));
    CreatePipe(&errors.value, &writer.value, &inherit, 16384);
    SetHandleInformation(errors.value, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW start{};
    start.cb = sizeof(start);
    start.dwFlags = STARTF_USESTDHANDLES;
    start.hStdInput = start.hStdOutput = nothing.value;
    start.hStdError = writer.value;
    PROCESS_INFORMATION info{};
    job.reset(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE,
                        DETACHED_PROCESS | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED, variables.data(),
                        nullptr, &start, &info))
        throw Closed("The SSH client did not start: " + narrow(errorText(GetLastError())));
    process.reset(info.hProcess);
    // Even if this app crashes, no tunnel stays behind.
    AssignProcessToJobObject(job.value, process.value);
    ResumeThread(info.hThread);
    CloseHandle(info.hThread);
}
Tunnel::~Tunnel() {
    if (process) TerminateProcess(process.value, 0);
}
Socket Tunnel::connect(const std::atomic<bool>& stop) {
    for (;;) {
        if (stop) throw Closed("Cancelled");
        if (WaitForSingleObject(process.value, 0) == WAIT_OBJECT_0) {
            char text[2048]{};
            DWORD size = 0;
            DWORD waiting = 0;
            if (PeekNamedPipe(errors.value, nullptr, 0, nullptr, &waiting, nullptr) && waiting)
                ReadFile(errors.value, text, sizeof(text) - 1, &size, nullptr);
            std::string why(text, size);
            while (!why.empty() && why.back() <= ' ')
                why.pop_back();
            why.erase(0, why.rfind('\n') + 1);
            throw Closed("The SSH gateway did not let the connection through" +
                         (why.empty() ? "" : ": " + why));
        }
        try {
            // SSH listens as soon as the user is signed in there.
            return Socket::connect({"127.0.0.1", port}, stop, 200);
        } catch (const Closed&) {
            Sleep(30);
        }
    }
}

bool answerSsh(int& code) {
    wchar_t set[4]{};
    if (!GetEnvironmentVariableW(marker, set, 4)) return false;
    int count = 0;
    auto words = CommandLineToArgvW(GetCommandLineW(), &count);
    Text prompt;
    for (int i = 1; words && i < count; ++i)
        prompt += (i > 1 ? L" " : L"") + Text(words[i]);
    LocalFree(words);
    code = 1;
    Text answer;
    if (prompt.find(L"yes/no") != Text::npos) {
        // The question itself asks for typing "yes", which a button does better.
        if (const auto end = prompt.find(L"Are you sure"); end != Text::npos) prompt.resize(end);
        while (!prompt.empty() && prompt.back() <= L' ')
            prompt.pop_back();
        const int choice = ask(nullptr, {.title = L"SSH gateway",
                                         .heading = L"Is this the right gateway?",
                                         .body = prompt,
                                         .icon = Shield,
                                         .tone = Tone::Caution,
                                         .buttons = {L"Trust and connect", L"Cancel"}});
        answer = choice == 0 ? L"yes" : L"no";
        code = 0;
    } else if (ask(nullptr, {.title = L"SSH gateway",
                             .heading = L"Sign in to the SSH gateway",
                             .body = prompt,
                             .icon = Key,
                             .buttons = {L"Continue", L"Cancel"},
                             .secret = &answer}) == 0)
        code = 0;
    if (code) return true;
    std::string bytes = narrow(answer);
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), bytes.data(), DWORD(bytes.size()), &written, nullptr);
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), "\n", 1, &written, nullptr);
    wipe(bytes);
    wipe(answer);
    return true;
}
} // namespace slate
