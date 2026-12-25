/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace Framework::Devtools {
    // What tools/fwdev-mcp needs to find this process and be let in.
    struct InstanceInfo {
        std::string role; // "server" or "client"
        std::string name;
        uint16_t port = 0;
        std::string token;
    };

    int64_t ProcessId();

    // $FW_DEV_DIR/fwdev/instances, else <temporary directory>/fwdev/instances. The gateway looks in the same place.
    // Empty when there is neither.
    std::filesystem::path InstancesDirectory();

    // <directory>/<pid>.json while it lives. The file holds the token, so where other users could reach it
    // (a shared /tmp) the directory must be ours alone, or nothing is written.
    class InstanceFile final {
      public:
        InstanceFile() = default;
        ~InstanceFile() {
            Remove();
        }
        InstanceFile(const InstanceFile &)            = delete;
        InstanceFile &operator=(const InstanceFile &) = delete;

        // False, with the reason logged, when it could not be written safely.
        bool Write(const InstanceInfo &info);
        void Remove();

        const std::filesystem::path &Path() const {
            return _path;
        }

      private:
        std::filesystem::path _path;
    };
} // namespace Framework::Devtools
