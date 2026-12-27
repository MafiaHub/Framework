/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#ifdef _WIN32
#include <Windows.h>
#endif

namespace Framework::Utils {
    // Wine's ntdll exports wine_get_version; Windows' does not. Checked once per process.
    inline bool IsRunningUnderWine() {
#ifdef _WIN32
        static const bool underWine = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") != nullptr;
        return underWine;
#else
        return false;
#endif
    }
} // namespace Framework::Utils
