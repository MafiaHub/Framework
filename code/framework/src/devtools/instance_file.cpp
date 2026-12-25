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

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <system_error>

#ifdef _WIN32
#include <process.h>
#else
#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace Framework::Devtools {
    namespace {
#ifndef _WIN32
        // A real directory (no symlink) that is ours and closed to everybody else.
        bool MakePrivate(const std::filesystem::path &directory) {
            struct stat status {};
            if (::lstat(directory.c_str(), &status) != 0) {
                Log()->error("Cannot read '{}': {}", directory.string(), std::strerror(errno));
                return false;
            }
            if (!S_ISDIR(status.st_mode) || status.st_uid != ::geteuid()) {
                Log()->error("'{}' is not a directory of this user's; devtools will not write their token there", directory.string());
                return false;
            }
            if ((status.st_mode & 077) != 0 && ::chmod(directory.c_str(), 0700) != 0) {
                Log()->error("Cannot close '{}' to other users: {}", directory.string(), std::strerror(errno));
                return false;
            }
            return true;
        }

        bool WriteNew(const std::filesystem::path &path, const std::string &text) {
            ::unlink(path.c_str()); // left by a process that had our pid
            const int file = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
            if (file < 0) {
                return false;
            }
            size_t written = 0;
            while (written < text.size()) {
                const ssize_t count = ::write(file, text.data() + written, text.size() - written);
                if (count < 0 && errno == EINTR) {
                    continue;
                }
                if (count <= 0) {
                    break;
                }
                written += static_cast<size_t>(count);
            }
            return ::close(file) == 0 && written == text.size();
        }
#else
        // %TEMP% is the user's own.
        bool MakePrivate(const std::filesystem::path &) {
            return true;
        }

        bool WriteNew(const std::filesystem::path &path, const std::string &text) {
            std::ofstream file(path, std::ios::binary | std::ios::trunc);
            file << text;
            return static_cast<bool>(file.flush());
        }
#endif
    } // namespace

    int64_t ProcessId() {
#ifdef _WIN32
        return ::_getpid();
#else
        return ::getpid();
#endif
    }

    std::filesystem::path InstancesDirectory() {
        const char *configured = std::getenv("FW_DEV_DIR");
        const auto base        = configured != nullptr && *configured != '\0' ? std::filesystem::path(configured) : std::filesystem::temp_directory_path();
        return base / "fwdev" / "instances";
    }

    bool InstanceFile::Write(const InstanceInfo &info) {
        Remove();
        std::error_code error;
        const std::filesystem::path directory = InstancesDirectory();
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
        const bool written = WriteNew(temporary, ToText(document));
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
