// SSH through beam, over the public DHT, with a plain echo server in the place of the SSH server.
//
//   beam-tunnel-test
//   beam-tunnel-test pipe <seed> <peer>    what "beam ssh-pipe" does; started by the test

#include <uv.h>

#include <winsock2.h>
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "node.h"
#include "tunnel.h"

using namespace beam;

namespace {

std::atomic<int> failures = 0, sessions = 0;

void check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "ok    " : "FAILED", what.c_str());
    std::fflush(stdout);
    if (!ok) ++failures;
}

// Sends everything back; "bye" at the end of the input is the last thing. Slow at first, so that the sender has to wait.
uint16_t start_echo() {
    const SOCKET listener = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int size = sizeof address;
    bind(listener, reinterpret_cast<sockaddr*>(&address), size);
    listen(listener, 5);
    getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size);
    std::thread([listener] {
        for (;;) {
            const SOCKET one = accept(listener, nullptr, nullptr);
            if (one == INVALID_SOCKET) return;
            ++sessions;
            std::thread([one] {
                std::vector<char> buffer(100000);
                Sleep(1000);
                for (int count; (count = recv(one, buffer.data(), int(buffer.size()), 0)) > 0;)
                    for (int done = 0; done < count;) {
                        const int sent = send(one, buffer.data() + done, count - done, 0);
                        if (sent <= 0) break;
                        done += sent;
                    }
                send(one, "bye", 3, 0);
                closesocket(one);
                --sessions;
            }).detach();
        }
    }).detach();
    return ntohs(address.sin_port);
}

struct Pipe {
    HANDLE process = nullptr, input = nullptr, output = nullptr, errors = nullptr;
    Pipe(const Key& seed, const Key& peer) {
        SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
        HANDLE in, out, err;
        CreatePipe(&in, &input, &inherit, 0);
        CreatePipe(&output, &out, &inherit, 0);
        CreatePipe(&errors, &err, &inherit, 0);
        for (const HANDLE ours : {input, output, errors}) SetHandleInformation(ours, HANDLE_FLAG_INHERIT, 0);
        wchar_t self[MAX_PATH];
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        std::wstring line = L"\"" + std::wstring(self) + L"\" pipe " + to_wide(to_code(seed)) + L" " + to_wide(to_code(peer));
        STARTUPINFOW startup{};
        startup.cb = sizeof startup;
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = in, startup.hStdOutput = out, startup.hStdError = err;
        PROCESS_INFORMATION started{};
        CreateProcessW(self, line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &started);
        CloseHandle(started.hThread);
        process = started.hProcess;
        for (const HANDLE theirs : {in, out, err}) CloseHandle(theirs);
    }
    void write(const std::string& text) {
        DWORD count;
        for (size_t at = 0; at < text.size(); at += count)
            if (!WriteFile(input, text.data() + at, DWORD(std::min(text.size() - at, size_t(70000))), &count, nullptr)) return;
    }
    void end() { CloseHandle(std::exchange(input, nullptr)); }
    static std::string read(HANDLE from, size_t most = SIZE_MAX) {
        std::string text;
        std::vector<char> buffer(100000);
        for (DWORD count; text.size() < most && ReadFile(from, buffer.data(), DWORD(std::min(buffer.size(), most - text.size())), &count, nullptr) && count;)
            text.append(buffer.data(), count);
        return text;
    }
    int exit_code() {
        DWORD code = 99;
        if (WaitForSingleObject(process, 40000) == WAIT_OBJECT_0) GetExitCodeProcess(process, &code);
        else TerminateProcess(process, 98);
        return int(code);
    }
};

std::unique_ptr<Node> start_server(const Config& config, uint16_t port, std::atomic<bool>& ready, const std::atomic<bool>& allowed) {
    NodeOptions options;
    options.seed = config.seed();
    options.receive = true;
    options.ssh_port = port;
    options.is_paired = [](const Key&) { return true; };
    options.may_use_ssh = [&](const Key&) { return allowed.load(); };
    options.on_event = [&](const Event& event) { if (event.kind == Event::Kind::Listening) ready = true; };
    std::string error;
    return Node::start(std::move(options), error);
}

}  // namespace

int main(int count, char** arguments) {
    if (count == 4 && std::string(arguments[1]) == "pipe") {
        std::string error;
        const int result = ssh_pipe(*from_code(arguments[2]), *from_code(arguments[3]), 0, 1, error);
        std::fprintf(stderr, "%s", error.c_str());
        std::fflush(stderr);
        ExitProcess(UINT(result));
    }
    WSADATA unused;
    if (WSAStartup(MAKEWORD(2, 2), &unused) != 0) return 2;
    const auto home = std::filesystem::temp_directory_path() / ("beam-tunnel-test-" + std::to_string(GetCurrentProcessId()));
    std::string error;
    const auto here = Config::open(home / "here", error), there = Config::open(home / "there", error), closed = Config::open(home / "closed", error);
    if (!here || !there || !closed) return 2;
    std::atomic<bool> ready = false, ready_closed = false, allowed = true, always = true;
    const auto node = start_server(*there, start_echo(), ready, allowed), without = start_server(*closed, 1, ready_closed, always);
    for (int i = 0; i < 400 && !(ready && ready_closed); ++i) Sleep(100);
    check(ready && ready_closed, "both PCs are online");

    {
        Pipe pipe(here->seed(), there->public_key());
        std::string sent(30'000'000, '\0');
        uint32_t seed = 7;
        for (char& c : sent) c = char((seed = seed * 1664525 + 1013904223) >> 24);
        std::thread writer([&] {
            pipe.write(sent);
            pipe.end();
        });
        const uint64_t start = GetTickCount64();
        const std::string back = Pipe::read(pipe.output);
        writer.join();
        check(back == sent + "bye", "30 MB there and back, then its last words after our end (" + std::to_string(GetTickCount64() - start) + " ms)");
        const std::string problem = Pipe::read(pipe.errors);
        check(pipe.exit_code() == 0 && problem.empty(), "it ends without a problem " + problem + " (" + std::to_string(back.size()) + " bytes)");
    }
    {
        Pipe pipe(here->seed(), there->public_key());
        pipe.write("hello");
        check(Pipe::read(pipe.output, 5) == "hello", "a short answer comes at once");
        check(sessions == 1, "one session");
        TerminateProcess(pipe.process, 1);
        const uint64_t start = GetTickCount64();
        while (sessions && GetTickCount64() - start < 60000) Sleep(50);
        check(sessions == 0, "ssh was killed: its session on the other PC ends too (" + std::to_string(GetTickCount64() - start) + " ms)");
    }
    {
        Pipe pipe(here->seed(), closed->public_key());
        check(pipe.exit_code() == 1 && Pipe::read(pipe.errors) == "no SSH server answers on that PC", "no SSH server there");
        allowed = false;
        Pipe refused(here->seed(), there->public_key());
        check(refused.exit_code() == 1 && Pipe::read(refused.errors) == "that PC does not let this one use SSH", "not allowed there");
        check(sessions == 0, "and nothing reached the SSH server");
    }
    std::error_code code;
    std::filesystem::remove_all(home, code);
    std::printf("%s\n", failures ? "tunnel: FAILED" : "tunnel: passed");
    std::fflush(stdout);
    ExitProcess(failures ? 1 : 0);
}
