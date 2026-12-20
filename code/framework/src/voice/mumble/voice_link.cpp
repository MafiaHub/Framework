/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "voice_link.h"

#include <logging/logger.h>

#include <algorithm>

namespace Framework::Voice::Mumble {
    VoiceLink::~VoiceLink() {
        Reset();
    }

    void VoiceLink::Configure(const Settings &settings) {
        if (_session) {
            _session->Stop();
            _session.reset();
        }
        _settings   = settings;
        _configured = true;
        _announced  = false;
        _failures   = 0;
        _nameRetry  = 0;
        _retryAtMs  = 0;
    }

    void VoiceLink::Reset() {
        if (_session) {
            _session->Stop();
            _session.reset();
        }
        _configured = false;
        _announced  = false;
        _failures   = 0;
        _nameRetry  = 0;
        _retryAtMs  = 0;
        _targets.clear();
    }

    void VoiceLink::Disconnect() {
        if (_session) {
            _session->Stop();
            _session.reset();
        }
        _announced = false;
        _retryAtMs = 0;
    }

    void VoiceLink::StartSession() {
        VoiceSession::Settings settings;
        settings.connection.host              = !_settings.host.empty() ? _settings.host : _settings.gameHost;
        settings.connection.port              = _settings.port;
        settings.connection.password          = _settings.password;
        settings.connection.certificateSha256 = _settings.certificateSha256;
        settings.connection.tcpOnly           = _settings.tcpOnly;
        // The embedded server names users by the guid the token proves; murmurd takes the name we ask
        // for, and a second attempt after UsernameInUse adds a suffix the server side ignores.
        settings.connection.username = GuidUserName(_settings.self, _nameRetry);
        settings.useTargets          = _settings.mode == MumbleMode::External;

        _session = std::make_unique<VoiceSession>();
        if (!_session->Start(settings)) {
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("Voice: could not start the Mumble connection to {}:{}", settings.connection.host, settings.connection.port);
            _session.reset();
            return;
        }
        PushTargets();
    }

    void VoiceLink::Update(int64_t nowMs) {
        if (!_configured) {
            return;
        }

        if (_session == nullptr) {
            if (nowMs >= _retryAtMs) {
                StartSession();
                if (_session == nullptr) {
                    _failures++;
                    _retryAtMs = nowMs + kLastRetryMs;
                }
            }
            return;
        }

        const ConnectionState state = _session->GetState();
        if (state == ConnectionState::Connected) {
            if (!_announced) {
                _announced = true;
                _failures  = 0;
                Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->info("Voice: connected to Mumble ({})", _session->IsUdpActive() ? "UDP" : "TCP until UDP answers");
            }
            return;
        }
        if (state != ConnectionState::Failed) {
            return;
        }

        const RejectType reject = _session->GetRejectType();
        const std::string error = _session->GetError();
        _session->Stop();
        _session.reset();

        int64_t delayMs = std::min(kLastRetryMs, kFirstRetryMs << std::min<uint32_t>(_failures, 5));
        if (reject == RejectType::UsernameInUse) {
            // Our name is held, most likely by our own previous connection on a murmurd that has not
            // noticed it died: take a suffixed one right away.
            _nameRetry++;
            delayMs = 0;
        }
        else if (reject == RejectType::WrongServerPassword || reject == RejectType::WrongUserPassword || reject == RejectType::ServerFull) {
            // Asking again soon will not change the answer.
            delayMs = kLastRetryMs;
        }
        _failures++;
        _announced = false;
        _retryAtMs = nowMs + delayMs;
        Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("Voice: Mumble connection lost or refused ({}); retrying in {} ms", error.empty() ? std::string("no reason given") : error, delayMs);
    }

    void VoiceLink::ApplyTargets(bool reset, const std::vector<uint64_t> &added, const std::vector<uint64_t> &removed) {
        if (reset) {
            _targets.clear();
        }
        for (const uint64_t guid : removed) {
            _targets.erase(guid);
        }
        for (const uint64_t guid : added) {
            if (guid != _settings.self) {
                _targets.insert(guid);
            }
        }
        PushTargets();
    }

    void VoiceLink::PushTargets() {
        if (_session == nullptr || !IsExternal()) {
            return;
        }
        _targetScratch.assign(_targets.begin(), _targets.end());
        _session->SetTargets(_targetScratch);
    }

    void VoiceLink::SendFrame(const int16_t *pcm) {
        if (_session != nullptr) {
            _session->SendFrame(pcm);
        }
    }

    void VoiceLink::GetActiveSpeakers(std::vector<uint64_t> &out) {
        if (_session == nullptr) {
            out.clear();
            return;
        }
        _session->GetActiveSpeakers(out);
    }

    bool VoiceLink::ReceiveFrameFrom(uint64_t speaker, int16_t *pcm) {
        return _session != nullptr && _session->ReceiveFrameFrom(speaker, pcm);
    }
} // namespace Framework::Voice::Mumble
