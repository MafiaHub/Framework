/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "quaternion.h"
#include "../scripting_catalog.h"
#include "vector3.h"

#include <sstream>

namespace Framework::Scripting::Builtins {

    Vector3 Quaternion::rotateVector(const Vector3 &v) const {
        glm::vec3 result = _quat * v.vec();
        return Vector3(result);
    }

    Vector3 Quaternion::toEuler() const {
        glm::vec3 euler = glm::eulerAngles(_quat);
        return Vector3(euler.x, euler.y, euler.z);
    }

    std::string Quaternion::toString() const {
        std::ostringstream ss;
        ss << "Quaternion(" << _quat.w << ", " << _quat.x << ", " << _quat.y << ", " << _quat.z << ")";
        return ss.str();
    }

    Quaternion Quaternion::fromEuler(float pitch, float yaw, float roll) {
        return Quaternion(glm::quat(glm::vec3(pitch, yaw, roll)));
    }

    Quaternion Quaternion::fromAxisAngle(const Vector3 &axis, float angle) {
        float lengthSq = glm::dot(axis.vec(), axis.vec());
        if (lengthSq < 1e-12f) {
            return Quaternion::identity();
        }
        glm::vec3 normalizedAxis = axis.vec() / std::sqrt(lengthSq);
        return Quaternion(glm::angleAxis(angle, normalizedAxis));
    }

    void Quaternion::Declare(v8pp::metadata::registry &catalog) {
        v8pp::metadata::symbol &symbol = catalog.constructor("Quaternion", "Mutable quaternion for three-dimensional rotations. Components are scalar-first (w, x, y, z), matching GLM — not the x, y, z, w order some libraries use.");
        symbol.constructor =
            v8pp::metadata::function_of<void (*)(float, float, float, float)>("constructor", v8pp::metadata::docs("void",
                                                                                                 {
                                                                                                     v8pp::metadata::param("w", "number", false, "Initial scalar component (comes first — this is not x, y, z, w order)."),
                                                                                                     v8pp::metadata::param("x", "number", false, "Initial X imaginary component."),
                                                                                                     v8pp::metadata::param("y", "number", false, "Initial Y imaginary component."),
                                                                                                     v8pp::metadata::param("z", "number", false, "Initial Z imaginary component."),
                                                                                                 },
                                                                                                 "Creates a quaternion in scalar-first w, x, y, z component order. Watch the trap: the scalar w is the first argument, unlike the x, y, z, w order used by some other libraries."));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("mul",
            v8pp::metadata::docs("this", {v8pp::metadata::param("other", "Quaternion", false, "Rotation composed after this quaternion.")}, "Composes this rotation with another quaternion in place.", "This mutated quaternion for chaining.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("normalize", v8pp::metadata::docs("this", {}, "Normalizes this quaternion in place; a zero quaternion becomes the identity rotation instead of NaN.", "This unit quaternion for chaining.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("conjugate", v8pp::metadata::docs("Quaternion", {}, "Computes the conjugate without changing this quaternion.", "New conjugated quaternion.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("inverse", v8pp::metadata::docs("Quaternion", {}, "Computes the inverse rotation without changing this quaternion.", "New inverse quaternion.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("slerp",
            v8pp::metadata::docs("this", {v8pp::metadata::param("target", "Quaternion", false, "Destination rotation."), v8pp::metadata::param("t", "number", false, "Interpolation factor; 0 keeps the current rotation and 1 reaches target.")},
                "Spherically interpolates this quaternion toward a target in place.", "This mutated quaternion for chaining.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("dot", v8pp::metadata::docs("number", {v8pp::metadata::param("other", "Quaternion", false, "Quaternion used for the dot product.")}, "Computes the quaternion dot product.", "Scalar dot product.")));
        symbol.record(
            v8pp::metadata::function_of<v8::FunctionCallback>("rotateVector", v8pp::metadata::docs("Vector3", {v8pp::metadata::param("vector", "Vector3", false, "Vector to rotate.")}, "Applies this rotation to a vector without mutating either value.", "New rotated vector.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("toEuler", v8pp::metadata::docs("Vector3", {}, "Converts this rotation to Euler angles in radians.", "Pitch, yaw, and roll as a Vector3.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("set", v8pp::metadata::docs("this",
                                                                                   {v8pp::metadata::param("w", "number", false, "Replacement scalar component."), v8pp::metadata::param("x", "number", false, "Replacement X imaginary component."),
                                                                                       v8pp::metadata::param("y", "number", false, "Replacement Y imaginary component."), v8pp::metadata::param("z", "number", false, "Replacement Z imaginary component.")},
                                                                                   "Replaces all quaternion components in place.", "This mutated quaternion for chaining.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("clone", v8pp::metadata::docs("Quaternion", {}, "Creates an independent copy of this quaternion.", "New quaternion with the same components.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("toString", v8pp::metadata::docs("string", {}, "Formats this quaternion for logging and debugging.", "Text in Quaternion(w, x, y, z) form.")));
        symbol.add_property("w", std::string("number"), "Mutable scalar component.", false);
        symbol.add_property("x", std::string("number"), "Mutable X imaginary component.", false);
        symbol.add_property("y", std::string("number"), "Mutable Y imaginary component.", false);
        symbol.add_property("z", std::string("number"), "Mutable Z imaginary component.", false);
        symbol.add_property("length", std::string("number"), "Read-only magnitude (norm) of this quaternion; 1 for a unit rotation.", true);
        symbol.add_property("lengthSquared", std::string("number"), "Read-only squared magnitude, avoiding a square-root calculation.", true);
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("toJSON", v8pp::metadata::docs("{ w: number; x: number; y: number; z: number }", {}, "Converts this quaternion to a plain object for JSON.stringify.", "Object containing the current components.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("identity", v8pp::metadata::docs("Quaternion", {}, "Creates the identity rotation.", "New Quaternion(1, 0, 0, 0)."), true));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("fromEuler",
            v8pp::metadata::docs("Quaternion", {v8pp::metadata::param("pitch", "number", false, "Pitch angle in radians."), v8pp::metadata::param("yaw", "number", false, "Yaw angle in radians."), v8pp::metadata::param("roll", "number", false, "Roll angle in radians.")},
                "Creates a rotation from Euler angles.", "New rotation quaternion."),
            true));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("fromAxisAngle",
            v8pp::metadata::docs("Quaternion", {v8pp::metadata::param("axis", "Vector3", false, "Rotation axis; it is normalized internally."), v8pp::metadata::param("angle", "number", false, "Rotation angle in radians.")}, "Creates a rotation around an axis.",
                "New axis-angle rotation quaternion."),
            true));
    }

    void Quaternion::Register(v8::Isolate *isolate, v8::Local<v8::Object> global) {
        ValueClasses::Publish(isolate, global, ValueClasses::Kind::Quaternion);
    }

    v8::Local<v8::Object> Quaternion::NewInstance(v8::Isolate *isolate, const glm::quat &value) {
        const double components[] = {value.w, value.x, value.y, value.z};
        return ValueClasses::New(isolate, ValueClasses::Kind::Quaternion, components);
    }

} // namespace Framework::Scripting::Builtins
