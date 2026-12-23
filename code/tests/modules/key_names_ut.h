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

#include <string>
#include <tuple>

// A directive inside MODULE's argument is undefined behaviour (MSVC rejects it), so the
// Windows-only case is chosen out here.
#ifdef _WIN32
#include "input/physical_keys.h"

#define KEY_NAMES_LABEL(windows, fallback) windows

#define KEY_NAMES_DIRECTINPUT_TESTS                                                                \
    IT("gives f13 to f24 their DirectInput codes", {                                               \
        UEQUALS(Framework::Input::PhysicalKeys::ToDirectInputCode(FW_KEY_F13), 0x64U);                                             \
        UEQUALS(Framework::Input::PhysicalKeys::ToDirectInputCode(FW_KEY_F14), 0x65U);                                             \
        UEQUALS(Framework::Input::PhysicalKeys::ToDirectInputCode(FW_KEY_F15), 0x66U);                                             \
        UEQUALS(Framework::Input::PhysicalKeys::ToDirectInputCode(FW_KEY_F16), 0x67U);                                             \
        UEQUALS(Framework::Input::PhysicalKeys::ToDirectInputCode(FW_KEY_F17), 0x68U);                                             \
        UEQUALS(Framework::Input::PhysicalKeys::ToDirectInputCode(FW_KEY_F18), 0x69U);                                             \
        UEQUALS(Framework::Input::PhysicalKeys::ToDirectInputCode(FW_KEY_F19), 0x6AU);                                             \
        UEQUALS(Framework::Input::PhysicalKeys::ToDirectInputCode(FW_KEY_F20), 0x6BU);                                             \
        UEQUALS(Framework::Input::PhysicalKeys::ToDirectInputCode(FW_KEY_F21), 0x6CU);                                             \
        UEQUALS(Framework::Input::PhysicalKeys::ToDirectInputCode(FW_KEY_F22), 0x6DU);                                             \
        UEQUALS(Framework::Input::PhysicalKeys::ToDirectInputCode(FW_KEY_F23), 0x6EU);                                             \
        UEQUALS(Framework::Input::PhysicalKeys::ToDirectInputCode(FW_KEY_F24), 0x76U);                                             \
    });
#else
#define KEY_NAMES_LABEL(windows, fallback) fallback
#define KEY_NAMES_DIRECTINPUT_TESTS
#endif

MODULE(key_names, {
    IT("names every function key from f1 to f24, both ways", {
        for (int i = 1; i <= 24; ++i) {
            const std::string name = "f" + std::to_string(i);
            UEQUALS(Framework::Utils::KeyNames::ToVirtualKey(name), FW_KEY_F1 + (i - 1));
            UEQUALS(Framework::Utils::KeyNames::FromVirtualKey(FW_KEY_F1 + (i - 1)), name);
        }
        UEQUALS(Framework::Utils::KeyNames::ToVirtualKey("F24"), FW_KEY_F24);
        UEQUALS(Framework::Utils::KeyNames::ToVirtualKey("f25"), -1);
    });

    KEY_NAMES_DIRECTINPUT_TESTS

    IT("names the punctuation keys, the character itself working too", {
        const std::tuple<const char *, const char *, int> keys[] = {
            {"minus", "-", FW_KEY_OEM_MINUS},
            {"equals", "=", FW_KEY_OEM_PLUS},
            {"leftbracket", "[", FW_KEY_OEM_4},
            {"rightbracket", "]", FW_KEY_OEM_6},
            {"backslash", "\\", FW_KEY_OEM_5},
            {"semicolon", ";", FW_KEY_OEM_1},
            {"quote", "'", FW_KEY_OEM_7},
            {"backquote", "`", FW_KEY_OEM_3},
            {"comma", ",", FW_KEY_OEM_COMMA},
            {"period", ".", FW_KEY_OEM_PERIOD},
            {"slash", "/", FW_KEY_OEM_2},
            {"intlbackslash", "intlbackslash", FW_KEY_OEM_102}, // no character of its own
        };
        for (const auto &[name, character, key] : keys) {
            UEQUALS(Framework::Utils::KeyNames::ToVirtualKey(name), key);
            UEQUALS(Framework::Utils::KeyNames::ToVirtualKey(character), key);
            UEQUALS(Framework::Utils::KeyNames::FromVirtualKey(key), std::string(name));
        }
    });

    IT("names and labels the numpad symbol keys", {
        const std::tuple<const char *, const char *, int> keys[] = {
            {"numpadadd", KEY_NAMES_LABEL("Numpad +", "NUMPADADD"), FW_KEY_ADD},
            {"numpadsubtract", KEY_NAMES_LABEL("Numpad -", "NUMPADSUBTRACT"), FW_KEY_SUBTRACT},
            {"numpadmultiply", KEY_NAMES_LABEL("Numpad *", "NUMPADMULTIPLY"), FW_KEY_MULTIPLY},
            {"numpaddivide", KEY_NAMES_LABEL("Numpad /", "NUMPADDIVIDE"), FW_KEY_DIVIDE},
            {"numpaddecimal", KEY_NAMES_LABEL("Numpad .", "NUMPADDECIMAL"), FW_KEY_DECIMAL},
        };
        for (const auto &[name, label, key] : keys) {
            UEQUALS(Framework::Utils::KeyNames::ToVirtualKey(name), key);
            UEQUALS(Framework::Utils::KeyNames::FromVirtualKey(key), std::string(name));
            UEQUALS(Framework::Utils::KeyNames::GetLabel(key), std::string(label));
        }
    });

    IT("names the side mouse buttons", {
        UEQUALS(Framework::Utils::KeyNames::ToVirtualKey("mouse4"), FW_KEY_XBUTTON1);
        UEQUALS(Framework::Utils::KeyNames::ToVirtualKey("mouse5"), FW_KEY_XBUTTON2);
    });
});

#undef KEY_NAMES_LABEL
#undef KEY_NAMES_DIRECTINPUT_TESTS
