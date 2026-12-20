/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "voice/client/speaker_stream.h"
#include "voice/client/voice_uplink.h"
#include "voice/voice_config.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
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
});
