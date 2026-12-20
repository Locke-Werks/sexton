// SPDX-License-Identifier: GPL-3.0-or-later
// The installed service must answer an unelevated caller. The app runs
// unelevated; tests usually run from an elevated shell, which hid a client
// check that only an administrator could pass. This drops Administrators to
// deny-only and strips privileges, then talks to the live service.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdio>

#include "sexton/index_client.h"

using namespace sexton::index;

int main() {
    if (!WaitNamedPipeW(kPipeName, 2000) && GetLastError() == ERROR_FILE_NOT_FOUND) {
        std::printf("SKIP: sexton index service not running\n");
        return 0;
    }
    HANDLE self = nullptr, limited = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY, &self)) return 2;
    BYTE adminSid[SECURITY_MAX_SID_SIZE];
    DWORD n = sizeof adminSid;
    CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, adminSid, &n);
    SID_AND_ATTRIBUTES deny{adminSid, 0};
    if (!CreateRestrictedToken(self, DISABLE_MAX_PRIVILEGE, 1, &deny, 0, nullptr, 0, nullptr, &limited)) return 2;
    HANDLE imp = nullptr;
    if (!DuplicateToken(limited, SecurityImpersonation, &imp) || !SetThreadToken(nullptr, imp)) return 2;

    int failures = 0;
    const ClientMode modes[] = {ClientMode::name, ClientMode::regex, ClientMode::meaning};
    for (ClientMode m : modes) {
        IndexClient c;
        bool ok = c.connect(2000);
        std::optional<SearchReply> r;
        if (ok) r = c.search(L"a", m, 10);
        std::printf("mode %d: connect=%d reply=%d error=\"%ls\"\n", int(m), ok, r.has_value(),
                    r ? r->error.c_str() : L"");
        if (!ok || !r) ++failures;
    }
    SetThreadToken(nullptr, nullptr);
    std::printf(failures ? "FAIL\n" : "PASS\n");
    return failures ? 1 : 0;
}
