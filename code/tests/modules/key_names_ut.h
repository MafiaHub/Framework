/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "input/input_keymap.h"
#include "utils/key_names.h"

// A directive inside MODULE's argument is undefined behaviour (MSVC rejects it), so the
// Windows-only case is chosen out here.
#ifdef _WIN32
#include "input/physical_keys.h"

#define KEY_NAMES_DIRECTINPUT_TESTS                                                                \
    IT("gives f13 to f24 their DirectInput codes", {                                               \
        using Framework::Input::PhysicalKeys::ToDirectInputCode;                                   \
        UEQUALS(ToDirectInputCode(FW_KEY_F13), 0x64U);                                             \
        UEQUALS(ToDirectInputCode(FW_KEY_F14), 0x65U);                                             \
        UEQUALS(ToDirectInputCode(FW_KEY_F15), 0x66U);                                             \
        UEQUALS(ToDirectInputCode(FW_KEY_F16), 0x67U);                                             \
        UEQUALS(ToDirectInputCode(FW_KEY_F17), 0x68U);                                             \
        UEQUALS(ToDirectInputCode(FW_KEY_F18), 0x69U);                                             \
        UEQUALS(ToDirectInputCode(FW_KEY_F19), 0x6AU);                                             \
        UEQUALS(ToDirectInputCode(FW_KEY_F20), 0x6BU);                                             \
        UEQUALS(ToDirectInputCode(FW_KEY_F21), 0x6CU);                                             \
        UEQUALS(ToDirectInputCode(FW_KEY_F22), 0x6DU);                                             \
        UEQUALS(ToDirectInputCode(FW_KEY_F23), 0x6EU);                                             \
        UEQUALS(ToDirectInputCode(FW_KEY_F24), 0x76U);                                             \
    });
#else
#define KEY_NAMES_DIRECTINPUT_TESTS
#endif

MODULE(key_names, {
    using namespace Framework::Utils;

    IT("names every function key from f1 to f24, both ways", {
        for (int i = 1; i <= 24; ++i) {
            const std::string name = "f" + std::to_string(i);
            UEQUALS(KeyNames::ToVirtualKey(name), FW_KEY_F1 + (i - 1));
            UEQUALS(KeyNames::FromVirtualKey(FW_KEY_F1 + (i - 1)), name);
        }
        UEQUALS(KeyNames::ToVirtualKey("F24"), FW_KEY_F24);
        UEQUALS(KeyNames::ToVirtualKey("f25"), -1);
    });

    KEY_NAMES_DIRECTINPUT_TESTS

    IT("names the side mouse buttons", {
        UEQUALS(KeyNames::ToVirtualKey("mouse4"), FW_KEY_XBUTTON1);
        UEQUALS(KeyNames::ToVirtualKey("mouse5"), FW_KEY_XBUTTON2);
    });
});

#undef KEY_NAMES_DIRECTINPUT_TESTS
