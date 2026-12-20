// SPDX-License-Identifier: GPL-3.0-or-later
// sexton-shellhost.exe: where Sexton Files runs other vendors' shell code.
//
//   sexton-shellhost.exe --pipe \\.\pipe\sexton-shellhost-<32 hex> --client-pid <pid>
//
// Admission follows the elevation broker's rules:
// the pipe's DACL admits only this user, remote clients are rejected, the
// process named by --client-pid must be sexton.exe from this directory, and
// the one client that connects must be that process. Anything else ends the
// helper. The pipe has a single instance, so a second client never connects.

#include "host.h"
#include "protocol.h"

#include <windows.h>

#include <sddl.h>
#include <shellapi.h>

#include <cwchar>
#include <string>

namespace {

using sexton::files::shellhost::Host;
namespace wire = sexton::files::wire;

enum Exit : int {
    kOk = 0,
    kBadArguments = 2,
    kNoClientProcess = 3,
    kWrongLauncher = 4,
    kPipeFailed = 5,
    kNoConnection = 6,
    kWrongClient = 7,
};

constexpr DWORD kConnectTimeoutMs = 30000;
constexpr DWORD kPipeBuffer = 64 * 1024;

std::wstring UserSid()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return {};
    }
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::wstring out;
    if (size > 0) {
        auto* buffer = static_cast<TOKEN_USER*>(LocalAlloc(LPTR, size));
        if (buffer && GetTokenInformation(token, TokenUser, buffer, size, &size)) {
            LPWSTR s = nullptr;
            if (ConvertSidToStringSidW(buffer->User.Sid, &s)) {
                out = s;
                LocalFree(s);
            }
        }
        LocalFree(buffer);
    }
    CloseHandle(token);
    return out;
}

HANDLE CreatePipe(const std::wstring& name)
{
    const std::wstring sid = UserSid();
    if (sid.empty()) {
        return INVALID_HANDLE_VALUE;
    }
    // Protected DACL with one entry: this user, full access. No inheritance
    // from the pipe namespace's defaults, which also admit SYSTEM, the
    // Administrators group and Everyone for reads.
    const std::wstring sddl = L"D:P(A;;GA;;;" + sid + L")";
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) {
        return INVALID_HANDLE_VALUE;
    }
    SECURITY_ATTRIBUTES sa{sizeof(sa), sd, FALSE};
    HANDLE pipe = CreateNamedPipeW(
        name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, kPipeBuffer,
        kPipeBuffer, 0, &sa);
    LocalFree(sd);
    return pipe;
}

// Volume serial plus file index: the same file whatever the path spelling
// (short names, case, a trailing dot).
bool FileIdentity(const std::wstring& path, BY_HANDLE_FILE_INFORMATION& out)
{
    HANDLE h = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    const bool ok = GetFileInformationByHandle(h, &out) != FALSE;
    CloseHandle(h);
    return ok;
}

bool SameFile(const std::wstring& a, const std::wstring& b)
{
    BY_HANDLE_FILE_INFORMATION fa{};
    BY_HANDLE_FILE_INFORMATION fb{};
    return FileIdentity(a, fa) && FileIdentity(b, fb) && fa.dwVolumeSerialNumber == fb.dwVolumeSerialNumber
        && fa.nFileIndexHigh == fb.nFileIndexHigh && fa.nFileIndexLow == fb.nFileIndexLow;
}

std::wstring ProcessImage(HANDLE process)
{
    wchar_t buffer[MAX_PATH * 4] = {};
    DWORD size = static_cast<DWORD>(std::size(buffer));
    if (!QueryFullProcessImageNameW(process, 0, buffer, &size)) {
        return {};
    }
    return std::wstring(buffer, size);
}

std::wstring OwnDirectory()
{
    wchar_t buffer[MAX_PATH * 4] = {};
    const DWORD n = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    if (n == 0 || n >= std::size(buffer)) {
        return {};
    }
    std::wstring path(buffer, n);
    const auto slash = path.find_last_of(L'\\');
    return slash == std::wstring::npos ? std::wstring{} : path.substr(0, slash);
}

bool Connect(HANDLE pipe, HANDLE client_process)
{
    OVERLAPPED ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ov.hEvent) {
        return false;
    }
    bool ok = false;
    if (ConnectNamedPipe(pipe, &ov)) {
        ok = true;
    } else {
        const DWORD err = GetLastError();
        if (err == ERROR_PIPE_CONNECTED) {
            ok = true;
        } else if (err == ERROR_IO_PENDING) {
            HANDLE waits[2] = {ov.hEvent, client_process};
            if (WaitForMultipleObjects(2, waits, FALSE, kConnectTimeoutMs) == WAIT_OBJECT_0) {
                DWORD ignored = 0;
                ok = GetOverlappedResult(pipe, &ov, &ignored, FALSE) != FALSE;
            } else {
                CancelIoEx(pipe, &ov);
                DWORD ignored = 0;
                GetOverlappedResult(pipe, &ov, &ignored, TRUE);
            }
        }
    }
    CloseHandle(ov.hEvent);
    return ok;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    // A crashing extension should end this process quietly for the client to
    // restart, not park a fault dialog on the desktop; and a slow floppy or
    // disconnected drive must never raise an "insert disk" box.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    HeapSetInformation(nullptr, HeapEnableTerminationOnCorruption, nullptr, 0);
    // No DLLs from the current directory, which is wherever the user was.
    SetDllDirectoryW(L"");

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) {
        return kBadArguments;
    }
    std::wstring pipe_name;
    DWORD client_pid = 0;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (std::wcscmp(argv[i], L"--pipe") == 0) {
            pipe_name = argv[i + 1];
        } else if (std::wcscmp(argv[i], L"--client-pid") == 0) {
            wchar_t* end = nullptr;
            const unsigned long v = std::wcstoul(argv[i + 1], &end, 10);
            client_pid = (end && *end == 0) ? static_cast<DWORD>(v) : 0;
        }
    }
    LocalFree(argv);
    if (!wire::IsValidPipeName(pipe_name) || client_pid == 0 || client_pid == GetCurrentProcessId()) {
        return kBadArguments;
    }

    // Held open for the whole session: while this handle exists the pid
    // cannot be reused, so the pid check after connecting names the same
    // process whose image was checked here.
    HANDLE client = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, client_pid);
    if (!client) {
        return kNoClientProcess;
    }
    const std::wstring dir = OwnDirectory();
    const std::wstring image = ProcessImage(client);
    if (dir.empty() || image.empty() || !SameFile(image, dir + L"\\sexton.exe")) {
        CloseHandle(client);
        return kWrongLauncher;
    }

    HANDLE pipe = CreatePipe(pipe_name);
    if (pipe == INVALID_HANDLE_VALUE) {
        CloseHandle(client);
        return kPipeFailed;
    }
    if (!Connect(pipe, client)) {
        CloseHandle(pipe);
        CloseHandle(client);
        return kNoConnection;
    }
    ULONG connected_pid = 0;
    ULONG client_session = 0;
    DWORD own_session = 0;
    if (!GetNamedPipeClientProcessId(pipe, &connected_pid) || connected_pid != client_pid
        || !GetNamedPipeClientSessionId(pipe, &client_session)
        || !ProcessIdToSessionId(GetCurrentProcessId(), &own_session) || client_session != own_session) {
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
        CloseHandle(client);
        return kWrongClient;
    }

    int code = kOk;
    {
        Host host(pipe, client);
        code = host.run();
    }
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
    CloseHandle(client);
    return code;
}
