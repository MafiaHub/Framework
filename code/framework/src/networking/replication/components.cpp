/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "components.h"

#include "entities/text_label_entity.h"
#include "nametag_state.h"
#include "state_bag.h"

#include <glm/gtc/quaternion.hpp>

#include <cmath>

namespace Framework::Networking::Replication {

    namespace {
        void WriteVec3(MafiaNet::BitStream &out, const glm::vec3 &value) {
            out.Write(value.x);
            out.Write(value.y);
            out.Write(value.z);
        }

        bool ReadVec3(MafiaNet::BitStream &in, glm::vec3 &value) {
            return in.Read(value.x) && in.Read(value.y) && in.Read(value.z) && std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
        }

        template <typename E>
        bool ReadEnum(MafiaNet::BitStream &in, E &value, E max) {
            uint8_t raw = 0;
            if (!in.Read(raw) || raw > static_cast<uint8_t>(max)) {
                return false;
            }
            value = static_cast<E>(raw);
            return true;
        }

        MafiaNet::ecs::Codec TransformCodec() {
            return MafiaNet::ecs::Codec::Of<Transform>(
                [](const Transform &value, MafiaNet::BitStream &out, const MafiaNet::ecs::WriteContext &) {
                    WriteVec3(out, value.position);
                    WriteVec3(out, value.velocity);
                    out.Write(value.rotation.x);
                    out.Write(value.rotation.y);
                    out.Write(value.rotation.z);
                    out.Write(value.rotation.w);
                },
                [](Transform &value, MafiaNet::BitStream &in, MafiaNet::ecs::ReadContext &) {
                    return ReadVec3(in, value.position) && ReadVec3(in, value.velocity) && in.Read(value.rotation.x) && in.Read(value.rotation.y) && in.Read(value.rotation.z) && in.Read(value.rotation.w);
                },
                "fw.transform");
        }

        MafiaNet::ecs::Codec GuidCodec(const char *id, bool ownership) {
            if (ownership) {
                return MafiaNet::ecs::Codec::Of<Ownership>(
                    [](const Ownership &value, MafiaNet::BitStream &out, const MafiaNet::ecs::WriteContext &) {
                        out.Write(static_cast<uint64_t>(value.owner));
                    },
                    [](Ownership &value, MafiaNet::BitStream &in, MafiaNet::ecs::ReadContext &) {
                        uint64_t raw = 0;
                        if (!in.Read(raw)) {
                            return false;
                        }
                        value.owner = static_cast<MafiaNet::PeerGuid>(raw);
                        return true;
                    },
                    id);
            }
            return MafiaNet::ecs::Codec::Of<Avatar>(
                [](const Avatar &value, MafiaNet::BitStream &out, const MafiaNet::ecs::WriteContext &) {
                    out.Write(static_cast<uint64_t>(value.player));
                },
                [](Avatar &value, MafiaNet::BitStream &in, MafiaNet::ecs::ReadContext &) {
                    uint64_t raw = 0;
                    if (!in.Read(raw)) {
                        return false;
                    }
                    value.player = static_cast<MafiaNet::PeerGuid>(raw);
                    return true;
                },
                id);
        }
    } // namespace

    EntityId IdOf(flecs::entity entity) {
        if (!entity) {
            return 0;
        }
        flecs::world world = entity.world();
        if (const EntityId id = MafiaNet::ecs::GetNetworkId(world, entity.id()).value) {
            return id;
        }
        // Server: replication forgets the id of a dying entity in its own OnRemove observer, which may
        // run before the game's; the NetworkId component (World::Create sets it at once) outlives it.
        const MafiaNet::ecs::NetworkId *id = entity.try_get<MafiaNet::ecs::NetworkId>();
        return id != nullptr ? id->value : 0;
    }

    Transform LerpTransform(const Transform &from, const Transform &to, float fraction) {
        Transform out;
        out.position = from.position + (to.position - from.position) * fraction;
        out.velocity = from.velocity + (to.velocity - from.velocity) * fraction;
        // Interpolate asks for fractions outside [0, 1] (blends, extrapolation): nlerp keeps going
        // along the same arc where slerp would clamp.
        glm::quat target = to.rotation;
        if (glm::dot(from.rotation, target) < 0.0f) {
            target = -target;
        }
        out.rotation = glm::normalize(from.rotation + (target - from.rotation) * fraction);
        return out;
    }

    void RegisterNametag(flecs::world &world) {
        world.component<NametagState>()
            .set(MafiaNet::ecs::Replicate {})
            .set(MafiaNet::ecs::Codec::Of<NametagState>(
                [](const NametagState &value, MafiaNet::BitStream &out, const MafiaNet::ecs::WriteContext &) {
                    out.Write(value.components);
                    out.Write(value.color);
                    out.WriteString(value.text);
                },
                [](NametagState &value, MafiaNet::BitStream &in, MafiaNet::ecs::ReadContext &) {
                    return in.Read(value.components) && in.Read(value.color) && in.ReadString(value.text, NametagState::kMaxTextBytes);
                },
                "fw.nametag"));
    }

    namespace Entities {
        void TextLabelEntity::RegisterComponents(flecs::world &world) {
            if (world.component<TextLabelEntity>().has<MafiaNet::ecs::Replicate>()) {
                return;
            }
            world.component<TextLabelEntity>()
                .set(MafiaNet::ecs::Replicate {})
                .set(MafiaNet::ecs::Codec::Of<TextLabelEntity>(
                    [](const TextLabelEntity &l, MafiaNet::BitStream &out, const MafiaNet::ecs::WriteContext &context) {
                        WriteVec3(out, l.position);
                        out.WriteString(l.text);
                        out.Write(l.color);
                        out.Write(l.fontSize);
                        out.Write(l.drawDistance);
                        out.Write(l.fadeDistance);
                        out.Write(static_cast<uint8_t>(l.style));
                        out.Write(l.attachNetworkId);
                        WriteVec3(out, l.attachOffset);
                        out.WriteString(l.attachBone);
                        out.Write(l.markup);
                        out.Write(static_cast<uint8_t>(l.sizeMode));
                        out.Write(l.minSize);
                        out.Write(l.maxSize);
                        out.Write(l.opacity);
                        out.Write(l.outlineWidth);
                        out.Write(l.outlineColor);
                        out.Write(l.shadowColor);
                        out.Write(l.shadowOffsetX);
                        out.Write(l.shadowOffsetY);
                        out.Write(l.shadowBlur);
                        out.Write(l.backgroundColor);
                        out.Write(l.backgroundPadding);
                        out.Write(l.backgroundRadius);
                        out.Write(static_cast<uint8_t>(l.align));
                        out.Write(static_cast<uint8_t>(l.anchor));
                        out.Write(l.lineSpacing);
                        out.Write(l.maxWidth);
                        out.Write(l.occlusion);
                        out.Write(l.minDrawDistance);
                        out.Write(l.minFadeDistance);
                        out.WriteString(l.font);
                        (void)context;
                    },
                    [](TextLabelEntity &l, MafiaNet::BitStream &in, MafiaNet::ecs::ReadContext &) {
                        return ReadVec3(in, l.position) && in.ReadString(l.text) && in.Read(l.color) && in.Read(l.fontSize) && in.Read(l.drawDistance) && in.Read(l.fadeDistance) && ReadEnum(in, l.style, TextLabelStyle::Box)
                               && in.Read(l.attachNetworkId) && ReadVec3(in, l.attachOffset) && in.ReadString(l.attachBone, kTextLabelMaxBoneBytes) && in.Read(l.markup) && ReadEnum(in, l.sizeMode, TextLabelSizeMode::World)
                               && in.Read(l.minSize) && in.Read(l.maxSize) && in.Read(l.opacity) && in.Read(l.outlineWidth) && in.Read(l.outlineColor) && in.Read(l.shadowColor) && in.Read(l.shadowOffsetX)
                               && in.Read(l.shadowOffsetY) && in.Read(l.shadowBlur) && in.Read(l.backgroundColor) && in.Read(l.backgroundPadding) && in.Read(l.backgroundRadius) && ReadEnum(in, l.align, TextLabelAlign::Right)
                               && ReadEnum(in, l.anchor, TextLabelAnchor::Top) && in.Read(l.lineSpacing) && in.Read(l.maxWidth) && in.Read(l.occlusion) && in.Read(l.minDrawDistance) && in.Read(l.minFadeDistance)
                               && in.ReadString(l.font, kTextLabelMaxFontBytes);
                    },
                    "fw.text_label"));

            // Client: every value that arrives gets a revision no earlier value had (a received value
            // is decoded into a fresh one, so a per-label counter would restart).
            world.observer<TextLabelEntity>("fw::TextLabel::Revision").event(flecs::OnSet).each([](flecs::entity entity, TextLabelEntity &label) {
                static uint32_t next = 0;
                if (entity.world().has<MafiaNet::ecs::Client>()) {
                    label.revision = ++next;
                }
            });
        }
    } // namespace Entities

    FrameworkProtocol::FrameworkProtocol(flecs::world &world) {
        world.module<FrameworkProtocol>();
        world.import<MafiaNet::ecs::Replication>();

        world.component<EntityType>().set(MafiaNet::ecs::Replicate {MafiaNet::ecs::Audience::All, MafiaNet::ecs::Writer::Server, true}).set(MafiaNet::ecs::Codec::Bytes<EntityType>());
        world.component<Transform>().set(MafiaNet::ecs::Replicate {MafiaNet::ecs::Audience::All, MafiaNet::ecs::Writer::Owner}).set(TransformCodec()).set(MafiaNet::ecs::Interpolate::With<Transform>(&LerpTransform));
        world.component<Ownership>().set(MafiaNet::ecs::Replicate {}).set(GuidCodec("fw.ownership", true));
        world.component<Avatar>().set(MafiaNet::ecs::Replicate {}).set(GuidCodec("fw.avatar", false));
        world.component<Streaming>();
        world.component<ViewerFilter>();

        RegisterStateBag(world);
        RegisterNametag(world);
    }
} // namespace Framework::Networking::Replication
