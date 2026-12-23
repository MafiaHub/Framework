/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "voice/server/voice_router.h"

#include <algorithm>
#include <cmath>

namespace {
    bool RouterContains(const std::vector<uint64_t> &v, uint64_t id) {
        return std::ranges::contains(v, id);
    }

    bool NearlyEqualRange(float a, float b) {
        return std::fabs(a - b) < 0.01f;
    }

    // Who hears `speaker` in a relay table; nobody when the table has no entry for them.
    std::vector<uint64_t> HeardBy(const Framework::Voice::VoiceRouter::RelayTable &table, uint64_t speaker) {
        const auto it = table.find(speaker);
        return it == table.end() ? std::vector<uint64_t> {} : it->second;
    }

    bool Hears(const Framework::Voice::VoiceRouter::RelayTable &table, uint64_t listener, uint64_t speaker) {
        return RouterContains(HeardBy(table, speaker), listener);
    }

    // How many speakers reach `listener` in a relay table.
    size_t TalkersReaching(const Framework::Voice::VoiceRouter::RelayTable &table, uint64_t listener) {
        size_t count = 0;
        for (const auto &[speaker, listeners] : table) {
            count += RouterContains(listeners, listener) ? 1 : 0;
        }
        return count;
    }
} // namespace

MODULE(voice_router, {
    IT("delivers to a player inside the proximity range", {
        Framework::Voice::VoiceRouter router;
        router.SetPlayerPosition(1, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(10, 0, 0));

        std::vector<uint64_t> out;
        router.ComputeRecipients(1, out);

        EQUALS(out.size(), static_cast<size_t>(1));
        EQUALS(out[0], static_cast<uint64_t>(2));
    });

    IT("excludes a player outside the proximity range", {
        Framework::Voice::VoiceRouter router;
        router.SetPlayerPosition(1, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(500, 0, 0));

        std::vector<uint64_t> out;
        router.ComputeRecipients(1, out);

        EQUALS(out.size(), static_cast<size_t>(0));
    });

    IT("never delivers a talker's own voice back to them", {
        Framework::Voice::VoiceRouter router;
        router.SetPlayerPosition(1, glm::vec3(0, 0, 0));
        // A second player in range is what makes this test able to fail: with only the
        // talker registered, an empty result would also be produced by "nobody is here".
        router.SetPlayerPosition(2, glm::vec3(1, 0, 0));

        std::vector<uint64_t> out;
        router.ComputeRecipients(1, out);

        EQUALS(out.size(), static_cast<size_t>(1));
        EQUALS(RouterContains(out, 2), true);
        EQUALS(RouterContains(out, 1), false);
    });

    IT("returns every listener in range with no server-side cap", {
        Framework::Voice::VoiceRouter router;
        router.SetPlayerPosition(1, glm::vec3(0, 0, 0));

        // Comfortably more than any mixer ever had slots for: nothing bounds what the router
        // returns.
        constexpr uint64_t kListeners = 20;
        for (uint64_t i = 2; i < 2 + kListeners; i++) {
            router.SetPlayerPosition(i, glm::vec3(static_cast<float>(i % 5), 0, 0));
        }

        std::vector<uint64_t> out;
        router.ComputeRecipients(1, out);

        EQUALS(out.size(), static_cast<size_t>(kListeners));
    });

    IT("honours a per-talker range override", {
        Framework::Voice::VoiceRouter router;
        router.SetPlayerPosition(1, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(60, 0, 0));
        router.SetPlayerRange(1, 100.0f);

        std::vector<uint64_t> out;
        router.ComputeRecipients(1, out);

        EQUALS(out.size(), static_cast<size_t>(1));
    });

    IT("drops every recipient when the talker is server-muted", {
        Framework::Voice::VoiceRouter router;
        router.SetPlayerPosition(1, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(5, 0, 0));
        router.SetPlayerMuted(1, true);

        std::vector<uint64_t> out;
        router.ComputeRecipients(1, out);

        EQUALS(out.size(), static_cast<size_t>(0));
    });

    IT("skips a listener who locally muted the talker", {
        Framework::Voice::VoiceRouter router;
        router.SetPlayerPosition(1, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(5, 0, 0));
        router.SetPlayerPosition(3, glm::vec3(5, 0, 0));
        router.SetLocalMute(2, 1, true);

        std::vector<uint64_t> out;
        router.ComputeRecipients(1, out);

        EQUALS(out.size(), static_cast<size_t>(1));
        EQUALS(RouterContains(out, 3), true);
    });

    IT("skips a deaf listener", {
        Framework::Voice::VoiceRouter router;
        router.SetPlayerPosition(1, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(5, 0, 0));
        router.SetPlayerDeaf(2, true);

        std::vector<uint64_t> out;
        router.ComputeRecipients(1, out);

        EQUALS(out.size(), static_cast<size_t>(0));
    });

    IT("forgets a removed player", {
        Framework::Voice::VoiceRouter router;
        router.SetPlayerPosition(1, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(5, 0, 0));
        router.RemovePlayer(2);

        std::vector<uint64_t> out;
        router.ComputeRecipients(1, out);

        EQUALS(out.size(), static_cast<size_t>(0));
    });

    IT("returns nothing for an unknown talker", {
        Framework::Voice::VoiceRouter router;
        router.SetPlayerPosition(2, glm::vec3(5, 0, 0));

        std::vector<uint64_t> out;
        router.ComputeRecipients(99, out);

        EQUALS(out.size(), static_cast<size_t>(0));
    });

    IT("applies a configured default range to talkers with no override", {
        Framework::Voice::VoiceRouter router;
        router.SetPlayerPosition(1, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(60, 0, 0));

        std::vector<uint64_t> out;
        router.ComputeRecipients(1, out);
        EQUALS(out.size(), static_cast<size_t>(0));

        router.SetDefaultRange(100.0f);
        router.ComputeRecipients(1, out);
        EQUALS(out.size(), static_cast<size_t>(1));
    });

    IT("restores the built-in default range for a non-positive value", {
        Framework::Voice::VoiceRouter router;
        router.SetDefaultRange(100.0f);
        router.SetDefaultRange(0.0f);

        EQUALS(NearlyEqualRange(router.GetDefaultRange(), Framework::Voice::kDefaultProximityRange), true);
    });

    IT("keeps a per-talker override winning over the default range", {
        Framework::Voice::VoiceRouter router;
        router.SetDefaultRange(100.0f);
        router.SetPlayerRange(1, 10.0f);
        router.SetPlayerPosition(1, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(50, 0, 0));

        std::vector<uint64_t> out;
        router.ComputeRecipients(1, out);

        EQUALS(out.size(), static_cast<size_t>(0));
        EQUALS(NearlyEqualRange(router.GetEffectivePlayerRange(1), 10.0f), true);
        EQUALS(NearlyEqualRange(router.GetEffectivePlayerRange(2), 100.0f), true);
    });

    IT("silences a player who turned voice chat off, in both directions", {
        Framework::Voice::VoiceRouter router;
        router.SetPlayerPosition(1, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(5, 0, 0));
        router.SetPlayerVoiceDisabled(2, true);

        std::vector<uint64_t> out;
        router.ComputeRecipients(1, out);
        EQUALS(out.size(), static_cast<size_t>(0));

        router.ComputeRecipients(2, out);
        EQUALS(out.size(), static_cast<size_t>(0));
    });

    IT("keeps the player's own setting apart from an administrative mute", {
        Framework::Voice::VoiceRouter router;
        router.SetPlayerMuted(1, true);
        router.SetPlayerVoiceDisabled(1, false);

        EQUALS(router.IsPlayerMuted(1), true);
        EQUALS(router.IsPlayerVoiceDisabled(1), false);
    });

    IT("carries a whisper and a shout over their own tier ranges", {
        Framework::Voice::VoiceRouter router;
        router.SetPlayerPosition(1, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(10, 0, 0));
        router.SetPlayerPosition(3, glm::vec3(20, 0, 0));

        std::vector<uint64_t> out;
        router.SetPlayerTier(1, Framework::Voice::VoiceTier::Whisper);
        router.ComputeRecipients(1, out);
        EQUALS(out.size(), static_cast<size_t>(0));

        router.SetPlayerTier(1, Framework::Voice::VoiceTier::Normal);
        router.ComputeRecipients(1, out);
        EQUALS(out.size(), static_cast<size_t>(1));

        router.SetPlayerTier(1, Framework::Voice::VoiceTier::Shout);
        router.ComputeRecipients(1, out);
        EQUALS(out.size(), static_cast<size_t>(2));
        EQUALS(NearlyEqualRange(router.GetEffectivePlayerRange(1), Framework::Voice::kDefaultShoutRange), true);
    });

    IT("keeps a per-talker override winning over the chosen tier", {
        Framework::Voice::VoiceRouter router;
        router.SetPlayerTier(1, Framework::Voice::VoiceTier::Shout);
        router.SetPlayerRange(1, 5.0f);

        EQUALS(NearlyEqualRange(router.GetEffectivePlayerRange(1), 5.0f), true);

        router.SetPlayerRange(1, 0.0f);
        EQUALS(NearlyEqualRange(router.GetEffectivePlayerRange(1), Framework::Voice::kDefaultShoutRange), true);
    });

    IT("lets Normal follow the default range, and needs no replay for it", {
        Framework::Voice::VoiceRouter router;
        router.SetDefaultRange(40.0f);
        router.SetPlayerTier(1, Framework::Voice::VoiceTier::Normal);

        EQUALS(NearlyEqualRange(router.GetEffectivePlayerRange(1), 40.0f), true);
        EQUALS(router.GetPlayersWithRangeRules().empty(), true);
    });

    IT("gives Normal a radius of its own when a server sets one", {
        Framework::Voice::VoiceRouter router;
        router.SetTierRange(Framework::Voice::VoiceTier::Normal, 30.0f);
        router.SetPlayerPosition(1, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(28, 0, 0));

        std::vector<uint64_t> out;
        router.ComputeRecipients(1, out);
        EQUALS(out.size(), static_cast<size_t>(1));
        EQUALS(NearlyEqualRange(router.GetTierRanges()[static_cast<size_t>(Framework::Voice::VoiceTier::Normal)], 30.0f), true);
    });

    IT("folds a tier given no range of its own back onto the default range", {
        Framework::Voice::VoiceRouter router;
        router.SetTierRange(Framework::Voice::VoiceTier::Shout, 0.0f);
        router.SetPlayerTier(1, Framework::Voice::VoiceTier::Shout);

        EQUALS(NearlyEqualRange(router.GetTierRanges()[static_cast<size_t>(Framework::Voice::VoiceTier::Shout)], 0.0f), true);
        EQUALS(NearlyEqualRange(router.GetEffectivePlayerRange(1), Framework::Voice::kDefaultProximityRange), true);
        EQUALS(router.GetPlayersWithRangeRules().size(), static_cast<size_t>(1));
    });

    IT("ignores an out-of-range tier", {
        Framework::Voice::VoiceRouter router;
        router.SetPlayerTier(1, Framework::Voice::VoiceTier::Shout);
        router.SetPlayerTier(1, Framework::Voice::VoiceTier::Count);

        EQUALS(router.GetPlayerTier(1) == Framework::Voice::VoiceTier::Shout, true);
    });

    IT("skips a listener in another virtual world, however close, in both directions", {
        // Separate maps have their own origins, so a dungeon player can stand on the
        // coordinates of an overland one. Player 3 shares the talker's world and is what
        // makes the test able to fail on "nobody hears anything".
        Framework::Voice::VoiceRouter router;
        router.SetPlayerPosition(1, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(1, 0, 0));
        router.SetPlayerPosition(3, glm::vec3(1, 0, 0));
        router.SetPlayerVirtualWorld(1, 7);
        router.SetPlayerVirtualWorld(2, 8);
        router.SetPlayerVirtualWorld(3, 7);

        std::vector<uint64_t> out;
        router.ComputeRecipients(1, out);
        EQUALS(out.size(), static_cast<size_t>(1));
        EQUALS(RouterContains(out, 3), true);

        router.ComputeRecipients(2, out);
        EQUALS(out.size(), static_cast<size_t>(0));
    });

    IT("puts a player with no world set in the default world", {
        Framework::Voice::VoiceRouter router;
        router.SetPlayerPosition(1, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(5, 0, 0));
        router.SetPlayerVirtualWorld(2, MafiaNet::VIRTUAL_WORLD_DEFAULT);

        std::vector<uint64_t> out;
        router.ComputeRecipients(1, out);
        EQUALS(out.size(), static_cast<size_t>(1));
        EQUALS(router.GetPlayerVirtualWorld(1), MafiaNet::VIRTUAL_WORLD_DEFAULT);
        EQUALS(router.GetPlayerVirtualWorld(99), MafiaNet::VIRTUAL_WORLD_DEFAULT);
    });

    IT("lets a player in the global world hear and be heard in every world", {
        Framework::Voice::VoiceRouter router;
        router.SetPlayerPosition(1, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(5, 0, 0));
        router.SetPlayerVirtualWorld(1, 7);
        router.SetPlayerVirtualWorld(2, MafiaNet::VIRTUAL_WORLD_GLOBAL);

        std::vector<uint64_t> out;
        router.ComputeRecipients(1, out);
        EQUALS(RouterContains(out, 2), true);

        router.ComputeRecipients(2, out);
        EQUALS(RouterContains(out, 1), true);
    });

    IT("still applies range inside a shared virtual world", {
        Framework::Voice::VoiceRouter router;
        router.SetPlayerPosition(1, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(500, 0, 0));
        router.SetPlayerVirtualWorld(1, 7);
        router.SetPlayerVirtualWorld(2, 7);

        std::vector<uint64_t> out;
        router.ComputeRecipients(1, out);
        EQUALS(out.size(), static_cast<size_t>(0));
    });

    IT("does not let a reused GUID inherit a removed player's world", {
        Framework::Voice::VoiceRouter router;
        router.SetPlayerVirtualWorld(2, 8);
        router.RemovePlayer(2);
        router.SetPlayerPosition(1, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(5, 0, 0));

        std::vector<uint64_t> out;
        router.ComputeRecipients(1, out);
        EQUALS(out.size(), static_cast<size_t>(1));
        EQUALS(router.GetPlayerVirtualWorld(2), MafiaNet::VIRTUAL_WORLD_DEFAULT);
    });

    IT("routes nobody to or from a player who has no position yet", {
        // A client picks a tier, or a script mutes them, before their avatar exists. That must
        // not stand them at the origin of the default world, hearing whoever is there.
        Framework::Voice::VoiceRouter router;
        router.SetPlayerPosition(1, glm::vec3(0, 0, 0));
        router.SetPlayerTier(2, Framework::Voice::VoiceTier::Shout);

        std::vector<uint64_t> out;
        router.ComputeRecipients(1, out);
        EQUALS(RouterContains(out, 2), false);

        router.ComputeRecipients(2, out);
        EQUALS(out.size(), static_cast<size_t>(0));
    });

    IT("takes a player an avatar pass did not reach out of routing until placed again", {
        Framework::Voice::VoiceRouter router;
        router.SetPlayerPosition(1, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(5, 0, 0));

        router.BeginAvatarPass();
        router.SetPlayerAvatar(1, glm::vec3(0, 0, 0), MafiaNet::VIRTUAL_WORLD_DEFAULT);
        EQUALS(router.EndAvatarPass(), true);

        std::vector<uint64_t> out;
        router.ComputeRecipients(1, out);
        EQUALS(RouterContains(out, 2), false);
        router.ComputeRecipients(2, out);
        EQUALS(out.size(), static_cast<size_t>(0));

        router.BeginAvatarPass();
        router.SetPlayerAvatar(1, glm::vec3(0, 0, 0), MafiaNet::VIRTUAL_WORLD_DEFAULT);
        EQUALS(router.SetPlayerAvatar(2, glm::vec3(5, 0, 0), MafiaNet::VIRTUAL_WORLD_DEFAULT), true);
        EQUALS(router.EndAvatarPass(), false);

        router.ComputeRecipients(1, out);
        EQUALS(RouterContains(out, 2), true);
    });

    IT("reports an avatar as a change only when it places the player or changes their world", {
        // Moves ride the recipient refresh interval; only a placement or a world change has to
        // cut audio at once.
        Framework::Voice::VoiceRouter router;
        EQUALS(router.SetPlayerAvatar(1, glm::vec3(0, 0, 0), 7), true);

        EQUALS(router.SetPlayerAvatar(1, glm::vec3(3, 0, 0), 7), false);
        EQUALS(router.SetPlayerAvatar(1, glm::vec3(3, 0, 0), 8), true);
        EQUALS(router.GetPlayerVirtualWorld(1), static_cast<MafiaNet::VirtualWorldId>(8));
    });

    IT("sends a listener only its nearest talkers when more are in range than the cap", {
        Framework::Voice::VoiceRouter router;
        router.SetMaxTalkersPerListener(2);
        router.SetPlayerPosition(100, glm::vec3(0, 0, 0));
        for (uint64_t talker = 1; talker <= 4; talker++) {
            router.SetPlayerPosition(talker, glm::vec3(static_cast<float>(talker), 0, 0));
        }
        const std::vector<Framework::Voice::VoiceRouter::Speaker> speakers {{4, true}, {3, true}, {2, true}, {1, true}};

        Framework::Voice::VoiceRouter::RelayTable table;
        router.ComputeRelayTable(speakers, table);

        EQUALS(Hears(table, 100, 1), true);
        EQUALS(Hears(table, 100, 2), true);
        EQUALS(Hears(table, 100, 3), false);
        EQUALS(Hears(table, 100, 4), false);
        // The cap is per listener: talker 1 is still among talker 4's two nearest.
        EQUALS(Hears(table, 4, 1), false);
        EQUALS(Hears(table, 4, 3), true);
        EQUALS(Hears(table, 4, 2), true);
    });

    IT("caps every listener in a crowd, and only by distance among those in range", {
        Framework::Voice::VoiceRouter router;
        router.SetMaxTalkersPerListener(8);
        std::vector<Framework::Voice::VoiceRouter::Speaker> speakers;
        // 400 players on a 20 x 20 grid two metres apart: everyone has dozens in range.
        for (uint64_t i = 0; i < 400; i++) {
            router.SetPlayerPosition(i + 1, glm::vec3(static_cast<float>(i % 20) * 2.0f, 0, static_cast<float>(i / 20) * 2.0f));
            speakers.push_back({i + 1, true});
        }

        Framework::Voice::VoiceRouter::RelayTable table;
        router.ComputeRelayTable(speakers, table);

        for (uint64_t listener = 1; listener <= 400; listener++) {
            EQUALS(TalkersReaching(table, listener), static_cast<size_t>(8));
        }
        // Whoever stands right next to a listener is among those it hears.
        EQUALS(Hears(table, 1, 2), true);
        EQUALS(Hears(table, 1, 21), true);
    });

    IT("lets every talker in range through to a listener with room for them", {
        Framework::Voice::VoiceRouter router;
        router.SetMaxTalkersPerListener(8);
        router.SetPlayerPosition(100, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(1, glm::vec3(1, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(2, 0, 0));
        router.SetPlayerPosition(3, glm::vec3(500, 0, 0));

        Framework::Voice::VoiceRouter::RelayTable table;
        router.ComputeRelayTable({{1, true}, {2, true}, {3, true}}, table);

        EQUALS(Hears(table, 100, 1), true);
        EQUALS(Hears(table, 100, 2), true);
        EQUALS(Hears(table, 100, 3), false);
        EQUALS(table.contains(3), false);
    });

    IT("leaves only the range to decide with a cap of zero", {
        Framework::Voice::VoiceRouter router;
        router.SetMaxTalkersPerListener(0);
        router.SetPlayerPosition(100, glm::vec3(0, 0, 0));
        std::vector<Framework::Voice::VoiceRouter::Speaker> speakers;
        for (uint64_t talker = 1; talker <= 20; talker++) {
            router.SetPlayerPosition(talker, glm::vec3(static_cast<float>(talker) * 0.5f, 0, 0));
            speakers.push_back({talker, true});
        }

        Framework::Voice::VoiceRouter::RelayTable table;
        router.ComputeRelayTable(speakers, table);

        EQUALS(TalkersReaching(table, 100), static_cast<size_t>(20));
    });

    IT("has no cap by default: a listener is sent everyone in range, however many talk", {
        // A cap made what a listener heard depend on who else stood near them: in a class of
        // thirty the lecturer came and went from the top eight of the listeners far from him,
        // while a listener next to him heard him whole.
        Framework::Voice::VoiceRouter router;
        EQUALS(router.GetMaxTalkersPerListener(), 0u);
        EQUALS(Framework::Voice::kMaxRelayedTalkers, 0u);

        router.SetPlayerPosition(100, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(1, glm::vec3(6, 0, 0));
        std::vector<Framework::Voice::VoiceRouter::Speaker> speakers {{1, true, true}};
        for (uint64_t classmate = 2; classmate <= 30; classmate++) {
            router.SetPlayerPosition(classmate, glm::vec3(1.0f + 0.1f * static_cast<float>(classmate), 1, 0));
            speakers.push_back({classmate, true, true});
        }

        Framework::Voice::VoiceRouter::RelayTable table;
        router.ComputeRelayTable(speakers, table);
        EQUALS(TalkersReaching(table, 100), static_cast<size_t>(30));
        EQUALS(Hears(table, 100, 1), true);
        EQUALS(router.WasLastRelayTableCapped(), false);

        // And the lecturer pausing, or not, changes nothing for anyone.
        speakers[0] = {1, false, false};
        router.ComputeRelayTable(speakers, table);
        EQUALS(Hears(table, 100, 1), true);
    });

    IT("keeps a talker a listener already hears against a newcomer only a little nearer", {
        Framework::Voice::VoiceRouter router;
        router.SetMaxTalkersPerListener(1);
        router.SetPlayerPosition(100, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(1, glm::vec3(4, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(10, 0, 0));
        const std::vector<Framework::Voice::VoiceRouter::Speaker> speakers {{1, true}, {2, true}};

        Framework::Voice::VoiceRouter::RelayTable table;
        router.ComputeRelayTable(speakers, table);
        EQUALS(Hears(table, 100, 1), true);

        // Ten per cent nearer is not enough to take the slot mid-sentence...
        router.SetPlayerPosition(2, glm::vec3(3.6f, 0, 0));
        router.ComputeRelayTable(speakers, table);
        EQUALS(Hears(table, 100, 1), true);
        EQUALS(Hears(table, 100, 2), false);

        // ...half the distance is.
        router.SetPlayerPosition(2, glm::vec3(2, 0, 0));
        router.ComputeRelayTable(speakers, table);
        EQUALS(Hears(table, 100, 1), false);
        EQUALS(Hears(table, 100, 2), true);
    });

    IT("gives a talking speaker a slot ahead of a silent one, however near", {
        Framework::Voice::VoiceRouter router;
        router.SetMaxTalkersPerListener(1);
        router.SetPlayerPosition(100, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(1, glm::vec3(1, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(10, 0, 0));

        Framework::Voice::VoiceRouter::RelayTable table;
        router.ComputeRelayTable({{1, false}, {2, true}}, table);

        EQUALS(Hears(table, 100, 2), true);
        EQUALS(Hears(table, 100, 1), false);
    });

    IT("routes a silent speaker to the slots talkers leave free, so their first words are heard", {
        Framework::Voice::VoiceRouter router;
        router.SetMaxTalkersPerListener(2);
        router.SetPlayerPosition(100, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(1, glm::vec3(5, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(1, 0, 0));
        router.SetPlayerPosition(3, glm::vec3(2, 0, 0));
        router.SetPlayerPosition(4, glm::vec3(3, 0, 0));

        Framework::Voice::VoiceRouter::RelayTable table;
        router.ComputeRelayTable({{1, true}, {2, false}, {3, false}, {4, false}}, table);

        EQUALS(Hears(table, 100, 1), true);
        EQUALS(Hears(table, 100, 2), true);
        EQUALS(Hears(table, 100, 3), false);
        EQUALS(Hears(table, 100, 4), false);
    });

    IT("keeps a speaker between two words ahead of nearer ones who have long been silent", {
        // A sentence has pauses longer than the talking timeout. Losing the slot in each one to
        // whoever stands nearer and once spoke cut the start of every phrase that followed.
        Framework::Voice::VoiceRouter router;
        router.SetMaxTalkersPerListener(1);
        router.SetPlayerPosition(100, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(1, glm::vec3(1, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(5, 0, 0));

        Framework::Voice::VoiceRouter::RelayTable table;
        router.ComputeRelayTable({{1, false, false}, {2, false, true}}, table);

        EQUALS(Hears(table, 100, 2), true);
        EQUALS(Hears(table, 100, 1), false);
    });

    IT("gives a speaker talking now a slot ahead of one between two words, however near", {
        Framework::Voice::VoiceRouter router;
        router.SetMaxTalkersPerListener(1);
        router.SetPlayerPosition(100, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(1, glm::vec3(1, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(5, 0, 0));

        Framework::Voice::VoiceRouter::RelayTable table;
        router.ComputeRelayTable({{1, false, true}, {2, true, true}}, table);

        EQUALS(Hears(table, 100, 2), true);
        EQUALS(Hears(table, 100, 1), false);
    });

    IT("keeps a lecturer through their pauses in a room of nearer speakers who have gone quiet, under a cap", {
        // The reported case: a class around a teacher. Every classmate has spoken once, stands
        // nearer the listener than the teacher does, and there are more of them than slots.
        Framework::Voice::VoiceRouter router;
        router.SetMaxTalkersPerListener(8);
        router.SetPlayerPosition(100, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(1, glm::vec3(6, 0, 0));
        std::vector<Framework::Voice::VoiceRouter::Speaker> speakers {{1, true, true}};
        for (uint64_t classmate = 2; classmate < 2 + 12; classmate++) {
            router.SetPlayerPosition(classmate, glm::vec3(1.0f + 0.2f * static_cast<float>(classmate), 1, 0));
            speakers.push_back({classmate, false, false});
        }

        Framework::Voice::VoiceRouter::RelayTable table;
        router.ComputeRelayTable(speakers, table);
        EQUALS(Hears(table, 100, 1), true);

        // Between two words: no longer talking, still mid-sentence.
        speakers[0].talking = false;
        for (int pass = 0; pass < 4; pass++) {
            router.ComputeRelayTable(speakers, table);
            EQUALS(Hears(table, 100, 1), true);
        }
    });

    IT("ranks talkers by each listener's own distance", {
        Framework::Voice::VoiceRouter router;
        router.SetMaxTalkersPerListener(1);
        router.SetPlayerPosition(100, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(200, glm::vec3(10, 0, 0));
        router.SetPlayerPosition(1, glm::vec3(1, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(9, 0, 0));

        Framework::Voice::VoiceRouter::RelayTable table;
        router.ComputeRelayTable({{1, true}, {2, true}}, table);

        EQUALS(Hears(table, 100, 1), true);
        EQUALS(Hears(table, 100, 2), false);
        EQUALS(Hears(table, 200, 2), true);
        EQUALS(Hears(table, 200, 1), false);
    });

    IT("spends no slot on a talker the listener could not hear anyway", {
        Framework::Voice::VoiceRouter router;
        router.SetMaxTalkersPerListener(1);
        router.SetPlayerPosition(100, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(1, glm::vec3(1, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(2, 0, 0));
        router.SetPlayerPosition(3, glm::vec3(3, 0, 0));
        router.SetPlayerPosition(4, glm::vec3(4, 0, 0));
        router.SetPlayerPosition(5, glm::vec3(5, 0, 0));
        router.SetLocalMute(100, 1, true);
        router.SetPlayerMuted(2, true);
        router.SetPlayerVoiceDisabled(3, true);
        router.SetPlayerVirtualWorld(4, 9);

        Framework::Voice::VoiceRouter::RelayTable table;
        router.ComputeRelayTable({{1, true}, {2, true}, {3, true}, {4, true}, {5, true}}, table);

        EQUALS(Hears(table, 100, 5), true);
        EQUALS(TalkersReaching(table, 100), static_cast<size_t>(1));
    });

    IT("matches ComputeRecipients exactly while no listener is over the cap", {
        Framework::Voice::VoiceRouter router;
        router.SetPlayerPosition(1, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(5, 0, 0));
        router.SetPlayerPosition(3, glm::vec3(40, 0, 0));
        router.SetPlayerPosition(4, glm::vec3(5, 0, 0));
        router.SetPlayerDeaf(4, true);
        router.SetPlayerTier(3, Framework::Voice::VoiceTier::Shout);

        Framework::Voice::VoiceRouter::RelayTable table;
        router.ComputeRelayTable({{1, true}, {2, false}, {3, true}}, table);

        for (const uint64_t speaker : {1ull, 2ull, 3ull}) {
            std::vector<uint64_t> expected;
            router.ComputeRecipients(speaker, expected);
            std::vector<uint64_t> actual = HeardBy(table, speaker);
            std::ranges::sort(expected);
            std::ranges::sort(actual);
            EQUALS(actual == expected, true);
        }
    });

    IT("gives a reused GUID no claim on the slots a removed player held", {
        Framework::Voice::VoiceRouter router;
        router.SetMaxTalkersPerListener(1);
        router.SetPlayerPosition(100, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(1, glm::vec3(4, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(3.6f, 0, 0));

        Framework::Voice::VoiceRouter::RelayTable table;
        router.ComputeRelayTable({{1, true}}, table);
        EQUALS(Hears(table, 100, 1), true);

        router.RemovePlayer(1);
        router.SetPlayerPosition(1, glm::vec3(4, 0, 0));
        router.ComputeRelayTable({{1, true}, {2, true}}, table);
        EQUALS(Hears(table, 100, 2), true);
        EQUALS(Hears(table, 100, 1), false);
    });

    IT("reports whether the cap left anyone out of the last table", {
        Framework::Voice::VoiceRouter router;
        router.SetMaxTalkersPerListener(2);
        router.SetPlayerPosition(100, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(1, glm::vec3(1, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(2, 0, 0));
        router.SetPlayerPosition(3, glm::vec3(3, 0, 0));
        EQUALS(router.WasLastRelayTableCapped(), false);

        Framework::Voice::VoiceRouter::RelayTable table;
        router.ComputeRelayTable({{1, true}, {2, true}}, table);
        EQUALS(router.WasLastRelayTableCapped(), false);

        // A silent speaker left out counts: they are who a rebuild would let in once they talk.
        router.ComputeRelayTable({{1, true}, {2, true}, {3, false}}, table);
        EQUALS(router.WasLastRelayTableCapped(), true);

        router.SetMaxTalkersPerListener(0);
        router.ComputeRelayTable({{1, true}, {2, true}, {3, false}}, table);
        EQUALS(router.WasLastRelayTableCapped(), false);
    });

    IT("counts a speaker as an incumbent only from the pass before, not from an older one", {
        Framework::Voice::VoiceRouter router;
        router.SetMaxTalkersPerListener(1);
        router.SetPlayerPosition(100, glm::vec3(0, 0, 0));
        router.SetPlayerPosition(1, glm::vec3(4, 0, 0));
        router.SetPlayerPosition(2, glm::vec3(10, 0, 0));
        const std::vector<Framework::Voice::VoiceRouter::Speaker> speakers {{1, true}, {2, true}};

        Framework::Voice::VoiceRouter::RelayTable table;
        router.ComputeRelayTable(speakers, table);
        EQUALS(Hears(table, 100, 1), true);

        // Deaf for a pass, the listener is given nobody, and so comes back with no incumbent.
        router.SetPlayerDeaf(100, true);
        router.ComputeRelayTable(speakers, table);
        router.SetPlayerDeaf(100, false);
        router.SetPlayerPosition(2, glm::vec3(3.6f, 0, 0));
        router.ComputeRelayTable(speakers, table);

        EQUALS(Hears(table, 100, 2), true);
        EQUALS(Hears(table, 100, 1), false);
    });
});
