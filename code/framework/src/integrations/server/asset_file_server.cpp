/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "asset_file_server.h"

#include <core_modules.h>
#include <http/webserver.h>
#include <logging/logger.h>
#include <utils/crypto.h>
#include <utils/path.h>
#include <utils/streamed_assets/transfer.h>

#include <httplib.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <memory>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Framework::Integrations::Server {
    namespace {
        // Read per provider call: large enough that a transfer is bound by the socket, not the disk.
        constexpr size_t kReadChunk = 1024 * 1024;
        // A refusal is about this moment and this token; no cache may repeat it to somebody else.
        void Refuse(httplib::Response &res, int status) {
            res.status = status;
            res.set_header("Cache-Control", "no-store");
        }
        // Only for a cache that showed the origin secret: a player's own answer stays out of shared caches.
        constexpr const char *kImmutable = "public, max-age=31536000, immutable";
        // A refused peer keeps its place this long after it last asked; a peer that left stops asking.
        constexpr auto kQueueEntryLifetime = std::chrono::seconds(AssetFileServer::kRetryAfterSeconds * 4);
    } // namespace

    bool AssetFileServer::Register(size_t maxTransfers, std::string originSecret) {
        const auto webServer = CoreModules::GetWebserver();
        if (!webServer) {
            return false;
        }
        // Whole slots only: the connections of a slot are its holder's whatever the others do, so the
        // slots never add up to more than the budget. What is left over stays with the other routes.
        _transfersPerSlot = std::max<size_t>(std::min(kMaxTransfersPerClient, maxTransfers), 1);
        _maxClients       = std::max<size_t>(maxTransfers / _transfersPerSlot, 1);
        _originSecret     = std::move(originSecret);
        webServer->RegisterRequest(R"(/files/([^/]+))", [this](const httplib::Request &req, httplib::Response &res) {
            const std::string token = req.get_header_value(kTokenHeader);
            const bool origin       = IsOrigin(token);
            if (!origin && !IsGranted(token)) {
                Refuse(res, 403);
                return;
            }

            std::filesystem::path path;
            {
                std::lock_guard lock(_filesMutex);
                const auto file = _files.find(req.matches[1].str());
                if (file == _files.end()) {
                    Refuse(res, 404);
                    return;
                }
                path = file->second;
            }

            // A chunk list is small and a queued peer needs it before its turn; it takes no slot.
            if (path.extension() == ".chunks") {
                std::ifstream list(path, std::ios::binary);
                if (!list.is_open()) {
                    Refuse(res, 404);
                    return;
                }
                if (origin) {
                    res.set_header("Cache-Control", kImmutable);
                }
                res.set_content(std::string(std::istreambuf_iterator<char>(list), std::istreambuf_iterator<char>()), "text/plain");
                return;
            }

            auto stream = std::make_shared<std::ifstream>(path, std::ios::binary);
            std::error_code code;
            const auto size = std::filesystem::file_size(path, code);
            if (!stream->is_open() || code) {
                Refuse(res, 404);
                return;
            }

            // A transfer holds its worker until the last byte, so the slot is taken here and given back
            // by the releaser, which httplib runs however the response ends.
            const Admission admission = origin ? AcquireOrigin() : Acquire(token);
            if (!admission.granted) {
                Refuse(res, 503);
                res.set_header("Retry-After", std::to_string(kRetryAfterSeconds));
                res.set_header(kQueueHeader, std::to_string(admission.queuePosition));
                // A refused peer sleeps out the pause on a connection it keeps alive; the worker that
                // connection would hold meanwhile is wanted for the transfers.
                res.set_header("Connection", "close");
                return;
            }
            if (origin) {
                res.set_header("Cache-Control", kImmutable);
            }
            auto buffer = std::make_shared<std::vector<char>>(kReadChunk);
            res.set_content_provider(
                static_cast<size_t>(size), "application/octet-stream",
                [stream, buffer](size_t offset, size_t length, httplib::DataSink &sink) {
                    stream->seekg(static_cast<std::streamoff>(offset));
                    const auto read = stream->read(buffer->data(), static_cast<std::streamsize>(std::min(length, buffer->size()))).gcount();
                    return read > 0 && sink.write(buffer->data(), static_cast<size_t>(read));
                },
                [this, token, origin](bool) {
                    if (origin) {
                        --_originTransfers;
                    }
                    else {
                        Release(token);
                    }
                });
        });
        // Declared after the file route, which wins for a published name: every other path under /files/
        // ends here, so the static directory never answers for it.
        webServer->RegisterRequest(R"(/files(/.*)?)", [](const httplib::Request &, httplib::Response &res) {
            Refuse(res, 404);
        });
        return true;
    }

    std::string AssetFileServer::Grant(uint64_t peer) {
        std::array<uint8_t, 32> bytes {};
        if (!Utils::Crypto::RandomBytes(bytes.data(), bytes.size())) {
            Logging::GetLogger(FRAMEWORK_INNER_SERVER)->error("No randomness for a download token; peer {} cannot fetch files", peer);
            Revoke(peer);
            return {};
        }
        std::string token = Utils::Crypto::ToHex(bytes.data(), bytes.size());
        std::lock_guard lock(_tokensMutex);
        _tokens[peer] = token;
        return token;
    }

    void AssetFileServer::Revoke(uint64_t peer) {
        std::string token;
        {
            std::lock_guard lock(_tokensMutex);
            const auto it = _tokens.find(peer);
            if (it == _tokens.end()) {
                return;
            }
            token = it->second;
            _tokens.erase(it);
        }
        // Its transfers end on their own and release themselves; only its place in line goes now.
        std::lock_guard lock(_slotsMutex);
        std::erase_if(_queue, [&token](const auto &entry) {
            return entry.first == token;
        });
    }

    bool AssetFileServer::IsOrigin(const std::string &token) const {
        return !_originSecret.empty() && Utils::Crypto::ConstantTimeEquals(_originSecret, token);
    }

    AssetFileServer::Admission AssetFileServer::AcquireOrigin() {
        if (++_originTransfers > kMaxOriginTransfers) {
            --_originTransfers;
            return {false, 0};
        }
        return {true, 0};
    }

    bool AssetFileServer::IsGranted(const std::string &token) {
        if (token.empty()) {
            return false;
        }
        std::lock_guard lock(_tokensMutex);
        return std::any_of(_tokens.begin(), _tokens.end(), [&token](const auto &entry) {
            return Utils::Crypto::ConstantTimeEquals(entry.second, token);
        });
    }

    void AssetFileServer::ExpireQueue(std::chrono::steady_clock::time_point now) {
        std::erase_if(_queue, [now](const auto &entry) {
            return now - entry.second > kQueueEntryLifetime;
        });
        // A peer between two files of its set keeps its slot for a moment, so a burst does not push it
        // to the back of the line after every file; one that is done lets go.
        for (auto it = _slots.begin(); it != _slots.end();) {
            if (it->second.open == 0 && now - it->second.idleSince > kQueueEntryLifetime) {
                it = _slots.erase(it);
            }
            else {
                ++it;
            }
        }
    }

    AssetFileServer::Admission AssetFileServer::Acquire(const std::string &token) {
        const auto now = std::chrono::steady_clock::now();
        std::lock_guard lock(_slotsMutex);
        ExpireQueue(now);

        // A peer holding a slot opens more connections on it, up to the slot's share; nobody else's
        // transfers can take them.
        if (const auto held = _slots.find(token); held != _slots.end()) {
            if (held->second.open >= _transfersPerSlot) {
                return {false, 0};
            }
            ++held->second.open;
            return {true, 0};
        }

        // A slot kept idle for its holder's next file is spare capacity for the line, not a hold on it.
        const size_t busy = static_cast<size_t>(std::count_if(_slots.begin(), _slots.end(), [](const auto &entry) {
            return entry.second.open > 0;
        }));
        const size_t free = _maxClients > busy ? _maxClients - busy : 0;
        auto place        = std::find_if(_queue.begin(), _queue.end(), [&token](const auto &entry) {
            return entry.first == token;
        });
        if (place == _queue.end()) {
            _queue.emplace_back(token, now);
            place = std::prev(_queue.end());
        }
        place->second         = now;
        const size_t position = static_cast<size_t>(std::distance(_queue.begin(), place));
        // Slots go to the front of the line: the free ones cover the first |free| waiting peers.
        if (position >= free) {
            return {false, position};
        }
        _queue.erase(place);
        if (_slots.size() >= _maxClients) {
            // Every slot is held and at least one sits idle: the longest idle one goes to the newcomer.
            const auto idle = std::min_element(_slots.begin(), _slots.end(), [](const auto &a, const auto &b) {
                if ((a.second.open == 0) != (b.second.open == 0)) {
                    return a.second.open == 0;
                }
                return a.second.idleSince < b.second.idleSince;
            });
            _slots.erase(idle);
        }
        _slots[token] = Slot {1, now};
        return {true, 0};
    }

    void AssetFileServer::Release(const std::string &token) {
        std::lock_guard lock(_slotsMutex);
        const auto held = _slots.find(token);
        if (held == _slots.end() || held->second.open == 0) {
            return;
        }
        if (--held->second.open == 0) {
            held->second.idleSince = std::chrono::steady_clock::now();
        }
    }

    std::vector<AssetFileServer::Peer> AssetFileServer::GetPeers(std::chrono::steady_clock::time_point now) {
        std::vector<std::pair<uint64_t, std::string>> granted;
        {
            std::lock_guard lock(_tokensMutex);
            granted.assign(_tokens.begin(), _tokens.end());
        }
        std::lock_guard lock(_slotsMutex);
        // Those that stopped asking are dropped when somebody next asks; until then they hold no place.
        std::unordered_map<std::string_view, size_t> places;
        for (const auto &[token, askedAt] : _queue) {
            if (now - askedAt <= kQueueEntryLifetime) {
                places.emplace(token, places.size());
            }
        }
        std::vector<Peer> peers;
        for (const auto &[guid, token] : granted) {
            Peer peer {.guid = guid};
            if (const auto slot = _slots.find(token); slot != _slots.end()) {
                peer.openTransfers = slot->second.open;
            }
            if (const auto place = places.find(token); place != places.end()) {
                peer.queuePosition = place->second;
            }
            peers.push_back(peer);
        }
        return peers;
    }

    size_t AssetFileServer::GetActiveClients() {
        std::lock_guard lock(_slotsMutex);
        return static_cast<size_t>(std::count_if(_slots.begin(), _slots.end(), [](const auto &entry) {
            return entry.second.open > 0;
        }));
    }

    size_t AssetFileServer::GetQueuedClients() {
        const auto now = std::chrono::steady_clock::now();
        std::lock_guard lock(_slotsMutex);
        return static_cast<size_t>(std::count_if(_queue.begin(), _queue.end(), [now](const auto &entry) {
            return now - entry.second <= kQueueEntryLifetime;
        }));
    }

    std::filesystem::path AssetFileServer::ChunkListPath(const std::filesystem::path &file) {
        return file.string() + ".chunks";
    }

    // A list beside the file is kept while it is newer than the file and still describes it;
    // one of another shape (an older format, a write cut short) is made again.
    bool AssetFileServer::HasCurrentChunkList(const std::filesystem::path &path) {
        const std::filesystem::path list = ChunkListPath(path);
        std::error_code code;
        if (!std::filesystem::exists(list, code) || code || std::filesystem::last_write_time(list, code) < std::filesystem::last_write_time(path, code) || code) {
            return false;
        }
        const auto size = std::filesystem::file_size(path, code);
        if (code) {
            return false;
        }
        std::ifstream in(list, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::vector<Utils::StreamedAssets::Chunk> chunks;
        return Utils::StreamedAssets::ParseChunkList(text, size, chunks);
    }

    bool AssetFileServer::WriteChunkList(const std::filesystem::path &file, const std::filesystem::path &list) {
        const std::vector<Utils::StreamedAssets::Chunk> chunks = Utils::StreamedAssets::HashFileChunks(Utils::PathToUtf8(file));
        if (chunks.empty()) {
            return false;
        }
        std::ofstream out(list, std::ios::binary | std::ios::trunc);
        out << Utils::StreamedAssets::FormatChunkList(chunks);
        return static_cast<bool>(out);
    }

    void AssetFileServer::Publish(std::unordered_map<std::string, std::filesystem::path> files) {
        std::unordered_map<std::string, std::filesystem::path> lists;
        for (const auto &[name, path] : files) {
            const std::filesystem::path list = ChunkListPath(path);
            if (!HasCurrentChunkList(path) && !WriteChunkList(path, list)) {
                Logging::GetLogger(FRAMEWORK_INNER_SERVER)->warn("Could not write the chunk list of '{}'; clients read it whole", name);
                continue;
            }
            lists[Utils::StreamedAssets::ChunkListFileName(name)] = list;
        }
        files.insert(lists.begin(), lists.end());
        std::lock_guard lock(_filesMutex);
        _files = std::move(files);
    }
} // namespace Framework::Integrations::Server
