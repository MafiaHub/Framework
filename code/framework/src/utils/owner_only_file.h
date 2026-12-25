/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

#include <filesystem>
#include <string_view>
#include <system_error>

namespace Framework::Utils {
    // Writes a new file that this user (and on Windows the system) alone can open, from its creation on: there is no
    // moment at which others could. On disk when it returns true. False when it cannot, or when there is a file of
    // that name already; what was written until a failure is the caller's to remove.
    bool WriteOwnerOnlyFile(const std::filesystem::path &path, std::string_view contents);

    // Closes a directory to everybody else, and on Windows what is made in it. Refused when it is not a directory of
    // this user's; a symbolic link to one is not.
    std::error_code MakeDirectoryOwnerOnly(const std::filesystem::path &directory);
} // namespace Framework::Utils
