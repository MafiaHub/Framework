/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "value_classes.h"

#include <cstdint>
#include <glm/glm.hpp>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <v8pp/convert.hpp>
#include <v8pp/metadata.hpp>

namespace Framework::Scripting::Builtins {

    /**
     * The C++ side of the script class Color (value_classes.h): wraps glm::vec4 for RGBA colors.
     * A script's Color is a script object; this is the copy v8pp makes of it for a
     * bound function, and what such a function returns to be made into one.
     * Components are stored as floats in range [0, 1].
     */
    class Color final {
      public:
        Color(): _color(1.0f) {}
        // v8pp treats std::optional parameters as JS-optional. Keep the C++
        // default (std::nullopt -> 1.0f) so existing callers writing
        // Color(r,g,b) and Color(r,g,b,a) both compile unchanged.
        Color(float r, float g, float b, std::optional<float> a = std::nullopt): _color(r, g, b, a.value_or(1.0f)) {}
        Color(const glm::vec4 &c): _color(c) {}

        // Property accessors
        float getR() const {
            return _color.r;
        }
        void setR(float v) {
            _color.r = v;
        }
        float getG() const {
            return _color.g;
        }
        void setG(float v) {
            _color.g = v;
        }
        float getB() const {
            return _color.b;
        }
        void setB(float v) {
            _color.b = v;
        }
        float getA() const {
            return _color.a;
        }
        void setA(float v) {
            _color.a = v;
        }

        // Mutable methods (modify in place, return this for chaining)
        Color &lerp(const Color &target, float t) {
            _color = glm::mix(_color, target._color, t);
            return *this;
        }
        Color &set(float r, float g, float b, std::optional<float> a = std::nullopt) {
            _color.r = r;
            _color.g = g;
            _color.b = b;
            _color.a = a.value_or(1.0f);
            return *this;
        }

        // Non-mutating methods
        Color clone() const {
            return Color(_color);
        }
        std::string toHex(std::optional<bool> includeAlpha = std::nullopt) const;
        std::string toString() const;

        // Static factory methods
        static Color fromHex(std::string_view hex);
        static Color fromRGB(float r, float g, float b, std::optional<float> a = std::nullopt);
        static Color white() {
            return Color(1.0f, 1.0f, 1.0f, 1.0f);
        }
        static Color black() {
            return Color(0.0f, 0.0f, 0.0f, 1.0f);
        }
        static Color red() {
            return Color(1.0f, 0.0f, 0.0f, 1.0f);
        }
        static Color green() {
            return Color(0.0f, 1.0f, 0.0f, 1.0f);
        }
        static Color blue() {
            return Color(0.0f, 0.0f, 1.0f, 1.0f);
        }
        static Color yellow() {
            return Color(1.0f, 1.0f, 0.0f, 1.0f);
        }
        static Color cyan() {
            return Color(0.0f, 1.0f, 1.0f, 1.0f);
        }
        static Color magenta() {
            return Color(1.0f, 0.0f, 1.0f, 1.0f);
        }
        static Color transparent() {
            return Color(0.0f, 0.0f, 0.0f, 0.0f);
        }

        // Access underlying GLM type
        const glm::vec4 &vec() const {
            return _color;
        }

        // Pack into the two integer layouts the packed-int APIs use (bytes clamped
        // to 0-255). Chat wants RGBA; TextLabel wants ARGB. See README "Color
        // representations".
        uint32_t toRGBA() const; // 0xRRGGBBAA
        uint32_t toARGB() const; // 0xAARRGGBB

        // Script side
        // From what ValueClasses::Read gives, in its order.
        static Color FromComponents(const double *components) {
            return Color(static_cast<float>(components[0]), static_cast<float>(components[1]), static_cast<float>(components[2]), static_cast<float>(components[3]));
        }

        // The script class is ValueClasses'; this publishes it on `global`.
        static void Register(v8::Isolate *isolate, v8::Local<v8::Object> global);
        // What the generated type declarations say of the class.
        static void Declare(v8pp::metadata::registry &catalog);
        // Wrap a native color as a JS Color, so C++ (e.g. the native SDK) can return
        // one to script. Mirrors Vector3/Quaternion::NewInstance.
        static v8::Local<v8::Object> NewInstance(v8::Isolate *isolate, const glm::vec4 &value);

      private:
        glm::vec4 _color;
    };

} // namespace Framework::Scripting::Builtins

namespace v8pp {
    // By value: a script's Color is a script object, and this type its C++ copy.
    template <>
    struct convert<Framework::Scripting::Builtins::Color> {
        using from_type = Framework::Scripting::Builtins::Color;
        using to_type   = v8::Local<v8::Object>;

        static bool is_valid(v8::Isolate *isolate, v8::Local<v8::Value> value) {
            return Framework::Scripting::Builtins::ValueClasses::IsInstance(isolate, value, Framework::Scripting::Builtins::ValueClasses::Kind::Color);
        }

        static from_type from_v8(v8::Isolate *isolate, v8::Local<v8::Value> value) {
            double components[4];
            Framework::Scripting::Builtins::ValueClasses::ReadOrThrow(isolate, value, Framework::Scripting::Builtins::ValueClasses::Kind::Color, components);
            return from_type::FromComponents(components);
        }

        static to_type to_v8(v8::Isolate *isolate, const Framework::Scripting::Builtins::Color &value) {
            return Framework::Scripting::Builtins::Color::NewInstance(isolate, value.vec());
        }
    };

    template <>
    struct is_wrapped_class<Framework::Scripting::Builtins::Color>: std::false_type {};

    // No v8pp class: one that asks for it is told at compile time, not by v8pp's exception at run time.
    template <typename Traits>
    class class_<Framework::Scripting::Builtins::Color, Traits> final {
        static_assert(std::is_void_v<Traits>, "Color is a script class, not a v8pp one: read one with ValueClasses::Read and make one with Color::NewInstance");
    };
} // namespace v8pp
