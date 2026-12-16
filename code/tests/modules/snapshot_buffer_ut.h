/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "utils/snapshot_buffer.h"

MODULE(snapshot_buffer, {
    IT("returns false when empty", {
        Framework::Utils::TransformSnapshotBuffer buffer;
        Framework::Utils::TransformSnapshot out;
        bool held = true;
        EQUALS(buffer.Empty(), true);
        EQUALS(buffer.Sample(1000, out, &held), false);
        EQUALS(held, false);
    });

    IT("latches a single sample regardless of render time", {
        Framework::Utils::TransformSnapshotBuffer buffer;
        Framework::Utils::TransformSnapshot snap;
        snap.position = glm::vec3(5.0f, 0.0f, 0.0f);
        buffer.Push(snap, 1000);
        Framework::Utils::TransformSnapshot out;
        bool held = false;
        EQUALS(buffer.Sample(500, out, &held), true);
        EQUALS(held, true);
        EQUALS(out.position, snap.position);
        EQUALS(buffer.Sample(2000, out, &held), true);
        EQUALS(held, true);
        EQUALS(out.position, snap.position);
    });

    IT("interpolates position between bracketing samples", {
        Framework::Utils::TransformSnapshotBuffer buffer;
        Framework::Utils::TransformSnapshot a, b;
        a.position = glm::vec3(0.0f);
        a.velocity = glm::vec3(2.0f, 0.0f, 0.0f); // already moving, so the 10u step is not a teleport
        b.position = glm::vec3(10.0f, 0.0f, 0.0f);
        buffer.Push(a, 1000);
        buffer.Push(b, 1100);
        Framework::Utils::TransformSnapshot out;
        bool held = true;
        EQUALS(buffer.Sample(1050, out, &held), true);
        EQUALS(held, false);
        EQUALS(out.position, glm::vec3(5.0f, 0.0f, 0.0f));
    });

    IT("derives velocity from bracket displacement", {
        Framework::Utils::TransformSnapshotBuffer buffer;
        Framework::Utils::TransformSnapshot a, b;
        a.position = glm::vec3(0.0f);
        a.velocity = glm::vec3(2.0f, 0.0f, 0.0f); // already moving, so the 10u step is not a teleport
        b.position = glm::vec3(10.0f, 0.0f, 0.0f);
        buffer.Push(a, 1000);
        buffer.Push(b, 1100);
        Framework::Utils::TransformSnapshot out;
        EQUALS(buffer.Sample(1050, out), true);
        EQUALS(out.velocity, glm::vec3(100.0f, 0.0f, 0.0f));
    });

    IT("holds the oldest sample behind the buffer", {
        Framework::Utils::TransformSnapshotBuffer buffer;
        Framework::Utils::TransformSnapshot a, b;
        a.position = glm::vec3(1.0f, 0.0f, 0.0f);
        b.position = glm::vec3(2.0f, 0.0f, 0.0f);
        buffer.Push(a, 1000);
        buffer.Push(b, 1100);
        Framework::Utils::TransformSnapshot out;
        bool held = false;
        EQUALS(buffer.Sample(500, out, &held), true);
        EQUALS(held, true);
        EQUALS(out.position, a.position);
    });

    IT("extrapolates along velocity on underrun", {
        Framework::Utils::TransformSnapshotBuffer buffer;
        Framework::Utils::TransformSnapshot a, b;
        a.position = glm::vec3(0.0f);
        b.position = glm::vec3(1.0f, 0.0f, 0.0f);
        b.velocity = glm::vec3(10.0f, 0.0f, 0.0f);
        buffer.Push(a, 1000);
        buffer.Push(b, 1100);
        Framework::Utils::TransformSnapshot out;
        bool held = true;
        EQUALS(buffer.Sample(1200, out, &held), true); // 100ms past newest at 10 u/s -> +1.0
        EQUALS(held, false);
        EQUALS(out.position, glm::vec3(2.0f, 0.0f, 0.0f));
    });

    IT("caps extrapolation at maxExtrapolationMs", {
        Framework::Utils::SnapshotBufferConfig config;
        config.maxExtrapolationMs = 100.0f;
        Framework::Utils::TransformSnapshotBuffer buffer(&config);
        Framework::Utils::TransformSnapshot a, b;
        b.position = glm::vec3(1.0f, 0.0f, 0.0f);
        b.velocity = glm::vec3(10.0f, 0.0f, 0.0f);
        buffer.Push(a, 1000);
        buffer.Push(b, 1100);
        Framework::Utils::TransformSnapshot out;
        bool held = true;
        EQUALS(buffer.Sample(1199, out, &held), true);
        EQUALS(held, false);
        EQUALS(buffer.Sample(1200, out, &held), true);
        EQUALS(held, true);
        EQUALS(buffer.Sample(5000, out, &held), true); // way past newest, clamped to 100ms -> +1.0
        EQUALS(held, true);
        EQUALS(out.position, glm::vec3(2.0f, 0.0f, 0.0f));

        b.position = glm::vec3(2.0f, 0.0f, 0.0f);
        buffer.Push(b, 1200);
        EQUALS(buffer.Sample(1250, out, &held), true);
        EQUALS(held, false);
    });

    IT("treats a large jump as teleport and clears history", {
        Framework::Utils::TransformSnapshotBuffer buffer;
        Framework::Utils::TransformSnapshot a, b;
        a.position = glm::vec3(0.0f);
        b.position = glm::vec3(1000.0f, 0.0f, 0.0f);
        buffer.Push(a, 1000);
        buffer.Push(b, 1100);
        Framework::Utils::TransformSnapshot out;
        EQUALS(buffer.Sample(1050, out), true); // single-sample latch, no sweep across the map
        EQUALS(out.position, b.position);
    });

    IT("ignores out-of-order and duplicate timestamps", {
        Framework::Utils::TransformSnapshotBuffer buffer;
        Framework::Utils::TransformSnapshot a, b;
        a.position = glm::vec3(1.0f, 0.0f, 0.0f);
        b.position = glm::vec3(2.0f, 0.0f, 0.0f);
        buffer.Push(a, 1000);
        buffer.Push(b, 1000);
        buffer.Push(b, 900);
        Framework::Utils::TransformSnapshot out;
        EQUALS(buffer.Sample(2000, out), true);
        EQUALS(out.position, a.position);
    });

    IT("slerps rotation between samples", {
        Framework::Utils::TransformSnapshotBuffer buffer;
        Framework::Utils::TransformSnapshot a, b;
        a.rotation = glm::angleAxis(0.0f, glm::vec3(0.0f, 0.0f, 1.0f));
        b.rotation = glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.0f, 0.0f, 1.0f));
        buffer.Push(a, 1000);
        buffer.Push(b, 1100);
        Framework::Utils::TransformSnapshot out;
        EQUALS(buffer.Sample(1050, out), true);
        const float angle = glm::angle(out.rotation);
        LESSER(std::fabs(angle - glm::quarter_pi<float>()), 1e-4f);
    });

    IT("adapts the effective delay to interval and jitter within bounds", {
        Framework::Utils::SnapshotBufferConfig config;
        config.adaptiveDelay = true;
        config.minDelayMs    = 50.0f;
        config.maxDelayMs    = 200.0f;
        Framework::Utils::TransformSnapshotBuffer buffer(&config);
        Framework::Utils::TransformSnapshot snap;
        for (int i = 0; i < 10; ++i) {
            buffer.Push(snap, 1000 + i * 100); // steady 100ms interval, no jitter
        }
        GREATEREQ(buffer.EffectiveDelayMs(), config.minDelayMs);
        LESSEREQ(buffer.EffectiveDelayMs(), config.maxDelayMs);

        config.adaptiveDelay = false;
        EQUALS(buffer.EffectiveDelayMs(), config.interpDelayMs);
    });

    IT("keeps a moving body advancing when a late snapshot increases delay", {
        Framework::Utils::TransformSnapshotBuffer buffer;
        Framework::Utils::TransformSnapshot snap, before, after;
        snap.velocity = glm::vec3(1.0f, 0.0f, 0.0f);
        for (MafiaNet::Time time = 1000; time <= 1100; time += 50) {
            snap.position.x = static_cast<float>(time - 1000) / 1000.0f;
            buffer.Push(snap, time);
        }
        const auto previous = buffer.RenderTime(1199);
        buffer.Sample(previous, before);
        snap.position.x = 0.2f;
        buffer.Push(snap, 1200); // One missing update increases the adaptive delay.
        const auto current = buffer.RenderTime(1215);
        // The former now-delay clock goes backwards from 1149 to 1145.
        LESSER(1215.0f - buffer.EffectiveDelayMs(), static_cast<float>(previous));
        GREATEREQ(current - previous, 14U);
        LESSEREQ(current - previous, 18U);
        buffer.Sample(current, after);
        GREATER(after.position.x, before.position.x);
        LESSER(after.position.x - before.position.x, 0.018f);
    });

    IT("bounds catch-up speed and converges without losing fractional milliseconds", {
        Framework::Utils::SnapshotBufferConfig config;
        config.adaptiveDelay = false;
        config.interpDelayMs = 100.0f;
        Framework::Utils::TransformSnapshotBuffer buffer(&config);
        auto previous        = buffer.RenderTime(1000);
        config.interpDelayMs = 50.0f;
        for (MafiaNet::Time now = 1001; now <= 2000; ++now) {
            const auto current = buffer.RenderTime(now);
            GREATEREQ(current, previous);
            LESSEREQ(current - previous, 2U);
            previous = current;
        }
        EQUALS(previous, 1950U);
        EQUALS(buffer.RenderTime(2000), previous); // Sampling twice in a frame cannot advance time.
        EQUALS(buffer.RenderTime(1999), previous);
    });

    IT("resets adaptive timing and the presentation clock when history is cleared", {
        Framework::Utils::TransformSnapshotBuffer buffer;
        Framework::Utils::TransformSnapshot snap;
        buffer.Push(snap, 1000);
        buffer.Push(snap, 1200);
        EQUALS(buffer.EffectiveDelayMs(), 200.0f);
        EQUALS(buffer.RenderTime(1500), 1300U);
        buffer.Clear();
        EQUALS(buffer.EffectiveDelayMs(), 100.0f);
        EQUALS(buffer.RenderTime(1500), 1400U);
        buffer.Clear();
        EQUALS(buffer.RenderTime(10), 0U); // No unsigned clock underflow at startup.
        // Held at zero until the delay has elapsed, then starting on the target rather than ahead of it.
        EQUALS(buffer.RenderTime(100), 0U);
        EQUALS(buffer.RenderTime(110), 10U);
        EQUALS(buffer.RenderTime(120), 20U);
    });

    IT("starts fresh timing history after a teleport", {
        Framework::Utils::TransformSnapshotBuffer buffer;
        Framework::Utils::TransformSnapshot snap, out;
        buffer.Push(snap, 1000);
        buffer.Push(snap, 1200);
        buffer.RenderTime(1300);
        snap.position.x = 1000.0f;
        buffer.Push(snap, 1400);
        EQUALS(buffer.EffectiveDelayMs(), 100.0f);
        EQUALS(buffer.RenderTime(1400), 1300U);
        buffer.Sample(1300, out);
        EQUALS(out.position.x, 1000.0f);
    });
    IT("hermite follows a straight constant-speed line exactly", {
        Framework::Utils::SnapshotBufferConfig config;
        config.hermite = true;
        Framework::Utils::TransformSnapshotBuffer buffer {&config};
        for (int i = 0; i < 5; ++i) {
            Framework::Utils::TransformSnapshot s;
            s.position = glm::vec3(static_cast<float>(i) * 10.0f, 0.0f, 0.0f);
            s.velocity = glm::vec3(100.0f, 0.0f, 0.0f);
            buffer.Push(s, static_cast<MafiaNet::Time>(1000 + i * 100));
        }
        Framework::Utils::TransformSnapshot out;
        EQUALS(buffer.Sample(1150, out), true);
        LESSER(std::abs(out.position.x - 15.0f), 0.001f);
        EQUALS(buffer.Sample(1220, out), true);
        LESSER(std::abs(out.position.x - 22.0f), 0.001f);
        LESSER(glm::length(out.velocity - glm::vec3(100.0f, 0.0f, 0.0f)), 0.01f);
    });

    IT("hermite reports the curve's velocity, not the chord's", {
        // Halfway into the segment before a right-angle turn the curve has left the chord (it dips
        // slightly to -y before rising into the turn), so its slope is not the chord's (100, 0, 0).
        const glm::vec3 points[] {{0, 0, 0}, {10, 0, 0}, {20, 0, 0}, {20, 10, 0}, {20, 20, 0}};
        Framework::Utils::SnapshotBufferConfig config;
        config.hermite = true;
        Framework::Utils::TransformSnapshotBuffer buffer {&config};
        for (int i = 0; i < 5; ++i) {
            Framework::Utils::TransformSnapshot s;
            s.position = points[i];
            s.velocity = glm::vec3(100.0f, 0.0f, 0.0f);
            buffer.Push(s, static_cast<MafiaNet::Time>(1000 + i * 100));
        }
        Framework::Utils::TransformSnapshot out, before, after;
        buffer.Sample(1150, out);
        buffer.Sample(1149, before);
        buffer.Sample(1151, after);
        LESSER(glm::length(out.velocity - glm::vec3(112.5f, -12.5f, 0.0f)), 0.01f);
        // And it is the derivative of the positions it hands out.
        LESSER(glm::length(out.velocity - (after.position - before.position) * 500.0f), 0.1f);
    });

    IT("hermite keeps velocity continuous across a sample on a turn", {
        // A right-angle turn sampled every 100 ms: linear interpolation changes direction at once at the corner
        // sample, hermite does not.
        const glm::vec3 points[] {{0, 0, 0}, {10, 0, 0}, {20, 0, 0}, {20, 10, 0}, {20, 20, 0}};
        const auto velocityAround = [&](bool hermite, MafiaNet::Time at) {
            Framework::Utils::SnapshotBufferConfig config;
            config.hermite = hermite;
            Framework::Utils::TransformSnapshotBuffer buffer {&config};
            for (int i = 0; i < 5; ++i) {
                Framework::Utils::TransformSnapshot s;
                s.position = points[i];
                s.velocity = glm::vec3(100.0f, 0.0f, 0.0f);
                buffer.Push(s, static_cast<MafiaNet::Time>(1000 + i * 100));
            }
            Framework::Utils::TransformSnapshot before, after, at0;
            buffer.Sample(at - 2, before);
            buffer.Sample(at, at0);
            buffer.Sample(at + 2, after);
            const glm::vec3 vin = (at0.position - before.position) / 2.0f, vout = (after.position - at0.position) / 2.0f;
            return glm::length(vout - vin);
        };
        const float linearJump  = velocityAround(false, 1200);
        const float hermiteJump = velocityAround(true, 1200);
        GREATER(linearJump, 0.05f);
        LESSER(hermiteJump, linearJump * 0.25f);
    });

    IT("decaying extrapolation eases to a stop at the cap", {
        Framework::Utils::SnapshotBufferConfig config;
        config.maxExtrapolationMs   = 200.0f;
        config.decayingExtrapolation = true;
        Framework::Utils::TransformSnapshotBuffer buffer {&config};
        Framework::Utils::TransformSnapshot a, b;
        a.position = glm::vec3(0.0f);
        a.velocity = glm::vec3(10.0f, 0.0f, 0.0f);
        b.position = glm::vec3(1.0f, 0.0f, 0.0f);
        b.velocity = glm::vec3(10.0f, 0.0f, 0.0f);
        buffer.Push(a, 1000);
        buffer.Push(b, 1100);
        Framework::Utils::TransformSnapshot out;
        buffer.Sample(1300, out); // at the cap: half the linear distance (0.1 s at full speed)
        LESSER(std::abs(out.position.x - (1.0f + 10.0f * 0.1f)), 0.001f);
        buffer.Sample(1500, out); // past the cap: held there
        LESSER(std::abs(out.position.x - 2.0f), 0.001f);
        buffer.Sample(1200, out); // halfway: 0.2 * (0.5 - 0.125) = 0.075 s of full speed
        LESSER(std::abs(out.position.x - 1.75f), 0.001f);
    });
});
