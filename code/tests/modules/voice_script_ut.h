/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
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

MODULE(voice_script, {
    IT("muffles the player a script names by handle or by network id, and nobody for an id that is no player's", {
        // A server's entities as a client has them: a player's avatar, and a prop they only own.
        ReplicationTest::Loopback net;
        const bool connected            = net.Connect();
        const MafiaNet::PeerGuid player = net.ClientGuid();
        const uint64_t speaker          = static_cast<uint64_t>(player);
        const uint64_t avatar           = net.replication->GetWorld().Create<ReplicationTest::Walker>().Id();
        const uint64_t prop             = net.replication->GetWorld().Create<ReplicationTest::Walker>().Id();
        net.replication->SetOwner(prop, player);
        net.replication->SetViewer(player, avatar);
        const bool streamed = connected && net.rig.PumpUntil([&] {
            const auto body = net.OnClient(avatar);
            return body && body.has<Framework::Networking::Replication::Avatar>() && net.OnClient(prop);
        });

        Framework::Voice::VoiceClient voice;
        Framework::CoreModules::SetReplication(net.Client());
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
        runs("const avatar = " + std::to_string(avatar) + ", prop = " + std::to_string(prop)
             + ";"
               "globalThis.throws = fn => { try { fn(); } catch { return; } throw Error('did not throw: ' + fn); };"
               "globalThis.is = (got, want) => { if (got !== want) throw Error(got + ' != ' + want); };");

        const bool byId        = runs("Voice.setSpeakerOcclusion(avatar, 0.5); is(Voice.getSpeakerOcclusion(avatar), 0.5);");
        const float heldById   = voice.GetSpeakerOcclusion(speaker);
        const bool byHandle    = runs("Voice.setSpeakerOcclusion({ id: avatar }, 0.25); is(Voice.getSpeakerOcclusion({ id: avatar }), 0.25);");
        const float heldByHand = voice.GetSpeakerOcclusion(speaker);
        // An owned prop and somebody who has streamed out are nobody to muffle, and no mistake.
        const bool nobody     = runs("for (const id of [prop, 999999, 0]) { Voice.setSpeakerOcclusion(id, 1); is(Voice.getSpeakerOcclusion(id), 0); }");
        const float untouched = voice.GetSpeakerOcclusion(speaker);
        const bool refused    = runs("for (const player of [undefined, null, 'alice', {}, -1, 1.5, NaN]) throws(() => Voice.setSpeakerOcclusion(player, 1));"
                                     "for (const occlusion of [undefined, '1', NaN, Infinity]) throws(() => Voice.setSpeakerOcclusion(avatar, occlusion));"
                                     "throws(() => Voice.setSpeakerOcclusion({ get id() { throw Error('gone'); } }, 1));"
                                     "throws(() => Voice.getSpeakerOcclusion());"
                                     "is(Voice.getSpeakerOcclusion(avatar), 0.25);");
        const bool clamped    = runs("Voice.setSpeakerOcclusion(avatar, 1e300); is(Voice.getSpeakerOcclusion(avatar), 1); Voice.setSpeakerOcclusion(avatar, -1e300); is(Voice.getSpeakerOcclusion(avatar), 0);");

        // Before asserting: a failed EQUALS returns, and later tests register their own.
        engine.Shutdown();
        Framework::CoreModules::Reset();
        EQUALS(streamed, true);
        EQUALS(started, true);
        EQUALS(byId, true);
        EQUALS(heldById, 0.5f);
        EQUALS(byHandle, true);
        EQUALS(heldByHand, 0.25f);
        EQUALS(nobody, true);
        EQUALS(untouched, 0.25f);
        EQUALS(refused, true);
        EQUALS(clamped, true);
    });
});
