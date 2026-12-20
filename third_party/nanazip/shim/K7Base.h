// SPDX-License-Identifier: GPL-3.0-or-later
// Stand-in for NanaZip's K7Base platform DLL. The 7-Zip core only asks it
// whether a codec is allowed by group policy; Sexton has no such policy, so
// every codec is allowed and the core builds without K7Base or Mile.Mobility.
#pragma once
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif
static __inline BOOL K7BaseGetAllowedCodecPolicy(const char *Name)
{
    (void)Name;
    return TRUE;
}
#ifdef __cplusplus
}
#endif
