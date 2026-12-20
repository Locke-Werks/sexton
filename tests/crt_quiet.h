// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Included by every test binary. A debug CRT assertion, abort() or a crash
// must fail the test on stderr, never park a modal dialog on the desktop and
// block an unattended run. Runs from a static initializer, before main.

#include <windows.h>

#include <crtdbg.h>
#include <cstdlib>

namespace sexton_test {

inline const bool kCrtQuiet = [] {
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE | _CRTDBG_MODE_DEBUG);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE | _CRTDBG_MODE_DEBUG);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    return true;
}();

}  // namespace sexton_test
