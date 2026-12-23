/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "value_classes.h"

#include <glm/glm.hpp>
#include <memory>
#include <string>
#include <type_traits>
#include <v8pp/convert.hpp>
#include <v8pp/metadata.hpp>

namespace Framework::Scripting::Builtins {

    /**
     * The C++ side of the script class Vector2 (value_classes.h): wraps glm::vec2.
     * A script's Vector2 is a script object; this is the copy v8pp makes of it for a
     * bound function, and what such a function returns to be made into one.
     */
    class Vector2 final {
      public:
        Vector2(): _vec(0.0f) {}
        Vector2(float x, float y): _vec(x, y) {}
        Vector2(const glm::vec2 &v): _vec(v) {}

        // Property accessors
        float getX() const {
            return _vec.x;
        }
        void setX(float v) {
            _vec.x = v;
        }
        float getY() const {
            return _vec.y;
        }
        void setY(float v) {
            _vec.y = v;
        }
        float getLength() const {
            return glm::length(_vec);
        }
        float getLengthSquared() const {
            return glm::dot(_vec, _vec);
        }

        // Mutable methods (modify in place, return this for chaining)
        Vector2 &add(const Vector2 &other) {
            _vec += other._vec;
            return *this;
        }
        Vector2 &sub(const Vector2 &other) {
            _vec -= other._vec;
            return *this;
        }
        Vector2 &mul(float scalar) {
            _vec *= scalar;
            return *this;
        }
        Vector2 &div(float scalar) {
            _vec /= scalar;
            return *this;
        }
        Vector2 &normalize();
        Vector2 &lerp(const Vector2 &target, float t) {
            _vec = glm::mix(_vec, target._vec, t);
            return *this;
        }
        Vector2 &set(float x, float y) {
            _vec.x = x;
            _vec.y = y;
            return *this;
        }

        // Non-mutating methods
        float dot(const Vector2 &other) const {
            return glm::dot(_vec, other._vec);
        }
        float distance(const Vector2 &other) const {
            return glm::distance(_vec, other._vec);
        }
        Vector2 clone() const {
            return Vector2(_vec);
        }
        std::string toString() const;

        // Static factory methods
        static Vector2 zero() {
            return Vector2(0, 0);
        }
        static Vector2 one() {
            return Vector2(1, 1);
        }

        // Access underlying GLM type
        const glm::vec2 &vec() const {
            return _vec;
        }

        // Script side
        // From what ValueClasses::Read gives, in its order.
        static Vector2 FromComponents(const double *components) {
            return Vector2(static_cast<float>(components[0]), static_cast<float>(components[1]));
        }

        // The script class is ValueClasses'; this publishes it on `global`.
        static void Register(v8::Isolate *isolate, v8::Local<v8::Object> global);
        // What the generated type declarations say of the class.
        static void Declare(v8pp::metadata::registry &catalog);
        static v8::Local<v8::Object> NewInstance(v8::Isolate *isolate, const glm::vec2 &value);

      private:
        glm::vec2 _vec;
    };

} // namespace Framework::Scripting::Builtins

namespace v8pp {
    // By value: a script's Vector2 is a script object, and this type its C++ copy.
    template <>
    struct convert<Framework::Scripting::Builtins::Vector2> {
        using from_type = Framework::Scripting::Builtins::Vector2;
        using to_type   = v8::Local<v8::Object>;

        static bool is_valid(v8::Isolate *isolate, v8::Local<v8::Value> value) {
            return Framework::Scripting::Builtins::ValueClasses::IsInstance(isolate, value, Framework::Scripting::Builtins::ValueClasses::Kind::Vector2);
        }

        static from_type from_v8(v8::Isolate *isolate, v8::Local<v8::Value> value) {
            double components[2];
            Framework::Scripting::Builtins::ValueClasses::ReadOrThrow(isolate, value, Framework::Scripting::Builtins::ValueClasses::Kind::Vector2, components);
            return from_type::FromComponents(components);
        }

        static to_type to_v8(v8::Isolate *isolate, const Framework::Scripting::Builtins::Vector2 &value) {
            return Framework::Scripting::Builtins::Vector2::NewInstance(isolate, value.vec());
        }
    };

    template <>
    struct is_wrapped_class<Framework::Scripting::Builtins::Vector2>: std::false_type {};

    // No v8pp class: one that asks for it is told at compile time, not by v8pp's exception at run time.
    template <typename Traits>
    class class_<Framework::Scripting::Builtins::Vector2, Traits> final {
        static_assert(std::is_void_v<Traits>, "Vector2 is a script class, not a v8pp one: read one with ValueClasses::Read and make one with Vector2::NewInstance");
    };
} // namespace v8pp
