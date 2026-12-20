/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "scripting/builtins/builtins.h"
#include "scripting/event_metadata.h"
#include "scripting/node_engine.h"
#include "scripting/node_runtime.h"
#include "scripting/scripting_catalog.h"
#include "scripting/timer_metadata.h"

#include <v8pp/metadata.hpp>

#include <algorithm>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

// What the catalog declared for the five value types while they were v8pp classes, one symbol each, as
// v8pp::metadata::write_json writes it. Split into short literals: MSVC caps the length of one.
namespace ValueClassesCatalogGolden {
    inline const char *const kVector2 =
        R"json({"schemaVersion":2,"symbols":[{"name":"Vector2","description":"Mutable two-dimensional vector.","kind":"constructor","constructor":{"name":"constructor","description":"Creates a vector from two numeric components.","static":false,"parameters":[{"name":"x","description":"Initial X component.","type":{"name":"number","cppName":"","optional":false}},{"name":"y","description":"Initial Y component.","type":{"name":"number","cppName":"","optional":false}}],"returns":{"description":"","type":{"name":"void","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},"functions":[{"name":"add","description":"Adds another vector to this vector in place.","static":false,"parameters":[{"name":"other","description":"Vector to add component-wise.","type":{"name":"Vector2","cppName":"","optional":false}}],"returns":{"description":"This mutated vector for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"sub","description":"Subtracts another vector from this vector in place.","static":false,"parameters":[{"name":"other","description":"Vector to subtract component-wise.","type":{"name":"Vector2","cppName":"","optional":false}}],"returns":{"description":"This mutated vector for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"mul","description":"Multiplies this vector by a scalar in place.","static":false,"parameters":[{"name":"scalar","description":"Multiplier applied to both components.","type":{"name":"number","cppName":"","optional":false}}],"returns":{"description":"This mutated vector for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"div","description":"Divides this vector by a scalar in place.","static":false,"parameters":[{"name":"scalar","description":"Divisor applied to both components; must be non-zero.","type":{"name":"number","cppName":"","optional":false}}],"returns":{"description":"This mutated vector for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"dot","description":"Computes the dot product without changing either vector.","static":false,"parameters":[{"name":"other","description":"Vector used for the dot product.","type":{"name":"Vector2","cppName":"","optional":false}}],"returns":{"description":"Scalar dot product.","type":{"name":"number","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"normalize","description":"Normalizes this vector in place; a zero vector remains unchanged.","static":false,"parameters":[],"returns":{"description":"This mutated vector for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"lerp","description":"Linearly interpolates this vector toward a target in place.","static":false,"parameters":[{"name":"target","description":"Destination vect)json"
        R"json(or.","type":{"name":"Vector2","cppName":"","optional":false}},{"name":"t","description":"Interpolation factor; 0 keeps the current value and 1 reaches target.","type":{"name":"number","cppName":"","optional":false}}],"returns":{"description":"This mutated vector for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"set","description":"Replaces both components in place.","static":false,"parameters":[{"name":"x","description":"Replacement X component.","type":{"name":"number","cppName":"","optional":false}},{"name":"y","description":"Replacement Y component.","type":{"name":"number","cppName":"","optional":false}}],"returns":{"description":"This mutated vector for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"distance","description":"Computes Euclidean distance to another vector.","static":false,"parameters":[{"name":"other","description":"Vector to measure from this vector.","type":{"name":"Vector2","cppName":"","optional":false}}],"returns":{"description":"Distance between the two vectors.","type":{"name":"number","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"clone","description":"Creates an independent copy of this vector.","static":false,"parameters":[],"returns":{"description":"New vector with the same components.","type":{"name":"Vector2","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"toString","description":"Formats this vector for logging and debugging.","static":false,"parameters":[],"returns":{"description":"Text in Vector2(x, y) form.","type":{"name":"string","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"toJSON","description":"Converts this vector to a plain object for JSON.stringify.","static":false,"parameters":[],"returns":{"description":"Object containing the current components.","type":{"name":"{ x: number; y: number }","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"zero","description":"Creates a vector whose components are zero.","static":true,"parameters":[],"returns":{"description":"New Vector2(0, 0).","type":{"name":"Vector2","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"one","description":"Creates a vector whose components are one.","static":true,"parameters":[],"returns":{"description":"New Vector2(1, 1).","type":{"name":"Vector2","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]}],"properties":[{"name":"x","description":"Mutable X component.","type":{"name":"number","cppName":"","optional":false},"readonly":false,"static":false},{"name":"y","description":"Mutable Y component.","type":{"name":"number","cppName":"","optional":false},"readonly":false,"static":false},{"name":"length","description":"Read-only Euclidean magnitude of this vector.","type":{"name":"number","cppName":"","optional":fa)json"
        R"json(lse},"readonly":true,"static":false},{"name":"lengthSquared","description":"Read-only squared magnitude, avoiding a square-root calculation.","type":{"name":"number","cppName":"","optional":false},"readonly":true,"static":false}],"bases":[]}]})json";

    inline const char *const kVector3 =
        R"json({"schemaVersion":2,"symbols":[{"name":"Vector3","description":"Mutable three-dimensional vector for positions, directions, and Euler angles.","kind":"constructor","constructor":{"name":"constructor","description":"Creates a vector from three numeric components.","static":false,"parameters":[{"name":"x","description":"Initial X component.","type":{"name":"number","cppName":"","optional":false}},{"name":"y","description":"Initial Y component.","type":{"name":"number","cppName":"","optional":false}},{"name":"z","description":"Initial Z component.","type":{"name":"number","cppName":"","optional":false}}],"returns":{"description":"","type":{"name":"void","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},"functions":[{"name":"add","description":"Adds another vector to this vector in place.","static":false,"parameters":[{"name":"other","description":"Vector to add component-wise.","type":{"name":"Vector3","cppName":"","optional":false}}],"returns":{"description":"This mutated vector for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"sub","description":"Subtracts another vector from this vector in place.","static":false,"parameters":[{"name":"other","description":"Vector to subtract component-wise.","type":{"name":"Vector3","cppName":"","optional":false}}],"returns":{"description":"This mutated vector for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"mul","description":"Multiplies this vector by a scalar in place.","static":false,"parameters":[{"name":"scalar","description":"Multiplier applied to every component.","type":{"name":"number","cppName":"","optional":false}}],"returns":{"description":"This mutated vector for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"div","description":"Divides this vector by a scalar in place.","static":false,"parameters":[{"name":"scalar","description":"Divisor applied to every component; must be non-zero.","type":{"name":"number","cppName":"","optional":false}}],"returns":{"description":"This mutated vector for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"dot","description":"Computes the dot product without changing either vector.","static":false,"parameters":[{"name":"other","description":"Vector used for the dot product.","type":{"name":"Vector3","cppName":"","optional":false}}],"returns":{"description":"Scalar dot product.","type":{"name":"number","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"cross","description":"Replaces this vector with its cross product against another vector.","static":false,"parameters":[{"name":"other","description":"Second vector in the cross product.","type":{"name":"Vector3","cppName":"","optional":false}}],"returns":{"description":"This mutated perpendicul)json"
        R"json(ar vector for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"normalize","description":"Normalizes this vector in place; a zero vector remains unchanged.","static":false,"parameters":[],"returns":{"description":"This mutated vector for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"lerp","description":"Linearly interpolates this vector toward a target in place.","static":false,"parameters":[{"name":"target","description":"Destination vector.","type":{"name":"Vector3","cppName":"","optional":false}},{"name":"t","description":"Interpolation factor; 0 keeps the current value and 1 reaches target.","type":{"name":"number","cppName":"","optional":false}}],"returns":{"description":"This mutated vector for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"set","description":"Replaces all components in place.","static":false,"parameters":[{"name":"x","description":"Replacement X component.","type":{"name":"number","cppName":"","optional":false}},{"name":"y","description":"Replacement Y component.","type":{"name":"number","cppName":"","optional":false}},{"name":"z","description":"Replacement Z component.","type":{"name":"number","cppName":"","optional":false}}],"returns":{"description":"This mutated vector for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"distance","description":"Computes Euclidean distance to another vector.","static":false,"parameters":[{"name":"other","description":"Vector to measure from this vector.","type":{"name":"Vector3","cppName":"","optional":false}}],"returns":{"description":"Distance between the two vectors.","type":{"name":"number","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"clone","description":"Creates an independent copy of this vector.","static":false,"parameters":[],"returns":{"description":"New vector with the same components.","type":{"name":"Vector3","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"toString","description":"Formats this vector for logging and debugging.","static":false,"parameters":[],"returns":{"description":"Text in Vector3(x, y, z) form.","type":{"name":"string","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"toJSON","description":"Converts this vector to a plain object for JSON.stringify.","static":false,"parameters":[],"returns":{"description":"Object containing the current components.","type":{"name":"{ x: number; y: number; z: number }","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"zero","description":"Creates a zero vector.","static":true,"parameters":[],"returns":{"description":"New Vector3(0, 0, 0).","type":{"name":"Vector3","cppName":"","optional":false}},"since":"","deprecated":")json"
        R"json(","examples":[]},{"name":"one","description":"Creates a vector whose components are one.","static":true,"parameters":[],"returns":{"description":"New Vector3(1, 1, 1).","type":{"name":"Vector3","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"up","description":"Creates the framework's positive-Y unit direction.","static":true,"parameters":[],"returns":{"description":"New Vector3(0, 1, 0).","type":{"name":"Vector3","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"forward","description":"Creates the framework's positive-Z unit direction.","static":true,"parameters":[],"returns":{"description":"New Vector3(0, 0, 1).","type":{"name":"Vector3","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"right","description":"Creates the framework's positive-X unit direction.","static":true,"parameters":[],"returns":{"description":"New Vector3(1, 0, 0).","type":{"name":"Vector3","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]}],"properties":[{"name":"x","description":"Mutable X component.","type":{"name":"number","cppName":"","optional":false},"readonly":false,"static":false},{"name":"y","description":"Mutable Y component.","type":{"name":"number","cppName":"","optional":false},"readonly":false,"static":false},{"name":"z","description":"Mutable Z component.","type":{"name":"number","cppName":"","optional":false},"readonly":false,"static":false},{"name":"length","description":"Read-only Euclidean magnitude of this vector.","type":{"name":"number","cppName":"","optional":false},"readonly":true,"static":false},{"name":"lengthSquared","description":"Read-only squared magnitude, avoiding a square-root calculation.","type":{"name":"number","cppName":"","optional":false},"readonly":true,"static":false}],"bases":[]}]})json";

    inline const char *const kVector4 =
        R"json({"schemaVersion":2,"symbols":[{"name":"Vector4","description":"Mutable four-dimensional vector.","kind":"constructor","constructor":{"name":"constructor","description":"Creates a vector from four numeric components.","static":false,"parameters":[{"name":"x","description":"Initial X component.","type":{"name":"number","cppName":"","optional":false}},{"name":"y","description":"Initial Y component.","type":{"name":"number","cppName":"","optional":false}},{"name":"z","description":"Initial Z component.","type":{"name":"number","cppName":"","optional":false}},{"name":"w","description":"Initial W component.","type":{"name":"number","cppName":"","optional":false}}],"returns":{"description":"","type":{"name":"void","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},"functions":[{"name":"add","description":"Adds another vector to this vector in place.","static":false,"parameters":[{"name":"other","description":"Vector to add component-wise.","type":{"name":"Vector4","cppName":"","optional":false}}],"returns":{"description":"This mutated vector for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"sub","description":"Subtracts another vector from this vector in place.","static":false,"parameters":[{"name":"other","description":"Vector to subtract component-wise.","type":{"name":"Vector4","cppName":"","optional":false}}],"returns":{"description":"This mutated vector for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"mul","description":"Multiplies this vector by a scalar in place.","static":false,"parameters":[{"name":"scalar","description":"Multiplier applied to every component.","type":{"name":"number","cppName":"","optional":false}}],"returns":{"description":"This mutated vector for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"div","description":"Divides this vector by a scalar in place.","static":false,"parameters":[{"name":"scalar","description":"Divisor applied to every component; must be non-zero.","type":{"name":"number","cppName":"","optional":false}}],"returns":{"description":"This mutated vector for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"dot","description":"Computes the dot product without changing either vector.","static":false,"parameters":[{"name":"other","description":"Vector used for the dot product.","type":{"name":"Vector4","cppName":"","optional":false}}],"returns":{"description":"Scalar dot product.","type":{"name":"number","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"distance","description":"Computes Euclidean distance to another vector.","static":false,"parameters":[{"name":"other","description":"Vector to measure from this vector.","type":{"name":"Vector4","cppName":"","optional":false}}],"returns")json"
        R"json(:{"description":"Distance between the two vectors.","type":{"name":"number","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"normalize","description":"Normalizes this vector in place; a zero vector remains unchanged.","static":false,"parameters":[],"returns":{"description":"This mutated vector for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"lerp","description":"Linearly interpolates this vector toward a target in place.","static":false,"parameters":[{"name":"target","description":"Destination vector.","type":{"name":"Vector4","cppName":"","optional":false}},{"name":"t","description":"Interpolation factor; 0 keeps the current value and 1 reaches target.","type":{"name":"number","cppName":"","optional":false}}],"returns":{"description":"This mutated vector for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"set","description":"Replaces all components in place.","static":false,"parameters":[{"name":"x","description":"Replacement X component.","type":{"name":"number","cppName":"","optional":false}},{"name":"y","description":"Replacement Y component.","type":{"name":"number","cppName":"","optional":false}},{"name":"z","description":"Replacement Z component.","type":{"name":"number","cppName":"","optional":false}},{"name":"w","description":"Replacement W component.","type":{"name":"number","cppName":"","optional":false}}],"returns":{"description":"This mutated vector for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"clone","description":"Creates an independent copy of this vector.","static":false,"parameters":[],"returns":{"description":"New vector with the same components.","type":{"name":"Vector4","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"toString","description":"Formats this vector for logging and debugging.","static":false,"parameters":[],"returns":{"description":"Text in Vector4(x, y, z, w) form.","type":{"name":"string","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"toJSON","description":"Converts this vector to a plain object for JSON.stringify.","static":false,"parameters":[],"returns":{"description":"Object containing the current components.","type":{"name":"{ x: number; y: number; z: number; w: number }","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"zero","description":"Creates a zero vector.","static":true,"parameters":[],"returns":{"description":"New Vector4(0, 0, 0, 0).","type":{"name":"Vector4","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"one","description":"Creates a vector whose components are one.","static":true,"parameters":[],"returns":{"description":"New Vector4(1, 1, 1, 1).","type":{"name":"Vector4","cppName":"","optional":false}},"since":"",")json"
        R"json(deprecated":"","examples":[]}],"properties":[{"name":"x","description":"Mutable X component.","type":{"name":"number","cppName":"","optional":false},"readonly":false,"static":false},{"name":"y","description":"Mutable Y component.","type":{"name":"number","cppName":"","optional":false},"readonly":false,"static":false},{"name":"z","description":"Mutable Z component.","type":{"name":"number","cppName":"","optional":false},"readonly":false,"static":false},{"name":"w","description":"Mutable W component.","type":{"name":"number","cppName":"","optional":false},"readonly":false,"static":false},{"name":"length","description":"Read-only Euclidean magnitude of this vector.","type":{"name":"number","cppName":"","optional":false},"readonly":true,"static":false},{"name":"lengthSquared","description":"Read-only squared magnitude, avoiding a square-root calculation.","type":{"name":"number","cppName":"","optional":false},"readonly":true,"static":false}],"bases":[]}]})json";

    inline const char *const kQuaternion =
        R"json({"schemaVersion":2,"symbols":[{"name":"Quaternion","description":"Mutable quaternion for three-dimensional rotations. Components are scalar-first (w, x, y, z), matching GLM — not the x, y, z, w order some libraries use.","kind":"constructor","constructor":{"name":"constructor","description":"Creates a quaternion in scalar-first w, x, y, z component order. Watch the trap: the scalar w is the first argument, unlike the x, y, z, w order used by some other libraries.","static":false,"parameters":[{"name":"w","description":"Initial scalar component (comes first — this is not x, y, z, w order).","type":{"name":"number","cppName":"","optional":false}},{"name":"x","description":"Initial X imaginary component.","type":{"name":"number","cppName":"","optional":false}},{"name":"y","description":"Initial Y imaginary component.","type":{"name":"number","cppName":"","optional":false}},{"name":"z","description":"Initial Z imaginary component.","type":{"name":"number","cppName":"","optional":false}}],"returns":{"description":"","type":{"name":"void","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},"functions":[{"name":"mul","description":"Composes this rotation with another quaternion in place.","static":false,"parameters":[{"name":"other","description":"Rotation composed after this quaternion.","type":{"name":"Quaternion","cppName":"","optional":false}}],"returns":{"description":"This mutated quaternion for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"normalize","description":"Normalizes this quaternion in place; a zero quaternion becomes the identity rotation instead of NaN.","static":false,"parameters":[],"returns":{"description":"This unit quaternion for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"conjugate","description":"Computes the conjugate without changing this quaternion.","static":false,"parameters":[],"returns":{"description":"New conjugated quaternion.","type":{"name":"Quaternion","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"inverse","description":"Computes the inverse rotation without changing this quaternion.","static":false,"parameters":[],"returns":{"description":"New inverse quaternion.","type":{"name":"Quaternion","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"slerp","description":"Spherically interpolates this quaternion toward a target in place.","static":false,"parameters":[{"name":"target","description":"Destination rotation.","type":{"name":"Quaternion","cppName":"","optional":false}},{"name":"t","description":"Interpolation factor; 0 keeps the current rotation and 1 reaches target.","type":{"name":"number","cppName":"","optional":false}}],"returns":{"description":"This mutated quaternion for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"n)json"
        R"json(ame":"dot","description":"Computes the quaternion dot product.","static":false,"parameters":[{"name":"other","description":"Quaternion used for the dot product.","type":{"name":"Quaternion","cppName":"","optional":false}}],"returns":{"description":"Scalar dot product.","type":{"name":"number","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"rotateVector","description":"Applies this rotation to a vector without mutating either value.","static":false,"parameters":[{"name":"vector","description":"Vector to rotate.","type":{"name":"Vector3","cppName":"","optional":false}}],"returns":{"description":"New rotated vector.","type":{"name":"Vector3","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"toEuler","description":"Converts this rotation to Euler angles in radians.","static":false,"parameters":[],"returns":{"description":"Pitch, yaw, and roll as a Vector3.","type":{"name":"Vector3","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"set","description":"Replaces all quaternion components in place.","static":false,"parameters":[{"name":"w","description":"Replacement scalar component.","type":{"name":"number","cppName":"","optional":false}},{"name":"x","description":"Replacement X imaginary component.","type":{"name":"number","cppName":"","optional":false}},{"name":"y","description":"Replacement Y imaginary component.","type":{"name":"number","cppName":"","optional":false}},{"name":"z","description":"Replacement Z imaginary component.","type":{"name":"number","cppName":"","optional":false}}],"returns":{"description":"This mutated quaternion for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"clone","description":"Creates an independent copy of this quaternion.","static":false,"parameters":[],"returns":{"description":"New quaternion with the same components.","type":{"name":"Quaternion","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"toString","description":"Formats this quaternion for logging and debugging.","static":false,"parameters":[],"returns":{"description":"Text in Quaternion(w, x, y, z) form.","type":{"name":"string","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"toJSON","description":"Converts this quaternion to a plain object for JSON.stringify.","static":false,"parameters":[],"returns":{"description":"Object containing the current components.","type":{"name":"{ w: number; x: number; y: number; z: number }","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"identity","description":"Creates the identity rotation.","static":true,"parameters":[],"returns":{"description":"New Quaternion(1, 0, 0, 0).","type":{"name":"Quaternion","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"fromEuler","description":"Creates a rotation from Euler angles.","static":)json"
        R"json(true,"parameters":[{"name":"pitch","description":"Pitch angle in radians.","type":{"name":"number","cppName":"","optional":false}},{"name":"yaw","description":"Yaw angle in radians.","type":{"name":"number","cppName":"","optional":false}},{"name":"roll","description":"Roll angle in radians.","type":{"name":"number","cppName":"","optional":false}}],"returns":{"description":"New rotation quaternion.","type":{"name":"Quaternion","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"fromAxisAngle","description":"Creates a rotation around an axis.","static":true,"parameters":[{"name":"axis","description":"Rotation axis; it is normalized internally.","type":{"name":"Vector3","cppName":"","optional":false}},{"name":"angle","description":"Rotation angle in radians.","type":{"name":"number","cppName":"","optional":false}}],"returns":{"description":"New axis-angle rotation quaternion.","type":{"name":"Quaternion","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]}],"properties":[{"name":"w","description":"Mutable scalar component.","type":{"name":"number","cppName":"","optional":false},"readonly":false,"static":false},{"name":"x","description":"Mutable X imaginary component.","type":{"name":"number","cppName":"","optional":false},"readonly":false,"static":false},{"name":"y","description":"Mutable Y imaginary component.","type":{"name":"number","cppName":"","optional":false},"readonly":false,"static":false},{"name":"z","description":"Mutable Z imaginary component.","type":{"name":"number","cppName":"","optional":false},"readonly":false,"static":false},{"name":"length","description":"Read-only magnitude (norm) of this quaternion; 1 for a unit rotation.","type":{"name":"number","cppName":"","optional":false},"readonly":true,"static":false},{"name":"lengthSquared","description":"Read-only squared magnitude, avoiding a square-root calculation.","type":{"name":"number","cppName":"","optional":false},"readonly":true,"static":false}],"bases":[]}]})json";

    inline const char *const kColor =
        R"json({"schemaVersion":2,"symbols":[{"name":"Color","description":"Mutable RGBA color, with components stored from 0 to 1.","kind":"constructor","constructor":{"name":"constructor","description":"Creates a color from normalized RGBA components.","static":false,"parameters":[{"name":"r","description":"Initial red component from 0 to 1.","type":{"name":"number","cppName":"","optional":false}},{"name":"g","description":"Initial green component from 0 to 1.","type":{"name":"number","cppName":"","optional":false}},{"name":"b","description":"Initial blue component from 0 to 1.","type":{"name":"number","cppName":"","optional":false}},{"name":"a","description":"Optional alpha component from 0 to 1; defaults to 1.","type":{"name":"number","cppName":"","optional":true}}],"returns":{"description":"","type":{"name":"void","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},"functions":[{"name":"lerp","description":"Linearly interpolates every component toward a target in place.","static":false,"parameters":[{"name":"target","description":"Destination color.","type":{"name":"Color","cppName":"","optional":false}},{"name":"t","description":"Interpolation factor; 0 keeps this color and 1 reaches target.","type":{"name":"number","cppName":"","optional":false}}],"returns":{"description":"This mutated color for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"set","description":"Replaces this color's normalized components in place.","static":false,"parameters":[{"name":"r","description":"Replacement red component from 0 to 1.","type":{"name":"number","cppName":"","optional":false}},{"name":"g","description":"Replacement green component from 0 to 1.","type":{"name":"number","cppName":"","optional":false}},{"name":"b","description":"Replacement blue component from 0 to 1.","type":{"name":"number","cppName":"","optional":false}},{"name":"a","description":"Optional replacement alpha; defaults to 1 when omitted.","type":{"name":"number","cppName":"","optional":true}}],"returns":{"description":"This mutated color for chaining.","type":{"name":"this","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"clone","description":"Creates an independent copy of this color.","static":false,"parameters":[],"returns":{"description":"New color with the same components.","type":{"name":"Color","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"toHex","description":"Converts normalized components to a hexadecimal CSS-style string.","static":false,"parameters":[{"name":"includeAlpha","description":"Whether to append the alpha byte; defaults to false.","type":{"name":"boolean","cppName":"","optional":true}}],"returns":{"description":"Lowercase #rrggbb or #rrggbbaa string.","type":{"name":"string","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"toString","description":"Formats this color for logging and debugg)json"
        R"json(ing.","static":false,"parameters":[],"returns":{"description":"Text in Color(r, g, b, a) form.","type":{"name":"string","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"toJSON","description":"Converts this color to a plain object for JSON.stringify.","static":false,"parameters":[],"returns":{"description":"Object containing the current normalized components.","type":{"name":"{ r: number; g: number; b: number; a: number }","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"fromHex","description":"Parses a hexadecimal color string.","static":true,"parameters":[{"name":"hex","description":"Hexadecimal color in #RRGGBB or #RRGGBBAA form; the leading # is optional. Three- and four-digit shorthands are not supported.","type":{"name":"string","cppName":"","optional":false}}],"returns":{"description":"Parsed color, or opaque white when the input is invalid.","type":{"name":"Color","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"fromRGB","description":"Creates a normalized color from byte components.","static":true,"parameters":[{"name":"r","description":"Red byte from 0 to 255.","type":{"name":"number","cppName":"","optional":false}},{"name":"g","description":"Green byte from 0 to 255.","type":{"name":"number","cppName":"","optional":false}},{"name":"b","description":"Blue byte from 0 to 255.","type":{"name":"number","cppName":"","optional":false}},{"name":"a","description":"Optional alpha byte from 0 to 255; defaults to 255.","type":{"name":"number","cppName":"","optional":true}}],"returns":{"description":"New normalized color.","type":{"name":"Color","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"white","description":"Creates opaque white.","static":true,"parameters":[],"returns":{"description":"New Color(1, 1, 1, 1).","type":{"name":"Color","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"black","description":"Creates opaque black.","static":true,"parameters":[],"returns":{"description":"New Color(0, 0, 0, 1).","type":{"name":"Color","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"red","description":"Creates opaque red.","static":true,"parameters":[],"returns":{"description":"New Color(1, 0, 0, 1).","type":{"name":"Color","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"green","description":"Creates opaque green.","static":true,"parameters":[],"returns":{"description":"New Color(0, 1, 0, 1).","type":{"name":"Color","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"blue","description":"Creates opaque blue.","static":true,"parameters":[],"returns":{"description":"New Color(0, 0, 1, 1).","type":{"name":"Color","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"yellow","description":"Creates opaque yellow.","static":true,"parameters":[],"returns":{"descrip)json"
        R"json(tion":"New Color(1, 1, 0, 1).","type":{"name":"Color","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"cyan","description":"Creates opaque cyan.","static":true,"parameters":[],"returns":{"description":"New Color(0, 1, 1, 1).","type":{"name":"Color","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"magenta","description":"Creates opaque magenta.","static":true,"parameters":[],"returns":{"description":"New Color(1, 0, 1, 1).","type":{"name":"Color","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]},{"name":"transparent","description":"Creates fully transparent black.","static":true,"parameters":[],"returns":{"description":"New Color(0, 0, 0, 0).","type":{"name":"Color","cppName":"","optional":false}},"since":"","deprecated":"","examples":[]}],"properties":[{"name":"r","description":"Mutable normalized red component.","type":{"name":"number","cppName":"","optional":false},"readonly":false,"static":false},{"name":"g","description":"Mutable normalized green component.","type":{"name":"number","cppName":"","optional":false},"readonly":false,"static":false},{"name":"b","description":"Mutable normalized blue component.","type":{"name":"number","cppName":"","optional":false},"readonly":false,"static":false},{"name":"a","description":"Mutable normalized alpha component.","type":{"name":"number","cppName":"","optional":false},"readonly":false,"static":false}],"bases":[]}]})json";
} // namespace ValueClassesCatalogGolden

// Merging the framework's catalog into a project's. The rule has two halves that pull in opposite
// directions: a class both sides define must stay the project's, because the two declare the same
// members differently; a data type both sides define must blend, because EventMap is one map that
// both sides put their own events into. Getting either half wrong is silent -- the export still
// writes, it just documents the wrong surface.
MODULE(scripting_catalog, {
    const auto hasProperty = [](const v8pp::metadata::registry &registry, const std::string &symbolName, const std::string &propertyName) {
        for (const auto &symbol : registry.symbols()) {
            if (symbol.name != symbolName) {
                continue;
            }
            return std::any_of(symbol.properties.begin(), symbol.properties.end(), [&propertyName](const v8pp::metadata::property &property) {
                return property.name == propertyName;
            });
        }
        return false;
    };

    const auto propertyType = [](const v8pp::metadata::registry &registry, const std::string &symbolName, const std::string &propertyName) {
        for (const auto &symbol : registry.symbols()) {
            if (symbol.name != symbolName) {
                continue;
            }
            for (const auto &property : symbol.properties) {
                if (property.name == propertyName) {
                    return property.value_type.name;
                }
            }
        }
        return std::string();
    };

    const auto countSymbols = [](const v8pp::metadata::registry &registry, const std::string &name) {
        return std::count_if(registry.symbols().begin(), registry.symbols().end(), [&name](const v8pp::metadata::symbol &symbol) {
            return symbol.name == name;
        });
    };

    IT("carries a data type the project does not define at all", {
        v8pp::metadata::registry source;
        source.data_type("FrameworkOnly").add_property("a", "string", "");

        v8pp::metadata::registry destination;
        Framework::Scripting::MergeScriptingCatalog(destination, source);
        EQUALS(hasProperty(destination, "FrameworkOnly", "a"), true);
    });

    IT("blends the framework's events into a map the project already created", {
        v8pp::metadata::registry source;
        source.data_type("EventMap").add_property("resourceStart", "[resourceName: string]", "");

        v8pp::metadata::registry destination;
        destination.data_type("EventMap").add_property("playerConnect", "[player: Player]", "");

        Framework::Scripting::MergeScriptingCatalog(destination, source);

        // The whole point: a mod documents what it raises, and inherits what the framework raises.
        EQUALS(hasProperty(destination, "EventMap", "playerConnect"), true);
        EQUALS(hasProperty(destination, "EventMap", "resourceStart"), true);
        // Blended into the one map rather than appended as a second symbol of the same name.
        EQUALS(countSymbols(destination, "EventMap") == 1, true);
    });

    IT("leaves an event the project already declares alone", {
        v8pp::metadata::registry source;
        source.data_type("EventMap").add_property("resourceStart", "[resourceName: string]", "");

        v8pp::metadata::registry destination;
        destination.data_type("EventMap").add_property("resourceStart", "[projectShape: number]", "");

        Framework::Scripting::MergeScriptingCatalog(destination, source);
        // A project that has deliberately narrowed an event keeps its own tuple.
        STREQUALS(propertyType(destination, "EventMap", "resourceStart").c_str(), "[projectShape: number]");
    });

    IT("does not blend a class both sides define", {
        v8pp::metadata::registry source;
        source.constructor("Player").add_property("frameworkOnly", "string", "");

        v8pp::metadata::registry destination;
        destination.constructor("Player").add_property("projectOnly", "string", "");

        Framework::Scripting::MergeScriptingCatalog(destination, source);
        // Both sides declare Player with different members; blending them is not expressible in
        // TypeScript, so the project's specialised one is taken whole.
        EQUALS(hasProperty(destination, "Player", "projectOnly"), true);
        EQUALS(hasProperty(destination, "Player", "frameworkOnly"), false);
    });

    IT("does not blend across different kinds of symbol", {
        v8pp::metadata::registry source;
        source.data_type("Player").add_property("frameworkOnly", "string", "");

        v8pp::metadata::registry destination;
        destination.constructor("Player").add_property("projectOnly", "string", "");

        // Adding a data type over a constructor of the same name throws inside the registry, so the
        // merge has to check both kinds rather than only the source's.
        Framework::Scripting::MergeScriptingCatalog(destination, source);
        EQUALS(hasProperty(destination, "Player", "frameworkOnly"), false);
    });

    IT("drops a skipped symbol even when the project has no symbol of that name", {
        v8pp::metadata::registry source;
        source.constructor("Entity").add_property("id", "number", "");

        v8pp::metadata::registry destination;
        Framework::Scripting::MergeScriptingCatalog(destination, source, {"Entity"});
        EQUALS(countSymbols(destination, "Entity") == 0, true);
    });

    IT("is idempotent: merging twice carries nothing across a second time", {
        // A client re-initialises its scripting on every connect and the catalogs are process-global,
        // so the merge runs again over its own output. Left unguarded it collided with what it wrote
        // last time and minted a Base... twin of every framework class, plus BasePlayer_ for the one
        // already carried across under that name.
        const auto build = [](v8pp::metadata::registry &source, v8pp::metadata::registry &destination) {
            source.constructor("Entity", "framework entity").add_property("id", "number", "");
            source.constructor("Player", "framework player").add_property("id", "number", "");
            source.data_type("EventMap").add_property("resourceStart", "[resourceName: string]", "");
            destination.constructor("Player", "project player").add_property("nickname", "string", "");
        };

        v8pp::metadata::registry source;
        v8pp::metadata::registry once;
        build(source, once);
        Framework::Scripting::MergeScriptingCatalog(once, source);

        v8pp::metadata::registry twice;
        build(source, twice);
        Framework::Scripting::MergeScriptingCatalog(twice, source);
        Framework::Scripting::MergeScriptingCatalog(twice, source);

        EQUALS(twice.symbols().size() == once.symbols().size(), true);
        EQUALS(countSymbols(twice, "BasePlayer") == 1, true);
        EQUALS(countSymbols(twice, "BasePlayer_") == 0, true);
        EQUALS(countSymbols(twice, "BaseEntity") == 0, true);
        EQUALS(countSymbols(twice, "Entity") == 1, true);
        // The project still owns its own class, and the framework's is still reachable as the base.
        EQUALS(hasProperty(twice, "Player", "nickname"), true);
        EQUALS(hasProperty(twice, "BasePlayer", "id"), true);
    });

    IT("still sidesteps a class the project itself calls Base...", {
        // The suffix is the fallback, not the bug: a project that defines its own BasePlayer must
        // keep it, and the framework's Player still has to reach the output under some name.
        v8pp::metadata::registry source;
        source.constructor("Player", "framework player").add_property("id", "number", "");

        v8pp::metadata::registry destination;
        destination.constructor("Player", "project player").add_property("nickname", "string", "");
        destination.constructor("BasePlayer", "project base player").add_property("projectOnly", "string", "");

        Framework::Scripting::MergeScriptingCatalog(destination, source);
        EQUALS(hasProperty(destination, "BasePlayer", "projectOnly"), true);
        EQUALS(hasProperty(destination, "BasePlayer_", "id"), true);
    });

    IT("declares the events the framework raises", {
        v8pp::metadata::registry framework;
        Framework::Scripting::RegisterEventMetadata(framework);

        v8pp::metadata::registry project;
        project.data_type("EventMap");
        Framework::Scripting::MergeScriptingCatalog(project, framework);

        // A mod inherits these rather than restating them; that is what makes the framework's own
        // documentation self-sufficient.
        EQUALS(hasProperty(project, "EventMap", "resourceStart"), true);
        EQUALS(hasProperty(project, "EventMap", "resourceStop"), true);
        EQUALS(hasProperty(project, "EventMap", "entityStateChange"), true);
    });

    const auto functionOf = [](const v8pp::metadata::registry &registry, const std::string &symbolName, const std::string &functionName) -> const v8pp::metadata::function * {
        for (const auto &symbol : registry.symbols()) {
            if (symbol.name != symbolName) {
                continue;
            }
            for (const auto &function : symbol.functions) {
                if (function.name == functionName) {
                    return &function;
                }
            }
        }
        return nullptr;
    };

    const auto kindOf = [](const v8pp::metadata::registry &registry, const std::string &name) {
        for (const auto &symbol : registry.symbols()) {
            if (symbol.name == name) {
                return symbol.kind;
            }
        }
        throw std::invalid_argument("no such symbol");
    };

    IT("blends a global object the project extends in place", {
        // M2O attaches setDefaultRelay onto the framework's Chat object, so sendToPlayer is still live
        // on it. Taking the project's symbol whole dropped the framework's functions from the docs.
        v8pp::metadata::registry source;
        source.global_object("Chat", "framework chat").record(v8pp::metadata::function_of<v8::FunctionCallback>("sendToPlayer", {}));
        source.global_object("Chat").record(v8pp::metadata::function_of<v8::FunctionCallback>("setDefaultRelay", v8pp::metadata::docs("void", {}, "framework version")));

        v8pp::metadata::registry destination;
        destination.global_object("Chat", "project chat").record(v8pp::metadata::function_of<v8::FunctionCallback>("setDefaultRelay", v8pp::metadata::docs("void", {}, "project version")));

        Framework::Scripting::MergeScriptingCatalog(destination, source);
        EQUALS(functionOf(destination, "Chat", "sendToPlayer") != nullptr, true);
        // The project's own member of the same name wins.
        STREQUALS(functionOf(destination, "Chat", "setDefaultRelay")->description.c_str(), "project version");

        Framework::Scripting::MergeScriptingCatalog(destination, source);
        EQUALS(countSymbols(destination, "Chat") == 1, true);
        EQUALS(std::count_if(destination.symbols().front().functions.begin(), destination.symbols().front().functions.end(), [](const v8pp::metadata::function &function) {
            return function.name == "sendToPlayer";
        }) == 1, true);
    });

    const auto globalFunction = [](const v8pp::metadata::registry &registry, const std::string &name) -> const v8pp::metadata::function * {
        for (const auto &function : registry.functions()) {
            if (function.name == name) {
                return &function;
            }
        }
        return nullptr;
    };

    IT("declares the timers each side installs, with the handle that side returns", {
        v8pp::metadata::registry client;
        Framework::Scripting::RegisterTimerMetadata(client, true);
        v8pp::metadata::registry server;
        Framework::Scripting::RegisterTimerMetadata(server, false);

        for (const char *name : {"setTimeout", "setInterval", "clearTimeout", "clearInterval", "queueMicrotask"}) {
            EQUALS(globalFunction(client, name) != nullptr, true);
            EQUALS(globalFunction(server, name) != nullptr, true);
        }
        STREQUALS(globalFunction(client, "setTimeout")->call_signature.return_type.name.c_str(), "number");
        STREQUALS(globalFunction(server, "setTimeout")->call_signature.return_type.name.c_str(), "Timeout");
        // Extra arguments reach the handler, so they are a rest parameter rather than one array.
        EQUALS(globalFunction(client, "setTimeout")->call_signature.parameters.back().variadic, true);
        // Node's handle is an object a script can call ref/unref on; the client's is a bare id.
        EQUALS(functionOf(server, "Timeout", "unref") != nullptr, true);
        EQUALS(countSymbols(client, "Timeout") == 0, true);
    });

    IT("carries the framework's global functions into a project's catalog once", {
        v8pp::metadata::registry framework;
        Framework::Scripting::RegisterTimerMetadata(framework, true);

        v8pp::metadata::registry project;
        project.function_(v8pp::metadata::function_of<v8::FunctionCallback>("setTimeout", v8pp::metadata::docs("void", {}, "project version")));
        Framework::Scripting::MergeScriptingCatalog(project, framework);
        Framework::Scripting::MergeScriptingCatalog(project, framework);

        EQUALS(project.functions().size() == framework.functions().size(), true);
        // The project's own declaration of a name wins, as it does for every other member.
        STREQUALS(globalFunction(project, "setTimeout")->description.c_str(), "project version");
        EQUALS(globalFunction(project, "clearInterval") != nullptr, true);

        const auto exported = Framework::Scripting::ExportableScriptingCatalog(project, [](const std::string &) {
            return true;
        });
        EQUALS(exported.functions().size() == project.functions().size(), true);
    });

    IT("exports a class that is not on the global as an interface", {
        v8pp::metadata::registry catalog;
        auto &player = catalog.constructor("Player", "published");
        player.constructor = v8pp::metadata::function_of<v8::FunctionCallback>("constructor", {});
        auto &bag = catalog.constructor("StateBag", "reached as entity.state");
        bag.constructor = v8pp::metadata::function_of<v8::FunctionCallback>("constructor", {});
        bag.record(v8pp::metadata::function_of<v8::FunctionCallback>("get", {}, false));
        bag.record(v8pp::metadata::function_of<v8::FunctionCallback>("create", {}, true));
        catalog.constructor("BasePlayer").bases.push_back("Entity");

        const auto exported = Framework::Scripting::ExportableScriptingCatalog(catalog, [](const std::string &name) {
            return name == "Player";
        });

        EQUALS(kindOf(exported, "Player") == v8pp::metadata::symbol_kind::constructor, true);
        EQUALS(kindOf(exported, "StateBag") == v8pp::metadata::symbol_kind::data_type, true);
        EQUALS(kindOf(exported, "BasePlayer") == v8pp::metadata::symbol_kind::data_type, true);
        EQUALS(functionOf(exported, "StateBag", "get") != nullptr, true);
        // A static would hang off a constructor no script can reach.
        EQUALS(functionOf(exported, "StateBag", "create") == nullptr, true);
        EQUALS(exported.symbols().back().bases.size() == 1, true);
        // The live catalog keeps its kinds, so the next registration of StateBag does not collide.
        EQUALS(kindOf(catalog, "StateBag") == v8pp::metadata::symbol_kind::constructor, true);
    });

    // What the generated type declarations of the five value types are made from. The golden text is what the
    // v8pp classes recorded before the types became JavaScript classes; a script author's types must not move.
    IT("declares the five value types exactly as before they were JavaScript classes", {
        Framework::Scripting::NodeEngine engine;
        engine.Init();
        std::string error;
        std::unique_ptr<Framework::Scripting::NodeRuntime> runtime = engine.CreateRuntime(error);
        EQUALS(runtime != nullptr, true);
        // A catalog of its own: the shared ones hold whatever other modules registered.
        v8pp::metadata::registry &catalog = v8pp::metadata::catalog("value-classes-golden");
        {
            v8::Isolate *isolate = runtime->GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = runtime->GetContext();
            v8::Context::Scope contextScope(context);
            Framework::Scripting::SetScriptingCatalog(isolate, "value-classes-golden");
            Framework::Scripting::Builtins::RegisterValueTypes(isolate, context->Global());
        }

        const auto declared = [&catalog](const std::string &name) {
            for (const auto &symbol : catalog.symbols()) {
                if (symbol.name == name) {
                    std::ostringstream text;
                    v8pp::metadata::write_json(text, std::vector<v8pp::metadata::symbol> {symbol});
                    return text.str();
                }
            }
            return std::string("<missing>");
        };
        const size_t symbols         = catalog.symbols().size();
        const std::string vector2    = declared("Vector2");
        const std::string vector3    = declared("Vector3");
        const std::string vector4    = declared("Vector4");
        const std::string quaternion = declared("Quaternion");
        const std::string color      = declared("Color");

        // Before anything is compared: a failed comparison leaves the test, and what is keyed by this isolate's
        // address must not stay for a later isolate at the same one.
        Framework::Scripting::Builtins::UnregisterAll(runtime->GetIsolate());
        Framework::Scripting::ClearScriptingCatalog(runtime->GetIsolate());
        runtime.reset();
        engine.Shutdown();

        EQUALS(symbols, 5u);
        STREQUALS(vector2.c_str(), ValueClassesCatalogGolden::kVector2);
        STREQUALS(vector3.c_str(), ValueClassesCatalogGolden::kVector3);
        STREQUALS(vector4.c_str(), ValueClassesCatalogGolden::kVector4);
        STREQUALS(quaternion.c_str(), ValueClassesCatalogGolden::kQuaternion);
        STREQUALS(color.c_str(), ValueClassesCatalogGolden::kColor);
    });

    IT("declares the value types once in each catalog, whichever runtime comes to it first", {
        Framework::Scripting::NodeEngine engine;
        engine.Init();
        std::string error;
        std::unique_ptr<Framework::Scripting::NodeRuntime> runtimes[3] = {engine.CreateRuntime(error), engine.CreateRuntime(error), engine.CreateRuntime(error)};
        // The first and the third share a catalog; the second is the first to reach its own.
        const char *names[3] = {"value-classes-once-a", "value-classes-once-b", "value-classes-once-a"};
        size_t symbols[3]    = {0, 0, 0};
        for (size_t i = 0; i < 3; ++i) {
            v8::Isolate *isolate = runtimes[i]->GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = runtimes[i]->GetContext();
            v8::Context::Scope contextScope(context);
            Framework::Scripting::SetScriptingCatalog(isolate, names[i]);
            Framework::Scripting::Builtins::RegisterValueTypes(isolate, context->Global());
            symbols[i] = v8pp::metadata::catalog(names[i]).symbols().size();
        }
        EQUALS(symbols[0], size_t {5});
        EQUALS(symbols[1], size_t {5});
        EQUALS(symbols[2], size_t {5});

        const auto written = [](const char *name) {
            std::ostringstream text;
            v8pp::metadata::write_json(text, v8pp::metadata::catalog(name));
            return text.str();
        };
        STREQUALS(written("value-classes-once-a").c_str(), written("value-classes-once-b").c_str());

        for (auto &runtime : runtimes) {
            Framework::Scripting::Builtins::UnregisterAll(runtime->GetIsolate());
            Framework::Scripting::ClearScriptingCatalog(runtime->GetIsolate());
            runtime.reset();
        }
        engine.Shutdown();
    });
})