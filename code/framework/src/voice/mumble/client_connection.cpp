/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

// Ahead of everything else: on Windows Asio brings winsock2.h, which has to come before windows.h.
#include <asio/connect.hpp>
#include <asio/executor_work_guard.hpp>
#include <asio/io_context.hpp>
#include <asio/ip/tcp.hpp>
#include <asio/ip/udp.hpp>
#include <asio/post.hpp>
#include <asio/read.hpp>
#include <asio/ssl.hpp>
#include <asio/steady_timer.hpp>
#include <asio/write.hpp>

#include "client_connection.h"

#include <utils/crypto.h>

#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>

namespace Framework::Voice::Mumble {
    namespace {
        // A ping each second keeps UDP's liveness fresh enough to fall back to the tunnel within a few
        // seconds of UDP breaking; every fifth also goes over TLS, as murmurd drops a client silent for 30s.
        constexpr std::chrono::milliseconds kPingInterval(1000);
        constexpr uint32_t kTcpPingEvery = 5;
        // UDP counts as working while something arrived over it this recently.
        constexpr int64_t kUdpAliveMs = 4000;
        // Voice not sent over UDP waits in the TLS queue behind at most this much, else it is dropped:
        // late voice is worse than lost voice.
        constexpr size_t kMaxQueuedVoiceBytes = 32 * 1024;
        // Asks the server for its nonce after this long without a packet we could decrypt.
        constexpr int64_t kResyncAfterMs = 5000;

        int64_t NowMs() {
            return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        }

        uint64_t NowUs() {
            return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
        }

        const char *OsName() {
#if defined(_WIN32)
            return "Windows";
#elif defined(__APPLE__)
            return "macOS";
#else
            return "Linux";
#endif
        }

        std::string Lower(std::string text) {
            std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return text;
        }

        // SHA-256 of the peer certificate's DER, lower-case hex; empty when there is none.
        std::string PeerCertificateSha256(SSL *ssl) {
#if OPENSSL_VERSION_NUMBER >= 0x30000000L
            X509 *cert = SSL_get1_peer_certificate(ssl);
#else
            X509 *cert = SSL_get_peer_certificate(ssl);
#endif
            if (cert == nullptr) {
                return {};
            }
            unsigned char *der = nullptr;
            const int length   = i2d_X509(cert, &der);
            std::string digest;
            if (length > 0) {
                digest = Lower(Utils::Crypto::Sha256Hex(der, static_cast<size_t>(length)));
            }
            OPENSSL_free(der);
            X509_free(cert);
            return digest;
        }
    } // namespace

    struct ClientConnection::Impl {
        using TlsStream = asio::ssl::stream<asio::ip::tcp::socket>;

        // Declared first, destroyed last: every socket and timer below belongs to it.
        asio::io_context io;
        std::optional<asio::executor_work_guard<asio::io_context::executor_type>> work;
        asio::ssl::context ssl {asio::ssl::context::tls_client};
        asio::ip::tcp::resolver resolver {io};
        std::unique_ptr<TlsStream> tls;
        asio::ip::udp::socket udp {io};
        asio::steady_timer pingTimer {io};
        asio::steady_timer connectTimer {io};
        std::thread thread;

        ConnectionSettings settings;
        AudioHandler onAudio;
        UserHandler onUser;
        ConnectedHandler onConnected;

        // The connection's thread only.
        std::array<uint8_t, kMessageHeaderSize> header {};
        std::string body;
        std::deque<std::string> writes;
        size_t queuedBytes = 0;
        bool writing       = false;
        bool closed        = false;
        bool handshaken    = false;
        CryptState crypt;
        std::unordered_map<uint32_t, RemoteUser> users;
        uint64_t sequence           = 0;
        uint32_t pingTicks          = 0;
        int64_t lastUdpReceiveMs    = 0;
        int64_t lastDecryptGoodMs   = 0;
        int64_t lastResyncRequestMs = 0;
        std::array<uint8_t, 2048> udpBuffer {};
        std::array<uint8_t, 2048> plainBuffer {};
        std::array<uint8_t, kMaxUdpPacketSize + CryptState::kHeaderSize> sendBuffer {};

        // Read from any thread.
        mutable std::mutex mutex;
        ConnectionState state = ConnectionState::Idle;
        std::string error;
        RejectType reject = RejectType::None;
        uint32_t session  = 0;
        std::atomic<bool> udpActive {false};
        Stats stats {};

        void SetState(ConnectionState next) {
            const std::lock_guard lock(mutex);
            state = next;
        }

        CryptState::Stats PublishCryptStats() {
            const CryptState::Stats current = crypt.GetStats();
            const std::lock_guard lock(mutex);
            stats.crypt = current;
            return current;
        }

        void Fail(const std::string &reason) {
            if (closed) {
                return;
            }
            closed = true;
            {
                const std::lock_guard lock(mutex);
                state = ConnectionState::Failed;
                if (error.empty()) {
                    error = reason;
                }
            }
            udpActive = false;
            CloseSockets();
        }

        void CloseSockets() {
            std::error_code ignored;
            resolver.cancel();
            pingTimer.cancel();
            connectTimer.cancel();
            if (tls) {
                tls->lowest_layer().close(ignored);
            }
            udp.close(ignored);
        }

        void Begin() {
            connectTimer.expires_after(std::chrono::milliseconds(settings.connectTimeoutMs));
            connectTimer.async_wait([this](const std::error_code &ec) {
                if (ec || closed) {
                    return;
                }
                bool connected = false;
                {
                    const std::lock_guard lock(mutex);
                    connected = state == ConnectionState::Connected;
                }
                if (!connected) {
                    Fail("timed out connecting to " + settings.host + ":" + std::to_string(settings.port));
                }
            });

            resolver.async_resolve(settings.host, std::to_string(settings.port), [this](const std::error_code &ec, const asio::ip::tcp::resolver::results_type &results) {
                if (closed) {
                    return;
                }
                if (ec) {
                    Fail("cannot resolve " + settings.host + ": " + ec.message());
                    return;
                }
                tls = std::make_unique<TlsStream>(io, ssl);
                asio::async_connect(tls->lowest_layer(), results, [this](const std::error_code &ec, const asio::ip::tcp::endpoint &endpoint) {
                    if (closed) {
                        return;
                    }
                    if (ec) {
                        Fail("cannot connect to " + settings.host + ":" + std::to_string(settings.port) + ": " + ec.message());
                        return;
                    }
                    std::error_code ignored;
                    tls->lowest_layer().set_option(asio::ip::tcp::no_delay(true), ignored);
                    OpenUdp(asio::ip::udp::endpoint(endpoint.address(), endpoint.port()));
                    Handshake();
                });
            });
        }

        void OpenUdp(const asio::ip::udp::endpoint &server) {
            if (settings.tcpOnly) {
                return;
            }
            std::error_code ec;
            udp.open(server.protocol(), ec);
            if (!ec) {
                udp.connect(server, ec);
            }
            if (!ec) {
                udp.non_blocking(true, ec);
            }
            if (ec) {
                // Not fatal: the tunnel carries voice instead.
                udp.close(ec);
                return;
            }
            ReceiveUdp();
        }

        void Handshake() {
            // The name the server's certificate is for, where the host is one; harmless either way,
            // since the certificate is checked by fingerprint, not by name.
            std::error_code parse;
            asio::ip::make_address(settings.host, parse);
            if (parse) {
                SSL_set_tlsext_host_name(tls->native_handle(), settings.host.c_str());
            }

            tls->async_handshake(asio::ssl::stream_base::client, [this](const std::error_code &ec) {
                if (closed) {
                    return;
                }
                if (ec) {
                    Fail("TLS handshake with " + settings.host + " failed: " + ec.message());
                    return;
                }
                if (!settings.certificateSha256.empty()) {
                    const std::string seen = PeerCertificateSha256(tls->native_handle());
                    if (seen != Lower(settings.certificateSha256)) {
                        Fail("server certificate " + (seen.empty() ? std::string("missing") : seen) + " is not the expected " + Lower(settings.certificateSha256));
                        return;
                    }
                }
                handshaken = true;

                VersionMessage version;
                version.release = settings.release;
                version.os      = OsName();
                Queue(FrameMessage(MessageType::Version, version.Encode()));

                AuthenticateMessage auth;
                auth.username = settings.username;
                auth.password = settings.password;
                auth.tokens   = settings.tokens;
                auth.opus     = true;
                Queue(FrameMessage(MessageType::Authenticate, auth.Encode()));

                ReadHeader();
            });
        }

        void ReadHeader() {
            asio::async_read(*tls, asio::buffer(header), [this](const std::error_code &ec, size_t) {
                if (closed) {
                    return;
                }
                if (ec) {
                    Fail("connection to " + settings.host + " lost: " + ec.message());
                    return;
                }
                MessageType type {};
                uint32_t length = 0;
                if (!ParseMessageHeader(header.data(), type, length)) {
                    Fail("server sent an oversized message");
                    return;
                }
                body.resize(length);
                if (length == 0) {
                    OnMessage(type);
                    return;
                }
                asio::async_read(*tls, asio::buffer(body), [this, type](const std::error_code &ec, size_t) {
                    if (closed) {
                        return;
                    }
                    if (ec) {
                        Fail("connection to " + settings.host + " lost: " + ec.message());
                        return;
                    }
                    OnMessage(type);
                });
            });
        }

        void OnMessage(MessageType type) {
            {
                const std::lock_guard lock(mutex);
                stats.bytesReceived += kMessageHeaderSize + body.size();
            }
            Dispatch(type);
            if (!closed) {
                ReadHeader();
            }
        }

        void Dispatch(MessageType type) {
            switch (type) {
            case MessageType::Reject: {
                RejectMessage message;
                message.Decode(body);
                {
                    const std::lock_guard lock(mutex);
                    reject = message.type;
                    error  = "refused by the server: " + (message.reason.empty() ? std::string("no reason given") : message.reason);
                }
                Fail(message.reason);
                break;
            }
            case MessageType::ServerSync: {
                ServerSyncMessage message;
                if (!message.Decode(body)) {
                    Fail("malformed ServerSync");
                    return;
                }
                {
                    const std::lock_guard lock(mutex);
                    session = message.session;
                    state   = ConnectionState::Connected;
                }
                connectTimer.cancel();
                SendPings();
                SchedulePing();
                if (onConnected) {
                    onConnected(message.session);
                }
                break;
            }
            case MessageType::CryptSetup: {
                CryptSetupMessage message;
                if (!message.Decode(body)) {
                    return;
                }
                if (!message.key.empty()) {
                    if (!crypt.SetKey(message.key, message.clientNonce, message.serverNonce)) {
                        Fail("server sent an unusable CryptSetup");
                    }
                    PublishCryptStats();
                    lastDecryptGoodMs = NowMs();
                }
                else if (!message.serverNonce.empty()) {
                    // The answer to our resync request.
                    if (crypt.SetDecryptNonce(message.serverNonce)) {
                        crypt.CountResync();
                        PublishCryptStats();
                    }
                }
                else {
                    // The server asks for our nonce.
                    CryptSetupMessage reply;
                    reply.clientNonce = crypt.GetEncryptNonce();
                    Queue(FrameMessage(MessageType::CryptSetup, reply.Encode()));
                }
                break;
            }
            case MessageType::UserState: {
                UserStateMessage message;
                if (!message.Decode(body) || !message.session) {
                    return;
                }
                RemoteUser &user = users[*message.session];
                user.session     = *message.session;
                if (message.name) {
                    user.name = *message.name;
                }
                if (message.channelId) {
                    user.channel = *message.channelId;
                }
                if (onUser) {
                    onUser(user, false);
                }
                break;
            }
            case MessageType::UserRemove: {
                UserRemoveMessage message;
                if (!message.Decode(body)) {
                    return;
                }
                const auto it = users.find(message.session);
                if (it == users.end()) {
                    return;
                }
                const RemoteUser user = it->second;
                users.erase(it);
                if (onUser) {
                    onUser(user, true);
                }
                break;
            }
            case MessageType::UDPTunnel: OnVoicePacket(reinterpret_cast<const uint8_t *>(body.data()), body.size(), false); break;
            default:
                // Channels, permissions, text, codec and configuration announcements change nothing
                // for a peer that only carries voice.
                break;
            }
        }

        void Queue(std::string frame) {
            if (closed || !handshaken) {
                return;
            }
            queuedBytes += frame.size();
            writes.push_back(std::move(frame));
            if (!writing) {
                WriteNext();
            }
        }

        void WriteNext() {
            if (closed || writes.empty()) {
                writing = false;
                return;
            }
            writing = true;
            asio::async_write(*tls, asio::buffer(writes.front()), [this](const std::error_code &ec, size_t written) {
                if (closed) {
                    return;
                }
                if (ec) {
                    Fail("connection to " + settings.host + " lost: " + ec.message());
                    return;
                }
                {
                    const std::lock_guard lock(mutex);
                    stats.bytesSent += written;
                }
                queuedBytes -= writes.front().size();
                writes.pop_front();
                WriteNext();
            });
        }

        void SchedulePing() {
            pingTimer.expires_after(kPingInterval);
            pingTimer.async_wait([this](const std::error_code &ec) {
                if (ec || closed) {
                    return;
                }
                SendPings();
                SchedulePing();
            });
        }

        void SendPings() {
            const int64_t nowMs = NowMs();
            udpActive           = lastUdpReceiveMs != 0 && (nowMs - lastUdpReceiveMs) < kUdpAliveMs;

            if (pingTicks++ % kTcpPingEvery == 0) {
                PingMessage ping;
                ping.timestamp            = NowUs();
                const CryptState::Stats c = PublishCryptStats();
                ping.good                 = c.good;
                ping.late                 = c.late;
                ping.lost                 = c.lost;
                ping.resync               = c.resync;
                Queue(FrameMessage(MessageType::Ping, ping.Encode()));
            }

            if (udp.is_open() && crypt.IsValid()) {
                const std::vector<uint8_t> ping = BuildPing(NowUs());
                SendUdp(ping.data(), ping.size());
            }
        }

        bool SendUdp(const uint8_t *plain, size_t length) {
            if (!udp.is_open() || !crypt.IsValid() || length > kMaxUdpPacketSize) {
                return false;
            }
            if (!crypt.Encrypt(plain, length, sendBuffer.data())) {
                return false;
            }
            std::error_code ec;
            const size_t sent = udp.send(asio::buffer(sendBuffer.data(), length + CryptState::kHeaderSize), 0, ec);
            if (ec) {
                return false;
            }
            const std::lock_guard lock(mutex);
            stats.bytesSent += sent;
            return true;
        }

        void ReceiveUdp() {
            udp.async_receive(asio::buffer(udpBuffer), [this](const std::error_code &ec, size_t length) {
                if (closed || ec == asio::error::operation_aborted || !udp.is_open()) {
                    return;
                }
                // Other errors are ICMP reports on a connected socket (port unreachable and the like):
                // UDP is not working right now, which the pings notice; keep listening.
                if (!ec) {
                    OnUdpDatagram(length);
                }
                ReceiveUdp();
            });
        }

        void OnUdpDatagram(size_t length) {
            {
                const std::lock_guard lock(mutex);
                stats.bytesReceived += length;
            }
            const int64_t nowMs = NowMs();
            if (length <= CryptState::kHeaderSize || !crypt.IsValid() || !crypt.Decrypt(udpBuffer.data(), length, plainBuffer.data())) {
                {
                    const std::lock_guard lock(mutex);
                    stats.decryptFailures++;
                }
                // Mumble's recovery: the nonces drifted apart, so ask the server for its own.
                if (crypt.IsValid() && (nowMs - lastDecryptGoodMs) > kResyncAfterMs && (nowMs - lastResyncRequestMs) > kResyncAfterMs) {
                    lastResyncRequestMs = nowMs;
                    Queue(FrameMessage(MessageType::CryptSetup, CryptSetupMessage {}.Encode()));
                }
                return;
            }
            PublishCryptStats();
            lastDecryptGoodMs = nowMs;
            lastUdpReceiveMs  = nowMs;
            udpActive         = true;
            OnVoicePacket(plainBuffer.data(), length - CryptState::kHeaderSize, true);
        }

        void OnVoicePacket(const uint8_t *data, size_t length, bool viaUdp) {
            if (length == 0) {
                return;
            }
            const UdpType type = PacketType(data[0]);
            if (type == UdpType::Ping) {
                return;
            }
            AudioPacket packet;
            if (type != UdpType::Opus || !ParseServerAudio(data, length, packet)) {
                return;
            }
            {
                const std::lock_guard lock(mutex);
                stats.audioReceived++;
                if (viaUdp) {
                    stats.audioReceivedUdp++;
                }
            }
            if (!onAudio) {
                return;
            }
            InboundAudio audio;
            audio.session    = packet.session;
            audio.target     = packet.target;
            audio.sequence   = packet.sequence;
            audio.opus       = packet.opus;
            audio.length     = packet.opusLength;
            audio.terminator = packet.terminator;
            audio.viaUdp     = viaUdp;
            onAudio(audio);
        }

        void SendAudioNow(uint8_t target, const std::vector<uint8_t> &opus, bool terminator, uint32_t durationMs) {
            {
                const std::lock_guard lock(mutex);
                if (state != ConnectionState::Connected) {
                    return;
                }
            }
            const std::vector<uint8_t> packet = BuildClientAudio(target, sequence, opus.data(), opus.size(), terminator);
            // Mumble counts sequence numbers in 10ms frames.
            sequence += std::max<uint32_t>(durationMs / 10, 1);

            bool viaUdp = false;
            if (udpActive && !settings.tcpOnly) {
                viaUdp = SendUdp(packet.data(), packet.size());
            }
            if (!viaUdp) {
                if (queuedBytes > kMaxQueuedVoiceBytes) {
                    return;
                }
                Queue(FrameMessage(MessageType::UDPTunnel, std::string_view(reinterpret_cast<const char *>(packet.data()), packet.size())));
            }
            const std::lock_guard lock(mutex);
            stats.audioSent++;
            if (viaUdp) {
                stats.audioSentUdp++;
            }
        }
    };

    ClientConnection::ClientConnection() = default;

    ClientConnection::~ClientConnection() {
        Stop();
    }

    void ClientConnection::SetAudioHandler(AudioHandler handler) {
        _audioHandler = std::move(handler);
    }

    void ClientConnection::SetUserHandler(UserHandler handler) {
        _userHandler = std::move(handler);
    }

    void ClientConnection::SetConnectedHandler(ConnectedHandler handler) {
        _connectedHandler = std::move(handler);
    }

    bool ClientConnection::Start(const ConnectionSettings &settings) {
        if (_impl) {
            return false;
        }
        try {
            auto impl         = std::make_unique<Impl>();
            impl->settings    = settings;
            impl->onAudio     = _audioHandler;
            impl->onUser      = _userHandler;
            impl->onConnected = _connectedHandler;
            // Mumble servers present self-signed certificates: the fingerprint check after the
            // handshake is the authentication, where one is configured.
            impl->ssl.set_verify_mode(asio::ssl::verify_none);
            impl->ssl.set_options(asio::ssl::context::default_workarounds | asio::ssl::context::no_sslv2 | asio::ssl::context::no_sslv3 | asio::ssl::context::no_tlsv1 | asio::ssl::context::no_tlsv1_1);
            impl->state = ConnectionState::Connecting;
            impl->work.emplace(asio::make_work_guard(impl->io));
            Impl *raw = impl.get();
            asio::post(impl->io, [raw] {
                raw->Begin();
            });
            _impl = std::move(impl);
            try {
                _impl->thread = std::thread([raw] {
                    raw->io.run();
                });
            }
            catch (...) {
                _impl->work.reset();
                _impl->io.stop();
                _impl.reset();
                throw;
            }
        }
        catch (const std::exception &) {
            return false;
        }
        return true;
    }

    void ClientConnection::Stop() {
        if (!_impl) {
            return;
        }
        Impl *raw = _impl.get();
        // Closed on its own thread, so nothing races a handler; then the loop is let go.
        asio::post(raw->io, [raw] {
            raw->closed = true;
            raw->CloseSockets();
        });
        raw->work.reset();
        raw->io.stop();
        if (raw->thread.joinable()) {
            raw->thread.join();
        }
        raw->CloseSockets();
        _impl.reset();
    }

    ConnectionState ClientConnection::GetState() const {
        if (!_impl) {
            return ConnectionState::Idle;
        }
        const std::lock_guard lock(_impl->mutex);
        return _impl->state;
    }

    std::string ClientConnection::GetError() const {
        if (!_impl) {
            return {};
        }
        const std::lock_guard lock(_impl->mutex);
        return _impl->error;
    }

    RejectType ClientConnection::GetRejectType() const {
        if (!_impl) {
            return RejectType::None;
        }
        const std::lock_guard lock(_impl->mutex);
        return _impl->reject;
    }

    uint32_t ClientConnection::GetSession() const {
        if (!_impl) {
            return 0;
        }
        const std::lock_guard lock(_impl->mutex);
        return _impl->session;
    }

    bool ClientConnection::IsUdpActive() const {
        return _impl && _impl->udpActive.load();
    }

    ClientConnection::Stats ClientConnection::GetStats() const {
        if (!_impl) {
            return {};
        }
        Stats out;
        {
            const std::lock_guard lock(_impl->mutex);
            out = _impl->stats;
        }
        return out;
    }

    void ClientConnection::SendAudio(uint8_t target, const uint8_t *opus, size_t length, bool terminator, uint32_t durationMs) {
        if (!_impl || length > kMaxOpusPacketSize) {
            return;
        }
        Impl *raw = _impl.get();
        asio::post(raw->io, [raw, target, packet = std::vector<uint8_t>(opus, opus + length), terminator, durationMs] {
            if (!raw->closed) {
                raw->SendAudioNow(target, packet, terminator, durationMs);
            }
        });
    }

    void ClientConnection::SetVoiceTarget(uint32_t id, const std::vector<uint32_t> &sessions) {
        if (!_impl) {
            return;
        }
        VoiceTargetMessage message;
        message.id       = id;
        message.sessions = sessions;
        Impl *raw        = _impl.get();
        asio::post(raw->io, [raw, frame = FrameMessage(MessageType::VoiceTarget, message.Encode())]() mutable {
            raw->Queue(std::move(frame));
        });
    }

    void ClientConnection::Post(std::function<void()> fn) {
        if (!_impl) {
            return;
        }
        asio::post(_impl->io, std::move(fn));
    }
} // namespace Framework::Voice::Mumble
