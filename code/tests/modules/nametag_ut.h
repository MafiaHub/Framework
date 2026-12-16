/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "../replication_test_world.h"
#include "core_modules.h"
#include "networking/replication/nametag_state.h"
#include "networking/replication/replication_manager.h"
#include "scripting/builtins/player.h"

#include <cstdint>
#include <string>

// Player.setNametag* (MafiaHub/Framework#296): the setters edit the avatar's NametagState component
// on the server, which replicates it as a server-written component (FrameworkProtocol), so an owning
// client's own copy never overrides it.
class NametagRig {
  public:
    struct Avatar final {
        static constexpr const char *kTypeName = "Test::Nametag::Avatar";
        static void Init(flecs::entity entity) {
            entity.set<Framework::Networking::Replication::NametagState>({});
        }
    };

    TestWorld::Server server;
    uint64_t avatar = 0;
    // A player whose game draws no nametag: its entity has no NametagState.
    uint64_t bare = 0;

    NametagRig() {
        avatar = server.Make<Avatar>();
        bare   = server.Make();
        Framework::CoreModules::SetReplication(server.manager);
    }
    ~NametagRig() {
        Framework::CoreModules::SetReplication(nullptr);
    }

    Framework::Scripting::Builtins::Player Handle(uint64_t id = 0) {
        return Framework::Scripting::Builtins::Player(id != 0 ? id : avatar);
    }
    const Framework::Networking::Replication::NametagState &State() {
        return *server.Entity(avatar).try_get<Framework::Networking::Replication::NametagState>();
    }
};

MODULE(nametag, {
    using Rig = NametagRig;

    IT("starts with everything shown, untinted and with the game's own label", {
        Rig rig;
        EQUALS(int64_t(rig.State().components), int64_t(Framework::Networking::Replication::NametagState::kAllComponents));
        EQUALS(rig.Handle().IsNametagVisible(), true);
        EQUALS(rig.Handle().IsNametagHealthVisible(), true);
        EQUALS(int64_t(rig.Handle().GetNametagColor()), int64_t(0xFFFFFFFF));
        STREQUALS(rig.Handle().GetNametagText().c_str(), "");
    });

    IT("hides a player's name", {
        Rig rig;
        rig.Handle().SetNametagVisible(false);
        EQUALS(rig.State().Has(Framework::Networking::Replication::NametagComponent::Name), false);
        EQUALS(rig.State().Has(Framework::Networking::Replication::NametagComponent::Health), true);
        EQUALS(rig.Handle().IsNametagVisible(), false);
        rig.Handle().SetNametagVisible(true);
        EQUALS(rig.State().Has(Framework::Networking::Replication::NametagComponent::Name), true);
    });

    IT("keeps both of two setters called back to back", {
        Rig rig;
        auto player = rig.Handle();
        player.SetNametagVisible(false);
        player.SetNametagHealthVisible(false);
        EQUALS(rig.State().Has(Framework::Networking::Replication::NametagComponent::Name), false);
        EQUALS(rig.State().Has(Framework::Networking::Replication::NametagComponent::Health), false);
    });

    IT("keeps the text when the colour is set right after it", {
        Rig rig;
        auto player = rig.Handle();
        player.SetNametagText("Ministry");
        player.SetNametagColor(0xFF33CC99);
        STREQUALS(rig.State().text.c_str(), "Ministry");
        EQUALS(int64_t(rig.State().color), int64_t(0xFF33CC99));
        STREQUALS(player.GetNametagText().c_str(), "Ministry");
    });

    IT("cuts the text to kMaxTextBytes without splitting a character", {
        Rig rig;
        // The two-byte "\xC3\xAD" straddles the cap, so the cut backs off to before it.
        std::string text(Framework::Networking::Replication::NametagState::kMaxTextBytes - 1, 'a');
        rig.Handle().SetNametagText(text + "\xC3\xAD" + "tail");
        STREQUALS(rig.State().text.c_str(), text.c_str());
    });

    IT("leaves a player whose entity has no nametag alone", {
        Rig rig;
        auto player = rig.Handle(rig.bare);
        player.SetNametagVisible(false);
        player.SetNametagText("ignored");
        EQUALS(rig.server.Entity(rig.bare).has<Framework::Networking::Replication::NametagState>(), false);
        EQUALS(player.IsNametagVisible(), false);
        STREQUALS(player.GetNametagText().c_str(), "");
    });
});
