/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "instance_file.h"

#include "devtools_log.h"
#include "text.h"

#include <utils/owner_only_file.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdlib>
#include <string>
#include <system_error>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace Framework::Devtools {
    namespace {
        bool MakePrivate(const std::filesystem::path &directory) {
            if (const std::error_code error = Utils::MakeDirectoryOwnerOnly(directory)) {
                Log()->error("Cannot close '{}' to other users, so devtools will not write their token there: {}", directory.string(), error.message());
                return false;
            }
            return true;
        }
    } // namespace

    int64_t ProcessId() {
#ifdef _WIN32
        return ::_getpid();
#else
        return ::getpid();
#endif
    }

    std::filesystem::path InstancesDirectory() {
        std::error_code error;
        const char *configured = std::getenv("FW_DEV_DIR");
        const auto base        = configured != nullptr && *configured != '\0' ? std::filesystem::path(configured) : std::filesystem::temp_directory_path(error);
        return error ? std::filesystem::path() : base / "fwdev" / "instances";
    }

    bool InstanceFile::Write(const InstanceInfo &info) {
        Remove();
        std::error_code error;
        const std::filesystem::path directory = InstancesDirectory();
        if (directory.empty()) {
            Log()->error("There is no temporary directory to announce the devtools in; set FW_DEV_DIR");
            return false;
        }
        std::filesystem::create_directories(directory, error);
        if (error) {
            Log()->error("Cannot create '{}': {}", directory.string(), error.message());
            return false;
        }
        if (!MakePrivate(directory.parent_path()) || !MakePrivate(directory)) {
            return false;
        }

        const nlohmann::json document {{"pid", ProcessId()}, {"role", info.role}, {"name", info.name}, {"port", info.port}, {"token", info.token}, {"startedAt", UtcText(std::chrono::system_clock::now())}};
        const std::filesystem::path path = directory / (std::to_string(ProcessId()) + ".json");
        // Renamed into place, so the gateway never reads half a file.
        std::filesystem::path temporary = path;
        temporary += ".tmp";
        std::filesystem::remove(temporary, error); // left by a process that had our pid
        const bool written = Utils::WriteOwnerOnlyFile(temporary, ToText(document));
        if (written) {
            std::filesystem::rename(temporary, path, error);
        }
        if (!written || error) {
            Log()->error("Cannot write '{}'", path.string());
            std::filesystem::remove(temporary, error);
            return false;
        }
        _path = path;
        return true;
    }

    void InstanceFile::Remove() {
        if (_path.empty()) {
            return;
        }
        std::error_code error;
        std::filesystem::remove(_path, error);
        _path.clear();
    }
} // namespace Framework::Devtools
