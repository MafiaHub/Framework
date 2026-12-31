/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

// For its loopback of a server and a client.
#include "replication_ut.h"

#include <core_modules.h>
#include <integrations/client/scripting/builtins/voice.h>
#include <scripting/engine_scope.h>
#include <scripting/v8_engine.h>
#include <voice/client/voice_client.h>

#include <string>

MODULE(voice_player_volume, {
    IT("sets a volume from a script by handle or network id", {
        ReplicationTest::Loopback net;
        const bool connected  = net.Connect();
        const uint64_t avatar = net.replication->GetWorld().Create<ReplicationTest::Walker>().Id();
        const uint64_t prop   = net.replication->GetWorld().Create<ReplicationTest::Walker>().Id();

        Framework::Voice::VoiceClient voice;
        const bool attached = voice.Init(net.rig.client.get());
        Framework::CoreModules::SetVoiceClient(&voice);
        Framework::Scripting::V8Engine engine;
        const bool started = engine.Init() == Framework::Scripting::ScriptingError::SCRIPTING_NONE;
        {
            Framework::Scripting::EngineScope scope(&engine);
            const auto context = scope.Context();
            Framework::Integrations::Client::Scripting::Builtins::Voice::Register(scope.Isolate(), context, context->Global(), nullptr);
        }
        const auto runs = [&engine](const std::string &script) {
            return engine.Execute(script);
        };
        runs("globalThis.avatar = " + std::to_string(avatar) + "; globalThis.prop = " + std::to_string(prop)
             + ";"
               "globalThis.throws = fn => { try { fn(); } catch { return; } throw Error('did not throw: ' + fn); };"
               "globalThis.is = (got, want) => { if (got !== want) throw Error(got + ' != ' + want); };");

        // Set before the first Update of this connection, by id alone: it holds after it.
        const bool byId = runs("is(Voice.getPlayerVolume(avatar), 1); Voice.setPlayerVolume(prop, 3); Voice.setPlayerVolume(avatar, 0.5); is(Voice.getPlayerVolume(avatar), 0.5);");
        voice.Update();
        const bool kept     = runs("is(Voice.getPlayerVolume(avatar), 0.5); is(Voice.getPlayerVolume(prop), 3);");
        const bool byHandle = runs("Voice.setPlayerVolume({ id: avatar }, 2.25); is(Voice.getPlayerVolume({ id: avatar }), 2.25); is(Voice.getVolume(), 1);");
        const bool reset    = runs("Voice.setPlayerVolume(avatar, 1); is(Voice.getPlayerVolume(avatar), 1);");
        const bool gain     = runs("is(Voice.isAutomaticGainEnabled(), true); Voice.setAutomaticGain(false); is(Voice.isAutomaticGainEnabled(), false); throws(() => Voice.setAutomaticGain());");

        const bool refused = runs("for (const player of [undefined, null, 'alice', {}, 0, -1, 1.5, NaN]) throws(() => Voice.setPlayerVolume(player, 1));"
                                  "for (const volume of [undefined, '1', NaN, Infinity]) throws(() => Voice.setPlayerVolume(avatar, volume));"
                                  "throws(() => Voice.setPlayerVolume({ get id() { throw Error('gone'); } }, 1));"
                                  "throws(() => Voice.getPlayerVolume());");
        const bool clamped = runs("Voice.setPlayerVolume(avatar, 1e300); is(Voice.getPlayerVolume(avatar), 4); Voice.setPlayerVolume(avatar, -5); is(Voice.getPlayerVolume(avatar), 0);");

        // Before asserting: a failed EQUALS returns, and later tests register their own.
        voice.Shutdown();
        engine.Shutdown();
        Framework::CoreModules::Reset();
        EQUALS(connected && attached && started, true);
        EQUALS(byId, true);
        EQUALS(kept, true);
        EQUALS(byHandle, true);
        EQUALS(reset, true);
        EQUALS(refused, true);
        EQUALS(clamped, true);
        EQUALS(gain, true);
    });
});
