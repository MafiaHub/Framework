/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "utils/time.h"

MODULE(time_compare, {
    IT("orders distinct time points within a millisecond", {
        const Framework::Utils::Time::TimePoint earlier{};
        const auto later = earlier + Framework::Utils::Time::TimePoint::duration(1);
        EQUALS(Framework::Utils::Time::Compare(earlier, earlier), 0);
        EQUALS(Framework::Utils::Time::Compare(earlier, later), -1);
        EQUALS(Framework::Utils::Time::Compare(later, earlier), 1);
    });
});
