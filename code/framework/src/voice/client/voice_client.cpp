/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "voice_client.h"

#include "audio_thread_priority.h"

#include <logging/logger.h>
#include <networking/network_client.h>
#include <networking/rpc/voice_crowd_talkers.h>
#include <networking/rpc/voice_settings.h>
#include <utils/time.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <system_error>
#include <utility>

namespace Framework::Voice {
    namespace {
        // Envelope follower time constants, in seconds.
        constexpr float kEnvelopeAttack  = 0.02f;
        constexpr float kEnvelopeRelease = 0.12f;

        // Below this the envelope is noise.
        constexpr float kEnvelopeFloor = 0.02f;

        // A hitch must not slam every mouth shut.
        constexpr float kMaxEnvelopeStep = 0.25f;

        // The most Update hands an engine sink at once after a long frame, and the most audio a
        // speaker is left with waiting when one ends. What they had beyond it came due during the
        // hitch and is dropped: audio that late is better lost than played behind.
        constexpr int64_t kMaxCatchUpFrames = 10;

        // Full-scale RMS, so levels compare across speakers rather than microphone gains.
        float FrameLevel(const int16_t *mono, uint32_t samples) {
            if (mono == nullptr || samples == 0) {
                return 0.0f;
            }

            double sum = 0.0;
            for (uint32_t i = 0; i < samples; i++) {
                const double s = static_cast<double>(mono[i]) / 32768.0;
                sum += s * s;
            }

            return std::min(1.0f, static_cast<float>(std::sqrt(sum / samples)));
        }

        // Time based, so the same speech drives the same mouth at 30 and at 200 frames a second.
        // A meter keeps what a mouth floors: the quiet end is exactly where a threshold is set.
        float FollowEnvelope(float current, float target, float dt, float floor = kEnvelopeFloor) {
            const float tau  = target > current ? kEnvelopeAttack : kEnvelopeRelease;
            const float next = current + (target - current) * (1.0f - std::exp(-dt / tau));
            return next < floor ? 0.0f : next;
        }

        // Below this the input meter reads silence; far under any sensible threshold.
        constexpr float kInputMeterFloor = 0.0005f;
    } // namespace

    // ------------------------------------------------------------------------------------
    // LocalVoiceSink
    // ------------------------------------------------------------------------------------

    LocalVoiceSink::~LocalVoiceSink() {
        Stop();
    }

    bool LocalVoiceSink::Start() {
        return _device.Start(&LocalVoiceSink::Render, this);
    }

    void LocalVoiceSink::Stop() {
        _device.Stop();
    }

    void LocalVoiceSink::Render(float *stereoOut, uint32_t frameCount, void *user) {
        LocalVoiceSink *self = static_cast<LocalVoiceSink *>(user);
        // The clock the transport stamps arrivals with.
        self->_mix.Render(self->_streams, stereoOut, frameCount, Utils::Time::GetTime());
    }

    // ------------------------------------------------------------------------------------
    // VoiceClient
    // ------------------------------------------------------------------------------------

    VoiceClient::VoiceClient() = default;

    VoiceClient::~VoiceClient() {
        Shutdown();
    }

    bool VoiceClient::Init(Networking::NetworkClient *client) {
        // Initialized already: a second capture thread would terminate the process. Shutdown first.
        if (_captureThread.joinable()) {
            return false;
        }
        if (client == nullptr || client->GetPeer() == nullptr) {
            return false;
        }

        _client = client;

        // Takes relayed frames on RakPeer's network thread, so a long game frame does not hold
        // back what the others are saying.
        client->GetPeer()->AttachPlugin(&_transport);
        _attached = true;

        _sink   = &_localSink;
        _source = &_capture;
        _sourceSignals.store(_source->SetFrameSignal(&_frameSignal), std::memory_order_release);

        // Devices are deliberately NOT opened here. A client Instance is initialized from inside
        // the host game's startup, which for an injected mod can be before the game has run any of
        // its own: miniaudio's WASAPI backend calls CoInitializeEx(COINIT_MULTITHREADED) on the
        // calling thread and holds it for the device's lifetime, so opening one here claims the
        // host's main thread for the MTA. A game that then wants an STA main thread -- Unreal
        // OleInitializes one for drag-and-drop -- gets RPC_E_CHANGED_MODE and never finishes
        // booting. Waiting for the session means the host has established its own apartment first
        // and miniaudio inherits it.
        _captureRun.store(true);
        try {
            _captureThread = std::thread([this] {
                RunCapture();
            });
        }
        catch (const std::system_error &) {
            Shutdown();
            return false;
        }

        Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->debug("Voice client attached; devices open with the session");
        return true;
    }

    void VoiceClient::Shutdown() {
        // The capture thread goes first: what follows takes its source and encoder away.
        _captureRun.store(false, std::memory_order_release);
        _frameSignal.Notify();
        if (_captureThread.joinable()) {
            _captureThread.join();
        }

        CutGates();
        CloseSession();

        // CloseSession stops the devices only when a session was open, and the installed source
        // is not necessarily the built-in one. Null is the destructor on a client Init never ran.
        if (_source != nullptr) {
            _source->Stop();
            _source->SetFrameSignal(nullptr);
        }

        _capture.Stop();
        _localSink.Stop();
        _sourceRunning.store(false, std::memory_order_release);
        _sourceSignals.store(false, std::memory_order_release);
        ClearPendingCapture();

        if (_attached && _client != nullptr && _client->GetPeer() != nullptr) {
            _client->GetPeer()->DetachPlugin(&_transport);
        }

        _attached = false;
        _client   = nullptr;
        _sink     = nullptr;
        _source   = nullptr;
        _placements.clear();
        _speakerRanges.clear();
        _speakerTiers.clear();
        ForgetPlayerVolumes();
        _published.clear();
        _streams.Clear();
        _levels.clear();
        // The next client may be on as many connections as this one was, and FollowConnection see no change.
        _inMix.clear();
        _mixEndedAtMs.clear();
        _connection = 0;
    }

    void VoiceClient::OpenSession() {
        // The encoder is reset and the session flag the capture thread gates on is raised.
        const CapturePause pause(*this);
        MafiaNet::RakPeerInterface *peer = _client->GetPeer();

        _self = peer->GetMyGUID();
        if (_self == MafiaNet::UNASSIGNED_RAKNET_GUID) {
            return;
        }

        if (!_uplink.IsReady()) {
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("Voice: the Opus encoder could not be created; nothing will be sent");
        }
        _uplink.Reset();
        _streams.Start();
        _levels.clear();
        _pulledAtMs = 0;
        _transport.Open(_server, _self);

        _sessionOpen = true;
        StartDevices();
        Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->debug("Voice session open (relay {}, self {}, microphone {}, playback {})", _server.g, _self.g, _capture.IsRunning(), _localSink.IsRunning());
    }

    void VoiceClient::CloseSession() {
        if (!_sessionOpen) {
            return;
        }

        // The encoder and the frame number are the capture thread's, and the transport closes
        // under it.
        const CapturePause pause(*this);

        // The listeners are told we stopped, rather than left to work it out.
        SendPacket(_sequence++, _uplink.Close());
        _transport.Close();
        ReleaseHeard();

        _localTalking      = false;
        _localTalkingUntil = 0;
        _inputLevel        = 0.0f;
        CutGates();
        _denoiser.Reset();

        // The same peer GUID may be a different player on the next server.
        _placements.clear();
        _speakerRanges.clear();
        _speakerTiers.clear();

        _self         = MafiaNet::UNASSIGNED_RAKNET_GUID;
        _sessionOpen  = false;
        _transmitting = false;

        // Nothing to capture or play between servers, and holding the microphone open there would
        // leave the OS recording indicator lit in the main menu.
        StopDevices();

        // After the device thread has gone: nothing is playing them any more. Stopped, so that
        // a frame the network thread is still carrying does not outlive the session.
        _streams.Stop();
        _levels.clear();

        Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->debug("Voice session closed");
    }

    void VoiceClient::StartDevices() {
        // Idempotent: both return true when already running.
        if (_sink == &_localSink && !_localSink.Start()) {
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("Voice: playback unavailable; remote players will be inaudible");
        }

        if (!_source->Start()) {
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("Voice: no microphone; push-to-talk will do nothing");
        }
        RefreshSourceRunning();
    }

    void VoiceClient::StopDevices() {
        _source->Stop();
        _localSink.Stop();
        RefreshSourceRunning();
        ClearPendingCapture();
    }

    void VoiceClient::FollowConnection() {
        if (_client == nullptr || _client->GetConnectionCount() == _connection) {
            return;
        }
        _connection = _client->GetConnectionCount();
        ForgetPlayerVolumes();
        _inMix.clear();
        _mixEndedAtMs.clear();
        _preferenceSent = false;
        _tierSent       = false;
        _tierSentAtMs   = 0;
        if (_sessionOpen && _server != _client->GetServerGuid()) {
            CloseSession();
        }
        _server = MafiaNet::UNASSIGNED_RAKNET_GUID;
    }

    void VoiceClient::UpdateSession() {
        FollowConnection();
        const bool connected = _client->GetConnectionState() == Networking::PeerState::CONNECTED;

        if (!connected) {
            if (_sessionOpen) {
                CloseSession();
            }

            // The next server inherits nothing from this one.
            _server              = MafiaNet::UNASSIGNED_RAKNET_GUID;
            _preferenceSent      = false;
            _tierSent            = false;
            _tierSentAtMs        = 0;
            _defaultSpeakerRange = kDefaultProximityRange;
            _tierRanges          = kDefaultTierRanges;
            ForgetPlayerVolumes();
            _inMix.clear();
            _mixEndedAtMs.clear();
            return;
        }

        if (_server == MafiaNet::UNASSIGNED_RAKNET_GUID) {
            _server = _client->GetServerGuid();
        }

        // Announced whether or not a session follows: voice being off is exactly what lets
        // the server stop relaying frames we would drop.
        if (!_preferenceSent) {
            PublishPreference();
        }

        // Whether or not a session follows, like the preference: the tier is how far our voice
        // would carry, and the others draw it.
        PublishTier(Utils::Time::GetTime());
        PublishPlayerVolumes();

        if (_enabled && !_sessionOpen) {
            OpenSession();
        }
        else if (!_enabled && _sessionOpen) {
            CloseSession();
        }
    }

    void VoiceClient::PublishPreference() {
        if (_client == nullptr || _server == MafiaNet::UNASSIGNED_RAKNET_GUID) {
            return;
        }

        Networking::RPC::VoicePreference payload;
        payload.enabled = _enabled;
        _client->SendRPC(payload, _server);
        _preferenceSent = true;
    }

    void VoiceClient::SetEnabled(bool enabled) {
        if (_enabled == enabled) {
            return;
        }

        _enabled = enabled;

        // Cleared before the attempt so a send that cannot land yet is retried, not lost.
        _preferenceSent = false;
        PublishPreference();

        // Re-enabling reopens from UpdateSession, once the connection is confirmed.
        if (!enabled) {
            CutGates();
            CloseSession();
        }
    }

    void VoiceClient::SetTransmitMode(TransmitMode mode) {
        const std::lock_guard gates(_gateMutex);
        if (mode == _transmitMode) {
            return;
        }

        CutGatesLocked();
        _transmitMode = mode;
    }

    void VoiceClient::SetNoiseSuppression(bool enabled) {
        const std::lock_guard gates(_gateMutex);
        _noiseSuppression = enabled;
        // The model is the capture thread's: it frees it before its next frame.
        if (!enabled) {
            _denoiserResetRequested = true;
        }
    }

    // Without a CapturePause: enumerating devices can take long enough to overflow the capture
    // ring, and IVoiceSource lets ListDevices run beside ReadFrame and IsRunning.
    std::vector<std::string> VoiceClient::ListCaptureDevices() const {
        return _source != nullptr ? _source->ListDevices() : std::vector<std::string> {};
    }

    // Paused like a change: a source is never called on two threads at once.
    std::string VoiceClient::GetCaptureDevice() const {
        const CapturePause pause(*this);
        return _source != nullptr ? _source->GetSelectedDevice() : std::string {};
    }

    void VoiceClient::SetCaptureDevice(const std::string &name) {
        const CapturePause pause(*this);
        if (_source == nullptr || _source->GetSelectedDevice() == name) {
            return;
        }

        _source->SelectDevice(name);

        // What the old microphone taught the denoiser about the room is wrong for this one.
        _denoiser.Reset();
        CutGates();

        if (_source->IsRunning()) {
            _source->Stop();
            if (!_source->Start()) {
                Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("Voice: the chosen microphone would not open; continuing listen-only");
            }
        }
        RefreshSourceRunning();
        ClearPendingCapture();
    }

    void VoiceClient::CutGates() {
        const std::lock_guard gates(_gateMutex);
        CutGatesLocked();
    }

    void VoiceClient::CutGatesLocked() {
        _ptt.Cut();
        _vad.Cut();
        _cutEpoch++;
    }

    void VoiceClient::CutPushToTalkLocked() {
        _ptt.Cut();
        if (_transmitMode == TransmitMode::PushToTalk) {
            _cutEpoch++;
        }
    }

    bool VoiceClient::TransmitAllowedLocked() const {
        const bool activity = _transmitMode == TransmitMode::VoiceActivity;
        return _sessionOpen && !_transmitBlocked && (activity || (!_inputSuppressed && !_pttBlocked));
    }

    void VoiceClient::SetPushToTalk(bool held) {
        const std::lock_guard gates(_gateMutex);
        _ptt.SetHeld(held, Utils::Time::GetTime());
    }

    void VoiceClient::SetInputSuppressed(bool suppressed) {
        const std::lock_guard gates(_gateMutex);
        _inputSuppressed = suppressed;
        if (suppressed) {
            CutPushToTalkLocked();
        }
    }

    void VoiceClient::SetPushToTalkBlocked(bool blocked) {
        const std::lock_guard gates(_gateMutex);
        _pttBlocked = blocked;
        if (blocked) {
            CutPushToTalkLocked();
        }
    }

    void VoiceClient::SetTransmitBlocked(bool blocked) {
        const std::lock_guard gates(_gateMutex);
        _transmitBlocked = blocked;
        if (blocked) {
            CutGatesLocked();
        }
    }

    void VoiceClient::SetHearingRange(float range) {
        _hearingRange = range > 0.0f ? range : 0.0f;
    }

    void VoiceClient::SetDefaultSpeakerRange(float range) {
        _defaultSpeakerRange = range > 0.0f ? range : kDefaultProximityRange;
    }

    float VoiceClient::ResolveRange(uint64_t speaker) const {
        const auto it     = _speakerRanges.find(speaker);
        const float own   = it != _speakerRanges.end() ? it->second : 0.0f;
        const float tier  = _tierRanges[static_cast<size_t>(GetSpeakerTier(speaker))];
        const float range = own > 0.0f ? own : (tier > 0.0f ? tier : _defaultSpeakerRange);

        return _hearingRange > 0.0f ? std::min(range, _hearingRange) : range;
    }

    void VoiceClient::Update() {
        if (_client == nullptr) {
            return;
        }

        const int64_t nowMs = Utils::Time::GetTime();
        _envelopeStep       = _envelopeMs != 0 ? std::min(static_cast<float>(nowMs - _envelopeMs) * 0.001f, kMaxEnvelopeStep) : 0.0f;
        _envelopeMs         = nowMs;

        UpdateSession();
        PumpCapture();
        PumpSpeakers();
        PublishWorld();
    }

    VoiceClient::CapturePause::CapturePause(const VoiceClient &client): _client(client) {
        std::unique_lock gates(_client._gateMutex);
        _client._pauses++;
        _client._pauseChanged.wait(gates, [this] {
            return !_client._captureBusy;
        });
    }

    VoiceClient::CapturePause::~CapturePause() {
        {
            const std::lock_guard gates(_client._gateMutex);
            _client._pauses--;
        }
        _client._pauseChanged.notify_all();
    }

    void VoiceClient::RunCapture() {
        // Paced by the sound card, so it has to be scheduled like the sound card's own thread.
        const AudioThreadPriority priority;

        while (_captureRun.load(std::memory_order_acquire)) {
            // A source that signals wakes this as each block lands; the timeout is only a
            // backstop. One that does not is polled.
            const bool signals = _sourceSignals.load(std::memory_order_acquire);
            _frameSignal.Wait(std::chrono::milliseconds(signals ? kCaptureSignalTimeoutMs : kCapturePollMs));
            DrainCapture();
        }
    }

    // The capture thread. Each frame is begun and ended under _gateMutex, and worked on with
    // nothing held, so the main thread waits on an encoder only to change what the encoder is.
    void VoiceClient::DrainCapture() {
        bool more = true;
        while (more && _captureRun.load(std::memory_order_acquire)) {
            CaptureView view;
            {
                std::unique_lock gates(_gateMutex);
                _pauseChanged.wait(gates, [this] {
                    return _pauses == 0;
                });
                _captureBusy          = true;
                view.nowMs            = Utils::Time::GetTime();
                view.cutEpoch         = _cutEpoch;
                view.activity         = _transmitMode == TransmitMode::VoiceActivity;
                view.allowed          = TransmitAllowedLocked();
                view.pushToTalkOpen   = _ptt.IsOpen(view.nowMs);
                view.noiseSuppression = _noiseSuppression;
                view.resetDenoiser    = std::exchange(_denoiserResetRequested, false);
            }

            more = CaptureFrame(view);

            {
                const std::lock_guard gates(_gateMutex);
                _captureBusy = false;
            }
            _pauseChanged.notify_all();
        }
    }

    bool VoiceClient::CaptureFrame(const CaptureView &view) {
        if (view.cutEpoch != _seenCutEpoch) {
            _seenCutEpoch = view.cutEpoch;
            _denoiserFed  = false;
            _gateWasOpen  = false;
            _preRollCount = 0;
            _preRollNext  = 0;
        }
        if (view.resetDenoiser) {
            _denoiser.Reset();
        }

        // A source may stop on its own (a device unplugged): the main thread learns it here.
        const bool running = _source != nullptr && _source->IsRunning();
        _sourceRunning.store(running, std::memory_order_release);
        if (!running || !_source->ReadFrame(_captureFrame.data())) {
            return false;
        }

        // Its place in time, whether or not it is sent: a listener plays a pause as long as the
        // frames that were not.
        const uint16_t sequence = _sequence++;

        // Drained whether or not we transmit: left alone the ring fills, and the next
        // push-to-talk press would send all of it before anything the player just said.
        // Push-to-talk's gate does not depend on the level, so with the key up there is nothing
        // to denoise for: the frame is thrown away. Voice activation gates on the denoised
        // level, so it has to process every frame.
        const bool denoise = view.noiseSuppression && (view.activity || (view.allowed && view.pushToTalkOpen));
        if (denoise) {
            if (!_denoiserFed) {
                _denoiser.Restart();
            }
            _denoiser.Process(_captureFrame.data());
        }
        _denoiserFed = denoise;

        const float level = FrameLevel(_captureFrame.data(), static_cast<uint32_t>(_captureFrame.size()));

        bool open = false;
        {
            const std::lock_guard gates(_gateMutex);

            // The level gate is fed while blocked too, so it does not reopen on a stale hold the
            // moment the block lifts. A cut since the frame began closes it. Push-to-talk must have
            // been open when the frame began as well: one pressed during the read would send a
            // frame that skipped the denoiser and holds audio from before the press. And it must
            // be open now, by the clock: a slow read does not outlast the release delay.
            const bool gate = view.activity ? _vad.Update(level, view.nowMs) : (view.pushToTalkOpen && _ptt.IsOpen(Utils::Time::GetTime()));
            open            = view.allowed && gate && _cutEpoch == view.cutEpoch;
            if (!open) {
                CountFrameLocked(level, false);
            }
        }

        if (!open) {
            _gateWasOpen = false;
            if (view.activity) {
                KeepPreRoll(_captureFrame.data());
            }
            // The first closed frame after speech goes out as the pause marker.
            SendPacket(sequence, _uplink.Close());
            return true;
        }

        // Push-to-talk never sends what came before the key: that is audio the player did not
        // choose to send. Voice activation does, because the frame that crossed the threshold
        // is already part of the word.
        if (!_gateWasOpen && view.activity) {
            SendPreRoll(sequence, view.cutEpoch);
        }
        _gateWasOpen = true;

        // Empty in a silence Opus recognised (DTX): the gate is open, and nothing needs saying.
        const std::span<const uint8_t> packet = _uplink.Encode(_captureFrame.data());
        const std::lock_guard gates(_gateMutex);
        CountFrameLocked(level, SendAudioLocked(sequence, packet, view.cutEpoch));
        return true;
    }

    // The main thread's half: what the capture thread drained since the last tick becomes the
    // talking state and the meters.
    void VoiceClient::PumpCapture() {
        const int64_t nowMs = Utils::Time::GetTime();

        uint32_t frames = 0;
        float loudest   = 0.0f;
        float heard     = 0.0f;
        bool sent       = false;
        bool gateOpen   = false;
        {
            const std::lock_guard gates(_gateMutex);
            frames              = std::exchange(_pendingFrames, 0u);
            loudest             = std::exchange(_pendingLoudest, 0.0f);
            heard               = std::exchange(_pendingHeard, 0.0f);
            sent                = std::exchange(_pendingSent, false);
            const bool activity = _transmitMode == TransmitMode::VoiceActivity;
            gateOpen            = TransmitAllowedLocked() && (activity ? _vad.IsOpen() : _ptt.IsOpen(nowMs));
        }

        if (!_sourceRunning.load(std::memory_order_acquire)) {
            _localLevel   = 0.0f;
            _inputLevel   = 0.0f;
            _localTalking = false;
            _transmitting = false;
            return;
        }

        _transmitting = sent;

        // Debounced like the server's inbound frames, so a tick that drained nothing does not
        // flicker the edge. Closing the gate cuts it immediately.
        if (_transmitting) {
            _localTalkingUntil = nowMs + static_cast<int64_t>(kTalkingTimeoutMs);
        }
        _localTalking = gateOpen && nowMs < _localTalkingUntil;

        // From what we send, so a blocked transmit reads as silence. A tick with no frame holds.
        if (frames > 0) {
            _localLevel = FollowEnvelope(_localLevel, sent ? loudest : 0.0f, _envelopeStep);
            _inputLevel = FollowEnvelope(_inputLevel, heard, _envelopeStep, kInputMeterFloor);
        }
        else if (!gateOpen) {
            _localLevel = FollowEnvelope(_localLevel, 0.0f, _envelopeStep);
        }
    }

    void VoiceClient::RefreshSourceRunning() {
        _sourceRunning.store(_source != nullptr && _source->IsRunning(), std::memory_order_release);
    }

    void VoiceClient::ClearPendingCapture() {
        const std::lock_guard gates(_gateMutex);
        _pendingFrames  = 0;
        _pendingLoudest = 0.0f;
        _pendingHeard   = 0.0f;
        _pendingSent    = false;
    }

    void VoiceClient::KeepPreRoll(const int16_t *frame) {
        std::copy(frame, frame + kFrameSamples, _preRoll[_preRollNext].begin());
        _preRollNext  = (_preRollNext + 1) % kVoiceActivationPreRollFrames;
        _preRollCount = std::min(_preRollCount + 1, kVoiceActivationPreRollFrames);
    }

    void VoiceClient::SendPreRoll(uint16_t sequence, uint32_t cutEpoch) {
        // Oldest first: once the ring is full, the next write position is the oldest entry.
        const uint32_t first = (_preRollNext + kVoiceActivationPreRollFrames - _preRollCount) % kVoiceActivationPreRollFrames;
        for (uint32_t i = 0; i < _preRollCount; i++) {
            const uint16_t captured               = static_cast<uint16_t>(sequence - (_preRollCount - i));
            const std::span<const uint8_t> packet = _uplink.Encode(_preRoll[(first + i) % kVoiceActivationPreRollFrames].data());
            const std::lock_guard gates(_gateMutex);
            if (!SendAudioLocked(captured, packet, cutEpoch)) {
                break;
            }
        }
        _preRollCount = 0;
        _preRollNext  = 0;
    }

    void VoiceClient::SendPacket(uint16_t sequence, std::span<const uint8_t> packet) {
        if (!packet.empty()) {
            _transport.Send(sequence, packet);
        }
    }

    void VoiceClient::CountFrameLocked(float level, bool sent) {
        _pendingFrames++;
        _pendingHeard = std::max(_pendingHeard, level);
        if (sent) {
            _pendingLoudest = std::max(_pendingLoudest, level);
            _pendingSent    = true;
        }
    }

    bool VoiceClient::SendAudioLocked(uint16_t sequence, std::span<const uint8_t> packet, uint32_t cutEpoch) {
        // Encoded with nothing held, queued under the lock a cut takes: once a cut returns, no
        // audio from before it goes out. Send only copies the packet onto RakPeer's queue.
        if (_cutEpoch != cutEpoch) {
            return false;
        }
        SendPacket(sequence, packet);
        return true;
    }

    void VoiceClient::PumpSpeakers() {
        if (!_sessionOpen) {
            return;
        }

        const int64_t nowMs = Utils::Time::GetTime();

        // The built-in device plays the streams from its own thread. An engine sink, or a machine
        // with no playback device, has no such thread: the streams are played from here, as many
        // whole frames as the time that passed, so they keep the talkers' pace either way.
        if (_sink == &_localSink && _localSink.IsRunning()) {
            _pulledAtMs = 0;
        }
        else {
            if (_pulledAtMs == 0) {
                _pulledAtMs = nowMs;
            }

            const int64_t due = (nowMs - _pulledAtMs) / kFrameMs;
            _pulledAtMs += due * kFrameMs;

            // A long frame: each speaker keeps their newest audio and loses the rest, however
            // long it lasted. Someone who only began to speak during it has less than that
            // waiting, and loses nothing.
            if (due > kMaxCatchUpFrames) {
                _streams.DropBacklog(static_cast<uint32_t>(kMaxCatchUpFrames), nowMs);
            }

            // A sink may do anything from Submit: remove a speaker, change the sink, turn voice
            // off. What was taken for a speaker or a sink that has gone since is not handed over.
            IVoiceSink *const sink = _sink;
            for (int64_t i = 0; i < std::min(due, kMaxCatchUpFrames) && _sessionOpen && _sink == sink; i++) {
                _pulled.clear();
                _streams.Render(kFrameSamples, nowMs, [this](uint64_t speaker, const int16_t *pcm, uint32_t count, uint32_t offset) {
                    // Whole frames only: Realign keeps the streams on frame boundaries here.
                    if (count == kFrameSamples && offset == 0) {
                        PulledFrame &frame = _pulled.emplace_back();
                        frame.speaker      = speaker;
                        std::copy(pcm, pcm + kFrameSamples, frame.pcm.begin());
                    }
                });

                for (const PulledFrame &frame : _pulled) {
                    if (!_sessionOpen || _sink != sink || !_streams.Has(frame.speaker)) {
                        continue;
                    }
                    sink->Submit(frame.speaker, frame.pcm.data(), kFrameSamples);
                }
            }
        }

        // Voice was turned off from inside a Submit: there is nobody left to look after.
        if (!_sessionOpen) {
            return;
        }

        _released.clear();
        _streams.ReleaseSilent(nowMs, _released);
        for (const uint64_t released : _released) {
            _levels.erase(released);
            _sink->ReleaseSpeaker(released);
        }

        _streams.Snapshot(_heard);
        for (const VoiceStreams::Heard &heard : _heard) {
            float &level = _levels[heard.speaker];
            level        = FollowEnvelope(level, heard.level, _envelopeStep);
        }
    }

    void VoiceClient::PublishWorld() {
        _published.clear();

        for (const VoiceStreams::Heard &heard : _heard) {
            const auto it = _placements.find(heard.speaker);
            if (it == _placements.end()) {
                continue;
            }

            _published.push_back(it->second.placement);
            _published.back().range = ResolveRange(heard.speaker);
            // A mix comes as one of its members, whose volume is not everybody's.
            _published.back().volume = _inMix.contains(heard.speaker) ? 1.0f : GetPlayerVolume(it->second.player);
        }

        // Without a listener every gain is computed against the origin, so a mod that forgot
        // to publish one would debug silence.
        if (!_listenerSet && !_listenerWarned && !_published.empty()) {
            _listenerWarned = true;
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("Voice: no listener transform published; call VoiceClient::SetListenerTransform from the game camera");
        }

        // To the installed sink: an engine sink positions its own voices, and this is the
        // only thing that tells it where anyone is.
        _sink->PublishWorld(_listener, _published.data(), _published.size());
    }

    void VoiceClient::ReleaseHeard() {
        _streams.Snapshot(_heard);
        for (const VoiceStreams::Heard &heard : _heard) {
            if (_sink != nullptr) {
                _sink->ReleaseSpeaker(heard.speaker);
            }
        }
        _heard.clear();
    }

    void VoiceClient::OnCrowdTalkers(const Networking::RPC::VoiceCrowdTalkers &changes) {
        FollowConnection();
        const int64_t nowMs = Utils::Time::GetTime();
        std::erase_if(_mixEndedAtMs, [nowMs](const auto &entry) {
            return nowMs - entry.second >= static_cast<int64_t>(kSpeakerTalkingHoldMs);
        });

        for (const uint64_t player : changes.gone) {
            const auto it = _inMix.find(player);
            if (it == _inMix.end()) {
                continue;
            }
            if (it->second.voice == player && !it->second.talks) {
                _mixEndedAtMs[player] = nowMs;
            }
            _inMix.erase(it);
        }
        for (const Networking::RPC::VoiceCrowdTalkers::Mix &mix : changes.mixes) {
            _inMix[mix.voice] = {mix.voice, mix.voiceTalks};
            for (const uint64_t talker : mix.talkers) {
                _inMix[talker] = {mix.voice, true};
            }
        }
    }

    bool VoiceClient::IsRestOfMix(uint64_t speaker, int64_t nowMs) const {
        const auto ended = _mixEndedAtMs.find(speaker);
        if (ended == _mixEndedAtMs.end() || nowMs - ended->second >= static_cast<int64_t>(kSpeakerTalkingHoldMs)) {
            return false;
        }
        // Its last packets may come a little after the word that it ended.
        return _streams.LastAudioMs(speaker) <= ended->second + static_cast<int64_t>(kCrowdTalkersMs);
    }

    bool VoiceClient::IsSpeakerTalking(uint64_t speaker) const {
        if (speaker == 0 || !_sessionOpen) {
            return false;
        }
        if (const auto it = _inMix.find(speaker); it != _inMix.end()) {
            return it->second.talks;
        }

        const int64_t nowMs = Utils::Time::GetTime();
        // From when their audio last arrived: what is still waiting to be played is well inside
        // the hold.
        return !IsRestOfMix(speaker, nowMs) && _streams.HasSpoken(speaker, nowMs, static_cast<int64_t>(kSpeakerTalkingHoldMs));
    }

    float VoiceClient::GetSpeakerLevel(uint64_t speaker) const {
        // Somebody in a mix is as loud as the mix: their own share of it is not known, and their mouth
        // moves with what is heard.
        if (const auto mixed = _inMix.find(speaker); mixed != _inMix.end()) {
            if (!mixed->second.talks) {
                return 0.0f;
            }
            speaker = mixed->second.voice;
        }
        else if (IsRestOfMix(speaker, Utils::Time::GetTime())) {
            return 0.0f;
        }
        const auto it = _levels.find(speaker);
        return it != _levels.end() ? it->second : 0.0f;
    }

    void VoiceClient::BeginSpeakerUpdate() {
        _placementGeneration++;
    }

    void VoiceClient::EndSpeakerUpdate() {
        for (auto it = _placements.begin(); it != _placements.end();) {
            if (it->second.generation == _placementGeneration) {
                ++it;
                continue;
            }

            // No longer replicated. Their stream, if they are still being relayed, plays itself out
            // unplaced and goes with their silence.
            it = _placements.erase(it);
        }
    }

    bool VoiceClient::IsSelf(uint64_t speaker) const {
        return _sessionOpen && speaker == static_cast<uint64_t>(MafiaNet::ToPeerGuid(_self));
    }

    void VoiceClient::SetSpeakerPosition(uint64_t speaker, const glm::vec3 &position, uint64_t player) {
        if (speaker == 0 || IsSelf(speaker)) {
            return;
        }

        PlacementEntry &entry    = _placements[speaker];
        entry.placement.speaker  = speaker;
        entry.placement.position = position;
        entry.player             = player;
        entry.generation         = _placementGeneration;
    }

    void VoiceClient::SetSpeakerRange(uint64_t speaker, float range, VoiceTier tier) {
        if (speaker == 0 || tier >= VoiceTier::Count) {
            return;
        }

        if (IsOwnGuid(speaker)) {
            // The server's answer to a request we sent is not news, and adopting it would undo
            // a newer press still waiting its turn. A tier we never asked for is the server's
            // decision, and wins.
            if (_tierSent && tier != _sentTier) {
                _tier          = tier;
                _sentTier      = tier;
                _tierShownAtMs = Utils::Time::GetTime();
            }
            return;
        }

        if (range > 0.0f) {
            _speakerRanges[speaker] = range;
        }
        else {
            _speakerRanges.erase(speaker);
        }

        if (tier != VoiceTier::Normal) {
            _speakerTiers[speaker] = tier;
        }
        else {
            _speakerTiers.erase(speaker);
        }
    }

    VoiceTier VoiceClient::GetSpeakerTier(uint64_t speaker) const {
        const auto it = _speakerTiers.find(speaker);
        return it != _speakerTiers.end() ? it->second : VoiceTier::Normal;
    }

    bool VoiceClient::IsOwnGuid(uint64_t speaker) const {
        if (_client == nullptr || _client->GetPeer() == nullptr) {
            return false;
        }

        const MafiaNet::RakNetGUID self = _client->GetPeer()->GetMyGUID();
        return self != MafiaNet::UNASSIGNED_RAKNET_GUID && speaker == static_cast<uint64_t>(MafiaNet::ToPeerGuid(self));
    }

    void VoiceClient::SetTier(VoiceTier tier) {
        if (tier >= VoiceTier::Count) {
            return;
        }

        if (tier == _tier) {
            return;
        }

        // Sent from Update, which paces it: a key pressed three times in a frame is one request.
        _tier          = tier;
        _tierShownAtMs = Utils::Time::GetTime();
    }

    void VoiceClient::CycleTier(uint32_t steps) {
        constexpr uint32_t kTiers = static_cast<uint32_t>(VoiceTier::Count);
        SetTier(static_cast<VoiceTier>((static_cast<uint32_t>(_tier) + steps) % kTiers));
    }

    float VoiceClient::GetIndicatorAlpha() const {
        if (_localTalking) {
            return 1.0f;
        }
        if (_tierShownAtMs == 0) {
            return 0.0f;
        }

        const int64_t left = static_cast<int64_t>(kTierShownMs) - (Utils::Time::GetTime() - _tierShownAtMs);
        return std::clamp(static_cast<float>(left) / static_cast<float>(kTierFadeMs), 0.0f, 1.0f);
    }

    void VoiceClient::PublishTier(int64_t nowMs) {
        if (_client == nullptr || _server == MafiaNet::UNASSIGNED_RAKNET_GUID) {
            return;
        }
        if (_tierSent && _sentTier == _tier) {
            return;
        }
        if (_tierSentAtMs != 0 && (nowMs - _tierSentAtMs) < static_cast<int64_t>(kTierRequestIntervalMs)) {
            return;
        }

        Networking::RPC::VoiceTierRequest payload;
        payload.tier = static_cast<uint8_t>(_tier);
        _client->SendRPC(payload, _server);
        _sentTier     = _tier;
        _tierSent     = true;
        _tierSentAtMs = nowMs;
    }

    void VoiceClient::SetPlayerVolume(uint64_t player, float volume) {
        // std::clamp passes NaN through, and one in the mix silences everybody.
        if (player == 0 || !std::isfinite(volume)) {
            return;
        }

        // Set on a new connection before its first Update, it must not go with the last one's.
        FollowConnection();

        const float clamped = std::clamp(volume, 0.0f, kMaxVolume);
        const bool adjusted = clamped != 1.0f;
        if (adjusted != _playerVolumes.contains(player)) {
            _playerVolumeChanges[player] = adjusted;
        }
        if (adjusted) {
            _playerVolumes[player] = clamped;
        }
        else {
            _playerVolumes.erase(player);
        }
    }

    float VoiceClient::GetPlayerVolume(uint64_t player) const {
        const auto it = _playerVolumes.find(player);
        return it != _playerVolumes.end() ? it->second : 1.0f;
    }

    void VoiceClient::PublishPlayerVolumes() {
        // From Update, so that a slider dragged across 1 several times in a frame is one change.
        // Those back at 1 go first: at kMaxHeardApart, they make the room the others take.
        Networking::RPC::VoicePlayerVolumes payload;
        for (const bool adjusted : {false, true}) {
            for (const auto &[player, change] : _playerVolumeChanges) {
                if (change != adjusted) {
                    continue;
                }
                payload.changes.push_back({player, adjusted});
                if (payload.changes.size() == Networking::RPC::VoicePlayerVolumes::kMaxChanges) {
                    _client->SendRPC(payload, _server);
                    payload.changes.clear();
                }
            }
        }
        if (!payload.changes.empty()) {
            _client->SendRPC(payload, _server);
        }
        _playerVolumeChanges.clear();
    }

    void VoiceClient::ForgetPlayerVolumes() {
        _playerVolumes.clear();
        _playerVolumeChanges.clear();
    }

    void VoiceClient::RemoveSpeaker(uint64_t speaker) {
        _placements.erase(speaker);
        _speakerRanges.erase(speaker);
        _speakerTiers.erase(speaker);

        _streams.Remove(speaker);
        _levels.erase(speaker);
        if (_sink != nullptr) {
            _sink->ReleaseSpeaker(speaker);
        }
    }

    void VoiceClient::SetSink(IVoiceSink *sink) {
        IVoiceSink *next = sink != nullptr ? sink : static_cast<IVoiceSink *>(&_localSink);
        if (next == _sink) {
            return;
        }

        // Hand everyone back before switching, so an outgoing engine sink is never left holding
        // voices it will not be told to release.
        ReleaseHeard();

        _sink = next;

        if (next == &_localSink) {
            // Outside a session there is no device open to hand back to; OpenSession starts it.
            if (_sessionOpen) {
                _localSink.Start();
            }
        }
        else {
            // Only one renderer at a time.
            _localSink.Stop();
            // The device took blocks of its own size and may have left every speaker part-way
            // through a frame; a sink is handed whole ones.
            _streams.Realign();
        }
    }

    void VoiceClient::SetSource(IVoiceSource *source) {
        const CapturePause pause(*this);
        IVoiceSource *next = source != nullptr ? source : static_cast<IVoiceSource *>(&_capture);
        if (next == _source) {
            return;
        }

        // One holder at a time, outgoing one closed first: an exclusive-mode capture device
        // would otherwise refuse to open for whoever takes over.
        _source->Stop();
        _source->SetFrameSignal(nullptr);
        _source = next;
        _sourceSignals.store(_source->SetFrameSignal(&_frameSignal), std::memory_order_release);
        // The capture thread may be waiting out the old source's timeout; it takes the new one's.
        _frameSignal.Notify();

        // Outside a session there is no microphone to open yet; OpenSession starts it.
        if (_sessionOpen && !_source->Start()) {
            Logging::GetLogger(FRAMEWORK_INNER_CLIENT)->warn("Voice: no microphone; push-to-talk will do nothing");
        }
        RefreshSourceRunning();
        ClearPendingCapture();
    }
} // namespace Framework::Voice
