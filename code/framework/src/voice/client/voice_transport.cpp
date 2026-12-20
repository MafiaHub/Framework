/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "voice_transport.h"

#include "networking/channels.h"
#include "utils/time.h"
#include "voice/voice_config.h"

#include <mafianet/message_identifiers.h>
#include <mafianet/peer_interface.h>
#include <mafianet/voice.h>

#include <array>
#include <cstring>

namespace Framework::Voice {
    namespace {
        // A relay host's batch, as MafiaNet's RakVoice::SetRelayBatching builds it: [id][2], then
        // [u16 length][a frame exactly as relayed alone] for each frame. Named here because the
        // MafiaNet this tree pins predates the format; a client must read it before any server
        // can turn it on.
        constexpr unsigned char kRelayBatchVersion = 2;
        constexpr uint32_t kRelayBatchHeaderSize   = 2;
        constexpr uint32_t kRelayBatchMaxBytes     = 1100;
        // More frames than a full batch of the smallest frames holds is not one a relay built.
        constexpr uint32_t kRelayBatchMaxFrames = kRelayBatchMaxBytes / (sizeof(uint16_t) + MafiaNet::RAKVOICE_RELAY_HEADER_SIZE + 1);
    } // namespace

    void VoiceTransport::Open(MafiaNet::RakNetGUID server, MafiaNet::RakNetGUID self) {
        _server.store(server.g, std::memory_order_relaxed);
        _self.store(self.g, std::memory_order_relaxed);
        _open.store(true, std::memory_order_release);
    }

    void VoiceTransport::Close() {
        _open.store(false, std::memory_order_release);
        _server.store(0, std::memory_order_relaxed);
    }

    bool VoiceTransport::Send(uint16_t sequence, std::span<const uint8_t> payload) {
        if (rakPeerInterface == nullptr || !_open.load(std::memory_order_acquire) || payload.empty() || payload.size() > kMaxFramePayloadBytes) {
            return false;
        }

        std::array<char, MafiaNet::RAKVOICE_RELAY_HEADER_SIZE + kMaxFramePayloadBytes> packet {};
        const uint64_t self                             = _self.load(std::memory_order_relaxed);
        const uint16_t channel                          = 0;
        packet[0]                                       = static_cast<char>(ID_RAKVOICE_RELAY_DATA);
        packet[MafiaNet::RAKVOICE_RELAY_OFFSET_VERSION] = static_cast<char>(MafiaNet::RAKVOICE_RELAY_FORMAT_VERSION);
        std::memcpy(packet.data() + MafiaNet::RAKVOICE_RELAY_OFFSET_ORIGIN, &self, sizeof(self));
        std::memcpy(packet.data() + MafiaNet::RAKVOICE_RELAY_OFFSET_CHANNEL_ID, &channel, sizeof(channel));
        std::memcpy(packet.data() + MafiaNet::RAKVOICE_RELAY_OFFSET_SEQUENCE, &sequence, sizeof(sequence));
        std::memcpy(packet.data() + MafiaNet::RAKVOICE_RELAY_HEADER_SIZE, payload.data(), payload.size());

        // Unreliable and unordered: a frame is worth nothing resent, and the listener's jitter
        // buffer puts frames in order itself, where a sequenced channel would throw away the one
        // that arrived late but in time to be played.
        MafiaNet::DatagramSendOptions options;
        options.priority        = MafiaNet::Priority::Immediate;
        options.reliability     = MafiaNet::Reliability::Unreliable;
        options.orderingChannel = Networking::ToOrderingChannel(Networking::Channel::VoiceFrames);
        options.lifetimeMs      = kFrameLifetimeMs;
        // A path too small for the frame whole (an MTU stepped down to 576) gets it split.
        options.splitIfTooLarge = true;

        MafiaNet::RakNetGUID server;
        server.g                                  = _server.load(std::memory_order_relaxed);
        const MafiaNet::DatagramSendResult result = rakPeerInterface->SendDatagram(packet.data(), static_cast<int>(MafiaNet::RAKVOICE_RELAY_HEADER_SIZE + payload.size()), options, server);
        return result.status == MafiaNet::DatagramSendStatus::Queued;
    }

    MafiaNet::PluginReceiveResult VoiceTransport::OnReceiveNetworkThread(MafiaNet::Packet *packet) {
        if (packet->length == 0 || packet->data[0] != ID_RAKVOICE_RELAY_DATA) {
            return MafiaNet::RR_CONTINUE_PROCESSING;
        }

        // Ours whatever it holds: nothing else on a client reads a relay frame.
        if (!_open.load(std::memory_order_acquire) || packet->length <= MafiaNet::RAKVOICE_RELAY_OFFSET_VERSION) {
            return MafiaNet::RR_STOP_PROCESSING_AND_DEALLOCATE;
        }
        // Only the server relays; a frame from anyone else is not one.
        if (packet->guid.g != _server.load(std::memory_order_relaxed)) {
            return MafiaNet::RR_STOP_PROCESSING_AND_DEALLOCATE;
        }

        const int64_t nowMs = Utils::Time::GetTime();
        if (packet->data[MafiaNet::RAKVOICE_RELAY_OFFSET_VERSION] != kRelayBatchVersion) {
            TakeFrame(packet->data, packet->length, nowMs);
            return MafiaNet::RR_STOP_PROCESSING_AND_DEALLOCATE;
        }

        // A length that runs past the end ends the batch; what is not a plain frame (a batch
        // inside a batch among them) is skipped.
        uint32_t frames = 0;
        uint32_t offset = kRelayBatchHeaderSize;
        while (offset + sizeof(uint16_t) <= packet->length && frames++ < kRelayBatchMaxFrames) {
            uint16_t frameLength = 0;
            std::memcpy(&frameLength, packet->data + offset, sizeof(frameLength));
            offset += sizeof(frameLength);
            if (frameLength > packet->length - offset) {
                break;
            }

            const unsigned char *frame = packet->data + offset;
            if (frameLength > 0 && frame[0] == ID_RAKVOICE_RELAY_DATA) {
                TakeFrame(frame, frameLength, nowMs);
            }
            offset += frameLength;
        }
        return MafiaNet::RR_STOP_PROCESSING_AND_DEALLOCATE;
    }

    void VoiceTransport::TakeFrame(const unsigned char *frame, uint32_t length, int64_t nowMs) {
        if (length <= MafiaNet::RAKVOICE_RELAY_HEADER_SIZE || frame[MafiaNet::RAKVOICE_RELAY_OFFSET_VERSION] != MafiaNet::RAKVOICE_RELAY_FORMAT_VERSION) {
            return;
        }

        uint64_t origin   = 0;
        uint16_t sequence = 0;
        std::memcpy(&origin, frame + MafiaNet::RAKVOICE_RELAY_OFFSET_ORIGIN, sizeof(origin));
        std::memcpy(&sequence, frame + MafiaNet::RAKVOICE_RELAY_OFFSET_SEQUENCE, sizeof(sequence));
        if (origin == 0 || origin == _self.load(std::memory_order_relaxed)) {
            return;
        }

        _streams.Push(origin, sequence, frame + MafiaNet::RAKVOICE_RELAY_HEADER_SIZE, length - MafiaNet::RAKVOICE_RELAY_HEADER_SIZE, nowMs);
    }
} // namespace Framework::Voice
