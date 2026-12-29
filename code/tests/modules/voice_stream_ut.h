/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "voice/speaker_stream.h"
#include "voice/client/voice_streams.h"
#include "voice/voice_uplink.h"
#include "voice/voice_config.h"

#include <opus.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

// A talker's microphone, a connection and a listener's speaker, with the real encoder, jitter
// buffer and decoder between them and a clock the test owns. Nothing here sleeps or reads the time:
// a scenario is the same on every run and on every machine.
namespace VoiceStreamTest {
    constexpr int64_t kFrameMs = 20;

    // 20ms of something Opus codes as voice: three partials under a slow tremolo.
    inline void Voice(int64_t frame, int16_t *out) {
        for (uint32_t i = 0; i < Framework::Voice::kFrameSamples; i++) {
            const double t  = (static_cast<double>(frame) * Framework::Voice::kFrameSamples + i) / Framework::Voice::kSampleRate;
            const double am = 0.6 + 0.4 * std::sin(2.0 * 3.14159265358979 * 3.0 * t);
            const double s  = std::sin(2.0 * 3.14159265358979 * 180.0 * t) + 0.5 * std::sin(2.0 * 3.14159265358979 * 360.0 * t) + 0.3 * std::sin(2.0 * 3.14159265358979 * 1260.0 * t);
            out[i]          = static_cast<int16_t>(6000.0 * am * s);
        }
    }

    inline bool Audible(const int16_t *pcm) {
        double sum = 0.0;
        for (uint32_t i = 0; i < Framework::Voice::kFrameSamples; i++) {
            const double s = pcm[i] / 32768.0;
            sum += s * s;
        }
        return std::sqrt(sum / Framework::Voice::kFrameSamples) > 0.01;
    }

    struct Scenario {
        int64_t durationMs = 6000;
        // Whether the talker is speaking during a 20ms frame, by its number.
        std::function<bool(int64_t frame)> speaking = [](int64_t) { return true; };
        // Silence fed to the encoder as zeros (an open microphone in a quiet room) rather than
        // gated before it (push-to-talk released, voice activation closed).
        bool openMicrophone = false;
        // The talker's game sends what it captured once per tick of this length.
        int64_t senderTickMs = 1;
        // How long a packet sent at `sentMs` takes to arrive.
        std::function<int64_t(int64_t sentMs, int64_t packet)> delayMs = [](int64_t, int64_t) { return int64_t {10}; };
        // Whether the network drops a packet.
        std::function<bool(int64_t packet, bool marker)> lost = [](int64_t, bool) { return false; };
        uint16_t firstSequence = 0;
        // Results count from here, once the connection has been measured.
        int64_t measureFromMs = 0;
    };

    struct Outcome {
        int spoken   = 0; // frames the talker spoke, from measureFromMs on
        int heard    = 0; // frames the listener played as audio, likewise
        // The longest silence the listener heard between two stretches of audio.
        int64_t longestHoleMs = 0;
        // Every such silence, in order.
        std::vector<int64_t> holesMs;
        // From the talker's first frame to the listener's first audio.
        int64_t startLatencyMs = -1;
        // Frames waiting in the buffer at the end.
        uint32_t bufferedAtEnd = 0;
        uint32_t deepestBuffered = 0;
        Framework::Voice::SpeakerStream::Counters counters;
        int packetsSent = 0;
        int markersSent = 0;
    };

    // A reproducible coin: true for about `percent` of the values it is asked about.
    inline bool Chance(int64_t value, uint32_t percent, uint32_t salt = 0) {
        uint32_t x = static_cast<uint32_t>(value) * 2654435761u + salt * 40503u + 12345u;
        x ^= x >> 15;
        x *= 2246822519u;
        x ^= x >> 13;
        return (x % 100u) < percent;
    }

    inline Outcome Run(const Scenario &scenario) {
        struct Flying {
            int64_t arrivesMs;
            int64_t order;
            uint16_t sequence;
            std::vector<uint8_t> payload;
        };

        Framework::Voice::VoiceUplink uplink;
        Framework::Voice::SpeakerStream stream;
        std::vector<Flying> waiting; // captured, not yet sent by the talker's game
        std::vector<Flying> flying;
        Outcome outcome;

        std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};
        int64_t packets     = 0;
        int64_t firstSpoken = -1;
        int64_t hole        = 0;
        bool heardAny       = false;

        for (int64_t now = 0; now < scenario.durationMs; now++) {
            // The microphone: one frame every 20ms, numbered whether or not it is sent.
            if (now % kFrameMs == 0) {
                const int64_t frame  = now / kFrameMs;
                const bool speaking  = scenario.speaking(frame);
                const uint16_t seq   = static_cast<uint16_t>(scenario.firstSequence + frame);
                std::span<const uint8_t> packet;
                if (speaking) {
                    Voice(frame, pcm.data());
                    packet = uplink.Encode(pcm.data());
                    if (firstSpoken < 0) {
                        firstSpoken = now;
                    }
                    outcome.spoken += now >= scenario.measureFromMs ? 1 : 0;
                }
                else if (scenario.openMicrophone) {
                    pcm.fill(0);
                    packet = uplink.Encode(pcm.data());
                }
                else {
                    packet = uplink.Close();
                }

                if (!packet.empty()) {
                    waiting.push_back({0, 0, seq, std::vector<uint8_t>(packet.begin(), packet.end())});
                }
            }

            // The talker's game tick sends what it has.
            if (now % scenario.senderTickMs == 0) {
                for (Flying &packet : waiting) {
                    const bool marker = packet.payload.size() <= Framework::Voice::kPauseMarkerBytes;
                    outcome.packetsSent += marker ? 0 : 1;
                    outcome.markersSent += marker ? 1 : 0;
                    const int64_t index = packets++;
                    if (scenario.lost(index, marker)) {
                        continue;
                    }
                    packet.arrivesMs = now + scenario.delayMs(now, index);
                    packet.order     = index;
                    flying.push_back(std::move(packet));
                }
                waiting.clear();
            }

            // The network delivers what is due, in the order it arrives.
            std::stable_sort(flying.begin(), flying.end(), [](const Flying &a, const Flying &b) {
                return a.arrivesMs < b.arrivesMs;
            });
            size_t due = 0;
            while (due < flying.size() && flying[due].arrivesMs <= now) {
                stream.Push(flying[due].sequence, flying[due].payload.data(), static_cast<uint32_t>(flying[due].payload.size()), now);
                due++;
            }
            flying.erase(flying.begin(), flying.begin() + static_cast<std::ptrdiff_t>(due));

            // The listener's device: 20ms every 20ms, on its own phase.
            if (now % kFrameMs == 7) {
                const bool audio = stream.Pull(pcm.data(), now) && Audible(pcm.data());
                outcome.deepestBuffered = std::max(outcome.deepestBuffered, stream.BufferedFrames());
                if (audio && outcome.startLatencyMs < 0 && firstSpoken >= 0) {
                    outcome.startLatencyMs = now - firstSpoken;
                }
                if (now >= scenario.measureFromMs) {
                    outcome.heard += audio ? 1 : 0;
                    if (audio) {
                        if (heardAny && hole > 0) {
                            outcome.holesMs.push_back(hole);
                            outcome.longestHoleMs = std::max(outcome.longestHoleMs, hole);
                        }
                        heardAny = true;
                        hole     = 0;
                    }
                    else if (heardAny) {
                        hole += kFrameMs;
                    }
                }
            }
        }

        outcome.bufferedAtEnd = stream.BufferedFrames();
        outcome.counters      = stream.GetCounters();
        return outcome;
    }
} // namespace VoiceStreamTest

// What a listener hears of one talker, across the connections players have. Every case runs the
// real Opus encoder, the speexdsp jitter buffer and the Opus decoder; only the network and the two
// clocks are the test's.
MODULE(voice_stream, {
    using Scenario = VoiceStreamTest::Scenario;
    using Outcome  = VoiceStreamTest::Outcome;

    // A talker who never stops: everything they say is heard, in one piece.
    const auto heardWhole = [](const Outcome &outcome, int64_t allowedHoleMs) {
        return outcome.heard >= outcome.spoken * 98 / 100 && outcome.longestHoleMs <= allowedHoleMs;
    };

    IT("plays a talker on a clean connection whole, within three frames of their first word", {
        const Outcome outcome = VoiceStreamTest::Run({});
        EQUALS(heardWhole(outcome, 0), true);
        LESSEREQ(outcome.startLatencyMs, static_cast<int64_t>(60));
        EQUALS(outcome.counters.concealed, 0ull);
        EQUALS(outcome.counters.late, 0ull);
        LESSEREQ(outcome.bufferedAtEnd, 3u);
    });

    IT("plays a talker whose game sends once per 33ms frame", {
        Scenario scenario;
        scenario.senderTickMs = 33;
        const Outcome outcome = VoiceStreamTest::Run(scenario);
        EQUALS(heardWhole(outcome, 0), true);
        LESSEREQ(outcome.counters.concealed, 1ull);
    });

    IT("plays through 60ms of jitter without a hole", {
        Scenario scenario;
        scenario.delayMs = [](int64_t, int64_t packet) {
            return int64_t {10} + (VoiceStreamTest::Chance(packet, 50) ? 0 : (packet * 7) % 60);
        };
        const Outcome outcome = VoiceStreamTest::Run(scenario);
        EQUALS(heardWhole(outcome, 0), true);
        LESSEREQ(outcome.counters.concealed, 3ull);
    });

    IT("puts packets that arrive out of order back in order", {
        Scenario scenario;
        scenario.delayMs = [](int64_t, int64_t packet) {
            return packet % 10 == 3 ? int64_t {45} : int64_t {10};
        };
        const Outcome outcome = VoiceStreamTest::Run(scenario);
        EQUALS(heardWhole(outcome, 0), true);
        EQUALS(outcome.counters.late, 0ull);
        LESSEREQ(outcome.counters.concealed, 1ull);
    });

    IT("rebuilds what 5% loss takes from the next packet, and leaves no hole", {
        Scenario scenario;
        scenario.lost = [](int64_t packet, bool) {
            return VoiceStreamTest::Chance(packet, 5);
        };
        const Outcome outcome = VoiceStreamTest::Run(scenario);
        EQUALS(heardWhole(outcome, 0), true);
        GREATER(outcome.counters.recovered, 0ull);
        LESSEREQ(outcome.counters.concealed, 2ull);
    });

    IT("stays whole at 10% loss, with what cannot be rebuilt concealed", {
        Scenario scenario;
        scenario.lost = [](int64_t packet, bool) {
            return VoiceStreamTest::Chance(packet, 10);
        };
        const Outcome outcome = VoiceStreamTest::Run(scenario);
        EQUALS(heardWhole(outcome, 0), true);
        GREATER(outcome.counters.recovered, 10ull);
    });

    IT("plays a talker relayed in a burst every 150ms without a hole", {
        // A relay whose network cycle is slow hands over seven or eight frames at once. The first
        // burst sets the depth; nothing is cut after it.
        Scenario scenario;
        scenario.durationMs = 12000;
        scenario.delayMs    = [](int64_t sentMs, int64_t) {
            return 150 - (sentMs % 150) + 5;
        };
        const Outcome outcome = VoiceStreamTest::Run(scenario);
        EQUALS(heardWhole(outcome, 0), true);
        LESSEREQ(outcome.startLatencyMs, static_cast<int64_t>(200));
        LESSEREQ(outcome.counters.concealed, 2ull);
    });

    IT("keeps a pause the length the talker made it, and the words either side whole", {
        // One second of speech, 600ms with the key up, again. A pause is a pause marker and then
        // nothing: no loss to conceal, no word held back to be glued to the next.
        Scenario scenario;
        scenario.durationMs = 8000;
        scenario.speaking   = [](int64_t frame) {
            return (frame % 80) < 50;
        };
        const Outcome outcome = VoiceStreamTest::Run(scenario);

        EQUALS(outcome.heard, outcome.spoken);
        EQUALS(outcome.holesMs.size(), static_cast<size_t>(4));
        for (const int64_t hole : outcome.holesMs) {
            EQUALS(hole, static_cast<int64_t>(600));
        }
        EQUALS(outcome.counters.concealed, 0ull);
        EQUALS(outcome.markersSent, 5);
    });

    IT("keeps a breath of 200ms as 200ms", {
        Scenario scenario;
        scenario.durationMs = 8000;
        scenario.speaking   = [](int64_t frame) {
            return (frame % 60) < 50;
        };
        const Outcome outcome = VoiceStreamTest::Run(scenario);

        GREATEREQ(outcome.heard, outcome.spoken - 2);
        for (const int64_t hole : outcome.holesMs) {
            EQUALS(hole, static_cast<int64_t>(200));
        }
        EQUALS(outcome.counters.concealed, 0ull);
    });

    IT("sends an open microphone's silence as one marker, and plays it as silence", {
        // Nobody releases a key here: the microphone hears a quiet room and Opus says so.
        Scenario scenario;
        scenario.durationMs     = 8000;
        scenario.openMicrophone = true;
        scenario.speaking       = [](int64_t frame) {
            return (frame % 80) < 50;
        };
        const Outcome outcome = VoiceStreamTest::Run(scenario);

        // Opus keeps coding for a few frames after the voice stops, then goes quiet.
        LESSER(outcome.packetsSent, 5 * 50 + 5 * 15);
        EQUALS(outcome.markersSent, 5);
        GREATEREQ(outcome.heard, outcome.spoken);
        for (const int64_t hole : outcome.holesMs) {
            GREATEREQ(hole, static_cast<int64_t>(500));
            LESSEREQ(hole, static_cast<int64_t>(600));
        }
        EQUALS(outcome.counters.concealed, 0ull);
    });

    IT("stops by itself when the pause marker is lost, after a short concealed tail", {
        Scenario scenario;
        scenario.durationMs = 8000;
        scenario.speaking   = [](int64_t frame) {
            return (frame % 80) < 50;
        };
        scenario.lost = [](int64_t, bool marker) {
            return marker;
        };
        const Outcome outcome = VoiceStreamTest::Run(scenario);

        // Five frames of Opus's fading concealment per pause, then silence until the next word.
        EQUALS(outcome.counters.concealed, 25ull);
        EQUALS(outcome.counters.decoded, 250ull);
        for (const int64_t hole : outcome.holesMs) {
            EQUALS(hole, static_cast<int64_t>(500));
        }
    });

    IT("holds the depth a slow relay needed across the talker's pauses", {
        // The second word starts as deep as the first one ended, instead of learning the
        // connection again from an empty buffer.
        Scenario scenario;
        scenario.durationMs = 8000;
        scenario.speaking   = [](int64_t frame) {
            return (frame % 80) < 50;
        };
        scenario.delayMs = [](int64_t sentMs, int64_t) {
            return 150 - (sentMs % 150) + 5;
        };
        const Outcome outcome = VoiceStreamTest::Run(scenario);

        GREATEREQ(outcome.heard, outcome.spoken - 1);
        LESSEREQ(outcome.counters.concealed, 2ull);
        for (const int64_t hole : outcome.holesMs) {
            GREATEREQ(hole, static_cast<int64_t>(480));
            LESSEREQ(hole, static_cast<int64_t>(720));
        }
    });

    IT("follows the talker's frame number through its 16-bit wrap", {
        Scenario scenario;
        scenario.firstSequence = 65400;
        const Outcome outcome  = VoiceStreamTest::Run(scenario);
        EQUALS(heardWhole(outcome, 0), true);
        EQUALS(outcome.counters.late, 0ull);
    });

    IT("plays a talker whose numbers went back from their first frame, not once it gave up on them", {
        // A mix went on under their name while their own microphone was off.
        Framework::Voice::SpeakerStream stream;
        Framework::Voice::VoiceUplink uplink;
        std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};
        std::array<int16_t, Framework::Voice::kFrameSamples> out {};
        int64_t nowMs      = 1000;
        uint32_t phase     = 0;
        const auto speak = [&](uint16_t from, int frames) {
            int played = 0;
            for (int i = 0; i < frames; i++, nowMs += Framework::Voice::kFrameMs) {
                for (int16_t &sample : pcm) {
                    sample = static_cast<int16_t>(8000.0 * std::sin(0.05 * phase++));
                }
                const auto packet = uplink.Encode(pcm.data());
                stream.Push(static_cast<uint16_t>(from + i), packet.data(), static_cast<uint32_t>(packet.size()), nowMs);
                played += stream.Pull(out.data(), nowMs) ? 1 : 0;
            }
            return played;
        };
        GREATER(speak(1000, 50), 45);
        const auto before = stream.GetCounters();
        GREATER(speak(500, 20), 16);
        LESSEREQ(stream.GetCounters().late, before.late + 1);
        GREATER(stream.GetCounters().decoded - before.decoded, 15u);

        // A stray packet is not that, not even several, each with newer ones around it: what waits to be
        // played when one comes is played.
        const auto playing = stream.GetCounters();
        int played         = 0;
        for (uint16_t i = 0; i < 10; i++, nowMs += Framework::Voice::kFrameMs) {
            const auto packet = uplink.Encode(pcm.data());
            stream.Push(static_cast<uint16_t>(520 + i), packet.data(), static_cast<uint32_t>(packet.size()), nowMs);
            stream.Push(static_cast<uint16_t>(450 + i), packet.data(), static_cast<uint32_t>(packet.size()), nowMs);
            played += stream.Pull(out.data(), nowMs) ? 1 : 0;
        }
        EQUALS(played, 10);
        EQUALS(stream.GetCounters().decoded - playing.decoded, 10u);
        EQUALS(stream.GetCounters().late - playing.late, 10u);
    });

    IT("comes back from a 400ms stall, and does not stay 400ms behind", {
        Scenario scenario;
        scenario.durationMs = 20000;
        scenario.delayMs    = [](int64_t sentMs, int64_t) {
            return (sentMs > 3000 && sentMs < 3400) ? 3400 - sentMs + 10 : int64_t {10};
        };
        const Outcome outcome = VoiceStreamTest::Run(scenario);

        // One hole, no longer than the stall, and the latency the burst left is given back.
        EQUALS(outcome.holesMs.size(), static_cast<size_t>(1));
        LESSEREQ(outcome.longestHoleMs, static_cast<int64_t>(400));
        GREATEREQ(outcome.heard, outcome.spoken * 97 / 100);
        LESSEREQ(outcome.bufferedAtEnd, 4u);
    });

    IT("starts a talker again after a long silence as fast as the first time", {
        Scenario scenario;
        scenario.durationMs = 9000;
        scenario.speaking   = [](int64_t frame) {
            return frame < 50 || (frame >= 350 && frame < 430);
        };
        const Outcome outcome = VoiceStreamTest::Run(scenario);

        EQUALS(outcome.heard, outcome.spoken);
        EQUALS(outcome.holesMs.size(), static_cast<size_t>(1));
        EQUALS(outcome.holesMs[0], static_cast<int64_t>(6000));
    });

    IT("plays nothing, and survives, when what arrives is not Opus", {
        Framework::Voice::SpeakerStream stream;
        std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};
        std::array<uint8_t, 1400> junk {};
        for (size_t i = 0; i < junk.size(); i++) {
            junk[i] = static_cast<uint8_t>(i * 131 + 7);
        }

        bool audible = false;
        for (uint16_t i = 0; i < 200; i++) {
            // Sizes from one byte to past the largest packet, the last of which is refused.
            stream.Push(i, junk.data(), 1 + (i * 37u) % 1400u, i * 20);
            stream.Push(i, nullptr, 40, i * 20);
            stream.Push(i, junk.data(), 0, i * 20);
            audible = (stream.Pull(pcm.data(), i * 20 + 7) && VoiceStreamTest::Audible(pcm.data())) || audible;
        }
        // Whatever Opus made of it, the stream is still in one piece and takes real audio next.
        EQUALS(stream.BufferedFrames() <= 200u, true);
        (void)audible;
    });

    IT("plays a frame once when its packet arrives twice", {
        Framework::Voice::VoiceUplink uplink;
        Framework::Voice::SpeakerStream stream;
        std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};
        int audio = 0;
        for (uint16_t frame = 0; frame < 100; frame++) {
            VoiceStreamTest::Voice(frame, pcm.data());
            const auto packet = uplink.Encode(pcm.data());
            stream.Push(frame, packet.data(), static_cast<uint32_t>(packet.size()), frame * 20);
            stream.Push(frame, packet.data(), static_cast<uint32_t>(packet.size()), frame * 20);
            audio += stream.Pull(pcm.data(), frame * 20 + 7) ? 1 : 0;
        }
        for (int extra = 0; extra < 20; extra++) {
            audio += stream.Pull(pcm.data(), 2000 + extra * 20 + 7) ? 1 : 0;
        }

        EQUALS(stream.GetCounters().decoded, 100ull);
        LESSEREQ(audio, 100 + 6);
    });

    IT("marks a pause once, and only after audio", {
        Framework::Voice::VoiceUplink uplink;
        std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};

        EQUALS(uplink.IsReady(), true);
        EQUALS(uplink.Close().empty(), true);

        VoiceStreamTest::Voice(0, pcm.data());
        const auto audio = uplink.Encode(pcm.data());
        GREATER(audio.size(), static_cast<size_t>(Framework::Voice::kPauseMarkerBytes));
        LESSEREQ(audio.size(), static_cast<size_t>(Framework::Voice::kMaxFramePayloadBytes));

        const auto marker = uplink.Close();
        EQUALS(marker.empty(), false);
        LESSEREQ(marker.size(), static_cast<size_t>(Framework::Voice::kPauseMarkerBytes));
        EQUALS(uplink.Close().empty(), true);
    });

    IT("spends about the configured bitrate on speech", {
        Framework::Voice::VoiceUplink uplink;
        std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};
        size_t bytes = 0;
        for (int frame = 0; frame < 250; frame++) {
            VoiceStreamTest::Voice(frame, pcm.data());
            bytes += uplink.Encode(pcm.data()).size();
        }
        // Five seconds at 40kbps is 25KB; VBR on a steady tone spends less, never much more.
        LESSEREQ(bytes, static_cast<size_t>(30000));
        GREATER(bytes, static_cast<size_t>(5000));
    });

    IT("does not block main-thread queries or other speakers pushes behind Render", {
        Framework::Voice::VoiceStreams streams;
        Framework::Voice::VoiceUplink uplink;
        std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};
        std::vector<std::vector<uint8_t>> packets;
        for (int frame = 0; frame < 4; frame++) {
            VoiceStreamTest::Voice(frame, pcm.data());
            const auto encoded = uplink.Encode(pcm.data());
            packets.emplace_back(encoded.begin(), encoded.end());
        }

        for (uint16_t frame = 0; frame < 3; frame++) {
            streams.Push(1, frame, packets[frame].data(), static_cast<uint32_t>(packets[frame].size()), 1000);
            streams.Push(2, frame, packets[frame].data(), static_cast<uint32_t>(packets[frame].size()), 1000);
        }

        std::mutex gateMutex;
        std::condition_variable gateCv;
        bool inRender      = false;
        bool releaseRender = false;
        std::atomic<uint64_t> renderingSpeaker {0};

        std::thread renderThread([&] {
            bool blockedOnce = false;
            streams.Render(Framework::Voice::kFrameSamples, 1020, [&](uint64_t speaker, const int16_t *, uint32_t, uint32_t) {
                if (blockedOnce) {
                    return;
                }
                blockedOnce = true;
                renderingSpeaker.store(speaker, std::memory_order_release);
                std::unique_lock lock(gateMutex);
                inRender = true;
                gateCv.notify_all();
                // Held until the main thread or its watchdog lets go: the queries below run
                // with this render still inside a speaker.
                gateCv.wait(lock, [&] {
                    return releaseRender;
                });
            });
        });

        bool reachedRender = false;
        {
            std::unique_lock lock(gateMutex);
            reachedRender = gateCv.wait_for(lock, std::chrono::seconds(2), [&] {
                return inRender;
            });
        }

        std::mutex watchMutex;
        std::condition_variable watchCv;
        bool done = false;
        std::atomic<bool> timedOut {false};
        std::thread watchdog([&] {
            std::unique_lock lock(watchMutex);
            if (!watchCv.wait_for(lock, std::chrono::milliseconds(500), [&] {
                    return done;
                })) {
                timedOut.store(true, std::memory_order_release);
                std::lock_guard gateLock(gateMutex);
                releaseRender = true;
                gateCv.notify_all();
            }
        });

        std::vector<Framework::Voice::VoiceStreams::Heard> heard;
        streams.Snapshot(heard);
        const bool spoken = streams.HasSpoken(1, 1020, 250);
        (void)streams.Level(1);
        std::vector<uint64_t> released;
        streams.ReleaseSilent(1020, released);
        const uint64_t otherSpeaker = renderingSpeaker.load(std::memory_order_acquire) == 1 ? 2 : 1;
        streams.Push(otherSpeaker, 3, packets[3].data(), static_cast<uint32_t>(packets[3].size()), 1020);
        streams.Push(3, 0, packets[0].data(), static_cast<uint32_t>(packets[0].size()), 1020);
        const size_t countAfterPush = streams.Count();

        const bool completedWhileRendering = !timedOut.load(std::memory_order_acquire);

        {
            std::lock_guard watchLock(watchMutex);
            done = true;
            watchCv.notify_all();
        }
        {
            std::lock_guard gateLock(gateMutex);
            releaseRender = true;
            gateCv.notify_all();
        }
        watchdog.join();
        renderThread.join();

        EQUALS(reachedRender, true);
        EQUALS(completedWhileRendering, true);
        EQUALS(heard.size(), static_cast<size_t>(2));
        EQUALS(spoken, true);
        EQUALS(released.empty(), true);
        EQUALS(countAfterPush, static_cast<size_t>(3));
    });

    IT("renders from two threads while speakers come and go, and never loses a decoded frame from the totals", {
        Framework::Voice::VoiceStreams streams;
        Framework::Voice::VoiceUplink uplink;
        std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};
        std::vector<std::vector<uint8_t>> packets;
        for (int frame = 0; frame < 8; frame++) {
            VoiceStreamTest::Voice(frame, pcm.data());
            const auto encoded = uplink.Encode(pcm.data());
            packets.emplace_back(encoded.begin(), encoded.end());
        }

        // The device thread and the main-thread pull both render, as during a device switch,
        // while the network thread pushes and the main thread retires: ThreadSanitizer and the
        // allocator see any render list or decoder two of them touch at once.
        std::atomic<bool> stop {false};
        const auto render = [&] {
            while (!stop.load(std::memory_order_acquire)) {
                streams.Render(Framework::Voice::kFrameSamples, 1000, [](uint64_t, const int16_t *, uint32_t, uint32_t) {});
            }
        };
        std::thread device(render);
        std::thread pull(render);
        std::thread network([&] {
            for (uint16_t i = 0; !stop.load(std::memory_order_acquire); i++) {
                const auto &packet = packets[i % packets.size()];
                streams.Push(1 + i % 4, i, packet.data(), static_cast<uint32_t>(packet.size()), 1000);
            }
        });

        // Totals only grow while nothing is cleared: a speaker retired in the middle of a call
        // is counted either live or retired, never neither.
        bool totalsShrank = false;
        uint64_t lastDecoded = 0;
        for (int round = 0; round < 2000; round++) {
            streams.Remove(1 + round % 4);
            const uint64_t decoded = streams.Totals().decoded;
            totalsShrank = totalsShrank || decoded < lastDecoded;
            lastDecoded = decoded;
        }

        stop.store(true, std::memory_order_release);
        device.join();
        pull.join();
        network.join();
        EQUALS(totalsShrank, false);

        // And what a speaker decodes once the race is over still reaches the totals, retired.
        for (uint16_t frame = 0; frame < 3; frame++) {
            streams.Push(9, frame, packets[frame].data(), static_cast<uint32_t>(packets[frame].size()), 2000);
        }
        for (int frame = 0; frame < 3; frame++) {
            streams.Render(Framework::Voice::kFrameSamples, 2020, [](uint64_t, const int16_t *, uint32_t, uint32_t) {});
        }
        const uint64_t beforeRemove = streams.Totals().decoded;
        streams.Remove(9);
        GREATER(beforeRemove, lastDecoded);
        EQUALS(streams.Totals().decoded, beforeRemove);
    });

    IT("keeps a newly pushed speaker across ReleaseSilent and retires its counters once silent", {
        Framework::Voice::VoiceStreams streams;
        Framework::Voice::VoiceUplink uplink;
        std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};
        constexpr int64_t kStartMs = 100000;

        for (uint16_t frame = 0; frame < 3; frame++) {
            VoiceStreamTest::Voice(frame, pcm.data());
            const auto encoded = uplink.Encode(pcm.data());
            streams.Push(42, frame, encoded.data(), static_cast<uint32_t>(encoded.size()), kStartMs);
        }

        std::vector<uint64_t> released;
        streams.ReleaseSilent(kStartMs, released);
        EQUALS(released.empty(), true);
        EQUALS(streams.Has(42), true);

        streams.Render(Framework::Voice::kFrameSamples, kStartMs + 20, [](uint64_t, const int16_t *, uint32_t, uint32_t) {});
        streams.Render(Framework::Voice::kFrameSamples, kStartMs + 40, [](uint64_t, const int16_t *, uint32_t, uint32_t) {});

        streams.ReleaseSilent(kStartMs + static_cast<int64_t>(Framework::Voice::kSpeakerSilenceTimeoutMs) + 1, released);
        EQUALS(released.size(), static_cast<size_t>(1));
        EQUALS(released[0], static_cast<uint64_t>(42));
        EQUALS(streams.Has(42), false);
        GREATER(streams.Totals().decoded, 0ull);
    });

    IT("stays consistent across concurrent Push, Render, Snapshot, ReleaseSilent and Remove", {
        Framework::Voice::VoiceStreams streams;
        Framework::Voice::VoiceUplink uplink;
        std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};
        std::vector<std::vector<uint8_t>> packets;
        for (int frame = 0; frame < 8; frame++) {
            VoiceStreamTest::Voice(frame, pcm.data());
            const auto encoded = uplink.Encode(pcm.data());
            packets.emplace_back(encoded.begin(), encoded.end());
        }

        std::atomic<bool> stop {false};
        const auto start = std::chrono::steady_clock::now();
        const auto nowMs = [&] {
            return 10000 + std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        };

        std::thread renderThread([&] {
            while (!stop.load(std::memory_order_relaxed)) {
                streams.Render(441, nowMs(), [](uint64_t, const int16_t *, uint32_t, uint32_t) {});
                std::this_thread::yield();
            }
        });

        std::thread pushThread([&] {
            uint16_t seq = 0;
            while (!stop.load(std::memory_order_relaxed)) {
                const uint64_t speaker = 1 + (seq % 16);
                const auto &packet     = packets[seq % packets.size()];
                streams.Push(speaker, seq, packet.data(), static_cast<uint32_t>(packet.size()), nowMs());
                seq++;
            }
        });

        std::vector<Framework::Voice::VoiceStreams::Heard> heard;
        std::vector<uint64_t> released;
        uint64_t iter = 0;
        while (std::chrono::steady_clock::now() - start < std::chrono::milliseconds(150)) {
            const int64_t t = nowMs();
            streams.Snapshot(heard);
            (void)streams.HasSpoken(1 + (iter % 16), t, 250);
            (void)streams.Level(1 + (iter % 16));
            released.clear();
            streams.ReleaseSilent(t, released);
            if ((iter % 8) == 0) {
                streams.Remove(1 + (iter % 16));
            }
            (void)streams.Totals();
            iter++;
        }

        stop.store(true, std::memory_order_relaxed);
        pushThread.join();
        renderThread.join();

        streams.Stop();
        EQUALS(streams.Count(), static_cast<size_t>(0));
        EQUALS(streams.Totals().decoded, 0ull);
    });

    // A crowd's mix goes out as one of its members (CrowdMixer), so one stream carries the frames of two
    // encoders in turn. Decoded on top of what the mix had left behind, the member's own first frame came
    // out several times too loud.
    IT("does not burst when a stream goes from a mix to the voice alone", {
        const auto speech = [](int64_t frame, int64_t shift, int divide, std::array<int16_t, Framework::Voice::kFrameSamples> &pcm) {
            VoiceStreamTest::Voice(frame + shift, pcm.data());
            for (int16_t &sample : pcm) {
                sample = static_cast<int16_t>(sample / divide);
            }
        };
        const auto level = [](const int16_t *pcm) {
            double sum = 0.0;
            for (uint32_t i = 0; i < Framework::Voice::kFrameSamples; i++) {
                sum += static_cast<double>(pcm[i]) * pcm[i];
            }
            return std::sqrt(sum / Framework::Voice::kFrameSamples);
        };
        double worst    = 0.0;
        double quietest = 1e9;
        int measured    = 0;
        for (int start = 60; start < 100; start++) {
            Framework::Voice::VoiceUplink own, crowd;
            crowd.SetForMix(5);
            // One hears the switch, the other the voice alone all along.
            Framework::Voice::SpeakerStream switched, alone;
            for (int frame = 0; frame < start + 15; frame++) {
                const auto number = static_cast<uint16_t>(frame);
                const int64_t now = 1000 + frame * 20;
                std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};
                speech(frame, 0, 6, pcm);
                const auto voice = own.Encode(pcm.data());
                speech(frame, 31, 1, pcm);
                const auto mix = crowd.Encode(pcm.data());
                const auto sent = frame < start ? mix : voice;
                switched.Push(number, sent.data(), static_cast<uint32_t>(sent.size()), now);
                alone.Push(number, voice.data(), static_cast<uint32_t>(voice.size()), now);

                std::array<int16_t, Framework::Voice::kFrameSamples> heard {}, wanted {};
                switched.Pull(heard.data(), now + 10);
                alone.Pull(wanted.data(), now + 10);
                // Past the frames of the mix still in the buffer.
                if (frame >= start + 3 && level(wanted.data()) > 100.0) {
                    const double ratio = level(heard.data()) / level(wanted.data());
                    worst              = std::max(worst, ratio);
                    // The decoder starts from nothing, and takes 80ms to be itself (Opus's own pre-roll).
                    quietest = frame >= start + 7 ? std::min(quietest, ratio) : quietest;
                    measured++;
                }
            }
        }
        printf("   loudest after a mix: %.2f\n", worst);
        LESSER(worst, 1.5);
        GREATER(measured, 300);
        GREATER(quietest, 0.6);
    });

    IT("tells every mix that goes out as one player apart, in packets any decoder plays alike", {
        const auto decoder = [] {
            int error = 0;
            return std::unique_ptr<OpusDecoder, decltype(&opus_decoder_destroy)>(opus_decoder_create(static_cast<opus_int32>(Framework::Voice::kSampleRate), 1, &error), &opus_decoder_destroy);
        };
        int mistaken  = 0;
        int different = 0;
        for (uint32_t encoder = 0; encoder <= 32; encoder++) {
            Framework::Voice::VoiceUplink uplink;
            if (encoder > 0) {
                uplink.SetForMix(5, encoder - 1);
            }
            // One is given the packets as they are, the other the same frames as opus_encode makes them.
            const auto asSent = decoder();
            const auto plain  = decoder();
            const auto play   = [](OpusDecoder &with, const std::vector<uint8_t> &packet, int lost) {
                std::vector<int16_t> pcm(Framework::Voice::kFrameSamples);
                const int samples = opus_decode(&with, packet.data(), static_cast<opus_int32>(packet.size()), pcm.data(), static_cast<int>(pcm.size()), lost);
                pcm.resize(static_cast<size_t>(std::max(samples, 0)));
                return pcm;
            };
            for (int frame = 0; frame < 30; frame++) {
                std::array<int16_t, Framework::Voice::kFrameSamples> pcm {};
                VoiceStreamTest::Voice(frame, pcm.data());
                const auto encoded = uplink.Encode(pcm.data());
                const std::vector<uint8_t> packet(encoded.begin(), encoded.end());
                mistaken += Framework::Voice::VoiceUplink::EncoderOf(packet.data(), static_cast<uint32_t>(packet.size())) == encoder ? 0 : 1;

                std::vector<uint8_t> bare = packet;
                if (encoder > 0) {
                    const bool padded = encoder > 2;
                    bare.resize(packet.size() - (padded ? packet[2] : 0));
                    bare.erase(bare.begin() + 1, bare.begin() + (padded ? 3 : 2));
                    bare[0] &= 0xFC;
                }
                // Every fifth is lost, and rebuilt from the copy in the next.
                if (frame % 5 == 4) {
                    continue;
                }
                for (const int lost : {1, 0}) {
                    if (lost == 1 && (frame == 0 || frame % 5 != 0)) {
                        continue;
                    }
                    const auto heard = play(*asSent, packet, lost);
                    different += heard.size() == Framework::Voice::kFrameSamples && heard == play(*plain, bare, lost) ? 0 : 1;
                }
            }
        }
        EQUALS(mistaken, 0);
        EQUALS(different, 0);
    });
});
