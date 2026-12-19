/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "utils/persistent_config.h"

// Config::Get/GetDefault/Set are templates that instantiate against nlohmann::json, so this TU
// needs the full definition — persistent_config.h only forward-declares it via json_fwd.hpp.
#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <string>

MODULE(persistent_config, {
    const auto tempPath = (std::filesystem::temp_directory_path() / "fw_persistent_config_ut.json").string();
    std::filesystem::remove(tempPath);

    IT("stays usable when the file does not exist", {
        Framework::Utils::PersistentConfig config(tempPath);
        EQUALS(config.Load(), false);
        EQUALS(config.IsParsed(), true);
        EQUALS(config.GetDefault<int>("missing", 42), 42);
    });

    IT("round-trips values through Save and Load", {
        {
            Framework::Utils::PersistentConfig config(tempPath);
            config.Load();
            config.Set<std::string>("host", "192.168.1.10");
            config.Set("port", 27015);
            EQUALS(config.Save(), true);
        }
        Framework::Utils::PersistentConfig config(tempPath);
        EQUALS(config.Load(), true);
        STREQUALS(config.GetDefault<std::string>("host", "").c_str(), "192.168.1.10");
        EQUALS(config.GetDefault<int>("port", 0), 27015);
    });

    IT("round-trips a wide path with non-ASCII letters as UTF-8", {
        const std::wstring path = L"E:/Let\u00F6lt\u00E9s/Fortnite/HogwartsLegacy";
        {
            Framework::Utils::PersistentConfig config(tempPath);
            config.Load();
            config.Set<std::wstring>("game_path", path);
            EQUALS(config.Save(), true);
        }
        Framework::Utils::PersistentConfig config(tempPath);
        EQUALS(config.Load(), true);
        EQUALS(config.GetDefault<std::wstring>("game_path", L"") == path, true);
        STREQUALS(config.GetDefault<std::string>("game_path", "").c_str(), "E:/Let\xC3\xB6lt\xC3\xA9s/Fortnite/HogwartsLegacy");
    });

    IT("falls back to defaults when the file is corrupt", {
        {
            std::ofstream file(tempPath, std::ios::trunc);
            file << "{not json";
        }
        Framework::Utils::PersistentConfig config(tempPath);
        EQUALS(config.Load(), false);
        EQUALS(config.IsParsed(), true);
        EQUALS(config.GetDefault<int>("missing", 7), 7);
    });

    std::filesystem::remove(tempPath);
});
