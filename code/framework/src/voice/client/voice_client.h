/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "audio_device.h"
#include "frame_signal.h"
#include "i_voice_sink.h"
#include "i_voice_source.h"
#include "microphone_leveller.h"
#include "mixer.h"
#include "noise_suppressor.h"
#include "push_to_talk_gate.h"
#include "spatial_mix.h"
#include "voice/voice_config.h"
#include "voice/voice_uplink.h"
#include "voice_activity_gate.h"
#include "voice_streams.h"
#include "voice_transport.h"

#include <mafianet/types.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace Framework::Networking::RPC {
    struct VoiceCrowdTalkers;
} // namespace Framework::Networking::RPC

namespace Framework::Networking {
    class NetworkClient;
} // namespace Framework::Networking

namespace Framework::Voice {
    // What opens the microphone.
    enum class TransmitMode : uint8_t {
        // A held key, plus the release delay.
        PushToTalk,
        // The microphone's own level crossing a threshold, plus a hold. No key at all.
        VoiceActivity,
    };

    // Built-in output path: every speaker's stream mixed into the default playback device with
    // distance attenuation and constant-power panning.
    //
    // The device thread takes the audio straight from the streams (VoiceStreams::Render), on its
    // own clock, so what a listener hears does not depend on the game's frame rate. Nothing is
    // submitted to it: Submit is how an engine sink is fed.
    class LocalVoiceSink final: public IVoiceSink {
      public:
        explicit LocalVoiceSink(VoiceStreams &streams): _streams(streams) {}
        ~LocalVoiceSink() override;

        // The device thread holds a pointer to this object.
        LocalVoiceSink(const LocalVoiceSink &)            = delete;
        LocalVoiceSink &operator=(const LocalVoiceSink &) = delete;

        // False when there is no playback device; the sink stays inert.
        bool Start();
        // Idempotent. Joins the device thread.
        void Stop();

        bool IsRunning() const {
            return _device.IsRunning();
        }

        void Submit(uint64_t, const int16_t *, uint32_t) override {}
        void ReleaseSpeaker(uint64_t) override {}

        void PublishWorld(const ListenerTransform &listener, const SpeakerPlacement *speakers, size_t count) override {
            _mix.Publish(listener, speakers, count);
        }

        void SetMasterVolume(float volume) {
            _mix.SetMasterVolume(volume);
        }

        float GetMasterVolume() const {
            return _mix.GetMasterVolume();
        }

        void SetFullVolumeFraction(float fraction) {
            _mix.SetFullVolumeFraction(fraction);
        }

        float GetFullVolumeFraction() const {
            return _mix.GetFullVolumeFraction();
        }

      private:
        static void Render(float *stereoOut, uint32_t frameCount, void *user);

        VoiceStreams &_streams;
        SpatialMix _mix;
        PlaybackDevice _device;
    };

    // Client half of voice: the relay session, the microphone's gates, and who is heard where.
    // Main thread only. What crosses threads is behind it: relayed frames are taken on RakPeer's
    // network thread (VoiceTransport) into one stream per speaker (VoiceStreams), and played from
    // there by the device thread, or by Update for an engine sink. The microphone is read,
    // denoised, encoded and sent on a capture thread of this client's own, woken by the source.
    class VoiceClient final {
      public:
        VoiceClient();
        ~VoiceClient();

        // The transport's address is registered with RakPeer.
        VoiceClient(const VoiceClient &)            = delete;
        VoiceClient &operator=(const VoiceClient &) = delete;

        // Attaches to the peer. The audio devices open with the relay session rather than here.
        bool Init(Networking::NetworkClient *client);
        // Idempotent.
        void Shutdown();

        // Once per client tick.
        void Update();

        // --- player settings ---

        // Off closes the session outright: no capture, playback or decoding, and the server is
        // told to stop relaying to this client.
        void SetEnabled(bool enabled);

        bool IsEnabled() const {
            return _enabled;
        }

        // Ceiling on how far this client hears, in world units; <= 0 for none. Can only
        // narrow the server's range -- a talker past that is never relayed in the first place.
        void SetHearingRange(float range);

        float GetHearingRange() const {
            return _hearingRange;
        }

        // The server's radius, for talkers with no override. Set from the VoiceSettings RPC.
        void SetDefaultSpeakerRange(float range);

        float GetDefaultSpeakerRange() const {
            return _defaultSpeakerRange;
        }

        // Each tier's radius, 0 where it carries the default range. Also from VoiceSettings.
        void SetTierRanges(const VoiceTierRanges &ranges) {
            _tierRanges = ranges;
        }

        // How far the player projects their voice. Kept across servers as the player's choice,
        // and requested from each one: the server rate-limits and decides, and a tier it sets
        // on its own comes back here. Count is ignored.
        void SetTier(VoiceTier tier);

        VoiceTier GetTier() const {
            return _tier;
        }

        // Steps whisper, normal, shout and round again, `steps` times: what a tier key does.
        void CycleTier(uint32_t steps = 1);

        // How visible the local player's own voice indicator should be, in [0, 1]: full while
        // talking, and fading out for kTierShownMs after the tier changed, the server's doing
        // included. 0 means draw nothing.
        float GetIndicatorAlpha() const;

        // --- microphone ---

        // Push-to-talk by default. Switching cuts whatever the old mode had open.
        void SetTransmitMode(TransmitMode mode);

        TransmitMode GetTransmitMode() const {
            return _transmitMode;
        }

        // Voice activation's trigger level, as full-scale RMS in [0, 1] -- the scale
        // GetInputLevel reports, so a settings UI can draw one against the other.
        void SetVoiceActivationThreshold(float threshold) {
            const std::lock_guard gates(_gateMutex);
            _vad.SetThreshold(threshold);
        }

        float GetVoiceActivationThreshold() const {
            return _vad.GetThreshold();
        }

        // How long voice activation stays open after the level drops, in milliseconds.
        void SetVoiceActivationHold(uint32_t ms) {
            const std::lock_guard gates(_gateMutex);
            _vad.SetHold(ms);
        }

        uint32_t GetVoiceActivationHold() const {
            return _vad.GetHold();
        }

        // RNNoise over the microphone, ahead of the level, the gate and the encoder. Off by
        // default: it colours some voices, and it costs about 0.3ms of the capture thread per
        // 20ms frame -- paid on every frame under voice activation, which has to hear
        // everything to gate it, and only while the key is down under push-to-talk.
        void SetNoiseSuppression(bool enabled);

        bool IsNoiseSuppressionEnabled() const {
            return _noiseSuppression;
        }

        // Brings the voice we send to one level, whatever the microphone (MicrophoneLeveller). On by
        // default. The threshold of voice activation and the input meter go by the microphone
        // itself. It has RNNoise tell speech from noise, whether or not that filters, at the same
        // cost, on the frames that are sent only.
        void SetAutomaticGain(bool enabled);

        bool IsAutomaticGainEnabled() const {
            return _automaticGain;
        }

        // The recording devices the installed source can open, and the one it opens. An engine
        // source that cannot choose lists none. Changing it restarts a running microphone.
        std::vector<std::string> ListCaptureDevices() const;
        void SetCaptureDevice(const std::string &name);
        std::string GetCaptureDevice() const;

        // The raw key state. Gating conditions belong in SetPushToTalkBlocked: folded in here they
        // would extend the release delay rather than cut it. Ignored under voice activation.
        void SetPushToTalk(bool held);

        bool IsPushToTalkHeld() const {
            return _ptt.IsHeld();
        }

        // Milliseconds, clamped to kMaxPushToTalkReleaseMs. 0 stops on release.
        void SetPushToTalkReleaseDelay(uint32_t ms) {
            const std::lock_guard gates(_gateMutex);
            _ptt.SetReleaseDelay(ms);
        }

        uint32_t GetPushToTalkReleaseDelay() const {
            return _ptt.GetReleaseDelay();
        }

        // The push-to-talk binding, as a Win32 virtual-key code. Stored, not polled: the host
        // mod polls it and feeds the result back through SetPushToTalk.
        void SetPushToTalkKey(int virtualKey) {
            _pushToTalkKey = virtualKey;
        }

        int GetPushToTalkKey() const {
            return _pushToTalkKey;
        }

        // False outside a session, and inside one when the installed source found no
        // microphone -- the client is listen-only.
        bool HasMicrophone() const {
            return _sourceRunning.load(std::memory_order_acquire);
        }

        // Whether the built-in output has its sound card: false outside a session, without a card, and while
        // an engine sink plays instead.
        bool HasPlaybackDevice() const {
            return _localSink.IsRunning();
        }
        bool IsTransmitting() const {
            return _transmitting;
        }

        // --- speech envelope ---

        // Smoothed loudness in [0, 1] of the frames handed to the sink, for mouth animation.
        float GetSpeakerLevel(uint64_t speaker) const;

        // The tier a remote talker chose, for drawing it. Normal until the server says.
        VoiceTier GetSpeakerTier(uint64_t speaker) const;

        // The same for our own microphone; non-zero only while transmitting.
        float GetLocalLevel() const {
            return _localLevel;
        }

        // How loud the microphone is, sent or not, before the gate -- and after noise
        // suppression wherever it runs, which under voice activation is everywhere. What a
        // sensitivity setting is tuned against. 0 while no microphone is open.
        float GetInputLevel() const {
            return _inputLevel;
        }

        // --- talking state ---

        // Whether the local player is speaking -- push-to-talk held or voice activation open,
        // and audio going out -- debounced so a tick that drained no capture frame does not
        // read as a stop. A remote talker's counterpart is IsSpeakerTalking, which answers
        // for this client's playback rather than for the other player.
        bool IsLocalTalking() const {
            return _localTalking;
        }

        // From the VoiceCrowdTalkers RPC: who talks inside the mixes the server sends for a crowd's farther
        // voices. The two below then answer for each of them as for anyone heard alone.
        void OnCrowdTalkers(const Networking::RPC::VoiceCrowdTalkers &changes);

        // Whether this client is hearing `speaker` right now, held across the gaps between
        // words for kSpeakerTalkingHoldMs. A fact about this client's playback, not the other
        // player: someone out of range or muted for us reads as silent.
        bool IsSpeakerTalking(uint64_t speaker) const;

        // --- spatialisation ---

        // The one thing the framework cannot derive itself, since it depends on the game
        // camera. Z-up games must pass up as +Z; the mixer's +Y default collapses the pan.
        void SetListenerTransform(const ListenerTransform &listener) {
            _listener    = listener;
            _listenerSet = true;
        }

        const ListenerTransform &GetListenerTransform() const {
            return _listener;
        }

        // Speakers not named between these two calls are dropped. The client Instance drives
        // a pass per tick from the replicated entity set.
        void BeginSpeakerUpdate();
        void EndSpeakerUpdate();

        // A speaker with no known position is played out but not placed, so the built-in mixer
        // leaves them silent. Our own GUID is ignored. `player` is the network id of their avatar,
        // which SetPlayerVolume knows them by; 0 leaves them at 1.
        void SetSpeakerPosition(uint64_t speaker, const glm::vec3 &position, uint64_t player = 0);
        // From the VoiceSpeakerRange RPC. A range <= 0 falls back to the tier's radius. Our own
        // GUID carries the tier the server holds us on, adopted when it is not the one we asked for.
        void SetSpeakerRange(uint64_t speaker, float range, VoiceTier tier);
        void RemoveSpeaker(uint64_t speaker);

        // How loud the local player hears one other player, on top of the master volume and the
        // distance: 1 is as spoken, clamped to [0, kMaxVolume]. `player` is the network id of their
        // avatar, which need not be streamed in. Kept for the connection. An id is never given
        // twice, so somebody who leaves and comes back starts at 1 again. A crowd's mix is one voice
        // of many people and plays at 1: who is in one is only turned once they are near enough to
        // be sent alone. The server's mute (Voice.setLocalMute) is what silences somebody everywhere.
        void SetPlayerVolume(uint64_t player, float volume);
        float GetPlayerVolume(uint64_t player) const;

        // Ignores the push-to-talk key, cutting the release delay short. Set by the client Instance
        // only while the player types (Instance::IsTextInputActive), so a bound letter cannot also
        // transmit. Voice activation is unaffected: typing is no reason to stop hearing the player.
        void SetInputSuppressed(bool suppressed);

        // The host's half of the same key block, for what only it knows: a text field or key
        // capture of its own. Ored with the framework's, so neither side clears the other's.
        void SetPushToTalkBlocked(bool blocked);

        // Blocks transmission in every mode: no local player, or a gamemode muting the player.
        void SetTransmitBlocked(bool blocked);

        // --- output ---

        // Redirects decoded audio to a game engine; nullptr restores the built-in mixer.
        // The built-in device is stopped while a custom sink is installed, and Update hands the
        // sink each speaker's audio in whole 20ms frames, as many as the time since the last one.
        void SetSink(IVoiceSink *sink);

        IVoiceSink *GetSink() const {
            return _sink;
        }

        // --- input ---

        // Takes the microphone from a game engine instead of the built-in capture device;
        // nullptr restores the built-in one. The two never hold the microphone at once. Waits
        // for the capture thread to finish the frame it is on: once this returns, the outgoing
        // source is called no more and may be destroyed.
        void SetSource(IVoiceSource *source);

        // Holds the capture thread between two frames for as long as it lives, so the main thread
        // can change what that thread owns: the source, the encoder, the denoiser, the session. Also for a
        // caller whose changes must not be heard one by one.
        // Waits for at most the frame in hand. Nests.
        class CapturePause final {
          public:
            explicit CapturePause(const VoiceClient &client);
            ~CapturePause();
            CapturePause(const CapturePause &)            = delete;
            CapturePause &operator=(const CapturePause &) = delete;

          private:
            const VoiceClient &_client;
        };

        IVoiceSource *GetSource() const {
            return _source;
        }

        // The player's voice volume, in [0, 4]. Stored on the built-in mixer, which applies it;
        // an engine sink reads it back and applies it on whatever its engine mixes voice into,
        // the same way it reads the rolloff below.
        void SetMasterVolume(float volume) {
            _localSink.SetMasterVolume(volume);
        }

        float GetMasterVolume() const {
            return _localSink.GetMasterVolume();
        }

        // Rolloff shape: the fraction of range within which a speaker is at full volume. Raising
        // it flattens the near field without moving the cutoff, which is the knob a player who
        // says "I can't hear anyone standing next to me" actually needs.
        //
        // Stored on the built-in mixer, but it describes the curve rather than the renderer, so
        // an engine sink reads it back and shapes its own attenuation the same way.
        void SetFullVolumeFraction(float fraction) {
            _localSink.SetFullVolumeFraction(fraction);
        }

        float GetFullVolumeFraction() const {
            return _localSink.GetFullVolumeFraction();
        }

      private:
        // Tagged with the pass that last touched it, so EndSpeakerUpdate can retire the rest.
        struct PlacementEntry {
            SpeakerPlacement placement;
            uint64_t player     = 0; // the network id of their avatar
            uint32_t generation = 0;
        };

        // The server GUID and our own only exist while connected, so the session is opened
        // and closed around each connection rather than at Init.
        void UpdateSession();
        void OpenSession();
        void CloseSession();

        // Tells the server whether to keep relaying to us. No-op until the connection settles.
        void PublishPreference();

        // Requests the tier the player chose, at most once per kTierRequestIntervalMs.
        void PublishTier(int64_t nowMs);

        // Our peer GUID whether or not a session is open, unlike IsSelf.
        bool IsOwnGuid(uint64_t speaker) const;

        // Own override, else the tier's radius, else the server default, then narrowed by the
        // hearing range.
        float ResolveRange(uint64_t speaker) const;

        // Opened with the session, not at Init: miniaudio's WASAPI backend CoInitializes the
        // calling thread into the MTA and holds it, and an injected mod's Init can run before the
        // host game has chosen its own apartment. See Init.
        void StartDevices();
        void StopDevices();

        // What the capture thread takes from the main thread's settings for one frame.
        struct CaptureView {
            int64_t nowMs         = 0;
            uint32_t cutEpoch     = 0;
            bool activity         = false;
            bool allowed          = false;
            bool pushToTalkOpen   = false;
            bool noiseSuppression = false;
            bool automaticGain    = false;
            bool resetDenoiser    = false;
        };

        void PumpCapture();
        // The capture thread: waits for the source's signal, then drains it frame by frame.
        void RunCapture();
        void DrainCapture();
        // One frame: read, denoise, gate, level, encode, send. With nothing locked. False when the
        // source had no frame.
        bool CaptureFrame(const CaptureView &view);
        // Main thread, under a CapturePause: after the source started, stopped or changed.
        void RefreshSourceRunning();
        void ClearPendingCapture();
        // With _gateMutex held: whether the settings let anything out, whatever the gate says.
        bool TransmitAllowedLocked() const;
        // Whichever gate the mode uses, closed at once, and the capture thread told to forget
        // what it kept of the open one. The Locked ones with _gateMutex held.
        void CutGates();
        void CutGatesLocked();
        void CutPushToTalkLocked();
        void KeepPreRoll(const int16_t *frame);
        // The frames kept from just before `sequence`, under the numbers they were captured with.
        void SendPreRoll(uint16_t sequence, const CaptureView &view);
        void SendPacket(uint16_t sequence, std::span<const uint8_t> packet);
        // One captured frame for PumpCapture, once it is known whether it went out: counted any
        // earlier, a tick during the encode would see a talker's frame that was not sent.
        void CountFrameLocked(float level, bool sent);
        // Audio the gate let through, unless a cut came after `cutEpoch`. False when one did.
        bool SendAudioLocked(uint16_t sequence, std::span<const uint8_t> packet, uint32_t cutEpoch);
        void PumpSpeakers();
        void PublishWorld();

        bool IsSelf(uint64_t speaker) const;
        // Hands everyone being heard back to the sink.
        void ReleaseHeard();

        Networking::NetworkClient *_client = nullptr;
        // Main thread. The ones the capture thread gates on (_sessionOpen, _inputSuppressed,
        // _pttBlocked, _transmitBlocked, with _transmitMode, _noiseSuppression and _automaticGain below) are
        // written under _gateMutex or a CapturePause.
        bool _attached        = false;
        bool _sessionOpen     = false;
        bool _enabled         = true;
        bool _inputSuppressed = false;
        bool _pttBlocked      = false;
        bool _transmitBlocked = false;
        bool _transmitting    = false;
        bool _preferenceSent  = false;
        float _localLevel     = 0.0f;
        float _inputLevel     = 0.0f;
        bool _localTalking    = false;
        // Holds our own state across a tick that drained no capture frame.
        int64_t _localTalkingUntil = 0;
        // One step per tick, shared by every envelope.
        int64_t _envelopeMs        = 0;
        float _envelopeStep        = 0.0f;
        int _pushToTalkKey         = kDefaultPushToTalkKey;
        TransmitMode _transmitMode = TransmitMode::PushToTalk;
        // Under _gateMutex: the key sets one, the capture thread's frames the other.
        PushToTalkGate _ptt {};
        VoiceActivityGate _vad {};
        bool _noiseSuppression = false;
        bool _automaticGain    = true;
        MafiaNet::RakNetGUID _self {};
        MafiaNet::RakNetGUID _server {};

        // Declared before what holds a reference to them. VoiceTransport::Send is called from the
        // capture thread.
        VoiceStreams _streams;

        // Player -> the mix they are in, by the player it arrives as, and whether they talk in it.
        // Who a mix arrives as is always in here, talking or not.
        struct InMix {
            uint64_t voice = 0;
            bool talks     = false;
        };
        std::unordered_map<uint64_t, InMix> _inMix;
        // Those a mix arrived as until then, silent themselves: what is left to hear under their name
        // is not them.
        std::unordered_map<uint64_t, int64_t> _mixEndedAtMs;
        bool IsRestOfMix(uint64_t speaker, int64_t nowMs) const;
        // The connection all of this was told on (NetworkClient::GetConnectionCount). One can end and the
        // next begin between two updates: the server starts over then, and so does this.
        uint32_t _connection = 0;
        void FollowConnection();
        VoiceTransport _transport {_streams};

        // The microphone is read, denoised, encoded and sent on a thread of its own, woken as the
        // sound card delivers (FrameSignal), so a long game frame neither bunches the player's
        // voice nor overflows the capture ring, and the game thread never waits for an encoder.
        //
        // _gateMutex is short: the main thread takes it for a setter or Update's look at the
        // meters, the capture thread around each frame, to gate it and to queue what it encoded,
        // never across a read, the denoiser or the encoder. What the capture thread owns outright is below, under "capture thread"; the main
        // thread touches it only inside a CapturePause, which the capture thread honours between
        // frames. Lock order: the one call made with _gateMutex held is VoiceTransport::Send
        // (SendAudioLocked), which takes only RakPeer's own leaf locks.
        mutable std::mutex _gateMutex;
        mutable std::condition_variable _pauseChanged;
        mutable uint32_t _pauses = 0;
        // Whether the capture thread is inside a frame, which a CapturePause waits out.
        bool _captureBusy = false;
        // Bumped by every cut: the capture thread drops its pre-roll and restarts the denoiser.
        uint32_t _cutEpoch           = 0;
        bool _denoiserResetRequested = false;
        // What the capture thread drained since the main thread last looked (PumpCapture).
        uint32_t _pendingFrames = 0;
        float _pendingLoudest   = 0.0f;
        float _pendingHeard     = 0.0f;
        bool _pendingSent       = false;

        // Whether _source runs: refreshed by the capture thread as it drains (so a device
        // unplugged is seen), and by the main thread after it starts or stops one.
        std::atomic<bool> _sourceRunning {false};
        // Whether _source signals its frames, which decides how long the capture thread waits.
        std::atomic<bool> _sourceSignals {false};
        // Before every source that holds a pointer to it.
        FrameSignal _frameSignal;
        std::thread _captureThread;
        std::atomic<bool> _captureRun {false};

        // --- capture thread ---
        VoiceUplink _uplink;
        NoiseSuppressor _denoiser;
        MicrophoneLeveller _leveller;
        // Whether the denoiser saw the previous captured frame; a frame after a gap restarts it.
        bool _denoiserFed = false;
        // The number of the next captured frame: one per frame the microphone produced, sent or
        // not, for as long as this client lives.
        uint16_t _sequence = 0;
        // Whether the last captured frame went out, so the first one to open voice activation
        // knows to send the pre-roll ahead of itself.
        bool _gateWasOpen = false;
        std::array<std::array<int16_t, kFrameSamples>, kVoiceActivationPreRollFrames> _preRoll {};
        uint32_t _preRollCount = 0;
        uint32_t _preRollNext  = 0;
        uint32_t _seenCutEpoch = 0;
        std::array<int16_t, kFrameSamples> _captureFrame {};
        // --- end of the capture thread's ---

        // Up to when the streams have been played from Update, when no device thread plays them.
        int64_t _pulledAtMs = 0;

        CaptureDevice _capture;
        LocalVoiceSink _localSink {_streams};
        IVoiceSink *_sink     = nullptr;
        IVoiceSource *_source = nullptr;

        ListenerTransform _listener {};
        bool _listenerSet    = false;
        bool _listenerWarned = false;

        std::unordered_map<uint64_t, PlacementEntry> _placements;
        // Not generational, unlike _placements: a range must outlive the talker streaming out.
        std::unordered_map<uint64_t, float> _speakerRanges;
        // Only talkers off Normal; kept alongside the ranges, for the same reason.
        std::unordered_map<uint64_t, VoiceTier> _speakerTiers;
        // Only players off 1, by network id.
        std::unordered_map<uint64_t, float> _playerVolumes;
        uint32_t _placementGeneration = 0;
        float _hearingRange           = 0.0f;
        float _defaultSpeakerRange    = kDefaultProximityRange;
        VoiceTierRanges _tierRanges   = kDefaultTierRanges;
        // The mouth-animation envelope of everyone being heard.
        std::unordered_map<uint64_t, float> _levels;

        VoiceTier _tier        = VoiceTier::Normal;
        VoiceTier _sentTier    = VoiceTier::Normal;
        bool _tierSent         = false;
        int64_t _tierSentAtMs  = 0;
        int64_t _tierShownAtMs = 0;

        // Reused every tick so the per-frame path never allocates.
        std::vector<SpeakerPlacement> _published;
        // A frame taken from the streams for an engine sink, handed over once the streams are
        // unlocked: a sink is free to ask this client about the speaker from inside Submit.
        struct PulledFrame {
            uint64_t speaker = 0;
            std::array<int16_t, kFrameSamples> pcm {};
        };
        std::vector<PulledFrame> _pulled;
        std::vector<VoiceStreams::Heard> _heard;
        std::vector<uint64_t> _released;
    };
} // namespace Framework::Voice
