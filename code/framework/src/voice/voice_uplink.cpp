/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "voice_uplink.h"

#include <opus.h>

namespace Framework::Voice {
    namespace {
        // What a listener is expected to lose, which is what Opus sizes its in-band FEC for.
        constexpr int kExpectedLossPercent = 10;

        // An Opus packet that is only its table-of-contents byte: a frame with nothing in it.
        constexpr uint8_t kPauseMarker[] = {0xF8};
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

    void VoiceUplink::SetForMix(int complexity) {
        if (_encoder != nullptr) {
            opus_encoder_ctl(_encoder, OPUS_SET_DTX(0));
            opus_encoder_ctl(_encoder, OPUS_SET_COMPLEXITY(complexity));
        }
    }

    std::span<const uint8_t> VoiceUplink::Encode(const int16_t *frame) {
        if (_encoder == nullptr || frame == nullptr) {
            return {};
        }

        const opus_int32 bytes = opus_encode(_encoder, frame, static_cast<int>(kFrameSamples), _packet.data(), static_cast<opus_int32>(_packet.size()));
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
        return {_packet.data(), static_cast<size_t>(bytes)};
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
