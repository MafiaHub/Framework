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
#include <networking/rpc/voice_settings.h>
#include <scripting/engine_scope.h>
#include <scripting/v8_engine.h>
#include <voice/client/voice_client.h>
#include <voice/server/voice_server.h>

#include <map>
#include <string>
#include <vector>

MODULE(voice_player_volume, {
    IT("sets a volume from a script by handle or network id, and has the server keep that player out of mixes", {
        ReplicationTest::Loopback net;
        Framework::Voice::VoiceServer server;
        const bool relaying = server.Init(net.rig.server.get());
        std::vector<Framework::Networking::RPC::VoicePlayerVolumes> messages;
        net.rig.server->RegisterRPC<Framework::Networking::RPC::VoicePlayerVolumes>(
            [&](const Framework::Networking::RPC::VoicePlayerVolumes &payload, Framework::Networking::Sender sender, Framework::Networking::Replication::World &) {
                messages.push_back(payload);
                server.OnPlayerVolumes(static_cast<uint64_t>(sender.Guid()), payload);
            });
        const bool connected            = net.Connect();
        const MafiaNet::PeerGuid player = net.ClientGuid();
        const uint64_t guid             = static_cast<uint64_t>(player);
        const uint64_t avatar           = net.replication->GetWorld().Create<ReplicationTest::Walker>().Id();
        const uint64_t prop             = net.replication->GetWorld().Create<ReplicationTest::Walker>().Id();
        net.replication->SetViewer(player, avatar);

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
        const auto apart = [&] {
            server.SyncAvatars(*net.replication);
            bool result = false;
            server.WithRouter([&](Framework::Voice::VoiceRouter &router) {
                result = router.IsHeardApart(guid, guid);
            });
            return result;
        };
        const auto reaches = [&](size_t count) {
            return net.rig.PumpUntil([&] {
                voice.Update();
                return messages.size() >= count;
            });
        };
        runs("globalThis.avatar = " + std::to_string(avatar) + "; globalThis.prop = " + std::to_string(prop)
             + ";"
               "globalThis.throws = fn => { try { fn(); } catch { return; } throw Error('did not throw: ' + fn); };"
               "globalThis.is = (got, want) => { if (got !== want) throw Error(got + ' != ' + want); };");

        // Set before the first Update of this connection, by id alone, and while the server has the
        // player without an avatar: it holds once they are back in it.
        net.replication->ClearViewer(player);
        const bool byId      = runs("is(Voice.getPlayerVolume(avatar), 1); Voice.setPlayerVolume(prop, 3); Voice.setPlayerVolume(avatar, 0.5); is(Voice.getPlayerVolume(avatar), 0.5);");
        const bool told      = reaches(1);
        net.replication->SetViewer(player, avatar);
        const bool isApart   = apart();
        const bool kept      = runs("is(Voice.getPlayerVolume(avatar), 0.5);");
        // From one volume to another, the server has nothing to learn.
        const bool byHandle  = runs("Voice.setPlayerVolume({ id: avatar }, 2.25); is(Voice.getPlayerVolume({ id: avatar }), 2.25); is(Voice.getVolume(), 1);");
        for (int i = 0; i < 50; i++) {
            net.rig.PumpUntil([&] {
                voice.Update();
                return true;
            });
        }
        const size_t afterSlide = messages.size();
        const bool reset     = runs("Voice.setPlayerVolume(avatar, 1); is(Voice.getPlayerVolume(avatar), 1);") && reaches(2);
        const bool isTogether = !apart();

        const bool refused = runs("for (const player of [undefined, null, 'alice', {}, 0, -1, 1.5, NaN]) throws(() => Voice.setPlayerVolume(player, 1));"
                                  "for (const volume of [undefined, '1', NaN, Infinity]) throws(() => Voice.setPlayerVolume(avatar, volume));"
                                  "throws(() => Voice.setPlayerVolume({ get id() { throw Error('gone'); } }, 1));"
                                  "throws(() => Voice.getPlayerVolume());");
        const bool clamped = runs("Voice.setPlayerVolume(avatar, 1e300); is(Voice.getPlayerVolume(avatar), 4); Voice.setPlayerVolume(avatar, -5); is(Voice.getPlayerVolume(avatar), 0);");

        // More changes than one message holds, those back at 1 ahead of the others in all of them.
        constexpr uint64_t kPerMessage = Framework::Networking::RPC::VoicePlayerVolumes::kMaxChanges;
        std::map<uint64_t, bool> expected;
        const auto change = [&](uint64_t id, float volume) {
            voice.SetPlayerVolume(id, volume);
            expected[id] = volume != 1.0f;
        };
        for (uint64_t id = 1000; id < 1000 + kPerMessage + 10; id++) {
            change(id, 2.0f);
        }
        const bool first = reaches(messages.size() + 2);
        expected.clear();
        messages.clear();
        for (uint64_t id = 1000; id < 1000 + kPerMessage + 10; id++) {
            change(id, 1.0f);
            change(id + 1000, 2.0f);
        }
        const bool split = first && reaches(3);
        // Nothing more comes after them.
        net.rig.PumpUntil([&] {
            voice.Update();
            return messages.size() > 3;
        }, 100);
        std::vector<size_t> sizes;
        std::map<uint64_t, bool> received;
        size_t changes = 0;
        bool ordered   = true;
        bool adjusting = false;
        for (const auto &message : messages) {
            sizes.push_back(message.changes.size());
            for (const auto &[id, adjusted] : message.changes) {
                changes++;
                received[id] = adjusted;
                ordered      = ordered && (adjusted || !adjusting);
                adjusting    = adjusted;
            }
        }

        // Before asserting: a failed EQUALS returns, and later tests register their own.
        voice.Shutdown();
        server.Shutdown();
        engine.Shutdown();
        Framework::CoreModules::Reset();
        EQUALS(relaying && connected && attached && started, true);
        EQUALS(byId, true);
        EQUALS(told, true);
        EQUALS(isApart, true);
        EQUALS(kept, true);
        EQUALS(byHandle, true);
        EQUALS(afterSlide, 1u);
        EQUALS(reset, true);
        EQUALS(isTogether, true);
        EQUALS(refused, true);
        EQUALS(clamped, true);
        EQUALS(split, true);
        EQUALS(sizes == (std::vector<size_t> {kPerMessage, kPerMessage, 20}), true);
        EQUALS(changes, expected.size());
        EQUALS(received == expected, true);
        EQUALS(ordered, true);
    });
});
