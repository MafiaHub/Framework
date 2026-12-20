/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "value_classes.h"

#include "../isolate_data.h"
#include "../scripting_catalog.h"
#include "color.h"
#include "quaternion.h"
#include "vector2.h"
#include "vector3.h"
#include "vector4.h"

#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

namespace Framework::Scripting::Builtins::ValueClasses {
    namespace {
        // The classes. What a script can see of them is what the v8pp classes they replace showed, down to the
        // errors: a method counts and checks its arguments as v8pp did, a constructor may be called without `new`,
        // toString prints a component as a C++ stream does. Components are the exception: they are plain fields
        // holding doubles.
        //
        // The fields are set in the constructor, always in the same order, so every instance of a class has one
        // shape, whether a script or New made it. Constructor functions rather than `class`, which cannot be called
        // without `new`.
        //
        // The script's value is an array: the five constructors, then one function per class that makes an
        // instance. Several literals: MSVC caps the length of one.
        const char *const kSource[] = {
            R"js((function () {
'use strict';

const count = (expected, got) => new Error('Argument count does not match function definition. Expected ' + expected + ' but got ' + got);
const notNumber = (value) => new Error('expected Number, typeof=' + typeof value);
const notOptional = (value) => new Error('expected Optional, typeof=' + typeof value);
const notObject = (value, name) =>
    value === null || (typeof value !== 'object' && typeof value !== 'function') ? new Error('expected Object, typeof=' + typeof value) : new Error('expected ' + name);

// Members and statics are enumerable, as those of the classes v8pp bound were: a for...in over a vector goes on
// to its methods, and Object.keys of a class lists its statics.
const define = (target, members) => {
    for (const key of Object.getOwnPropertyNames(members)) {
        Object.defineProperty(target, key, Object.getOwnPropertyDescriptor(members, key));
    }
};

// `prototype` stays writable, as a function's is and as that of the classes v8pp bound was. Made read-only here
// (defineProperty), V8 no longer folds `other instanceof Vector3` in the methods below to a constant: a.add(b) was
// measured at 7.5 ns against 1.9. A script that replaces it gets what it asked for: C++ goes by the first one.

// A component as a C++ stream prints a float: six significant digits, an exponent of at least two digits
// outside 1e-5..1e6.
const text = (value) => {
    if (typeof value !== 'number') return String(value);
    if (value !== value) return 'nan';
    if (value === Infinity) return 'inf';
    if (value === -Infinity) return '-inf';
    if (value === 0) return 1 / value < 0 ? '-0' : '0';
    const scientific = value.toExponential(5);
    const at = scientific.indexOf('e');
    const power = Number(scientific.slice(at + 1));
    if (power >= -4 && power < 6) return String(Number(value.toPrecision(6)));
    const digits = Math.abs(power);
    return scientific.slice(0, at).replace(/\.?0+$/, '') + (power < 0 ? 'e-' : 'e+') + (digits < 10 ? '0' : '') + digits;
};

// The smallest float step at one: glm's threshold for its float quaternions.
const epsilon = 1.1920928955078125e-7;
)js",
            R"js(
function Vector2(x, y) {
    if (arguments.length !== 2) throw count(2, arguments.length);
    if (typeof x !== 'number') throw notNumber(x);
    if (typeof y !== 'number') throw notNumber(y);
    if (new.target === undefined) return new Vector2(x, y);
    this.x = x;
    this.y = y;
}

define(Vector2.prototype, {
    add(other) {
        if (arguments.length !== 1) throw count(1, arguments.length);
        if (!(other instanceof Vector2)) throw notObject(other, 'Vector2');
        this.x += other.x;
        this.y += other.y;
        return this;
    },
    sub(other) {
        if (arguments.length !== 1) throw count(1, arguments.length);
        if (!(other instanceof Vector2)) throw notObject(other, 'Vector2');
        this.x -= other.x;
        this.y -= other.y;
        return this;
    },
    mul(scalar) {
        if (arguments.length !== 1) throw count(1, arguments.length);
        if (typeof scalar !== 'number') throw notNumber(scalar);
        this.x *= scalar;
        this.y *= scalar;
        return this;
    },
    div(scalar) {
        if (arguments.length !== 1) throw count(1, arguments.length);
        if (typeof scalar !== 'number') throw notNumber(scalar);
        this.x /= scalar;
        this.y /= scalar;
        return this;
    },
    dot(other) {
        if (arguments.length !== 1) throw count(1, arguments.length);
        if (!(other instanceof Vector2)) throw notObject(other, 'Vector2');
        return this.x * other.x + this.y * other.y;
    },
    normalize() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        const length = Math.sqrt(this.x * this.x + this.y * this.y);
        if (length > 0) {
            this.x /= length;
            this.y /= length;
        }
        return this;
    },
    lerp(target, t) {
        if (arguments.length !== 2) throw count(2, arguments.length);
        if (!(target instanceof Vector2)) throw notObject(target, 'Vector2');
        if (typeof t !== 'number') throw notNumber(t);
        this.x = this.x * (1 - t) + target.x * t;
        this.y = this.y * (1 - t) + target.y * t;
        return this;
    },
    set(x, y) {
        if (arguments.length !== 2) throw count(2, arguments.length);
        if (typeof x !== 'number') throw notNumber(x);
        if (typeof y !== 'number') throw notNumber(y);
        this.x = x;
        this.y = y;
        return this;
    },
    distance(other) {
        if (arguments.length !== 1) throw count(1, arguments.length);
        if (!(other instanceof Vector2)) throw notObject(other, 'Vector2');
        const x = other.x - this.x;
        const y = other.y - this.y;
        return Math.sqrt(x * x + y * y);
    },
    clone() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return new Vector2(this.x, this.y);
    },
    toString() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return 'Vector2(' + text(this.x) + ', ' + text(this.y) + ')';
    },
    toJSON() {
        return { x: this.x, y: this.y };
    },
    get length() {
        return Math.sqrt(this.x * this.x + this.y * this.y);
    },
    get lengthSquared() {
        return this.x * this.x + this.y * this.y;
    },
});

define(Vector2, {
    zero() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return new Vector2(0, 0);
    },
    one() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return new Vector2(1, 1);
    },
});
)js",
            R"js(
function Vector3(x, y, z) {
    if (arguments.length !== 3) throw count(3, arguments.length);
    if (typeof x !== 'number') throw notNumber(x);
    if (typeof y !== 'number') throw notNumber(y);
    if (typeof z !== 'number') throw notNumber(z);
    if (new.target === undefined) return new Vector3(x, y, z);
    this.x = x;
    this.y = y;
    this.z = z;
}

define(Vector3.prototype, {
    add(other) {
        if (arguments.length !== 1) throw count(1, arguments.length);
        if (!(other instanceof Vector3)) throw notObject(other, 'Vector3');
        this.x += other.x;
        this.y += other.y;
        this.z += other.z;
        return this;
    },
    sub(other) {
        if (arguments.length !== 1) throw count(1, arguments.length);
        if (!(other instanceof Vector3)) throw notObject(other, 'Vector3');
        this.x -= other.x;
        this.y -= other.y;
        this.z -= other.z;
        return this;
    },
    mul(scalar) {
        if (arguments.length !== 1) throw count(1, arguments.length);
        if (typeof scalar !== 'number') throw notNumber(scalar);
        this.x *= scalar;
        this.y *= scalar;
        this.z *= scalar;
        return this;
    },
    div(scalar) {
        if (arguments.length !== 1) throw count(1, arguments.length);
        if (typeof scalar !== 'number') throw notNumber(scalar);
        this.x /= scalar;
        this.y /= scalar;
        this.z /= scalar;
        return this;
    },
    dot(other) {
        if (arguments.length !== 1) throw count(1, arguments.length);
        if (!(other instanceof Vector3)) throw notObject(other, 'Vector3');
        return this.x * other.x + this.y * other.y + this.z * other.z;
    },
    cross(other) {
        if (arguments.length !== 1) throw count(1, arguments.length);
        if (!(other instanceof Vector3)) throw notObject(other, 'Vector3');
        const x = this.y * other.z - other.y * this.z;
        const y = this.z * other.x - other.z * this.x;
        const z = this.x * other.y - other.x * this.y;
        this.x = x;
        this.y = y;
        this.z = z;
        return this;
    },
    normalize() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        const length = Math.sqrt(this.x * this.x + this.y * this.y + this.z * this.z);
        if (length > 0) {
            this.x /= length;
            this.y /= length;
            this.z /= length;
        }
        return this;
    },
    lerp(target, t) {
        if (arguments.length !== 2) throw count(2, arguments.length);
        if (!(target instanceof Vector3)) throw notObject(target, 'Vector3');
        if (typeof t !== 'number') throw notNumber(t);
        this.x = this.x * (1 - t) + target.x * t;
        this.y = this.y * (1 - t) + target.y * t;
        this.z = this.z * (1 - t) + target.z * t;
        return this;
    },
    set(x, y, z) {
        if (arguments.length !== 3) throw count(3, arguments.length);
        if (typeof x !== 'number') throw notNumber(x);
        if (typeof y !== 'number') throw notNumber(y);
        if (typeof z !== 'number') throw notNumber(z);
        this.x = x;
        this.y = y;
        this.z = z;
        return this;
    },
    distance(other) {
        if (arguments.length !== 1) throw count(1, arguments.length);
        if (!(other instanceof Vector3)) throw notObject(other, 'Vector3');
        const x = other.x - this.x;
        const y = other.y - this.y;
        const z = other.z - this.z;
        return Math.sqrt(x * x + y * y + z * z);
    },
    clone() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return new Vector3(this.x, this.y, this.z);
    },
    toString() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return 'Vector3(' + text(this.x) + ', ' + text(this.y) + ', ' + text(this.z) + ')';
    },
    toJSON() {
        return { x: this.x, y: this.y, z: this.z };
    },
    get length() {
        return Math.sqrt(this.x * this.x + this.y * this.y + this.z * this.z);
    },
    get lengthSquared() {
        return this.x * this.x + this.y * this.y + this.z * this.z;
    },
});

define(Vector3, {
    zero() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return new Vector3(0, 0, 0);
    },
    one() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return new Vector3(1, 1, 1);
    },
    up() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return new Vector3(0, 1, 0);
    },
    forward() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return new Vector3(0, 0, 1);
    },
    right() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return new Vector3(1, 0, 0);
    },
});
)js",
            R"js(
function Vector4(x, y, z, w) {
    if (arguments.length !== 4) throw count(4, arguments.length);
    if (typeof x !== 'number') throw notNumber(x);
    if (typeof y !== 'number') throw notNumber(y);
    if (typeof z !== 'number') throw notNumber(z);
    if (typeof w !== 'number') throw notNumber(w);
    if (new.target === undefined) return new Vector4(x, y, z, w);
    this.x = x;
    this.y = y;
    this.z = z;
    this.w = w;
}

define(Vector4.prototype, {
    add(other) {
        if (arguments.length !== 1) throw count(1, arguments.length);
        if (!(other instanceof Vector4)) throw notObject(other, 'Vector4');
        this.x += other.x;
        this.y += other.y;
        this.z += other.z;
        this.w += other.w;
        return this;
    },
    sub(other) {
        if (arguments.length !== 1) throw count(1, arguments.length);
        if (!(other instanceof Vector4)) throw notObject(other, 'Vector4');
        this.x -= other.x;
        this.y -= other.y;
        this.z -= other.z;
        this.w -= other.w;
        return this;
    },
    mul(scalar) {
        if (arguments.length !== 1) throw count(1, arguments.length);
        if (typeof scalar !== 'number') throw notNumber(scalar);
        this.x *= scalar;
        this.y *= scalar;
        this.z *= scalar;
        this.w *= scalar;
        return this;
    },
    div(scalar) {
        if (arguments.length !== 1) throw count(1, arguments.length);
        if (typeof scalar !== 'number') throw notNumber(scalar);
        this.x /= scalar;
        this.y /= scalar;
        this.z /= scalar;
        this.w /= scalar;
        return this;
    },
    dot(other) {
        if (arguments.length !== 1) throw count(1, arguments.length);
        if (!(other instanceof Vector4)) throw notObject(other, 'Vector4');
        return this.x * other.x + this.y * other.y + this.z * other.z + this.w * other.w;
    },
    distance(other) {
        if (arguments.length !== 1) throw count(1, arguments.length);
        if (!(other instanceof Vector4)) throw notObject(other, 'Vector4');
        const x = other.x - this.x;
        const y = other.y - this.y;
        const z = other.z - this.z;
        const w = other.w - this.w;
        return Math.sqrt(x * x + y * y + z * z + w * w);
    },
    normalize() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        const length = Math.sqrt(this.x * this.x + this.y * this.y + this.z * this.z + this.w * this.w);
        if (length > 0) {
            this.x /= length;
            this.y /= length;
            this.z /= length;
            this.w /= length;
        }
        return this;
    },
    lerp(target, t) {
        if (arguments.length !== 2) throw count(2, arguments.length);
        if (!(target instanceof Vector4)) throw notObject(target, 'Vector4');
        if (typeof t !== 'number') throw notNumber(t);
        this.x = this.x * (1 - t) + target.x * t;
        this.y = this.y * (1 - t) + target.y * t;
        this.z = this.z * (1 - t) + target.z * t;
        this.w = this.w * (1 - t) + target.w * t;
        return this;
    },
    set(x, y, z, w) {
        if (arguments.length !== 4) throw count(4, arguments.length);
        if (typeof x !== 'number') throw notNumber(x);
        if (typeof y !== 'number') throw notNumber(y);
        if (typeof z !== 'number') throw notNumber(z);
        if (typeof w !== 'number') throw notNumber(w);
        this.x = x;
        this.y = y;
        this.z = z;
        this.w = w;
        return this;
    },
    clone() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return new Vector4(this.x, this.y, this.z, this.w);
    },
    toString() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return 'Vector4(' + text(this.x) + ', ' + text(this.y) + ', ' + text(this.z) + ', ' + text(this.w) + ')';
    },
    toJSON() {
        return { x: this.x, y: this.y, z: this.z, w: this.w };
    },
    get length() {
        return Math.sqrt(this.x * this.x + this.y * this.y + this.z * this.z + this.w * this.w);
    },
    get lengthSquared() {
        return this.x * this.x + this.y * this.y + this.z * this.z + this.w * this.w;
    },
});

define(Vector4, {
    zero() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return new Vector4(0, 0, 0, 0);
    },
    one() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return new Vector4(1, 1, 1, 1);
    },
});
)js",
            R"js(
function Quaternion(w, x, y, z) {
    if (arguments.length !== 4) throw count(4, arguments.length);
    if (typeof w !== 'number') throw notNumber(w);
    if (typeof x !== 'number') throw notNumber(x);
    if (typeof y !== 'number') throw notNumber(y);
    if (typeof z !== 'number') throw notNumber(z);
    if (new.target === undefined) return new Quaternion(w, x, y, z);
    this.w = w;
    this.x = x;
    this.y = y;
    this.z = z;
}

define(Quaternion.prototype, {
    mul(other) {
        if (arguments.length !== 1) throw count(1, arguments.length);
        if (!(other instanceof Quaternion)) throw notObject(other, 'Quaternion');
        const w = this.w * other.w - this.x * other.x - this.y * other.y - this.z * other.z;
        const x = this.w * other.x + this.x * other.w + this.y * other.z - this.z * other.y;
        const y = this.w * other.y + this.y * other.w + this.z * other.x - this.x * other.z;
        const z = this.w * other.z + this.z * other.w + this.x * other.y - this.y * other.x;
        this.w = w;
        this.x = x;
        this.y = y;
        this.z = z;
        return this;
    },
    normalize() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        const squared = this.w * this.w + this.x * this.x + this.y * this.y + this.z * this.z;
        // No direction to normalize toward: the identity rather than NaNs.
        if (!(squared > 0)) {
            this.w = 1;
            this.x = 0;
            this.y = 0;
            this.z = 0;
            return this;
        }
        const scale = 1 / Math.sqrt(squared);
        this.w *= scale;
        this.x *= scale;
        this.y *= scale;
        this.z *= scale;
        return this;
    },
    conjugate() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return new Quaternion(this.w, -this.x, -this.y, -this.z);
    },
    inverse() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        const squared = this.w * this.w + this.x * this.x + this.y * this.y + this.z * this.z;
        return new Quaternion(this.w / squared, -this.x / squared, -this.y / squared, -this.z / squared);
    },
    slerp(target, t) {
        if (arguments.length !== 2) throw count(2, arguments.length);
        if (!(target instanceof Quaternion)) throw notObject(target, 'Quaternion');
        if (typeof t !== 'number') throw notNumber(t);
        let w = target.w;
        let x = target.x;
        let y = target.y;
        let z = target.z;
        let cosine = this.w * w + this.x * x + this.y * y + this.z * z;
        // The short way round.
        if (cosine < 0) {
            w = -w;
            x = -x;
            y = -y;
            z = -z;
            cosine = -cosine;
        }
        let from = 1 - t;
        let to = t;
        // Nearly the same rotation: the sine below would divide by zero, and a straight line is as good.
        if (!(cosine > 1 - epsilon)) {
            const angle = Math.acos(cosine);
            const sine = Math.sin(angle);
            from = Math.sin((1 - t) * angle) / sine;
            to = Math.sin(t * angle) / sine;
        }
        this.w = this.w * from + w * to;
        this.x = this.x * from + x * to;
        this.y = this.y * from + y * to;
        this.z = this.z * from + z * to;
        return this;
    },
    dot(other) {
        if (arguments.length !== 1) throw count(1, arguments.length);
        if (!(other instanceof Quaternion)) throw notObject(other, 'Quaternion');
        return this.w * other.w + this.x * other.x + this.y * other.y + this.z * other.z;
    },
    rotateVector(vector) {
        if (arguments.length !== 1) throw count(1, arguments.length);
        if (!(vector instanceof Vector3)) throw notObject(vector, 'Vector3');
        const ux = this.y * vector.z - vector.y * this.z;
        const uy = this.z * vector.x - vector.z * this.x;
        const uz = this.x * vector.y - vector.x * this.y;
        const uux = this.y * uz - uy * this.z;
        const uuy = this.z * ux - uz * this.x;
        const uuz = this.x * uy - ux * this.y;
        return new Vector3(vector.x + (ux * this.w + uux) * 2, vector.y + (uy * this.w + uuy) * 2, vector.z + (uz * this.w + uuz) * 2);
    },
    toEuler() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        const pitchY = 2 * (this.y * this.z + this.w * this.x);
        const pitchX = this.w * this.w - this.x * this.x - this.y * this.y + this.z * this.z;
        // Both zero is a singularity atan2 cannot answer.
        const pitch = Math.abs(pitchX) <= epsilon && Math.abs(pitchY) <= epsilon ? 2 * Math.atan2(this.x, this.w) : Math.atan2(pitchY, pitchX);
        const yaw = Math.asin(Math.min(Math.max(-2 * (this.x * this.z - this.w * this.y), -1), 1));
        const rollY = 2 * (this.x * this.y + this.w * this.z);
        const rollX = this.w * this.w + this.x * this.x - this.y * this.y - this.z * this.z;
        const roll = Math.abs(rollX) <= epsilon && Math.abs(rollY) <= epsilon ? 0 : Math.atan2(rollY, rollX);
        return new Vector3(pitch, yaw, roll);
    },
    set(w, x, y, z) {
        if (arguments.length !== 4) throw count(4, arguments.length);
        if (typeof w !== 'number') throw notNumber(w);
        if (typeof x !== 'number') throw notNumber(x);
        if (typeof y !== 'number') throw notNumber(y);
        if (typeof z !== 'number') throw notNumber(z);
        this.w = w;
        this.x = x;
        this.y = y;
        this.z = z;
        return this;
    },
    clone() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return new Quaternion(this.w, this.x, this.y, this.z);
    },
    toString() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return 'Quaternion(' + text(this.w) + ', ' + text(this.x) + ', ' + text(this.y) + ', ' + text(this.z) + ')';
    },
    toJSON() {
        return { w: this.w, x: this.x, y: this.y, z: this.z };
    },
    get length() {
        return Math.sqrt(this.w * this.w + this.x * this.x + this.y * this.y + this.z * this.z);
    },
    get lengthSquared() {
        return this.w * this.w + this.x * this.x + this.y * this.y + this.z * this.z;
    },
});

define(Quaternion, {
    identity() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return new Quaternion(1, 0, 0, 0);
    },
    fromEuler(pitch, yaw, roll) {
        if (arguments.length !== 3) throw count(3, arguments.length);
        if (typeof pitch !== 'number') throw notNumber(pitch);
        if (typeof yaw !== 'number') throw notNumber(yaw);
        if (typeof roll !== 'number') throw notNumber(roll);
        const cx = Math.cos(pitch * 0.5);
        const cy = Math.cos(yaw * 0.5);
        const cz = Math.cos(roll * 0.5);
        const sx = Math.sin(pitch * 0.5);
        const sy = Math.sin(yaw * 0.5);
        const sz = Math.sin(roll * 0.5);
        return new Quaternion(cx * cy * cz + sx * sy * sz, sx * cy * cz - cx * sy * sz, cx * sy * cz + sx * cy * sz, cx * cy * sz - sx * sy * cz);
    },
    fromAxisAngle(axis, angle) {
        if (arguments.length !== 2) throw count(2, arguments.length);
        if (!(axis instanceof Vector3)) throw notObject(axis, 'Vector3');
        if (typeof angle !== 'number') throw notNumber(angle);
        const squared = axis.x * axis.x + axis.y * axis.y + axis.z * axis.z;
        if (squared < 1e-12) return new Quaternion(1, 0, 0, 0);
        const scale = Math.sin(angle * 0.5) / Math.sqrt(squared);
        return new Quaternion(Math.cos(angle * 0.5), axis.x * scale, axis.y * scale, axis.z * scale);
    },
});
)js",
            R"js(
// Unlike the others: any arguments, and whatever is not a number is its default.
function Color(r, g, b, a) {
    if (new.target === undefined) return new Color(r, g, b, a);
    this.r = typeof r === 'number' ? r : 0;
    this.g = typeof g === 'number' ? g : 0;
    this.b = typeof b === 'number' ? b : 0;
    this.a = typeof a === 'number' ? a : 1;
}

// A component as the byte C++ packs it into, which rounds the float the component becomes there.
const byte = (value) => {
    const scaled = Math.round(Math.fround(Math.fround(value) * 255));
    return scaled > 255 ? 255 : scaled > 0 ? scaled : 0;
};
const pair = (value) => (value < 16 ? '0' : '') + value.toString(16);

// A hex colour was read as UTF-8 when fromHex was native, and its length and pairs counted in bytes: a character
// outside ASCII stands here for as many characters as it had bytes, none of them a digit.
const outsideAscii = /[^\x00-\x7f]/gu;
const asItsBytes = (character) => {
    const point = character.codePointAt(0);
    return '\x80'.repeat(point < 0x800 ? 2 : point < 0x10000 ? 3 : 4);
};

// Two characters of a hex colour as C's strtol reads them: blanks, a sign, then digits up to the first that is
// not one. No digit at all is a failure (NaN).
const parsePair = (hex, at) => {
    let index = at;
    const end = at + 2;
    while (index < end && ' \t\n\v\f\r'.includes(hex[index])) ++index;
    let sign = 1;
    if (index < end && (hex[index] === '+' || hex[index] === '-')) {
        if (hex[index] === '-') sign = -1;
        ++index;
    }
    let value = NaN;
    for (; index < end; ++index) {
        const digit = '0123456789abcdef'.indexOf(hex[index].toLowerCase());
        if (digit < 0) break;
        value = (value !== value ? 0 : value * 16) + digit;
    }
    return sign * value;
};

define(Color.prototype, {
    lerp(target, t) {
        if (arguments.length !== 2) throw count(2, arguments.length);
        if (!(target instanceof Color)) throw notObject(target, 'Color');
        if (typeof t !== 'number') throw notNumber(t);
        this.r = this.r * (1 - t) + target.r * t;
        this.g = this.g * (1 - t) + target.g * t;
        this.b = this.b * (1 - t) + target.b * t;
        this.a = this.a * (1 - t) + target.a * t;
        return this;
    },
    set(r, g, b, a) {
        if (arguments.length < 3 || arguments.length > 4) throw count(4, arguments.length);
        if (typeof r !== 'number') throw notNumber(r);
        if (typeof g !== 'number') throw notNumber(g);
        if (typeof b !== 'number') throw notNumber(b);
        if (a === undefined || a === null) a = 1;
        else if (typeof a !== 'number') throw notOptional(a);
        this.r = r;
        this.g = g;
        this.b = b;
        this.a = a;
        return this;
    },
    clone() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return new Color(this.r, this.g, this.b, this.a);
    },
    toHex(includeAlpha) {
        if (arguments.length > 1) throw count(1, arguments.length);
        if (includeAlpha !== undefined && includeAlpha !== null && typeof includeAlpha !== 'boolean') throw notOptional(includeAlpha);
        const hex = '#' + pair(byte(this.r)) + pair(byte(this.g)) + pair(byte(this.b));
        return includeAlpha === true ? hex + pair(byte(this.a)) : hex;
    },
    toString() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return 'Color(' + text(this.r) + ', ' + text(this.g) + ', ' + text(this.b) + ', ' + text(this.a) + ')';
    },
    toJSON() {
        return { r: this.r, g: this.g, b: this.b, a: this.a };
    },
});

define(Color, {
    fromHex(hex) {
        if (arguments.length !== 1) throw count(1, arguments.length);
        if (typeof hex !== 'string' && typeof hex !== 'number') throw new Error('expected String, typeof=' + typeof hex);
        hex = String(hex).replace(outsideAscii, asItsBytes);
        if (hex[0] === '#') hex = hex.slice(1);
        const color = new Color(1, 1, 1, 1);
        if (hex.length !== 6 && hex.length !== 8) return color;
        // A pair that does not parse leaves it and the ones after it at one.
        const r = parsePair(hex, 0);
        if (r !== r) return color;
        color.r = r / 255;
        const g = parsePair(hex, 2);
        if (g !== g) return color;
        color.g = g / 255;
        const b = parsePair(hex, 4);
        if (b !== b) return color;
        color.b = b / 255;
        if (hex.length === 8) {
            const a = parsePair(hex, 6);
            if (a === a) color.a = a / 255;
        }
        return color;
    },
    fromRGB(r, g, b, a) {
        if (arguments.length < 3 || arguments.length > 4) throw count(4, arguments.length);
        if (typeof r !== 'number') throw notNumber(r);
        if (typeof g !== 'number') throw notNumber(g);
        if (typeof b !== 'number') throw notNumber(b);
        if (a === undefined || a === null) a = 255;
        else if (typeof a !== 'number') throw notOptional(a);
        return new Color(r / 255, g / 255, b / 255, a / 255);
    },
    white() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return new Color(1, 1, 1, 1);
    },
    black() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return new Color(0, 0, 0, 1);
    },
    red() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return new Color(1, 0, 0, 1);
    },
    green() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return new Color(0, 1, 0, 1);
    },
    blue() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return new Color(0, 0, 1, 1);
    },
    yellow() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return new Color(1, 1, 0, 1);
    },
    cyan() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return new Color(0, 1, 1, 1);
    },
    magenta() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return new Color(1, 0, 1, 1);
    },
    transparent() {
        if (arguments.length !== 0) throw count(0, arguments.length);
        return new Color(0, 0, 0, 0);
    },
});
)js",
            R"js(
// The first instance of each holds fractions, so V8 lays the fields out for doubles from the start: a class whose
// first instances held small integers is laid out again, and the code compiled for it thrown away, the first time
// one holds a fraction.
new Vector2(0.5, 0.5);
new Vector3(0.5, 0.5, 0.5);
new Vector4(0.5, 0.5, 0.5, 0.5);
new Quaternion(0.5, 0.5, 0.5, 0.5);
new Color(0.5, 0.5, 0.5, 0.5);

return [
    Vector2,
    Vector3,
    Vector4,
    Quaternion,
    Color,
    (x, y) => new Vector2(x, y),
    (x, y, z) => new Vector3(x, y, z),
    (x, y, z, w) => new Vector4(x, y, z, w),
    (w, x, y, z) => new Quaternion(w, x, y, z),
    (r, g, b, a) => new Color(r, g, b, a),
];
})())js",
        };

        struct KindInfo {
            const char *name;
            size_t count;
            const char *components[kMaxComponents];
        };

        constexpr KindInfo kInfo[kKinds] = {
            {"Vector2", 2, {"x", "y"}},
            {"Vector3", 3, {"x", "y", "z"}},
            {"Vector4", 4, {"x", "y", "z", "w"}},
            {"Quaternion", 4, {"w", "x", "y", "z"}},
            {"Color", 4, {"r", "g", "b", "a"}},
        };

        // What an isolate keeps of the classes of its context. Used with the isolate held.
        struct Classes {
            v8::Global<v8::Context> context;
            v8::Global<v8::Function> constructors[kKinds];
            v8::Global<v8::Object> prototypes[kKinds];
            v8::Global<v8::Function> factories[kKinds];
            v8::Global<v8::String> components[kKinds][kMaxComponents];
        };

        // The classes are never freed behind an isolate's back: one disposed without Uninstall leaves handles that
        // must not be reset at exit.
        IsolateLocal<Classes> &Table() {
            static IsolateLocal<Classes> table;
            return table;
        }

        // The compiled script, kept for the next isolate, which then neither parses nor compiles it.
        struct CodeCache {
            std::mutex mutex;
            std::shared_ptr<const std::vector<uint8_t>> data;
        };

        CodeCache &GetCodeCache() {
            static CodeCache cache;
            return cache;
        }

        // Keeps what `script` compiled for the next isolate, in place of `replaced`: nothing, or the cache V8 would
        // not take. After the script's run, so the cache holds what the run compiled too.
        void KeepCodeCache(v8::Local<v8::Script> script, const std::shared_ptr<const std::vector<uint8_t>> &replaced) {
            const std::unique_ptr<v8::ScriptCompiler::CachedData> made {v8::ScriptCompiler::CreateCodeCache(script->GetUnboundScript())};
            if (!made || made->length <= 0) {
                return;
            }
            auto bytes       = std::make_shared<const std::vector<uint8_t>>(made->data, made->data + made->length);
            CodeCache &cache = GetCodeCache();
            const std::lock_guard lock(cache.mutex);
            if (cache.data == replaced) {
                cache.data = std::move(bytes);
            }
        }

        v8::MaybeLocal<v8::Value> RunSource(v8::Isolate *isolate, v8::Local<v8::Context> context) {
            std::string text;
            for (const char *part : kSource) {
                text += part;
            }
            v8::Local<v8::String> code;
            if (!v8::String::NewFromUtf8(isolate, text.data(), v8::NewStringType::kNormal, static_cast<int>(text.size())).ToLocal(&code)) {
                return {};
            }
            const v8::ScriptOrigin origin(v8::String::NewFromUtf8Literal(isolate, "framework:value_classes"));

            CodeCache &cache = GetCodeCache();
            std::shared_ptr<const std::vector<uint8_t>> cached;
            {
                const std::lock_guard lock(cache.mutex);
                cached = cache.data;
            }

            v8::Local<v8::Script> script;
            if (cached) {
                // V8 reads the bytes during the compile only, and frees the CachedData but not bytes it does not own.
                // A cache it rejects is ignored: the source is compiled as if there were none. V8's flags changed
                // since it was made, say (v8.setFlagsFromString), and every later isolate would be refused the same
                // bytes: this one's compile replaces them.
                v8::ScriptCompiler::Source source(code, origin, new v8::ScriptCompiler::CachedData(cached->data(), static_cast<int>(cached->size()), v8::ScriptCompiler::CachedData::BufferNotOwned));
                if (!v8::ScriptCompiler::Compile(context, &source, v8::ScriptCompiler::kConsumeCodeCache).ToLocal(&script)) {
                    return {};
                }
                const bool rejected              = source.GetCachedData()->rejected;
                v8::MaybeLocal<v8::Value> result = script->Run(context);
                if (rejected) {
                    KeepCodeCache(script, cached);
                }
                return result;
            }

            v8::ScriptCompiler::Source source(code, origin);
            if (!v8::ScriptCompiler::Compile(context, &source).ToLocal(&script)) {
                return {};
            }
            v8::MaybeLocal<v8::Value> result = script->Run(context);
            KeepCodeCache(script, nullptr);
            return result;
        }

        void Declare(v8::Isolate *isolate) {
            const CatalogWriteLock declaring;
            v8pp::metadata::registry &catalog = GetScriptingCatalog(isolate);
            // Once per catalog: every runtime of a server shares one, and declaring again only writes the same
            // entries over themselves. Under the lock above.
            static std::unordered_set<const v8pp::metadata::registry *> declared;
            if (!declared.insert(&catalog).second) {
                return;
            }
            Vector2::Declare(catalog);
            Vector3::Declare(catalog);
            Vector4::Declare(catalog);
            Quaternion::Declare(catalog);
            Color::Declare(catalog);
        }

        // The isolate's classes, those of `context`: built if it has none or has another context's. Null when the
        // script did not run, with its exception left in the isolate.
        Classes *ClassesOf(v8::Isolate *isolate, v8::Local<v8::Context> context) {
            Classes *existing = Table().Find(isolate);
            if (existing != nullptr && existing->context == context) {
                return existing;
            }

            v8::HandleScope scope(isolate);
            v8::Context::Scope contextScope(context);
            v8::Local<v8::Value> made;
            if (!RunSource(isolate, context).ToLocal(&made) || !made->IsArray()) {
                return nullptr;
            }
            v8::Local<v8::Array> parts = made.As<v8::Array>();

            auto classes = std::make_unique<Classes>();
            classes->context.Reset(isolate, context);
            for (size_t kind = 0; kind < kKinds; ++kind) {
                v8::Local<v8::Value> constructor;
                v8::Local<v8::Value> prototype;
                v8::Local<v8::Value> factory;
                if (!parts->Get(context, static_cast<uint32_t>(kind)).ToLocal(&constructor) || !constructor->IsFunction() || !parts->Get(context, static_cast<uint32_t>(kKinds + kind)).ToLocal(&factory) || !factory->IsFunction()
                    || !constructor.As<v8::Function>()->Get(context, v8::String::NewFromUtf8Literal(isolate, "prototype")).ToLocal(&prototype) || !prototype->IsObject()) {
                    return nullptr;
                }
                classes->constructors[kind].Reset(isolate, constructor.As<v8::Function>());
                classes->prototypes[kind].Reset(isolate, prototype.As<v8::Object>());
                classes->factories[kind].Reset(isolate, factory.As<v8::Function>());
                for (size_t component = 0; component < kInfo[kind].count; ++component) {
                    classes->components[kind][component].Reset(isolate, v8::String::NewFromUtf8(isolate, kInfo[kind].components[component], v8::NewStringType::kInternalized).ToLocalChecked());
                }
            }

            Classes *installed = classes.release();
            Table().Set(isolate, installed);
            // Whoever is in this isolate is here: nobody is using the classes of the context it had before.
            delete existing;
            Declare(isolate);
            return installed;
        }

        Classes *CurrentClasses(v8::Isolate *isolate) {
            if (Classes *classes = Table().Find(isolate)) {
                return classes;
            }
            return ClassesOf(isolate, isolate->GetCurrentContext());
        }

        // A script's subclass is an instance too, so this goes up the prototype chain, by hand: `instanceof` would
        // ask the script (Symbol.hasInstance), and so would the prototype of a proxy.
        constexpr int kMaxChain = 32;

        bool Inherits(v8::Local<v8::Object> object, const v8::Global<v8::Object> &prototype) {
            v8::Local<v8::Value> at = object;
            for (int depth = 0; depth < kMaxChain; ++depth) {
                if (!at->IsObject() || at->IsProxy()) {
                    return false;
                }
                at = at.As<v8::Object>()->GetPrototypeV2();
                if (prototype == at) {
                    return true;
                }
            }
            return false;
        }

        enum class ReadResult {
            Read,
            NotInstance,
            // With the component's index in `failed`.
            NotNumber,
            // A getter the script gave its vector threw: the exception is the isolate's.
            Threw
        };

        // The components are read one named property at a time: V8 has nothing cheaper for a plain object that
        // does not run script.
        ReadResult ReadComponents(v8::Isolate *isolate, const Classes &classes, v8::Local<v8::Object> object, size_t index, double *components, size_t &failed) {
            v8::Local<v8::Context> context = isolate->GetCurrentContext();
            for (size_t component = 0; component < kInfo[index].count; ++component) {
                v8::Local<v8::Value> value;
                if (!object->Get(context, classes.components[index][component].Get(isolate)).ToLocal(&value)) {
                    return ReadResult::Threw;
                }
                if (!value->IsNumber()) {
                    failed = component;
                    return ReadResult::NotNumber;
                }
                components[component] = value.As<v8::Number>()->Value();
            }
            return ReadResult::Read;
        }

        ReadResult ReadValue(v8::Isolate *isolate, v8::Local<v8::Value> value, size_t index, double *components, size_t &failed) {
            const Classes *classes = Table().Find(isolate);
            if (classes == nullptr || value.IsEmpty() || !value->IsObject() || !Inherits(value.As<v8::Object>(), classes->prototypes[index])) {
                return ReadResult::NotInstance;
            }
            return ReadComponents(isolate, *classes, value.As<v8::Object>(), index, components, failed);
        }

        v8::Local<v8::Value> TypeError(v8::Isolate *isolate, const std::string &message) {
            return v8::Exception::TypeError(v8::String::NewFromUtf8(isolate, message.c_str()).ToLocalChecked());
        }

        std::string NotNumber(size_t index, size_t component) {
            return std::string(kInfo[index].name) + "." + kInfo[index].components[component] + " must be a number";
        }
    } // namespace

    size_t ComponentCount(Kind kind) {
        return kInfo[static_cast<size_t>(kind)].count;
    }

    void Install(v8::Isolate *isolate, v8::Local<v8::Context> context, v8::Local<v8::Object> global) {
        v8::HandleScope scope(isolate);
        const Classes *classes = ClassesOf(isolate, context);
        if (classes == nullptr || global.IsEmpty()) {
            return;
        }
        for (size_t kind = 0; kind < kKinds; ++kind) {
            global->Set(context, v8::String::NewFromUtf8(isolate, kInfo[kind].name).ToLocalChecked(), classes->constructors[kind].Get(isolate)).Check();
        }
    }

    void Publish(v8::Isolate *isolate, v8::Local<v8::Object> target, Kind kind) {
        v8::HandleScope scope(isolate);
        const Classes *classes = CurrentClasses(isolate);
        if (classes == nullptr) {
            return;
        }
        const size_t index = static_cast<size_t>(kind);
        target->Set(isolate->GetCurrentContext(), v8::String::NewFromUtf8(isolate, kInfo[index].name).ToLocalChecked(), classes->constructors[index].Get(isolate)).Check();
    }

    void Uninstall(v8::Isolate *isolate) {
        Classes *classes = Table().Find(isolate);
        if (classes == nullptr) {
            return;
        }
        Table().Erase(isolate);
        delete classes;
    }

    namespace {
        // Built without script: the class's prototype and its components, which is all Read, IsInstance and a
        // transfer ask of one. Without the classes it is a plain object with the components. Nothing here goes
        // through a V8 scope that clears what the isolate has thrown.
        v8::Local<v8::Object> NewWithoutScript(v8::Isolate *isolate, const Classes *classes, size_t index, v8::Local<v8::Value> *values) {
            const size_t count = kInfo[index].count;
            v8::Local<v8::Name> names[kMaxComponents];
            for (size_t component = 0; component < count; ++component) {
                names[component] = classes != nullptr ? classes->components[index][component].Get(isolate) : v8::String::NewFromUtf8(isolate, kInfo[index].components[component], v8::NewStringType::kInternalized).ToLocalChecked();
            }
            const v8::Local<v8::Value> prototype = classes != nullptr ? classes->prototypes[index].Get(isolate).As<v8::Value>() : v8::Object::New(isolate)->GetPrototypeV2();
            return v8::Object::New(isolate, prototype, names, values, count);
        }
    } // namespace

    v8::Local<v8::Object> New(v8::Isolate *isolate, Kind kind, const double *components) {
        v8::EscapableHandleScope scope(isolate);
        const size_t index = static_cast<size_t>(kind);
        const size_t count = kInfo[index].count;
        v8::Local<v8::Value> arguments[kMaxComponents];
        for (size_t component = 0; component < count; ++component) {
            arguments[component] = v8::Number::New(isolate, components[component]);
        }

        // An isolate already terminating runs no script, and is left as it is. Asked before anything else: the
        // scope below, like every call that may run script, takes back a termination on its way out, and the
        // script being stopped would carry on.
        if (isolate->IsExecutionTerminating()) {
            return scope.Escape(NewWithoutScript(isolate, Table().Find(isolate), index, arguments));
        }

        // A call that ends outside any other is where V8 runs the microtasks of an isolate left to its own policy
        // (the client's), and host code building a vector between two passes is such a call. They wait for the
        // next checkpoint, as they did when a vector was built without script.
        const v8::Isolate::SuppressMicrotaskExecutionScope noMicrotasks(isolate);
        bool terminated = false;
        v8::Local<v8::Object> object;
        {
            v8::TryCatch caught(isolate);
            const Classes *classes = CurrentClasses(isolate);
            // Through a function of the script that calls `new`, measured faster than Function::NewInstance on the
            // constructor. Either way the object has the shape of one a script made.
            v8::Local<v8::Value> made;
            if (classes != nullptr && classes->factories[index].Get(isolate)->Call(isolate->GetCurrentContext(), v8::Undefined(isolate), static_cast<int>(count), arguments).ToLocal(&made) && made->IsObject()) {
                return scope.Escape(made.As<v8::Object>());
            }

            // The script did not run: the stack is at its limit, or the isolate was told to stop. Callers put what
            // this returns straight into an array or a property (v8pp's converters do), so they get the object all
            // the same, built without script. A termination that landed in the call is taken back and asked for
            // again, to land once the caller has returned, where it would have without that call; anything else
            // thrown is dropped.
            terminated = caught.HasTerminated() || isolate->IsExecutionTerminating();
            if (terminated) {
                isolate->CancelTerminateExecution();
            }
            caught.Reset();
            object = NewWithoutScript(isolate, classes, index, arguments);
        }
        if (terminated) {
            isolate->TerminateExecution();
        }
        return scope.Escape(object);
    }

    bool IsInstance(v8::Isolate *isolate, v8::Local<v8::Value> value, Kind kind) {
        if (value.IsEmpty() || !value->IsObject()) {
            return false;
        }
        const Classes *classes = Table().Find(isolate);
        return classes != nullptr && Inherits(value.As<v8::Object>(), classes->prototypes[static_cast<size_t>(kind)]);
    }

    std::optional<Kind> KindOf(v8::Isolate *isolate, v8::Local<v8::Object> object) {
        const Classes *classes = Table().Find(isolate);
        if (classes == nullptr) {
            return std::nullopt;
        }
        v8::Local<v8::Value> at = object;
        for (int depth = 0; depth < kMaxChain; ++depth) {
            if (!at->IsObject() || at->IsProxy()) {
                return std::nullopt;
            }
            at = at.As<v8::Object>()->GetPrototypeV2();
            for (size_t kind = 0; kind < kKinds; ++kind) {
                if (classes->prototypes[kind] == at) {
                    return static_cast<Kind>(kind);
                }
            }
        }
        return std::nullopt;
    }

    bool Read(v8::Isolate *isolate, v8::Local<v8::Value> value, Kind kind, double *components) {
        size_t failed           = 0;
        const ReadResult result = ReadValue(isolate, value, static_cast<size_t>(kind), components, failed);
        if (result == ReadResult::NotNumber) {
            isolate->ThrowException(TypeError(isolate, NotNumber(static_cast<size_t>(kind), failed)));
        }
        return result == ReadResult::Read;
    }

    bool ReadForTransfer(v8::Isolate *isolate, v8::Local<v8::Object> object, Kind kind, double *components) {
        const Classes *classes = Table().Find(isolate);
        size_t failed          = 0;
        return classes != nullptr && ReadComponents(isolate, *classes, object, static_cast<size_t>(kind), components, failed) == ReadResult::Read;
    }

    Refused::Refused(v8::Isolate *isolate, const std::string &message, bool terminating): std::invalid_argument(message), _isolate(isolate), _terminating(terminating) {}

    Refused::Refused(Refused &&other) noexcept: std::invalid_argument(other), _isolate(other._isolate), _terminating(other._terminating) {
        other._isolate = nullptr;
    }

    Refused::~Refused() {
        if (_isolate == nullptr) {
            return;
        }
        if (_terminating) {
            // v8pp's own throw took the termination back. Asked for again, it lands at V8's next look.
            _isolate->TerminateExecution();
            return;
        }
        v8::HandleScope scope(_isolate);
        _isolate->ThrowException(TypeError(_isolate, what()));
    }

    void ReadOrThrow(v8::Isolate *isolate, v8::Local<v8::Value> value, Kind kind, double *components) {
        const size_t index = static_cast<size_t>(kind);
        size_t failed      = 0;
        switch (ReadValue(isolate, value, index, components, failed)) {
        case ReadResult::Read: return;
        case ReadResult::NotInstance: throw Refused(isolate, std::string("expected a ") + kInfo[index].name);
        case ReadResult::NotNumber: throw Refused(isolate, NotNumber(index, failed));
        // What the getter threw is replaced, by choice: it could be held and thrown again after v8pp's, and a
        // native's caller is told the same thing whatever went wrong inside its argument. A termination is no
        // exception of the script's, and is kept.
        case ReadResult::Threw: throw Refused(isolate, std::string(kInfo[index].name) + ": a component could not be read", isolate->IsExecutionTerminating());
        }
    }
} // namespace Framework::Scripting::Builtins::ValueClasses
