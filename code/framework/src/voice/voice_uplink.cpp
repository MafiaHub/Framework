/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "voice_uplink.h"

#include <opus.h>

#include <algorithm>

namespace Framework::Voice {
    namespace {
        // What a listener is expected to lose, which is what Opus sizes its in-band FEC for.
        constexpr int kExpectedLossPercent = 10;

        // An Opus packet that is only its table-of-contents byte: a frame with nothing in it.
        constexpr uint8_t kPauseMarker[] = {0xF8};

        // The low bits of the first byte say how the frames in a packet are framed; for code 3 the next
        // byte is how many there are, with a bit for lengths of their own, which a single one has none of,
        // and one for padding, whose length is the byte after.
        constexpr uint8_t kFramingMask = 0x03;
        constexpr uint8_t kCounted     = 0x03;
        constexpr uint8_t kOneFrame    = 0x01;
        constexpr uint8_t kVariable    = 0x80;
        constexpr uint8_t kPadded      = 0x40;
        constexpr uint32_t kMaxKind    = 31;
    } // namespace

    VoiceUplink::VoiceUplink() {
        int error = 0;
        _encoder  = opus_encoder_create(static_cast<opus_int32>(kSampleRate), static_cast<int>(kChannels), OPUS_APPLICATION_VOIP, &error);
        if (error != OPUS_OK) {
            _encoder = nullptr;
            return;
        }

        opus_encoder_ctl(_encoder, OPUS_SET_BITRATE(static_cast<opus_int32>(kBitrate)));
        opus_encoder_ctl(_encoder, OPUS_SET_VBR(1));
        opus_encoder_ctl(_encoder, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
        // Silence costs nothing: Opus says when a frame is one, and it is not sent.
        opus_encoder_ctl(_encoder, OPUS_SET_DTX(1));
        // Each packet carries a coarse copy of the frame before it, so a listener who lost that
        // one rebuilds it from this one.
        opus_encoder_ctl(_encoder, OPUS_SET_INBAND_FEC(1));
        opus_encoder_ctl(_encoder, OPUS_SET_PACKET_LOSS_PERC(kExpectedLossPercent));
    }

    VoiceUplink::~VoiceUplink() {
        if (_encoder != nullptr) {
            opus_encoder_destroy(_encoder);
        }
    }

    void VoiceUplink::SetBitrate(uint32_t bitsPerSecond) {
        if (_encoder != nullptr) {
            opus_encoder_ctl(_encoder, OPUS_SET_BITRATE(static_cast<opus_int32>(bitsPerSecond)));
        }
    }

    void VoiceUplink::SetForMix(int complexity, uint32_t kind) {
        _kind = 1 + std::min(kind, kMaxKind);
        if (_encoder != nullptr) {
            opus_encoder_ctl(_encoder, OPUS_SET_DTX(0));
            opus_encoder_ctl(_encoder, OPUS_SET_COMPLEXITY(complexity));
        }
    }

    uint32_t VoiceUplink::EncoderOf(const uint8_t *packet, uint32_t length) {
        if (length <= kPauseMarkerBytes || (packet[0] & kFramingMask) != kCounted) {
            return 0;
        }
        const uint32_t pairs = (packet[1] & kPadded) != 0 ? 1u + packet[2] : 0u;
        return 1 + 2 * pairs + ((packet[1] & kVariable) != 0 ? 1 : 0);
    }

    std::span<const uint8_t> VoiceUplink::Encode(const int16_t *frame) {
        if (_encoder == nullptr || frame == nullptr) {
            return {};
        }

        // A mix's packet is coded a byte or two in, which leaves room for the count and the length of the
        // padding, and short of the end by the padding itself.
        const uint32_t pairs   = _kind != 0 ? (_kind - 1) / 2 : 0;
        const size_t room      = _kind == 0 ? 0 : (pairs == 0 ? 1 : 2);
        const size_t padding   = pairs == 0 ? 0 : pairs - 1;
        const opus_int32 bytes = opus_encode(_encoder, frame, static_cast<int>(kFrameSamples), _packet.data() + room, static_cast<opus_int32>(_packet.size() - room - padding));
        if (bytes < 0) {
            return {};
        }

        // Opus codes a whole frame every 400ms of silence to refresh the far end's comfort noise.
        // A listener here plays silence as silence, so that frame would be a burst of noise in it.
        opus_int32 inDtx = 0;
        opus_encoder_ctl(_encoder, OPUS_GET_IN_DTX(&inDtx));
        if (static_cast<uint32_t>(bytes) <= kPauseMarkerBytes || inDtx != 0) {
            return Close();
        }

        _audioSent = true;
        if (room != 0) {
            _packet[0] = _packet[room] | kCounted;
            _packet[1] = kOneFrame | ((_kind - 1) % 2 != 0 ? kVariable : 0) | (pairs != 0 ? kPadded : 0);
            if (pairs != 0) {
                _packet[2] = static_cast<uint8_t>(padding);
                std::fill_n(_packet.data() + room + bytes, padding, uint8_t {0});
            }
        }
        return {_packet.data(), room + static_cast<size_t>(bytes) + padding};
    }

    std::span<const uint8_t> VoiceUplink::Close() {
        if (!_audioSent) {
            return {};
        }

        _audioSent = false;
        return {kPauseMarker, sizeof(kPauseMarker)};
    }

    void VoiceUplink::Reset() {
        if (_encoder != nullptr) {
            opus_encoder_ctl(_encoder, OPUS_RESET_STATE);
        }
        _audioSent = false;
    }
} // namespace Framework::Voice
