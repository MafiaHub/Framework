/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#pragma once

#include "registry.h"
#include "world_probe.h"

#include <functional>
#include <memory>
#include <string>

namespace Framework::Scripting {
    class ResourceManager;
} // namespace Framework::Scripting

namespace Framework::Devtools {
    class EventLog;
    class ScriptErrors;

    // Each registers one group of commands (docs/devtools.md lists them). What they are given must outlive
    // the registry's last Service.

    // process.info, logs.query
    void RegisterProcessCommands(Registry &registry, std::string role, std::string name);
    // events.query
    void RegisterEventCommands(Registry &registry, std::shared_ptr<EventLog> events);
    // ecs.query, ecs.entity, ecs.get, ecs.set, ecs.components, ecs.types, ecs.state
    void RegisterEcsCommands(Registry &registry, ReplicationSource source);
    // timing.systems
    void RegisterTimingCommands(Registry &registry, ReplicationSource source, const WorldProbe &probe);
    // net.replication.stats, net.replication.entity
    void RegisterReplicationCommands(Registry &registry, ReplicationSource source);
    // script.resources, script.start, script.stop, script.restart, script.errors, script.emit, script.eval
    using ResourceSource = std::function<Scripting::ResourceManager *()>;
    void RegisterScriptCommands(Registry &registry, ResourceSource source, std::shared_ptr<ScriptErrors> errors);

    // {type: "object", properties, required, additionalProperties: false}
    nlohmann::json ObjectSchema(nlohmann::json properties = nlohmann::json::object(), std::vector<std::string> required = {});

    // The entity `params` names by `networkId` (its replicated id, what scripts call its id) or by `entity`
    // (its flecs id, or its name). Throws CommandError.
    flecs::entity ResolveEntity(flecs::world &world, const nlohmann::json &params);
    // The properties ResolveEntity reads, for a schema.
    nlohmann::json EntityProperties();
    // The name of the type the entity was made as; null when this process registered none for it.
    nlohmann::json TypeNameOf(flecs::entity entity);

    // The connection `params` names by `player`, its guid as net.clients gives it. Throws CommandError.
    uint64_t PlayerParam(const nlohmann::json &params);
} // namespace Framework::Devtools
