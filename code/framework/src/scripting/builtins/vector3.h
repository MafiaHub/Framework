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
     * The C++ side of the script class Vector3 (value_classes.h): wraps glm::vec3.
     * A script's Vector3 is a script object; this is the copy v8pp makes of it for a
     * bound function, and what such a function returns to be made into one.
     */
    class Vector3 final {
      public:
        Vector3(): _vec(0.0f) {}
        Vector3(float x, float y, float z): _vec(x, y, z) {}
        Vector3(const glm::vec3 &v): _vec(v) {}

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
        float getZ() const {
            return _vec.z;
        }
        void setZ(float v) {
            _vec.z = v;
        }
        float getLength() const {
            return glm::length(_vec);
        }
        float getLengthSquared() const {
            return glm::dot(_vec, _vec);
        }

        // Mutable methods (modify in place, return this for chaining)
        Vector3 &add(const Vector3 &other) {
            _vec += other._vec;
            return *this;
        }
        Vector3 &sub(const Vector3 &other) {
            _vec -= other._vec;
            return *this;
        }
        Vector3 &mul(float scalar) {
            _vec *= scalar;
            return *this;
        }
        Vector3 &div(float scalar) {
            _vec /= scalar;
            return *this;
        }
        Vector3 &cross(const Vector3 &other) {
            _vec = glm::cross(_vec, other._vec);
            return *this;
        }
        Vector3 &normalize();
        Vector3 &lerp(const Vector3 &target, float t) {
            _vec = glm::mix(_vec, target._vec, t);
            return *this;
        }
        Vector3 &set(float x, float y, float z) {
            _vec.x = x;
            _vec.y = y;
            _vec.z = z;
            return *this;
        }

        // Non-mutating methods
        float dot(const Vector3 &other) const {
            return glm::dot(_vec, other._vec);
        }
        float distance(const Vector3 &other) const {
            return glm::distance(_vec, other._vec);
        }
        Vector3 clone() const {
            return Vector3(_vec);
        }
        std::string toString() const;

        // Static factory methods
        static Vector3 zero() {
            return Vector3(0, 0, 0);
        }
        static Vector3 one() {
            return Vector3(1, 1, 1);
        }
        static Vector3 up() {
            return Vector3(0, 1, 0);
        }
        static Vector3 forward() {
            return Vector3(0, 0, 1);
        }
        static Vector3 right() {
            return Vector3(1, 0, 0);
        }

        // Access underlying GLM type
        const glm::vec3 &vec() const {
            return _vec;
        }

        // Script side
        // From what ValueClasses::Read gives, in its order.
        static Vector3 FromComponents(const double *components) {
            return Vector3(static_cast<float>(components[0]), static_cast<float>(components[1]), static_cast<float>(components[2]));
        }

        // The script class is ValueClasses'; this publishes it on `global`.
        static void Register(v8::Isolate *isolate, v8::Local<v8::Object> global);
        // What the generated type declarations say of the class.
        static void Declare(v8pp::metadata::registry &catalog);
        static v8::Local<v8::Object> NewInstance(v8::Isolate *isolate, const glm::vec3 &value);

      private:
        glm::vec3 _vec;
    };

} // namespace Framework::Scripting::Builtins

namespace v8pp {
    // By value: a script's Vector3 is a script object, and this type its C++ copy.
    template <>
    struct convert<Framework::Scripting::Builtins::Vector3> {
        using from_type = Framework::Scripting::Builtins::Vector3;
        using to_type   = v8::Local<v8::Object>;

        static bool is_valid(v8::Isolate *isolate, v8::Local<v8::Value> value) {
            return Framework::Scripting::Builtins::ValueClasses::IsInstance(isolate, value, Framework::Scripting::Builtins::ValueClasses::Kind::Vector3);
        }

        static from_type from_v8(v8::Isolate *isolate, v8::Local<v8::Value> value) {
            double components[3];
            Framework::Scripting::Builtins::ValueClasses::ReadOrThrow(isolate, value, Framework::Scripting::Builtins::ValueClasses::Kind::Vector3, components);
            return from_type::FromComponents(components);
        }

        static to_type to_v8(v8::Isolate *isolate, const Framework::Scripting::Builtins::Vector3 &value) {
            return Framework::Scripting::Builtins::Vector3::NewInstance(isolate, value.vec());
        }
    };

    template <>
    struct is_wrapped_class<Framework::Scripting::Builtins::Vector3>: std::false_type {};

    // No v8pp class: one that asks for it is told at compile time, not by v8pp's exception at run time.
    template <typename Traits>
    class class_<Framework::Scripting::Builtins::Vector3, Traits> final {
        static_assert(std::is_void_v<Traits>, "Vector3 is a script class, not a v8pp one: read one with ValueClasses::Read and make one with Vector3::NewInstance");
    };
} // namespace v8pp
