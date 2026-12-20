/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The subset of the Mumble protocol (https://github.com/mumble-voip/mumble, docs/dev/network-protocol)
// the voice backend speaks, written from the protocol description: the TLS control channel's framing
// and the messages a voice-only client and server exchange, encoded with a minimal protobuf writer and
// reader rather than a protobuf dependency, and the legacy (pre-1.5) UDP voice packet. Both ends
// announce protocol 1.4.0, so murmurd 1.5 and this server keep to the legacy voice format.
namespace Framework::Voice::Mumble {
    // Control message types, in Mumble.proto order. Their numbers are the wire's.
    enum class MessageType : uint16_t {
        Version             = 0,
        UDPTunnel           = 1,
        Authenticate        = 2,
        Ping                = 3,
        Reject              = 4,
        ServerSync          = 5,
        ChannelRemove       = 6,
        ChannelState        = 7,
        UserRemove          = 8,
        UserState           = 9,
        BanList             = 10,
        TextMessage         = 11,
        PermissionDenied    = 12,
        ACL                 = 13,
        QueryUsers          = 14,
        CryptSetup          = 15,
        ContextActionModify = 16,
        ContextAction       = 17,
        UserList            = 18,
        VoiceTarget         = 19,
        PermissionQuery     = 20,
        CodecVersion        = 21,
        UserStats           = 22,
        RequestBlob         = 23,
        ServerConfig        = 24,
        SuggestConfig       = 25,
    };

    // Type (2 bytes) and length (4 bytes), both big-endian, ahead of every control message.
    constexpr size_t kMessageHeaderSize = 6;

    // Largest control message either end accepts. murmurd's limit is 8 MiB; a voice-only peer never
    // needs more than a user list, and a smaller ceiling bounds what a hostile peer can make us buffer.
    constexpr uint32_t kMaxMessageSize = 1u << 20;

    // Protocol 1.4.0 in the legacy encoding ((major << 16) | (minor << 8) | patch): the newest that
    // still uses the legacy UDP voice packets, which murmurd keeps for any peer announcing it.
    constexpr uint32_t kProtocolVersion = 0x00010400;

    // The port Mumble servers listen on, TCP and UDP, unless told otherwise.
    constexpr uint16_t kDefaultPort = 64738;

    // Largest UDP datagram Mumble sends, and so the largest voice packet built here.
    constexpr size_t kMaxUdpPacketSize = 1024;

    // Largest Opus packet (RFC 6716, 3.4: 1275 bytes for one frame).
    constexpr size_t kMaxOpusPacketSize = 1275;

    // A legacy UDP packet's first byte: the kind in the top three bits, the target in the low five.
    enum class UdpType : uint8_t {
        CeltAlpha = 0,
        Ping      = 1,
        Speex     = 2,
        CeltBeta  = 3,
        Opus      = 4,
    };

    constexpr uint8_t kTargetNormal   = 0;  // the channel, or for this server, proximity
    constexpr uint8_t kTargetLoopback = 31; // back to the sender alone
    constexpr uint8_t kTargetMask     = 0x1F;

    // The Opus size header's flag for a talk spurt's last packet, and the size bits.
    constexpr uint64_t kOpusTerminator = 0x2000;
    constexpr uint64_t kOpusSizeMask   = 0x1FFF;

    // CELT 0.7.0's codec id, which murmurd sends as CodecVersion.alpha alongside opus=true.
    constexpr int32_t kCeltAlphaVersion = static_cast<int32_t>(0x8000000B);

    // Reject.type values.
    enum class RejectType : uint32_t {
        None                = 0,
        WrongVersion        = 1,
        InvalidUsername     = 2,
        WrongUserPassword   = 3,
        WrongServerPassword = 4,
        UsernameInUse       = 5,
        ServerFull          = 6,
        NoCertificate       = 7,
        AuthenticatorFail   = 8,
    };

    // ---------------------------------------------------------------------------------------
    // Protobuf, the part of it Mumble.proto uses: varints, length-delimited fields and fixed32 floats.
    // ---------------------------------------------------------------------------------------

    class ProtoWriter final {
      public:
        void Varint(uint32_t field, uint64_t value);
        // int32 fields carry a negative value sign-extended to ten bytes, as protobuf does.
        void Int32(uint32_t field, int32_t value);
        void Bool(uint32_t field, bool value);
        void Bytes(uint32_t field, std::string_view data);
        void Float(uint32_t field, float value);
        void Message(uint32_t field, const ProtoWriter &nested);

        const std::string &Data() const {
            return _data;
        }

      private:
        void Tag(uint32_t field, uint32_t wireType);
        void RawVarint(uint64_t value);

        std::string _data;
    };

    // Walks the fields of one message in order. A field this side does not know is skipped, so
    // either end can carry fields the other ignores.
    class ProtoReader final {
      public:
        explicit ProtoReader(std::string_view data): _data(data) {}

        // Moves to the next field; false at the end, and for malformed input, which Ok() then tells.
        bool Next();

        bool Ok() const {
            return _ok;
        }

        uint32_t Field() const {
            return _field;
        }

        uint32_t WireType() const {
            return _wireType;
        }

        // The field's value for its wire type: 0 for a varint, 2 for bytes, 5 for a float.
        uint64_t Varint() const {
            return _varint;
        }

        std::string_view Bytes() const {
            return _bytes;
        }

        float Float() const;

      private:
        bool ReadVarint(uint64_t &out);

        std::string_view _data;
        size_t _offset     = 0;
        bool _ok           = true;
        uint32_t _field    = 0;
        uint32_t _wireType = 0;
        uint64_t _varint   = 0;
        std::string_view _bytes;
        uint32_t _fixed32 = 0;
    };

    // ---------------------------------------------------------------------------------------
    // Control messages. Each encodes to its protobuf payload and decodes from one, false for
    // malformed input; fields left at their defaults are not written.
    // ---------------------------------------------------------------------------------------

    struct VersionMessage {
        uint32_t version = kProtocolVersion;
        std::string release;
        std::string os;
        std::string osVersion;

        std::string Encode() const;
        bool Decode(std::string_view data);
    };

    struct AuthenticateMessage {
        std::string username;
        std::string password;
        std::vector<std::string> tokens;
        bool opus = true;

        std::string Encode() const;
        bool Decode(std::string_view data);
    };

    struct PingMessage {
        uint64_t timestamp  = 0;
        uint32_t good       = 0;
        uint32_t late       = 0;
        uint32_t lost       = 0;
        uint32_t resync     = 0;
        uint32_t udpPackets = 0;
        uint32_t tcpPackets = 0;
        float udpPingAvg    = 0.0f;
        float udpPingVar    = 0.0f;
        float tcpPingAvg    = 0.0f;
        float tcpPingVar    = 0.0f;

        std::string Encode() const;
        bool Decode(std::string_view data);
    };

    struct RejectMessage {
        RejectType type = RejectType::None;
        std::string reason;

        std::string Encode() const;
        bool Decode(std::string_view data);
    };

    struct ServerSyncMessage {
        uint32_t session      = 0;
        uint32_t maxBandwidth = 0;
        std::string welcomeText;
        uint64_t permissions = 0;

        std::string Encode() const;
        bool Decode(std::string_view data);
    };

    struct ChannelStateMessage {
        uint32_t channelId = 0;
        std::optional<uint32_t> parent;
        std::string name;

        std::string Encode() const;
        bool Decode(std::string_view data);
    };

    struct UserRemoveMessage {
        uint32_t session = 0;
        std::string reason;

        std::string Encode() const;
        bool Decode(std::string_view data);
    };

    // Only what a voice peer reads. A server sends a user's first state whole and later ones as the
    // fields that changed, so each is optional.
    struct UserStateMessage {
        std::optional<uint32_t> session;
        std::optional<std::string> name;
        std::optional<uint32_t> channelId;
        std::optional<bool> mute;
        std::optional<bool> deaf;
        std::optional<bool> selfMute;
        std::optional<bool> selfDeaf;

        std::string Encode() const;
        bool Decode(std::string_view data);
    };

    // All three empty asks the other end for its nonce; a key comes with both nonces.
    struct CryptSetupMessage {
        std::string key;
        std::string clientNonce;
        std::string serverNonce;

        std::string Encode() const;
        bool Decode(std::string_view data);
    };

    struct CodecVersionMessage {
        int32_t alpha    = 0;
        int32_t beta     = 0;
        bool preferAlpha = true;
        bool opus        = false;

        std::string Encode() const;
        bool Decode(std::string_view data);
    };

    // One whisper target made of explicit sessions, the only kind this side uses.
    struct VoiceTargetMessage {
        uint32_t id = 0;
        std::vector<uint32_t> sessions;

        std::string Encode() const;
        bool Decode(std::string_view data);
    };

    struct ServerConfigMessage {
        uint32_t maxBandwidth = 0;
        std::string welcomeText;
        bool allowHtml              = false;
        uint32_t messageLength      = 0;
        uint32_t imageMessageLength = 0;
        uint32_t maxUsers           = 0;

        std::string Encode() const;
        bool Decode(std::string_view data);
    };

    // A control message with its header, ready to write to the TLS stream.
    std::string FrameMessage(MessageType type, std::string_view payload);

    // Reads a header; false for a length past kMaxMessageSize.
    bool ParseMessageHeader(const uint8_t *header, MessageType &type, uint32_t &length);

    // ---------------------------------------------------------------------------------------
    // Legacy UDP voice packets. The same bytes travel inside a UDPTunnel message, unencrypted,
    // when UDP is unavailable.
    // ---------------------------------------------------------------------------------------

    // Mumble's own variable-length integer (PacketDataStream), not protobuf's: a prefix of leading
    // one bits says how many bytes follow, big-endian.
    void AppendVarint(std::vector<uint8_t> &out, uint64_t value);

    // Reads one at `offset`, advancing it; false when the data ends first or the prefix is invalid.
    bool ReadVarint(const uint8_t *data, size_t length, size_t &offset, uint64_t &value);

    inline uint8_t PacketHeader(UdpType type, uint8_t target) {
        return static_cast<uint8_t>((static_cast<uint8_t>(type) << 5) | (target & kTargetMask));
    }

    inline UdpType PacketType(uint8_t header) {
        return static_cast<UdpType>(header >> 5);
    }

    // One Opus voice packet, read in place: `opus` points into the parsed buffer.
    struct AudioPacket {
        uint8_t target      = 0;
        uint32_t session    = 0; // server->client packets only
        uint64_t sequence   = 0;
        const uint8_t *opus = nullptr;
        size_t opusLength   = 0;
        bool terminator     = false;
    };

    // Client->server: header, sequence, Opus size and data. No positional audio: the game server
    // knows where everyone stands.
    std::vector<uint8_t> BuildClientAudio(uint8_t target, uint64_t sequence, const uint8_t *opus, size_t length, bool terminator);

    // Client->server, as a server reads it. False unless it is a well-formed Opus packet.
    bool ParseClientAudio(const uint8_t *data, size_t length, AudioPacket &out);

    // Server->client, as a client reads it.
    bool ParseServerAudio(const uint8_t *data, size_t length, AudioPacket &out);

    // What a server relays for a client packet it accepted: the header retargeted, the sender's
    // session inserted after it, the rest (sequence, Opus, anything after) as received.
    std::vector<uint8_t> BuildServerAudio(uint8_t target, uint32_t session, const uint8_t *clientPacket, size_t length);

    // A UDP ping: the header and a timestamp the other end sends straight back.
    std::vector<uint8_t> BuildPing(uint64_t timestamp);
    bool ParsePing(const uint8_t *data, size_t length, uint64_t &timestamp);
} // namespace Framework::Voice::Mumble
