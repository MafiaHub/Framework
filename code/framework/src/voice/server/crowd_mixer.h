/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "crowd_planner.h"
#include "voice/speaker_stream.h"
#include "voice/voice_config.h"
#include "voice/voice_uplink.h"

#include <function2/function2.hpp>
#include <utils/fork_join_pool.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Framework::Voice {
    // Who is mixed with whom and for which listeners, from one relay table to the next. Never edited
    // once handed over.
    struct CrowdPlan {
        std::vector<CrowdGroup> groups;
        // The last frame number each group's voice was heard with, and when: `voices[i]` for `groups[i]`.
        struct Clock {
            uint16_t sequence = 0;
            int64_t atMs      = 0;
        };
        std::vector<Clock> voices;
        // Of those who got a mix until now, (listener, voice) of each who is sent that voice alone from
        // here on, sorted: their stream goes on, and is not told that it ended.
        std::vector<std::pair<uint64_t, uint64_t>> relayed;
        // (listener, talker) of each who was sent that talker alone until now and hears them in a group
        // from here on: the stream of theirs is over, and is told so.
        std::vector<std::pair<uint64_t, uint64_t>> absorbed;
        // Talkers in no group yet, to be decoded all the same: they are about to be in one.
        std::vector<uint64_t> warming;
        // When the plan was made: what arrived before it went out by the one before.
        int64_t atMs = 0;
    };

    // Turns each group of a crowd into one voice: decodes its members, once each however many hear
    // them, adds them up, encodes the sum, and sends every listener theirs in as few packets as hold
    // them.
    //
    // What goes out is what the relay itself sends: a frame of the group's voice (CrowdGroup::voice),
    // under that player's GUID and in step with their own frame numbers, so a client hears a mix, and
    // someone moving in and out of one, with nothing to know about either.
    //
    // All of it runs on a thread of its own and a few workers, on a 20ms clock, and only while
    // somebody listens to a group: a server without a crowd pays for a sleeping thread. The network
    // thread's part is to copy a packet into a list.
    class CrowdMixer final {
      public:
        // Sends one voice packet to a listener. Called from the mixing thread.
        using Send = fu2::function<void(uint64_t listener, const uint8_t *data, uint32_t length) const>;

        // `workers` threads help the mixing one; negative sizes them to the host.
        explicit CrowdMixer(int32_t workers = -1): _requestedWorkers(workers) {}
        ~CrowdMixer();
        CrowdMixer(const CrowdMixer &)            = delete;
        CrowdMixer &operator=(const CrowdMixer &) = delete;

        void Start(Send send);
        // Returns once nothing more will be sent. Idempotent.
        void Stop();

        // Any thread. A talker's frame as it arrived; dropped unless they are in a group.
        void Push(uint64_t talker, uint16_t sequence, const uint8_t *payload, uint32_t length, int64_t nowMs);

        // Any thread. What to mix from the next frame on; null, or without groups, is nothing.
        void SetPlan(std::shared_ptr<const CrowdPlan> plan);

        // One 20ms frame of every group. What the thread does on its clock; public for tests, which
        // set `send` and call it on a clock of theirs, with no Start.
        void Tick(int64_t nowMs, const Send &send);

        struct Stats {
            uint32_t groups  = 0; // being mixed
            uint32_t talkers = 0; // with a decoder
            uint64_t frames  = 0; // of mixed voice sent since the start, one per listener
            uint32_t tickUs  = 0; // what a frame of everything takes, lately
            uint64_t ticks   = 0; // times 20ms of everything were mixed since the start
        };
        Stats GetStats() const;

      private:
        // One member's voice, decoded.
        struct Talker {
            SpeakerStream stream;
            std::array<int16_t, kFrameSamples> pcm {};
            bool audio = false;
            // Their newest frame number and when it came, once `heard`.
            bool heard         = false;
            uint16_t sequence  = 0;
            int64_t sequenceMs = 0;
            int64_t neededMs   = 0; // when they last were in a group
        };

        // One group's mix. Kept from plan to plan while the same voice speaks for a group as wide, so
        // the listeners' decoders follow one encoder.
        struct Mix {
            explicit Mix(uint32_t depth);
            VoiceUplink uplink;
            std::vector<std::pair<uint64_t, Talker *>> members; // sorted by guid
            // Members to bring in, or out, over the next frame rather than on a step.
            std::vector<Talker *> joining, leaving;
            float gain     = 1.0f;
            uint64_t voice = 0;
            // Who got it before the last plan, sorted. Somebody new to it waits out the frame that fades a
            // member out: they may be new because that member is not for them to hear.
            std::vector<uint64_t> listeners;
            bool fading = false;
            std::vector<uint8_t> packet; // the relay frame to send, empty in silence
            bool planned = false;
        };

        // The frame numbers one voice's mixes go out with, whatever their width.
        struct VoiceClock {
            CrowdPlan::Clock planned;
            uint16_t next = 0;
            bool started  = false;
            bool speaking = false; // audio went out under it last frame
            bool inPlan   = false;
        };

        struct Outbox {
            uint64_t listener = 0;
            std::vector<std::pair<Mix *, bool>> mixes; // and whether the listener is new to it
        };

        struct Arrival {
            uint64_t talker   = 0;
            int64_t atMs      = 0;
            uint32_t offset   = 0;
            uint16_t sequence = 0;
            uint16_t length   = 0;
        };

        void Run();
        static bool HasGroups(const std::shared_ptr<const CrowdPlan> &plan) {
            return plan != nullptr && !plan->groups.empty();
        }
        void Follow(const CrowdPlan *plan, int64_t nowMs);
        void TakeArrivals(int64_t nowMs);
        // Notes where the streams of CrowdPlan::absorbed end: after the newest frame taken so far.
        void EndAbsorbed();
        uint16_t NumberFrame(uint64_t voice, VoiceClock &clock, int64_t nowMs) const;
        static void MixGroup(Mix &mix, uint16_t sequence);
        void SendAll(const Send &send);
        Framework::Utils::ForkJoinPool &Pool();

        const int32_t _requestedWorkers;

        // Shared with whoever pushes and plans; held to copy or swap, never across the codec.
        std::mutex _inboxMutex;
        std::condition_variable _wake;
        std::shared_ptr<const CrowdPlan> _plan;
        std::vector<Arrival> _arrivals;
        std::vector<uint8_t> _payloads;
        // Frames each talker has in the inbox: one who floods it is cut off, not the rest.
        std::unordered_map<uint64_t, uint32_t> _waiting;
        bool _running = false;
        std::thread _thread;

        // The mixing thread's own.
        Send _send;
        std::unique_ptr<Framework::Utils::ForkJoinPool> _pool;
        std::shared_ptr<const CrowdPlan> _following;
        std::vector<Arrival> _arrivalsTaken;
        std::vector<uint8_t> _payloadsTaken;
        std::unordered_map<uint64_t, std::unique_ptr<Talker>> _talkers;
        std::map<std::pair<uint64_t, uint32_t>, std::unique_ptr<Mix>> _mixes; // by voice and depth
        std::unordered_map<uint64_t, VoiceClock> _clocks;
        std::vector<Outbox> _outboxes;
        // Voices a listener no longer gets a mix of, to be told so: (listener, voice).
        std::vector<std::pair<uint64_t, uint64_t>> _ended;
        struct Absorbed {
            uint64_t listener = 0;
            uint64_t talker   = 0;
            uint16_t sequence = 0; // the first they are not sent alone
        };
        std::vector<Absorbed> _absorbed;
        std::vector<Talker *> _talkerList;
        std::vector<Mix *> _mixList;
        std::vector<uint16_t> _numbers;
        std::vector<uint8_t> _batch;

        std::atomic<uint32_t> _groupCount {0};
        std::atomic<uint32_t> _talkerCount {0};
        std::atomic<uint64_t> _framesSent {0};
        std::atomic<uint32_t> _tickUs {0};
        std::atomic<uint64_t> _ticks {0};
    };
} // namespace Framework::Voice
