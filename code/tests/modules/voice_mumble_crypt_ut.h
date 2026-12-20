/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "voice/mumble/crypt_state.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace VoiceMumbleCryptTest {
    inline std::string Sequence(size_t length) {
        std::string out(length, '\0');
        for (size_t i = 0; i < length; i++) {
            out[i] = static_cast<char>(i);
        }
        return out;
    }

    inline std::string Hex(const uint8_t *data, size_t length) {
        static const char digits[] = "0123456789ABCDEF";
        std::string out;
        for (size_t i = 0; i < length; i++) {
            out.push_back(digits[data[i] >> 4]);
            out.push_back(digits[data[i] & 0x0F]);
        }
        return out;
    }

    // A server's state and the client state its CryptSetup gives, the way murmurd pairs them.
    inline bool Pair(Framework::Voice::Mumble::CryptState &server, Framework::Voice::Mumble::CryptState &client) {
        return server.GenerateKey() && client.SetKey(server.GetKey(), server.GetDecryptNonce(), server.GetEncryptNonce());
    }

    inline std::vector<uint8_t> Seal(Framework::Voice::Mumble::CryptState &from, const std::string &plain) {
        std::vector<uint8_t> out(plain.size() + Framework::Voice::Mumble::CryptState::kHeaderSize);
        if (!from.Encrypt(reinterpret_cast<const uint8_t *>(plain.data()), plain.size(), out.data())) {
            out.clear();
        }
        return out;
    }

    inline bool Open(Framework::Voice::Mumble::CryptState &to, const std::vector<uint8_t> &packet, std::string *plain = nullptr) {
        if (packet.size() < Framework::Voice::Mumble::CryptState::kHeaderSize) {
            return to.Decrypt(packet.data(), packet.size(), nullptr);
        }
        std::string out(packet.size() - Framework::Voice::Mumble::CryptState::kHeaderSize, '\0');
        const bool ok = to.Decrypt(packet.data(), packet.size(), reinterpret_cast<uint8_t *>(out.data()));
        if (ok && plain != nullptr) {
            *plain = out;
        }
        return ok;
    }
} // namespace VoiceMumbleCryptTest

// OCB2-AES128 as Mumble's CryptStateOCB2 runs it: murmurd and Mumble clients drop every UDP packet
// that is not encrypted exactly this way.
MODULE(voice_mumble_crypt, {
    IT("matches the OCB2 test vectors Mumble checks itself against", {
        // draft-krovetz-ocb-00, key and nonce 00..0f, as in Mumble's TestCrypt.
        const std::string key = VoiceMumbleCryptTest::Sequence(16);
        Framework::Voice::Mumble::CryptState cs;
        EQUALS(cs.SetKey(key, key, key), true);
        const uint8_t *nonce = reinterpret_cast<const uint8_t *>(key.data());

        uint8_t tag[16] = {};
        uint8_t none[1] = {};
        EQUALS(cs.OcbEncrypt(none, none, 0, nonce, tag), true);
        STREQUALS(VoiceMumbleCryptTest::Hex(tag, 16).c_str(), "BF3108130773AD5EC70EC69E7875A7B0");

        const std::string plain = VoiceMumbleCryptTest::Sequence(40);
        uint8_t crypted[40]     = {};
        EQUALS(cs.OcbEncrypt(reinterpret_cast<const uint8_t *>(plain.data()), crypted, 40, nonce, tag), true);
        STREQUALS(VoiceMumbleCryptTest::Hex(crypted, 40).c_str(), "F75D6BC8B4DC8D66B836A2B08B32A6369F1CD3C5228D79FD6C267F5F6AA7B231C7DFB9D59951AE9C");
        STREQUALS(VoiceMumbleCryptTest::Hex(tag, 16).c_str(), "9DB0CDF880F73E3E10D4EB3217766688");

        uint8_t decrypted[40] = {};
        uint8_t check[16]     = {};
        EQUALS(cs.OcbDecrypt(crypted, decrypted, 40, nonce, check), true);
        EQUALS(std::memcmp(decrypted, plain.data(), 40), 0);
        EQUALS(std::memcmp(check, tag, 16), 0);
    });

    IT("round-trips packets of every length a voice frame can take, both ways", {
        Framework::Voice::Mumble::CryptState server;
        Framework::Voice::Mumble::CryptState client;
        EQUALS(VoiceMumbleCryptTest::Pair(server, client), true);

        bool allOk = true;
        for (size_t length = 0; length <= 1020; length += 7) {
            const std::string plain = VoiceMumbleCryptTest::Sequence(length);
            std::string back;
            allOk = allOk && VoiceMumbleCryptTest::Open(server, VoiceMumbleCryptTest::Seal(client, plain), &back) && back == plain;
            allOk = allOk && VoiceMumbleCryptTest::Open(client, VoiceMumbleCryptTest::Seal(server, plain), &back) && back == plain;
        }
        EQUALS(allOk, true);
        EQUALS(server.GetStats().good, static_cast<uint32_t>(146));
        EQUALS(server.GetStats().lost, static_cast<uint32_t>(0));
    });

    IT("keeps decrypting as the nonce carries past its first byte", {
        Framework::Voice::Mumble::CryptState server;
        Framework::Voice::Mumble::CryptState client;
        EQUALS(VoiceMumbleCryptTest::Pair(server, client), true);
        bool allOk = true;
        for (int i = 0; i < 700; i++) {
            allOk = allOk && VoiceMumbleCryptTest::Open(server, VoiceMumbleCryptTest::Seal(client, "frame"));
        }
        EQUALS(allOk, true);
        EQUALS(server.GetStats().good, static_cast<uint32_t>(700));
    });

    IT("rejects a tampered packet and recovers on the next good one", {
        Framework::Voice::Mumble::CryptState server;
        Framework::Voice::Mumble::CryptState client;
        EQUALS(VoiceMumbleCryptTest::Pair(server, client), true);

        const std::vector<uint8_t> packet = VoiceMumbleCryptTest::Seal(client, "hello mumble");
        std::vector<uint8_t> tampered     = packet;
        tampered[6] ^= 0x01;
        EQUALS(VoiceMumbleCryptTest::Open(server, tampered), false);
        std::vector<uint8_t> badTag = packet;
        badTag[2] ^= 0x80;
        EQUALS(VoiceMumbleCryptTest::Open(server, badTag), false);

        std::string back;
        EQUALS(VoiceMumbleCryptTest::Open(server, packet, &back), true);
        STREQUALS(back.c_str(), "hello mumble");
        EQUALS(VoiceMumbleCryptTest::Open(server, VoiceMumbleCryptTest::Seal(client, "next")), true);
    });

    IT("refuses a replayed packet", {
        Framework::Voice::Mumble::CryptState server;
        Framework::Voice::Mumble::CryptState client;
        EQUALS(VoiceMumbleCryptTest::Pair(server, client), true);
        const std::vector<uint8_t> packet = VoiceMumbleCryptTest::Seal(client, "once");
        EQUALS(VoiceMumbleCryptTest::Open(server, packet), true);
        EQUALS(VoiceMumbleCryptTest::Open(server, packet), false);
        EQUALS(server.GetStats().good, static_cast<uint32_t>(1));
    });

    IT("accepts a late packet and counts what went missing", {
        Framework::Voice::Mumble::CryptState server;
        Framework::Voice::Mumble::CryptState client;
        EQUALS(VoiceMumbleCryptTest::Pair(server, client), true);
        const std::vector<uint8_t> first  = VoiceMumbleCryptTest::Seal(client, "one");
        const std::vector<uint8_t> second = VoiceMumbleCryptTest::Seal(client, "two");
        const std::vector<uint8_t> third  = VoiceMumbleCryptTest::Seal(client, "three");
        const std::vector<uint8_t> fourth = VoiceMumbleCryptTest::Seal(client, "four");

        // Second before first: one lost, then found late.
        EQUALS(VoiceMumbleCryptTest::Open(server, second), true);
        EQUALS(server.GetStats().lost, static_cast<uint32_t>(1));
        EQUALS(VoiceMumbleCryptTest::Open(server, first), true);
        EQUALS(server.GetStats().late, static_cast<uint32_t>(1));
        EQUALS(server.GetStats().lost, static_cast<uint32_t>(0));
        // A late packet arriving twice is still a replay.
        EQUALS(VoiceMumbleCryptTest::Open(server, first), false);

        // Third never arrives.
        EQUALS(VoiceMumbleCryptTest::Open(server, fourth), true);
        EQUALS(server.GetStats().good, static_cast<uint32_t>(3));
        EQUALS(server.GetStats().lost, static_cast<uint32_t>(1));
        (void)third;
    });

    IT("refuses packets shorter than the header and states without a key", {
        Framework::Voice::Mumble::CryptState server;
        Framework::Voice::Mumble::CryptState client;
        EQUALS(VoiceMumbleCryptTest::Open(server, std::vector<uint8_t> {1, 2, 3, 4, 5}), false);
        EQUALS(VoiceMumbleCryptTest::Pair(server, client), true);
        EQUALS(VoiceMumbleCryptTest::Open(server, std::vector<uint8_t> {1, 2, 3}), false);
        EQUALS(client.SetKey("short", client.GetEncryptNonce(), client.GetDecryptNonce()), false);
    });

    IT("defeats the XEX* forgery on OCB2 (eprint 2019/311)", {
        const std::string key = VoiceMumbleCryptTest::Sequence(16);
        std::string nonceBytes(16, '\0');
        for (size_t i = 0; i < 16; i++) {
            nonceBytes[i] = static_cast<char>(0x0F - i);
        }
        Framework::Voice::Mumble::CryptState cs;
        EQUALS(cs.SetKey(key, nonceBytes, nonceBytes), true);
        const uint8_t *nonce = reinterpret_cast<const uint8_t *>(nonceBytes.data());

        // The attack encrypts len(128) followed by any block, then forges a one-block message.
        uint8_t source[32] = {};
        source[15]         = 128;
        std::memset(source + 16, 42, 16);
        uint8_t crypted[32] = {};
        uint8_t tag[16]     = {};

        // Asked not to touch the plain text, encrypting refuses.
        EQUALS(cs.OcbEncrypt(source, crypted, 32, nonce, tag, false), false);
        // By default it flips one bit instead, and the forgery no longer verifies.
        EQUALS(cs.OcbEncrypt(source, crypted, 32, nonce, tag), true);

        uint8_t forged[16] = {};
        std::memcpy(forged, crypted, 16);
        forged[15] ^= 128;
        uint8_t forgedTag[16] = {};
        for (size_t i = 0; i < 16; i++) {
            forgedTag[i] = static_cast<uint8_t>(source[16 + i] ^ crypted[16 + i]);
        }
        uint8_t plain[16]    = {};
        uint8_t computed[16] = {};
        const bool decrypted = cs.OcbDecrypt(forged, plain, 16, nonce, computed);
        EQUALS(decrypted && std::memcmp(computed, forgedTag, 16) == 0, false);
    });

    IT("still carries digital silence, one inaudible bit changed", {
        Framework::Voice::Mumble::CryptState server;
        Framework::Voice::Mumble::CryptState client;
        EQUALS(VoiceMumbleCryptTest::Pair(server, client), true);
        const std::string silence(32, '\0');
        std::string back;
        EQUALS(VoiceMumbleCryptTest::Open(server, VoiceMumbleCryptTest::Seal(client, silence), &back), true);
        EQUALS(back.size(), static_cast<size_t>(32));
        EQUALS(static_cast<uint8_t>(back[0]), static_cast<uint8_t>(1));
        EQUALS(back.substr(1), silence.substr(1));
    });
});
