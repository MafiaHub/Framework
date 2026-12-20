/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "vector2.h"
#include "../scripting_catalog.h"

#include <sstream>

namespace Framework::Scripting::Builtins {

    Vector2 &Vector2::normalize() {
        float len = glm::length(_vec);
        if (len > 0.0f)
            _vec /= len;
        return *this;
    }

    std::string Vector2::toString() const {
        std::ostringstream ss;
        ss << "Vector2(" << _vec.x << ", " << _vec.y << ")";
        return ss.str();
    }

    void Vector2::Declare(v8pp::metadata::registry &catalog) {
        v8pp::metadata::symbol &symbol = catalog.constructor("Vector2", "Mutable two-dimensional vector.");
        symbol.constructor             = v8pp::metadata::function_of<void (*)(float, float)>("constructor", v8pp::metadata::docs("void",
                                                                                                                {
                                                                                                                    v8pp::metadata::param("x", "number", false, "Initial X component."),
                                                                                                                    v8pp::metadata::param("y", "number", false, "Initial Y component."),
                                                                                                                },
                                                                                                                "Creates a vector from two numeric components."));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("add", v8pp::metadata::docs("this", {v8pp::metadata::param("other", "Vector2", false, "Vector to add component-wise.")}, "Adds another vector to this vector in place.", "This mutated vector for chaining.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("sub",
            v8pp::metadata::docs("this", {v8pp::metadata::param("other", "Vector2", false, "Vector to subtract component-wise.")}, "Subtracts another vector from this vector in place.", "This mutated vector for chaining.")));
        symbol.record(
            v8pp::metadata::function_of<v8::FunctionCallback>("mul", v8pp::metadata::docs("this", {v8pp::metadata::param("scalar", "number", false, "Multiplier applied to both components.")}, "Multiplies this vector by a scalar in place.", "This mutated vector for chaining.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("div",
            v8pp::metadata::docs("this", {v8pp::metadata::param("scalar", "number", false, "Divisor applied to both components; must be non-zero.")}, "Divides this vector by a scalar in place.", "This mutated vector for chaining.")));
        symbol.record(
            v8pp::metadata::function_of<v8::FunctionCallback>("dot", v8pp::metadata::docs("number", {v8pp::metadata::param("other", "Vector2", false, "Vector used for the dot product.")}, "Computes the dot product without changing either vector.", "Scalar dot product.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("normalize", v8pp::metadata::docs("this", {}, "Normalizes this vector in place; a zero vector remains unchanged.", "This mutated vector for chaining.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("lerp", v8pp::metadata::docs("this",
                                                                                    {
                                                                                        v8pp::metadata::param("target", "Vector2", false, "Destination vector."),
                                                                                        v8pp::metadata::param("t", "number", false, "Interpolation factor; 0 keeps the current value and 1 reaches target."),
                                                                                    },
                                                                                    "Linearly interpolates this vector toward a target in place.", "This mutated vector for chaining.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("set", v8pp::metadata::docs("this",
                                                                                   {
                                                                                       v8pp::metadata::param("x", "number", false, "Replacement X component."),
                                                                                       v8pp::metadata::param("y", "number", false, "Replacement Y component."),
                                                                                   },
                                                                                   "Replaces both components in place.", "This mutated vector for chaining.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("distance",
            v8pp::metadata::docs("number", {v8pp::metadata::param("other", "Vector2", false, "Vector to measure from this vector.")}, "Computes Euclidean distance to another vector.", "Distance between the two vectors.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("clone", v8pp::metadata::docs("Vector2", {}, "Creates an independent copy of this vector.", "New vector with the same components.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("toString", v8pp::metadata::docs("string", {}, "Formats this vector for logging and debugging.", "Text in Vector2(x, y) form.")));
        symbol.add_property("x", std::string("number"), "Mutable X component.", false);
        symbol.add_property("y", std::string("number"), "Mutable Y component.", false);
        symbol.add_property("length", std::string("number"), "Read-only Euclidean magnitude of this vector.", true);
        symbol.add_property("lengthSquared", std::string("number"), "Read-only squared magnitude, avoiding a square-root calculation.", true);
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("toJSON", v8pp::metadata::docs("{ x: number; y: number }", {}, "Converts this vector to a plain object for JSON.stringify.", "Object containing the current components.")));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("zero", v8pp::metadata::docs("Vector2", {}, "Creates a vector whose components are zero.", "New Vector2(0, 0)."), true));
        symbol.record(v8pp::metadata::function_of<v8::FunctionCallback>("one", v8pp::metadata::docs("Vector2", {}, "Creates a vector whose components are one.", "New Vector2(1, 1)."), true));
    }

    void Vector2::Register(v8::Isolate *isolate, v8::Local<v8::Object> global) {
        ValueClasses::Publish(isolate, global, ValueClasses::Kind::Vector2);
    }

    v8::Local<v8::Object> Vector2::NewInstance(v8::Isolate *isolate, const glm::vec2 &value) {
        const double components[] = {value.x, value.y};
        return ValueClasses::New(isolate, ValueClasses::Kind::Vector2, components);
    }

} // namespace Framework::Scripting::Builtins
