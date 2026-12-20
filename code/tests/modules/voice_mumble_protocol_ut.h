/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "voice/mumble/protocol.h"
#include "voice/mumble/voice_session.h"

#include <cstdint>
#include <string>
#include <vector>

namespace VoiceMumbleProtocolTest {
    // Mumble's varint round trip, and how many bytes it took.
    inline bool RoundTrip(uint64_t value, size_t &bytes) {
        std::vector<uint8_t> out;
        Framework::Voice::Mumble::AppendVarint(out, value);
        bytes            = out.size();
        size_t offset    = 0;
        uint64_t decoded = 0;
        return Framework::Voice::Mumble::ReadVarint(out.data(), out.size(), offset, decoded) && decoded == value && offset == out.size();
    }

    inline std::vector<uint8_t> Bytes(std::initializer_list<int> values) {
        std::vector<uint8_t> out;
        for (const int v : values) {
            out.push_back(static_cast<uint8_t>(v));
        }
        return out;
    }
} // namespace VoiceMumbleProtocolTest

// The wire format of the Mumble voice backend: what murmurd, Mumble clients and the embedded server
// all have to agree on byte for byte.
MODULE(voice_mumble_protocol, {
    IT("writes Mumble's varint in the smallest of its widths and reads it back", {
        size_t bytes = 0;
        EQUALS(VoiceMumbleProtocolTest::RoundTrip(0, bytes), true);
        EQUALS(bytes, static_cast<size_t>(1));
        EQUALS(VoiceMumbleProtocolTest::RoundTrip(0x7F, bytes), true);
        EQUALS(bytes, static_cast<size_t>(1));
        EQUALS(VoiceMumbleProtocolTest::RoundTrip(0x80, bytes), true);
        EQUALS(bytes, static_cast<size_t>(2));
        EQUALS(VoiceMumbleProtocolTest::RoundTrip(0x3FFF, bytes), true);
        EQUALS(bytes, static_cast<size_t>(2));
        EQUALS(VoiceMumbleProtocolTest::RoundTrip(0x4000, bytes), true);
        EQUALS(bytes, static_cast<size_t>(3));
        EQUALS(VoiceMumbleProtocolTest::RoundTrip(0x1FFFFF, bytes), true);
        EQUALS(bytes, static_cast<size_t>(3));
        EQUALS(VoiceMumbleProtocolTest::RoundTrip(0x200000, bytes), true);
        EQUALS(bytes, static_cast<size_t>(4));
        EQUALS(VoiceMumbleProtocolTest::RoundTrip(0xFFFFFFF, bytes), true);
        EQUALS(bytes, static_cast<size_t>(4));
        EQUALS(VoiceMumbleProtocolTest::RoundTrip(0x10000000, bytes), true);
        EQUALS(bytes, static_cast<size_t>(5));
        EQUALS(VoiceMumbleProtocolTest::RoundTrip(0xFFFFFFFFULL, bytes), true);
        EQUALS(bytes, static_cast<size_t>(5));
        EQUALS(VoiceMumbleProtocolTest::RoundTrip(0x100000000ULL, bytes), true);
        EQUALS(bytes, static_cast<size_t>(9));
        EQUALS(VoiceMumbleProtocolTest::RoundTrip(0x7FFFFFFFFFFFFFFFULL, bytes), true);
    });

    IT("reads the bytes Mumble's PacketDataStream writes, negative forms included", {
        // 0x1234 in two bytes, 0x12345 in three, -2 in the short negative form, -300 in the long one.
        const std::vector<uint8_t> wire = VoiceMumbleProtocolTest::Bytes({0x92, 0x34, 0xC1, 0x23, 0x45, 0xFD, 0xF8, 0x81, 0x2B});
        size_t offset                   = 0;
        uint64_t a = 0, b = 0, c = 0, d = 0;
        EQUALS(Framework::Voice::Mumble::ReadVarint(wire.data(), wire.size(), offset, a), true);
        EQUALS(Framework::Voice::Mumble::ReadVarint(wire.data(), wire.size(), offset, b), true);
        EQUALS(Framework::Voice::Mumble::ReadVarint(wire.data(), wire.size(), offset, c), true);
        EQUALS(Framework::Voice::Mumble::ReadVarint(wire.data(), wire.size(), offset, d), true);
        EQUALS(a, static_cast<uint64_t>(0x1234));
        EQUALS(b, static_cast<uint64_t>(0x12345));
        EQUALS(static_cast<int64_t>(c), static_cast<int64_t>(-2));
        EQUALS(static_cast<int64_t>(d), static_cast<int64_t>(-300));
        EQUALS(offset, wire.size());
    });

    IT("refuses a varint cut short", {
        const std::vector<uint8_t> wire = VoiceMumbleProtocolTest::Bytes({0xE1, 0x02});
        size_t offset                   = 0;
        uint64_t value                  = 0;
        EQUALS(Framework::Voice::Mumble::ReadVarint(wire.data(), wire.size(), offset, value), false);
    });

    IT("frames a control message with a big-endian type and length", {
        const std::string frame = Framework::Voice::Mumble::FrameMessage(Framework::Voice::Mumble::MessageType::ServerSync, std::string("abc"));
        EQUALS(frame.size(), static_cast<size_t>(9));
        EQUALS(static_cast<uint8_t>(frame[0]), static_cast<uint8_t>(0));
        EQUALS(static_cast<uint8_t>(frame[1]), static_cast<uint8_t>(5));
        EQUALS(static_cast<uint8_t>(frame[5]), static_cast<uint8_t>(3));

        Framework::Voice::Mumble::MessageType type {};
        uint32_t length = 0;
        EQUALS(Framework::Voice::Mumble::ParseMessageHeader(reinterpret_cast<const uint8_t *>(frame.data()), type, length), true);
        EQUALS(type == Framework::Voice::Mumble::MessageType::ServerSync, true);
        EQUALS(length, static_cast<uint32_t>(3));

        // A length past the ceiling is refused before anything is allocated for it.
        const uint8_t huge[6] = {0x00, 0x01, 0x7F, 0xFF, 0xFF, 0xFF};
        EQUALS(Framework::Voice::Mumble::ParseMessageHeader(huge, type, length), false);
    });

    IT("encodes Authenticate as protobuf, the way Mumble.proto numbers it", {
        Framework::Voice::Mumble::AuthenticateMessage auth;
        auth.username           = "u";
        auth.password           = "pw";
        auth.tokens             = {"t"};
        auth.opus               = true;
        const std::string bytes = auth.Encode();
        // username = 1, password = 2, tokens = 3, opus = 5.
        const std::string expected("\x0a\x01u\x12\x02pw\x1a\x01t\x28\x01", 12);
        EQUALS(bytes == expected, true);

        Framework::Voice::Mumble::AuthenticateMessage decoded;
        EQUALS(decoded.Decode(bytes), true);
        STREQUALS(decoded.username.c_str(), "u");
        STREQUALS(decoded.password.c_str(), "pw");
        EQUALS(decoded.tokens.size(), static_cast<size_t>(1));
        EQUALS(decoded.opus, true);
    });

    IT("sign-extends a negative int32, as CodecVersion.alpha carries one", {
        Framework::Voice::Mumble::CodecVersionMessage codec;
        codec.alpha             = Framework::Voice::Mumble::kCeltAlphaVersion;
        codec.opus              = true;
        const std::string bytes = codec.Encode();
        // Tag, then ten varint bytes for a negative value.
        EQUALS(static_cast<uint8_t>(bytes[0]), static_cast<uint8_t>(0x08));
        EQUALS(static_cast<uint8_t>(bytes[10]), static_cast<uint8_t>(0x01));

        Framework::Voice::Mumble::CodecVersionMessage decoded;
        EQUALS(decoded.Decode(bytes), true);
        EQUALS(decoded.alpha, Framework::Voice::Mumble::kCeltAlphaVersion);
        EQUALS(decoded.opus, true);
    });

    IT("skips fields it does not know, so either end can grow", {
        Framework::Voice::Mumble::ProtoWriter writer;
        writer.Varint(1, 42);
        writer.Bytes(99, "ignored");
        writer.Float(98, 1.5f);
        writer.Varint(4, 7);
        Framework::Voice::Mumble::ServerSyncMessage sync;
        EQUALS(sync.Decode(writer.Data()), true);
        EQUALS(sync.session, static_cast<uint32_t>(42));
        EQUALS(sync.permissions, static_cast<uint64_t>(7));
    });

    IT("refuses a length-delimited field running past the message", {
        const std::string truncated("\x0a\x10"
                                    "abc",
            5);
        Framework::Voice::Mumble::UserStateMessage state;
        EQUALS(state.Decode(truncated), false);
    });

    IT("reads a VoiceTarget's sessions packed or not", {
        Framework::Voice::Mumble::VoiceTargetMessage target;
        target.id       = 1;
        target.sessions = {3, 300, 70000};
        Framework::Voice::Mumble::VoiceTargetMessage decoded;
        EQUALS(decoded.Decode(target.Encode()), true);
        EQUALS(decoded.id, static_cast<uint32_t>(1));
        EQUALS(decoded.sessions.size(), static_cast<size_t>(3));
        EQUALS(decoded.sessions[2], static_cast<uint32_t>(70000));

        // id = 2, targets { session: [5, 6] packed }
        const std::string packed("\x08\x02\x12\x04\x0a\x02\x05\x06", 8);
        Framework::Voice::Mumble::VoiceTargetMessage fromPacked;
        EQUALS(fromPacked.Decode(packed), true);
        EQUALS(fromPacked.sessions.size(), static_cast<size_t>(2));
        EQUALS(fromPacked.sessions[1], static_cast<uint32_t>(6));
    });

    IT("keeps a UserState's absent fields absent", {
        Framework::Voice::Mumble::UserStateMessage partial;
        partial.session  = 9;
        partial.selfMute = true;
        Framework::Voice::Mumble::UserStateMessage decoded;
        EQUALS(decoded.Decode(partial.Encode()), true);
        EQUALS(decoded.session.value_or(0), static_cast<uint32_t>(9));
        EQUALS(decoded.name.has_value(), false);
        EQUALS(decoded.selfMute.value_or(false), true);
    });

    IT("builds a client Opus packet and reads it back", {
        const std::vector<uint8_t> opus   = {1, 2, 3, 4, 5};
        const std::vector<uint8_t> packet = Framework::Voice::Mumble::BuildClientAudio(0, 1234, opus.data(), opus.size(), true);
        EQUALS(packet[0], static_cast<uint8_t>(0x80)); // Opus, normal talking

        Framework::Voice::Mumble::AudioPacket parsed;
        EQUALS(Framework::Voice::Mumble::ParseClientAudio(packet.data(), packet.size(), parsed), true);
        EQUALS(parsed.sequence, static_cast<uint64_t>(1234));
        EQUALS(parsed.opusLength, opus.size());
        EQUALS(parsed.terminator, true);
        EQUALS(parsed.opus[4], static_cast<uint8_t>(5));
    });

    IT("relays a packet with the sender's session inserted and the rest untouched", {
        const std::vector<uint8_t> opus    = {9, 8, 7};
        const std::vector<uint8_t> packet  = Framework::Voice::Mumble::BuildClientAudio(Framework::Voice::Mumble::kTargetLoopback, 77, opus.data(), opus.size(), false);
        const std::vector<uint8_t> relayed = Framework::Voice::Mumble::BuildServerAudio(Framework::Voice::Mumble::kTargetNormal, 513, packet.data(), packet.size());

        Framework::Voice::Mumble::AudioPacket parsed;
        EQUALS(Framework::Voice::Mumble::ParseServerAudio(relayed.data(), relayed.size(), parsed), true);
        EQUALS(parsed.target, static_cast<uint8_t>(0));
        EQUALS(parsed.session, static_cast<uint32_t>(513));
        EQUALS(parsed.sequence, static_cast<uint64_t>(77));
        EQUALS(parsed.opusLength, static_cast<size_t>(3));
        EQUALS(parsed.opus[0], static_cast<uint8_t>(9));
    });

    IT("refuses an Opus packet whose size runs past the datagram, and other codecs", {
        std::vector<uint8_t> opus(10, 0x55);
        std::vector<uint8_t> packet = Framework::Voice::Mumble::BuildClientAudio(0, 1, opus.data(), opus.size(), false);
        packet.resize(packet.size() - 1);
        Framework::Voice::Mumble::AudioPacket parsed;
        EQUALS(Framework::Voice::Mumble::ParseClientAudio(packet.data(), packet.size(), parsed), false);

        const std::vector<uint8_t> speex = VoiceMumbleProtocolTest::Bytes({0x40, 0x01, 0x00});
        EQUALS(Framework::Voice::Mumble::ParseClientAudio(speex.data(), speex.size(), parsed), false);
    });

    IT("round-trips a UDP ping's timestamp", {
        const std::vector<uint8_t> ping = Framework::Voice::Mumble::BuildPing(0x123456789ULL);
        EQUALS(ping[0], static_cast<uint8_t>(0x20));
        uint64_t timestamp = 0;
        EQUALS(Framework::Voice::Mumble::ParsePing(ping.data(), ping.size(), timestamp), true);
        EQUALS(timestamp, static_cast<uint64_t>(0x123456789ULL));
    });

    IT("names a player by guid and reads the guid back, suffix or not", {
        STREQUALS(Framework::Voice::Mumble::GuidUserName(1234567890123ULL).c_str(), "1234567890123");
        STREQUALS(Framework::Voice::Mumble::GuidUserName(42, 2).c_str(), "42-2");
        EQUALS(Framework::Voice::Mumble::ParseGuidUserName("1234567890123").value_or(0), static_cast<uint64_t>(1234567890123ULL));
        EQUALS(Framework::Voice::Mumble::ParseGuidUserName("42-2").value_or(0), static_cast<uint64_t>(42));
        EQUALS(Framework::Voice::Mumble::ParseGuidUserName("SuperUser").has_value(), false);
        EQUALS(Framework::Voice::Mumble::ParseGuidUserName("").has_value(), false);
        EQUALS(Framework::Voice::Mumble::ParseGuidUserName("0").has_value(), false);
    });
});
