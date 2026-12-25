/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

#include <logging/logger.h>

#include <memory>

namespace Framework::Devtools {
    inline std::shared_ptr<spdlog::logger> Log() {
        return Logging::GetLogger("Devtools");
    }
} // namespace Framework::Devtools
