/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "mumble_server.h"
#include "voice/voice_backend.h"

#include <networking/rpc/voice_settings.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Framework::Networking {
    class NetworkServer;
} // namespace Framework::Networking

namespace Framework::Voice {
    // The changes that take the sorted list `from` to the sorted list `to`. Both outputs are cleared
    // first.
    void DiffSortedGuids(const std::vector<uint64_t> &from, const std::vector<uint64_t> &to, std::vector<uint64_t> &added, std::vector<uint64_t> &removed);

    // VoiceServer's Mumble half, kept out of it so the RakVoice path reads as it did. VoiceServer still
    // decides who hears whom and publishes the relay table; this carries the answer over Mumble:
    // - embedded: runs the MumbleServer, which forwards each talker's packets to the table's listeners,
    //   and issues each player the token they authenticate to it with;
    // - external: murmurd routes nothing by position, so each player is sent the listeners their voice
    //   reaches (VoiceWhisperTargets), as changes, and their client whispers to exactly those.
    //
    // Admit, Remove, PublishTargets and the target bookkeeping belong to VoiceServer's lock. The token
    // map has a lock of its own, which is all the embedded server's thread ever takes here.
    class MumbleVoiceHost final {
      public:
        struct Hooks {
            // The relay table VoiceServer last published.
            std::function<RelayTablePtr()> relayTable;
            // The embedded server accepted a voice packet from `talker`.
            std::function<void(uint64_t talker)> onVoice;
        };

        // A change to one player's targets, ready to send.
        using TargetMessage = std::pair<uint64_t, Networking::RPC::VoiceWhisperTargets>;

        explicit MumbleVoiceHost(const VoiceBackendConfig &config);
        ~MumbleVoiceHost();

        MumbleVoiceHost(const MumbleVoiceHost &)            = delete;
        MumbleVoiceHost &operator=(const MumbleVoiceHost &) = delete;

        // Embedded: starts the server on the configured bind host, else `defaultBindHost`. False, with
        // GetError set, when it cannot. External: nothing to start, always true.
        bool Start(const std::string &defaultBindHost, Hooks hooks);
        // Idempotent.
        void Stop();

        const std::string &GetError() const {
            return _error;
        }

        const VoiceBackendConfig &GetConfig() const {
            return _config;
        }

        bool IsExternal() const {
            return _config.mode == MumbleMode::External;
        }

        // The port the embedded server listens on (the configured one unless it was 0), else the
        // configured port.
        uint16_t GetPort() const;

        // The embedded server, for diagnostics and tests; null in external mode or before Start.
        MumbleServer *GetServer() {
            return _server.get();
        }

        // What a joining player is told. Issues their token in embedded mode (the same one if they
        // already hold one), and in external mode starts their targets from nothing.
        Networking::RPC::VoiceBackendSettings Admit(uint64_t guid);

        // The player left the game server: their token stops working and their voice connection is
        // closed.
        void Remove(uint64_t guid);

        // The player an Authenticate names through its password or tokens; 0 for none. The embedded
        // server's thread.
        uint64_t Authenticate(const std::string &password, const std::vector<std::string> &tokens) const;

        // External: the change to every admitted player's targets since the last call, from the table
        // VoiceServer just published. A player whose targets did not change gets nothing; one just
        // admitted gets their whole list, flagged reset, even an empty one.
        void ComputeTargetChanges(const RelayTable &table, std::vector<TargetMessage> &out);

        // ComputeTargetChanges, sent.
        void PublishTargets(const RelayTable &table, Networking::NetworkServer *server);

      private:
        struct Targets {
            std::vector<uint64_t> sent; // sorted
            bool fresh = true;
        };

        // Appends the messages for one change, split to VoiceWhisperTargets::kMaxPerMessage.
        static void AppendChange(uint64_t guid, bool reset, const std::vector<uint64_t> &added, const std::vector<uint64_t> &removed, std::vector<TargetMessage> &out);

        VoiceBackendConfig _config;
        std::unique_ptr<MumbleServer> _server;
        std::string _error;
        std::string _certificateSha256;

        mutable std::mutex _tokenMutex;
        std::unordered_map<std::string, uint64_t> _guidByToken;
        std::unordered_map<uint64_t, std::string> _tokenByGuid;

        std::unordered_map<uint64_t, Targets> _targets;
        std::vector<uint64_t> _current;
        std::vector<uint64_t> _added;
        std::vector<uint64_t> _removed;
        std::vector<TargetMessage> _messages;
    };
} // namespace Framework::Voice
