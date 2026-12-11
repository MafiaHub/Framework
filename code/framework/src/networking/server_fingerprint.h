/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <utils/crypto.h>

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>

namespace Framework::Networking {
    inline constexpr size_t kServerFingerprintLength = 32;

    /**
     * A public name for a server, derived from its masterlist push token: the first 32 hex
     * characters of SHA-256("mafiahub-server-fingerprint" \0 token). MafiaHub Services holds the
     * token and can compute the same value, so anything carrying the fingerprint -- a crash report
     * above all -- can be attributed to the server without the token leaving the machine. Empty
     * for a server that has no token.
     *
     * It names a server, it does not prove one: the server hands it to every client that joins.
     */
    inline std::string ServerFingerprint(const std::string &pushToken) {
        if (pushToken.empty()) {
            return {};
        }
        return Utils::Crypto::Sha256Hex(std::string("mafiahub-server-fingerprint") + '\0' + pushToken).substr(0, kServerFingerprintLength);
    }

    /** Whether a value received from a server has the shape ServerFingerprint produces. */
    inline bool IsServerFingerprint(std::string_view value) {
        return value.size() == kServerFingerprintLength && std::all_of(value.begin(), value.end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        });
    }
} // namespace Framework::Networking
