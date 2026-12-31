/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace Framework::Voice {
    // Opus operates natively at 48kHz; 20ms frames are the standard trade-off between
    // latency and per-packet header overhead. Mono, because voice is positioned by the
    // client mixer rather than carried as stereo.
    constexpr uint32_t kSampleRate   = 48000;
    constexpr uint32_t kChannels     = 1;
    constexpr uint32_t kFrameSamples = 960; // 20ms at 48kHz
    constexpr int64_t kFrameMs       = (kFrameSamples * 1000) / kSampleRate;
    constexpr uint32_t kFrameBytes   = kFrameSamples * sizeof(int16_t);

    // Target Opus bitrate. Opus' reference for a mono stream is 64kbps; 24kbps was
    // intelligible but audibly band-limited. 40kbps costs 5KB/s per talker, and proximity
    // bounds how many talkers the server relays at once.
    constexpr uint32_t kBitrate = 40000;

    // There is no limit on the speakers a client plays at once: each one it is sent gets a stream
    // of their own (VoiceStreams), made with their first packet and gone with their silence. A
    // mixer with six slots kept a lecturer out for as long as six nearer microphones opened now
    // and then, and each listener lost somebody different.

    // Speakers the server relays to one listener at most, the nearest
    // (VoiceRouter::SetMaxTalkersPerListener); 0 is no limit, and the default. A listener is
    // sent everyone in range of them, as in any proximity voice a player knows. A cap makes what
    // one hears depend on who else stands near: in a class the lecturer drops out for those far
    // from him and not for those next to him. A project with crowds too large for its uplink
    // sets one, and takes that with it.
    constexpr uint32_t kMaxRelayedTalkers = 0;

    // Crowds. Everyone in range is heard, but not always each on a stream of their own: 200 people who
    // all talk at once are two million frames a second to copy, and the network thread that copies
    // them carries replication too. Past a point the server mixes the farther ones in small groups,
    // and a listener is sent the nearest voices one by one and each group as one voice (CrowdPlanner,
    // CrowdMixer).
    //
    // A gathering becomes a crowd for a listener once more than `talkers` talk around them and the
    // relay would have more than `streams` voices to carry there, counted as every talker they hear
    // times everyone who hears that talker. The two together leave a class of forty, or a stage
    // with a large audience and a few speakers, as they are.
    struct CrowdSettings {
        bool enabled     = true;
        uint32_t talkers = 24;
        uint32_t streams = 2000;
        // The nearest voices a listener in a crowd is still sent one by one, at least.
        uint32_t nearVoices = 16;
        // People mixed together at most: close by, and far enough away that a wider group still
        // comes from one direction.
        uint32_t groupSize    = 8;
        uint32_t farGroupSize = 32;
    };

    // The loudest a player may be made, by the master volume or by one of their own.
    constexpr float kMaxVolume = 4.0f;

    // The players one listener is sent outside every mix for having a volume of their own
    // (VoiceRouter::SetHeardApart). It bounds what a client can make the server remember, not what it
    // is sent, which is at most everyone in range one by one, as outside a crowd. Past this many the
    // volume still applies whenever they are sent alone.
    constexpr size_t kMaxHeardApart = 256;

    // How far past a talker's range a mix may carry them, as a factor on it, so that a group standing
    // across the edge of someone's hearing can still be sent as one. The group plays from a member in
    // range, so whoever is past theirs comes out as faint as that edge.
    constexpr float kCrowdRangeSlack = 1.25f;

    // How long a crowd is mixed for nobody, its voices still relayed one by one, before anyone is sent
    // a mix: a decoder gathers a few frames before it plays, and that would be a hole in every voice.
    constexpr uint32_t kCrowdWarmUpMs = 200;
    // And as many frames mixed in that time at least: on a server too busy to mix, nobody is moved to
    // voices it does not have yet.
    constexpr uint64_t kCrowdWarmUpFrames = 5;

    // How often the listeners of a crowd's mixes are told who started or stopped talking in them
    // (CrowdTalkers), for the mouths and icons of people they are not sent one by one.
    constexpr uint32_t kCrowdTalkersMs = 100;

    // How long the relay holds a listener's frames to send them together (RakVoice::
    // SetRelayBatching), instead of one datagram per talker per frame. Every frame pays up to this
    // much more on the way to each listener, plus up to one network-thread cycle (10ms at most)
    // before the flush runs, and the listener's jitter buffer settles on the worst of it.
    //
    // Half a frame, not a whole one. A frame is about 116 bytes on the wire (kBitrate's 100 of
    // Opus, the relay header and a length), so a batch (RAKVOICE_RELAY_BATCH_MAX_BYTES, 1100)
    // holds 9. With 20 talkers in range a listener gets 150 datagrams a second at 20ms, 200 at
    // 10ms, against 1000 unbatched; with 40, 250 against 300; with 4, 50 against 100. In a crowd
    // the batch fills before the window ends either way, so halving the window costs a few
    // datagrams a second and takes 10ms off the worst case of every relayed frame.
    //
    // Clients read batches since 45.2, and the build token only checks the Framework's major
    // (NetworkPeer::BuildToken): batching is a wire change that ships in a MAJOR release, or 45.0
    // and 45.1 clients connect and hear nothing. So it is on only from major 46, which no 45.x
    // client can connect to. FW_VERSION_MAJOR comes from the VERSION file (code/framework/CMakeLists.txt).
#ifndef FW_VERSION_MAJOR
#error "FW_VERSION_MAJOR is defined by the Framework target from the VERSION file"
#endif
    constexpr uint32_t kRelayBatchMinMajor = 46;
    // The window batching uses once it is on; kRelayBatchMs is what the server actually sets.
    constexpr uint32_t kRelayBatchWindowMs = 10;
    constexpr uint32_t kRelayBatchMs       = FW_VERSION_MAJOR >= kRelayBatchMinMajor ? kRelayBatchWindowMs : 0;

    // Recipient sets are recomputed on this interval rather than per frame; at 50 frames
    // per second per talker, per-frame recomputation would be 50x the work for a set that
    // changes slowly.
    constexpr uint32_t kRecipientRefreshMs = 250;

    // How soon after the last rebuild a talker starting rebuilds the sets again, so a nearer
    // newcomer reaches a listener already given all a cap allows without waiting out the
    // refresh. Not immediately: in a crowd talkers start many times a second.
    constexpr uint32_t kRecipientTalkStartRefreshMs = 50;

    // Starting proximity audibility radius, in world units. A server overrides it through
    // VoiceServer::SetProximityRange.
    constexpr float kDefaultProximityRange = 15.0f;

    // How far a player chooses to project their voice. Each tier is a radius on the server's
    // table; a script's per-player range override wins over whichever is chosen.
    enum class VoiceTier : uint8_t {
        Whisper,
        Normal,
        Shout,
        Count,
    };

    // What tools and logs call each tier, indexed by VoiceTier.
    inline constexpr std::array<std::string_view, static_cast<size_t>(VoiceTier::Count)> kVoiceTierNames = {"whisper", "normal", "shout"};

    constexpr std::string_view TierName(VoiceTier tier) {
        return tier < VoiceTier::Count ? kVoiceTierNames[static_cast<size_t>(tier)] : std::string_view("unknown");
    }

    // Each tier's radius, indexed by VoiceTier; 0 carries the proximity range, which is what
    // Normal starts on. A server overrides them through VoiceServer::SetTierRange. A shout
    // wider than the game's player streaming range is pointless: a talker the listener has
    // not streamed in cannot be placed, and is heard last.
    using VoiceTierRanges = std::array<float, static_cast<size_t>(VoiceTier::Count)>;

    constexpr float kDefaultWhisperRange         = 3.0f;
    constexpr float kDefaultShoutRange           = 25.0f;
    constexpr VoiceTierRanges kDefaultTierRanges = {kDefaultWhisperRange, 0.0f, kDefaultShoutRange};

    // A client sends at most one tier change per interval, the latest one pressed; the server
    // applies at most one per floor per player and holds a sooner one until it passes. Each
    // applied change costs a broadcast to every client, so a key held on auto-repeat must not
    // become one per frame. The interval is the longer, so a well-behaved client never waits.
    constexpr uint32_t kTierRequestIntervalMs = 250;
    constexpr uint32_t kTierChangeFloorMs     = 200;

    // How long the local player's indicator stays up after their tier changes, and the tail of
    // that over which it fades, so a switch is seen without having to speak.
    constexpr uint32_t kTierShownMs = 1500;
    constexpr uint32_t kTierFadeMs  = 400;

    // Default push-to-talk binding, as a Win32 virtual-key code ('V').
    constexpr int kDefaultPushToTalkKey = 0x56;

    // Transmission continues this long after push-to-talk is released, so letting go a touch
    // early does not clip the last syllable. A silent tail costs nothing: VAD drops it.
    constexpr uint32_t kDefaultPushToTalkReleaseMs = 100;
    constexpr uint32_t kMaxPushToTalkReleaseMs     = 2000;

    // A talker counts as stopped after this long without a frame. Shorter flickers mid-sentence:
    // a game sends what it captured once per frame of its own, so arrivals bunch.
    constexpr uint32_t kTalkingTimeoutMs = 300;

    // How long a voice frame may wait to be sent before it is dropped instead, on the talker
    // (VoiceTransport) and on the relay (RakVoice::SetFrameLifetime). Not MafiaNet's default of
    // 120ms: that is counted from the call, so a relay whose network cycle runs longer under load
    // dropped every frame it took in for as long as it did, and listeners next to a talker heard
    // clean stretches with silence between them. A late frame is the receiver's to judge: its
    // jitter buffer plays it or drops it. This only bounds the queue, so that a stalled peer does
    // not come back with seconds of stale speech.
    constexpr uint32_t kFrameLifetimeMs = 1000;

    // How often VoiceClient's capture thread looks at a microphone source that does not signal
    // its frames (IVoiceSource::SetFrameSignal). A quarter of a frame, as asked; Windows rounds
    // the wait up to its timer, 15.6ms by default.
    constexpr uint32_t kCapturePollMs = 5;

    // The longest the capture thread waits on a source that does signal. A backstop, for a
    // source that stopped on its own (a device unplugged) and will not signal again.
    constexpr uint32_t kCaptureSignalTimeoutMs = 100;

    // How long after their last frame a speaker keeps their place among a listener's relayed
    // talkers against speakers who are silent. Longer than kTalkingTimeoutMs on purpose: a
    // sentence has breaths longer than that, and a speaker who lost their slot in each one had
    // the start of every following phrase cut for the listeners with nearer, silent, neighbours.
    constexpr uint32_t kRelaySlotHoldMs = 1500;

    // How long a remote speaker still reads as talking (VoiceClient::IsSpeakerTalking) after
    // their audio stops arriving. Longer than kTalkingTimeoutMs on purpose: nothing at all is
    // sent during silence, so every pause between words is a gap on the receiving side, and an
    // indicator that followed the arrivals alone would blink through a sentence. Long enough to
    // bridge a pause, short enough that the icon still goes when the sentence does.
    constexpr uint32_t kSpeakerTalkingHoldMs = 700;

    // A speaker's stream, decoder and all, is released after this long without a packet.
    constexpr uint32_t kSpeakerSilenceTimeoutMs = 2000;

    // The largest Opus packet one frame can be (RFC 6716), and so the most a voice packet carries.
    constexpr uint32_t kMaxFramePayloadBytes = 1275;

    // A voice packet with this much payload or less carries no audio: it is the talker's pause
    // marker, sent once in place of the first frame of a silence (VoiceUplink). Opus's own
    // silence frames are this size.
    constexpr uint32_t kPauseMarkerBytes = 2;

    // Audio gathered before a talker who starts speaking is played, in 20ms frames: where a
    // speaker starts before anything is known of their connection. From there it follows what the
    // jitter buffer needed the last time they spoke (SpeakerStream), up to the maximum, which is
    // where a conversation starts to feel like a phone call.
    constexpr uint32_t kJitterStartFrames    = 2;
    constexpr uint32_t kJitterMaxStartFrames = 10;

    // What the jitter buffer keeps in hand beyond what the arrivals strictly need, in frames.
    constexpr uint32_t kJitterMarginFrames = 1;

    // Transmit without a key: the microphone opens once its level crosses a threshold and
    // stays open for a hold after it falls back, so the gaps between words do not chop.
    // Levels are full-scale RMS in [0, 1], the same scale GetSpeakerLevel reports.
    constexpr float kDefaultVoiceActivationThreshold = 0.03f; // about -30 dBFS
    constexpr uint32_t kDefaultVoiceActivationHoldMs = 300;
    constexpr uint32_t kMaxVoiceActivationHoldMs     = 2000;

    // Frames kept from before the gate opens and sent with the first open frame, so the
    // onset of the word that tripped the threshold is not the part that gets lost.
    constexpr uint32_t kVoiceActivationPreRollFrames = 2;
} // namespace Framework::Voice
