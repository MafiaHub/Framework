/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "voice/client/voice_activity_gate.h"

#include <array>
#include <cstdint>
#include <limits>

MODULE(voice_activity, {
    IT("opens on a frame above the threshold and holds after it", {
        Framework::Voice::VoiceActivityGate gate;
        gate.SetThreshold(0.1f);
        gate.SetHold(300);

        EQUALS(gate.Update(0.05f, 1000), false);
        EQUALS(gate.Update(0.2f, 1020), true);
        EQUALS(gate.Update(0.01f, 1100), true);
        EQUALS(gate.Update(0.01f, 1319), true);
        EQUALS(gate.Update(0.01f, 1320), false);
    });

    IT("restarts the hold on every loud frame", {
        Framework::Voice::VoiceActivityGate gate;
        gate.SetThreshold(0.1f);
        gate.SetHold(300);

        gate.Update(0.2f, 1000);
        gate.Update(0.2f, 1250);
        EQUALS(gate.Update(0.0f, 1500), true);
        EQUALS(gate.Update(0.0f, 1550), false);
    });

    IT("closes at once on a cut, hold or not", {
        Framework::Voice::VoiceActivityGate gate;
        gate.SetThreshold(0.1f);
        gate.Update(0.5f, 1000);
        gate.Cut();
        EQUALS(gate.IsOpen(), false);
        EQUALS(gate.Update(0.0f, 1001), false);
    });

    IT("never opens on silence, even at a zero threshold", {
        Framework::Voice::VoiceActivityGate gate;
        gate.SetThreshold(0.0f);
        EQUALS(gate.Update(0.0f, 1000), false);
    });

    IT("clamps the threshold and ignores a non-finite one", {
        Framework::Voice::VoiceActivityGate gate;
        gate.SetThreshold(2.0f);
        EQUALS(gate.GetThreshold(), 1.0f);
        gate.SetThreshold(std::numeric_limits<float>::quiet_NaN());
        EQUALS(gate.GetThreshold(), 1.0f);
    });
});
