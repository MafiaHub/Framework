/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

// Ahead of everything else: on Windows Asio brings winsock2.h, which has to come before windows.h.
#include <asio/executor_work_guard.hpp>
#include <asio/io_context.hpp>
#include <asio/ip/tcp.hpp>
#include <asio/ip/udp.hpp>
#include <asio/post.hpp>
#include <asio/read.hpp>
#include <asio/ssl.hpp>
#include <asio/steady_timer.hpp>
#include <asio/write.hpp>

#include "mumble_server.h"

#include "voice/mumble/crypt_state.h"
#include "voice/mumble/protocol.h"

#include <logging/logger.h>
#include <utils/crypto.h>
#include <utils/token_bucket.h>

#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <thread>

namespace Framework::Voice {
    namespace {
        using CryptState  = Mumble::CryptState;
        using MessageType = Mumble::MessageType;

        // A client that has not authenticated in this long is dropped, as is one silent for 30s:
        // Mumble clients ping every 5s.
        constexpr int64_t kAuthTimeoutMs = 10000;
        constexpr int64_t kIdleTimeoutMs = 30000;
        // UDP counts as working for a client while something arrived from it over UDP this recently.
        constexpr int64_t kUdpAliveMs = 12000;
        // A client that tunnelled voice this recently is not receiving UDP either: answer in kind.
        constexpr int64_t kTunnelPreferredMs = 5000;
        // Voice waits in a client's TLS queue behind at most this much, else that copy is dropped; a
        // client whose control queue passes the second is too slow to keep.
        constexpr size_t kMaxQueuedVoiceBytes = 64 * 1024;
        constexpr size_t kMaxQueuedBytes      = 4 * 1024 * 1024;
        // Voice packets one talker may send: a Mumble client at 10ms frames sends 100 a second.
        constexpr double kVoiceRate  = 120.0;
        constexpr double kVoiceBurst = 60.0;
        // Connections held at once, authenticated or not.
        constexpr size_t kMaxConnections = 4096;
        // Unauthenticated peers only send Version and Authenticate: cap their message size and
        // bound total in-flight receive buffers across all connections before allocating.
        constexpr uint32_t kMaxUnauthMessageSize = 8 * 1024;
        constexpr size_t kMaxTotalReceiveBytes   = 32 * 1024 * 1024;
        // What the one channel lets a user do: traverse, enter, speak, whisper.
        constexpr uint64_t kChannelPermissions = 0x2 | 0x4 | 0x8 | 0x100;

        int64_t NowMs() {
            return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        }

        std::string CertificateSha256(X509 *cert) {
            unsigned char *der = nullptr;
            const int length   = i2d_X509(cert, &der);
            std::string digest;
            if (length > 0) {
                digest = Utils::Crypto::Sha256Hex(der, static_cast<size_t>(length));
                std::transform(digest.begin(), digest.end(), digest.begin(), [](unsigned char c) {
                    return static_cast<char>(std::tolower(c));
                });
            }
            OPENSSL_free(der);
            return digest;
        }

        // A self-signed ECDSA P-256 certificate, valid for ten years. Clients pin it by fingerprint,
        // so neither its name nor its issuer matters.
        bool MakeSelfSignedCertificate(SSL_CTX *ctx, std::string &fingerprint, std::string &error) {
            EVP_PKEY *key = EVP_EC_gen("P-256");
            X509 *cert    = X509_new();
            bool ok       = key != nullptr && cert != nullptr;
            if (ok) {
                uint8_t serial[8] {};
                Utils::Crypto::RandomBytes(serial, sizeof(serial));
                uint64_t value = 0;
                for (const uint8_t byte : serial) {
                    value = (value << 8) | byte;
                }
                ASN1_INTEGER_set_uint64(X509_get_serialNumber(cert), value & 0x7FFFFFFFFFFFFFFFULL);
                X509_set_version(cert, 2);
                X509_gmtime_adj(X509_getm_notBefore(cert), -24 * 3600);
                X509_gmtime_adj(X509_getm_notAfter(cert), 10L * 365 * 24 * 3600);
                X509_set_pubkey(cert, key);
                X509_NAME *name = X509_get_subject_name(cert);
                X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char *>("MafiaHub Framework voice"), -1, -1, 0);
                X509_set_issuer_name(cert, name);
                ok = X509_sign(cert, key, EVP_sha256()) > 0 && SSL_CTX_use_certificate(ctx, cert) == 1 && SSL_CTX_use_PrivateKey(ctx, key) == 1;
            }
            if (ok) {
                fingerprint = CertificateSha256(cert);
            }
            else {
                error = "could not generate a voice certificate";
            }
            X509_free(cert);
            EVP_PKEY_free(key);
            return ok;
        }
    } // namespace

    struct MumbleServer::Impl {
        using TlsStream = asio::ssl::stream<asio::ip::tcp::socket>;

        struct Client {
            Client(asio::ip::tcp::socket socket, asio::ssl::context &context): tls(std::move(socket), context) {}

            TlsStream tls;
            uint32_t session     = 0;
            uint64_t guid        = 0;
            bool authenticated   = false;
            bool closed          = false;
            bool closeAfterWrite = false;
            asio::ip::address address;
            std::optional<asio::ip::udp::endpoint> udpEndpoint;
            int64_t connectedMs       = 0;
            int64_t lastMessageMs     = 0;
            int64_t lastUdpMs         = 0;
            int64_t lastTunnelVoiceMs = 0;
            // Whether the client's own Ping says our UDP reaches it: its decrypt count grew since the
            // last one while we were echoing its UDP pings.
            bool udpDownOk           = true;
            bool udpConfirmed        = false;
            uint32_t reportedGood    = 0;
            uint32_t echoedSincePing = 0;
            CryptState crypt;
            Utils::TokenBucket voiceRate {kVoiceRate, kVoiceBurst};
            std::array<uint8_t, Mumble::kMessageHeaderSize> header {};
            std::string body;
            size_t receiveReserved = 0;
            std::deque<std::shared_ptr<const std::string>> writes;
            size_t queuedBytes = 0;
            bool writing       = false;
        };
        using ClientPtr = std::shared_ptr<Client>;

        // Declared first, destroyed last.
        asio::io_context io;
        std::optional<asio::executor_work_guard<asio::io_context::executor_type>> work;
        asio::ssl::context ssl {asio::ssl::context::tls_server};
        asio::ip::tcp::acceptor acceptor {io};
        asio::ip::udp::socket udp {io};
        asio::steady_timer sweepTimer {io};
        std::thread thread;

        MumbleServerConfig config;
        MumbleServerHooks hooks;
        std::string certificateSha256;
        uint16_t port = 0;

        // The server's thread only.
        std::unordered_map<uint32_t, ClientPtr> clients;
        std::unordered_map<uint64_t, ClientPtr> byGuid;
        std::map<asio::ip::udp::endpoint, ClientPtr> byEndpoint;
        uint32_t nextSession      = 1;
        size_t authenticatedCount = 0;
        size_t totalReceiveBytes  = 0;
        asio::ip::udp::endpoint udpFrom;
        std::array<uint8_t, 2048> udpBuffer {};
        std::array<uint8_t, 2048> plainBuffer {};
        std::array<uint8_t, Mumble::kMaxUdpPacketSize + CryptState::kHeaderSize + 16> sendBuffer {};

        std::atomic<bool> running {false};
        std::atomic<bool> drained {false};
        std::atomic<uint64_t> clientCount {0};
        std::atomic<uint64_t> voiceIn {0};
        std::atomic<uint64_t> voiceOutUdp {0};
        std::atomic<uint64_t> voiceOutTunnel {0};
        std::atomic<uint64_t> voiceDropped {0};
        std::atomic<uint64_t> udpBytesIn {0};
        std::atomic<uint64_t> udpBytesOut {0};
        std::atomic<uint64_t> tcpBytesIn {0};
        std::atomic<uint64_t> tcpBytesOut {0};
        std::atomic<uint64_t> decryptFailures {0};
        std::atomic<uint64_t> udpConfirmedClients {0};

        uint32_t NextSession() {
            while (nextSession == 0 || clients.contains(nextSession)) {
                nextSession++;
            }
            return nextSession++;
        }

        void Accept() {
            acceptor.async_accept([this](const std::error_code &ec, asio::ip::tcp::socket socket) {
                if (!acceptor.is_open()) {
                    return;
                }
                if (!ec) {
                    OnAccepted(std::move(socket));
                }
                Accept();
            });
        }

        void OnAccepted(asio::ip::tcp::socket socket) {
            std::error_code ignored;
            if (clients.size() >= kMaxConnections) {
                socket.close(ignored);
                return;
            }
            const asio::ip::address address = socket.remote_endpoint(ignored).address();
            socket.set_option(asio::ip::tcp::no_delay(true), ignored);

            auto client              = std::make_shared<Client>(std::move(socket), ssl);
            client->session          = NextSession();
            client->address          = address;
            client->connectedMs      = NowMs();
            client->lastMessageMs    = client->connectedMs;
            clients[client->session] = client;
            clientCount              = clients.size();

            client->tls.async_handshake(asio::ssl::stream_base::server, [this, client](const std::error_code &ec) {
                if (client->closed) {
                    return;
                }
                if (ec) {
                    Close(client);
                    return;
                }
                Mumble::VersionMessage version;
                version.release = "MafiaHub Framework";
                Send(client, Mumble::FrameMessage(MessageType::Version, version.Encode()));
                ReadHeader(client);
            });
        }

        void ReadHeader(const ClientPtr &client) {
            asio::async_read(client->tls, asio::buffer(client->header), [this, client](const std::error_code &ec, size_t) {
                if (client->closed) {
                    return;
                }
                MessageType type {};
                uint32_t length = 0;
                if (ec || !Mumble::ParseMessageHeader(client->header.data(), type, length)) {
                    Close(client);
                    return;
                }
                const uint32_t limit = client->authenticated ? Mumble::kMaxMessageSize : kMaxUnauthMessageSize;
                if (length > limit || !ReserveReceive(*client, length)) {
                    Close(client);
                    return;
                }
                client->body.resize(length);
                if (length == 0) {
                    OnMessage(client, type);
                    return;
                }
                asio::async_read(client->tls, asio::buffer(client->body), [this, client, type](const std::error_code &ec, size_t) {
                    if (client->closed) {
                        return;
                    }
                    if (ec) {
                        Close(client);
                        return;
                    }
                    OnMessage(client, type);
                });
            });
        }

        bool ReserveReceive(Client &client, size_t bytes) {
            if (bytes > client.receiveReserved && (bytes - client.receiveReserved) > (kMaxTotalReceiveBytes - totalReceiveBytes)) {
                return false;
            }
            totalReceiveBytes      = totalReceiveBytes - client.receiveReserved + bytes;
            client.receiveReserved = bytes;
            return true;
        }

        void ReleaseReceive(Client &client, bool shrink) {
            totalReceiveBytes -= client.receiveReserved;
            client.receiveReserved = 0;
            client.body.clear();
            if (shrink || client.body.capacity() > kMaxUnauthMessageSize) {
                std::string().swap(client.body);
            }
        }

        void SetUdpConfirmed(Client &client, bool confirmed) {
            if (client.udpConfirmed == confirmed) {
                return;
            }
            client.udpConfirmed = confirmed;
            if (confirmed) {
                udpConfirmedClients++;
            }
            else {
                udpConfirmedClients--;
            }
        }

        void OnMessage(const ClientPtr &client, MessageType type) {
            tcpBytesIn += Mumble::kMessageHeaderSize + client->body.size();
            client->lastMessageMs = NowMs();
            Dispatch(client, type);
            ReleaseReceive(*client, client->closed);
            if (!client->closed) {
                ReadHeader(client);
            }
        }

        void Dispatch(const ClientPtr &client, MessageType type) {
            const std::string &body = client->body;
            switch (type) {
            case MessageType::Authenticate: {
                Mumble::AuthenticateMessage message;
                if (message.Decode(body)) {
                    Authenticate(client, message);
                }
                break;
            }
            case MessageType::Ping: {
                Mumble::PingMessage message;
                if (!message.Decode(body)) {
                    break;
                }
                // A client whose decrypt count did not move while we echoed its UDP pings is not
                // receiving our UDP, however well its own reaches us.
                if (client->echoedSincePing > 0) {
                    client->udpDownOk = message.good > client->reportedGood;
                }
                client->reportedGood    = message.good;
                client->echoedSincePing = 0;
                SetUdpConfirmed(*client, client->authenticated && client->udpEndpoint.has_value() && client->udpDownOk && client->reportedGood > 0);

                Mumble::PingMessage reply;
                reply.timestamp           = message.timestamp;
                const CryptState::Stats s = client->crypt.GetStats();
                reply.good                = s.good;
                reply.late                = s.late;
                reply.lost                = s.lost;
                reply.resync              = s.resync;
                Send(client, Mumble::FrameMessage(MessageType::Ping, reply.Encode()));
                break;
            }
            case MessageType::CryptSetup: {
                if (!client->authenticated) {
                    break;
                }
                Mumble::CryptSetupMessage message;
                if (!message.Decode(body)) {
                    break;
                }
                if (message.clientNonce.size() == CryptState::kBlockSize) {
                    if (client->crypt.SetDecryptNonce(message.clientNonce)) {
                        client->crypt.CountResync();
                    }
                }
                else if (message.clientNonce.empty()) {
                    Mumble::CryptSetupMessage reply;
                    reply.serverNonce = client->crypt.GetEncryptNonce();
                    Send(client, Mumble::FrameMessage(MessageType::CryptSetup, reply.Encode()));
                }
                break;
            }
            case MessageType::UDPTunnel: OnVoice(client, reinterpret_cast<const uint8_t *>(body.data()), body.size(), false); break;
            default:
                // Version, user state (self-mute and the like), voice targets, permission queries and
                // text change nothing here: routing is the game server's.
                break;
            }
        }

        void Reject(const ClientPtr &client, Mumble::RejectType type, const std::string &reason) {
            Mumble::RejectMessage message;
            message.type   = type;
            message.reason = reason;
            Send(client, Mumble::FrameMessage(MessageType::Reject, message.Encode()));
            client->closeAfterWrite = true;
        }

        static Mumble::UserStateMessage UserStateOf(const Client &client) {
            Mumble::UserStateMessage state;
            state.session   = client.session;
            state.name      = std::to_string(client.guid);
            state.channelId = 0;
            return state;
        }

        void Authenticate(const ClientPtr &client, const Mumble::AuthenticateMessage &message) {
            if (client->authenticated) {
                return;
            }
            const uint64_t guid = hooks.authenticate ? hooks.authenticate(message.password, message.tokens) : 0;
            if (guid == 0) {
                Reject(client, Mumble::RejectType::WrongServerPassword, "This voice token is not valid. Rejoin the game server for a new one.");
                return;
            }
            if (config.maxUsers != 0 && authenticatedCount >= config.maxUsers && !byGuid.contains(guid)) {
                Reject(client, Mumble::RejectType::ServerFull, "The voice server is full.");
                return;
            }
            // One voice connection per player: a reconnect replaces the one it left behind.
            if (const auto previous = byGuid.find(guid); previous != byGuid.end()) {
                Close(ClientPtr(previous->second));
            }
            if (!client->crypt.GenerateKey()) {
                Reject(client, Mumble::RejectType::None, "The voice server could not set up encryption.");
                return;
            }

            client->guid          = guid;
            client->authenticated = true;
            byGuid[guid]          = client;
            authenticatedCount++;

            Mumble::CryptSetupMessage crypt;
            crypt.key         = client->crypt.GetKey();
            crypt.clientNonce = client->crypt.GetDecryptNonce();
            crypt.serverNonce = client->crypt.GetEncryptNonce();
            Send(client, Mumble::FrameMessage(MessageType::CryptSetup, crypt.Encode()));

            Mumble::CodecVersionMessage codec;
            codec.alpha       = Mumble::kCeltAlphaVersion;
            codec.beta        = 0;
            codec.preferAlpha = true;
            codec.opus        = true;
            Send(client, Mumble::FrameMessage(MessageType::CodecVersion, codec.Encode()));

            Mumble::ChannelStateMessage channel;
            channel.channelId = 0;
            channel.name      = "Root";
            Send(client, Mumble::FrameMessage(MessageType::ChannelState, channel.Encode()));

            // Everyone already here, then the newcomer to everyone, themselves included: clients key
            // the speakers they hear by these names.
            std::vector<ClientPtr> peers;
            peers.reserve(clients.size());
            for (const auto &[session, other] : clients) {
                if (other != client && other->authenticated) {
                    peers.push_back(other);
                }
            }
            for (const ClientPtr &other : peers) {
                if (client->closed) {
                    return;
                }
                Send(client, Mumble::FrameMessage(MessageType::UserState, UserStateOf(*other).Encode()));
            }
            if (client->closed) {
                return;
            }
            Broadcast(Mumble::FrameMessage(MessageType::UserState, UserStateOf(*client).Encode()));

            Mumble::ServerSyncMessage sync;
            sync.session      = client->session;
            sync.maxBandwidth = config.maxBandwidth;
            sync.welcomeText  = config.welcomeText;
            sync.permissions  = kChannelPermissions;
            Send(client, Mumble::FrameMessage(MessageType::ServerSync, sync.Encode()));

            Mumble::ServerConfigMessage serverConfig;
            serverConfig.maxBandwidth = config.maxBandwidth;
            serverConfig.welcomeText  = config.welcomeText;
            serverConfig.allowHtml    = false;
            serverConfig.maxUsers     = config.maxUsers;
            Send(client, Mumble::FrameMessage(MessageType::ServerConfig, serverConfig.Encode()));

            Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->debug("Voice: player {} joined the Mumble server as session {}", guid, client->session);
        }

        void Broadcast(std::string frame) {
            const auto shared = std::make_shared<const std::string>(std::move(frame));
            std::vector<ClientPtr> targets;
            targets.reserve(clients.size());
            for (const auto &[session, client] : clients) {
                if (client->authenticated) {
                    targets.push_back(client);
                }
            }
            for (const ClientPtr &client : targets) {
                Send(client, shared);
            }
        }

        void Send(const ClientPtr &client, std::string frame) {
            Send(client, std::make_shared<const std::string>(std::move(frame)));
        }

        void Send(const ClientPtr &client, const std::shared_ptr<const std::string> &frame) {
            if (client->closed) {
                return;
            }
            client->queuedBytes += frame->size();
            if (client->queuedBytes > kMaxQueuedBytes) {
                Close(client);
                return;
            }
            client->writes.push_back(frame);
            if (!client->writing) {
                WriteNext(client);
            }
        }

        void WriteNext(const ClientPtr &client) {
            if (client->closed) {
                return;
            }
            if (client->writes.empty()) {
                client->writing = false;
                if (client->closeAfterWrite) {
                    Close(client);
                }
                return;
            }
            client->writing = true;
            asio::async_write(client->tls, asio::buffer(*client->writes.front()), [this, client](const std::error_code &ec, size_t written) {
                if (client->closed) {
                    return;
                }
                if (ec) {
                    Close(client);
                    return;
                }
                tcpBytesOut += written;
                client->queuedBytes -= client->writes.front()->size();
                client->writes.pop_front();
                WriteNext(client);
            });
        }

        void Close(const ClientPtr &client) {
            if (client->closed) {
                return;
            }
            client->closed = true;
            SetUdpConfirmed(*client, false);
            ReleaseReceive(*client, true);
            std::error_code ignored;
            client->tls.lowest_layer().close(ignored);
            clients.erase(client->session);
            clientCount = clients.size();
            if (client->udpEndpoint) {
                const auto it = byEndpoint.find(*client->udpEndpoint);
                if (it != byEndpoint.end() && it->second == client) {
                    byEndpoint.erase(it);
                }
            }
            if (client->authenticated) {
                authenticatedCount--;
                const auto it = byGuid.find(client->guid);
                if (it != byGuid.end() && it->second == client) {
                    byGuid.erase(it);
                }
                Mumble::UserRemoveMessage removed;
                removed.session = client->session;
                Broadcast(Mumble::FrameMessage(MessageType::UserRemove, removed.Encode()));
                Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->debug("Voice: player {} left the Mumble server", client->guid);
            }
        }

        void ReceiveUdp() {
            udp.async_receive_from(asio::buffer(udpBuffer), udpFrom, [this](const std::error_code &ec, size_t length) {
                if (!udp.is_open() || ec == asio::error::operation_aborted) {
                    return;
                }
                if (!ec) {
                    OnDatagram(length);
                }
                ReceiveUdp();
            });
        }

        void OnDatagram(size_t length) {
            udpBytesIn += length;
            if (length <= CryptState::kHeaderSize) {
                return;
            }
            const size_t plainLength = length - CryptState::kHeaderSize;

            ClientPtr client;
            if (const auto it = byEndpoint.find(udpFrom); it != byEndpoint.end()) {
                if (!it->second->crypt.Decrypt(udpBuffer.data(), length, plainBuffer.data())) {
                    decryptFailures++;
                    return;
                }
                client = it->second;
            }
            else {
                // A new address: whichever client from that host it decrypts for sent it. A failed
                // attempt leaves that client's state untouched.
                for (const auto &[session, candidate] : clients) {
                    if (!candidate->authenticated || candidate->address != udpFrom.address()) {
                        continue;
                    }
                    if (candidate->crypt.Decrypt(udpBuffer.data(), length, plainBuffer.data())) {
                        client = candidate;
                        break;
                    }
                }
                if (client == nullptr) {
                    decryptFailures++;
                    return;
                }
                if (client->udpEndpoint) {
                    byEndpoint.erase(*client->udpEndpoint);
                }
                client->udpEndpoint = udpFrom;
                byEndpoint[udpFrom] = client;
            }

            client->lastUdpMs = NowMs();
            OnVoice(client, plainBuffer.data(), plainLength, true);
        }

        bool UseUdp(const Client &client, int64_t nowMs) const {
            return client.udpEndpoint.has_value() && client.udpDownOk && (nowMs - client.lastUdpMs) < kUdpAliveMs && (nowMs - client.lastTunnelVoiceMs) >= kTunnelPreferredMs;
        }

        bool SendUdp(Client &client, const uint8_t *plain, size_t length) {
            if (!client.udpEndpoint || length > Mumble::kMaxUdpPacketSize || !client.crypt.Encrypt(plain, length, sendBuffer.data())) {
                return false;
            }
            std::error_code ec;
            const size_t sent = udp.send_to(asio::buffer(sendBuffer.data(), length + CryptState::kHeaderSize), *client.udpEndpoint, 0, ec);
            if (ec) {
                return false;
            }
            udpBytesOut += sent;
            return true;
        }

        void OnVoice(const ClientPtr &client, const uint8_t *data, size_t length, bool viaUdp) {
            if (!client->authenticated || length == 0) {
                return;
            }
            const int64_t nowMs = NowMs();

            if (Mumble::PacketType(data[0]) == Mumble::UdpType::Ping) {
                // Echoed as received, the way it came.
                if (viaUdp) {
                    if (SendUdp(*client, data, length)) {
                        client->echoedSincePing++;
                    }
                }
                else {
                    Send(client, Mumble::FrameMessage(MessageType::UDPTunnel, std::string_view(reinterpret_cast<const char *>(data), length)));
                }
                return;
            }

            Mumble::AudioPacket packet;
            if (length > Mumble::kMaxUdpPacketSize || !Mumble::ParseClientAudio(data, length, packet) || !client->voiceRate.Take()) {
                voiceDropped++;
                return;
            }
            if (!viaUdp) {
                client->lastTunnelVoiceMs = nowMs;
            }
            voiceIn++;
            if (hooks.onVoice) {
                hooks.onVoice(client->guid);
            }

            const std::vector<uint8_t> relayed = Mumble::BuildServerAudio(Mumble::kTargetNormal, client->session, data, length);
            std::shared_ptr<const std::string> tunnelled;
            const auto deliver = [&](const ClientPtr &listener) {
                if (UseUdp(*listener, nowMs) && SendUdp(*listener, relayed.data(), relayed.size())) {
                    voiceOutUdp++;
                    return;
                }
                if (listener->queuedBytes > kMaxQueuedVoiceBytes) {
                    voiceDropped++;
                    return;
                }
                if (tunnelled == nullptr) {
                    tunnelled = std::make_shared<const std::string>(Mumble::FrameMessage(MessageType::UDPTunnel, std::string_view(reinterpret_cast<const char *>(relayed.data()), relayed.size())));
                }
                voiceOutTunnel++;
                Send(listener, tunnelled);
            };

            if (packet.target == Mumble::kTargetLoopback) {
                deliver(client);
                return;
            }

            const RelayTablePtr table = hooks.relayTable ? hooks.relayTable() : nullptr;
            if (table == nullptr) {
                return;
            }
            const auto it = table->find(client->guid);
            if (it == table->end()) {
                return;
            }
            for (const MafiaNet::RakNetGUID &guid : it->second) {
                const auto listener = byGuid.find(guid.g);
                if (listener == byGuid.end() || listener->second == client || listener->second->closed) {
                    continue;
                }
                const ClientPtr target = listener->second;
                deliver(target);
            }
        }

        void Sweep() {
            sweepTimer.expires_after(std::chrono::seconds(1));
            sweepTimer.async_wait([this](const std::error_code &ec) {
                if (ec) {
                    return;
                }
                const int64_t nowMs = NowMs();
                std::vector<ClientPtr> stale;
                for (const auto &[session, client] : clients) {
                    if ((!client->authenticated && nowMs - client->connectedMs > kAuthTimeoutMs) || nowMs - client->lastMessageMs > kIdleTimeoutMs) {
                        stale.push_back(client);
                    }
                }
                for (const ClientPtr &client : stale) {
                    Close(client);
                }
                Sweep();
            });
        }

        void CloseAll() {
            std::error_code ignored;
            acceptor.close(ignored);
            udp.close(ignored);
            sweepTimer.cancel();
            std::vector<ClientPtr> all;
            for (const auto &[session, client] : clients) {
                all.push_back(client);
            }
            for (const ClientPtr &client : all) {
                client->closed = true;
                SetUdpConfirmed(*client, false);
                ReleaseReceive(*client, true);
                client->tls.lowest_layer().close(ignored);
            }
            clients.clear();
            byGuid.clear();
            byEndpoint.clear();
            authenticatedCount  = 0;
            totalReceiveBytes   = 0;
            clientCount         = 0;
            udpConfirmedClients = 0;
        }
    };

    MumbleServer::MumbleServer() = default;

    MumbleServer::~MumbleServer() {
        Stop();
    }

    bool MumbleServer::Start(const MumbleServerConfig &config, MumbleServerHooks hooks) {
        if (_impl) {
            return false;
        }
        _error.clear();
        auto impl    = std::make_unique<Impl>();
        impl->config = config;
        impl->hooks  = std::move(hooks);

        std::error_code ec;
        impl->ssl.set_options(asio::ssl::context::default_workarounds | asio::ssl::context::no_sslv2 | asio::ssl::context::no_sslv3 | asio::ssl::context::no_tlsv1 | asio::ssl::context::no_tlsv1_1, ec);
        if (!config.certificateFile.empty()) {
            impl->ssl.use_certificate_chain_file(config.certificateFile, ec);
            if (!ec) {
                impl->ssl.use_private_key_file(config.keyFile, asio::ssl::context::pem, ec);
            }
            if (ec) {
                _error = "could not load the voice certificate: " + ec.message();
                return false;
            }
            X509 *cert = SSL_CTX_get0_certificate(impl->ssl.native_handle());
            if (cert == nullptr) {
                _error = "the voice certificate file holds no certificate";
                return false;
            }
            impl->certificateSha256 = CertificateSha256(cert);
        }
        else if (!MakeSelfSignedCertificate(impl->ssl.native_handle(), impl->certificateSha256, _error)) {
            return false;
        }

        const asio::ip::address address = asio::ip::make_address(config.bindHost.empty() ? std::string("0.0.0.0") : config.bindHost, ec);
        if (ec) {
            _error = "voice bind address '" + config.bindHost + "' is not an IP address";
            return false;
        }

        const asio::ip::tcp::endpoint tcpEndpoint(address, config.port);
        impl->acceptor.open(tcpEndpoint.protocol(), ec);
        if (!ec) {
            impl->acceptor.set_option(asio::ip::tcp::acceptor::reuse_address(true), ec);
        }
        if (!ec) {
            impl->acceptor.bind(tcpEndpoint, ec);
        }
        if (!ec) {
            impl->acceptor.listen(asio::socket_base::max_listen_connections, ec);
        }
        if (ec) {
            _error = "could not listen for voice on TCP " + address.to_string() + ":" + std::to_string(config.port) + ": " + ec.message();
            return false;
        }
        impl->port = impl->acceptor.local_endpoint(ec).port();

        const asio::ip::udp::endpoint udpEndpoint(address, impl->port);
        impl->udp.open(udpEndpoint.protocol(), ec);
        if (!ec) {
            impl->udp.bind(udpEndpoint, ec);
        }
        if (ec) {
            _error = "could not bind voice on UDP " + address.to_string() + ":" + std::to_string(impl->port) + ": " + ec.message();
            return false;
        }
        std::error_code ignored;
        impl->udp.non_blocking(true, ignored);
        // A crowd's fan-out leaves in bursts; a deeper buffer absorbs them instead of dropping.
        impl->udp.set_option(asio::socket_base::send_buffer_size(4 * 1024 * 1024), ignored);
        impl->udp.set_option(asio::socket_base::receive_buffer_size(4 * 1024 * 1024), ignored);

        impl->work.emplace(asio::make_work_guard(impl->io));
        Impl *raw = impl.get();
        asio::post(impl->io, [raw] {
            raw->Accept();
            raw->ReceiveUdp();
            raw->Sweep();
        });
        impl->running = true;
        _impl         = std::move(impl);
        try {
            _impl->thread = std::thread([raw] {
                raw->io.run();
                raw->drained = true;
            });
        }
        catch (const std::exception &ex) {
            _impl->running = false;
            _impl->work.reset();
            _impl->io.stop();
            _impl->CloseAll();
            _impl.reset();
            _error = std::string("could not start the voice server thread: ") + ex.what();
            return false;
        }
        return true;
    }

    void MumbleServer::Stop() {
        if (!_impl) {
            return;
        }
        Impl *raw = _impl.get();
        // Everything is closed on the server's thread, so nothing races a handler; with the sockets
        // gone every pending operation completes aborted and the loop runs dry. Stopped outright
        // should a peer keep it busy past a second.
        asio::post(raw->io, [raw] {
            raw->CloseAll();
        });
        raw->work.reset();
        for (int i = 0; i < 100 && !raw->drained.load(); i++) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        raw->io.stop();
        if (raw->thread.joinable()) {
            raw->thread.join();
        }
        raw->CloseAll();
        raw->running = false;
        _impl.reset();
    }

    bool MumbleServer::IsRunning() const {
        return _impl && _impl->running.load();
    }

    std::string MumbleServer::GetError() const {
        return _error;
    }

    uint16_t MumbleServer::GetPort() const {
        return _impl ? _impl->port : 0;
    }

    std::string MumbleServer::GetCertificateSha256() const {
        return _impl ? _impl->certificateSha256 : std::string {};
    }

    void MumbleServer::Disconnect(uint64_t guid) {
        if (!_impl) {
            return;
        }
        Impl *raw = _impl.get();
        asio::post(raw->io, [raw, guid] {
            const auto it = raw->byGuid.find(guid);
            if (it != raw->byGuid.end()) {
                raw->Close(Impl::ClientPtr(it->second));
            }
        });
    }

    MumbleServer::Stats MumbleServer::GetStats() const {
        Stats out;
        if (!_impl) {
            return out;
        }
        out.clients             = _impl->clientCount.load();
        out.voiceIn             = _impl->voiceIn.load();
        out.voiceOutUdp         = _impl->voiceOutUdp.load();
        out.voiceOutTunnel      = _impl->voiceOutTunnel.load();
        out.voiceDropped        = _impl->voiceDropped.load();
        out.udpBytesIn          = _impl->udpBytesIn.load();
        out.udpBytesOut         = _impl->udpBytesOut.load();
        out.tcpBytesIn          = _impl->tcpBytesIn.load();
        out.tcpBytesOut         = _impl->tcpBytesOut.load();
        out.decryptFailures     = _impl->decryptFailures.load();
        out.udpConfirmedClients = _impl->udpConfirmedClients.load();
        return out;
    }
} // namespace Framework::Voice
