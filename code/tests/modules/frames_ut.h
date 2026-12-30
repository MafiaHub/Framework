/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <integrations/client/frame_stats.h>
#include <integrations/client/scripting/builtins/frames.h>
#include <scripting/engine_scope.h>
#include <scripting/v8_engine.h>

#include <chrono>
#include <cmath>
#include <thread>

MODULE(frames, {
    IT("averages the frames of the window and forgets older ones", {
        Framework::Integrations::Client::FrameStats stats;
        std::chrono::steady_clock::time_point now {std::chrono::hours(1)};
        EQUALS((stats.Read().fps == 0.0 && stats.Read().longestMs == 0.0 && stats.Read().slowFrames == 0), true);
        stats.Sample(now);
        EQUALS(stats.Read().fps == 0.0, true);

        // Exactly 50 ms is not slow; 51 ms is.
        now += std::chrono::milliseconds(50);
        stats.Sample(now);
        EQUALS(stats.Read().slowFrames, 0u);
        now += std::chrono::milliseconds(51);
        stats.Sample(now);
        EQUALS(stats.Read().slowFrames, 1u);
        EQUALS(std::abs(stats.Read().longestMs - 51.0) < 1e-6, true);
        // Frames over time, not the mean of each frame's rate.
        EQUALS(std::abs(stats.Read().fps - 2000.0 / 101.0) < 1e-6, true);

        for (int i = 0; i < 500; ++i) {
            now += std::chrono::milliseconds(10);
            stats.Sample(now);
        }
        EQUALS(stats.Read().slowFrames, 0u);
        EQUALS(std::abs(stats.Read().longestMs - 10.0) < 1e-6, true);
        EQUALS(std::abs(stats.Read().fps - 100.0) < 1e-6, true);
    });

    IT("reports a frame longer than the window and starts over on a reset", {
        Framework::Integrations::Client::FrameStats stats;
        std::chrono::steady_clock::time_point now {std::chrono::hours(1)};
        stats.Sample(now);
        now += std::chrono::seconds(8);
        stats.Sample(now);
        EQUALS(std::abs(stats.Read().longestMs - 8000.0) < 1e-6, true);
        EQUALS(stats.Read().slowFrames, 1u);

        stats.Reset();
        now += std::chrono::seconds(20);
        stats.Sample(now);
        EQUALS((stats.Read().fps == 0.0 && stats.Read().longestMs == 0.0 && stats.Read().slowFrames == 0), true);
    });

    IT("gives scripts the numbers of this session", {
        Framework::Scripting::V8Engine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        // Left from before the session.
        Framework::Integrations::Client::Scripting::Builtins::Frames::Update();
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        Framework::Integrations::Client::Scripting::Builtins::Frames::Update();
        {
            Framework::Scripting::EngineScope scope(&engine);
            const auto context = scope.Context();
            Framework::Integrations::Client::Scripting::Builtins::Frames::Register(scope.Isolate(), context, context->Global());
        }
        EQUALS(engine.Execute("const none = Frames.getStats(); if (none.fps !== 0 || none.longestMs !== 0 || none.slowFrames !== 0) throw Error(JSON.stringify(none));"), true);

        Framework::Integrations::Client::Scripting::Builtins::Frames::Update();
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        Framework::Integrations::Client::Scripting::Builtins::Frames::Update();
        EQUALS(engine.Execute("const one = Frames.getStats(); if (!(one.fps > 0 && one.fps < 17) || !(one.longestMs >= 59) || one.slowFrames !== 1) throw Error(JSON.stringify(one));"), true);

        Framework::Integrations::Client::Scripting::Builtins::Frames::Shutdown();
        EQUALS(engine.Execute("if (Frames.getStats().slowFrames !== 0) throw Error('kept');"), true);
        engine.Shutdown();
    });
});
