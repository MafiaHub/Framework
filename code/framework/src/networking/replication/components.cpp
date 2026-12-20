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

#include <algorithm>
#include <charconv>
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

        // The quantized Transform codec (MakeTransformCodec with a step): positions in 22 bits a
        // component (+-2^21 steps), velocities in 16 (+-2^15 steps a second), rotations as the
        // "smallest three" in 10 bits each. A vector out of range, or not finite, goes as full floats
        // behind its flag bit, so nothing is ever clamped.
        constexpr int kQPosBits     = 22;
        constexpr int32_t kQPosHalf = 1 << (kQPosBits - 1);
        constexpr int kQVelBits     = 16;
        constexpr int32_t kQVelHalf = 1 << (kQVelBits - 1);
        constexpr int kQRotBits     = 10;
        constexpr float kQRotRange  = 0.70710678f; // the largest a component other than the largest can be
        // Even, so that 0 has an exact code (the middle one).
        constexpr uint32_t kQRotMaxCode = (1u << kQRotBits) - 2;

        // The low `bits` of `value`, least significant byte first whatever the host's byte order.
        void PutBits(MafiaNet::BitStream &out, uint32_t value, int bits) {
            const unsigned char bytes[4] = {static_cast<unsigned char>(value), static_cast<unsigned char>(value >> 8), static_cast<unsigned char>(value >> 16), static_cast<unsigned char>(value >> 24)};
            out.WriteBits(bytes, static_cast<MafiaNet::BitSize_t>(bits));
        }

        bool GetBits(MafiaNet::BitStream &in, uint32_t &value, int bits) {
            unsigned char bytes[4] = {0, 0, 0, 0};
            if (!in.ReadBits(bytes, static_cast<MafiaNet::BitSize_t>(bits))) {
                return false;
            }
            value = static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << 8) | (static_cast<uint32_t>(bytes[2]) << 16) | (static_cast<uint32_t>(bytes[3]) << 24);
            return true;
        }

        bool FitsSigned(float value, int32_t half) {
            if (!std::isfinite(value)) {
                return false;
            }
            const float rounded = std::round(value);
            return rounded >= -static_cast<float>(half) && rounded < static_cast<float>(half);
        }

        // In whole steps of `step` world units, or as full floats when a component does not fit.
        void WriteQVec3(MafiaNet::BitStream &out, const glm::vec3 &value, float step, int bits, int32_t half) {
            const glm::vec3 q = value / step;
            if (FitsSigned(q.x, half) && FitsSigned(q.y, half) && FitsSigned(q.z, half)) {
                out.Write(true);
                PutBits(out, static_cast<uint32_t>(static_cast<int32_t>(std::lround(q.x)) + half), bits);
                PutBits(out, static_cast<uint32_t>(static_cast<int32_t>(std::lround(q.y)) + half), bits);
                PutBits(out, static_cast<uint32_t>(static_cast<int32_t>(std::lround(q.z)) + half), bits);
            }
            else {
                out.Write(false);
                WriteVec3(out, value);
            }
        }

        bool ReadQVec3(MafiaNet::BitStream &in, glm::vec3 &value, float step, int bits, int32_t half) {
            bool quantized = false;
            if (!in.Read(quantized)) {
                return false;
            }
            if (!quantized) {
                return ReadVec3(in, value);
            }
            uint32_t x = 0, y = 0, z = 0;
            if (!GetBits(in, x, bits) || !GetBits(in, y, bits) || !GetBits(in, z, bits)) {
                return false;
            }
            value.x = static_cast<float>(static_cast<int32_t>(x) - half) * step;
            value.y = static_cast<float>(static_cast<int32_t>(y) - half) * step;
            value.z = static_cast<float>(static_cast<int32_t>(z) - half) * step;
            return true;
        }

        void WriteQRotation(MafiaNet::BitStream &out, const glm::quat &rotation) {
            float c[4] = {rotation.x, rotation.y, rotation.z, rotation.w};
            // The norm in double: a finite but huge quaternion (past 1.8e19) would overflow in float.
            const double length = std::sqrt(static_cast<double>(c[0]) * c[0] + static_cast<double>(c[1]) * c[1] + static_cast<double>(c[2]) * c[2] + static_cast<double>(c[3]) * c[3]);
            if (!std::isfinite(length) || length < 1e-6) {
                // A zero or broken rotation goes as the identity.
                c[0] = c[1] = c[2] = 0.0f;
                c[3]               = 1.0f;
            }
            else {
                for (float &component : c) {
                    component = static_cast<float>(component / length);
                }
            }
            int largest = 0;
            for (int i = 1; i < 4; ++i) {
                if (std::fabs(c[i]) > std::fabs(c[largest])) {
                    largest = i;
                }
            }
            // q and -q are the same rotation: the largest is sent positive, and left out.
            const float sign = c[largest] < 0.0f ? -1.0f : 1.0f;
            PutBits(out, static_cast<uint32_t>(largest), 2);
            for (int i = 0; i < 4; ++i) {
                if (i == largest) {
                    continue;
                }
                const float v = std::clamp(c[i] * sign, -kQRotRange, kQRotRange);
                PutBits(out, static_cast<uint32_t>(std::lround((v + kQRotRange) / (2.0f * kQRotRange) * static_cast<float>(kQRotMaxCode))), kQRotBits);
            }
        }

        bool ReadQRotation(MafiaNet::BitStream &in, glm::quat &rotation) {
            uint32_t largest = 0;
            if (!GetBits(in, largest, 2)) {
                return false;
            }
            float c[4] = {0, 0, 0, 0};
            float sum  = 0.0f;
            for (int i = 0; i < 4; ++i) {
                if (i == static_cast<int>(largest)) {
                    continue;
                }
                uint32_t raw = 0;
                if (!GetBits(in, raw, kQRotBits) || raw > kQRotMaxCode) {
                    return false;
                }
                c[i] = static_cast<float>(raw) / static_cast<float>(kQRotMaxCode) * (2.0f * kQRotRange) - kQRotRange;
                sum += c[i] * c[i];
            }
            // The three smallest components of a unit quaternion square to at most 0.75 (0.7531 at
            // worst once quantized): past that the stream is broken or hostile.
            if (sum > 0.76f) {
                return false;
            }
            c[largest] = std::sqrt(std::max(0.0f, 1.0f - sum));
            rotation.x = c[0];
            rotation.y = c[1];
            rotation.z = c[2];
            rotation.w = c[3];
            return true;
        }

        MafiaNet::ecs::Codec QuantizedTransformCodec(float step) {
            return MafiaNet::ecs::Codec::Of<Transform>(
                [step](const Transform &value, MafiaNet::BitStream &out, const MafiaNet::ecs::WriteContext &) {
                    WriteQVec3(out, value.position, step, kQPosBits, kQPosHalf);
                    WriteQVec3(out, value.velocity, step, kQVelBits, kQVelHalf);
                    WriteQRotation(out, value.rotation);
                },
                [step](Transform &value, MafiaNet::BitStream &in, MafiaNet::ecs::ReadContext &) {
                    return ReadQVec3(in, value.position, step, kQPosBits, kQPosHalf) && ReadQVec3(in, value.velocity, step, kQVelBits, kQVelHalf) && ReadQRotation(in, value.rotation);
                },
                TransformCodecTag(step));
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

    bool IsValidTransformQuantizationStep(float step) {
        return step == 0.0f || (std::isfinite(step) && step > 0.0f);
    }

    std::string TransformCodecTag(float quantizationStep) {
        if (!(quantizationStep > 0.0f)) {
            return {};
        }
        // The shortest text that reads back as the same float, so equal steps give equal tags.
        char text[32];
        const auto written = std::to_chars(text, text + sizeof(text), quantizationStep);
        return "fw.transform.q:" + std::string(text, written.ptr);
    }

    MafiaNet::ecs::Codec MakeTransformCodec(float quantizationStep) {
        return quantizationStep > 0.0f ? QuantizedTransformCodec(quantizationStep) : TransformCodec();
    }
} // namespace Framework::Networking::Replication
