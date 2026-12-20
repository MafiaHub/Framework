/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "vector3.h"
#include "../scripting_catalog.h"

#include <sstream>

namespace Framework::Scripting::Builtins {

    Vector3 &Vector3::normalize() {
        float len = glm::length(_vec);
        if (len > 0.0f)
            _vec /= len;
        return *this;
    }

    std::string Vector3::toString() const {
        std::ostringstream ss;
        ss << "Vector3(" << _vec.x << ", " << _vec.y << ", " << _vec.z << ")";
        return ss.str();
    }

    void Vector3::Declare(v8pp::metadata::registry &catalog) {
        v8pp::metadata::symbol &symbol = catalog.constructor("Vector3", "Mutable three-dimensional vector for positions, directions, and Euler angles.");
        symbol.constructor             = v8pp::metadata::function_of<void (*)(float, float, float)>("constructor", v8pp::metadata::docs("void",
                                                                                                                       {
                                                                                                                           v8pp::metadata::param("x", "number", false, "Initial X component."),
                                                                                                                           v8pp::metadata::param("y", "number", false, "Initial Y component."),
                                                                                                                           v8pp::metadata::param("z", "number", false, "Initial Z component."),
                                                                                                                       },
                                                                                                                       "Creates a vector from three numeric components."));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("add", v8pp::metadata::docs("this", {v8pp::metadata::param("other", "Vector3", false, "Vector to add component-wise.")}, "Adds another vector to this vector in place.", "This mutated vector for chaining.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("sub",
            v8pp::metadata::docs("this", {v8pp::metadata::param("other", "Vector3", false, "Vector to subtract component-wise.")}, "Subtracts another vector from this vector in place.", "This mutated vector for chaining.")));
        symbol.record(
            v8pp::metadata::function_of<v8::FunctionCallback>("mul", v8pp::metadata::docs("this", {v8pp::metadata::param("scalar", "number", false, "Multiplier applied to every component.")}, "Multiplies this vector by a scalar in place.", "This mutated vector for chaining.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("div",
            v8pp::metadata::docs("this", {v8pp::metadata::param("scalar", "number", false, "Divisor applied to every component; must be non-zero.")}, "Divides this vector by a scalar in place.", "This mutated vector for chaining.")));
        symbol.record(
            v8pp::metadata::function_of<v8::FunctionCallback>("dot", v8pp::metadata::docs("number", {v8pp::metadata::param("other", "Vector3", false, "Vector used for the dot product.")}, "Computes the dot product without changing either vector.", "Scalar dot product.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("cross",
            v8pp::metadata::docs("this", {v8pp::metadata::param("other", "Vector3", false, "Second vector in the cross product.")}, "Replaces this vector with its cross product against another vector.", "This mutated perpendicular vector for chaining.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("normalize", v8pp::metadata::docs("this", {}, "Normalizes this vector in place; a zero vector remains unchanged.", "This mutated vector for chaining.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("lerp", v8pp::metadata::docs("this",
                                                                                    {
                                                                                        v8pp::metadata::param("target", "Vector3", false, "Destination vector."),
                                                                                        v8pp::metadata::param("t", "number", false, "Interpolation factor; 0 keeps the current value and 1 reaches target."),
                                                                                    },
                                                                                    "Linearly interpolates this vector toward a target in place.", "This mutated vector for chaining.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("set", v8pp::metadata::docs("this",
                                                                                   {
                                                                                       v8pp::metadata::param("x", "number", false, "Replacement X component."),
                                                                                       v8pp::metadata::param("y", "number", false, "Replacement Y component."),
                                                                                       v8pp::metadata::param("z", "number", false, "Replacement Z component."),
                                                                                   },
                                                                                   "Replaces all components in place.", "This mutated vector for chaining.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("distance",
            v8pp::metadata::docs("number", {v8pp::metadata::param("other", "Vector3", false, "Vector to measure from this vector.")}, "Computes Euclidean distance to another vector.", "Distance between the two vectors.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("clone", v8pp::metadata::docs("Vector3", {}, "Creates an independent copy of this vector.", "New vector with the same components.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("toString", v8pp::metadata::docs("string", {}, "Formats this vector for logging and debugging.", "Text in Vector3(x, y, z) form.")));
        symbol.add_property("x", std::string("number"), "Mutable X component.", false);
        symbol.add_property("y", std::string("number"), "Mutable Y component.", false);
        symbol.add_property("z", std::string("number"), "Mutable Z component.", false);
        symbol.add_property("length", std::string("number"), "Read-only Euclidean magnitude of this vector.", true);
        symbol.add_property("lengthSquared", std::string("number"), "Read-only squared magnitude, avoiding a square-root calculation.", true);
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("toJSON", v8pp::metadata::docs("{ x: number; y: number; z: number }", {}, "Converts this vector to a plain object for JSON.stringify.", "Object containing the current components.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("zero", v8pp::metadata::docs("Vector3", {}, "Creates a zero vector.", "New Vector3(0, 0, 0)."), true));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("one", v8pp::metadata::docs("Vector3", {}, "Creates a vector whose components are one.", "New Vector3(1, 1, 1)."), true));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("up", v8pp::metadata::docs("Vector3", {}, "Creates the framework's positive-Y unit direction.", "New Vector3(0, 1, 0)."), true));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("forward", v8pp::metadata::docs("Vector3", {}, "Creates the framework's positive-Z unit direction.", "New Vector3(0, 0, 1)."), true));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("right", v8pp::metadata::docs("Vector3", {}, "Creates the framework's positive-X unit direction.", "New Vector3(1, 0, 0)."), true));
    }

    void Vector3::Register(v8::Isolate *isolate, v8::Local<v8::Object> global) {
        ValueClasses::Publish(isolate, global, ValueClasses::Kind::Vector3);
    }

    v8::Local<v8::Object> Vector3::NewInstance(v8::Isolate *isolate, const glm::vec3 &value) {
        const double components[] = {value.x, value.y, value.z};
        return ValueClasses::New(isolate, ValueClasses::Kind::Vector3, components);
    }

} // namespace Framework::Scripting::Builtins
