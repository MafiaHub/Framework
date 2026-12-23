/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "text_label.h"
#include "../engine_helpers.h"
#include "../scripting_catalog.h"
#include "color.h"
#include "vector3.h"

#include <core_modules.h>
#include <external/imgui/widgets/world_text_markup.h>
#include <utils/string_utils.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <sstream>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace Framework::Scripting::Builtins {
    namespace {
        // Background padding and corner radius, in pixels.
        constexpr double kMaxBlockPixels = 64.0;

        // Everything an options object can carry, validated in full before any of it is applied, so
        // a bad key leaves the label as it was.
        struct Options {
            struct Outline {
                float width    = 1.0f;
                uint32_t color = 0xFF000000;
            };
            struct Shadow {
                uint32_t color = 0xFF000000;
                float offsetX  = 1.0f;
                float offsetY  = 1.0f;
                float blur     = 0.0f;
            };
            struct Background {
                uint32_t color = 0x99000000;
                float padding  = 4.0f;
                float radius   = 4.0f;
            };

            std::optional<std::string> text;
            std::optional<bool> markup;
            std::optional<glm::vec3> position;
            std::optional<uint64_t> attachTo; // 0 detaches
            std::optional<glm::vec3> offset;
            std::optional<std::string> attachBone; // "" = the entity itself
            std::optional<float> fontSize;
            std::optional<Networking::Replication::Entities::TextLabelSizeMode> sizeMode;
            std::optional<float> minSize;
            std::optional<float> maxSize;
            std::optional<uint32_t> color;
            std::optional<float> opacity;
            std::optional<Networking::Replication::Entities::TextLabelStyle> style;
            std::optional<std::optional<Outline>> outline; // set but empty = turned off
            std::optional<std::optional<Shadow>> shadow;
            std::optional<std::optional<Background>> background;
            std::optional<Networking::Replication::Entities::TextLabelAlign> align;
            std::optional<Networking::Replication::Entities::TextLabelAnchor> anchor;
            std::optional<float> lineSpacing;
            std::optional<float> maxWidth;
            std::optional<float> drawDistance;
            std::optional<float> fadeDistance;
            std::optional<float> minDrawDistance;
            std::optional<float> minFadeDistance;
            std::optional<std::string> font; // "" = the default font
            std::optional<bool> occlusion;
            std::optional<uint32_t> virtualWorld;
            std::optional<std::optional<std::vector<uint64_t>>> showTo; // set to nullopt = everyone, to {} = nobody
            std::optional<std::vector<uint64_t>> hideFrom;
            std::optional<bool> hideForTarget;

            // showTo / hideFrom as connections, filled by CheckViewers once replication is known.
            std::vector<MafiaNet::PeerGuid> showToGuids;
            std::vector<MafiaNet::PeerGuid> hideFromGuids;
        };

        constexpr std::string_view kOptionKeys[] {"text", "markup", "position", "attachTo", "offset", "attachBone", "fontSize", "font", "sizeMode", "minSize", "maxSize", "color", "opacity", "style", "outline", "shadow", "background", "align", "anchor", "lineSpacing", "maxWidth",
            "drawDistance", "fadeDistance", "minDrawDistance", "minFadeDistance", "occlusion", "virtualWorld", "showTo", "hideFrom", "hideForTarget"};

        constexpr std::pair<std::string_view, Networking::Replication::Entities::TextLabelStyle> kStyles[] {{"none", Networking::Replication::Entities::TextLabelStyle::None}, {"shadow", Networking::Replication::Entities::TextLabelStyle::Shadow},
            {"outline", Networking::Replication::Entities::TextLabelStyle::Outline}, {"box", Networking::Replication::Entities::TextLabelStyle::Box}};
        constexpr std::pair<std::string_view, Networking::Replication::Entities::TextLabelSizeMode> kSizeModes[] {{"screen", Networking::Replication::Entities::TextLabelSizeMode::Screen}, {"world", Networking::Replication::Entities::TextLabelSizeMode::World}};
        constexpr std::pair<std::string_view, Networking::Replication::Entities::TextLabelAlign> kAligns[] {{"left", Networking::Replication::Entities::TextLabelAlign::Left}, {"center", Networking::Replication::Entities::TextLabelAlign::Center},
            {"right", Networking::Replication::Entities::TextLabelAlign::Right}};
        constexpr std::pair<std::string_view, Networking::Replication::Entities::TextLabelAnchor> kAnchors[] {{"center", Networking::Replication::Entities::TextLabelAnchor::Center}, {"bottom", Networking::Replication::Entities::TextLabelAnchor::Bottom},
            {"top", Networking::Replication::Entities::TextLabelAnchor::Top}};

        v8::Local<v8::String> Str(v8::Isolate *isolate, std::string_view text) {
            return v8::String::NewFromUtf8(isolate, text.data(), v8::NewStringType::kNormal, static_cast<int>(text.size())).ToLocalChecked();
        }

        bool Fail(v8::Isolate *isolate, const std::string &message) {
            ThrowTypeError(isolate, ("TextLabel: " + message).c_str());
            return false;
        }

        // A plain Error, for an argument of the right type that names a player no longer connected.
        bool FailError(v8::Isolate *isolate, const std::string &message) {
            isolate->ThrowException(v8::Exception::Error(v8pp::to_v8(isolate, "TextLabel: " + message)));
            return false;
        }

        bool Get(v8::Isolate *isolate, v8::Local<v8::Object> object, std::string_view key, v8::Local<v8::Value> &value) {
            return object->Get(isolate->GetCurrentContext(), Str(isolate, key)).ToLocal(&value);
        }

        std::optional<float> Number(v8::Isolate *isolate, v8::Local<v8::Value> value, const std::string &name, double min, double max) {
            const double number = value->IsNumber() ? value->NumberValue(isolate->GetCurrentContext()).FromMaybe(NAN) : NAN;
            if (!std::isfinite(number) || number < min || number > max) {
                std::ostringstream ss;
                ss << name << " must be a number from " << min << " to " << max;
                Fail(isolate, ss.str());
                return std::nullopt;
            }
            return static_cast<float>(number);
        }

        std::optional<bool> Bool(v8::Isolate *isolate, v8::Local<v8::Value> value, const std::string &name) {
            if (!value->IsBoolean()) {
                Fail(isolate, name + " must be a boolean");
                return std::nullopt;
            }
            return value->BooleanValue(isolate);
        }

        // 0xAARRGGBB (or its signed int32 form), "#RRGGBB" / "#RRGGBBAA", or a Color.
        std::optional<uint32_t> ColorValue(v8::Isolate *isolate, v8::Local<v8::Value> value, const std::string &name) {
            if (value->IsNumber()) {
                const double n = value->NumberValue(isolate->GetCurrentContext()).FromMaybe(NAN);
                if (std::isfinite(n) && std::floor(n) == n && n >= -2147483648.0 && n <= 4294967295.0) {
                    return n < 0 ? static_cast<uint32_t>(static_cast<int32_t>(n)) : static_cast<uint32_t>(n);
                }
            }
            else if (value->IsString()) {
                if (const auto parsed = External::ImGUI::Widgets::Detail::ParseHexColor(v8pp::from_v8<std::string>(isolate, value))) {
                    return parsed;
                }
            }
            else if (ValueClasses::IsInstance(isolate, value, ValueClasses::Kind::Color)) {
                // Read throws for a component that is no number.
                double components[ValueClasses::kMaxComponents];
                if (!ValueClasses::Read(isolate, value, ValueClasses::Kind::Color, components)) {
                    return std::nullopt;
                }
                return Color::FromComponents(components).toARGB();
            }
            Fail(isolate, name + " must be 0xAARRGGBB, \"#RRGGBB[AA]\" or a Color");
            return std::nullopt;
        }

        // A Vector3, {x, y, z} or [x, y, z].
        std::optional<glm::vec3> Vec3(v8::Isolate *isolate, v8::Local<v8::Value> value, const std::string &name) {
            if (ValueClasses::IsInstance(isolate, value, ValueClasses::Kind::Vector3)) {
                double components[ValueClasses::kMaxComponents];
                if (!ValueClasses::Read(isolate, value, ValueClasses::Kind::Vector3, components)) {
                    return std::nullopt;
                }
                return Vector3::FromComponents(components).vec();
            }
            v8::Local<v8::Value> parts[3];
            if (value->IsArray() && value.As<v8::Array>()->Length() == 3) {
                for (uint32_t i = 0; i < 3; ++i) {
                    if (!value.As<v8::Array>()->Get(isolate->GetCurrentContext(), i).ToLocal(&parts[i])) {
                        return std::nullopt;
                    }
                }
            }
            else if (value->IsObject()) {
                constexpr std::string_view keys[] {"x", "y", "z"};
                for (int i = 0; i < 3; ++i) {
                    if (!Get(isolate, value.As<v8::Object>(), keys[i], parts[i])) {
                        return std::nullopt;
                    }
                }
            }
            else {
                Fail(isolate, name + " must be a Vector3, {x, y, z} or [x, y, z]");
                return std::nullopt;
            }
            glm::vec3 out(0.0f);
            for (int i = 0; i < 3; ++i) {
                const auto component = Number(isolate, parts[i], name, -1.0e9, 1.0e9);
                if (!component) {
                    return std::nullopt;
                }
                out[i] = *component;
            }
            return out;
        }

        template <typename T, size_t N>
        std::optional<T> Enum(v8::Isolate *isolate, v8::Local<v8::Value> value, const std::string &name, const std::pair<std::string_view, T> (&entries)[N]) {
            if (value->IsString()) {
                const auto text = v8pp::from_v8<std::string>(isolate, value);
                for (const auto &[label, entry] : entries) {
                    if (text == label) {
                        return entry;
                    }
                }
            }
            std::string accepted;
            for (const auto &[label, entry] : entries) {
                accepted += (accepted.empty() ? "'" : ", '") + std::string(label) + "'";
            }
            Fail(isolate, name + " must be one of " + accepted);
            return std::nullopt;
        }

        // An entity handle (anything with a numeric id) or a network id; null or 0 detaches.
        std::optional<uint64_t> Target(v8::Isolate *isolate, v8::Local<v8::Value> value, const std::string &name) {
            if (value->IsNull()) {
                return 0;
            }
            v8::Local<v8::Value> id = value;
            if (value->IsObject() && !Get(isolate, value.As<v8::Object>(), "id", id)) {
                return std::nullopt;
            }
            const double n = id->IsNumber() ? id->NumberValue(isolate->GetCurrentContext()).FromMaybe(NAN) : NAN;
            if (!std::isfinite(n) || n < 0.0 || n > 9007199254740991.0 || std::floor(n) != n) {
                Fail(isolate, name + " must be an entity or its network id");
                return std::nullopt;
            }
            return static_cast<uint64_t>(n);
        }

        // A bone or socket name for attachBone; null or "" follows the entity itself.
        std::optional<std::string> BoneName(v8::Isolate *isolate, v8::Local<v8::Value> value, const std::string &name) {
            std::string bone = value->IsString() ? v8pp::from_v8<std::string>(isolate, value) : std::string();
            if (value->IsNull() || (value->IsString() && bone.size() <= TextLabel::kMaxBoneBytes)) {
                return bone;
            }
            Fail(isolate, name + " must be a bone or socket name of at most " + std::to_string(TextLabel::kMaxBoneBytes) + " bytes, or null");
            return std::nullopt;
        }

        // A player handle or network id. Unlike for attachTo, null is not one.
        std::optional<uint64_t> PlayerId(v8::Isolate *isolate, v8::Local<v8::Value> value, const std::string &name) {
            if (value->IsNullOrUndefined()) {
                Fail(isolate, name + " must be a Player or their network id");
                return std::nullopt;
            }
            return Target(isolate, value, name);
        }

        // An array of players, as handles or network ids.
        std::optional<std::vector<uint64_t>> PlayerIds(v8::Isolate *isolate, v8::Local<v8::Value> value, const std::string &name) {
            if (!value->IsArray()) {
                Fail(isolate, name + " must be an array of Players or their network ids");
                return std::nullopt;
            }
            const auto array = value.As<v8::Array>();
            // Read once: an element's getter can grow the array.
            const uint32_t length = array->Length();
            std::vector<uint64_t> ids;
            for (uint32_t i = 0; i < length; ++i) {
                v8::Local<v8::Value> entry;
                if (!array->Get(isolate->GetCurrentContext(), i).ToLocal(&entry)) {
                    return std::nullopt;
                }
                const auto id = PlayerId(isolate, entry, name + "[" + std::to_string(i) + "]");
                if (!id) {
                    return std::nullopt;
                }
                ids.push_back(*id);
            }
            return ids;
        }

        // false/null turns a block off, true takes its defaults, an object sets it whole.
        enum class BlockState {
            Invalid,
            Off,
            Defaults,
            Object,
        };
        BlockState Block(v8::Isolate *isolate, v8::Local<v8::Value> value, const std::string &name) {
            if (value->IsNull() || (value->IsBoolean() && !value->BooleanValue(isolate))) {
                return BlockState::Off;
            }
            if (value->IsBoolean()) {
                return BlockState::Defaults;
            }
            if (value->IsObject() && !value->IsArray()) {
                return BlockState::Object;
            }
            Fail(isolate, name + " must be an object, true or false");
            return BlockState::Invalid;
        }

        // Reads `key` off a block when present; absent keeps `out` at its default.
        template <typename T, typename Reader>
        bool BlockField(v8::Isolate *isolate, v8::Local<v8::Object> block, std::string_view key, T &out, const Reader &read) {
            v8::Local<v8::Value> value;
            if (!Get(isolate, block, key, value)) {
                return false;
            }
            if (value->IsUndefined()) {
                return true;
            }
            const auto parsed = read(value);
            if (!parsed) {
                return false;
            }
            out = *parsed;
            return true;
        }

        bool ParseOptions(v8::Isolate *isolate, v8::Local<v8::Object> object, float unitsPerMetre, Options &options) {
            auto context = isolate->GetCurrentContext();
            v8::Local<v8::Array> names;
            if (!object->GetOwnPropertyNames(context).ToLocal(&names)) {
                return false;
            }
            for (uint32_t i = 0; i < names->Length(); ++i) {
                v8::Local<v8::Value> name;
                if (!names->Get(context, i).ToLocal(&name)) {
                    return false;
                }
                const auto key = v8pp::from_v8<std::string>(isolate, name);
                if (std::find(std::begin(kOptionKeys), std::end(kOptionKeys), key) == std::end(kOptionKeys)) {
                    return Fail(isolate, "unknown option '" + key + "'");
                }
            }

            const double maxDistance = TextLabel::kMaxDrawMetres * unitsPerMetre;
            for (const std::string_view key : kOptionKeys) {
                v8::Local<v8::Value> value;
                if (!Get(isolate, object, key, value)) {
                    return false;
                }
                if (value->IsUndefined()) {
                    continue;
                }
                const std::string name(key);
                const auto number = [&](double min, double max, std::optional<float> &out) {
                    out = Number(isolate, value, name, min, max);
                    return out.has_value();
                };

                bool ok = true;
                if (key == "text") {
                    ok = value->IsString() || Fail(isolate, "text must be a string");
                    if (ok) {
                        options.text = v8pp::from_v8<std::string>(isolate, value);
                    }
                }
                else if (key == "markup") {
                    ok = (options.markup = Bool(isolate, value, name)).has_value();
                }
                else if (key == "position") {
                    ok = (options.position = Vec3(isolate, value, name)).has_value();
                }
                else if (key == "attachTo") {
                    ok = (options.attachTo = Target(isolate, value, name)).has_value();
                }
                else if (key == "offset") {
                    ok = (options.offset = Vec3(isolate, value, name)).has_value();
                }
                else if (key == "attachBone") {
                    ok = (options.attachBone = BoneName(isolate, value, name)).has_value();
                }
                else if (key == "fontSize") {
                    ok = number(TextLabel::kMinFontSize, TextLabel::kMaxFontSize, options.fontSize);
                }
                else if (key == "font") {
                    std::string family = value->IsString() ? v8pp::from_v8<std::string>(isolate, value) : std::string();
                    if (value->IsNull() || (value->IsString() && family.size() <= TextLabel::kMaxFontBytes)) {
                        options.font = std::move(family);
                    }
                    else {
                        ok = Fail(isolate, "font must be a family name of at most " + std::to_string(TextLabel::kMaxFontBytes) + " bytes, or null");
                    }
                }
                else if (key == "sizeMode") {
                    ok = (options.sizeMode = Enum(isolate, value, name, kSizeModes)).has_value();
                }
                else if (key == "minSize") {
                    ok = number(0.0, TextLabel::kMaxFontSize, options.minSize);
                }
                else if (key == "maxSize") {
                    ok = number(0.0, TextLabel::kMaxFontSize, options.maxSize);
                }
                else if (key == "color") {
                    ok = (options.color = ColorValue(isolate, value, name)).has_value();
                }
                else if (key == "opacity") {
                    ok = number(0.0, 1.0, options.opacity);
                }
                else if (key == "style") {
                    if (value->IsNumber()) {
                        const double raw = value->NumberValue(context).FromMaybe(NAN);
                        ok               = std::isfinite(raw) && raw >= 0.0 && raw <= static_cast<double>(Networking::Replication::Entities::TextLabelStyle::Box) && std::floor(raw) == raw;
                        if (ok) {
                            options.style = static_cast<Networking::Replication::Entities::TextLabelStyle>(static_cast<uint8_t>(raw));
                        }
                        else {
                            Fail(isolate, "style must be 'none', 'shadow', 'outline', 'box' or 0-3");
                        }
                    }
                    else {
                        ok = (options.style = Enum(isolate, value, name, kStyles)).has_value();
                    }
                }
                else if (key == "outline") {
                    const auto state = Block(isolate, value, name);
                    ok               = state != BlockState::Invalid;
                    Options::Outline outline;
                    if (state == BlockState::Object) {
                        const auto block = value.As<v8::Object>();
                        ok               = BlockField(isolate, block, "color", outline.color, [&](auto v) {
                            return ColorValue(isolate, v, "outline.color");
                        }) && BlockField(isolate, block, "width", outline.width, [&](auto v) {
                            return Number(isolate, v, "outline.width", 0.0, Networking::Replication::Entities::kTextLabelMaxOutlineWidth);
                        });
                    }
                    if (ok) {
                        options.outline = state == BlockState::Off ? std::optional<Options::Outline> {} : std::optional<Options::Outline> {outline};
                    }
                }
                else if (key == "shadow") {
                    const auto state = Block(isolate, value, name);
                    ok               = state != BlockState::Invalid;
                    Options::Shadow shadow;
                    if (state == BlockState::Object) {
                        const auto block = value.As<v8::Object>();
                        ok               = BlockField(isolate, block, "color", shadow.color, [&](auto v) {
                            return ColorValue(isolate, v, "shadow.color");
                        }) && BlockField(isolate, block, "offsetX", shadow.offsetX, [&](auto v) {
                            return Number(isolate, v, "shadow.offsetX", -32.0, 32.0);
                        }) && BlockField(isolate, block, "offsetY", shadow.offsetY, [&](auto v) {
                            return Number(isolate, v, "shadow.offsetY", -32.0, 32.0);
                        }) && BlockField(isolate, block, "blur", shadow.blur, [&](auto v) {
                            return Number(isolate, v, "shadow.blur", 0.0, Networking::Replication::Entities::kTextLabelMaxShadowBlur);
                        });
                    }
                    if (ok) {
                        options.shadow = state == BlockState::Off ? std::optional<Options::Shadow> {} : std::optional<Options::Shadow> {shadow};
                    }
                }
                else if (key == "background") {
                    const auto state = Block(isolate, value, name);
                    ok               = state != BlockState::Invalid;
                    Options::Background background;
                    if (state == BlockState::Object) {
                        const auto block = value.As<v8::Object>();
                        ok               = BlockField(isolate, block, "color", background.color, [&](auto v) {
                            return ColorValue(isolate, v, "background.color");
                        }) && BlockField(isolate, block, "padding", background.padding, [&](auto v) {
                            return Number(isolate, v, "background.padding", 0.0, kMaxBlockPixels);
                        }) && BlockField(isolate, block, "radius", background.radius, [&](auto v) {
                            return Number(isolate, v, "background.radius", 0.0, kMaxBlockPixels);
                        });
                    }
                    if (ok) {
                        options.background = state == BlockState::Off ? std::optional<Options::Background> {} : std::optional<Options::Background> {background};
                    }
                }
                else if (key == "align") {
                    ok = (options.align = Enum(isolate, value, name, kAligns)).has_value();
                }
                else if (key == "anchor") {
                    ok = (options.anchor = Enum(isolate, value, name, kAnchors)).has_value();
                }
                else if (key == "lineSpacing") {
                    ok = number(0.5, 4.0, options.lineSpacing);
                }
                else if (key == "maxWidth") {
                    ok = number(0.0, 4096.0, options.maxWidth);
                }
                else if (key == "drawDistance") {
                    ok = number(1.0, maxDistance, options.drawDistance);
                }
                else if (key == "fadeDistance") {
                    ok = number(0.0, maxDistance, options.fadeDistance);
                }
                else if (key == "minDrawDistance") {
                    ok = number(0.0, maxDistance, options.minDrawDistance);
                }
                else if (key == "minFadeDistance") {
                    ok = number(0.0, maxDistance, options.minFadeDistance);
                }
                else if (key == "occlusion") {
                    ok = (options.occlusion = Bool(isolate, value, name)).has_value();
                }
                else if (key == "virtualWorld") {
                    const double world = value->IsNumber() ? value->NumberValue(context).FromMaybe(NAN) : NAN;
                    ok                 = std::isfinite(world) && world >= 0.0 && world <= 4294967295.0 && std::floor(world) == world;
                    if (ok) {
                        options.virtualWorld = static_cast<uint32_t>(world);
                    }
                    else {
                        Fail(isolate, "virtualWorld must be a whole number from 0 to 4294967295");
                    }
                }
                else if (key == "showTo") {
                    if (value->IsNull()) {
                        options.showTo = std::optional<std::vector<uint64_t>> {};
                    }
                    else if (auto ids = PlayerIds(isolate, value, name)) {
                        options.showTo.emplace(std::move(*ids));
                    }
                    else {
                        ok = false;
                    }
                }
                else if (key == "hideFrom") {
                    ok = (options.hideFrom = value->IsNull() ? std::vector<uint64_t> {} : PlayerIds(isolate, value, name)).has_value();
                }
                else if (key == "hideForTarget") {
                    ok = (options.hideForTarget = Bool(isolate, value, name)).has_value();
                }
                if (!ok) {
                    return false;
                }
            }
            return true;
        }

        // Against the label's current limits, or a new label's when there is none yet.
        bool CheckSizes(v8::Isolate *isolate, const Options &options, const Networking::Replication::Entities::TextLabelEntity *label) {
            const float minSize = options.minSize.value_or(label ? label->minSize : 0.0f);
            const float maxSize = options.maxSize.value_or(label ? label->maxSize : 0.0f);
            return maxSize <= 0.0f || minSize <= maxSize || Fail(isolate, "minSize must not exceed maxSize");
        }

        bool Lives(uint64_t networkId) {
            auto *replication = CoreModules::GetReplication();
            return replication && networkId != 0 && replication->GetWorld().Exists(networkId);
        }

        // The label's place and virtual world live in its Transform and Streaming components: what it
        // streams from. Written only when they change, so following a still target costs nothing.
        uint32_t VirtualWorldOf(flecs::entity entity) {
            const auto *streaming = entity ? entity.try_get<Networking::Replication::Streaming>() : nullptr;
            return streaming != nullptr ? streaming->dimension : 0;
        }

        void SetVirtualWorldOf(flecs::entity entity, uint32_t world) {
            if (VirtualWorldOf(entity) != world) {
                entity.ensure<Networking::Replication::Streaming>().dimension = world;
                entity.modified<Networking::Replication::Streaming>();
            }
        }

        glm::vec3 PositionOf(flecs::entity entity) {
            const auto *transform = entity ? entity.try_get<Networking::Replication::Transform>() : nullptr;
            return transform != nullptr ? transform->position : glm::vec3(0.0f);
        }

        void SetPositionOf(flecs::entity entity, const glm::vec3 &position) {
            const auto *transform = entity.try_get<Networking::Replication::Transform>();
            if (transform == nullptr || transform->position != position) {
                entity.ensure<Networking::Replication::Transform>().position = position;
                entity.modified<Networking::Replication::Transform>();
            }
        }

        void SetStreamingRange(flecs::entity entity, float range) {
            const auto *streaming = entity.try_get<Networking::Replication::Streaming>();
            if (streaming == nullptr || streaming->range != range) {
                entity.ensure<Networking::Replication::Streaming>().range = range;
                entity.modified<Networking::Replication::Streaming>();
            }
        }

        Networking::Replication::ViewerFilter ViewersOf(flecs::entity entity) {
            const auto *viewers = entity.try_get<Networking::Replication::ViewerFilter>();
            return viewers != nullptr ? *viewers : Networking::Replication::ViewerFilter {};
        }

        // `handle` is null while the label is still to be created, so it cannot be its own target.
        bool CheckTarget(v8::Isolate *isolate, const Options &options, const TextLabel *handle) {
            if (!options.attachTo || *options.attachTo == 0) {
                return true;
            }
            const bool attachable = handle ? handle->CanAttachTo(*options.attachTo) : Lives(*options.attachTo);
            return attachable || Fail(isolate, "attachTo must be another live entity");
        }

        // A player's connection, found from their avatar: what a viewer filter is keyed on. An id that
        // is no player's current avatar (gone, an NPC, or an entity they merely own) is an Error, so a
        // player can only be named once SetViewer has run for them.
        bool ResolvePlayer(v8::Isolate *isolate, Networking::Replication::ReplicationManager &replication, uint64_t id, const std::string &name, MafiaNet::PeerGuid &guid) {
            MafiaNet::PeerGuid owner = MafiaNet::UNASSIGNED_PEER_GUID;
            bool lives               = false;
            if (const auto entity = replication.GetWorld().Read(id)) {
                const auto *avatar = entity.Get<Networking::Replication::Avatar>();
                owner              = avatar != nullptr ? avatar->player : MafiaNet::UNASSIGNED_PEER_GUID;
                lives              = avatar != nullptr;
            }
            if (!lives || replication.GetViewerId(owner) != id) {
                return FailError(isolate, name + ": " + std::to_string(id) + " is not a player's avatar");
            }
            guid = owner;
            return true;
        }

        bool ResolvePlayers(v8::Isolate *isolate, Networking::Replication::ReplicationManager &replication, const std::vector<uint64_t> &ids, const std::string &name, std::vector<MafiaNet::PeerGuid> &out) {
            out.resize(ids.size());
            for (size_t i = 0; i < ids.size(); ++i) {
                if (!ResolvePlayer(isolate, replication, ids[i], name, out[i])) {
                    return false;
                }
            }
            return true;
        }

        bool CheckViewers(v8::Isolate *isolate, Networking::Replication::ReplicationManager &replication, Options &options) {
            const bool showTo = options.showTo && options.showTo->has_value();
            return (!showTo || ResolvePlayers(isolate, replication, **options.showTo, "showTo", options.showToGuids)) && (!options.hideFrom || ResolvePlayers(isolate, replication, *options.hideFrom, "hideFrom", options.hideFromGuids));
        }

        // hideForTarget: the player the label follows is not sent it. Both entities are the caller's
        // to hold, here and below.
        void HideFromTarget(Networking::Replication::ReplicationManager &replication, flecs::entity self, const Networking::Replication::Entities::TextLabelEntity &label, flecs::entity target) {
            MafiaNet::PeerGuid hidden = MafiaNet::UNASSIGNED_PEER_GUID;
            if (label.hideForTarget && target) {
                if (const auto *avatar = target.try_get<Networking::Replication::Avatar>()) {
                    hidden = avatar->player;
                }
            }
            // Runs every tick for an attached label, so nothing is copied unless it changed.
            const auto *viewers = self.try_get<Networking::Replication::ViewerFilter>();
            if ((viewers ? viewers->exceptFollowed : MafiaNet::UNASSIGNED_PEER_GUID) != hidden) {
                Networking::Replication::ViewerFilter next = ViewersOf(self);
                next.exceptFollowed                        = hidden;
                replication.SetViewerFilter(self, next);
            }
        }

        // An attached label streams from where its target is, in the target's virtual world.
        void Follow(Networking::Replication::ReplicationManager &replication, flecs::entity self, const Networking::Replication::Entities::TextLabelEntity &label, flecs::entity target) {
            SetPositionOf(self, PositionOf(target));
            SetVirtualWorldOf(self, VirtualWorldOf(target));
            HideFromTarget(replication, self, label, target);
        }

        // Replaces the showTo and/or hideFrom halves of a label's viewer filter.
        void ApplyViewers(Networking::Replication::ReplicationManager &replication, flecs::entity self, const Options &options) {
            Networking::Replication::ViewerFilter next = ViewersOf(self);
            if (options.showTo) {
                if (options.showTo->has_value()) {
                    next.only.emplace(options.showToGuids.begin(), options.showToGuids.end());
                }
                else {
                    next.only.reset();
                }
            }
            if (options.hideFrom) {
                next.except.assign(options.hideFromGuids.begin(), options.hideFromGuids.end());
            }
            replication.SetViewerFilter(self, next);
        }

        void SetLabelText(Networking::Replication::Entities::TextLabelEntity &label, const std::string &text) {
            label.text = text;
            Utils::StringUtils::TruncateUtf8(label.text, TextLabel::kMaxTextBytes);
        }

        void SetLabelFontSize(Networking::Replication::Entities::TextLabelEntity &label, float size) {
            label.fontSize = std::clamp(size, TextLabel::kMinFontSize, TextLabel::kMaxFontSize);
        }

        // The draw distance is also the label's streaming radius, so a game that holds the type to its
        // entities' own range sends a label only to players who could see it.
        void SetLabelDrawDistance(flecs::entity self, Networking::Replication::Entities::TextLabelEntity &label, float distance) {
            label.drawDistance = std::clamp(distance, 1.0f, TextLabel::kMaxDrawMetres * TextLabel::GetUnitsPerMetre());
            SetStreamingRange(self, label.drawDistance);
        }

        void SetLabelMinDrawDistance(Networking::Replication::Entities::TextLabelEntity &label, float distance) {
            if (std::isfinite(distance)) {
                label.minDrawDistance = std::clamp(distance, 0.0f, TextLabel::kMaxDrawMetres * TextLabel::GetUnitsPerMetre());
            }
        }

        void SetLabelMinFadeDistance(Networking::Replication::Entities::TextLabelEntity &label, float distance) {
            if (std::isfinite(distance)) {
                label.minFadeDistance = std::clamp(distance, 0.0f, TextLabel::kMaxDrawMetres * TextLabel::GetUnitsPerMetre());
            }
        }

        // label.position stays the label's own place throughout; the Transform is what moves.
        void AttachLabel(Networking::Replication::ReplicationManager &replication, flecs::entity self, Networking::Replication::Entities::TextLabelEntity &label, flecs::entity target, const glm::vec3 &offset, const std::string &bone) {
            if (label.attachNetworkId == 0) {
                label.ownVirtualWorld = VirtualWorldOf(self);
            }
            label.attachNetworkId = Networking::Replication::IdOf(target);
            label.attachOffset    = offset;
            label.attachBone      = bone;
            // From where the target is now, rather than from the next tick.
            Follow(replication, self, label, target);
        }

        void DetachLabel(Networking::Replication::ReplicationManager &replication, flecs::entity self, Networking::Replication::Entities::TextLabelEntity &label) {
            if (label.attachNetworkId == 0) {
                return;
            }
            label.attachNetworkId = 0;
            label.attachOffset    = glm::vec3(0.0f);
            label.attachBone.clear();
            SetPositionOf(self, label.position);
            SetVirtualWorldOf(self, label.ownVirtualWorld);
            HideFromTarget(replication, self, label, flecs::entity());
        }

        // `target` is the entity the label follows once the options are in: the one attachTo names
        // when it is given, else the one it follows already. Null for none.
        void ApplyOptions(Networking::Replication::ReplicationManager &replication, flecs::entity self, Networking::Replication::Entities::TextLabelEntity &label, flecs::entity target, const Options &options) {
            if (options.text) {
                SetLabelText(label, *options.text);
            }
            if (options.markup) {
                label.markup = *options.markup;
            }
            if (options.position) {
                label.position = *options.position;
                if (label.attachNetworkId == 0) {
                    SetPositionOf(self, label.position);
                }
            }
            if (options.attachTo) {
                if (*options.attachTo == 0) {
                    DetachLabel(replication, self, label);
                }
                else if (target) {
                    // Checked by the caller before anything was applied; gone since, it is left as it was.
                    AttachLabel(replication, self, label, target, options.offset.value_or(label.attachOffset), options.attachBone.value_or(label.attachBone));
                }
            }
            else {
                if (options.offset) {
                    label.attachOffset = *options.offset;
                }
                if (options.attachBone) {
                    label.attachBone = *options.attachBone;
                }
            }
            if (options.fontSize) {
                SetLabelFontSize(label, *options.fontSize);
            }
            if (options.font) {
                label.font = *options.font;
            }
            if (options.sizeMode) {
                label.sizeMode = *options.sizeMode;
            }
            if (options.minSize) {
                label.minSize = *options.minSize;
            }
            if (options.maxSize) {
                label.maxSize = *options.maxSize;
            }
            if (options.color) {
                label.color = *options.color;
            }
            if (options.opacity) {
                label.opacity = *options.opacity;
            }

            // A preset first, so explicit blocks in the same call refine it.
            if (options.style) {
                Networking::Replication::Entities::ApplyTextLabelStylePreset(label, *options.style);
            }
            if (options.outline) {
                const Options::Outline outline = options.outline->value_or(Options::Outline {0.0f});
                label.outlineWidth             = outline.width;
                label.outlineColor             = outline.color;
            }
            if (options.shadow) {
                const Options::Shadow shadow = options.shadow->value_or(Options::Shadow {0});
                label.shadowColor            = shadow.color;
                label.shadowOffsetX          = shadow.offsetX;
                label.shadowOffsetY          = shadow.offsetY;
                label.shadowBlur             = shadow.blur;
            }
            if (options.background) {
                const Options::Background background = options.background->value_or(Options::Background {0});
                label.backgroundColor                = background.color;
                label.backgroundPadding              = background.padding;
                label.backgroundRadius               = background.radius;
            }
            if (options.style || options.outline || options.shadow || options.background) {
                label.style = Networking::Replication::Entities::NearestTextLabelStylePreset(label);
            }

            if (options.align) {
                label.align = *options.align;
            }
            if (options.anchor) {
                label.anchor = *options.anchor;
            }
            if (options.lineSpacing) {
                label.lineSpacing = *options.lineSpacing;
            }
            if (options.maxWidth) {
                label.maxWidth = *options.maxWidth;
            }
            if (options.drawDistance) {
                SetLabelDrawDistance(self, label, *options.drawDistance);
            }
            if (options.fadeDistance) {
                label.fadeDistance = std::max(*options.fadeDistance, 0.0f);
            }
            if (options.minDrawDistance) {
                SetLabelMinDrawDistance(label, *options.minDrawDistance);
            }
            if (options.minFadeDistance) {
                SetLabelMinFadeDistance(label, *options.minFadeDistance);
            }
            if (options.occlusion) {
                label.occlusion = *options.occlusion;
            }
            if (options.virtualWorld) {
                if (label.attachNetworkId != 0) {
                    label.ownVirtualWorld = *options.virtualWorld;
                }
                else {
                    SetVirtualWorldOf(self, *options.virtualWorld);
                }
            }
            if (options.showTo || options.hideFrom) {
                ApplyViewers(replication, self, options);
            }
            // After attachTo, so the player it hides from is the one it now follows.
            if (options.hideForTarget) {
                label.hideForTarget = *options.hideForTarget;
                HideFromTarget(replication, self, label, label.attachNetworkId != 0 ? target : flecs::entity());
            }
        }

        // A filter's players as their avatars' network ids, ascending. A connected player with no avatar
        // right now has no id to show: they stay in the filter but are left out here.
        v8::Local<v8::Array> PlayerIdArray(v8::Isolate *isolate, const Networking::Replication::ReplicationManager &replication, const std::vector<MafiaNet::PeerGuid> &guids) {
            std::vector<uint64_t> ids;
            for (const MafiaNet::PeerGuid guid : guids) {
                if (const uint64_t viewer = replication.GetViewerId(guid)) {
                    ids.push_back(viewer);
                }
            }
            std::sort(ids.begin(), ids.end());
            auto array = v8::Array::New(isolate, static_cast<int>(ids.size()));
            for (size_t i = 0; i < ids.size(); ++i) {
                array->CreateDataProperty(isolate->GetCurrentContext(), static_cast<uint32_t>(i), v8pp::to_v8(isolate, static_cast<double>(ids[i]))).Check();
            }
            return array;
        }

        template <typename T, size_t N>
        std::string EnumName(T value, const std::pair<std::string_view, T> (&entries)[N]) {
            for (const auto &[label, entry] : entries) {
                if (entry == value) {
                    return std::string(label);
                }
            }
            return std::string(entries[0].first);
        }

        // Who the label is for, as getAudience() reports it.
        v8::Local<v8::Object> AudienceObject(v8::Isolate *isolate, const Networking::Replication::ReplicationManager &replication, flecs::entity self, const Networking::Replication::Entities::TextLabelEntity &label) {
            auto context                = isolate->GetCurrentContext();
            const auto *viewers         = self.try_get<Networking::Replication::ViewerFilter>();
            auto out                    = v8::Object::New(isolate);
            v8::Local<v8::Value> showTo = v8::Null(isolate);
            if (viewers && viewers->only) {
                showTo = PlayerIdArray(isolate, replication, *viewers->only);
            }
            // Defined, not assigned: the label is held here, and an assignment would run a setter a script
            // put on Object.prototype, which may call back into a binding and ask the world again.
            out->CreateDataProperty(context, Str(isolate, "showTo"), showTo).Check();
            out->CreateDataProperty(context, Str(isolate, "hideFrom"), viewers ? PlayerIdArray(isolate, replication, viewers->except) : v8::Array::New(isolate)).Check();
            out->CreateDataProperty(context, Str(isolate, "hideForTarget"), v8pp::to_v8(isolate, label.hideForTarget)).Check();
            return out;
        }

        // The label as an options object: what update() takes, so one label's look can seed another's.
        // The audience stays out of it: applying this to another label, or later, must not change who
        // can see that label.
        v8::Local<v8::Object> OptionsObject(v8::Isolate *isolate, const Networking::Replication::Entities::TextLabelEntity &label, uint32_t virtualWorld) {
            auto context   = isolate->GetCurrentContext();
            const auto put = [&](v8::Local<v8::Object> object, std::string_view key, v8::Local<v8::Value> value) {
                // Defined, not assigned, for the reason AudienceObject gives.
                object->CreateDataProperty(context, Str(isolate, key), value).Check();
            };
            const auto set = [&](v8::Local<v8::Object> object, std::string_view key, auto value) {
                put(object, key, v8pp::to_v8(isolate, value));
            };
            const auto vec = [&](const glm::vec3 &v) {
                auto object = v8::Object::New(isolate);
                set(object, "x", v.x);
                set(object, "y", v.y);
                set(object, "z", v.z);
                return object;
            };

            auto out = v8::Object::New(isolate);
            set(out, "text", label.text);
            set(out, "markup", label.markup);
            put(out, "position", vec(label.position));
            if (label.attachNetworkId != 0) {
                set(out, "attachTo", static_cast<double>(label.attachNetworkId));
            }
            else {
                put(out, "attachTo", v8::Null(isolate));
            }
            put(out, "offset", vec(label.attachOffset));
            set(out, "attachBone", label.attachBone);
            set(out, "fontSize", label.fontSize);
            set(out, "font", label.font);
            set(out, "sizeMode", EnumName(label.sizeMode, kSizeModes));
            set(out, "minSize", label.minSize);
            set(out, "maxSize", label.maxSize);
            set(out, "color", label.color);
            set(out, "opacity", label.opacity);
            set(out, "style", EnumName(label.style, kStyles));

            if (label.outlineWidth > 0.0f) {
                auto outline = v8::Object::New(isolate);
                set(outline, "width", label.outlineWidth);
                set(outline, "color", label.outlineColor);
                put(out, "outline", outline);
            }
            else {
                set(out, "outline", false);
            }
            if ((label.shadowColor >> 24) != 0) {
                auto shadow = v8::Object::New(isolate);
                set(shadow, "color", label.shadowColor);
                set(shadow, "offsetX", label.shadowOffsetX);
                set(shadow, "offsetY", label.shadowOffsetY);
                set(shadow, "blur", label.shadowBlur);
                put(out, "shadow", shadow);
            }
            else {
                set(out, "shadow", false);
            }
            if ((label.backgroundColor >> 24) != 0) {
                auto background = v8::Object::New(isolate);
                set(background, "color", label.backgroundColor);
                set(background, "padding", label.backgroundPadding);
                set(background, "radius", label.backgroundRadius);
                put(out, "background", background);
            }
            else {
                set(out, "background", false);
            }

            set(out, "align", EnumName(label.align, kAligns));
            set(out, "anchor", EnumName(label.anchor, kAnchors));
            set(out, "lineSpacing", label.lineSpacing);
            set(out, "maxWidth", label.maxWidth);
            set(out, "drawDistance", label.drawDistance);
            set(out, "fadeDistance", label.fadeDistance);
            set(out, "minDrawDistance", label.minDrawDistance);
            set(out, "minFadeDistance", label.minFadeDistance);
            set(out, "occlusion", label.occlusion);
            set(out, "virtualWorld", virtualWorld);
            return out;
        }
    } // namespace

    void TextLabel::SetUnitsPerMetre(float unitsPerMetre) {
        if (std::isfinite(unitsPerMetre) && unitsPerMetre > 0.0f) {
            _unitsPerMetre = unitsPerMetre;
        }
    }

    float TextLabel::GetUnitsPerMetre() {
        return _unitsPerMetre;
    }

    TextLabel::HeldLabel TextLabel::ResolveLabel(uint64_t with) const {
        HeldLabel held;
        auto *replication = CoreModules::GetReplication();
        if (!replication) {
            return held;
        }
        if (with != 0 && with != _id) {
            std::tie(held.entity, held.target) = replication->GetWorld().Write<LabelEntity, Framework::Networking::Replication::AnyEntity>(_id, with);
        }
        else {
            held.entity = replication->GetWorld().Write<LabelEntity>(_id);
        }
        if (held.entity && !IsIncarnation(_incarnation, held.entity.Entity())) {
            held.entity.Reset();
            held.target.Reset();
        }
        held.label = held.entity ? held.entity.Entity().try_get_mut<LabelEntity>() : nullptr;
        if (held.label != nullptr) {
            held._before = *held.label;
        }
        return held;
    }

    TextLabel::HeldLabel::HeldLabel(HeldLabel &&other) noexcept: entity(std::move(other.entity)), target(std::move(other.target)), label(std::exchange(other.label, nullptr)), _before(std::move(other._before)) {}

    TextLabel::HeldLabel::~HeldLabel() {
        // Before the handles let go: flecs's change detection is what replicates the label.
        if (label != nullptr && _before && !(*label == *_before)) {
            entity.Entity().modified<LabelEntity>();
        }
    }

    TextLabel::HeldLabel TextLabel::ResolveLabelAndTarget() const {
        uint64_t target = 0;
        if (const auto label = ResolveLabel()) {
            target = label->attachNetworkId;
        }
        HeldLabel held = ResolveLabel(target);
        // Followed something else by now: without the entity that was asked for.
        if (held && held->attachNetworkId != target) {
            held.target = {};
        }
        return held;
    }

    std::string TextLabel::GetText() const {
        const auto label = ResolveLabel();
        return label ? label->text : std::string();
    }

    void TextLabel::SetText(const std::string &text) {
        if (const auto label = ResolveLabel()) {
            SetLabelText(*label, text);
        }
    }

    uint32_t TextLabel::GetColor() const {
        const auto label = ResolveLabel();
        return label ? label->color : 0xFFFFFFFF;
    }

    void TextLabel::SetColor(int r, int g, int b, int a) {
        const auto clamp = [](int c) {
            return static_cast<uint32_t>(std::clamp(c, 0, 255));
        };
        SetColorPacked((clamp(a) << 24) | (clamp(r) << 16) | (clamp(g) << 8) | clamp(b));
    }

    void TextLabel::SetColorPacked(uint32_t argb) {
        if (const auto label = ResolveLabel()) {
            label->color = argb;
        }
    }

    float TextLabel::GetFontSize() const {
        const auto label = ResolveLabel();
        return label ? label->fontSize : 0.0f;
    }

    void TextLabel::SetFontSize(float size) {
        if (const auto label = ResolveLabel()) {
            SetLabelFontSize(*label, size);
        }
    }

    float TextLabel::GetDrawDistance() const {
        const auto label = ResolveLabel();
        return label ? label->drawDistance : 0.0f;
    }

    void TextLabel::SetDrawDistance(float distance) {
        if (const auto label = ResolveLabel()) {
            SetLabelDrawDistance(label.Self(), *label, distance);
        }
    }

    float TextLabel::GetFadeDistance() const {
        const auto label = ResolveLabel();
        return label ? label->fadeDistance : 0.0f;
    }

    void TextLabel::SetFadeDistance(float distance) {
        if (const auto label = ResolveLabel()) {
            label->fadeDistance = std::max(distance, 0.0f);
        }
    }

    float TextLabel::GetMinDrawDistance() const {
        const auto label = ResolveLabel();
        return label ? label->minDrawDistance : 0.0f;
    }

    void TextLabel::SetMinDrawDistance(float distance) {
        if (const auto label = ResolveLabel()) {
            SetLabelMinDrawDistance(*label, distance);
        }
    }

    float TextLabel::GetMinFadeDistance() const {
        const auto label = ResolveLabel();
        return label ? label->minFadeDistance : 0.0f;
    }

    void TextLabel::SetMinFadeDistance(float distance) {
        if (const auto label = ResolveLabel()) {
            SetLabelMinFadeDistance(*label, distance);
        }
    }

    std::string TextLabel::GetFont() const {
        const auto label = ResolveLabel();
        return label ? label->font : std::string();
    }

    void TextLabel::SetFont(const std::string &family) {
        if (const auto label = ResolveLabel()) {
            label->font = family;
            Utils::StringUtils::TruncateUtf8(label->font, kMaxFontBytes);
        }
    }

    std::string TextLabel::GetAttachBone() const {
        const auto label = ResolveLabel();
        return label ? label->attachBone : std::string();
    }

    uint32_t TextLabel::GetStyle() const {
        const auto label = ResolveLabel();
        return label ? static_cast<uint32_t>(label->style) : 0;
    }

    void TextLabel::SetStyle(uint32_t style) {
        if (const auto label = ResolveLabel()) {
            if (style <= static_cast<uint32_t>(LabelStyle::Box)) {
                Networking::Replication::Entities::ApplyTextLabelStylePreset(*label, static_cast<LabelStyle>(style));
            }
        }
    }

    bool TextLabel::CanAttachTo(uint64_t networkId) const {
        return networkId != _id && Lives(networkId);
    }

    bool TextLabel::AttachTo(uint64_t networkId, const glm::vec3 &offset, const std::string &bone) {
        if (networkId == 0 || networkId == _id) {
            return false;
        }
        // The label and what it is to follow, taken together.
        const auto label = ResolveLabel(networkId);
        if (!label || !label.target) {
            return false;
        }
        std::string name = bone;
        Utils::StringUtils::TruncateUtf8(name, kMaxBoneBytes);
        AttachLabel(*CoreModules::GetReplication(), label.Self(), *label, label.Target(), offset, name);
        _attached.insert(_id);
        return true;
    }

    void TextLabel::Detach() {
        const auto label = ResolveLabel();
        if (!label || label->attachNetworkId == 0) {
            return;
        }
        DetachLabel(*CoreModules::GetReplication(), label.Self(), *label);
        _attached.erase(_id);
    }

    void TextLabel::SetVisibleFor(MafiaNet::PeerGuid guid, bool visible) {
        const auto label = ResolveLabel();
        if (!label) {
            return;
        }
        Networking::Replication::ViewerFilter next = ViewersOf(label.Self());
        std::erase(next.except, guid);
        if (!visible) {
            next.except.push_back(guid);
            if (next.only) {
                std::erase(*next.only, guid);
            }
        }
        else if (next.only && std::find(next.only->begin(), next.only->end(), guid) == next.only->end()) {
            next.only->push_back(guid);
        }
        CoreModules::GetReplication()->SetViewerFilter(label.Self(), next);
    }

    void TextLabel::SetHideForTarget(bool hide) {
        const auto label = ResolveLabelAndTarget();
        if (!label) {
            return;
        }
        label->hideForTarget = hide;
        HideFromTarget(*CoreModules::GetReplication(), label.Self(), *label, label.Target());
    }

    void TextLabel::FollowTargets(Networking::Replication::ReplicationManager &replication) {
        Networking::Replication::World &world = replication.GetWorld();
        std::vector<uint64_t> orphans;
        for (auto it = _attached.begin(); it != _attached.end();) {
            uint64_t target = 0;
            if (const auto entity = world.Read<LabelEntity>(*it)) {
                const auto *label = entity.Get<LabelEntity>();
                target            = label ? label->attachNetworkId : 0;
            }
            if (target == 0) {
                it = _attached.erase(it);
                continue;
            }
            // Both at once: the label is moved to where its target is while neither changes.
            auto [entity, followed] = world.Write<LabelEntity, Framework::Networking::Replication::AnyEntity>(*it, target);
            const auto *label       = entity ? entity.Get<LabelEntity>() : nullptr;
            if (!label || label->attachNetworkId != target) {
                it = _attached.erase(it);
                continue;
            }
            if (!followed) {
                orphans.push_back(*it);
                it = _attached.erase(it);
                continue;
            }
            Follow(replication, entity.Entity(), *label, followed.Entity());
            ++it;
        }
        // A label lives as long as the entity it follows: a name tag must not outstay its player.
        for (const uint64_t label : orphans) {
            world.Destroy(label);
        }
    }

    std::string TextLabel::ToString() const {
        std::ostringstream ss;
        ss << "TextLabel{ id: " << _id << ", text: \"" << GetText() << "\" }";
        return ss.str();
    }

    void TextLabel::Destroy() {
        // Not the label (its edits are flushed when it lets go, after the entity is gone): the entity,
        // held so that the id still names it when it is destroyed.
        if (const auto held = ResolveAs<LabelEntity>()) {
            CoreModules::GetReplication()->GetWorld().Destroy(_id);
        }
    }

    v8pp::class_<TextLabel> &TextLabel::GetClass(v8::Isolate *isolate) {
        return _classes.Get(isolate, [isolate]() {
            Entity::GetClass(isolate);

            auto cls = std::make_unique<v8pp::class_<TextLabel>>(isolate, GetScriptingCatalog(isolate), "TextLabel", "Server-created replicated world-space text label.");
            cls->auto_wrap_objects(true);
            cls->inherit<Entity>()
                .ctor<uint64_t>(v8pp::metadata::docs("void", {v8pp::metadata::param("id", "number", false, "Existing text-label network entity identifier.")}, "Creates a wrapper for an existing text label; use TextLabel.create to spawn one."))
                .function("toString", &TextLabel::ToString, v8pp::metadata::docs("string", {}, "Formats this label for logging and debugging.", "Text containing the label ID and current text."))
                .function("destroy", &TextLabel::Destroy, v8pp::metadata::docs("void", {}, "Destroys this replicated label; stale wrappers no longer resolve afterward."))
                .function("setText", &TextLabel::SetText, v8pp::metadata::docs("void", {v8pp::metadata::param("text", "string", false, "Replacement text replicated to clients; at most 1024 bytes.")}, "Changes the label's displayed text."))
                .function("setFontSize", &TextLabel::SetFontSize, v8pp::metadata::docs("void", {v8pp::metadata::param("size", "number", false, "Font size in pixels, clamped from 1 to 512.")}, "Changes the rendered font size."))
                .function("setDrawDistance", &TextLabel::SetDrawDistance,
                    v8pp::metadata::docs("void", {v8pp::metadata::param("distance", "number", false, "Maximum rendering distance in world units, clamped from 1 to 1000 metres' worth.")}, "Changes how far away clients can render the label."))
                .function("setFadeDistance", &TextLabel::SetFadeDistance,
                    v8pp::metadata::docs("void", {v8pp::metadata::param("distance", "number", false, "Distance in world units where fading starts; 0 starts it at 75% of the draw distance.")}, "Changes where the label starts fading out."))
                .function("setMinDrawDistance", &TextLabel::SetMinDrawDistance,
                    v8pp::metadata::docs("void", {v8pp::metadata::param("distance", "number", false, "World units, clamped from 0 to 1000 metres' worth; 0 draws from the camera out.")},
                        "Changes how close the label stops drawing, so another can take over up close. It is still sent that close, so the swap has no gap; one at or past the draw distance never draws."))
                .function("setMinFadeDistance", &TextLabel::SetMinFadeDistance,
                    v8pp::metadata::docs("void", {v8pp::metadata::param("distance", "number", false, "World units where the label is fully faded in; at or below the min draw distance it appears at once.")}, "Changes how far the label fades in from its min draw distance."))
                .function("setFont", &TextLabel::SetFont,
                    v8pp::metadata::docs("void", {v8pp::metadata::param("family", "string", false, "A family viewers' clients registered with Fonts.register, at most 64 bytes; empty is the game's font.")},
                        "Changes the label's font. A viewer whose client never registered the family sees the game's font."))
                .function("setStyle", &TextLabel::SetStyle, v8pp::metadata::docs("void", {v8pp::metadata::param("style", "number", false, "0 none, 1 shadow, 2 outline, 3 box; unsupported values are ignored.")}, "Resets the outline, shadow and background to a preset."))
                .function("detach", &TextLabel::Detach, v8pp::metadata::docs("void", {}, "Stops following an entity; the label returns to its own position."))
                .property("text", &TextLabel::GetText, v8pp::metadata::property_docs("string", "Current replicated label text."))
                .property("color", &TextLabel::GetColor, v8pp::metadata::property_docs("number", "Current packed ARGB color."))
                .property("fontSize", &TextLabel::GetFontSize, v8pp::metadata::property_docs("number", "Current font size."))
                .property("drawDistance", &TextLabel::GetDrawDistance, v8pp::metadata::property_docs("number", "Current maximum rendering distance in world units."))
                .property("fadeDistance", &TextLabel::GetFadeDistance, v8pp::metadata::property_docs("number", "Distance in world units where fading starts."))
                .property("minDrawDistance", &TextLabel::GetMinDrawDistance, v8pp::metadata::property_docs("number", "Distance in world units up to which the label does not draw."))
                .property("minFadeDistance", &TextLabel::GetMinFadeDistance, v8pp::metadata::property_docs("number", "Distance in world units where the label is fully faded in."))
                .property("font", &TextLabel::GetFont, v8pp::metadata::property_docs("string", "The font family it asks for; empty is the game's font."))
                .property("attachBone", &TextLabel::GetAttachBone, v8pp::metadata::property_docs("string", "The bone or socket of its target it follows; empty follows the entity."))
                .property("style", &TextLabel::GetStyle, v8pp::metadata::property_docs("number", "The preset nearest the current look: 0 none, 1 shadow, 2 outline, 3 box."));

            // setColor accepts either a Color or byte components (r, g, b, a from 0-255), so scripts
            // don't have to hand-pack this API's ARGB layout. Registered as a raw prototype function
            // because v8pp's typed binding can't express the Color|number overload.
            cls->prototype_function(
                "setColor",
                [](const v8::FunctionCallbackInfo<v8::Value> &info) {
                    v8::Isolate *iso = info.GetIsolate();
                    auto *self       = v8pp::class_<TextLabel>::unwrap_object(iso, info.This());
                    if (!self) {
                        return;
                    }
                    if (info.Length() >= 1 && ValueClasses::IsInstance(iso, info[0], ValueClasses::Kind::Color)) {
                        double components[ValueClasses::kMaxComponents];
                        if (ValueClasses::Read(iso, info[0], ValueClasses::Kind::Color, components)) {
                            self->SetColorPacked(Color::FromComponents(components).toARGB());
                        }
                        return;
                    }
                    v8::Local<v8::Context> ctx = iso->GetCurrentContext();
                    const auto num             = [&](int i, int fallback) {
                        return (info.Length() > i && info[i]->IsNumber()) ? info[i]->Int32Value(ctx).FromMaybe(fallback) : fallback;
                    };
                    self->SetColor(num(0, 0), num(1, 0), num(2, 0), num(3, 255));
                },
                v8pp::metadata::docs("void",
                    {v8pp::metadata::param("colorOrR", "Color | number", false, "A Color, or the red byte (0-255) when passing components."), v8pp::metadata::param("g", "number", true, "Green byte (0-255) when passing components."),
                        v8pp::metadata::param("b", "number", true, "Blue byte (0-255) when passing components."), v8pp::metadata::param("a", "number", true, "Alpha byte (0-255) when passing components; defaults to 255.")},
                    "Changes the label's packed ARGB color from a Color or byte components."));

            cls->prototype_function("update", &TextLabel::JS_Update,
                v8pp::metadata::docs("void", {v8pp::metadata::param("options", "TextLabelOptions", false, "Only the keys given change; outline, shadow, background, showTo and hideFrom are replaced whole.")},
                    "Changes any part of the label at once. A bad key throws and changes nothing."));
            cls->prototype_function("attachTo", &TextLabel::JS_AttachTo,
                v8pp::metadata::docs("void",
                    {v8pp::metadata::param("target", "Entity | number", false, "The entity to follow, or its network id."),
                        v8pp::metadata::param("offset", "Vector3 | { x: number; y: number; z: number }", true, "Where to draw relative to it, in world axes; the game decides the reference point (a player's head, say) unless a bone is given."),
                        v8pp::metadata::param("bone", "string | null", true, "A bone or socket of the target to follow every frame, at most 64 bytes; the offset counts from it. Omitted or null follows the entity.")},
                    "Follows another live entity instead of staying at the label's own position. It streams from where the target is, moves into its virtual world and is destroyed with it."));
            cls->prototype_function("getOptions", &TextLabel::JS_GetOptions, v8pp::metadata::docs("TextLabelOptions", {}, "The label's current look and placement, in the shape update() takes. The audience is left out: see getAudience()."));
            cls->prototype_function("getAudience", &TextLabel::JS_GetAudience,
                v8pp::metadata::docs("{ showTo: number[] | null; hideFrom: number[]; hideForTarget: boolean }", {},
                    "Who the label is for, with players as network ids. For reading: a connected player with no avatar right now has no id and is left out, though the label stays as set for them, so passing this to update() would drop them."));
            cls->prototype_function("setVisibleFor", &TextLabel::JS_SetVisibleFor,
                v8pp::metadata::docs("void",
                    {v8pp::metadata::param("player", "Player | number", false, "A connected player, or their network id."),
                        v8pp::metadata::param("visible", "boolean", false, "false adds them to hideFrom and takes them off showTo; true undoes both, adding them to showTo while it is set.")},
                    "Shows or hides the label for one player. A hidden player's client is never sent it; hideForTarget still applies."));
            return cls;
        });
    }

    void TextLabel::RegisterOptionsType(v8::Isolate *isolate) {
        auto &type          = GetScriptingCatalog(isolate).data_type("TextLabelOptions", "A text label's look, placement and audience. Every key is optional; colours are 0xAARRGGBB numbers, \"#RRGGBB[AA]\" strings or Colors.");
        const auto optional = [](const char *name) {
            return v8pp::metadata::type {name, {}, true};
        };
        type.add_property("text", optional("string"), "UTF-8 text, at most 1024 bytes; '\\n' breaks lines.");
        type.add_property("markup", optional("boolean"), "Parse inline tags: {#RRGGBB} / {#RRGGBBAA} colour, {#} back to `color`, {b}{/b}, {i}{/i}, {{ for a brace. Default false.");
        type.add_property("position", optional("Vector3 | { x: number; y: number; z: number }"), "Where the label stands while it is not attached, and returns to when detached.");
        type.add_property("attachTo", optional("Entity | number | null"), "Another live entity to follow, or its network id; null or 0 detaches. The label is destroyed with it.");
        type.add_property("offset", optional("Vector3 | { x: number; y: number; z: number }"), "Relative to the attached entity, in world axes; the game decides the reference point (a player's head, say) unless attachBone names one.");
        type.add_property("attachBone", optional("string | null"),
            "A bone or socket of the attached entity (\"head\", say) that viewers' clients follow every frame, so the label keeps up with sitting, kneeling or riding; offset counts from it. The game resolves the name; for one the target lacks it typically keeps its usual reference point. Empty or null (default) follows the entity. At most 64 bytes. It stays through update(), even one that names another attachTo, and detaching clears it.");
        type.add_property("fontSize", optional("number"), "Pixels, 1-512. Default 16.");
        type.add_property("font", optional("string | null"), "A family viewers' clients registered with Fonts.register; {b} and {i} use its bold and italic faces. Empty or null (default), or a family a viewer's client never registered, is the game's font. At most 64 bytes.");
        type.add_property("sizeMode", optional("\"screen\" | \"world\""), "\"screen\" (default): fontSize pixels at any distance. \"world\": fontSize pixels at one metre on a 1080p view, shrinking with distance.");
        type.add_property("minSize", optional("number"), "World mode: never smaller than this many pixels.");
        type.add_property("maxSize", optional("number"), "World mode: never larger than this many pixels; 0 = no cap.");
        type.add_property("color", optional("number | string | Color"), "Text colour. Default white.");
        type.add_property("opacity", optional("number"), "0-1, multiplies every colour. Default 1.");
        type.add_property("style", optional("\"none\" | \"shadow\" | \"outline\" | \"box\" | number"), "A preset for outline, shadow and background; blocks in the same call refine it.");
        type.add_property("outline", optional("boolean | null | { color?: number | string | Color; width?: number }"), "true is 1 px black; width is at most 4.");
        type.add_property("shadow", optional("boolean | null | { color?: number | string | Color; offsetX?: number; offsetY?: number; blur?: number }"), "A drop shadow; blur (at most 8) is approximated. Default a 1 px shadow.");
        type.add_property("background", optional("boolean | null | { color?: number | string | Color; padding?: number; radius?: number }"), "A plate behind the text; true is translucent black, 4 px padding and radius.");
        type.add_property("align", optional("\"left\" | \"center\" | \"right\""), "How lines align with each other. Default \"center\".");
        type.add_property("anchor", optional("\"center\" | \"bottom\" | \"top\""), "Which part of the text block sits on the point. \"bottom\" grows upward, as a tag over a head.");
        type.add_property("lineSpacing", optional("number"), "Line height as a multiple of the size. Default 1.");
        type.add_property("maxWidth", optional("number"), "Wraps at spaces past this width, in fontSize pixels. 0 (default) never wraps.");
        type.add_property("drawDistance", optional("number"), "World units; the label neither draws nor streams past it. Default 30 metres' worth.");
        type.add_property("fadeDistance", optional("number"), "World units where fading starts; 0 starts at 75% of drawDistance.");
        type.add_property("minDrawDistance", optional("number"), "World units; the label does not draw this close, so a second label can take over up close (a name near, \"Unknown\" far). It is still sent, so the swap has no gap. At or past drawDistance it never draws. Default 0.");
        type.add_property("minFadeDistance", optional("number"),
            "World units where it is fully faded in from minDrawDistance (from the camera when that is 0); at or below minDrawDistance (default) it appears at once. To cross-fade with a label that fades out, set minDrawDistance to its fadeDistance and this to its drawDistance.");
        type.add_property("occlusion", optional("boolean"), "Hidden behind world geometry. Default true.");
        type.add_property("virtualWorld", optional("number"), "The virtual world it lives in while it is not attached, and returns to when detached.");
        type.add_property("showTo", optional("(Player | number)[] | null"),
            "Only these players are sent it; [] is nobody, null (default) everyone. hideFrom wins over it. Lasts for the connection: a player who reconnects is off it until added again. Read back through getAudience().");
        type.add_property("hideFrom", optional("(Player | number)[] | null"), "These players are not sent it; null or [] clears. Lasts for the connection: a player who reconnects sees it again until hidden again. Read back through getAudience().");
        type.add_property("hideForTarget", optional("boolean"), "Not sent to the player it is attached to, as for their own name tag. Default false.");
    }

    void TextLabel::Register(v8::Isolate *isolate, v8::Local<v8::Object> global) {
        v8pp::class_<TextLabel> &cls = GetClass(isolate);
        RegisterOptionsType(isolate);
        auto ctx = isolate->GetCurrentContext();

        auto ctorFn = cls.js_function_template()->GetFunction(ctx).ToLocalChecked();

        cls.static_function(ctorFn, "create", &TextLabel::JS_Create,
            v8pp::metadata::docs("TextLabel",
                {
                    v8pp::metadata::param("x", "number", false, "World-space X coordinate."),
                    v8pp::metadata::param("y", "number", false, "World-space Y coordinate."),
                    v8pp::metadata::param("z", "number", false, "World-space Z coordinate."),
                    v8pp::metadata::param("text", "string", false, "Initial displayed text."),
                    v8pp::metadata::param("fontSizeOrOptions", "number | TextLabelOptions", true, "Look and placement, or (the older form) the font size from 1 to 512."),
                    v8pp::metadata::param("drawDistance", "number", true, "Older form only: the draw distance in world units."),
                    v8pp::metadata::param("virtualWorld", "number", true, "Older form only: the virtual-world identifier."),
                },
                "Creates and replicates a world-space text label, up to the server-wide limit of 512. A bad option throws and creates nothing.", "Handle for the newly created label."));
        cls.publish(global, ctorFn);
    }

    void TextLabel::JS_Create(const v8::FunctionCallbackInfo<v8::Value> &info) {
        v8::Isolate *isolate = info.GetIsolate();
        v8::HandleScope hs(isolate);

        if (info.Length() < 4 || !info[0]->IsNumber() || !info[1]->IsNumber() || !info[2]->IsNumber() || !info[3]->IsString()) {
            ThrowTypeError(isolate, "TextLabel.create: expected (x, y, z, text, fontSize? | options?, drawDistance?, virtualWorld?)");
            return;
        }

        // Options are checked before anything exists, so a bad one leaves nothing half-made.
        Options options;
        const bool withOptions = info.Length() >= 5 && info[4]->IsObject() && !info[4]->IsArray();
        if (withOptions && (!ParseOptions(isolate, info[4].As<v8::Object>(), _unitsPerMetre, options) || !CheckSizes(isolate, options, nullptr))) {
            return;
        }

        auto *replication = CoreModules::GetReplication();
        if (!replication) {
            isolate->ThrowException(v8::Exception::Error(v8pp::to_v8(isolate, "TextLabel.create: replication unavailable")));
            return;
        }

        if (!CheckTarget(isolate, options, nullptr) || !CheckViewers(isolate, *replication, options)) {
            return;
        }

        Networking::Replication::World &world = replication->GetWorld();
        if (world.Count<LabelEntity>() >= static_cast<size_t>(kMaxLabels)) {
            isolate->ThrowException(v8::Exception::Error(v8pp::to_v8(isolate, "TextLabel.create: label limit reached")));
            return;
        }

        uint64_t id = 0;
        {
            // Held by its creator until it has its place and text.
            Networking::Replication::Ref<LabelEntity> created = world.Create<LabelEntity>();
            if (!created) {
                isolate->ThrowException(v8::Exception::Error(v8pp::to_v8(isolate, "TextLabel.create: failed to create entity (type not registered?)")));
                return;
            }
            const flecs::entity self = created.Entity();
            const glm::vec3 position(static_cast<float>(v8pp::from_v8<double>(isolate, info[0])), static_cast<float>(v8pp::from_v8<double>(isolate, info[1])), static_cast<float>(v8pp::from_v8<double>(isolate, info[2])));
            created.Modify<LabelEntity>([&](LabelEntity &label) {
                label.position = position;
                SetLabelText(label, v8pp::from_v8<std::string>(isolate, info[3]));
                SetLabelDrawDistance(self, label, kDefaultMetres * _unitsPerMetre);
            });
            SetPositionOf(self, position);
            id = created.Id();
        }

        auto wrapped = Entity::Wrap<TextLabel>(isolate, id);
        auto *handle = v8pp::class_<TextLabel>::unwrap_object(isolate, wrapped);

        if (withOptions) {
            // With the entity the options attach it to, which cannot be asked for while the label
            // alone is held.
            const uint64_t target = options.attachTo.value_or(0);
            if (const auto label = handle->ResolveLabel(target)) {
                ApplyOptions(*replication, label.Self(), *label, label.Target(), options);
                if (label->attachNetworkId != 0) {
                    _attached.insert(id);
                }
            }
        }
        else {
            if (info.Length() >= 5 && info[4]->IsNumber()) {
                handle->SetFontSize(static_cast<float>(v8pp::from_v8<double>(isolate, info[4])));
            }
            if (info.Length() >= 6 && info[5]->IsNumber()) {
                handle->SetDrawDistance(static_cast<float>(v8pp::from_v8<double>(isolate, info[5])));
            }
            if (info.Length() >= 7 && info[6]->IsNumber()) {
                handle->SetVirtualWorld(static_cast<uint32_t>(v8pp::from_v8<double>(isolate, info[6])));
            }
        }

        info.GetReturnValue().Set(wrapped);
    }

    void TextLabel::JS_Update(const v8::FunctionCallbackInfo<v8::Value> &info) {
        v8::Isolate *isolate = info.GetIsolate();
        auto *self           = v8pp::class_<TextLabel>::unwrap_object(isolate, info.This());
        if (!self || !self->ResolveLabel()) {
            return;
        }
        if (info.Length() < 1 || !info[0]->IsObject() || info[0]->IsArray()) {
            Fail(isolate, "update expects an options object");
            return;
        }
        Options options;
        if (!ParseOptions(isolate, info[0].As<v8::Object>(), _unitsPerMetre, options)) {
            return;
        }
        // Parsing ran the options' getters, which can destroy the label; look it up only now. The
        // checks ask the world for other entities, so each holds the label no longer than it needs.
        const bool lives = static_cast<bool>(self->ResolveLabel());
        if (!lives || !CheckTarget(isolate, options, self)) {
            return;
        }
        uint64_t followed = 0;
        {
            const auto label = self->ResolveLabel();
            if (!label || !CheckSizes(isolate, options, label.label)) {
                return;
            }
            followed = label->attachNetworkId;
        }
        auto *replication = CoreModules::GetReplication();
        if (!CheckViewers(isolate, *replication, options)) {
            return;
        }
        // With the entity it follows once the options are in.
        const uint64_t target = options.attachTo.value_or(followed);
        if (const auto label = self->ResolveLabel(target)) {
            ApplyOptions(*replication, label.Self(), *label, label.Target(), options);
            if (label->attachNetworkId != 0) {
                _attached.insert(self->GetId());
            }
            else {
                _attached.erase(self->GetId());
            }
        }
    }

    void TextLabel::JS_SetVisibleFor(const v8::FunctionCallbackInfo<v8::Value> &info) {
        v8::Isolate *isolate = info.GetIsolate();
        auto *self           = v8pp::class_<TextLabel>::unwrap_object(isolate, info.This());
        if (!self || !self->ResolveLabel()) {
            return;
        }
        if (info.Length() < 2 || !info[1]->IsBoolean()) {
            Fail(isolate, "setVisibleFor expects (player, visible)");
            return;
        }
        const auto player       = PlayerId(isolate, info[0], "player");
        MafiaNet::PeerGuid guid = MafiaNet::UNASSIGNED_PEER_GUID;
        if (!player || !ResolvePlayer(isolate, *CoreModules::GetReplication(), *player, "setVisibleFor", guid)) {
            return;
        }
        self->SetVisibleFor(guid, info[1]->BooleanValue(isolate));
    }

    void TextLabel::JS_AttachTo(const v8::FunctionCallbackInfo<v8::Value> &info) {
        v8::Isolate *isolate = info.GetIsolate();
        auto *self           = v8pp::class_<TextLabel>::unwrap_object(isolate, info.This());
        if (!self || !self->ResolveLabel()) {
            return;
        }
        const auto target = Target(isolate, info.Length() > 0 ? info[0] : v8::Undefined(isolate).As<v8::Value>(), "target");
        if (!target) {
            return;
        }
        std::optional<glm::vec3> offset = glm::vec3(0.0f);
        if (info.Length() > 1 && !info[1]->IsUndefined()) {
            offset = Vec3(isolate, info[1], "offset");
            if (!offset) {
                return;
            }
        }
        std::optional<std::string> bone = std::string();
        if (info.Length() > 2 && !info[2]->IsUndefined()) {
            bone = BoneName(isolate, info[2], "bone");
            if (!bone) {
                return;
            }
        }
        if (*target == 0) {
            self->Detach();
        }
        else if (!self->AttachTo(*target, *offset, *bone)) {
            Fail(isolate, "attachTo must be another live entity");
        }
    }

    void TextLabel::JS_GetOptions(const v8::FunctionCallbackInfo<v8::Value> &info) {
        v8::Isolate *isolate = info.GetIsolate();
        auto *self           = v8pp::class_<TextLabel>::unwrap_object(isolate, info.This());
        const auto label     = self ? self->ResolveLabel() : HeldLabel();
        if (!label) {
            info.GetReturnValue().SetNull();
            return;
        }
        info.GetReturnValue().Set(OptionsObject(isolate, *label, label->attachNetworkId != 0 ? label->ownVirtualWorld : VirtualWorldOf(label.Self())));
    }

    void TextLabel::JS_GetAudience(const v8::FunctionCallbackInfo<v8::Value> &info) {
        v8::Isolate *isolate = info.GetIsolate();
        auto *self           = v8pp::class_<TextLabel>::unwrap_object(isolate, info.This());
        const auto label     = self ? self->ResolveLabel() : HeldLabel();
        if (!label) {
            info.GetReturnValue().SetNull();
            return;
        }
        info.GetReturnValue().Set(AudienceObject(isolate, *CoreModules::GetReplication(), label.Self(), *label));
    }

    void TextLabel::UnregisterIsolate(v8::Isolate *isolate) {
        _classes.Unregister(isolate);
    }
} // namespace Framework::Scripting::Builtins
