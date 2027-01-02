/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace Framework::Integrations::Server {
    // Declares GET /files/<name> on the framework's webserver and serves the client resource packages
    // and asset paks there, so downloads stay off the game connection. Only published names are
    // served: the staging directory beside them holds the pak builder's indexes too. A request must carry a
    // token the server handed to a connected peer (kTokenHeader).
    //
    // The worker budget handed to Register is cut into slots of kMaxTransfersPerClient connections, one
    // slot per peer, so the webserver's other routes keep workers whatever the peers do. A peer past
    // the slots is told to retry (503, Retry-After) and where it stands (kQueueHeader): slots are
    // handed out in the order peers first asked, so a join burst drains in that order instead of
    // racing, and a slot holder is never short of its connections. A peer that stops asking leaves
    // the queue.
    class AssetFileServer final {
      public:
        static constexpr const char *kTokenHeader = "X-Download-Token";
        // How many peers stood ahead of the refused one when it asked; 0 means it is next.
        static constexpr const char *kQueueHeader = "X-Queue-Position";
        // Connections one slot carries; a budget smaller than this is one slot of that many.
        static constexpr size_t kMaxTransfersPerClient = 4;
        // Transfers a cache holding the origin secret may have open at once, beside the peers' slots.
        static constexpr size_t kMaxOriginTransfers = 16;
        // Seconds a refused peer is told to wait; its place in the queue is kept for a few of them.
        static constexpr int kRetryAfterSeconds = 2;

        struct Admission {
            bool granted         = false;
            size_t queuePosition = 0;
        };

        // maxTransfers is the worker budget: how many transfers peers may have open at once in all.
        // originSecret, when not empty, is a token of its own for a cache in front of this server: it
        // opens kMaxOriginTransfers more and never waits behind peers.
        bool Register(size_t maxTransfers, std::string originSecret = {});
        // Any thread: a larger budget. The peers in front of the line get the added slots when they next ask.
        void RaiseMaxTransfers(size_t maxTransfers);

        // Serves these names, and beside each the chunk list the client assembles it from
        // (<name>.chunks, written next to the file when missing or older than it). A mirror copies
        // both. Chunk lists are small and answered outside the transfer slots.
        void Publish(std::unordered_map<std::string, std::filesystem::path> files);

        // --- Chunk lists, on any thread ---
        // Where the chunk list of a served file is kept: beside it.
        static std::filesystem::path ChunkListPath(const std::filesystem::path &file);
        // Whether that list exists, is no older than the file and still describes it.
        static bool HasCurrentChunkList(const std::filesystem::path &file);
        // Hashes `file` into `list`. Publish does it for a file that has no current list; whoever built
        // the file off the tick thread does it there first, so publishing it hashes nothing.
        static bool WriteChunkList(const std::filesystem::path &file, const std::filesystem::path &list);

        // A fresh token for this peer, replacing any it held; empty if no randomness was available.
        std::string Grant(uint64_t peer);
        void Revoke(uint64_t peer);

        // Asks for a transfer slot on behalf of |token|; a granted one is held until Release.
        Admission Acquire(const std::string &token);
        void Release(const std::string &token);

        struct Peer {
            uint64_t guid        = 0;
            size_t openTransfers = 0;
            std::optional<size_t> queuePosition {}; // its place in line, when it was refused and still asks
        };
        // Every peer that may download.
        std::vector<Peer> GetPeers(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
        // Peers with a transfer open now, and peers refused and still asking.
        size_t GetActiveClients();
        size_t GetQueuedClients();

      private:
        bool IsGranted(const std::string &token);
        bool IsOrigin(const std::string &token) const;
        Admission AcquireOrigin();
        // Forgets the peers that stopped asking and the idle slots nobody came back for.
        void ExpireQueue(std::chrono::steady_clock::time_point now);

        std::string _originSecret;
        std::atomic<size_t> _originTransfers {0};

        std::mutex _filesMutex;
        std::unordered_map<std::string, std::filesystem::path> _files;

        std::mutex _tokensMutex;
        std::unordered_map<uint64_t, std::string> _tokens;

        struct Slot {
            size_t open = 0;                                 // connections transferring now
            std::chrono::steady_clock::time_point idleSince; // when open last reached zero
        };

        size_t _maxClients       = 1;
        size_t _transfersPerSlot = 1;
        std::mutex _slotsMutex;
        // The peers holding a client slot: transferring, or just done and kept briefly for their next file.
        std::unordered_map<std::string, Slot> _slots;
        // Tokens refused for load, oldest first, with when each last asked.
        std::deque<std::pair<std::string, std::chrono::steady_clock::time_point>> _queue;
    };
} // namespace Framework::Integrations::Server
