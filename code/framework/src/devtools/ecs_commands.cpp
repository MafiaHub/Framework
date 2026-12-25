/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "commands.h"

#include "text.h"

#include <networking/replication/components.h>
#include <networking/replication/entity_registry.h>
#include <networking/replication/state_bag.h>

#include <mafianet/ecs.h>

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Framework::Devtools {
    namespace {
        constexpr int32_t kDefaultQueryLimit = 100;
        constexpr int32_t kMaxQueryLimit     = 1000;
        constexpr int64_t kDefaultComponentLimit = 30;

        // flecs says why it refused an expression or a value through its log function alone. While a FlecsErrors
        // lives, what this thread's calls log is its text instead; other threads log as ever.
        thread_local std::string *t_flecsErrors = nullptr;
        ecs_os_api_log_t g_flecsLog             = nullptr;

        void LogOrCapture(int32_t level, const char *file, int32_t line, const char *message) {
            constexpr int32_t kWarning = -2; // errors and fatals are below
            if (t_flecsErrors == nullptr || level > kWarning) {
                if (g_flecsLog != nullptr) {
                    g_flecsLog(level, file, line, message);
                }
                return;
            }
            if (level == kWarning || message == nullptr) {
                return;
            }
            std::string &text = *t_flecsErrors;
            text += text.empty() ? "" : "; ";
            for (std::string_view rest = message; !rest.empty();) {
                // Its colours: ESC [ ... m
                const size_t escape = rest.find("\x1b[");
                text += rest.substr(0, escape);
                const size_t end = escape != std::string_view::npos ? rest.find('m', escape) : std::string_view::npos;
                rest             = end != std::string_view::npos ? rest.substr(end + 1) : std::string_view();
            }
        }

        class FlecsErrors final {
          public:
            FlecsErrors() {
                t_flecsErrors = &_text;
            }
            ~FlecsErrors() {
                t_flecsErrors = nullptr;
            }
            FlecsErrors(const FlecsErrors &)            = delete;
            FlecsErrors &operator=(const FlecsErrors &) = delete;

            [[noreturn]] void Throw(const std::string &what) const {
                throw CommandError(_text.empty() ? what : what + ": " + _text);
            }

          private:
            std::string _text;
        };

        // Takes a string flecs allocated.
        nlohmann::json ParseOwned(char *text, const FlecsErrors &errors, const char *what) {
            if (text == nullptr) {
                errors.Throw(std::string("cannot write ") + what + " as JSON");
            }
            const std::string copy = text;
            ecs_os_free(text);
            nlohmann::json parsed = nlohmann::json::parse(copy, nullptr, false);
            if (parsed.is_discarded()) {
                throw CommandError(std::string("flecs wrote ") + what + " as JSON that does not parse");
            }
            return parsed;
        }

        std::string PathOf(flecs::entity entity) {
            return entity.path(".", "").c_str();
        }

        // By path ("Framework.Networking.Replication.Transform", '.' or '::') or by a last name only one component has.
        flecs::entity ResolveComponent(flecs::world &world, const std::string &name) {
            flecs::entity found = world.lookup(name.c_str());
            if (!found) {
                found = world.lookup(name.c_str(), ".", ".");
            }
            if (!found) {
                std::vector<flecs::entity> matches;
                world.each<flecs::Component>([&](flecs::entity component, const flecs::Component &) {
                    if (std::string_view(component.name().c_str()) == name) {
                        matches.push_back(component);
                    }
                });
                if (matches.size() > 1) {
                    std::string paths;
                    for (const flecs::entity match : matches) {
                        paths += (paths.empty() ? "" : ", ") + PathOf(match);
                    }
                    throw CommandError("several components are named '" + name + "': " + paths);
                }
                found = matches.empty() ? flecs::entity() : matches.front();
            }
            if (!found || !found.has<flecs::Component>()) {
                throw CommandError("no component named '" + name + "' (see ecs.components)");
            }
            return found;
        }

        flecs::entity ResolveReflected(flecs::world &world, const std::string &name) {
            const flecs::entity component = ResolveComponent(world, name);
            if (!component.has<flecs::Type>()) {
                throw CommandError("component '" + PathOf(component) + "' has no reflection: register its members with world.component<T>().member(...)");
            }
            return component;
        }

        // flecs writes an id without its generation, which is how a recycled index is told from the entity before it.
        void NameEntity(flecs::world &world, nlohmann::json &result) {
            if (!result.contains("id") || !result["id"].is_number_unsigned()) {
                return;
            }
            const flecs::entity entity = world.entity(ecs_get_alive(world, result["id"].get<uint32_t>()));
            result["id"]               = entity.id();
            result.erase("version");
            if (const uint64_t id = Networking::Replication::IdOf(entity)) {
                result["networkId"] = id;
            }
        }

        // --- ecs.query ---

        class Query final {
          public:
            explicit Query(flecs::world &world, const std::string &expression, const FlecsErrors &errors) {
                ecs_query_desc_t description {};
                description.expr = expression.c_str();
                _query           = ecs_query_init(world, &description);
                if (_query == nullptr) {
                    errors.Throw("invalid query expression");
                }
            }
            ~Query() {
                ecs_query_fini(_query);
            }
            Query(const Query &)            = delete;
            Query &operator=(const Query &) = delete;

            const ecs_query_t *Get() const {
                return _query;
            }

          private:
            ecs_query_t *_query = nullptr;
        };

        // Where a component keeps a position: its first glm::vec3 member, else its float members x, y and z.
        std::optional<std::array<int32_t, 3>> FindPosition(flecs::world &world, flecs::entity component) {
            const auto *reflected = component.try_get<flecs::Struct>();
            if (reflected == nullptr) {
                return std::nullopt;
            }
            const auto *members      = ecs_vec_first_t(&reflected->members, ecs_member_t);
            const int32_t count      = ecs_vec_count(&reflected->members);
            const flecs::entity vec3 = world.component<glm::vec3>();
            std::array<int32_t, 3> axes {-1, -1, -1};
            for (int32_t i = 0; i < count; ++i) {
                const ecs_member_t &member = members[i];
                if (member.count > 1) {
                    continue;
                }
                if (member.type == vec3.id()) {
                    constexpr int32_t kFloat = sizeof(float);
                    return std::array {member.offset, member.offset + kFloat, member.offset + 2 * kFloat};
                }
                if (member.type == ecs_id(ecs_f32_t)) {
                    constexpr std::string_view kAxes = "xyz";
                    const std::string_view name      = member.name;
                    const size_t axis                = name.size() == 1 ? kAxes.find(name.front()) : std::string_view::npos;
                    if (axis != std::string_view::npos) {
                        axes[axis] = member.offset;
                    }
                }
            }
            return std::ranges::contains(axes, -1) ? std::nullopt : std::optional(axes);
        }

        nlohmann::json RunIterator(ecs_iter_t &it, const FlecsErrors &errors) {
            ecs_iter_to_json_desc_t description {};
            description.serialize_entity_ids = true;
            description.serialize_values     = true;
            description.serialize_fields     = true;
            nlohmann::json written           = ParseOwned(ecs_iter_to_json(&it, &description), errors, "the results");
            return written.contains("results") ? std::move(written["results"]) : nlohmann::json::array();
        }

        // The page of the matches within `near`, nearest first. Each match costs a read of its position; only the
        // page is written as JSON.
        nlohmann::json NearestPage(flecs::world &world, const Query &query, const nlohmann::json &near_, size_t offset, size_t limit, int64_t &total, const FlecsErrors &errors) {
            const flecs::entity component = ResolveReflected(world, near_.at("component").get<std::string>());
            const auto axes               = FindPosition(world, component);
            if (!axes) {
                throw CommandError("component '" + PathOf(component) + "' holds no position: 'near' needs a glm::vec3 member, or float members x, y and z");
            }
            const glm::dvec3 centre(near_.at("at")[0].get<double>(), near_.at("at")[1].get<double>(), near_.at("at")[2].get<double>());
            const double radius = near_.at("radius").get<double>();

            std::vector<std::pair<double, ecs_entity_t>> matches;
            ecs_iter_t it = ecs_query_iter(world, query.Get());
            while (ecs_query_next(&it)) {
                for (int32_t row = 0; row < it.count; ++row) {
                    const auto *value = static_cast<const std::byte *>(ecs_get_id(world, it.entities[row], component));
                    if (value == nullptr) {
                        continue;
                    }
                    glm::vec3 position;
                    for (int axis = 0; axis < 3; ++axis) {
                        std::memcpy(&position[axis], value + (*axes)[static_cast<size_t>(axis)], sizeof(float));
                    }
                    const double distance = glm::distance(glm::dvec3(position), centre);
                    if (distance <= radius) { // false for a NaN
                        matches.emplace_back(distance, it.entities[row]);
                    }
                }
            }
            std::ranges::sort(matches);
            // A wildcard matches an entity several times; it is one result here, with all its matches.
            matches.erase(std::ranges::unique(matches).begin(), matches.end());
            total = static_cast<int64_t>(matches.size());

            nlohmann::json results = nlohmann::json::array();
            for (size_t i = offset; i < matches.size() && i < offset + limit; ++i) {
                ecs_iter_t one = ecs_query_iter(world, query.Get());
                ecs_iter_set_var(&one, 0, matches[i].second); // variable 0 is $this
                for (nlohmann::json &result : RunIterator(one, errors)) {
                    result["distance"] = matches[i].first;
                    results.push_back(std::move(result));
                }
            }
            return results;
        }

        nlohmann::json RunQuery(flecs::world &world, const nlohmann::json &params) {
            const int32_t limit  = params.value("limit", kDefaultQueryLimit);
            const int32_t offset = params.value("offset", 0);
            const FlecsErrors errors;
            const Query query(world, params.at("expr").get<std::string>(), errors);

            nlohmann::json results;
            int64_t total    = 0;
            int64_t returned = 0;
            if (params.contains("near")) {
                results  = NearestPage(world, query, params.at("near"), static_cast<size_t>(offset), static_cast<size_t>(limit), total, errors);
                returned = std::min<int64_t>(limit, std::max<int64_t>(0, total - offset));
            }
            else {
                const ecs_query_count_t counted = ecs_query_count(query.Get());
                total                           = counted.entities > 0 ? counted.entities : counted.results; // a query of singletons has no entity
                ecs_iter_t all                  = ecs_query_iter(world, query.Get());
                ecs_iter_t page                 = ecs_page_iter(&all, offset, limit);
                results                         = RunIterator(page, errors);
                returned                        = static_cast<int64_t>(results.size());
            }
            for (nlohmann::json &result : results) {
                NameEntity(world, result);
            }
            return {{"results", std::move(results)}, {"total", total}, {"offset", offset}, {"truncated", offset + returned < total}};
        }

        // --- the other commands ---

        nlohmann::json DescribeEntity(flecs::world &world, const nlohmann::json &params) {
            const flecs::entity entity = ResolveEntity(world, params);
            const FlecsErrors errors;
            ecs_entity_to_json_desc_t description = ECS_ENTITY_TO_JSON_INIT;
            description.serialize_entity_id       = true;
            nlohmann::json result                 = ParseOwned(ecs_entity_to_json(world, entity, &description), errors, "the entity");
            NameEntity(world, result);
            // Listed apart: flecs leaves out of `components` those it cannot write.
            nlohmann::json opaque = nlohmann::json::array();
            entity.each([&](flecs::id id) {
                if (id.is_entity() && id.entity().has<flecs::Component>() && !id.entity().has<flecs::Type>() && id.entity().get<flecs::Component>().size > 0) {
                    opaque.push_back(PathOf(id.entity()));
                }
            });
            result["withoutReflection"] = std::move(opaque);
            return result;
        }

        nlohmann::json ReadComponent(flecs::world &world, const nlohmann::json &params) {
            const flecs::entity entity    = ResolveEntity(world, params);
            const flecs::entity component = ResolveReflected(world, params.at("component").get<std::string>());
            const void *value             = ecs_get_id(world, entity, component);
            if (value == nullptr) {
                throw CommandError("the entity has no component '" + PathOf(component) + "'");
            }
            const FlecsErrors errors;
            return ParseOwned(ecs_ptr_to_json(world, component, value), errors, "the component");
        }

        // A value of a component type of its own, which flecs makes and destroys.
        class ComponentValue final {
          public:
            // A copy of `from`, or what a new component starts as when that is null.
            ComponentValue(flecs::world &world, ecs_entity_t type, const void *from): _world(world), _value(from != nullptr ? ecs_value_init(world, type, from) : ecs_value_new(world, type)) {}
            ~ComponentValue() {
                ecs_value_fini(_world, &_value);
            }
            ComponentValue(const ComponentValue &)            = delete;
            ComponentValue &operator=(const ComponentValue &) = delete;

            void *Get() const {
                return _value.ptr;
            }

          private:
            flecs::world &_world;
            ecs_value_t _value;
        };

        nlohmann::json WriteComponent(Networking::Replication::ReplicationManager &manager, flecs::world &world, const nlohmann::json &params) {
            const flecs::entity entity    = ResolveEntity(world, params);
            const flecs::entity component = ResolveReflected(world, params.at("component").get<std::string>());
            const ecs_type_info_t *type   = ecs_get_type_info(world, component);
            if (type == nullptr || type->size == 0) {
                throw CommandError("component '" + PathOf(component) + "' holds no data");
            }
            // On the server these only show what the replication manager keeps elsewhere: written here, the two
            // would disagree.
            if (manager.IsServer() && (component == world.id<Networking::Replication::EntityType>() || component == world.id<Networking::Replication::Ownership>() || component == world.id<Networking::Replication::Avatar>())) {
                throw CommandError("'" + PathOf(component) + "' is not written directly on a server: an entity's type never changes, and its owner and player are the game's to set (ReplicationManager::SetOwner, SetViewer)");
            }

            // Read into a copy: a value that is refused halfway changes nothing.
            const FlecsErrors errors;
            const ComponentValue edited(world, component, ecs_get_id(world, entity, component));
            const std::string text = params.at("value").dump();
            ecs_from_json_desc_t description {};
            description.strict = true;
            const char *end    = ecs_ptr_from_json(world, component, edited.Get(), text.c_str(), &description);
            if (end == nullptr || *end != '\0') {
                errors.Throw("invalid value for '" + PathOf(component) + "'");
            }
            ecs_set_id(world, entity, component, static_cast<size_t>(type->size), edited.Get());

            // What an owner writes, its owner would write over: it is told to take the server's value.
            const auto *replicate = component.try_get<MafiaNet::ecs::Replicate>();
            const auto *ownership = entity.try_get<Networking::Replication::Ownership>();
            const bool forced     = manager.IsServer() && replicate != nullptr && replicate->writer == MafiaNet::ecs::Writer::Owner && ownership != nullptr && ownership->owner != MafiaNet::UNASSIGNED_PEER_GUID;
            if (forced) {
                manager.ForceState(entity);
            }
            return {{"value", ParseOwned(ecs_ptr_to_json(world, component, ecs_get_id(world, entity, component)), errors, "the component")}, {"replicated", replicate != nullptr}, {"forcedOnOwner", forced}};
        }

        nlohmann::json ListComponents(flecs::world &world, const nlohmann::json &params) {
            const std::string contains = params.value("contains", std::string());
            const int64_t limit        = params.value("limit", kDefaultComponentLimit);
            const int64_t offset       = params.value("offset", int64_t {0});
            int64_t total              = 0;
            nlohmann::json components  = nlohmann::json::array();
            world.each<flecs::Component>([&](flecs::entity component, const flecs::Component &layout) {
                const std::string path = PathOf(component);
                if (path.find(contains) == std::string::npos) {
                    return;
                }
                if (const int64_t index = total++; index < offset || index >= offset + limit) {
                    return;
                }
                nlohmann::json members = nlohmann::json::array();
                if (const auto *reflected = component.try_get<flecs::Struct>()) {
                    const auto *all = ecs_vec_first_t(&reflected->members, ecs_member_t);
                    for (int32_t i = 0; i < ecs_vec_count(&reflected->members); ++i) {
                        members.push_back({{"name", all[i].name}, {"type", PathOf(world.entity(all[i].type))}});
                    }
                }
                nlohmann::json writer = nullptr;
                if (const auto *replicate = component.try_get<MafiaNet::ecs::Replicate>()) {
                    writer = replicate->writer == MafiaNet::ecs::Writer::Owner ? "owner" : "server";
                }
                components.push_back({{"name", path}, {"size", layout.size}, {"reflection", component.has<flecs::Type>()}, {"replicatedFrom", std::move(writer)}, {"members", std::move(members)}});
            });
            return {{"components", std::move(components)}, {"total", total}, {"offset", offset}, {"truncated", offset + limit < total}};
        }

        nlohmann::json ListTypes(Networking::Replication::ReplicationManager &manager) {
            std::map<uint32_t, uint64_t> counts;
            uint64_t total = 0;
            manager.GetWorld().EachEntity(0, [&](flecs::entity entity) {
                const auto *type = entity.try_get<Networking::Replication::EntityType>();
                ++counts[type != nullptr ? type->id : 0];
                ++total;
            });
            nlohmann::json types = nlohmann::json::array();
            for (const auto &[id, count] : counts) {
                const auto *registered = Networking::Replication::EntityRegistry::Get().Find(id);
                types.push_back({{"id", id}, {"name", registered != nullptr ? nlohmann::json(registered->name) : nlohmann::json(nullptr)}, {"count", count}});
            }
            return {{"types", std::move(types)}, {"total", total}};
        }

        nlohmann::json ToJson(const Networking::Replication::StateValue &value) {
            switch (value.type) {
            case Networking::Replication::StateValue::Type::Null: return nullptr;
            case Networking::Replication::StateValue::Type::Boolean: return value.boolean;
            case Networking::Replication::StateValue::Type::Number: return value.number;
            case Networking::Replication::StateValue::Type::String: return value.text;
            case Networking::Replication::StateValue::Type::Json: {
                nlohmann::json document = nlohmann::json::parse(value.text, nullptr, false);
                return document.is_discarded() ? nlohmann::json(value.text) : document;
            }
            }
            return nullptr;
        }

        nlohmann::json ReadState(flecs::world &world, const nlohmann::json &params) {
            const auto *bag        = ResolveEntity(world, params).try_get<Networking::Replication::StateBag>();
            nlohmann::json entries = nlohmann::json::object();
            for (const std::string &key : bag != nullptr ? bag->Keys() : std::vector<std::string>()) {
                const auto scope = bag->ScopeOf(key);
                entries[key]     = {{"value", ToJson(*bag->Get(key))}, {"scope", scope == Networking::Replication::StateScope::Server ? "server" : scope == Networking::Replication::StateScope::Owner ? "owner" : "broadcast"}};
            }
            return {{"state", std::move(entries)}};
        }

        nlohmann::json With(nlohmann::json properties, const nlohmann::json &more) {
            properties.update(more);
            return properties;
        }
    } // namespace

    nlohmann::json ObjectSchema(nlohmann::json properties, std::vector<std::string> required) {
        nlohmann::json schema {{"type", "object"}, {"properties", std::move(properties)}, {"additionalProperties", false}};
        if (!required.empty()) {
            schema["required"] = std::move(required);
        }
        return schema;
    }

    nlohmann::json EntityProperties() {
        return {{"networkId", {{"type", "integer"}, {"minimum", 1}, {"description", "the entity's replicated id, which scripts and both peers name it by"}}}, {"entity", {{"type", {"integer", "string"}}, {"description", "or its flecs id or name in this process"}}}};
    }

    flecs::entity ResolveEntity(flecs::world &world, const nlohmann::json &params) {
        if (params.contains("networkId") == params.contains("entity")) {
            throw CommandError("name the entity by one of 'networkId' and 'entity'");
        }
        if (params.contains("networkId")) {
            const uint64_t id          = params.at("networkId").get<uint64_t>();
            const flecs::entity entity = world.entity(MafiaNet::ecs::FindByNetworkId(world, MafiaNet::ecs::NetworkId {id}));
            if (!entity || !entity.is_alive()) {
                throw CommandError("no entity has the network id " + std::to_string(id));
            }
            return entity;
        }
        const nlohmann::json &reference = params.at("entity");
        if (reference.is_string()) {
            const std::string name = reference.get<std::string>();
            flecs::entity entity   = world.lookup(name.c_str());
            if (!entity) {
                entity = world.lookup(name.c_str(), ".", ".");
            }
            if (!entity) {
                throw CommandError("no entity is named '" + name + "'");
            }
            return entity;
        }
        // An id without its generation is the entity that has the index now.
        const ecs_entity_t alive = reference.is_number_unsigned() ? ecs_get_alive(world, reference.get<uint64_t>()) : 0;
        if (alive == 0) {
            throw CommandError("no entity has the flecs id " + reference.dump());
        }
        return world.entity(alive);
    }

    nlohmann::json TypeNameOf(flecs::entity entity) {
        const auto *type       = entity.try_get<Networking::Replication::EntityType>();
        const auto *registered = type != nullptr ? Networking::Replication::EntityRegistry::Get().Find(type->id) : nullptr;
        return registered != nullptr ? nlohmann::json(registered->name) : nlohmann::json(nullptr);
    }

    uint64_t PlayerParam(const nlohmann::json &params) {
        const auto guid = ParseGuid(params.at("player").get<std::string>());
        if (!guid || *guid == 0) {
            throw CommandError("'player' is a connection's guid in decimal, as net.clients gives it");
        }
        return *guid;
    }

    void RegisterEcsCommands(Registry &registry, ReplicationSource source) {
        if (ecs_os_api.log_ != LogOrCapture) {
            g_flecsLog      = ecs_os_api.log_;
            ecs_os_api.log_ = LogOrCapture;
        }

        const nlohmann::json component {{"component", {{"type", "string"}, {"minLength", 1}, {"description", "its path, or its last name when only one component has it"}}}};
        const nlohmann::json near_ = ObjectSchema({{"component", component.at("component")}, {"at", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 3}, {"maxItems", 3}}}, {"radius", {{"type", "number"}, {"minimum", 0}}}}, {"component", "at", "radius"});

        registry.Add({"ecs.query",
            "Run a flecs query over the replicated world, e.g. `Framework.Networking.Replication.Avatar`. `results`: one page of the matching entities with their ids, `networkId` and field values "
            "(`limit` 1 to 1000, default 100, from `offset`); `total`: all the matches; `truncated`: more follow. `near` {component, at: [x, y, z], radius} keeps the entities whose component "
            "(`Transform`) holds a position within the radius, nearest first, each with its `distance`.",
            ObjectSchema({{"expr", {{"type", "string"}, {"minLength", 1}}}, {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", kMaxQueryLimit}}}, {"offset", {{"type", "integer"}, {"minimum", 0}, {"maximum", std::numeric_limits<int32_t>::max() / 2}}}, {"near", near_}},
                {"expr"}),
            Affinity::Tick, Effect::Reads, [source](const nlohmann::json &params) {
                return WithWorld(source, [&](auto &, flecs::world &world) {
                    return RunQuery(world, params);
                });
            }});
        registry.Add({"ecs.entity", "One entity: its components with their values, tags and pairs. `withoutReflection` names the components it has whose values flecs cannot write. Its state bag is ecs.state's.", ObjectSchema(EntityProperties()), Affinity::Tick, Effect::Reads,
            [source](const nlohmann::json &params) {
                return WithWorld(source, [&](auto &, flecs::world &world) {
                    return DescribeEntity(world, params);
                });
            }});
        registry.Add({"ecs.get", "The value of one component of an entity.", ObjectSchema(With(EntityProperties(), component), {"component"}), Affinity::Tick, Effect::Reads, [source](const nlohmann::json &params) {
                          return WithWorld(source, [&](auto &, flecs::world &world) {
                              return ReadComponent(world, params);
                          });
                      }});
        registry.Add({"ecs.set",
            "Write a component of an entity: the members in `value` are changed, the others kept; a component it lacks is added. On a server a replicated component is sent to the clients, and one its owner writes "
            "(`Transform`) is forced on the owner (`forcedOnOwner`). An entity's `EntityType`, `Ownership` and `Avatar` are refused on a server.",
            ObjectSchema(With(With(EntityProperties(), component), {{"value", nlohmann::json::object()}}), {"component", "value"}), Affinity::Tick, Effect::Changes, [source](const nlohmann::json &params) {
                return WithWorld(source, [&](Networking::Replication::ReplicationManager &manager, flecs::world &world) {
                    return WriteComponent(manager, world, params);
                });
            }});
        registry.Add({"ecs.components", "The world's component types whose path contains `contains`: `reflection` (ecs.get and ecs.set need it), `members`, and `replicatedFrom`: who writes it, \"server\" or \"owner\", null when it is not replicated. One page: `limit` 1 to 1000 (default 30) from `offset`, of `total`.",
            ObjectSchema({{"contains", {{"type", "string"}}}, {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", kMaxQueryLimit}}}, {"offset", {{"type", "integer"}, {"minimum", 0}, {"maximum", std::numeric_limits<int32_t>::max()}}}}), Affinity::Tick, Effect::Reads, [source](const nlohmann::json &params) {
                return WithWorld(source, [&](auto &, flecs::world &world) {
                    return ListComponents(world, params);
                });
            }});
        registry.Add({"ecs.types", "The entity types in the world now and how many entities each has.", ObjectSchema(), Affinity::Tick, Effect::Reads, [source](const nlohmann::json &) {
                          return WithWorld(source, [](Networking::Replication::ReplicationManager &manager, flecs::world &) {
                              return ListTypes(manager);
                          });
                      }});
        registry.Add({"ecs.state", "An entity's state bag (entity.state in scripts): each key's value and scope (broadcast, owner, server).", ObjectSchema(EntityProperties()), Affinity::Tick, Effect::Reads, [source](const nlohmann::json &params) {
                          return WithWorld(source, [&](auto &, flecs::world &world) {
                              return ReadState(world, params);
                          });
                      }});
    }
} // namespace Framework::Devtools
