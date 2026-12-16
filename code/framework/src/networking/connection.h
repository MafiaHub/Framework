/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <function2/function2.hpp>
#include <mafianet/bit_stream.h>
#include <mafianet/types.h>
#include <string>
#include <utility>

namespace Framework::Networking {
    enum class DisconnectionReason : uint32_t {
        NO_FREE_SLOT,
        GRACEFUL_SHUTDOWN,
        LOST,
        FAILED,
        INVALID_PASSWORD,
        WRONG_VERSION,
        BANNED,
        KICKED,
        KICKED_CUSTOM,
        KICKED_INVALID_PACKET,
        UNKNOWN,
        // Serialized by DisconnectPayload: append only. 11 was the build verification timeout,
        // retired when the build token moved into the session request.
        // The admission gate (playerConnecting) said no. customReason is the script's own text,
        // shown to the player as written.
        CONNECTION_REFUSED = 12
    };

    // Optional reason carried on a graceful disconnect (CloseConnection's reasonData).
    struct DisconnectPayload {
        uint32_t reason = std::to_underlying(DisconnectionReason::UNKNOWN);
        std::string customReason;

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            bs->Serialize(write, reason);
            bs->Serialize(write, customReason);
        }
    };

    using PacketCallback           = fu2::function<void(MafiaNet::Packet *) const>;
    using DisconnectPacketCallback = fu2::function<void(MafiaNet::Packet *, DisconnectionReason reason, const std::string &customReason) const>;
} // namespace Framework::Networking
