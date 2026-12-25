/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

#include <cstdint>
#include <string>

namespace Framework::Integrations::Client {
    // On-connect asset transfer state, read off the HTTP downloader every networking tick.
    struct AssetDownloadStatus {
        bool downloading         = false;
        float progress           = 0.0f; // 0..1 over the whole set
        uint64_t bytesDownloaded = 0;
        uint64_t bytesTotal      = 0;
        uint32_t filesDownloaded = 0;
        uint32_t filesTotal      = 0;
        std::string currentFile;
        // Recent throughput, smoothed over the last few seconds; 0 until bytes move.
        uint64_t bytesPerSecond = 0;
        // The server has no slot free and the download is waiting for one; queuePosition is how many
        // peers stand ahead (0 is next), -1 when the server did not say.
        bool waitingForSlot   = false;
        int32_t queuePosition = -1;
        // Transfers interrupted after moving bytes and resumed, over the whole set.
        uint32_t cuts = 0;
        // Why the download failed, for the player; empty while it runs or once it succeeded.
        std::string failure;
    };

    // Observable stages of the connect handshake, for a mod's loading UI.
    enum class ConnectionPhase {
        Disconnected,
        Connecting,
        Authenticating,
        Downloading,
        Starting,
        InGame,
    };

    // What tools call it.
    constexpr const char *PhaseName(ConnectionPhase phase) {
        switch (phase) {
        case ConnectionPhase::Disconnected: return "disconnected";
        case ConnectionPhase::Connecting: return "connecting";
        case ConnectionPhase::Authenticating: return "authenticating";
        case ConnectionPhase::Downloading: return "downloading";
        case ConnectionPhase::Starting: return "starting";
        case ConnectionPhase::InGame: return "inGame";
        }
        return "unknown";
    }
} // namespace Framework::Integrations::Client
