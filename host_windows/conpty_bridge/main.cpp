// conpty_bridge.exe — UTF-8 Windows ConPTY Pseudo-Console bridge for Alma-style Mobile Terminal & Agent Harness.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

std::atomic<bool> g_alive{true};

bool FileExistsW(const std::wstring& p) {
    const DWORD attr = ::GetFileAttributesW(p.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool DirExistsW(const std::wstring& p) {
    const DWORD attr = ::GetFileAttributesW(p.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

std::pair<std::wstring, std::wstring> ResolveAllowlistedShell(const std::wstring& choice) {
    wchar_t sys_dir[MAX_PATH]{};
    ::GetSystemDirectoryW(sys_dir, MAX_PATH);
    std::wstring base(sys_dir);

    if (choice == L"cmd" || choice == L"cmd.exe") {
        std::wstring exe = base + L"\\cmd.exe";
        return {exe, L"\"" + exe + L"\" /K chcp 65001 >nul"};
    }

    const std::wstring utf8_init =
        L"-NoLogo -NoExit -Command \"chcp 65001 >$null; "
        L"[Console]::InputEncoding=[Console]::OutputEncoding=$OutputEncoding=[System.Text.UTF8Encoding]::new()\"";

    if (choice == L"pwsh" || choice == L"auto") {
        const std::wstring pwsh7 = L"C:\\Program Files\\PowerShell\\7\\pwsh.exe";
        if (FileExistsW(pwsh7)) {
            return {pwsh7, L"\"" + pwsh7 + L"\" " + utf8_init};
        }
    }

    std::wstring ps5 = base + L"\\WindowsPowerShell\\v1.0\\powershell.exe";
    return {ps5, L"\"" + ps5 + L"\" " + utf8_init};
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    ::SetConsoleCP(CP_UTF8);
    ::SetConsoleOutputCP(CP_UTF8);

    SHORT cols = 92;
    SHORT rows = 28;
    std::wstring shell_choice = L"auto";
    std::wstring work_dir;

    for (int i = 1; i + 1 < argc; i += 2) {
        std::wstring arg = argv[i];
        if (arg == L"--cols") cols = static_cast<SHORT>(std::wcstol(argv[i + 1], nullptr, 10));
        else if (arg == L"--rows") rows = static_cast<SHORT>(std::wcstol(argv[i + 1], nullptr, 10));
        else if (arg == L"--shell") shell_choice = argv[i + 1];
        else if (arg == L"--cwd") work_dir = argv[i + 1];
    }

    auto [shell_exe, shell_cmd] = ResolveAllowlistedShell(shell_choice);

    HANDLE pty_in_read = nullptr, pty_in_write = nullptr;
    HANDLE pty_out_read = nullptr, pty_out_write = nullptr;
    if (!::CreatePipe(&pty_in_read, &pty_in_write, nullptr, 0) ||
        !::CreatePipe(&pty_out_read, &pty_out_write, nullptr, 0)) {
        return 1;
    }

    HPCON hpc = nullptr;
    COORD size{cols > 10 ? cols : SHORT(80), rows > 4 ? rows : SHORT(24)};
    const HRESULT hr = ::CreatePseudoConsole(size, pty_in_read, pty_out_write, 0, &hpc);
    ::CloseHandle(pty_in_read);
    ::CloseHandle(pty_out_write);

    if (FAILED(hr) || !hpc) {
        ::CloseHandle(pty_in_write);
        ::CloseHandle(pty_out_read);
        return 1;
    }

    SIZE_T attr_size = 0;
    ::InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
    std::vector<uint8_t> attr_buf(attr_size);
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(STARTUPINFOEXW);
    // CRITICAL: When conpty_bridge itself is spawned with redirected stdin/stdout pipes (e.g. by Go exec.Command),
    // leaving dwFlags=0 causes kernelbase.dll to copy conpty_bridge's pipe handle values into the child PEB instead
    // of binding ConPTY's \Device\ConDrv\CurrentIn! Setting STARTF_USESTDHANDLES with nullptr forces ConPTY attachment.
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = nullptr;
    si.StartupInfo.hStdOutput = nullptr;
    si.StartupInfo.hStdError = nullptr;
    si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buf.data());

    if (!::InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &attr_size) ||
        !::UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
                                     hpc, sizeof(HPCON), nullptr, nullptr)) {
        ::ClosePseudoConsole(hpc);
        ::CloseHandle(pty_in_write);
        ::CloseHandle(pty_out_read);
        return 1;
    }

    const wchar_t* cwd_ptr = (!work_dir.empty() && DirExistsW(work_dir)) ? work_dir.c_str() : nullptr;

    PROCESS_INFORMATION pi{};
    std::wstring mutable_cmd = shell_cmd;
    const BOOL ok = ::CreateProcessW(
        shell_exe.c_str(),
        mutable_cmd.data(),
        nullptr,
        nullptr,
        FALSE,
        EXTENDED_STARTUPINFO_PRESENT,
        nullptr,
        cwd_ptr,
        &si.StartupInfo,
        &pi);

    ::DeleteProcThreadAttributeList(si.lpAttributeList);

    if (!ok) {
        ::ClosePseudoConsole(hpc);
        ::CloseHandle(pty_in_write);
        ::CloseHandle(pty_out_read);
        return 1;
    }

    HANDLE host_stdout = ::GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE host_stdin = ::GetStdHandle(STD_INPUT_HANDLE);

    std::thread out_pump([&] {
        char buf[4096];
        DWORD nread = 0;
        while (::ReadFile(pty_out_read, buf, sizeof(buf), &nread, nullptr) && nread > 0) {
            DWORD written = 0;
            ::WriteFile(host_stdout, buf, nread, &written, nullptr);
        }
        g_alive.store(false);
    });

    // Supports inline resize escape "\x1b]999;cols;rows\x07" without losing trailing input bytes
    std::thread in_pump([&] {
        char buf[4096];
        DWORD nread = 0;
        while (g_alive.load() && ::ReadFile(host_stdin, buf, sizeof(buf), &nread, nullptr) && nread > 0) {
            std::string_view sv(buf, nread);
            while (!sv.empty()) {
                const auto pos = sv.find("\x1b]999;");
                if (pos == std::string_view::npos) {
                    DWORD written = 0;
                    ::WriteFile(pty_in_write, sv.data(), static_cast<DWORD>(sv.size()), &written, nullptr);
                    break;
                }
                if (pos > 0) {
                    DWORD written = 0;
                    ::WriteFile(pty_in_write, sv.data(), static_cast<DWORD>(pos), &written, nullptr);
                    sv.remove_prefix(pos);
                }
                const auto bel = sv.find('\x07');
                if (bel == std::string_view::npos) {
                    break;
                }
                std::string body(sv.substr(6, bel - 6));
                const auto semi = body.find(';');
                if (semi != std::string::npos) {
                    COORD ns{};
                    ns.X = static_cast<SHORT>(std::atoi(body.substr(0, semi).c_str()));
                    ns.Y = static_cast<SHORT>(std::atoi(body.substr(semi + 1).c_str()));
                    if (ns.X >= 20 && ns.Y >= 5) {
                        ::ResizePseudoConsole(hpc, ns);
                    }
                }
                sv.remove_prefix(bel + 1);
            }
        }
    });

    ::WaitForSingleObject(pi.hProcess, INFINITE);
    g_alive.store(false);

    ::ClosePseudoConsole(hpc);
    ::CloseHandle(pty_out_read);

    if (in_pump.joinable()) {
        ::CancelSynchronousIo(in_pump.native_handle());
        ::CloseHandle(host_stdin);
        in_pump.join();
    }
    ::CloseHandle(pty_in_write);
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);

    if (out_pump.joinable()) out_pump.join();
    return 0;
}
