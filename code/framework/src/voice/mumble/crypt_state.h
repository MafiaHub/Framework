/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace Framework::Voice::Mumble {
    // Mumble's UDP encryption: OCB2-AES128 with a 24-bit tag and a 16-byte nonce both ends count up,
    // the low byte of which travels with each packet so the receiver can place it among a window of
    // late and lost ones. It matches Mumble's CryptStateOCB2, including the counter-measures against
    // the 2019 OCB2 attacks (https://eprint.iacr.org/2019/311, section 9), since murmurd and every
    // Mumble client expect exactly those bytes; see crypt_state.cpp for its notice.
    //
    // Not thread-safe: one per connection, used where its packets are handled.
    class CryptState final {
      public:
        static constexpr size_t kKeySize   = 16;
        static constexpr size_t kBlockSize = 16;
        // The nonce's low byte and three bytes of tag, ahead of every encrypted packet.
        static constexpr size_t kHeaderSize = 4;

        using Block = std::array<uint8_t, kBlockSize>;

        struct Stats {
            uint32_t good   = 0;
            uint32_t late   = 0;
            uint32_t lost   = 0;
            uint32_t resync = 0;
        };

        CryptState();
        ~CryptState();

        CryptState(const CryptState &)            = delete;
        CryptState &operator=(const CryptState &) = delete;

        // A fresh random key and nonces: what a server hands each client in CryptSetup.
        bool GenerateKey();

        // From a CryptSetup: the key, then this end's encrypt and decrypt nonces. A client's encrypt
        // nonce is the message's client_nonce, a server's its server_nonce. False on a wrong size.
        bool SetKey(std::string_view key, std::string_view encryptNonce, std::string_view decryptNonce);

        // The other end's new encrypt nonce, after a resynchronisation. False on a wrong size.
        bool SetDecryptNonce(std::string_view nonce);

        bool IsValid() const {
            return _valid;
        }

        std::string GetKey() const;
        std::string GetEncryptNonce() const;
        std::string GetDecryptNonce() const;

        // Writes `length` + kHeaderSize bytes to `out`.
        bool Encrypt(const uint8_t *plain, size_t length, uint8_t *out);

        // Writes `length` - kHeaderSize bytes to `out`. False for a forgery, a replay, or a packet too
        // far out of order; the state is then as it was, so trying a packet against the wrong
        // connection's state costs that connection nothing.
        bool Decrypt(const uint8_t *crypted, size_t length, uint8_t *out);

        const Stats &GetStats() const {
            return _stats;
        }

        void CountResync() {
            _stats.resync++;
        }

        // The OCB2 primitives under Encrypt and Decrypt, public for the published test vectors.
        // `modifyPlainOnAttack` false refuses a plaintext the encryption counter-measure would alter,
        // rather than altering it, as Mumble's tests do to reach the decryption-side check.
        bool OcbEncrypt(const uint8_t *plain, uint8_t *encrypted, size_t length, const uint8_t *nonce, uint8_t *tag, bool modifyPlainOnAttack = true);
        bool OcbDecrypt(const uint8_t *encrypted, uint8_t *plain, size_t length, const uint8_t *nonce, uint8_t *tag);

      private:
        struct Cipher;

        bool InitCiphers();

        std::unique_ptr<Cipher> _cipher;
        Block _key {};
        Block _encryptNonce {};
        Block _decryptNonce {};
        // The second nonce byte last accepted for each first byte: a packet already seen is a replay.
        std::array<uint8_t, 256> _decryptHistory {};
        Stats _stats {};
        bool _valid = false;
    };
} // namespace Framework::Voice::Mumble
