/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "utils/string_utils.h"

#include <string>

MODULE(string_utils, {
    IT("Utf8ToWide passes ASCII through unchanged", {
        const std::wstring out = Framework::Utils::StringUtils::Utf8ToWide("Police Station");
        UEQUALS(out.size(), 14u);
        UEQUALS(static_cast<unsigned>(out[0]), 'P');
        UEQUALS(static_cast<unsigned>(out[13]), 'n');
    });

    IT("Utf8ToWide decodes a two-byte sequence to one code unit", {
        // "ní" - U+00ED arrives as C3 AD and must not become two characters.
        const std::wstring out = Framework::Utils::StringUtils::Utf8ToWide("n\xC3\xAD");
        UEQUALS(out.size(), 2u);
        UEQUALS(static_cast<unsigned>(out[0]), 'n');
        UEQUALS(static_cast<unsigned>(out[1]), 0x00EDu);
    });

    IT("Utf8ToWide decodes Cyrillic", {
        // "Привет"
        const std::wstring out = Framework::Utils::StringUtils::Utf8ToWide("\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82");
        UEQUALS(out.size(), 6u);
        UEQUALS(static_cast<unsigned>(out[0]), 0x041Fu);
        UEQUALS(static_cast<unsigned>(out[5]), 0x0442u);
    });

    IT("Utf8ToWide decodes a three-byte sequence", {
        // "日本"
        const std::wstring out = Framework::Utils::StringUtils::Utf8ToWide("\xE6\x97\xA5\xE6\x9C\xAC");
        UEQUALS(out.size(), 2u);
        UEQUALS(static_cast<unsigned>(out[0]), 0x65E5u);
        UEQUALS(static_cast<unsigned>(out[1]), 0x672Cu);
    });

    IT("Utf8ToWide handles a four-byte sequence", {
        // U+1F600, a surrogate pair where wchar_t is 16-bit.
        const std::wstring out = Framework::Utils::StringUtils::Utf8ToWide("\xF0\x9F\x98\x80");
        if (sizeof(wchar_t) >= 4) {
            UEQUALS(out.size(), 1u);
            UEQUALS(static_cast<unsigned>(out[0]), 0x1F600u);
        }
        else {
            UEQUALS(out.size(), 2u);
            UEQUALS(static_cast<unsigned>(out[0]), 0xD83Du);
            UEQUALS(static_cast<unsigned>(out[1]), 0xDE00u);
        }
    });

    IT("Utf8ToWide drops invalid and truncated sequences", {
        UEQUALS(Framework::Utils::StringUtils::Utf8ToWide("").size(), 0u);
        // Lone continuation byte.
        UEQUALS(Framework::Utils::StringUtils::Utf8ToWide("\x80").size(), 0u);
        // Lead byte announcing more bytes than remain.
        UEQUALS(Framework::Utils::StringUtils::Utf8ToWide("a\xE6\x97").size(), 1u);
        // Continuation byte missing its high bits.
        UEQUALS(Framework::Utils::StringUtils::Utf8ToWide("\xC3\x41").size(), 0u);
    });

    IT("Utf8ToWide drops overlong encodings and surrogate code points", {
        for (const char *bytes : {"\xC0\x80", "\xE0\x80\xAF", "\xF0\x80\x80\xAF", "\xED\xA0\x80", "\xED\xBF\xBF"}) {
            UEQUALS(Framework::Utils::StringUtils::Utf8ToWide(bytes).size(), 0u);
        }
        const char *valid = "\xC2\x80\xE0\xA0\x80\xED\x9F\xBF\xEE\x80\x80\xF0\x90\x80\x80";
        STREQUALS(Framework::Utils::StringUtils::WideToUtf8(Framework::Utils::StringUtils::Utf8ToWide(valid)).c_str(), valid);
    });

    IT("WideToUtf8 encodes what Utf8ToWide decodes", {
        // A Hungarian download folder, Cyrillic, CJK and an emoji (a surrogate pair where wchar_t is 16-bit).
        for (const char *utf8 : {"E:/Let\xC3\xB6lt\xC3\xA9s/Fortnite", "\xD0\x9F\xD1\x80\xD0\xB8", "\xE6\x97\xA5\xE6\x9C\xAC", "\xF0\x9F\x98\x80"}) {
            STREQUALS(Framework::Utils::StringUtils::WideToUtf8(Framework::Utils::StringUtils::Utf8ToWide(utf8)).c_str(), utf8);
        }
        STREQUALS(Framework::Utils::StringUtils::WideToUtf8(L"C:/Games").c_str(), "C:/Games");
    });

    IT("WideToUtf8 drops a lone surrogate", {
        const std::wstring lone = {L'a', static_cast<wchar_t>(0xD800), L'b'};
        STREQUALS(Framework::Utils::StringUtils::WideToUtf8(lone).c_str(), "ab");
    });

    IT("NormalToWide stays a byte widen, so UTF-8 callers must not use it", {
        const std::wstring out = Framework::Utils::StringUtils::NormalToWide("n\xC3\xAD");
        UEQUALS(out.size(), 3u);
    });

    IT("TruncateUtf8 cuts to the cap without splitting a character", {
        std::string ascii = "abcdef";
        Framework::Utils::StringUtils::TruncateUtf8(ascii, 4);
        STREQUALS(ascii.c_str(), "abcd");

        std::string fits = "n\xC3\xAD";
        Framework::Utils::StringUtils::TruncateUtf8(fits, 3);
        STREQUALS(fits.c_str(), "n\xC3\xAD");

        // A cap inside the two-byte "\xC3\xAD" backs off to before it.
        std::string split = "n\xC3\xAD";
        Framework::Utils::StringUtils::TruncateUtf8(split, 2);
        STREQUALS(split.c_str(), "n");
    });
});
