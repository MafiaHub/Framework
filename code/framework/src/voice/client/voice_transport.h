/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "voice_streams.h"

#include <mafianet/plugin_interface2.h>
#include <mafianet/types.h>

#include <atomic>
#include <cstdint>
#include <span>

namespace Framework::Voice {
    // The client's end of the voice relay: one packet per frame to the server, and the frames the
    // server relays from everyone in earshot into their streams.
    //
    // The wire is the relay's (ID_RAKVOICE_RELAY_DATA: who spoke, their frame number, one Opus
    // packet), which the server's RakVoice forwards without reading past the header. A relay
    // that batches (RakVoice::SetRelayBatching) packs several such frames for one listener into
    // a version 2 packet, which is read here too. Frames are
    // sent as they are encoded, one per packet, and taken on RakPeer's network thread as they
    // arrive, so neither direction waits for a game frame.
    class VoiceTransport final: public MafiaNet::PluginInterface2 {
      public:
        explicit VoiceTransport(VoiceStreams &streams): _streams(streams) {}

        // Starts taking relayed frames, and sending ours, as `self`, to `server`.
        void Open(MafiaNet::RakNetGUID server, MafiaNet::RakNetGUID self);
        // Stops both; what arrives from here on is dropped.
        void Close();

        // Our frame `sequence`, to the server. False when it could not be queued.
        //
        // Called from VoiceClient's capture thread while the main thread pumps the peer, and safe
        // to: it only reads atomics here, and RakPeer::SendDatagram resolves the target from an
        // atomically swapped snapshot of the connection list, numbers the message under its own
        // mutex, and hands it to the network thread through a locked queue (MafiaNet 1.1.3,
        // RakPeer::QueueDatagram and SendBuffered). The peer pointer is set by AttachPlugin before
        // VoiceClient starts the capture thread and cleared by DetachPlugin after it is joined.
        bool Send(uint16_t sequence, std::span<const uint8_t> payload);

        MafiaNet::PluginReceiveResult OnReceiveNetworkThread(MafiaNet::Packet *packet) override;

      private:
        // One frame as the relay forwards it alone, header and all.
        void TakeFrame(const unsigned char *frame, uint32_t length, int64_t nowMs);

        VoiceStreams &_streams;
        std::atomic<bool> _open {false};
        std::atomic<uint64_t> _server {0};
        std::atomic<uint64_t> _self {0};
    };
} // namespace Framework::Voice
