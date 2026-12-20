/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "value_classes.h"

#include <type_traits>
#include <v8pp/convert.hpp>
#include <v8pp/metadata.hpp>

#define GLM_ENABLE_EXPERIMENTAL
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>

#include <memory>
#include <string>

namespace Framework::Scripting::Builtins {

    // Forward declaration
    class Vector3;

    /**
     * The C++ side of the script class Quaternion (value_classes.h): wraps glm::quat.
     * A script's Quaternion is a script object; this is the copy v8pp makes of it for a
     * bound function, and what such a function returns to be made into one.
     * Uses (w, x, y, z) order internally matching GLM.
     */
    class Quaternion final {
      public:
        Quaternion(): _quat(1.0f, 0.0f, 0.0f, 0.0f) {}
        Quaternion(float w, float x, float y, float z): _quat(w, x, y, z) {}
        Quaternion(const glm::quat &q): _quat(q) {}

        // Property accessors
        float getW() const {
            return _quat.w;
        }
        void setW(float v) {
            _quat.w = v;
        }
        float getX() const {
            return _quat.x;
        }
        void setX(float v) {
            _quat.x = v;
        }
        float getY() const {
            return _quat.y;
        }
        void setY(float v) {
            _quat.y = v;
        }
        float getZ() const {
            return _quat.z;
        }
        void setZ(float v) {
            _quat.z = v;
        }

        // Mutable methods (modify in place, return this for chaining)
        Quaternion &multiply(const Quaternion &other) {
            _quat = _quat * other._quat;
            return *this;
        }
        // A zero (degenerate) quaternion has no direction to normalize toward, so it
        // collapses to the identity rotation rather than producing NaNs.
        Quaternion &normalize() {
            _quat = (glm::dot(_quat, _quat) > 0.0f) ? glm::normalize(_quat) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            return *this;
        }
        Quaternion &slerp(const Quaternion &target, float t) {
            _quat = glm::slerp(_quat, target._quat, t);
            return *this;
        }
        Quaternion &set(float w, float x, float y, float z) {
            _quat.w = w;
            _quat.x = x;
            _quat.y = y;
            _quat.z = z;
            return *this;
        }

        // Read-only magnitude, mirroring Vector length/lengthSquared. A unit
        // quaternion has length 1; the squared form avoids the square root.
        float getLength() const {
            return glm::length(_quat);
        }
        float getLengthSquared() const {
            return glm::dot(_quat, _quat);
        }

        // Non-mutating methods
        Quaternion conjugate() const {
            return Quaternion(glm::conjugate(_quat));
        }
        Quaternion inverse() const {
            return Quaternion(glm::inverse(_quat));
        }
        float dot(const Quaternion &other) const {
            return glm::dot(_quat, other._quat);
        }
        Vector3 rotateVector(const Vector3 &v) const;
        Vector3 toEuler() const;
        Quaternion clone() const {
            return Quaternion(_quat);
        }
        std::string toString() const;

        // Static factory methods
        static Quaternion identity() {
            return Quaternion(1.0f, 0.0f, 0.0f, 0.0f);
        }
        static Quaternion fromEuler(float pitch, float yaw, float roll);
        static Quaternion fromAxisAngle(const Vector3 &axis, float angle);

        // Access underlying GLM type
        const glm::quat &quat() const {
            return _quat;
        }

        // Script side
        // From what ValueClasses::Read gives, in its order.
        static Quaternion FromComponents(const double *components) {
            return Quaternion(static_cast<float>(components[0]), static_cast<float>(components[1]), static_cast<float>(components[2]), static_cast<float>(components[3]));
        }

        // The script class is ValueClasses'; this publishes it on `global`.
        static void Register(v8::Isolate *isolate, v8::Local<v8::Object> global);
        // What the generated type declarations say of the class.
        static void Declare(v8pp::metadata::registry &catalog);
        static v8::Local<v8::Object> NewInstance(v8::Isolate *isolate, const glm::quat &value);

      private:
        glm::quat _quat;
    };

} // namespace Framework::Scripting::Builtins

namespace v8pp {
    // By value: a script's Quaternion is a script object, and this type its C++ copy.
    template <>
    struct convert<Framework::Scripting::Builtins::Quaternion> {
        using from_type = Framework::Scripting::Builtins::Quaternion;
        using to_type   = v8::Local<v8::Object>;

        static bool is_valid(v8::Isolate *isolate, v8::Local<v8::Value> value) {
            return Framework::Scripting::Builtins::ValueClasses::IsInstance(isolate, value, Framework::Scripting::Builtins::ValueClasses::Kind::Quaternion);
        }

        static from_type from_v8(v8::Isolate *isolate, v8::Local<v8::Value> value) {
            double components[4];
            Framework::Scripting::Builtins::ValueClasses::ReadOrThrow(isolate, value, Framework::Scripting::Builtins::ValueClasses::Kind::Quaternion, components);
            return from_type::FromComponents(components);
        }

        static to_type to_v8(v8::Isolate *isolate, const Framework::Scripting::Builtins::Quaternion &value) {
            return Framework::Scripting::Builtins::Quaternion::NewInstance(isolate, value.quat());
        }
    };

    template <>
    struct is_wrapped_class<Framework::Scripting::Builtins::Quaternion>: std::false_type {};

    // No v8pp class: one that asks for it is told at compile time, not by v8pp's exception at run time.
    template <typename Traits>
    class class_<Framework::Scripting::Builtins::Quaternion, Traits> final {
        static_assert(std::is_void_v<Traits>, "Quaternion is a script class, not a v8pp one: read one with ValueClasses::Read and make one with Quaternion::NewInstance");
    };
} // namespace v8pp
