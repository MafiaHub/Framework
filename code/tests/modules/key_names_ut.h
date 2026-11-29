/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "input/input_keymap.h"
#include "input/physical_keys.h"
#include "utils/key_names.h"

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

    IT("gives f13 to f24 their physical scan codes", {
        UEQUALS(Framework::Input::PhysicalKeys::ToScanCode(FW_KEY_F13), 0x64U);
        UEQUALS(Framework::Input::PhysicalKeys::ToScanCode(FW_KEY_F16), 0x67U);
        UEQUALS(Framework::Input::PhysicalKeys::ToScanCode(FW_KEY_F23), 0x6EU);
        UEQUALS(Framework::Input::PhysicalKeys::ToScanCode(FW_KEY_F24), 0x76U);
    });

    IT("names the side mouse buttons", {
        UEQUALS(KeyNames::ToVirtualKey("mouse4"), FW_KEY_XBUTTON1);
        UEQUALS(KeyNames::ToVirtualKey("mouse5"), FW_KEY_XBUTTON2);
    });
});
