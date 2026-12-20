/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "mumble_voice_host.h"

#include <logging/logger.h>
#include <networking/network_server.h>
#include <utils/crypto.h>

#include <algorithm>
#include <array>
#include <iterator>

namespace Framework::Voice {
    namespace {
        // 128 bits: guessing a live token is not a strategy.
        constexpr size_t kTokenBytes = 16;

        std::string NewToken() {
            std::array<uint8_t, kTokenBytes> bytes {};
            if (!Utils::Crypto::RandomBytes(bytes.data(), bytes.size())) {
                return {};
            }
            return Utils::Crypto::ToHex(bytes.data(), bytes.size());
        }
    } // namespace

    void DiffSortedGuids(const std::vector<uint64_t> &from, const std::vector<uint64_t> &to, std::vector<uint64_t> &added, std::vector<uint64_t> &removed) {
        added.clear();
        removed.clear();
        std::set_difference(to.begin(), to.end(), from.begin(), from.end(), std::back_inserter(added));
        std::set_difference(from.begin(), from.end(), to.begin(), to.end(), std::back_inserter(removed));
    }

    MumbleVoiceHost::MumbleVoiceHost(const VoiceBackendConfig &config): _config(config) {}

    MumbleVoiceHost::~MumbleVoiceHost() {
        Stop();
    }

    bool MumbleVoiceHost::Start(const std::string &defaultBindHost, Hooks hooks) {
        if (IsExternal()) {
            return true;
        }

        MumbleServerConfig serverConfig;
        serverConfig.bindHost        = !_config.bindHost.empty() ? _config.bindHost : (!defaultBindHost.empty() ? defaultBindHost : std::string("0.0.0.0"));
        serverConfig.port            = _config.port;
        serverConfig.certificateFile = _config.certificateFile;
        serverConfig.keyFile         = _config.keyFile;

        MumbleServerHooks serverHooks;
        serverHooks.authenticate = [this](const std::string &password, const std::vector<std::string> &tokens) {
            return Authenticate(password, tokens);
        };
        serverHooks.relayTable = std::move(hooks.relayTable);
        serverHooks.onVoice    = std::move(hooks.onVoice);

        _server = std::make_unique<MumbleServer>();
        if (!_server->Start(serverConfig, std::move(serverHooks))) {
            _error = _server->GetError();
            _server.reset();
            return false;
        }

        _certificateSha256 = _server->GetCertificateSha256();
        Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->info("Mumble voice server listening on {}:{} (TCP and UDP), certificate SHA-256 {}", serverConfig.bindHost, _server->GetPort(), _certificateSha256);
        return true;
    }

    void MumbleVoiceHost::Stop() {
        if (_server) {
            _server->Stop();
            _server.reset();
        }
        const std::lock_guard lock(_tokenMutex);
        _guidByToken.clear();
        _tokenByGuid.clear();
        _targets.clear();
    }

    uint16_t MumbleVoiceHost::GetPort() const {
        return _server ? _server->GetPort() : _config.port;
    }

    Networking::RPC::VoiceBackendSettings MumbleVoiceHost::Admit(uint64_t guid) {
        Networking::RPC::VoiceBackendSettings settings;
        settings.backend = std::to_underlying(VoiceBackend::Mumble);
        settings.mode    = std::to_underlying(_config.mode);
        settings.host    = _config.host;
        settings.port    = GetPort();

        if (IsExternal()) {
            settings.password          = _config.password;
            settings.certificateSha256 = _config.certificateSha256;
            _targets[guid]             = Targets {};
            return settings;
        }

        // A self-signed certificate is pinned by the fingerprint sent here; files the operator
        // supplied may be CA-signed, but pinning them costs nothing either.
        settings.certificateSha256 = _certificateSha256;

        const std::lock_guard lock(_tokenMutex);
        auto it = _tokenByGuid.find(guid);
        if (it == _tokenByGuid.end()) {
            std::string token = NewToken();
            if (token.empty()) {
                Logging::GetLogger(FRAMEWORK_INNER_NETWORKING)->error("Mumble voice: no randomness for a token; player {} will have no voice", guid);
                return settings;
            }
            _guidByToken[token] = guid;
            it                  = _tokenByGuid.emplace(guid, std::move(token)).first;
        }
        settings.password = it->second;
        return settings;
    }

    void MumbleVoiceHost::Remove(uint64_t guid) {
        _targets.erase(guid);
        {
            const std::lock_guard lock(_tokenMutex);
            const auto it = _tokenByGuid.find(guid);
            if (it != _tokenByGuid.end()) {
                _guidByToken.erase(it->second);
                Utils::Crypto::SecureZero(it->second.data(), it->second.size());
                _tokenByGuid.erase(it);
            }
        }
        if (_server) {
            _server->Disconnect(guid);
        }
    }

    uint64_t MumbleVoiceHost::Authenticate(const std::string &password, const std::vector<std::string> &tokens) const {
        const std::lock_guard lock(_tokenMutex);
        // The password is where a stock Mumble client puts it; an access token works as well.
        if (const auto it = _guidByToken.find(password); it != _guidByToken.end()) {
            return it->second;
        }
        for (const std::string &token : tokens) {
            if (const auto it = _guidByToken.find(token); it != _guidByToken.end()) {
                return it->second;
            }
        }
        return 0;
    }

    void MumbleVoiceHost::AppendChange(uint64_t guid, bool reset, const std::vector<uint64_t> &added, const std::vector<uint64_t> &removed, std::vector<TargetMessage> &out) {
        constexpr size_t kChunk = Networking::RPC::VoiceWhisperTargets::kMaxPerMessage;
        size_t addedAt          = 0;
        size_t removedAt        = 0;
        bool first              = true;
        while (first || addedAt < added.size() || removedAt < removed.size()) {
            Networking::RPC::VoiceWhisperTargets message;
            message.reset            = reset && first;
            const size_t addCount    = std::min(kChunk, added.size() - addedAt);
            const size_t removeCount = std::min(kChunk, removed.size() - removedAt);
            message.added.assign(added.begin() + static_cast<std::ptrdiff_t>(addedAt), added.begin() + static_cast<std::ptrdiff_t>(addedAt + addCount));
            message.removed.assign(removed.begin() + static_cast<std::ptrdiff_t>(removedAt), removed.begin() + static_cast<std::ptrdiff_t>(removedAt + removeCount));
            addedAt += addCount;
            removedAt += removeCount;
            first = false;
            out.emplace_back(guid, std::move(message));
        }
    }

    void MumbleVoiceHost::ComputeTargetChanges(const RelayTable &table, std::vector<TargetMessage> &out) {
        out.clear();
        if (!IsExternal()) {
            return;
        }

        for (auto &[guid, targets] : _targets) {
            _current.clear();
            if (const auto it = table.find(guid); it != table.end()) {
                _current.reserve(it->second.size());
                for (const MafiaNet::RakNetGUID &listener : it->second) {
                    _current.push_back(static_cast<uint64_t>(MafiaNet::ToPeerGuid(listener)));
                }
                std::sort(_current.begin(), _current.end());
            }

            if (targets.fresh) {
                AppendChange(guid, true, _current, {}, out);
                targets.fresh = false;
                targets.sent  = _current;
                continue;
            }

            DiffSortedGuids(targets.sent, _current, _added, _removed);
            if (_added.empty() && _removed.empty()) {
                continue;
            }
            AppendChange(guid, false, _added, _removed, out);
            targets.sent = _current;
        }
    }

    void MumbleVoiceHost::PublishTargets(const RelayTable &table, Networking::NetworkServer *server) {
        ComputeTargetChanges(table, _messages);
        if (server == nullptr) {
            return;
        }
        for (auto &[guid, message] : _messages) {
            server->SendRPC(message, MafiaNet::ToGuid(static_cast<MafiaNet::PeerGuid>(guid)));
        }
    }
} // namespace Framework::Voice
