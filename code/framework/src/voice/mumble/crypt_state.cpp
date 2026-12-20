/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

/*
 * The nonce window in Decrypt and the OCB2 counter-measures follow Mumble's CryptStateOCB2
 * (src/crypto/CryptStateOCB2.cpp), which every Mumble peer implements bit for bit:
 *
 * Copyright (C) The Mumble Developers. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without modification, are permitted
 * provided that the following conditions are met:
 *
 * - Redistributions of source code must retain the above copyright notice, this list of conditions
 *   and the following disclaimer.
 * - Redistributions in binary form must reproduce the above copyright notice, this list of
 *   conditions and the following disclaimer in the documentation and/or other materials provided
 *   with the distribution.
 * - Neither the name of the Mumble Developers nor the names of its contributors may be used to
 *   endorse or promote products derived from this software without specific prior written
 *   permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND
 * FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE FOUNDATION OR CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF
 * THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "crypt_state.h"

#include <utils/crypto.h>

#include <openssl/evp.h>

#include <cstdlib>
#include <cstring>

namespace Framework::Voice::Mumble {
    namespace {
        using Block = CryptState::Block;

        // Covers the largest datagram either end accepts, with room to spare.
        constexpr size_t kMaxBlocks = 160;

        void XorInto(uint8_t *out, const uint8_t *a, const uint8_t *b) {
            for (size_t i = 0; i < CryptState::kBlockSize; i++) {
                out[i] = static_cast<uint8_t>(a[i] ^ b[i]);
            }
        }

        // Doubling in GF(2^128), the block read big-endian: OCB2's step from one offset to the next.
        void Times2(Block &block) {
            const uint8_t carry = static_cast<uint8_t>(block[0] >> 7);
            for (size_t i = 0; i + 1 < block.size(); i++) {
                block[i] = static_cast<uint8_t>((block[i] << 1) | (block[i + 1] >> 7));
            }
            block[15] = static_cast<uint8_t>((block[15] << 1) ^ (carry != 0 ? 0x87 : 0x00));
        }

        void Times3(Block &block) {
            const Block original = block;
            Times2(block);
            XorInto(block.data(), block.data(), original.data());
        }

        // The final block's length, in bits, in the block's last byte: Mumble writes it as a big-endian
        // 64-bit word over the second half, and a final block is never more than 128 bits.
        Block LengthBlock(size_t bytes) {
            Block block {};
            block[15] = static_cast<uint8_t>(bytes * 8);
            return block;
        }
    } // namespace

    // AES-128 in ECB, which is all OCB needs of it. Whole runs of blocks go through one call, so a
    // packet costs four calls into OpenSSL however long it is.
    struct CryptState::Cipher {
        EVP_CIPHER_CTX *encrypt = nullptr;
        EVP_CIPHER_CTX *decrypt = nullptr;

        ~Cipher() {
            EVP_CIPHER_CTX_free(encrypt);
            EVP_CIPHER_CTX_free(decrypt);
        }

        bool Encrypt(const uint8_t *in, uint8_t *out, size_t blocks) const {
            int written = 0;
            return blocks == 0 || (EVP_EncryptUpdate(encrypt, out, &written, in, static_cast<int>(blocks * kBlockSize)) == 1 && written == static_cast<int>(blocks * kBlockSize));
        }

        bool Decrypt(const uint8_t *in, uint8_t *out, size_t blocks) const {
            int written = 0;
            return blocks == 0 || (EVP_DecryptUpdate(decrypt, out, &written, in, static_cast<int>(blocks * kBlockSize)) == 1 && written == static_cast<int>(blocks * kBlockSize));
        }
    };

    CryptState::CryptState() = default;

    CryptState::~CryptState() {
        Utils::Crypto::SecureZero(_key.data(), _key.size());
    }

    bool CryptState::InitCiphers() {
        auto cipher     = std::make_unique<Cipher>();
        cipher->encrypt = EVP_CIPHER_CTX_new();
        cipher->decrypt = EVP_CIPHER_CTX_new();
        if (cipher->encrypt == nullptr || cipher->decrypt == nullptr) {
            return false;
        }
        if (EVP_EncryptInit_ex(cipher->encrypt, EVP_aes_128_ecb(), nullptr, _key.data(), nullptr) != 1 || EVP_DecryptInit_ex(cipher->decrypt, EVP_aes_128_ecb(), nullptr, _key.data(), nullptr) != 1) {
            return false;
        }
        EVP_CIPHER_CTX_set_padding(cipher->encrypt, 0);
        EVP_CIPHER_CTX_set_padding(cipher->decrypt, 0);
        _cipher = std::move(cipher);
        return true;
    }

    bool CryptState::GenerateKey() {
        if (!Utils::Crypto::RandomBytes(_key.data(), _key.size()) || !Utils::Crypto::RandomBytes(_encryptNonce.data(), _encryptNonce.size()) || !Utils::Crypto::RandomBytes(_decryptNonce.data(), _decryptNonce.size())) {
            _valid = false;
            return false;
        }
        _decryptHistory.fill(0);
        _stats = {};
        _valid = InitCiphers();
        return _valid;
    }

    bool CryptState::SetKey(std::string_view key, std::string_view encryptNonce, std::string_view decryptNonce) {
        if (key.size() != kKeySize || encryptNonce.size() != kBlockSize || decryptNonce.size() != kBlockSize) {
            return false;
        }
        std::memcpy(_key.data(), key.data(), kKeySize);
        std::memcpy(_encryptNonce.data(), encryptNonce.data(), kBlockSize);
        std::memcpy(_decryptNonce.data(), decryptNonce.data(), kBlockSize);
        _decryptHistory.fill(0);
        _stats = {};
        _valid = InitCiphers();
        return _valid;
    }

    bool CryptState::SetDecryptNonce(std::string_view nonce) {
        if (nonce.size() != kBlockSize) {
            return false;
        }
        std::memcpy(_decryptNonce.data(), nonce.data(), kBlockSize);
        return true;
    }

    std::string CryptState::GetKey() const {
        return std::string(reinterpret_cast<const char *>(_key.data()), _key.size());
    }

    std::string CryptState::GetEncryptNonce() const {
        return std::string(reinterpret_cast<const char *>(_encryptNonce.data()), _encryptNonce.size());
    }

    std::string CryptState::GetDecryptNonce() const {
        return std::string(reinterpret_cast<const char *>(_decryptNonce.data()), _decryptNonce.size());
    }

    bool CryptState::OcbEncrypt(const uint8_t *plain, uint8_t *encrypted, size_t length, const uint8_t *nonce, uint8_t *tag, bool modifyPlainOnAttack) {
        // Every block but the last goes through AES whole; the last, 1 to 16 bytes (0 for an empty
        // message), is XORed with a pad.
        const size_t full = length > 0 ? (length - 1) / kBlockSize : 0;
        const size_t rest = length - full * kBlockSize;
        if (_cipher == nullptr || full + 1 > kMaxBlocks) {
            return false;
        }

        Block delta {};
        if (!_cipher->Encrypt(nonce, delta.data(), 1)) {
            return false;
        }

        // Each block's offset depends only on the nonce, so all of them, and the pad's input, are
        // known before any block is encrypted: one call covers the lot.
        std::array<Block, kMaxBlocks> offsets;
        std::array<Block, kMaxBlocks> blocks;
        Block checksum {};
        for (size_t i = 0; i < full; i++) {
            const uint8_t *in = plain + i * kBlockSize;
            Times2(delta);
            offsets[i] = delta;
            XorInto(blocks[i].data(), delta.data(), in);
            XorInto(checksum.data(), checksum.data(), in);

            // Counter-cryptanalysis (eprint 2019/311, section 9): an attack needs the second to last
            // block to be all zero but its last byte. Digital silence produces those, so rather than
            // refuse the packet, one bit of it is flipped, inaudibly, on both sides of the checksum.
            if (i + 1 == full) {
                uint8_t any = 0;
                for (size_t b = 0; b + 1 < kBlockSize; b++) {
                    any |= in[b];
                }
                if (any == 0) {
                    if (!modifyPlainOnAttack) {
                        return false;
                    }
                    blocks[i][0] ^= 1;
                    checksum[0] ^= 1;
                }
            }
        }

        Times2(delta);
        const Block lengthBlock = LengthBlock(rest);
        XorInto(blocks[full].data(), lengthBlock.data(), delta.data());

        if (!_cipher->Encrypt(blocks[0].data(), blocks[0].data(), full + 1)) {
            return false;
        }

        for (size_t i = 0; i < full; i++) {
            XorInto(encrypted + i * kBlockSize, offsets[i].data(), blocks[i].data());
        }

        const Block &pad = blocks[full];
        Block last       = pad;
        if (rest > 0) {
            std::memcpy(last.data(), plain + full * kBlockSize, rest);
        }
        XorInto(checksum.data(), checksum.data(), last.data());
        XorInto(last.data(), last.data(), pad.data());
        if (rest > 0) {
            std::memcpy(encrypted + full * kBlockSize, last.data(), rest);
        }

        Times3(delta);
        Block tagInput {};
        XorInto(tagInput.data(), delta.data(), checksum.data());
        return _cipher->Encrypt(tagInput.data(), tag, 1);
    }

    bool CryptState::OcbDecrypt(const uint8_t *encrypted, uint8_t *plain, size_t length, const uint8_t *nonce, uint8_t *tag) {
        const size_t full = length > 0 ? (length - 1) / kBlockSize : 0;
        const size_t rest = length - full * kBlockSize;
        if (_cipher == nullptr || full + 1 > kMaxBlocks) {
            return false;
        }

        Block delta {};
        if (!_cipher->Encrypt(nonce, delta.data(), 1)) {
            return false;
        }

        std::array<Block, kMaxBlocks> offsets;
        std::array<Block, kMaxBlocks> blocks;
        for (size_t i = 0; i < full; i++) {
            Times2(delta);
            offsets[i] = delta;
            XorInto(blocks[i].data(), delta.data(), encrypted + i * kBlockSize);
        }
        if (!_cipher->Decrypt(blocks[0].data(), blocks[0].data(), full)) {
            return false;
        }

        Block checksum {};
        for (size_t i = 0; i < full; i++) {
            uint8_t *out = plain + i * kBlockSize;
            XorInto(out, offsets[i].data(), blocks[i].data());
            XorInto(checksum.data(), checksum.data(), out);
        }

        Times2(delta);
        const Block lengthBlock = LengthBlock(rest);
        Block pad {};
        XorInto(pad.data(), lengthBlock.data(), delta.data());
        if (!_cipher->Encrypt(pad.data(), pad.data(), 1)) {
            return false;
        }

        Block last {};
        if (rest > 0) {
            std::memcpy(last.data(), encrypted + full * kBlockSize, rest);
        }
        XorInto(last.data(), last.data(), pad.data());
        XorInto(checksum.data(), checksum.data(), last.data());
        if (rest > 0) {
            std::memcpy(plain + full * kBlockSize, last.data(), rest);
        }

        // Counter-cryptanalysis (eprint 2019/311, section 9): in an attack the decrypted last block
        // equals the offset XOR the length, which only touches the last byte.
        const bool attacked = std::memcmp(last.data(), delta.data(), kBlockSize - 1) == 0;

        Times3(delta);
        Block tagInput {};
        XorInto(tagInput.data(), delta.data(), checksum.data());
        if (!_cipher->Encrypt(tagInput.data(), tag, 1)) {
            return false;
        }
        return !attacked;
    }

    bool CryptState::Encrypt(const uint8_t *plain, size_t length, uint8_t *out) {
        if (!_valid) {
            return false;
        }

        for (uint8_t &byte : _encryptNonce) {
            if (++byte != 0) {
                break;
            }
        }

        Block tag {};
        if (!OcbEncrypt(plain, out + kHeaderSize, length, _encryptNonce.data(), tag.data())) {
            return false;
        }
        out[0] = _encryptNonce[0];
        out[1] = tag[0];
        out[2] = tag[1];
        out[3] = tag[2];
        return true;
    }

    bool CryptState::Decrypt(const uint8_t *crypted, size_t length, uint8_t *out) {
        if (!_valid || length < kHeaderSize) {
            return false;
        }

        const size_t plainLength = length - kHeaderSize;
        const Block saved        = _decryptNonce;
        const uint8_t ivByte     = crypted[0];
        bool restore             = false;
        int late                 = 0;
        int lost                 = 0;

        if (static_cast<uint8_t>(_decryptNonce[0] + 1) == ivByte) {
            // The next one, as expected.
            if (ivByte > _decryptNonce[0]) {
                _decryptNonce[0] = ivByte;
            }
            else if (ivByte < _decryptNonce[0]) {
                _decryptNonce[0] = ivByte;
                for (size_t i = 1; i < kBlockSize; i++) {
                    if (++_decryptNonce[i] != 0) {
                        break;
                    }
                }
            }
            else {
                return false;
            }
        }
        else {
            // Out of order, or a repeat.
            int diff = static_cast<int>(ivByte) - static_cast<int>(_decryptNonce[0]);
            if (diff > 128) {
                diff -= 256;
            }
            else if (diff < -128) {
                diff += 256;
            }

            if (ivByte < _decryptNonce[0] && diff > -30 && diff < 0) {
                // Late, without wrapping round.
                late             = 1;
                lost             = -1;
                _decryptNonce[0] = ivByte;
                restore          = true;
            }
            else if (ivByte > _decryptNonce[0] && diff > -30 && diff < 0) {
                // Late, from before the low byte last wrapped.
                late             = 1;
                lost             = -1;
                _decryptNonce[0] = ivByte;
                for (size_t i = 1; i < kBlockSize; i++) {
                    if (_decryptNonce[i]-- != 0) {
                        break;
                    }
                }
                restore = true;
            }
            else if (ivByte > _decryptNonce[0] && diff > 0) {
                // A few lost, and in order after them.
                lost             = ivByte - _decryptNonce[0] - 1;
                _decryptNonce[0] = ivByte;
            }
            else if (ivByte < _decryptNonce[0] && diff > 0) {
                // A few lost, and the low byte wrapped.
                lost             = 256 - _decryptNonce[0] + ivByte - 1;
                _decryptNonce[0] = ivByte;
                for (size_t i = 1; i < kBlockSize; i++) {
                    if (++_decryptNonce[i] != 0) {
                        break;
                    }
                }
            }
            else {
                return false;
            }

            if (_decryptHistory[_decryptNonce[0]] == _decryptNonce[1]) {
                _decryptNonce = saved;
                return false;
            }
        }

        Block tag {};
        const bool ok = OcbDecrypt(crypted + kHeaderSize, out, plainLength, _decryptNonce.data(), tag.data());
        if (!ok || std::memcmp(tag.data(), crypted + 1, 3) != 0) {
            _decryptNonce = saved;
            return false;
        }
        _decryptHistory[_decryptNonce[0]] = _decryptNonce[1];

        if (restore) {
            _decryptNonce = saved;
        }

        _stats.good++;
        if (late > 0) {
            _stats.late += static_cast<uint32_t>(late);
        }
        if (lost > 0) {
            _stats.lost += static_cast<uint32_t>(lost);
        }
        else if (lost < 0 && _stats.lost >= static_cast<uint32_t>(-lost)) {
            _stats.lost -= static_cast<uint32_t>(-lost);
        }
        return true;
    }
} // namespace Framework::Voice::Mumble
