/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "protocol.h"

#include <algorithm>
#include <bit>
#include <cstring>

namespace Framework::Voice::Mumble {
    namespace {
        constexpr uint32_t kWireVarint  = 0;
        constexpr uint32_t kWireFixed64 = 1;
        constexpr uint32_t kWireBytes   = 2;
        constexpr uint32_t kWireFixed32 = 5;

        // A varint field read as a narrower type keeps its low bits, as protobuf does.
        uint32_t AsUint32(const ProtoReader &reader) {
            return static_cast<uint32_t>(reader.Varint());
        }

        std::string AsString(const ProtoReader &reader) {
            return std::string(reader.Bytes());
        }

        void PutBigEndian(std::string &out, uint64_t value, size_t bytes) {
            for (size_t i = bytes; i > 0; i--) {
                out.push_back(static_cast<char>((value >> ((i - 1) * 8)) & 0xFF));
            }
        }
    } // namespace

    // ---------------------------------------------------------------------------------------
    // ProtoWriter / ProtoReader
    // ---------------------------------------------------------------------------------------

    void ProtoWriter::RawVarint(uint64_t value) {
        while (value >= 0x80) {
            _data.push_back(static_cast<char>((value & 0x7F) | 0x80));
            value >>= 7;
        }
        _data.push_back(static_cast<char>(value));
    }

    void ProtoWriter::Tag(uint32_t field, uint32_t wireType) {
        RawVarint((static_cast<uint64_t>(field) << 3) | wireType);
    }

    void ProtoWriter::Varint(uint32_t field, uint64_t value) {
        Tag(field, kWireVarint);
        RawVarint(value);
    }

    void ProtoWriter::Int32(uint32_t field, int32_t value) {
        Varint(field, static_cast<uint64_t>(static_cast<int64_t>(value)));
    }

    void ProtoWriter::Bool(uint32_t field, bool value) {
        Varint(field, value ? 1 : 0);
    }

    void ProtoWriter::Bytes(uint32_t field, std::string_view data) {
        Tag(field, kWireBytes);
        RawVarint(data.size());
        _data.append(data);
    }

    void ProtoWriter::Float(uint32_t field, float value) {
        Tag(field, kWireFixed32);
        const uint32_t bits = std::bit_cast<uint32_t>(value);
        for (int i = 0; i < 4; i++) {
            _data.push_back(static_cast<char>((bits >> (i * 8)) & 0xFF));
        }
    }

    void ProtoWriter::Message(uint32_t field, const ProtoWriter &nested) {
        Bytes(field, nested.Data());
    }

    bool ProtoReader::ReadVarint(uint64_t &out) {
        out = 0;
        for (int shift = 0; shift < 64; shift += 7) {
            if (_offset >= _data.size()) {
                return false;
            }
            const uint8_t byte = static_cast<uint8_t>(_data[_offset++]);
            out |= static_cast<uint64_t>(byte & 0x7F) << shift;
            if ((byte & 0x80) == 0) {
                return true;
            }
        }
        return false;
    }

    bool ProtoReader::Next() {
        if (!_ok || _offset >= _data.size()) {
            return false;
        }

        uint64_t tag = 0;
        if (!ReadVarint(tag) || (tag >> 3) == 0 || (tag >> 3) > 0x1FFFFFFF) {
            _ok = false;
            return false;
        }
        _field    = static_cast<uint32_t>(tag >> 3);
        _wireType = static_cast<uint32_t>(tag & 0x7);
        _varint   = 0;
        _bytes    = {};
        _fixed32  = 0;

        switch (_wireType) {
        case kWireVarint:
            if (!ReadVarint(_varint)) {
                _ok = false;
            }
            break;
        case kWireFixed64:
            if (_data.size() - _offset < 8) {
                _ok = false;
                break;
            }
            for (int i = 0; i < 8; i++) {
                _varint |= static_cast<uint64_t>(static_cast<uint8_t>(_data[_offset + i])) << (i * 8);
            }
            _offset += 8;
            break;
        case kWireBytes: {
            uint64_t length = 0;
            if (!ReadVarint(length) || length > _data.size() - _offset) {
                _ok = false;
                break;
            }
            _bytes = _data.substr(_offset, static_cast<size_t>(length));
            _offset += static_cast<size_t>(length);
            break;
        }
        case kWireFixed32:
            if (_data.size() - _offset < 4) {
                _ok = false;
                break;
            }
            for (int i = 0; i < 4; i++) {
                _fixed32 |= static_cast<uint32_t>(static_cast<uint8_t>(_data[_offset + i])) << (i * 8);
            }
            _offset += 4;
            break;
        default:
            // Groups (3, 4) are not used by Mumble.proto.
            _ok = false;
            break;
        }
        return _ok;
    }

    float ProtoReader::Float() const {
        return std::bit_cast<float>(_fixed32);
    }

    // ---------------------------------------------------------------------------------------
    // Messages
    // ---------------------------------------------------------------------------------------

    std::string VersionMessage::Encode() const {
        ProtoWriter w;
        w.Varint(1, version);
        if (!release.empty()) {
            w.Bytes(2, release);
        }
        if (!os.empty()) {
            w.Bytes(3, os);
        }
        if (!osVersion.empty()) {
            w.Bytes(4, osVersion);
        }
        return w.Data();
    }

    bool VersionMessage::Decode(std::string_view data) {
        ProtoReader r(data);
        uint64_t v2 = 0;
        while (r.Next()) {
            switch (r.Field()) {
            case 1: version = AsUint32(r); break;
            case 2: release = AsString(r); break;
            case 3: os = AsString(r); break;
            case 4: osVersion = AsString(r); break;
            case 5: v2 = r.Varint(); break;
            default: break;
            }
        }
        // A 1.5 peer may send only the new encoding: (major << 48) | (minor << 32) | (patch << 16).
        if (version == 0 && v2 != 0) {
            const uint64_t major = (v2 >> 48) & 0xFFFF;
            const uint64_t minor = (v2 >> 32) & 0xFFFF;
            const uint64_t patch = std::min<uint64_t>((v2 >> 16) & 0xFFFF, 0xFF);
            version              = static_cast<uint32_t>((major << 16) | (std::min<uint64_t>(minor, 0xFF) << 8) | patch);
        }
        return r.Ok();
    }

    std::string AuthenticateMessage::Encode() const {
        ProtoWriter w;
        w.Bytes(1, username);
        if (!password.empty()) {
            w.Bytes(2, password);
        }
        for (const std::string &token : tokens) {
            w.Bytes(3, token);
        }
        w.Bool(5, opus);
        return w.Data();
    }

    bool AuthenticateMessage::Decode(std::string_view data) {
        ProtoReader r(data);
        opus = false;
        while (r.Next()) {
            switch (r.Field()) {
            case 1: username = AsString(r); break;
            case 2: password = AsString(r); break;
            case 3: tokens.push_back(AsString(r)); break;
            case 5: opus = r.Varint() != 0; break;
            default: break;
            }
        }
        return r.Ok();
    }

    std::string PingMessage::Encode() const {
        ProtoWriter w;
        w.Varint(1, timestamp);
        w.Varint(2, good);
        w.Varint(3, late);
        w.Varint(4, lost);
        w.Varint(5, resync);
        w.Varint(6, udpPackets);
        w.Varint(7, tcpPackets);
        w.Float(8, udpPingAvg);
        w.Float(9, udpPingVar);
        w.Float(10, tcpPingAvg);
        w.Float(11, tcpPingVar);
        return w.Data();
    }

    bool PingMessage::Decode(std::string_view data) {
        ProtoReader r(data);
        while (r.Next()) {
            switch (r.Field()) {
            case 1: timestamp = r.Varint(); break;
            case 2: good = AsUint32(r); break;
            case 3: late = AsUint32(r); break;
            case 4: lost = AsUint32(r); break;
            case 5: resync = AsUint32(r); break;
            case 6: udpPackets = AsUint32(r); break;
            case 7: tcpPackets = AsUint32(r); break;
            case 8: udpPingAvg = r.Float(); break;
            case 9: udpPingVar = r.Float(); break;
            case 10: tcpPingAvg = r.Float(); break;
            case 11: tcpPingVar = r.Float(); break;
            default: break;
            }
        }
        return r.Ok();
    }

    std::string RejectMessage::Encode() const {
        ProtoWriter w;
        w.Varint(1, static_cast<uint32_t>(type));
        if (!reason.empty()) {
            w.Bytes(2, reason);
        }
        return w.Data();
    }

    bool RejectMessage::Decode(std::string_view data) {
        ProtoReader r(data);
        while (r.Next()) {
            switch (r.Field()) {
            case 1: type = static_cast<RejectType>(AsUint32(r)); break;
            case 2: reason = AsString(r); break;
            default: break;
            }
        }
        return r.Ok();
    }

    std::string ServerSyncMessage::Encode() const {
        ProtoWriter w;
        w.Varint(1, session);
        w.Varint(2, maxBandwidth);
        if (!welcomeText.empty()) {
            w.Bytes(3, welcomeText);
        }
        w.Varint(4, permissions);
        return w.Data();
    }

    bool ServerSyncMessage::Decode(std::string_view data) {
        ProtoReader r(data);
        while (r.Next()) {
            switch (r.Field()) {
            case 1: session = AsUint32(r); break;
            case 2: maxBandwidth = AsUint32(r); break;
            case 3: welcomeText = AsString(r); break;
            case 4: permissions = r.Varint(); break;
            default: break;
            }
        }
        return r.Ok();
    }

    std::string ChannelStateMessage::Encode() const {
        ProtoWriter w;
        w.Varint(1, channelId);
        if (parent) {
            w.Varint(2, *parent);
        }
        w.Bytes(3, name);
        return w.Data();
    }

    bool ChannelStateMessage::Decode(std::string_view data) {
        ProtoReader r(data);
        while (r.Next()) {
            switch (r.Field()) {
            case 1: channelId = AsUint32(r); break;
            case 2: parent = AsUint32(r); break;
            case 3: name = AsString(r); break;
            default: break;
            }
        }
        return r.Ok();
    }

    std::string UserRemoveMessage::Encode() const {
        ProtoWriter w;
        w.Varint(1, session);
        if (!reason.empty()) {
            w.Bytes(3, reason);
        }
        return w.Data();
    }

    bool UserRemoveMessage::Decode(std::string_view data) {
        ProtoReader r(data);
        while (r.Next()) {
            switch (r.Field()) {
            case 1: session = AsUint32(r); break;
            case 3: reason = AsString(r); break;
            default: break;
            }
        }
        return r.Ok();
    }

    std::string UserStateMessage::Encode() const {
        ProtoWriter w;
        if (session) {
            w.Varint(1, *session);
        }
        if (name) {
            w.Bytes(3, *name);
        }
        if (channelId) {
            w.Varint(5, *channelId);
        }
        if (mute) {
            w.Bool(6, *mute);
        }
        if (deaf) {
            w.Bool(7, *deaf);
        }
        if (selfMute) {
            w.Bool(9, *selfMute);
        }
        if (selfDeaf) {
            w.Bool(10, *selfDeaf);
        }
        return w.Data();
    }

    bool UserStateMessage::Decode(std::string_view data) {
        ProtoReader r(data);
        while (r.Next()) {
            switch (r.Field()) {
            case 1: session = AsUint32(r); break;
            case 3: name = AsString(r); break;
            case 5: channelId = AsUint32(r); break;
            case 6: mute = r.Varint() != 0; break;
            case 7: deaf = r.Varint() != 0; break;
            case 9: selfMute = r.Varint() != 0; break;
            case 10: selfDeaf = r.Varint() != 0; break;
            default: break;
            }
        }
        return r.Ok();
    }

    std::string CryptSetupMessage::Encode() const {
        ProtoWriter w;
        if (!key.empty()) {
            w.Bytes(1, key);
        }
        if (!clientNonce.empty()) {
            w.Bytes(2, clientNonce);
        }
        if (!serverNonce.empty()) {
            w.Bytes(3, serverNonce);
        }
        return w.Data();
    }

    bool CryptSetupMessage::Decode(std::string_view data) {
        ProtoReader r(data);
        while (r.Next()) {
            switch (r.Field()) {
            case 1: key = AsString(r); break;
            case 2: clientNonce = AsString(r); break;
            case 3: serverNonce = AsString(r); break;
            default: break;
            }
        }
        return r.Ok();
    }

    std::string CodecVersionMessage::Encode() const {
        ProtoWriter w;
        w.Int32(1, alpha);
        w.Int32(2, beta);
        w.Bool(3, preferAlpha);
        w.Bool(4, opus);
        return w.Data();
    }

    bool CodecVersionMessage::Decode(std::string_view data) {
        ProtoReader r(data);
        while (r.Next()) {
            switch (r.Field()) {
            case 1: alpha = static_cast<int32_t>(r.Varint()); break;
            case 2: beta = static_cast<int32_t>(r.Varint()); break;
            case 3: preferAlpha = r.Varint() != 0; break;
            case 4: opus = r.Varint() != 0; break;
            default: break;
            }
        }
        return r.Ok();
    }

    std::string VoiceTargetMessage::Encode() const {
        ProtoWriter target;
        for (const uint32_t session : sessions) {
            target.Varint(1, session);
        }
        ProtoWriter w;
        w.Varint(1, id);
        w.Message(2, target);
        return w.Data();
    }

    bool VoiceTargetMessage::Decode(std::string_view data) {
        ProtoReader r(data);
        while (r.Next()) {
            if (r.Field() == 1) {
                id = AsUint32(r);
                continue;
            }
            if (r.Field() != 2 || r.WireType() != kWireBytes) {
                continue;
            }
            ProtoReader target(r.Bytes());
            while (target.Next()) {
                if (target.Field() != 1) {
                    continue;
                }
                // repeated uint32: written unpacked here, but a peer may pack it.
                if (target.WireType() == kWireVarint) {
                    sessions.push_back(static_cast<uint32_t>(target.Varint()));
                    continue;
                }
                const std::string_view packed = target.Bytes();
                size_t offset                 = 0;
                while (offset < packed.size()) {
                    uint64_t value = 0;
                    int shift      = 0;
                    bool done      = false;
                    while (offset < packed.size() && shift < 64) {
                        const uint8_t byte = static_cast<uint8_t>(packed[offset++]);
                        value |= static_cast<uint64_t>(byte & 0x7F) << shift;
                        shift += 7;
                        if ((byte & 0x80) == 0) {
                            done = true;
                            break;
                        }
                    }
                    if (!done) {
                        return false;
                    }
                    sessions.push_back(static_cast<uint32_t>(value));
                }
            }
            if (!target.Ok()) {
                return false;
            }
        }
        return r.Ok();
    }

    std::string ServerConfigMessage::Encode() const {
        ProtoWriter w;
        w.Varint(1, maxBandwidth);
        if (!welcomeText.empty()) {
            w.Bytes(2, welcomeText);
        }
        w.Bool(3, allowHtml);
        w.Varint(4, messageLength);
        w.Varint(5, imageMessageLength);
        if (maxUsers != 0) {
            w.Varint(6, maxUsers);
        }
        return w.Data();
    }

    bool ServerConfigMessage::Decode(std::string_view data) {
        ProtoReader r(data);
        while (r.Next()) {
            switch (r.Field()) {
            case 1: maxBandwidth = AsUint32(r); break;
            case 2: welcomeText = AsString(r); break;
            case 3: allowHtml = r.Varint() != 0; break;
            case 4: messageLength = AsUint32(r); break;
            case 5: imageMessageLength = AsUint32(r); break;
            case 6: maxUsers = AsUint32(r); break;
            default: break;
            }
        }
        return r.Ok();
    }

    std::string FrameMessage(MessageType type, std::string_view payload) {
        std::string out;
        out.reserve(kMessageHeaderSize + payload.size());
        PutBigEndian(out, static_cast<uint16_t>(type), 2);
        PutBigEndian(out, static_cast<uint32_t>(payload.size()), 4);
        out.append(payload);
        return out;
    }

    bool ParseMessageHeader(const uint8_t *header, MessageType &type, uint32_t &length) {
        type   = static_cast<MessageType>((static_cast<uint16_t>(header[0]) << 8) | header[1]);
        length = (static_cast<uint32_t>(header[2]) << 24) | (static_cast<uint32_t>(header[3]) << 16) | (static_cast<uint32_t>(header[4]) << 8) | header[5];
        return length <= kMaxMessageSize;
    }

    // ---------------------------------------------------------------------------------------
    // UDP voice packets
    // ---------------------------------------------------------------------------------------

    void AppendVarint(std::vector<uint8_t> &out, uint64_t value) {
        // Negative numbers have an encoding of their own; nothing here sends one, so they are not written.
        if (value < 0x80) {
            out.push_back(static_cast<uint8_t>(value));
        }
        else if (value < 0x4000) {
            out.push_back(static_cast<uint8_t>((value >> 8) | 0x80));
            out.push_back(static_cast<uint8_t>(value & 0xFF));
        }
        else if (value < 0x200000) {
            out.push_back(static_cast<uint8_t>((value >> 16) | 0xC0));
            out.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
            out.push_back(static_cast<uint8_t>(value & 0xFF));
        }
        else if (value < 0x10000000) {
            out.push_back(static_cast<uint8_t>((value >> 24) | 0xE0));
            out.push_back(static_cast<uint8_t>((value >> 16) & 0xFF));
            out.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
            out.push_back(static_cast<uint8_t>(value & 0xFF));
        }
        else if (value < 0x100000000ULL) {
            out.push_back(0xF0);
            for (int shift = 24; shift >= 0; shift -= 8) {
                out.push_back(static_cast<uint8_t>((value >> shift) & 0xFF));
            }
        }
        else {
            out.push_back(0xF4);
            for (int shift = 56; shift >= 0; shift -= 8) {
                out.push_back(static_cast<uint8_t>((value >> shift) & 0xFF));
            }
        }
    }

    bool ReadVarint(const uint8_t *data, size_t length, size_t &offset, uint64_t &value) {
        const auto next = [&](uint64_t &byte) {
            if (offset >= length) {
                return false;
            }
            byte = data[offset++];
            return true;
        };
        const auto bytes = [&](size_t count, uint64_t initial) {
            value = initial;
            for (size_t i = 0; i < count; i++) {
                uint64_t byte = 0;
                if (!next(byte)) {
                    return false;
                }
                value = (value << 8) | byte;
            }
            return true;
        };

        uint64_t v = 0;
        if (!next(v)) {
            return false;
        }

        if ((v & 0x80) == 0x00) {
            value = v & 0x7F;
            return true;
        }
        if ((v & 0xC0) == 0x80) {
            return bytes(1, v & 0x3F);
        }
        if ((v & 0xF0) == 0xF0) {
            switch (v & 0xFC) {
            case 0xF0: return bytes(4, 0);
            case 0xF4: return bytes(8, 0);
            case 0xF8: {
                // The negated value is itself a varint, but never another negative one: refusing that
                // keeps a run of 0xF8 bytes from recursing once per byte of a tunnelled packet.
                if (offset < length && (data[offset] & 0xF8) == 0xF8) {
                    return false;
                }
                uint64_t inner = 0;
                if (!ReadVarint(data, length, offset, inner)) {
                    return false;
                }
                value = ~inner;
                return true;
            }
            case 0xFC: value = ~(v & 0x03); return true;
            default: return false;
            }
        }
        if ((v & 0xF0) == 0xE0) {
            return bytes(3, v & 0x0F);
        }
        if ((v & 0xE0) == 0xC0) {
            return bytes(2, v & 0x1F);
        }
        return false;
    }

    std::vector<uint8_t> BuildClientAudio(uint8_t target, uint64_t sequence, const uint8_t *opus, size_t length, bool terminator) {
        std::vector<uint8_t> out;
        out.reserve(length + 16);
        out.push_back(PacketHeader(UdpType::Opus, target));
        AppendVarint(out, sequence);
        AppendVarint(out, (length & kOpusSizeMask) | (terminator ? kOpusTerminator : 0));
        out.insert(out.end(), opus, opus + length);
        return out;
    }

    namespace {
        // Sequence, Opus size and data from `offset` on; anything after the frame is positional
        // audio, which is allowed but not read.
        bool ParseAudioBody(const uint8_t *data, size_t length, size_t offset, AudioPacket &out) {
            uint64_t sizeHeader = 0;
            if (!ReadVarint(data, length, offset, out.sequence) || !ReadVarint(data, length, offset, sizeHeader)) {
                return false;
            }
            const size_t opusLength = static_cast<size_t>(sizeHeader & kOpusSizeMask);
            if (opusLength > kMaxOpusPacketSize || opusLength > length - offset) {
                return false;
            }
            out.terminator = (sizeHeader & kOpusTerminator) != 0;
            out.opus       = data + offset;
            out.opusLength = opusLength;
            return true;
        }
    } // namespace

    bool ParseClientAudio(const uint8_t *data, size_t length, AudioPacket &out) {
        if (length < 1 || PacketType(data[0]) != UdpType::Opus) {
            return false;
        }
        out        = {};
        out.target = data[0] & kTargetMask;
        return ParseAudioBody(data, length, 1, out);
    }

    bool ParseServerAudio(const uint8_t *data, size_t length, AudioPacket &out) {
        if (length < 1 || PacketType(data[0]) != UdpType::Opus) {
            return false;
        }
        out              = {};
        out.target       = data[0] & kTargetMask;
        size_t offset    = 1;
        uint64_t session = 0;
        if (!ReadVarint(data, length, offset, session) || session > UINT32_MAX) {
            return false;
        }
        out.session = static_cast<uint32_t>(session);
        return ParseAudioBody(data, length, offset, out);
    }

    std::vector<uint8_t> BuildServerAudio(uint8_t target, uint32_t session, const uint8_t *clientPacket, size_t length) {
        std::vector<uint8_t> out;
        out.reserve(length + 6);
        out.push_back(PacketHeader(PacketType(clientPacket[0]), target));
        AppendVarint(out, session);
        out.insert(out.end(), clientPacket + 1, clientPacket + length);
        return out;
    }

    std::vector<uint8_t> BuildPing(uint64_t timestamp) {
        std::vector<uint8_t> out;
        out.push_back(PacketHeader(UdpType::Ping, 0));
        AppendVarint(out, timestamp);
        return out;
    }

    bool ParsePing(const uint8_t *data, size_t length, uint64_t &timestamp) {
        if (length < 2 || PacketType(data[0]) != UdpType::Ping) {
            return false;
        }
        size_t offset = 1;
        return ReadVarint(data, length, offset, timestamp);
    }
} // namespace Framework::Voice::Mumble
