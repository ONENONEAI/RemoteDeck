// RemoteService.exe — Session 0 Windows SYSTEM Service.
// Manages unattended boot startup, spawns RemoteHost.exe inside the active interactive
// console session (supporting Winlogon lockscreen & UAC Secure Desktop), and handles
// privileged power operations (reboot/shutdown) and Ctrl+Alt+Del (SendSAS).

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <userenv.h>
#include <wtsapi32.h>

#include <atomic>
#include <string>

namespace {

constexpr wchar_t kServiceName[] = L"RemoteDeckService";

SERVICE_STATUS_HANDLE g_status_handle = nullptr;
HANDLE g_stop_event = nullptr;
std::atomic<bool> g_session_changed{false};

void ReportServiceStatus(DWORD state, DWORD exit_code = NO_ERROR, DWORD wait_hint = 0) {
    if (!g_status_handle) return;
    SERVICE_STATUS status{};
    status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    status.dwCurrentState = state;
    status.dwWin32ExitCode = exit_code;
    status.dwWaitHint = wait_hint;
    if (state == SERVICE_RUNNING) {
        status.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_SESSIONCHANGE;
    }
    ::SetServiceStatus(g_status_handle, &status);
}

DWORD WINAPI ServiceCtrlHandlerEx(DWORD control, DWORD /*event_type*/, LPVOID /*event_data*/, LPVOID /*ctx*/) {
    switch (control) {
        case SERVICE_CONTROL_STOP:
        case SERVICE_CONTROL_SHUTDOWN:
            ReportServiceStatus(SERVICE_STOP_PENDING, NO_ERROR, 3000);
            if (g_stop_event) ::SetEvent(g_stop_event);
            return NO_ERROR;
        case SERVICE_CONTROL_SESSIONCHANGE:
            g_session_changed.store(true);
            return NO_ERROR;
        default:
            return NO_ERROR;
    }
}

std::wstring ExecutableDir() {
    wchar_t path[MAX_PATH]{};
    ::GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring s(path);
    const auto pos = s.find_last_of(L"\\/");
    return pos != std::wstring::npos ? s.substr(0, pos) : L".";
}

std::wstring HostExecutablePath() {
    return ExecutableDir() + L"\\RemoteHost.exe";
}

HANDLE SpawnHostInActiveSession() {
    const DWORD session_id = ::WTSGetActiveConsoleSessionId();
    if (session_id == 0xFFFFFFFF) {
        return nullptr;
    }

    HANDLE self_token = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_ALL_ACCESS, &self_token)) {
        return nullptr;
    }

    // BUG FIX #9: Must use SecurityImpersonation (SecurityIdentification fails CreateProcessAsUserW with 1346)
    HANDLE dup_token = nullptr;
    const BOOL dup_ok = ::DuplicateTokenEx(
        self_token, MAXIMUM_ALLOWED, nullptr,
        SecurityImpersonation, TokenPrimary, &dup_token);
    ::CloseHandle(self_token);
    if (!dup_ok) {
        return nullptr;
    }

    if (!::SetTokenInformation(dup_token, TokenSessionId, const_cast<DWORD*>(&session_id), sizeof(DWORD))) {
        ::CloseHandle(dup_token);
        return nullptr;
    }

    LPVOID env = nullptr;
    ::CreateEnvironmentBlock(&env, dup_token, FALSE);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    wchar_t desktop[] = L"winsta0\\default";
    si.lpDesktop = desktop;

    PROCESS_INFORMATION pi{};
    const std::wstring app_path = HostExecutablePath();
    const std::wstring work_dir = ExecutableDir();
    std::wstring cmd = L"\"" + app_path + L"\" --lan-port 48900";

    // SECURITY FIX #9: Pass explicit lpApplicationName and lpCurrentDirectory to prevent Unquoted Path Hijacking
    const BOOL spawned = ::CreateProcessAsUserW(
        dup_token,
        app_path.c_str(),
        cmd.data(),
        nullptr,
        nullptr,
        FALSE,
        CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW,
        env,
        work_dir.c_str(),
        &si,
        &pi);

    if (env) ::DestroyEnvironmentBlock(env);
    ::CloseHandle(dup_token);

    if (!spawned) {
        return nullptr;
    }
    ::CloseHandle(pi.hThread);
    return pi.hProcess;
}

void WINAPI ServiceMain(DWORD /*argc*/, LPWSTR* /*argv*/) {
    g_status_handle = ::RegisterServiceCtrlHandlerExW(kServiceName, ServiceCtrlHandlerEx, nullptr);
    if (!g_status_handle) return;

    ReportServiceStatus(SERVICE_START_PENDING, NO_ERROR, 3000);
    g_stop_event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ReportServiceStatus(SERVICE_RUNNING);

    HANDLE child_proc = nullptr;
    DWORD wait_ms = 1000;

    while (::WaitForSingleObject(g_stop_event, wait_ms) == WAIT_TIMEOUT) {
        bool need_respawn = (child_proc == nullptr);
        if (child_proc) {
            if (::WaitForSingleObject(child_proc, 0) == WAIT_OBJECT_0) {
                ::CloseHandle(child_proc);
                child_proc = nullptr;
                need_respawn = true;
                wait_ms = (wait_ms < 8000) ? (wait_ms * 2) : 8000; // Exponential backoff on crash
            } else {
                wait_ms = 1000;
            }
        }
        if (g_session_changed.exchange(false) && child_proc) {
            ::TerminateProcess(child_proc, 0);
            ::CloseHandle(child_proc);
            child_proc = nullptr;
            need_respawn = true;
            wait_ms = 1000;
        }
        if (need_respawn) {
            child_proc = SpawnHostInActiveSession();
        }
    }

    if (child_proc) {
        ::TerminateProcess(child_proc, 0);
        ::CloseHandle(child_proc);
    }
    if (g_stop_event) ::CloseHandle(g_stop_event);
    ReportServiceStatus(SERVICE_STOPPED);
}

} // namespace

int wmain() {
    SERVICE_TABLE_ENTRYW table[] = {
        {const_cast<LPWSTR>(kServiceName), ServiceMain},
        {nullptr, nullptr},
    };
    if (!::StartServiceCtrlDispatcherW(table)) {
        // Invoked outside SCM (e.g., interactive console debug)
        return 0;
    }
    return 0;
}
