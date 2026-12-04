/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "resource_path.h"

#include <utils/streamed_assets/transfer.h>

#include <string_view>

#include <utility>

namespace Framework::GUI::Resources {
    namespace {
        constexpr const char *kIndexDocument = "index.html";

        int HexValue(char c) {
            if (c >= '0' && c <= '9') {
                return c - '0';
            }
            if (c >= 'a' && c <= 'f') {
                return c - 'a' + 10;
            }
            if (c >= 'A' && c <= 'F') {
                return c - 'A' + 10;
            }
            return -1;
        }

        // Written out rather than delegated so the rule cannot drift with a
        // library's unescape flags: an escape producing a separator or a NUL is
        // refused, never passed through. %2F and %5C exist only to smuggle a
        // separator past the segment split, and %00 only to truncate the name a
        // syscall finally sees.
        bool PercentDecode(const std::string &input, std::string &output) {
            output.clear();
            output.reserve(input.size());

            for (std::size_t index = 0; index < input.size(); ++index) {
                if (input[index] != '%') {
                    output += input[index];
                    continue;
                }

                if (index + 2 >= input.size()) {
                    return false;
                }
                const int high = HexValue(input[index + 1]);
                const int low  = HexValue(input[index + 2]);
                if (high < 0 || low < 0) {
                    return false;
                }

                const char decoded = static_cast<char>((high << 4) | low);
                if (decoded == '/' || decoded == '\\' || decoded == '\0') {
                    return false;
                }

                output += decoded;
                index += 2;
            }
            return true;
        }

        // A backslash is a separator on Windows and a colon opens a drive or an
        // NTFS alternate stream, so a segment means something different to the
        // filesystem than it does to the URL.
        bool IsUnsafeSegment(const std::string &segment) {
            if (segment == "." || segment == "..") {
                return true;
            }
            return segment.find_first_of("\\:") != std::string::npos || segment.contains('\0');
        }
    } // namespace

    bool NormalizeResourcePath(const std::string &urlPath, std::string &normalized) {
        const std::string trimmed = urlPath.substr(0, urlPath.find_first_of("?#"));
        if (trimmed.empty() || trimmed.front() != '/') {
            return false;
        }

        std::string path;
        if (!PercentDecode(trimmed, path)) {
            return false;
        }

        const bool wantsIndex = !path.empty() && path.back() == '/';

        std::string result;
        std::size_t cursor = 1;
        while (cursor <= path.size()) {
            const std::size_t next    = path.find('/', cursor);
            const std::string segment = path.substr(cursor, next == std::string::npos ? std::string::npos : next - cursor);

            if (!segment.empty()) {
                if (IsUnsafeSegment(segment)) {
                    return false;
                }
                if (!result.empty()) {
                    result += '/';
                }
                result += segment;
            }

            if (next == std::string::npos) {
                break;
            }
            cursor = next + 1;
        }

        if (result.empty()) {
            result = kIndexDocument;
        }
        else if (wantsIndex) {
            result += '/';
            result += kIndexDocument;
        }

        normalized = std::move(result);
        return true;
    }
    namespace {
        // |scheme| in lowercase, with its separator: "https://", "data:".
        bool HasScheme(const std::string &url, std::string_view scheme) {
            if (url.size() < scheme.size()) {
                return false;
            }
            for (std::size_t index = 0; index < scheme.size(); ++index) {
                const char c = url[index];
                if ((c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c) != scheme[index]) {
                    return false;
                }
            }
            return true;
        }

        // What follows a scheme of |schemeLength| characters, up to the path, query or fragment.
        std::string_view AuthorityAfter(const std::string &url, std::size_t schemeLength) {
            const std::string_view rest = std::string_view(url).substr(schemeLength);
            return rest.substr(0, rest.find_first_of("/?#"));
        }

        // kResourceScheme, spelled out: scheme.h is CEF's and this file stays free of it.
        constexpr std::string_view kOwnScheme = "fw://";
    } // namespace

    bool IsScriptViewUrlAllowed(const std::string &url) {
        if (HasScheme(url, kOwnScheme)) {
            return !AuthorityAfter(url, kOwnScheme.size()).empty();
        }
        if (HasScheme(url, "https://")) {
            return Utils::StreamedAssets::IsPublicAuthority(AuthorityAfter(url, 8), {});
        }
        return false;
    }

    bool IsScriptViewRequestAllowed(const std::string &url) {
        if (HasScheme(url, kOwnScheme)) {
            return !AuthorityAfter(url, kOwnScheme.size()).empty();
        }
        for (const std::string_view scheme : {std::string_view("https://"), std::string_view("http://"), std::string_view("wss://"), std::string_view("ws://")}) {
            if (HasScheme(url, scheme)) {
                return Utils::StreamedAssets::IsPublicAuthority(AuthorityAfter(url, scheme.size()), {});
            }
        }
        // No host to reach.
        return HasScheme(url, "data:") || HasScheme(url, "blob:") || HasScheme(url, "about:");
    }
} // namespace Framework::GUI::Resources
