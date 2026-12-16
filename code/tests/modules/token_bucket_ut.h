/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

#include "utils/token_bucket.h"

#include <chrono>

MODULE(token_bucket, {
    IT("lets a burst through and then no more than its rate", {
        const Framework::Utils::TokenBucket::Clock::time_point start {};
        Framework::Utils::TokenBucket bucket(10.0, 5.0, start);
        int taken = 0;
        for (int i = 0; i < 20; ++i) {
            taken += bucket.Take(start) ? 1 : 0;
        }
        EQUALS(taken, 5);
        // Half a second at ten a second is five more, not six.
        taken = 0;
        for (int i = 0; i < 20; ++i) {
            taken += bucket.Take(start + std::chrono::milliseconds(500)) ? 1 : 0;
        }
        EQUALS(taken, 5);
        EQUALS(bucket.Take(start + std::chrono::milliseconds(500)), false);
        EQUALS(bucket.Take(start + std::chrono::milliseconds(600)), true);
    });

    IT("saves up no more than its burst, however long it is left alone", {
        const Framework::Utils::TokenBucket::Clock::time_point start {};
        Framework::Utils::TokenBucket bucket(10.0, 5.0, start);
        int taken = 0;
        for (int i = 0; i < 20; ++i) {
            taken += bucket.Take(start + std::chrono::hours(1)) ? 1 : 0;
        }
        EQUALS(taken, 5);
    });

    IT("never runs out when it has no rate", {
        Framework::Utils::TokenBucket unlimited(0.0, 0.0);
        int taken = 0;
        for (int i = 0; i < 1000; ++i) {
            taken += unlimited.Take() ? 1 : 0;
        }
        EQUALS(taken, 1000);
        Framework::Utils::TokenBucket byDefault;
        EQUALS(byDefault.Take(), true);
    });

    IT("takes a cost of several tokens at once, and never one over its burst", {
        const Framework::Utils::TokenBucket::Clock::time_point start {};
        Framework::Utils::TokenBucket bucket(100.0, 1000.0, start);
        EQUALS(bucket.Take(600.0, start), true);
        EQUALS(bucket.Take(600.0, start), false);
        EQUALS(bucket.Take(400.0, start), true);
        // Two seconds refill two hundred.
        EQUALS(bucket.Take(200.0, start + std::chrono::seconds(2)), true);
        EQUALS(bucket.Take(1.0, start + std::chrono::seconds(2)), false);
        EQUALS(bucket.Take(1001.0, start + std::chrono::hours(1)), false);
    });

    IT("is not set back by a clock reading older than its last", {
        const Framework::Utils::TokenBucket::Clock::time_point start {};
        Framework::Utils::TokenBucket bucket(1.0, 1.0, start + std::chrono::seconds(10));
        EQUALS(bucket.Take(start + std::chrono::seconds(10)), true);
        EQUALS(bucket.Take(start), false);
        EQUALS(bucket.Take(start + std::chrono::seconds(11)), true);
    });
});
