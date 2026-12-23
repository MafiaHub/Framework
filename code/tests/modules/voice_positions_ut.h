/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "../replication_test_world.h"
#include "networking/network_client.h"
#include "networking/replication/client_entities.h"
#include "networking/replication/components.h"
#include "networking/replication/replication_manager.h"
#include "voice/server/voice_server.h"

#include <glm/glm.hpp>
#include <mafianet/bit_stream.h>
#include <mafianet/message_identifiers.h>
#include <mafianet/types.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

namespace VoicePositionsTest {
    // A server entity that lives as long as this object, placed and owned as a test asks.
    class Spawned final {
      public:
        Spawned(TestWorld::Server &server, MafiaNet::PeerGuid owner, const glm::vec3 &at): _server(server), id(server.Make()) {
            auto entity = server.world.Write(id);
            entity.Set(Framework::Networking::Replication::Ownership {owner});
            entity.Modify<Framework::Networking::Replication::Transform>([&](Framework::Networking::Replication::Transform &transform) {
                transform.position = at;
            });
        }
        ~Spawned() {
            _server.world.Destroy(id);
        }
        Spawned(const Spawned &)            = delete;
        Spawned &operator=(const Spawned &) = delete;

        void MoveTo(const glm::vec3 &at) {
            auto entity = _server.world.Write(id);
            entity.Modify<Framework::Networking::Replication::Transform>([&](Framework::Networking::Replication::Transform &transform) {
                transform.position = at;
            });
        }
        void SetVirtualWorld(MafiaNet::VirtualWorldId world) {
            _server.manager->SetVirtualWorld(id, world);
        }

      private:
        TestWorld::Server &_server;

      public:
        const uint64_t id;
    };
} // namespace VoicePositionsTest

// Where proximity voice places a speaker. Both peers key a speaker's position on the player's guid,
// and a player can own far more than their avatar: an NPC the server delegated to them, a horse they
// ride, an item they dropped. Taking every owned entity as "the player" let whichever of those was
// visited last move the player's voice there, so the server routed it to whoever stood near that
// entity and clients played it from the wrong place. The fixture is that case: an avatar, then an
// entity the same player owns a long way off, referenced after it so it is visited last.
MODULE(voice_positions, {
    // A server with no network: the voice server reads its viewer map and its entities' components.
    TestWorld::Server server;
    auto *serverManager = server.manager;

    const MafiaNet::PeerGuid alice = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(11));
    const MafiaNet::PeerGuid bob   = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(22));

    const glm::vec3 aliceAt(0.0f, 0.0f, 0.0f);
    const glm::vec3 bobAt(5.0f, 0.0f, 0.0f);
    // Far outside any voice range from either player.
    const glm::vec3 farAway(5000.0f, 0.0f, 0.0f);

    struct Reported {
        MafiaNet::PeerGuid guid;
        glm::vec3 position;
    };
    // Where a server finds its players: in its viewer map.
    const auto serverAvatars = [](Framework::Networking::Replication::ReplicationManager *manager) {
        std::vector<Reported> out;
        for (const auto &[guid, id] : manager->GetViewerIds()) {
            if (const auto avatar = manager->GetWorld().Read(id)) {
                out.push_back({guid, avatar.Get<Framework::Networking::Replication::Transform>()->position});
            }
        }
        return out;
    };
    const auto countFor = [](const std::vector<Reported> &reported, MafiaNet::PeerGuid guid) {
        return static_cast<int>(std::count_if(reported.begin(), reported.end(), [guid](const Reported &r) {
            return r.guid == guid;
        }));
    };

    IT("places a speaker at their avatar on the server, not at an entity they only own", {
        VoicePositionsTest::Spawned aliceAvatar(server, alice, aliceAt);
        VoicePositionsTest::Spawned bobAvatar(server, bob, bobAt);
        VoicePositionsTest::Spawned delegatedNpc(server, alice, farAway);
        serverManager->SetViewer(alice, aliceAvatar.id);
        serverManager->SetViewer(bob, bobAvatar.id);

        // Exactly what Server::VoicePositions does each tick.
        Framework::Voice::VoiceServer voice;
        voice.SyncAvatars(*serverManager);

        std::vector<uint64_t> recipients;
        voice.WithRouter([&](Framework::Voice::VoiceRouter &router) {
            router.ComputeRecipients(static_cast<uint64_t>(alice), recipients);
        });
        const bool bobHearsAlice = std::ranges::contains(recipients, static_cast<uint64_t>(bob));

        const std::vector<Reported> reported = serverAvatars(serverManager);
        const int aliceReports               = countFor(reported, alice);
        const int bobReports                 = countFor(reported, bob);

        serverManager->ClearViewer(alice);
        serverManager->ClearViewer(bob);
        EQUALS(bobHearsAlice, true);
        EQUALS(aliceReports, 1);
        EQUALS(bobReports, 1);
    });

    IT("keeps a speaker from a listener whose avatar is in another virtual world", {
        // A dungeon and the overland map share coordinates, so the two stand side by side.
        VoicePositionsTest::Spawned aliceAvatar(server, alice, aliceAt);
        VoicePositionsTest::Spawned bobAvatar(server, bob, bobAt);
        serverManager->SetViewer(alice, aliceAvatar.id);
        bobAvatar.SetVirtualWorld(42);
        serverManager->SetViewer(bob, bobAvatar.id);

        Framework::Voice::VoiceServer voice;
        const auto hears = [&voice](MafiaNet::PeerGuid talker, MafiaNet::PeerGuid listener) {
            std::vector<uint64_t> recipients;
            voice.WithRouter([&](Framework::Voice::VoiceRouter &router) {
                router.ComputeRecipients(static_cast<uint64_t>(talker), recipients);
            });
            return std::ranges::contains(recipients, static_cast<uint64_t>(listener));
        };

        voice.SyncAvatars(*serverManager);
        const bool bobHearsAlice = hears(alice, bob);
        const bool aliceHearsBob = hears(bob, alice);

        // Walking out of the dungeon puts them back in earshot on the next tick.
        bobAvatar.SetVirtualWorld(MafiaNet::VIRTUAL_WORLD_DEFAULT);
        voice.SyncAvatars(*serverManager);
        const bool bobHearsAliceAgain = hears(alice, bob);

        // Before asserting: a failed EQUALS returns, and stale viewers would break later tests.
        serverManager->ClearViewer(alice);
        serverManager->ClearViewer(bob);
        EQUALS(bobHearsAlice, false);
        EQUALS(aliceHearsBob, false);
        EQUALS(bobHearsAliceAgain, true);
    });

    IT("stops routing a player whose avatar is gone, in both directions", {
        // A mod moving a player to another map can tear the avatar down before making the next
        // one. In between they stand nowhere, so they must not be heard where they last stood.
        VoicePositionsTest::Spawned aliceAvatar(server, alice, aliceAt);
        VoicePositionsTest::Spawned bobAvatar(server, bob, bobAt);
        serverManager->SetViewer(alice, aliceAvatar.id);
        serverManager->SetViewer(bob, bobAvatar.id);

        Framework::Voice::VoiceServer voice;
        const auto hears = [&voice](MafiaNet::PeerGuid talker, MafiaNet::PeerGuid listener) {
            std::vector<uint64_t> recipients;
            voice.WithRouter([&](Framework::Voice::VoiceRouter &router) {
                router.ComputeRecipients(static_cast<uint64_t>(talker), recipients);
            });
            return std::ranges::contains(recipients, static_cast<uint64_t>(listener));
        };

        voice.SyncAvatars(*serverManager);
        const bool bobHeardWithAvatar = hears(alice, bob);

        serverManager->ClearViewer(bob);
        voice.SyncAvatars(*serverManager);
        const bool bobHearsAlice = hears(alice, bob);
        const bool aliceHearsBob = hears(bob, alice);

        serverManager->ClearViewer(alice);
        EQUALS(bobHeardWithAvatar, true);
        EQUALS(bobHearsAlice, false);
        EQUALS(aliceHearsBob, false);
    });

    IT("gives the server no position for a player who owns entities but has no avatar", {
        VoicePositionsTest::Spawned ownedProp(server, alice, farAway);
        const int aliceReports = countFor(serverAvatars(serverManager), alice);
        EQUALS(aliceReports, 0);
    });

    IT("places a speaker at their avatar on a client, not at an entity they only own, and follows a respawn", {
        Framework::Networking::NetworkClient clientPeer("127.0.0.1");
        Framework::Networking::Replication::ReplicationManager *client = clientPeer.GetReplicationManager();
        client->Init(clientPeer.GetPeer(), false);
        flecs::world &world = client->Flecs();

        // The client's copies as replication spawns them: the avatar carries Avatar, the NPC she
        // owns only Ownership.
        const flecs::entity avatar = world.entity();
        avatar.set<Framework::Networking::Replication::EntityType>({1}).set<Framework::Networking::Replication::Ownership>({alice}).set<Framework::Networking::Replication::Avatar>({alice}).set<Framework::Networking::Replication::Transform>({aliceAt});
        const flecs::entity npc = world.entity();
        npc.set<Framework::Networking::Replication::EntityType>({1}).set<Framework::Networking::Replication::Ownership>({alice}).set<Framework::Networking::Replication::Transform>({farAway});

        const auto clientAvatars = [&] {
            std::vector<Reported> out;
            Framework::Networking::Replication::ClientEntities(*client).ForEachAvatar([&out](MafiaNet::PeerGuid guid, flecs::entity entity) {
                out.push_back({guid, entity.try_get<Framework::Networking::Replication::Transform>()->position});
            });
            return out;
        };
        const std::vector<Reported> reported = clientAvatars();
        const int aliceReports               = countFor(reported, alice);
        const bool atAvatar                  = reported.size() == 1 && reported[0].position == aliceAt;

        // A respawn: the server moved Avatar to another body, and the old one lost it.
        const flecs::entity replacement = world.entity();
        replacement.set<Framework::Networking::Replication::EntityType>({1}).set<Framework::Networking::Replication::Ownership>({alice}).set<Framework::Networking::Replication::Avatar>({alice}).set<Framework::Networking::Replication::Transform>({bobAt});
        avatar.remove<Framework::Networking::Replication::Avatar>();
        const std::vector<Reported> afterRespawn = clientAvatars();
        const bool atReplacement                 = afterRespawn.size() == 1 && afterRespawn[0].position == bobAt;

        EQUALS(aliceReports, 1);
        EQUALS(atAvatar, true);
        EQUALS(atReplacement, true);
    });

    // A relay frame as a client's RakVoice writes it: the header, then one byte of payload.
    const auto relayFrame = [](MafiaNet::PeerGuid origin) {
        std::vector<unsigned char> data(MafiaNet::RAKVOICE_RELAY_HEADER_SIZE + 1, 0);
        data[0]                                       = ID_RAKVOICE_RELAY_DATA;
        data[MafiaNet::RAKVOICE_RELAY_OFFSET_VERSION] = MafiaNet::RAKVOICE_RELAY_FORMAT_VERSION;
        const uint64_t raw                            = static_cast<uint64_t>(origin);
        std::memcpy(data.data() + MafiaNet::RAKVOICE_RELAY_OFFSET_ORIGIN, &raw, sizeof(raw));
        return data;
    };
    // What RakVoice hands the relay on the network thread.
    const auto relay = [&relayFrame](Framework::Voice::VoiceServer &voice, MafiaNet::PeerGuid origin, MafiaNet::PeerGuid sender) {
        std::vector<unsigned char> data = relayFrame(origin);
        MafiaNet::Packet packet {};
        packet.data   = data.data();
        packet.length = static_cast<unsigned int>(data.size());
        packet.guid   = MafiaNet::ToGuid(sender);
        voice.OnVoiceFrame(&packet);
    };
    const auto relayedTo = [](const Framework::Voice::VoiceServer &voice, MafiaNet::PeerGuid talker, MafiaNet::PeerGuid listener) {
        const std::vector<MafiaNet::RakNetGUID> recipients = voice.GetRelayRecipients(static_cast<uint64_t>(talker));
        return std::any_of(recipients.begin(), recipients.end(), [listener](const MafiaNet::RakNetGUID &guid) {
            return MafiaNet::ToPeerGuid(guid) == listener;
        });
    };
    const auto placeBoth = [&](VoicePositionsTest::Spawned &aliceAvatar, VoicePositionsTest::Spawned &bobAvatar) {
        serverManager->SetViewer(alice, aliceAvatar.id);
        serverManager->SetViewer(bob, bobAvatar.id);
    };

    IT("relays a talker from the tick after their first frame, and reports them talking", {
        VoicePositionsTest::Spawned aliceAvatar(server, alice, aliceAt);
        VoicePositionsTest::Spawned bobAvatar(server, bob, bobAt);
        placeBoth(aliceAvatar, bobAvatar);

        Framework::Voice::VoiceServer voice;
        voice.SyncAvatars(*serverManager);
        voice.Update();

        relay(voice, alice, alice);
        const bool relayedBeforeTick = relayedTo(voice, alice, bob);
        const bool talkingBeforeTick = voice.IsPlayerTalking(static_cast<uint64_t>(alice));

        voice.Update();
        const bool relayedAfterTick = relayedTo(voice, alice, bob);
        const bool talkingAfterTick = voice.IsPlayerTalking(static_cast<uint64_t>(alice));
        std::vector<Framework::Voice::TalkingChange> changes;
        voice.DrainTalkingChanges(changes);

        serverManager->ClearViewer(alice);
        serverManager->ClearViewer(bob);
        EQUALS(relayedBeforeTick, false);
        EQUALS(talkingBeforeTick, false);
        EQUALS(relayedAfterTick, true);
        EQUALS(talkingAfterTick, true);
        EQUALS(changes.size(), static_cast<size_t>(1));
        EQUALS(changes[0].guid, static_cast<uint64_t>(alice));
        EQUALS(changes[0].talking, true);
    });

    IT("drops a listener from the relay table the tick their world or avatar changes", {
        VoicePositionsTest::Spawned aliceAvatar(server, alice, aliceAt);
        VoicePositionsTest::Spawned bobAvatar(server, bob, bobAt);
        placeBoth(aliceAvatar, bobAvatar);

        Framework::Voice::VoiceServer voice;
        voice.SyncAvatars(*serverManager);
        relay(voice, alice, alice);
        voice.Update();
        const bool relayedTogether = relayedTo(voice, alice, bob);

        bobAvatar.SetVirtualWorld(42);
        voice.SyncAvatars(*serverManager);
        voice.Update();
        const bool relayedAcrossWorlds = relayedTo(voice, alice, bob);

        bobAvatar.SetVirtualWorld(MafiaNet::VIRTUAL_WORLD_DEFAULT);
        voice.SyncAvatars(*serverManager);
        voice.Update();
        const bool relayedOnReturn = relayedTo(voice, alice, bob);

        serverManager->ClearViewer(bob);
        voice.SyncAvatars(*serverManager);
        voice.Update();
        const bool relayedWithoutAvatar = relayedTo(voice, alice, bob);

        serverManager->ClearViewer(alice);
        EQUALS(relayedTogether, true);
        EQUALS(relayedAcrossWorlds, false);
        EQUALS(relayedOnReturn, true);
        EQUALS(relayedWithoutAvatar, false);
    });

    IT("drops a listener who walks out of range once the refresh interval has passed", {
        VoicePositionsTest::Spawned aliceAvatar(server, alice, aliceAt);
        VoicePositionsTest::Spawned bobAvatar(server, bob, bobAt);
        placeBoth(aliceAvatar, bobAvatar);

        Framework::Voice::VoiceServer voice;
        voice.SyncAvatars(*serverManager);
        relay(voice, alice, alice);
        voice.Update();

        bobAvatar.MoveTo(farAway);
        voice.SyncAvatars(*serverManager);
        voice.Update();
        const bool relayedWithinInterval = relayedTo(voice, alice, bob);

        std::this_thread::sleep_for(std::chrono::milliseconds(Framework::Voice::kRecipientRefreshMs + 20));
        voice.Update();
        const bool relayedAfterInterval = relayedTo(voice, alice, bob);

        serverManager->ClearViewer(alice);
        serverManager->ClearViewer(bob);
        EQUALS(relayedWithinInterval, true);
        EQUALS(relayedAfterInterval, false);
    });

    IT("takes preferences and tier requests from another thread while the tick runs", {
        VoicePositionsTest::Spawned aliceAvatar(server, alice, aliceAt);
        VoicePositionsTest::Spawned bobAvatar(server, bob, bobAt);
        placeBoth(aliceAvatar, bobAvatar);

        Framework::Voice::VoiceServer voice;
        std::atomic<bool> stop {false};
        // What a thread handling packets does with the two voice RPCs and a connection closing.
        std::thread packets([&] {
            for (int i = 0; !stop; ++i) {
                voice.OnPlayerPreference(static_cast<uint64_t>(bob), (i & 1) == 0);
                voice.OnTierRequest(static_cast<uint64_t>(alice), static_cast<uint8_t>(i % 2));
                voice.SetPlayerRange(static_cast<uint64_t>(alice), 10.0f + static_cast<float>(i % 5));
                voice.OnPlayerDisconnect(static_cast<uint64_t>(MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(900 + i % 3))));
            }
        });
        std::vector<Framework::Voice::TierChange> tiers;
        // Every tier change the ticks are told of: who it names, and the last one.
        // Before any change the router holds Normal, so that is what the last reported change starts as.
        bool strayChange  = false;
        int changes       = 0;
        uint32_t lastTier = static_cast<uint32_t>(Framework::Voice::VoiceTier::Normal);
        const auto note = [&] {
            for (const Framework::Voice::TierChange &change : tiers) {
                strayChange = strayChange || change.guid != static_cast<uint64_t>(alice) || static_cast<uint32_t>(change.tier) > 1;
                lastTier    = static_cast<uint32_t>(change.tier);
                ++changes;
            }
        };
        // 300 ticks counted from the first change, the sign the packet thread is running: one that
        // started late would otherwise find stop already set and never race the tick at all. With no
        // change within 10 s the loop gives up, so the assertion below reports it instead of hanging.
        const auto firstChangeBy = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        for (int racedTicks = 0; racedTicks < 300 && (changes > 0 || std::chrono::steady_clock::now() < firstChangeBy); racedTicks += changes > 0 ? 1 : 0) {
            voice.SyncAvatars(*serverManager);
            relay(voice, alice, alice);
            voice.Update();
            voice.DrainTierChanges(tiers);
            note();
            (void)voice.IsPlayerTalking(static_cast<uint64_t>(alice));
            (void)voice.WithRouter([&](Framework::Voice::VoiceRouter &router) {
                return router.GetPlayerTier(static_cast<uint64_t>(alice));
            });
        }
        stop = true;
        packets.join();

        // Settled by one thread, the rule reads back what was last asked of it.
        voice.OnPlayerPreference(static_cast<uint64_t>(bob), false);
        const bool bobDisabled = voice.WithRouter([&](Framework::Voice::VoiceRouter &router) {
            return router.IsPlayerVoiceDisabled(static_cast<uint64_t>(bob));
        });
        const bool aliceTalking = voice.IsPlayerTalking(static_cast<uint64_t>(alice));

        // And the tier the router ends on is the one the last change it reported said: requests are paced,
        // so which of the two she asked for it is depends on timing, but the two always agree. Every change
        // named the player who asked and a tier she asked for.
        voice.Update();
        voice.DrainTierChanges(tiers);
        note();
        const auto aliceTier = voice.WithRouter([&](Framework::Voice::VoiceRouter &router) {
            return router.GetPlayerTier(static_cast<uint64_t>(alice));
        });

        serverManager->ClearViewer(alice);
        serverManager->ClearViewer(bob);
        EQUALS(bobDisabled, true);
        EQUALS(aliceTalking, true);
        EQUALS(static_cast<uint32_t>(aliceTier), lastTier);
        GREATER(changes, 0);
        EQUALS(strayChange, false);
    });

    IT("forgets a frame still waiting for the tick when its talker disconnects", {
        VoicePositionsTest::Spawned aliceAvatar(server, alice, aliceAt);
        VoicePositionsTest::Spawned bobAvatar(server, bob, bobAt);
        placeBoth(aliceAvatar, bobAvatar);

        Framework::Voice::VoiceServer voice;
        voice.SyncAvatars(*serverManager);
        relay(voice, alice, alice);
        voice.OnPlayerDisconnect(static_cast<uint64_t>(alice));
        voice.Update();

        const bool talking = voice.IsPlayerTalking(static_cast<uint64_t>(alice));
        const bool relayed = relayedTo(voice, alice, bob);
        std::vector<Framework::Voice::TalkingChange> changes;
        voice.DrainTalkingChanges(changes);

        serverManager->ClearViewer(alice);
        serverManager->ClearViewer(bob);
        EQUALS(talking, false);
        EQUALS(relayed, false);
        EQUALS(changes.empty(), true);
    });

    IT("ignores a frame whose origin is not its sender", {
        VoicePositionsTest::Spawned aliceAvatar(server, alice, aliceAt);
        VoicePositionsTest::Spawned bobAvatar(server, bob, bobAt);
        placeBoth(aliceAvatar, bobAvatar);

        Framework::Voice::VoiceServer voice;
        voice.SyncAvatars(*serverManager);
        relay(voice, alice, bob);
        voice.Update();

        const bool aliceTalking = voice.IsPlayerTalking(static_cast<uint64_t>(alice));
        const bool bobTalking   = voice.IsPlayerTalking(static_cast<uint64_t>(bob));
        const bool relayed      = relayedTo(voice, alice, bob);

        serverManager->ClearViewer(alice);
        serverManager->ClearViewer(bob);
        EQUALS(aliceTalking, false);
        EQUALS(bobTalking, false);
        EQUALS(relayed, false);
    });

    // The rebuilds below are told from the periodic one by when they happen, so a run the machine
    // stalled past the refresh interval proves nothing and is taken again.
    const auto withinRefresh = [](std::chrono::steady_clock::time_point since) {
        return (std::chrono::steady_clock::now() - since) < std::chrono::milliseconds(Framework::Voice::kRecipientRefreshMs);
    };
    constexpr int kTimedAttempts = 5;

    IT("gives a full listener a nearer talker soon after they start again, not a refresh later", {
        // Placed straight on the router: no avatar pass runs here to unplace them.
        const MafiaNet::PeerGuid listener   = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(901));
        const MafiaNet::PeerGuid farTalker  = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(902));
        const MafiaNet::PeerGuid nearTalker = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(903));

        bool timed           = false;
        bool farTakesTheSlot = false;
        bool nearTakesItBack = false;
        for (int attempt = 0; attempt < kTimedAttempts && !timed; attempt++) {
            Framework::Voice::VoiceServer voice;
            voice.SetMaxTalkersPerListener(1);
            voice.WithRouter([&](Framework::Voice::VoiceRouter &router) {
                router.SetPlayerPosition(static_cast<uint64_t>(listener), glm::vec3(0, 0, 0));
                router.SetPlayerPosition(static_cast<uint64_t>(farTalker), glm::vec3(4, 0, 0));
                router.SetPlayerPosition(static_cast<uint64_t>(nearTalker), glm::vec3(1, 0, 0));
            });

            // The near talker has spoken before and gone quiet; the far one takes the slot.
            relay(voice, nearTalker, nearTalker);
            voice.Update();
            std::this_thread::sleep_for(std::chrono::milliseconds(Framework::Voice::kTalkingTimeoutMs + 20));
            voice.Update();
            const auto built = std::chrono::steady_clock::now();
            relay(voice, farTalker, farTalker);
            voice.Update();
            farTakesTheSlot = relayedTo(voice, farTalker, listener) && !relayedTo(voice, nearTalker, listener);

            std::this_thread::sleep_for(std::chrono::milliseconds(Framework::Voice::kRecipientTalkStartRefreshMs + 10));
            relay(voice, nearTalker, nearTalker);
            voice.Update();
            nearTakesItBack = relayedTo(voice, nearTalker, listener) && !relayedTo(voice, farTalker, listener);
            timed           = withinRefresh(built);
        }

        EQUALS(timed, true);
        EQUALS(farTakesTheSlot, true);
        EQUALS(nearTakesItBack, true);
    });

    IT("relays a whole class to a listener, the lecturer included, with no setting touched", {
        const MafiaNet::PeerGuid listener = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(940));
        const MafiaNet::PeerGuid lecturer = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(941));

        Framework::Voice::VoiceServer voice;
        voice.WithRouter([&](Framework::Voice::VoiceRouter &router) {
            router.SetPlayerPosition(static_cast<uint64_t>(listener), glm::vec3(0, 0, 0));
            router.SetPlayerPosition(static_cast<uint64_t>(lecturer), glm::vec3(6, 0, 0));
            for (uint64_t classmate = 0; classmate < 29; classmate++) {
                router.SetPlayerPosition(static_cast<uint64_t>(MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(950 + classmate))), glm::vec3(1.0f + 0.1f * static_cast<float>(classmate), 1, 0));
            }
        });

        // Everyone has their microphone open at once.
        relay(voice, lecturer, lecturer);
        for (uint64_t classmate = 0; classmate < 29; classmate++) {
            const MafiaNet::PeerGuid guid = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(950 + classmate));
            relay(voice, guid, guid);
        }
        voice.Update();

        int reaching = relayedTo(voice, lecturer, listener) ? 1 : 0;
        for (uint64_t classmate = 0; classmate < 29; classmate++) {
            reaching += relayedTo(voice, MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(950 + classmate)), listener) ? 1 : 0;
        }

        EQUALS(voice.GetMaxTalkersPerListener(), 0u);
        EQUALS(relayedTo(voice, lecturer, listener), true);
        EQUALS(reaching, 30);
    });

    IT("keeps relaying a talker through a pause between words to a listener with nearer silent speakers", {
        const MafiaNet::PeerGuid listener = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(921));
        const MafiaNet::PeerGuid lecturer = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(922));
        const MafiaNet::PeerGuid neighbor = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(923));

        Framework::Voice::VoiceServer voice;
        voice.SetMaxTalkersPerListener(1);
        voice.WithRouter([&](Framework::Voice::VoiceRouter &router) {
            router.SetPlayerPosition(static_cast<uint64_t>(listener), glm::vec3(0, 0, 0));
            router.SetPlayerPosition(static_cast<uint64_t>(lecturer), glm::vec3(4, 0, 0));
            router.SetPlayerPosition(static_cast<uint64_t>(neighbor), glm::vec3(1, 0, 0));
        });

        // The neighbor said something a while ago; the lecturer is the one talking.
        relay(voice, neighbor, neighbor);
        voice.Update();
        std::this_thread::sleep_for(std::chrono::milliseconds(Framework::Voice::kRelaySlotHoldMs + 50));
        voice.Update();
        relay(voice, lecturer, lecturer);
        voice.Update();
        const bool heardWhileTalking = relayedTo(voice, lecturer, listener);

        // A breath: past the talking timeout, with a table rebuild inside it.
        std::this_thread::sleep_for(std::chrono::milliseconds(Framework::Voice::kTalkingTimeoutMs + Framework::Voice::kRecipientRefreshMs + 50));
        voice.Update();
        const bool talkingInPause = voice.IsPlayerTalking(static_cast<uint64_t>(lecturer));
        const bool heardInPause   = relayedTo(voice, lecturer, listener);

        // Silent for good, the slot goes back to whoever is nearest.
        std::this_thread::sleep_for(std::chrono::milliseconds(Framework::Voice::kRelaySlotHoldMs + Framework::Voice::kRecipientRefreshMs + 50));
        voice.Update();
        const bool heldForever = relayedTo(voice, lecturer, listener);

        EQUALS(heardWhileTalking, true);
        EQUALS(talkingInPause, false);
        EQUALS(heardInPause, true);
        EQUALS(heldForever, false);
    });

    IT("leaves the table to the refresh when a talker starts and no listener is over the cap", {
        const MafiaNet::PeerGuid listener = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(911));
        const MafiaNet::PeerGuid talker   = MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(912));

        bool timed      = false;
        bool heardFirst = false;
        bool notRebuilt = false;
        for (int attempt = 0; attempt < kTimedAttempts && !timed; attempt++) {
            Framework::Voice::VoiceServer voice;
            voice.WithRouter([&](Framework::Voice::VoiceRouter &router) {
                router.SetPlayerPosition(static_cast<uint64_t>(listener), glm::vec3(0, 0, 0));
                router.SetPlayerPosition(static_cast<uint64_t>(talker), glm::vec3(1, 0, 0));
            });

            // The talker has spoken before and gone quiet.
            relay(voice, talker, talker);
            voice.Update();
            std::this_thread::sleep_for(std::chrono::milliseconds(Framework::Voice::kTalkingTimeoutMs + 20));
            voice.Update();

            // A rule change rebuilds the table now, which starts the clock.
            const auto built = std::chrono::steady_clock::now();
            voice.SetMaxTalkersPerListener(8);
            voice.Update();
            heardFirst = relayedTo(voice, talker, listener);

            // The listener walks out of earshot, which only a rebuild notices. The talker starting
            // again is no reason for one: with room for everybody, they already reach who they can.
            voice.WithRouter([&](Framework::Voice::VoiceRouter &router) {
                router.SetPlayerPosition(static_cast<uint64_t>(listener), glm::vec3(5000, 0, 0));
            });
            std::this_thread::sleep_for(std::chrono::milliseconds(Framework::Voice::kRecipientTalkStartRefreshMs + 10));
            relay(voice, talker, talker);
            voice.Update();
            notRebuilt = relayedTo(voice, talker, listener);
            timed      = withinRefresh(built);
        }

        EQUALS(timed, true);
        EQUALS(heardFirst, true);
        EQUALS(notRebuilt, true);
    });
});
