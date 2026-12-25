/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2022, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "alloc_counter.h"
#include "logging/logger.h"
#include "unit.h"

#include <cstdlib>
#include <new>

// Feeds FrameworkTests::AllocationScope. Every other form of new and delete defaults onto these two.
void *operator new(std::size_t size) {
    if (FrameworkTests::g_countAllocations) {
        ++FrameworkTests::g_allocations;
    }
    if (void *block = std::malloc(size == 0 ? 1 : size)) {
        return block;
    }
    throw std::bad_alloc();
}

void operator delete(void *block) noexcept {
    std::free(block);
}

void operator delete(void *block, std::size_t) noexcept {
    std::free(block);
}

// Each group is a source file of groups/, which includes the modules it registers.
UNIT_GROUP(core);
UNIT_GROUP(networking);
UNIT_GROUP(voice);
UNIT_GROUP(entities);
UNIT_GROUP(scripting);
UNIT_GROUP(servers);
#ifdef _WIN32
UNIT_GROUP(windows);
#endif

int main() {
    UNIT_CREATE("FrameworkTests");

    Framework::Logging::GetInstance()->PauseLogging(true);

    UNIT_ADD_GROUP(core);
    UNIT_ADD_GROUP(networking);
    UNIT_ADD_GROUP(voice);
    UNIT_ADD_GROUP(entities);
    UNIT_ADD_GROUP(scripting);
#ifdef _WIN32
    UNIT_ADD_GROUP(windows);
#endif
    // Starts and stops whole servers, which shuts the logger down with each: kept last.
    UNIT_ADD_GROUP(servers);

    return UNIT_RUN();
}
