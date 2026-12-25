/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "scripting/builtins/builtins.h"
#include "scripting/v8pp_types.h"

#include <v8pp/function.hpp>

#include <functional>
#include <optional>
#include <string>
#include <variant>
#include <vector>

// The five value types as a script meets them. The tables are what the v8pp classes answered before the types
// became JavaScript classes, expression by expression, except where a comment says the answer was meant to change.
// FrameworkTests runs them on a Node runtime and FrameworkClientScriptingTests on the bare V8 engine, which is why
// the module below can be left out (FW_VALUE_CLASSES_NO_NODE): the two engines cannot share a process.
namespace ValueClassesTest {
    struct Case {
        const char *expression;
        const char *expected;
    };

    // Evaluates one expression to text in the runtime under test, "<threw> ..." when it throws.
    using Eval = std::function<std::string(const std::string &)>;

    // `r` rounds to four decimals: the old classes computed in floats, the new ones in doubles. `j` is JSON, which
    // goes through toJSON.
    inline const char *const kPrelude = "globalThis.r = (x) => Math.round(x * 1e4) / 1e4; globalThis.j = (v) => JSON.stringify(v);";

    inline std::string Guarded(const std::string &expression) {
        return "(() => { try { return String(" + expression + "); } catch (e) { return '<threw> ' + (e && e.constructor && e.constructor.name) + ': ' + (e && e.message); } })()";
    }

    // Changed on purpose, all five alike: `name` is the class's (was empty), components are own enumerable
    // properties (Object.keys listed none), the methods are the prototype's own, a subclass instance is an instance
    // of the subclass, an object of the wrong class is refused as "expected Vector3" (was "failed to unwrap C++
    // object"), `v.x = 0.1` reads back 0.1 and `v.x = '5'` is not refused at the assignment.
    // Kept: members and statics are enumerable, in the order they were bound in.
    inline const Case kVector2[] = {
        {R"js(typeof Vector2)js", R"js(function)js"},
        {R"js(Vector2.name)js", R"js(Vector2)js"},
        {R"js(j(new Vector2(1, 2)))js", R"js({"x":1,"y":2})js"},
        {R"js(j(new Vector2()))js", R"js(<threw> Error: Argument count does not match function definition. Expected 2 but got 0)js"},
        {R"js(j(new Vector2(1)))js", R"js(<threw> Error: Argument count does not match function definition. Expected 2 but got 1)js"},
        {R"js(j(new Vector2(1, 2, 3)))js", R"js(<threw> Error: Argument count does not match function definition. Expected 2 but got 3)js"},
        {R"js(j(new Vector2('1', 2)))js", R"js(<threw> Error: expected Number, typeof=string)js"},
        {R"js(j(new Vector2(null, 2)))js", R"js(<threw> Error: expected Number, typeof=object)js"},
        {R"js(Vector2(1, 2))js", R"js(Vector2(1, 2))js"},
        {R"js(new Vector2(1, 2) instanceof Vector2)js", R"js(true)js"},
        {R"js(Object.keys(new Vector2(1, 2)).join())js", R"js(x,y)js"},
        {R"js((() => { const v = new Vector2(1, 2); v.x = 5; v.y = -7.5; return j(v); })())js", R"js({"x":5,"y":-7.5})js"},
        {R"js((() => { const a = new Vector2(1, 2); return a.add(new Vector2(3, 4)) === a ? j(a) : 'not this'; })())js", R"js({"x":4,"y":6})js"},
        {R"js((() => { const a = new Vector2(1, 2); return a.sub(new Vector2(3, 5)) === a ? j(a) : 'not this'; })())js", R"js({"x":-2,"y":-3})js"},
        {R"js((() => { const a = new Vector2(1, 2); return a.mul(4) === a ? j(a) : 'not this'; })())js", R"js({"x":4,"y":8})js"},
        {R"js((() => { const a = new Vector2(1, 2); return a.div(4) === a ? j(a) : 'not this'; })())js", R"js({"x":0.25,"y":0.5})js"},
        {R"js(new Vector2(1, 2).dot(new Vector2(3, 4)))js", R"js(11)js"},
        {R"js((() => { const a = new Vector2(3, 4); return a.normalize() === a ? r(a.x) + ',' + r(a.y) : 'not this'; })())js", R"js(0.6,0.8)js"},
        {R"js(j(new Vector2(0, 0).normalize()))js", R"js({"x":0,"y":0})js"},
        {R"js((() => { const a = new Vector2(1, 2); return a.lerp(new Vector2(3, 6), 0.5) === a ? j(a) : 'not this'; })())js", R"js({"x":2,"y":4})js"},
        {R"js((() => { const a = new Vector2(1, 2); return a.set(8, 9) === a ? j(a) : 'not this'; })())js", R"js({"x":8,"y":9})js"},
        {R"js(new Vector2(1, 2).distance(new Vector2(4, 6)))js", R"js(5)js"},
        {R"js((() => { const a = new Vector2(1, 2); const c = a.clone(); return (c !== a) + ',' + (c instanceof Vector2) + ',' + j(c); })())js", R"js(true,true,{"x":1,"y":2})js"},
        {R"js(new Vector2(3, 4).length)js", R"js(5)js"},
        {R"js(new Vector2(3, 4).lengthSquared)js", R"js(25)js"},
        {R"js((() => { const a = new Vector2(3, 4); a.length = 9; a.lengthSquared = 9; return a.length + ',' + a.lengthSquared; })())js", R"js(5,25)js"},
        {R"js((() => { 'use strict'; const a = new Vector2(3, 4); try { a.length = 9; } catch (e) { return e.constructor.name; } return a.length; })())js", R"js(TypeError)js"},
        {R"js(new Vector2(1, 2.5).toString())js", R"js(Vector2(1, 2.5))js"},
        {R"js(String(new Vector2(1, 2.5)))js", R"js(Vector2(1, 2.5))js"},
        {R"js(`${new Vector2(-1, 0.125)}`)js", R"js(Vector2(-1, 0.125))js"},
        {R"js(JSON.stringify(new Vector2(1, 2.5)))js", R"js({"x":1,"y":2.5})js"},
        {R"js(Object.keys(new Vector2(1, 2).toJSON()).join())js", R"js(x,y)js"},
        {R"js(new Vector2(1, 2).toJSON() instanceof Vector2)js", R"js(false)js"},
        {R"js(j(Vector2.zero()))js", R"js({"x":0,"y":0})js"},
        {R"js(j(Vector2.one()))js", R"js({"x":1,"y":1})js"},
        {R"js(Vector2.zero() instanceof Vector2)js", R"js(true)js"},
        {R"js(Vector2.zero(1))js", R"js(<threw> Error: Argument count does not match function definition. Expected 0 but got 1)js"},
        {R"js(new Vector2(1, 2).add())js", R"js(<threw> Error: Argument count does not match function definition. Expected 1 but got 0)js"},
        {R"js(new Vector2(1, 2).add(1))js", R"js(<threw> Error: expected Object, typeof=number)js"},
        {R"js(new Vector2(1, 2).add(null))js", R"js(<threw> Error: expected Object, typeof=object)js"},
        {R"js(new Vector2(1, 2).add({ x: 1, y: 2 }))js", R"js(<threw> Error: expected Vector2)js"},
        {R"js(new Vector2(1, 2).add(new Vector3(1, 2, 3)))js", R"js(<threw> Error: expected Vector2)js"},
        {R"js(new Vector2(1, 2).add(new Vector2(1, 2), 1))js", R"js(<threw> Error: Argument count does not match function definition. Expected 1 but got 2)js"},
        {R"js(new Vector2(1, 2).mul('2'))js", R"js(<threw> Error: expected Number, typeof=string)js"},
        {R"js(new Vector2(1, 2).mul())js", R"js(<threw> Error: Argument count does not match function definition. Expected 1 but got 0)js"},
        {R"js(new Vector2(1, 2).set(1))js", R"js(<threw> Error: Argument count does not match function definition. Expected 2 but got 1)js"},
        {R"js(new Vector2(1, 2).normalize(1))js", R"js(<threw> Error: Argument count does not match function definition. Expected 0 but got 1)js"},
        {R"js(new Vector2(1, 2).clone(1))js", R"js(<threw> Error: Argument count does not match function definition. Expected 0 but got 1)js"},
        {R"js(new Vector2(1, 2).toString(1))js", R"js(<threw> Error: Argument count does not match function definition. Expected 0 but got 1)js"},
        {R"js(new Vector2(1, 2).toJSON(1) !== undefined)js", R"js(true)js"},
        {R"js(new Vector2(1, 2).lerp(new Vector2(1, 2)))js", R"js(<threw> Error: Argument count does not match function definition. Expected 2 but got 1)js"},
        {R"js(new Vector2(1, 2).dot(5))js", R"js(<threw> Error: expected Object, typeof=number)js"},
    };

    inline const Case kVector3[] = {
        {R"js(Vector3.length)js", R"js(3)js"},
        {R"js(typeof Vector3)js", R"js(function)js"},
        {R"js(Vector3.name)js", R"js(Vector3)js"},
        {R"js(j(new Vector3(1, 2, 3)))js", R"js({"x":1,"y":2,"z":3})js"},
        {R"js(j(new Vector3()))js", R"js(<threw> Error: Argument count does not match function definition. Expected 3 but got 0)js"},
        {R"js(j(new Vector3(1, 2)))js", R"js(<threw> Error: Argument count does not match function definition. Expected 3 but got 2)js"},
        {R"js(j(new Vector3(1, 2, 3, 4)))js", R"js(<threw> Error: Argument count does not match function definition. Expected 3 but got 4)js"},
        {R"js(j(new Vector3('1', 2, 3)))js", R"js(<threw> Error: expected Number, typeof=string)js"},
        {R"js(j(new Vector3(undefined, 2, 3)))js", R"js(<threw> Error: expected Number, typeof=undefined)js"},
        {R"js(Vector3(1, 2, 3))js", R"js(Vector3(1, 2, 3))js"},
        {R"js(new Vector3(1, 2, 3) instanceof Vector3)js", R"js(true)js"},
        {R"js(Object.keys(new Vector3(1, 2, 3)).join())js", R"js(x,y,z)js"},
        {R"js((() => { const v = new Vector3(1, 2, 3); v.x = 5; v.y = -7.5; v.z = 0.25; return j(v); })())js", R"js({"x":5,"y":-7.5,"z":0.25})js"},
        {R"js((() => { const v = new Vector3(1, 2, 3); v.x = 0.1; return v.x === 0.1; })())js", R"js(true)js"},
        {R"js((() => { const v = new Vector3(0.1, 0.2, 0.3); return v.x === 0.1 && v.y === 0.2 && v.z === 0.3 && v.clone().x === 0.1 && v.toJSON().x === 0.1; })())js", R"js(true)js"},
        {R"js((() => { const v = new Vector3(1, 2, 3); delete v.x; return v.x; })())js", R"js(undefined)js"},
        {R"js((() => { const v = new Vector3(1, 2, 3); v.x = '5'; return typeof v.x; })())js", R"js(string)js"},
        {R"js((() => { const a = new Vector3(1, 2, 3); return a.add(new Vector3(4, 5, 6)) === a ? j(a) : 'not this'; })())js", R"js({"x":5,"y":7,"z":9})js"},
        {R"js((() => { const a = new Vector3(1, 2, 3); return a.sub(new Vector3(4, 6, 8)) === a ? j(a) : 'not this'; })())js", R"js({"x":-3,"y":-4,"z":-5})js"},
        {R"js((() => { const a = new Vector3(1, 2, 3); return a.mul(4) === a ? j(a) : 'not this'; })())js", R"js({"x":4,"y":8,"z":12})js"},
        {R"js((() => { const a = new Vector3(1, 2, 3); return a.div(4) === a ? j(a) : 'not this'; })())js", R"js({"x":0.25,"y":0.5,"z":0.75})js"},
        {R"js(new Vector3(1, 2, 3).dot(new Vector3(4, 5, 6)))js", R"js(32)js"},
        {R"js((() => { const a = new Vector3(1, 2, 3); return a.cross(new Vector3(4, 5, 7)) === a ? j(a) : 'not this'; })())js", R"js({"x":-1,"y":5,"z":-3})js"},
        {R"js((() => { const a = new Vector3(2, 3, 6); return a.normalize() === a ? r(a.x) + ',' + r(a.y) + ',' + r(a.z) : 'not this'; })())js", R"js(0.2857,0.4286,0.8571)js"},
        {R"js(j(new Vector3(0, 0, 0).normalize()))js", R"js({"x":0,"y":0,"z":0})js"},
        {R"js((() => { const a = new Vector3(1, 2, 3); return a.lerp(new Vector3(3, 6, 11), 0.25) === a ? j(a) : 'not this'; })())js", R"js({"x":1.5,"y":3,"z":5})js"},
        {R"js((() => { const a = new Vector3(1, 2, 3); return a.set(7, 8, 9) === a ? j(a) : 'not this'; })())js", R"js({"x":7,"y":8,"z":9})js"},
        {R"js(new Vector3(1, 2, 3).distance(new Vector3(3, 5, 9)))js", R"js(7)js"},
        {R"js((() => { const a = new Vector3(1, 2, 3); const c = a.clone(); return (c !== a) + ',' + (c instanceof Vector3) + ',' + j(c); })())js", R"js(true,true,{"x":1,"y":2,"z":3})js"},
        {R"js(new Vector3(2, 3, 6).length)js", R"js(7)js"},
        {R"js(new Vector3(2, 3, 6).lengthSquared)js", R"js(49)js"},
        {R"js((() => { const a = new Vector3(2, 3, 6); a.length = 9; a.lengthSquared = 9; return a.length + ',' + a.lengthSquared; })())js", R"js(7,49)js"},
        {R"js(new Vector3(1, 2.5, -3).toString())js", R"js(Vector3(1, 2.5, -3))js"},
        {R"js(String(new Vector3(1, 2.5, -3)))js", R"js(Vector3(1, 2.5, -3))js"},
        {R"js(new Vector3(1 / 3, 1e10, 1e-7).toString())js", R"js(Vector3(0.333333, 1e+10, 1e-07))js"},
        {R"js(new Vector3(123456789, 1234567, 123456).toString())js", R"js(Vector3(1.23457e+08, 1.23457e+06, 123456))js"},
        {R"js(new Vector3(0.1, 100000, 999999.5).toString())js", R"js(Vector3(0.1, 100000, 1e+06))js"},
        {R"js(new Vector3(NaN, Infinity, -Infinity).toString())js", R"js(Vector3(nan, inf, -inf))js"},
        {R"js(new Vector3(-0, 0.0001, 0.00001234567).toString())js", R"js(Vector3(-0, 0.0001, 1.23457e-05))js"},
        {R"js(new Vector3(1e-5, 2.5e20, -1.5e-10).toString())js", R"js(Vector3(1e-05, 2.5e+20, -1.5e-10))js"},
        {R"js(new Vector3(0.000099999999, 99999.96, 1e5).toString())js", R"js(Vector3(0.0001, 100000, 100000))js"},
        {R"js(JSON.stringify(new Vector3(1, 2.5, -3)))js", R"js({"x":1,"y":2.5,"z":-3})js"},
        {R"js(JSON.stringify({ at: new Vector3(1, 2, 3) }))js", R"js({"at":{"x":1,"y":2,"z":3}})js"},
        {R"js(Object.keys(new Vector3(1, 2, 3).toJSON()).join())js", R"js(x,y,z)js"},
        {R"js(j(Vector3.zero()))js", R"js({"x":0,"y":0,"z":0})js"},
        {R"js(j(Vector3.one()))js", R"js({"x":1,"y":1,"z":1})js"},
        {R"js(j(Vector3.up()))js", R"js({"x":0,"y":1,"z":0})js"},
        {R"js(j(Vector3.forward()))js", R"js({"x":0,"y":0,"z":1})js"},
        {R"js(j(Vector3.right()))js", R"js({"x":1,"y":0,"z":0})js"},
        {R"js(Vector3.up() instanceof Vector3)js", R"js(true)js"},
        {R"js(Vector3.zero() !== Vector3.zero())js", R"js(true)js"},
        {R"js(Vector3.up(1))js", R"js(<threw> Error: Argument count does not match function definition. Expected 0 but got 1)js"},
        {R"js(new Vector3(1, 2, 3).add())js", R"js(<threw> Error: Argument count does not match function definition. Expected 1 but got 0)js"},
        {R"js(new Vector3(1, 2, 3).add(1))js", R"js(<threw> Error: expected Object, typeof=number)js"},
        {R"js(new Vector3(1, 2, 3).add('v'))js", R"js(<threw> Error: expected Object, typeof=string)js"},
        {R"js(new Vector3(1, 2, 3).add(undefined))js", R"js(<threw> Error: expected Object, typeof=undefined)js"},
        {R"js(new Vector3(1, 2, 3).add({ x: 1, y: 2, z: 3 }))js", R"js(<threw> Error: expected Vector3)js"},
        {R"js(new Vector3(1, 2, 3).add(new Vector2(1, 2)))js", R"js(<threw> Error: expected Vector3)js"},
        {R"js(new Vector3(1, 2, 3).add(new Vector3(1, 2, 3), 1))js", R"js(<threw> Error: Argument count does not match function definition. Expected 1 but got 2)js"},
        {R"js(new Vector3(1, 2, 3).mul('2'))js", R"js(<threw> Error: expected Number, typeof=string)js"},
        {R"js(new Vector3(1, 2, 3).mul(null))js", R"js(<threw> Error: expected Number, typeof=object)js"},
        {R"js(new Vector3(1, 2, 3).div())js", R"js(<threw> Error: Argument count does not match function definition. Expected 1 but got 0)js"},
        {R"js(new Vector3(1, 2, 3).set(1, 2))js", R"js(<threw> Error: Argument count does not match function definition. Expected 3 but got 2)js"},
        {R"js(new Vector3(1, 2, 3).set(1, 2, '3'))js", R"js(<threw> Error: expected Number, typeof=string)js"},
        {R"js(new Vector3(1, 2, 3).cross(5))js", R"js(<threw> Error: expected Object, typeof=number)js"},
        {R"js(new Vector3(1, 2, 3).lerp(new Vector3(1, 2, 3), '1'))js", R"js(<threw> Error: expected Number, typeof=string)js"},
        {R"js(new Vector3(1, 2, 3).distance())js", R"js(<threw> Error: Argument count does not match function definition. Expected 1 but got 0)js"},
        {R"js(Object.getOwnPropertyNames(Vector3.prototype).sort().join())js", R"js(add,clone,constructor,cross,distance,div,dot,length,lengthSquared,lerp,mul,normalize,set,sub,toJSON,toString)js"},
        {R"js(Object.getOwnPropertyNames(Vector3).sort().join())js", R"js(forward,length,name,one,prototype,right,up,zero)js"},
        // Statics and members are enumerable, as v8pp's were: a for...in over a vector goes on to its methods.
        {R"js(Object.keys(Vector3).join())js", R"js(zero,one,up,forward,right)js"},
        {R"js((() => { const names = []; for (const name in Vector3) names.push(name); return names.join(); })())js", R"js(zero,one,up,forward,right)js"},
        {R"js((() => { const names = []; for (const name in new Vector3(1, 2, 3)) names.push(name); return names.sort().join(); })())js", R"js(add,clone,cross,distance,div,dot,length,lengthSquared,lerp,mul,normalize,set,sub,toJSON,toString,x,y,z)js"},
        {R"js(Object.getOwnPropertyNames(new Vector3(1, 2, 3)).join() + '|' + new Vector3(1, 2, 3).hasOwnProperty('x'))js", R"js(x,y,z|true)js"},
        {R"js(j({ ...new Vector3(1, 2, 3) }))js", R"js({"x":1,"y":2,"z":3})js"},
        // `prototype` can be replaced, as it could: C++ goes on knowing a vector by the first one.
        {R"js([Vector2, Vector3, Vector4, Quaternion, Color].map((c) => { const d = Object.getOwnPropertyDescriptor(c, 'prototype'); return d.writable && !d.configurable && !d.enumerable; }).join())js", R"js(true,true,true,true,true)js"},
        {R"js((() => { Vector3.prototype.doubled = function () { return this.x * 2; }; const d = new Vector3(4, 0, 0).doubled(); delete Vector3.prototype.doubled; return d; })())js", R"js(8)js"},
        {R"js((() => { class P extends Vector3 { constructor() { super(1, 2, 3); this.tag = 'p'; } } const p = new P(); return j(p.add(new P())) + p.tag + (p.add(p) === p); })())js", R"js({"x":2,"y":4,"z":6}ptrue)js"},
        {R"js((() => { class P extends Vector3 {} const p = new P(1, 2, 3); return (p instanceof Vector3) + ',' + (p instanceof P) + ',' + j(p) + ',' + (p.clone() instanceof P); })())js", R"js(true,true,{"x":1,"y":2,"z":3},false)js"},
        {R"js((() => { const a = new Vector3(1, 2, 3); a.add(a); return j(a); })())js", R"js({"x":2,"y":4,"z":6})js"},
        {R"js((() => { const a = new Vector3(1, 2, 3); a.cross(a); return j(a); })())js", R"js({"x":0,"y":0,"z":0})js"},
    };

    inline const Case kVector4[] = {
        {R"js(typeof Vector4)js", R"js(function)js"},
        {R"js(Vector4.name)js", R"js(Vector4)js"},
        {R"js(j(new Vector4(1, 2, 3, 4)))js", R"js({"x":1,"y":2,"z":3,"w":4})js"},
        {R"js(j(new Vector4()))js", R"js(<threw> Error: Argument count does not match function definition. Expected 4 but got 0)js"},
        {R"js(j(new Vector4(1, 2, 3)))js", R"js(<threw> Error: Argument count does not match function definition. Expected 4 but got 3)js"},
        {R"js(j(new Vector4(1, 2, 3, 4, 5)))js", R"js(<threw> Error: Argument count does not match function definition. Expected 4 but got 5)js"},
        {R"js(j(new Vector4(1, 2, 3, '4')))js", R"js(<threw> Error: expected Number, typeof=string)js"},
        {R"js(Vector4(1, 2, 3, 4))js", R"js(Vector4(1, 2, 3, 4))js"},
        {R"js(new Vector4(1, 2, 3, 4) instanceof Vector4)js", R"js(true)js"},
        {R"js(Object.keys(new Vector4(1, 2, 3, 4)).join())js", R"js(x,y,z,w)js"},
        {R"js((() => { const v = new Vector4(1, 2, 3, 4); v.x = 5; v.y = 6; v.z = 7; v.w = 8.5; return j(v); })())js", R"js({"x":5,"y":6,"z":7,"w":8.5})js"},
        {R"js((() => { const a = new Vector4(1, 2, 3, 4); return a.add(new Vector4(4, 5, 6, 7)) === a ? j(a) : 'not this'; })())js", R"js({"x":5,"y":7,"z":9,"w":11})js"},
        {R"js((() => { const a = new Vector4(1, 2, 3, 4); return a.sub(new Vector4(4, 6, 8, 10)) === a ? j(a) : 'not this'; })())js", R"js({"x":-3,"y":-4,"z":-5,"w":-6})js"},
        {R"js((() => { const a = new Vector4(1, 2, 3, 4); return a.mul(4) === a ? j(a) : 'not this'; })())js", R"js({"x":4,"y":8,"z":12,"w":16})js"},
        {R"js((() => { const a = new Vector4(1, 2, 3, 4); return a.div(4) === a ? j(a) : 'not this'; })())js", R"js({"x":0.25,"y":0.5,"z":0.75,"w":1})js"},
        {R"js(new Vector4(1, 2, 3, 4).dot(new Vector4(4, 5, 6, 7)))js", R"js(60)js"},
        {R"js(new Vector4(1, 2, 3, 4).distance(new Vector4(2, 4, 5, 8)))js", R"js(5)js"},
        {R"js((() => { const a = new Vector4(1, 2, 2, 4); return a.normalize() === a ? [a.x, a.y, a.z, a.w].map(r).join() : 'not this'; })())js", R"js(0.2,0.4,0.4,0.8)js"},
        {R"js(j(new Vector4(0, 0, 0, 0).normalize()))js", R"js({"x":0,"y":0,"z":0,"w":0})js"},
        {R"js((() => { const a = new Vector4(1, 2, 3, 4); return a.lerp(new Vector4(3, 6, 11, 12), 0.25) === a ? j(a) : 'not this'; })())js", R"js({"x":1.5,"y":3,"z":5,"w":6})js"},
        {R"js((() => { const a = new Vector4(1, 2, 3, 4); return a.set(6, 7, 8, 9) === a ? j(a) : 'not this'; })())js", R"js({"x":6,"y":7,"z":8,"w":9})js"},
        {R"js((() => { const a = new Vector4(1, 2, 3, 4); const c = a.clone(); return (c !== a) + ',' + (c instanceof Vector4) + ',' + j(c); })())js", R"js(true,true,{"x":1,"y":2,"z":3,"w":4})js"},
        {R"js(new Vector4(1, 2, 2, 4).length)js", R"js(5)js"},
        {R"js(new Vector4(1, 2, 2, 4).lengthSquared)js", R"js(25)js"},
        {R"js((() => { const a = new Vector4(1, 2, 2, 4); a.length = 9; a.lengthSquared = 9; return a.length + ',' + a.lengthSquared; })())js", R"js(5,25)js"},
        {R"js(new Vector4(1, 2.5, -3, 0.5).toString())js", R"js(Vector4(1, 2.5, -3, 0.5))js"},
        {R"js(String(new Vector4(1, 2.5, -3, 0.5)))js", R"js(Vector4(1, 2.5, -3, 0.5))js"},
        {R"js(JSON.stringify(new Vector4(1, 2.5, -3, 0.5)))js", R"js({"x":1,"y":2.5,"z":-3,"w":0.5})js"},
        {R"js(Object.keys(new Vector4(1, 2, 3, 4).toJSON()).join())js", R"js(x,y,z,w)js"},
        {R"js(j(Vector4.zero()))js", R"js({"x":0,"y":0,"z":0,"w":0})js"},
        {R"js(j(Vector4.one()))js", R"js({"x":1,"y":1,"z":1,"w":1})js"},
        {R"js(Vector4.one() instanceof Vector4)js", R"js(true)js"},
        {R"js(Vector4.one(1))js", R"js(<threw> Error: Argument count does not match function definition. Expected 0 but got 1)js"},
        {R"js(new Vector4(1, 2, 3, 4).add())js", R"js(<threw> Error: Argument count does not match function definition. Expected 1 but got 0)js"},
        {R"js(new Vector4(1, 2, 3, 4).add({ x: 1, y: 2, z: 3, w: 4 }))js", R"js(<threw> Error: expected Vector4)js"},
        {R"js(new Vector4(1, 2, 3, 4).add(new Vector3(1, 2, 3)))js", R"js(<threw> Error: expected Vector4)js"},
        {R"js(new Vector4(1, 2, 3, 4).mul('2'))js", R"js(<threw> Error: expected Number, typeof=string)js"},
        {R"js(new Vector4(1, 2, 3, 4).set(1, 2, 3))js", R"js(<threw> Error: Argument count does not match function definition. Expected 4 but got 3)js"},
        {R"js(new Vector4(1, 2, 3, 4).cross)js", R"js(undefined)js"},
        {R"js(Object.getOwnPropertyNames(Vector4.prototype).sort().join())js", R"js(add,clone,constructor,distance,div,dot,length,lengthSquared,lerp,mul,normalize,set,sub,toJSON,toString)js"},
        {R"js(Object.getOwnPropertyNames(Vector4).sort().join())js", R"js(length,name,one,prototype,zero)js"},
        {R"js(Object.getOwnPropertyNames(Vector2.prototype).sort().join())js", R"js(add,clone,constructor,distance,div,dot,length,lengthSquared,lerp,mul,normalize,set,sub,toJSON,toString)js"},
        {R"js(Object.getOwnPropertyNames(Vector2).sort().join())js", R"js(length,name,one,prototype,zero)js"},
        {R"js(Object.keys(Vector2).join() + '|' + Object.keys(Vector4).join())js", R"js(zero,one|zero,one)js"},
        {R"js((() => { const names = []; for (const name in new Vector2(1, 2)) names.push(name); return names.sort().join(); })())js", R"js(add,clone,distance,div,dot,length,lengthSquared,lerp,mul,normalize,set,sub,toJSON,toString,x,y)js"},
        {R"js((() => { const names = []; for (const name in new Vector4(1, 2, 3, 4)) names.push(name); return names.sort().join(); })())js", R"js(add,clone,distance,div,dot,length,lengthSquared,lerp,mul,normalize,set,sub,toJSON,toString,w,x,y,z)js"},
    };

    inline const Case kQuaternion[] = {
        {R"js(typeof Quaternion)js", R"js(function)js"},
        {R"js(Quaternion.name)js", R"js(Quaternion)js"},
        {R"js(j(new Quaternion(1, 2, 3, 4)))js", R"js({"w":1,"x":2,"y":3,"z":4})js"},
        {R"js(Object.keys(new Quaternion(1, 2, 3, 4)).join())js", R"js(w,x,y,z)js"},
        {R"js(j(new Quaternion()))js", R"js(<threw> Error: Argument count does not match function definition. Expected 4 but got 0)js"},
        {R"js(j(new Quaternion(1, 2, 3)))js", R"js(<threw> Error: Argument count does not match function definition. Expected 4 but got 3)js"},
        {R"js(j(new Quaternion(1, 2, 3, 4, 5)))js", R"js(<threw> Error: Argument count does not match function definition. Expected 4 but got 5)js"},
        {R"js(j(new Quaternion(1, 2, 3, '4')))js", R"js(<threw> Error: expected Number, typeof=string)js"},
        {R"js(Quaternion(1, 0, 0, 0))js", R"js(Quaternion(1, 0, 0, 0))js"},
        {R"js(new Quaternion(1, 0, 0, 0) instanceof Quaternion)js", R"js(true)js"},
        {R"js((() => { const q = new Quaternion(1, 2, 3, 4); q.w = 5; q.x = 6; q.y = 7; q.z = 8.5; return j(q); })())js", R"js({"w":5,"x":6,"y":7,"z":8.5})js"},
        {R"js((() => { const a = new Quaternion(1, 2, 3, 4); return a.mul(new Quaternion(5, 6, 7, 8)) === a ? j(a) : 'not this'; })())js", R"js({"w":-60,"x":12,"y":30,"z":24})js"},
        {R"js((() => { const a = new Quaternion(2, 4, 4, 8); return a.normalize() === a ? [a.w, a.x, a.y, a.z].map(r).join() : 'not this'; })())js", R"js(0.2,0.4,0.4,0.8)js"},
        {R"js(j(new Quaternion(0, 0, 0, 0).normalize()))js", R"js({"w":1,"x":0,"y":0,"z":0})js"},
        {R"js((() => { const a = new Quaternion(1, 2, 3, 4); const c = a.conjugate(); return (c !== a) + ',' + (c instanceof Quaternion) + ',' + j(c) + ',' + j(a); })())js", R"js(true,true,{"w":1,"x":-2,"y":-3,"z":-4},{"w":1,"x":2,"y":3,"z":4})js"},
        {R"js((() => { const a = new Quaternion(1, 2, 3, 4); const c = a.inverse(); return (c !== a) + ',' + (c instanceof Quaternion) + ',' + [c.w, c.x, c.y, c.z].map(r).join() + ',' + j(a); })())js", R"js(true,true,0.0333,-0.0667,-0.1,-0.1333,{"w":1,"x":2,"y":3,"z":4})js"},
        {R"js((() => { const a = Quaternion.fromEuler(0.3, 0.2, 0.1); return a.slerp(Quaternion.fromEuler(1.3, -0.4, 0.7), 0.25) === a ? [a.w, a.x, a.y, a.z].map(r).join() : 'not this'; })())js", R"js(0.9478,0.2753,0.0969,0.1286)js"},
        {R"js((() => { const a = new Quaternion(1, 0, 0, 0); a.slerp(new Quaternion(-1, 0, 0, 0), 0.5); return [a.w, a.x, a.y, a.z].map(r).join(); })())js", R"js(1,0,0,0)js"},
        {R"js((() => { const a = new Quaternion(1, 0, 0, 0); a.slerp(new Quaternion(1, 0, 0, 0), 0.5); return [a.w, a.x, a.y, a.z].map(r).join(); })())js", R"js(1,0,0,0)js"},
        {R"js((() => { const a = Quaternion.fromEuler(0.3, 0.2, 0.1); a.slerp(Quaternion.fromEuler(-2.5, 1.2, 3.0), 0.6); return [a.w, a.x, a.y, a.z].map(r).join(); })())js", R"js(0.7832,0.2181,0.5536,-0.1803)js"},
        {R"js((() => { const a = new Quaternion(0, 1, 0, 0); a.slerp(new Quaternion(0, 0, 1, 0), 0.5); return [a.w, a.x, a.y, a.z].map(r).join(); })())js", R"js(0,0.7071,0.7071,0)js"},
        {R"js(new Quaternion(1, 2, 3, 4).dot(new Quaternion(5, 6, 7, 8)))js", R"js(70)js"},
        {R"js((() => { const v = Quaternion.fromEuler(0.3, 0.2, 0.1).rotateVector(new Vector3(1, 2, 3)); return (v instanceof Vector3) + ',' + [v.x, v.y, v.z].map(r).join(); })())js", R"js(true,1.5563,1.1854,3.1895)js"},
        {R"js((() => { const v = Quaternion.fromEuler(0.3, 0.2, 0.1).toEuler(); return (v instanceof Vector3) + ',' + [v.x, v.y, v.z].map(r).join(); })())js", R"js(true,0.3,0.2,0.1)js"},
        {R"js((() => { const v = Quaternion.fromEuler(-1.2, 0.9, 2.5).toEuler(); return [v.x, v.y, v.z].map(r).join(); })())js", R"js(-1.2,0.9,2.5)js"},
        {R"js((() => { const v = new Quaternion(1, 0, 0, 0).toEuler(); return [v.x, v.y, v.z].map(r).join(); })())js", R"js(0,0,0)js"},
        {R"js((() => { const v = new Quaternion(0, 0, 0, 0).toEuler(); return [v.x, v.y, v.z].map(r).join(); })())js", R"js(0,0,0)js"},
        {R"js((() => { const v = new Quaternion(0.5, 0.5, 0.5, 0.5).toEuler(); return [v.x, v.y, v.z].map(r).join(); })())js", R"js(1.5708,0,1.5708)js"},
        {R"js((() => { const v = new Quaternion(0.7071067811865476, 0, 0.7071067811865476, 0).toEuler(); return [v.x, v.y, v.z].map(r).join(); })())js", R"js(0,1.5708,0)js"},
        {R"js((() => { const a = new Quaternion(1, 2, 3, 4); return a.set(6, 7, 8, 9) === a ? j(a) : 'not this'; })())js", R"js({"w":6,"x":7,"y":8,"z":9})js"},
        {R"js((() => { const a = new Quaternion(1, 2, 3, 4); const c = a.clone(); return (c !== a) + ',' + (c instanceof Quaternion) + ',' + j(c); })())js", R"js(true,true,{"w":1,"x":2,"y":3,"z":4})js"},
        {R"js(new Quaternion(0, 3, 4, 0).length)js", R"js(5)js"},
        {R"js(new Quaternion(0, 3, 4, 0).lengthSquared)js", R"js(25)js"},
        {R"js((() => { const a = new Quaternion(0, 3, 4, 0); a.length = 9; a.lengthSquared = 9; return a.length + ',' + a.lengthSquared; })())js", R"js(5,25)js"},
        {R"js(new Quaternion(1, 2.5, -3, 0.5).toString())js", R"js(Quaternion(1, 2.5, -3, 0.5))js"},
        {R"js(String(new Quaternion(1, 2.5, -3, 0.5)))js", R"js(Quaternion(1, 2.5, -3, 0.5))js"},
        {R"js(JSON.stringify(new Quaternion(1, 2.5, -3, 0.5)))js", R"js({"w":1,"x":2.5,"y":-3,"z":0.5})js"},
        {R"js(Object.keys(new Quaternion(1, 2, 3, 4).toJSON()).join())js", R"js(w,x,y,z)js"},
        {R"js(j(Quaternion.identity()))js", R"js({"w":1,"x":0,"y":0,"z":0})js"},
        {R"js(Quaternion.identity() instanceof Quaternion)js", R"js(true)js"},
        {R"js(Quaternion.identity(1))js", R"js(<threw> Error: Argument count does not match function definition. Expected 0 but got 1)js"},
        {R"js((() => { const a = Quaternion.fromEuler(0.3, 0.2, 0.1); return (a instanceof Quaternion) + ',' + [a.w, a.x, a.y, a.z].map(r).join(); })())js", R"js(true,0.9833,0.1436,0.106,0.0343)js"},
        {R"js((() => { const a = Quaternion.fromAxisAngle(new Vector3(0, 2, 0), 1.5); return (a instanceof Quaternion) + ',' + [a.w, a.x, a.y, a.z].map(r).join(); })())js", R"js(true,0.7317,0,0.6816,0)js"},
        {R"js((() => { const a = Quaternion.fromAxisAngle(new Vector3(1, 2, 3), -0.7); return [a.w, a.x, a.y, a.z].map(r).join(); })())js", R"js(0.9394,-0.0916,-0.1833,-0.2749)js"},
        {R"js(j(Quaternion.fromAxisAngle(new Vector3(0, 0, 0), 1.5)))js", R"js({"w":1,"x":0,"y":0,"z":0})js"},
        {R"js(Quaternion.fromEuler(1, 2))js", R"js(<threw> Error: Argument count does not match function definition. Expected 3 but got 2)js"},
        {R"js(Quaternion.fromEuler(1, 2, '3'))js", R"js(<threw> Error: expected Number, typeof=string)js"},
        {R"js(Quaternion.fromAxisAngle({ x: 0, y: 1, z: 0 }, 1))js", R"js(<threw> Error: expected Vector3)js"},
        {R"js(Quaternion.fromAxisAngle(new Vector3(0, 1, 0)))js", R"js(<threw> Error: Argument count does not match function definition. Expected 2 but got 1)js"},
        {R"js(Quaternion.fromAxisAngle(new Vector3(0, 1, 0), '1'))js", R"js(<threw> Error: expected Number, typeof=string)js"},
        {R"js(new Quaternion(1, 0, 0, 0).mul())js", R"js(<threw> Error: Argument count does not match function definition. Expected 1 but got 0)js"},
        {R"js(new Quaternion(1, 0, 0, 0).mul(new Vector4(1, 0, 0, 0)))js", R"js(<threw> Error: expected Quaternion)js"},
        {R"js(new Quaternion(1, 0, 0, 0).mul({ w: 1, x: 0, y: 0, z: 0 }))js", R"js(<threw> Error: expected Quaternion)js"},
        {R"js(new Quaternion(1, 0, 0, 0).slerp(new Quaternion(1, 0, 0, 0)))js", R"js(<threw> Error: Argument count does not match function definition. Expected 2 but got 1)js"},
        {R"js(new Quaternion(1, 0, 0, 0).rotateVector({ x: 1, y: 2, z: 3 }))js", R"js(<threw> Error: expected Vector3)js"},
        {R"js(new Quaternion(1, 0, 0, 0).rotateVector())js", R"js(<threw> Error: Argument count does not match function definition. Expected 1 but got 0)js"},
        {R"js(new Quaternion(1, 0, 0, 0).multiply)js", R"js(undefined)js"},
        {R"js(new Quaternion(1, 0, 0, 0).conjugate(1))js", R"js(<threw> Error: Argument count does not match function definition. Expected 0 but got 1)js"},
        {R"js(Object.getOwnPropertyNames(Quaternion.prototype).sort().join())js", R"js(clone,conjugate,constructor,dot,inverse,length,lengthSquared,mul,normalize,rotateVector,set,slerp,toEuler,toJSON,toString)js"},
        {R"js(Object.getOwnPropertyNames(Quaternion).sort().join())js", R"js(fromAxisAngle,fromEuler,identity,length,name,prototype)js"},
        {R"js(Object.keys(Quaternion).join())js", R"js(identity,fromEuler,fromAxisAngle)js"},
        {R"js((() => { const names = []; for (const name in Quaternion.identity()) names.push(name); return names.sort().join(); })())js", R"js(clone,conjugate,dot,inverse,length,lengthSquared,mul,normalize,rotateVector,set,slerp,toEuler,toJSON,toString,w,x,y,z)js"},
    };

    inline const Case kColor[] = {
        {R"js((() => { const c = new Color(0.1, 0.2, 0.3, 0.4); return c.r === 0.1 && c.g === 0.2 && c.b === 0.3 && c.a === 0.4; })())js", R"js(true)js"},
        {R"js((() => { const q = new Quaternion(0.1, 0.2, 0.3, 0.4); return q.w === 0.1 && q.x === 0.2 && q.y === 0.3 && q.z === 0.4; })())js", R"js(true)js"},
        {R"js((() => { const v = new Vector4(0.1, 0.2, 0.3, 0.4); const u = new Vector2(0.1, 0.2); return v.x === 0.1 && v.y === 0.2 && v.z === 0.3 && v.w === 0.4 && u.x === 0.1 && u.y === 0.2; })())js", R"js(true)js"},
        {R"js(typeof Color)js", R"js(function)js"},
        {R"js(Color.name)js", R"js(Color)js"},
        {R"js(j(new Color(0.25, 0.5, 0.75, 0.125)))js", R"js({"r":0.25,"g":0.5,"b":0.75,"a":0.125})js"},
        {R"js(Object.keys(new Color(0.25, 0.5, 0.75, 0.125)).join())js", R"js(r,g,b,a)js"},
        {R"js(j(new Color(0.25, 0.5, 0.75)))js", R"js({"r":0.25,"g":0.5,"b":0.75,"a":1})js"},
        {R"js(j(new Color()))js", R"js({"r":0,"g":0,"b":0,"a":1})js"},
        {R"js(j(new Color(0.5)))js", R"js({"r":0.5,"g":0,"b":0,"a":1})js"},
        {R"js(j(new Color(0.5, '1', null, undefined)))js", R"js({"r":0.5,"g":0,"b":0,"a":1})js"},
        {R"js(j(new Color(0.25, 0.5, 0.75, 0.5, 9)))js", R"js({"r":0.25,"g":0.5,"b":0.75,"a":0.5})js"},
        {R"js(j(new Color(0.25, 0.5, 0.75, null)))js", R"js({"r":0.25,"g":0.5,"b":0.75,"a":1})js"},
        {R"js(Color(1, 1, 1))js", R"js(Color(1, 1, 1, 1))js"},
        {R"js(new Color(1, 1, 1) instanceof Color)js", R"js(true)js"},
        {R"js((() => { const c = new Color(0, 0, 0); c.r = 0.5; c.g = 0.25; c.b = 0.125; c.a = 0.75; return j(c); })())js", R"js({"r":0.5,"g":0.25,"b":0.125,"a":0.75})js"},
        {R"js((() => { const a = new Color(0, 0.5, 1, 1); return a.lerp(new Color(1, 1, 0, 0), 0.25) === a ? j(a) : 'not this'; })())js", R"js({"r":0.25,"g":0.625,"b":0.75,"a":0.75})js"},
        {R"js((() => { const a = new Color(0, 0.5, 1, 0.5); return a.set(0.25, 0.5, 0.75) === a ? j(a) : 'not this'; })())js", R"js({"r":0.25,"g":0.5,"b":0.75,"a":1})js"},
        {R"js((() => { const a = new Color(0, 0.5, 1, 0.5); return a.set(0.25, 0.5, 0.75, 0.125) === a ? j(a) : 'not this'; })())js", R"js({"r":0.25,"g":0.5,"b":0.75,"a":0.125})js"},
        {R"js(j(new Color(0, 0.5, 1, 0.5).set(0.25, 0.5, 0.75, undefined)))js", R"js({"r":0.25,"g":0.5,"b":0.75,"a":1})js"},
        {R"js(j(new Color(0, 0.5, 1, 0.5).set(0.25, 0.5, 0.75, null)))js", R"js({"r":0.25,"g":0.5,"b":0.75,"a":1})js"},
        {R"js(new Color(0, 0.5, 1, 0.5).set(0.25, 0.5))js", R"js(<threw> Error: Argument count does not match function definition. Expected 4 but got 2)js"},
        {R"js(new Color(0, 0.5, 1, 0.5).set(0.25, 0.5, 0.75, '1'))js", R"js(<threw> Error: expected Optional, typeof=string)js"},
        {R"js(new Color(0, 0.5, 1, 0.5).set(0.25, 0.5, 0.75, 1, 1))js", R"js(<threw> Error: Argument count does not match function definition. Expected 4 but got 5)js"},
        {R"js(new Color(0, 0.5, 1, 0.5).set('0', 0.5, 0.75))js", R"js(<threw> Error: expected Number, typeof=string)js"},
        {R"js((() => { const a = new Color(0.25, 0.5, 0.75, 0.5); const c = a.clone(); return (c !== a) + ',' + (c instanceof Color) + ',' + j(c); })())js", R"js(true,true,{"r":0.25,"g":0.5,"b":0.75,"a":0.5})js"},
        {R"js(new Color(1, 0.5, 0).toHex())js", R"js(#ff8000)js"},
        {R"js(new Color(1, 0.5, 0).toHex(true))js", R"js(#ff8000ff)js"},
        {R"js(new Color(1, 0.5, 0).toHex(false))js", R"js(#ff8000)js"},
        {R"js(new Color(1, 0.5, 0).toHex(undefined))js", R"js(#ff8000)js"},
        {R"js(new Color(1, 0.5, 0).toHex(null))js", R"js(#ff8000)js"},
        {R"js(new Color(1, 0.5, 0).toHex(1))js", R"js(<threw> Error: expected Optional, typeof=number)js"},
        {R"js(new Color(1, 0.5, 0).toHex('yes'))js", R"js(<threw> Error: expected Optional, typeof=string)js"},
        {R"js(new Color(1, 0.5, 0).toHex(true, 1))js", R"js(<threw> Error: Argument count does not match function definition. Expected 1 but got 2)js"},
        {R"js(new Color(2, -1, 0.3, 0.7).toHex(true))js", R"js(#ff004db3)js"},
        {R"js(new Color(0.1, 0.2, 0.9, 0.05).toHex(true))js", R"js(#1a33e60d)js"},
        {R"js(new Color(0.002, 0.498, 0.502, 1).toHex(true))js", R"js(#017f80ff)js"},
        {R"js(new Color(1, 0.5, 0.25, 0.125).toString())js", R"js(Color(1, 0.5, 0.25, 0.125))js"},
        {R"js(String(new Color(1, 0.5, 0.25)))js", R"js(Color(1, 0.5, 0.25, 1))js"},
        {R"js(JSON.stringify(new Color(1, 0.5, 0.25, 0.125)))js", R"js({"r":1,"g":0.5,"b":0.25,"a":0.125})js"},
        {R"js(Object.keys(new Color(1, 1, 1).toJSON()).join())js", R"js(r,g,b,a)js"},
        {R"js(new Color(1, 1, 1).length)js", R"js(undefined)js"},
        {R"js((() => { const c = Color.fromHex('#ff8000'); return (c instanceof Color) + ',' + [c.r, c.g, c.b, c.a].map(r).join(); })())js", R"js(true,1,0.502,0,1)js"},
        {R"js([Color.fromHex('ff8000')].map((c) => [c.r, c.g, c.b, c.a].map(r).join())[0])js", R"js(1,0.502,0,1)js"},
        {R"js([Color.fromHex('#FF800040')].map((c) => [c.r, c.g, c.b, c.a].map(r).join())[0])js", R"js(1,0.502,0,0.251)js"},
        {R"js([Color.fromHex('#f00')].map((c) => [c.r, c.g, c.b, c.a].map(r).join())[0])js", R"js(1,1,1,1)js"},
        {R"js([Color.fromHex('')].map((c) => [c.r, c.g, c.b, c.a].map(r).join())[0])js", R"js(1,1,1,1)js"},
        {R"js([Color.fromHex('#')].map((c) => [c.r, c.g, c.b, c.a].map(r).join())[0])js", R"js(1,1,1,1)js"},
        {R"js([Color.fromHex('#zzzzzz')].map((c) => [c.r, c.g, c.b, c.a].map(r).join())[0])js", R"js(1,1,1,1)js"},
        {R"js([Color.fromHex('#80zz40')].map((c) => [c.r, c.g, c.b, c.a].map(r).join())[0])js", R"js(0.502,1,1,1)js"},
        {R"js([Color.fromHex('#8z4080')].map((c) => [c.r, c.g, c.b, c.a].map(r).join())[0])js", R"js(0.0314,0.251,0.502,1)js"},
        {R"js([Color.fromHex('#z84080')].map((c) => [c.r, c.g, c.b, c.a].map(r).join())[0])js", R"js(1,1,1,1)js"},
        {R"js([Color.fromHex('# 8-4+2')].map((c) => [c.r, c.g, c.b, c.a].map(r).join())[0])js", R"js(0.0314,-0.0157,0.0078,1)js"},
        {R"js([Color.fromHex('#0x0X1 ')].map((c) => [c.r, c.g, c.b, c.a].map(r).join())[0])js", R"js(0,0,0.0039,1)js"},
        {R"js([Color.fromHex('#8040200x')].map((c) => [c.r, c.g, c.b, c.a].map(r).join())[0])js", R"js(0.502,0.251,0.1255,0)js"},
        {R"js([Color.fromHex('#804020zz')].map((c) => [c.r, c.g, c.b, c.a].map(r).join())[0])js", R"js(0.502,0.251,0.1255,1)js"},
        {R"js([Color.fromHex('##80402')].map((c) => [c.r, c.g, c.b, c.a].map(r).join())[0])js", R"js(1,1,1,1)js"},
        {R"js([Color.fromHex('#80402000ff')].map((c) => [c.r, c.g, c.b, c.a].map(r).join())[0])js", R"js(1,1,1,1)js"},
        {R"js([Color.fromHex('#--4020')].map((c) => [c.r, c.g, c.b, c.a].map(r).join())[0])js", R"js(1,1,1,1)js"},
        {R"js([Color.fromHex('#\t84020')].map((c) => [c.r, c.g, c.b, c.a].map(r).join())[0])js", R"js(0.0314,0.251,0.1255,1)js"},
        {R"js([Color.fromHex('ff00\u00e91')].map((c) => [c.r, c.g, c.b, c.a].map(r).join())[0])js", R"js(1,1,1,1)js"},
        {R"js([Color.fromHex('ff00\u00e9')].map((c) => [c.r, c.g, c.b, c.a].map(r).join())[0])js", R"js(1,0,1,1)js"},
        {R"js([Color.fromHex('000000\u{1F600}')].map((c) => [c.r, c.g, c.b, c.a].map(r).join())[0])js", R"js(1,1,1,1)js"},
        {R"js([Color.fromHex('0000\u{1F600}')].map((c) => [c.r, c.g, c.b, c.a].map(r).join())[0])js", R"js(0,0,1,1)js"},
        {R"js(Color.fromHex())js", R"js(<threw> Error: Argument count does not match function definition. Expected 1 but got 0)js"},
        {R"js(Color.fromHex(0xff8000))js", R"js(Color(0.0862745, 0.454902, 0.266667, 0.282353))js"},
        {R"js(Color.fromHex(null))js", R"js(<threw> Error: expected String, typeof=object)js"},
        {R"js(Color.fromHex('#ff8000', 1))js", R"js(<threw> Error: Argument count does not match function definition. Expected 1 but got 2)js"},
        {R"js([Color.fromRGB(255, 128, 0)].map((c) => (c instanceof Color) + ',' + [c.r, c.g, c.b, c.a].map(r).join())[0])js", R"js(true,1,0.502,0,1)js"},
        {R"js([Color.fromRGB(255, 128, 0, 64)].map((c) => [c.r, c.g, c.b, c.a].map(r).join())[0])js", R"js(1,0.502,0,0.251)js"},
        {R"js([Color.fromRGB(255, 128, 0, undefined)].map((c) => [c.r, c.g, c.b, c.a].map(r).join())[0])js", R"js(1,0.502,0,1)js"},
        {R"js([Color.fromRGB(510, -255, 0, null)].map((c) => [c.r, c.g, c.b, c.a].map(r).join())[0])js", R"js(2,-1,0,1)js"},
        {R"js(Color.fromRGB(255, 128))js", R"js(<threw> Error: Argument count does not match function definition. Expected 4 but got 2)js"},
        {R"js(Color.fromRGB(255, 128, '0'))js", R"js(<threw> Error: expected Number, typeof=string)js"},
        {R"js(Color.fromRGB(255, 128, 0, '64'))js", R"js(<threw> Error: expected Optional, typeof=string)js"},
        {R"js(Color.fromRGB(255, 128, 0, 64, 1))js", R"js(<threw> Error: Argument count does not match function definition. Expected 4 but got 5)js"},
        {R"js(j(Color.white()))js", R"js({"r":1,"g":1,"b":1,"a":1})js"},
        {R"js(j(Color.black()))js", R"js({"r":0,"g":0,"b":0,"a":1})js"},
        {R"js(j(Color.red()))js", R"js({"r":1,"g":0,"b":0,"a":1})js"},
        {R"js(j(Color.green()))js", R"js({"r":0,"g":1,"b":0,"a":1})js"},
        {R"js(j(Color.blue()))js", R"js({"r":0,"g":0,"b":1,"a":1})js"},
        {R"js(j(Color.yellow()))js", R"js({"r":1,"g":1,"b":0,"a":1})js"},
        {R"js(j(Color.cyan()))js", R"js({"r":0,"g":1,"b":1,"a":1})js"},
        {R"js(j(Color.magenta()))js", R"js({"r":1,"g":0,"b":1,"a":1})js"},
        {R"js(j(Color.transparent()))js", R"js({"r":0,"g":0,"b":0,"a":0})js"},
        {R"js(Color.white() instanceof Color)js", R"js(true)js"},
        {R"js(Color.white(1))js", R"js(<threw> Error: Argument count does not match function definition. Expected 0 but got 1)js"},
        {R"js(new Color(1, 1, 1).lerp(new Vector4(1, 1, 1, 1), 0.5))js", R"js(<threw> Error: expected Color)js"},
        {R"js(new Color(1, 1, 1).lerp(new Color(1, 1, 1)))js", R"js(<threw> Error: Argument count does not match function definition. Expected 2 but got 1)js"},
        {R"js(new Color(1, 1, 1).lerp({ r: 1, g: 1, b: 1, a: 1 }, 0.5))js", R"js(<threw> Error: expected Color)js"},
        {R"js(new Color(1, 1, 1).clone(1))js", R"js(<threw> Error: Argument count does not match function definition. Expected 0 but got 1)js"},
        {R"js(Object.getOwnPropertyNames(Color.prototype).sort().join())js", R"js(clone,constructor,lerp,set,toHex,toJSON,toString)js"},
        {R"js(Object.getOwnPropertyNames(Color).sort().join())js", R"js(black,blue,cyan,fromHex,fromRGB,green,length,magenta,name,prototype,red,transparent,white,yellow)js"},
        {R"js(Object.keys(Color).join())js", R"js(fromHex,fromRGB,white,black,red,green,blue,yellow,cyan,magenta,transparent)js"},
        {R"js((() => { const names = []; for (const name in Color.white()) names.push(name); return names.sort().join(); })())js", R"js(a,b,clone,g,lerp,r,set,toHex,toJSON,toString)js"},
    };

    // The first case that does not answer as expected, or "".
    template <size_t N>
    std::string FirstFailure(const Case (&cases)[N], const Eval &eval) {
        eval(kPrelude);
        for (const Case &entry : cases) {
            const std::string got = eval(Guarded(entry.expression));
            if (got != entry.expected) {
                return std::string(entry.expression) + " => " + got + ", expected " + entry.expected;
            }
        }
        return "";
    }

    // Natives bound the way a mod binds them, taking and returning the C++ types.
    inline float SumByValue(Framework::Scripting::Builtins::Vector3 value) {
        return value.getX() + value.getY() + value.getZ();
    }
    inline float SumByReference(const Framework::Scripting::Builtins::Vector3 &value) {
        return value.getX() + value.getY() + value.getZ();
    }
    inline float SumGlm(glm::vec3 value) {
        return value.x + value.y + value.z;
    }
    inline Framework::Scripting::Builtins::Vector3 MakeVector() {
        return Framework::Scripting::Builtins::Vector3(1.0f, 2.5f, -3.0f);
    }
    inline std::vector<Framework::Scripting::Builtins::Vector3> MakeMany() {
        return {MakeVector(), MakeVector(), MakeVector()};
    }
    inline glm::vec3 MakeGlm() {
        return glm::vec3(4.0f, 5.0f, 6.0f);
    }
    inline bool SameAsFloat(const Framework::Scripting::Builtins::Vector3 &value) {
        return value.getX() == 0.1f && value.getY() == 0.2f && value.getZ() == 0.3f;
    }
    inline float SumOptional(std::optional<Framework::Scripting::Builtins::Vector3> value) {
        return value ? value->getX() + value->getY() + value->getZ() : -1.0f;
    }
    inline std::string WhichAlternative(std::variant<Framework::Scripting::Builtins::Vector3, double> value) {
        return std::holds_alternative<double>(value) ? "number" : "vector";
    }
    inline Framework::Scripting::Builtins::Vector2 Swap2(const Framework::Scripting::Builtins::Vector2 &value) {
        return Framework::Scripting::Builtins::Vector2(value.getY(), value.getX());
    }
    inline Framework::Scripting::Builtins::Vector4 Reverse4(Framework::Scripting::Builtins::Vector4 value) {
        return Framework::Scripting::Builtins::Vector4(value.getW(), value.getZ(), value.getY(), value.getX());
    }
    inline Framework::Scripting::Builtins::Quaternion Conjugate(const Framework::Scripting::Builtins::Quaternion &value) {
        return value.conjugate();
    }
    inline glm::quat MakeQuat() {
        return glm::quat(1.0f, 2.0f, 3.0f, 4.0f);
    }
    inline uint32_t Pack(const Framework::Scripting::Builtins::Color &value) {
        return value.toRGBA();
    }
    inline Framework::Scripting::Builtins::Color Tint() {
        return Framework::Scripting::Builtins::Color(0.25f, 0.5f, 0.75f);
    }

    // With the isolate held and its context entered.
    inline void InstallNatives(v8::Isolate *isolate, v8::Local<v8::Context> context) {
        v8::Local<v8::Object> native = v8::Object::New(isolate);
        const auto bind              = [&](const char *name, v8::Local<v8::Function> function) {
            native->Set(context, v8::String::NewFromUtf8(isolate, name).ToLocalChecked(), function).Check();
        };
        bind("byValue", v8pp::wrap_function(isolate, "byValue", &SumByValue));
        bind("byReference", v8pp::wrap_function(isolate, "byReference", &SumByReference));
        bind("glm", v8pp::wrap_function(isolate, "glm", &SumGlm));
        bind("make", v8pp::wrap_function(isolate, "make", &MakeVector));
        bind("makeMany", v8pp::wrap_function(isolate, "makeMany", &MakeMany));
        bind("makeGlm", v8pp::wrap_function(isolate, "makeGlm", &MakeGlm));
        bind("sameAsFloat", v8pp::wrap_function(isolate, "sameAsFloat", &SameAsFloat));
        bind("optional", v8pp::wrap_function(isolate, "optional", &SumOptional));
        bind("variant", v8pp::wrap_function(isolate, "variant", &WhichAlternative));
        bind("swap2", v8pp::wrap_function(isolate, "swap2", &Swap2));
        bind("reverse4", v8pp::wrap_function(isolate, "reverse4", &Reverse4));
        bind("conjugate", v8pp::wrap_function(isolate, "conjugate", &Conjugate));
        bind("makeQuat", v8pp::wrap_function(isolate, "makeQuat", &MakeQuat));
        bind("pack", v8pp::wrap_function(isolate, "pack", &Pack));
        bind("tint", v8pp::wrap_function(isolate, "tint", &Tint));
        context->Global()->Set(context, v8::String::NewFromUtf8Literal(isolate, "Native"), native).Check();
    }

    // A script's value handed to C++ and a C++ value handed to a script.
    inline const Case kNatives[] = {
        {"Native.byValue(new Vector3(1, 2, 3))", "6"},
        {"Native.byReference(new Vector3(1, 2, 3))", "6"},
        {"Native.glm(new Vector3(1, 2, 3))", "6"},
        {"(() => { const v = Native.make(); return (v instanceof Vector3) + ',' + j(v) + ',' + v.toString() + ',' + Object.keys(v).join(''); })()", R"js(true,{"x":1,"y":2.5,"z":-3},Vector3(1, 2.5, -3),xyz)js"},
        {"(() => { const v = Native.makeGlm(); return (v instanceof Vector3) + ',' + j(v.add(Native.make())); })()", R"js(true,{"x":5,"y":7.5,"z":3})js"},
        {"Native.make() !== Native.make()", "true"},
        {"Native.makeMany().map((v) => (v instanceof Vector3) + ':' + v.z).join()", "true:-3,true:-3,true:-3"},
        // C++ still receives floats.
        {"Native.sameAsFloat(new Vector3(0.1, 0.2, 0.3))", "true"},
        {"Native.optional(new Vector3(1, 2, 3)) + ',' + Native.optional() + ',' + Native.optional(null)", "6,-1,-1"},
        {"j(Native.swap2(new Vector2(1, 2))) + (Native.swap2(new Vector2(1, 2)) instanceof Vector2)", R"js({"x":2,"y":1}true)js"},
        {"j(Native.reverse4(new Vector4(1, 2, 3, 4))) + (Native.reverse4(new Vector4(1, 2, 3, 4)) instanceof Vector4)", R"js({"x":4,"y":3,"z":2,"w":1}true)js"},
        {"j(Native.conjugate(new Quaternion(1, 2, 3, 4))) + (Native.conjugate(Quaternion.identity()) instanceof Quaternion)", R"js({"w":1,"x":-2,"y":-3,"z":-4}true)js"},
        {"j(Native.makeQuat()) + (Native.makeQuat() instanceof Quaternion)", R"js({"w":1,"x":2,"y":3,"z":4}true)js"},
        {"Native.pack(new Color(1, 0.5, 0, 1)).toString(16)", "ff8000ff"},
        {"j(Native.tint()) + (Native.tint() instanceof Color)", R"js({"r":0.25,"g":0.5,"b":0.75,"a":1}true)js"},

        // A plain object has the fields a glm parameter asks for, and is no Vector3.
        {"Native.glm({ x: 1, y: 2, z: 3 })", "6"},
        {"Native.byValue({ x: 1, y: 2, z: 3 })", "<threw> TypeError: expected a Vector3"},
        {"Native.byReference({ x: 1, y: 2, z: 3 })", "<threw> TypeError: expected a Vector3"},
        {"Native.byValue(new Vector4(1, 2, 3, 4))", "<threw> TypeError: expected a Vector3"},
        {"Native.byValue(7)", "<threw> TypeError: expected a Vector3"},
        {"Native.byValue(null)", "<threw> TypeError: expected a Vector3"},
        {"Native.optional({ x: 1, y: 2, z: 3 })", "<threw> Error: expected Optional, typeof=object"},
        // A known limitation, pinned so that a v8pp that lifts it is noticed: for an object v8pp's variant converter
        // tries wrapped classes only, so the vector alternative is never reached (README.md, "Value types").
        {"Native.variant(7)", "number"},
        {"Native.variant(new Vector3(1, 2, 3))", "<threw> Error: Unable to convert argument to variant."},
        {"Native.pack({ r: 1, g: 1, b: 1, a: 1 })", "<threw> TypeError: expected a Color"},
        {"Native.conjugate(new Vector4(1, 2, 3, 4))", "<threw> TypeError: expected a Quaternion"},

        // A component that is not a number is refused where the vector reaches C++, not where it was assigned.
        {"(() => { const v = new Vector3(1, 2, 3); v.x = '5'; return Native.byValue(v); })()", "<threw> TypeError: Vector3.x must be a number"},
        {"(() => { const v = new Vector3(1, 2, 3); v.z = '5'; return Native.byReference(v); })()", "<threw> TypeError: Vector3.z must be a number"},
        // NaN is a number: it reaches C++ as it is, and so do the infinities.
        {"(() => { const v = new Vector3(1, 2, 3); v.y = NaN; return Native.byValue(v); })()", "NaN"},
        {"(() => { const v = new Vector3(1, 2, 3); v.y = Infinity; return Native.byReference(v); })()", "Infinity"},
        {"(() => { const v = new Vector3(1, 2, 3); delete v.y; return Native.byValue(v); })()", "<threw> TypeError: Vector3.y must be a number"},
        {"(() => { const v = new Vector3(1, 2, 3); v.y = undefined; return Native.byValue(v); })()", "<threw> TypeError: Vector3.y must be a number"},
        {"(() => { const c = new Color(1, 1, 1); c.a = null; return Native.pack(c); })()", "<threw> TypeError: Color.a must be a number"},
        // A getter of the script's own that throws: refused, though not with what it threw.
        {"(() => { const v = new Vector3(1, 2, 3); Object.defineProperty(v, 'x', { get() { throw new RangeError('mine'); } }); return Native.byValue(v); })()", "<threw> TypeError: Vector3: a component could not be read"},
        {"Native.byValue(new Vector3(1, Infinity, 3))", "Infinity"},
        // The refusal is the call's: nothing is left behind for the next one.
        {"(() => { try { Native.byValue({}); } catch (e) {} return Native.byValue(new Vector3(1, 2, 3)); })()", "6"},

        // A script's own subclass, and a prototype it added to, are still the class.
        {"(() => { class P extends Vector3 { constructor() { super(1, 2, 3); this.tag = 1; } } return Native.byValue(new P()) + ',' + Native.byReference(new P()) + ',' + Native.glm(new P()); })()", "6,6,6"},
        {"(() => { class P extends Vector3 {} class Q extends P {} return Native.byValue(new Q(1, 2, 3)); })()", "6"},
        // However long the line of subclasses, as `instanceof` has it.
        {"(() => { let C = Vector3; for (let i = 0; i < 40; ++i) { C = class extends C {}; } const v = new C(1, 2, 3); return (v instanceof Vector3) + ',' + Native.byValue(v); })()", "true,6"},
        {"(() => { Vector3.prototype.foo = function () { return 1; }; const sum = Native.byValue(new Vector3(1, 2, 3)); delete Vector3.prototype.foo; return sum; })()", "6"},
        // What only looks like one is not.
        {"Native.byValue(Object.create(Vector3.prototype))", "<threw> TypeError: Vector3.x must be a number"},
        {"Native.byValue(new Proxy(new Vector3(1, 2, 3), {}))", "<threw> TypeError: expected a Vector3"},
        {"Native.byValue({ __proto__: null, x: 1, y: 2, z: 3 })", "<threw> TypeError: expected a Vector3"},
    };

    // Natives that return vectors, called at every depth down to the stack's limit, where the script that builds a
    // vector can no longer run: each call gives real vectors or throws a RangeError. "ok", or what else it gave.
    inline const char *const kAtStackLimit = R"js((() => {
    let wrong = '';
    let refused = 0;
    const dive = () => {
        try {
            const one = Native.make();
            if (!(one instanceof Vector3) || one.x !== 1 || one.y !== 2.5 || one.z !== -3) wrong = 'make: ' + typeof one;
        } catch (e) {
            if (e instanceof RangeError) ++refused; else wrong = 'make threw';
        }
        try {
            const many = Native.makeMany();
            if (many.length !== 3 || !(many[2] instanceof Vector3) || many[0].x !== 1 || many[2].z !== -3) wrong = 'makeMany: ' + typeof many[2];
        } catch (e) {
            if (e instanceof RangeError) ++refused; else wrong = 'makeMany threw';
        }
        dive();
    };
    try {
        dive();
        return 'returned';
    } catch (e) {
        return wrong || (e instanceof RangeError ? 'ok' : 'threw ' + e);
    }
})())js";
} // namespace ValueClassesTest

#ifndef FW_VALUE_CLASSES_NO_NODE

#include "scripting/builtins/entity.h"
#include "scripting/node_engine.h"
#include "scripting/node_runtime.h"
#include "scripting/resource/resource_manager.h"

// Uses TestManagerHelper (resource_manager_ut.h), ResourceIsolationTest (resource_isolation_ut.h), ValueTransferTest
// (value_transfer_ut.h) and EntityWrapRig (entity_handle_ut.h), included before this file.
#include "entity_handle_ut.h"
#include "node_test_helpers.h"
#include "resource_isolation_ut.h"
#include "value_transfer_ut.h"

namespace ValueClassesTest {
    inline Eval In(Framework::Scripting::NodeRuntime &runtime) {
        return [&runtime](const std::string &source) {
            return NodeTest::Eval(runtime, source);
        };
    }

    // What StopAndMake saw of the vector it built in an isolate told to stop.
    struct Stopped {
        bool made        = false;
        bool instance    = false;
        bool read        = false;
        bool terminating = true;
        v8::Global<v8::Object> object;
    };
    inline Stopped &StoppedState() {
        static Stopped state;
        return state;
    }

    // A native that builds a vector after its runtime was told to stop, as one does whose resource is stopped
    // from another thread while it runs.
    inline void StopAndMake(const v8::FunctionCallbackInfo<v8::Value> &info) {
        v8::Isolate *isolate = info.GetIsolate();
        Stopped &state       = StoppedState();
        isolate->TerminateExecution();
        const v8::Local<v8::Object> made = Framework::Scripting::Builtins::Vector3::NewInstance(isolate, glm::vec3(1.0f, 2.0f, 3.0f));
        state.made                       = !made.IsEmpty();
        if (!state.made) {
            return;
        }
        double components[Framework::Scripting::Builtins::ValueClasses::kMaxComponents] = {};
        state.instance    = Framework::Scripting::Builtins::ValueClasses::IsInstance(isolate, made, Framework::Scripting::Builtins::ValueClasses::Kind::Vector3);
        state.read        = Framework::Scripting::Builtins::ValueClasses::Read(isolate, made, Framework::Scripting::Builtins::ValueClasses::Kind::Vector3, components) && components[2] == 3.0;
        state.terminating = isolate->IsExecutionTerminating();
        state.object.Reset(isolate, made);
        info.GetReturnValue().Set(made);
    }

    // What CallThenMake saw of the vector it built after the script it called was stopped.
    struct Interrupted {
        bool stopped     = false;
        bool made        = false;
        bool instance    = false;
        bool terminating = false;
        v8::Global<v8::Object> object;
    };
    inline Interrupted &InterruptedState() {
        static Interrupted state;
        return state;
    }

    inline void StopNow(const v8::FunctionCallbackInfo<v8::Value> &info) {
        info.GetIsolate()->TerminateExecution();
    }

    // A native that calls the function it is given, which is stopped while it runs, and builds a vector before it
    // returns: the termination is on its way out through this native.
    inline void CallThenMake(const v8::FunctionCallbackInfo<v8::Value> &info) {
        v8::Isolate *isolate = info.GetIsolate();
        Interrupted &state   = InterruptedState();
        v8::Local<v8::Value> result;
        state.stopped = !info[0].As<v8::Function>()->Call(isolate->GetCurrentContext(), v8::Undefined(isolate), 0, nullptr).ToLocal(&result) && isolate->IsExecutionTerminating();
        const v8::Local<v8::Object> made = Framework::Scripting::Builtins::Vector3::NewInstance(isolate, glm::vec3(1.0f, 2.0f, 3.0f));
        state.terminating                = isolate->IsExecutionTerminating();
        state.made                       = !made.IsEmpty();
        if (!state.made) {
            return;
        }
        state.instance = Framework::Scripting::Builtins::ValueClasses::IsInstance(isolate, made, Framework::Scripting::Builtins::ValueClasses::Kind::Vector3);
        state.object.Reset(isolate, made);
    }
} // namespace ValueClassesTest

MODULE(value_classes, {
    IT("keeps every member of Vector2 as a script saw it", {
        ValueTransferTest::Pair pair;
        STREQUALS(ValueClassesTest::FirstFailure(ValueClassesTest::kVector2, ValueClassesTest::In(*pair.source)).c_str(), "");
    });

    IT("keeps every member of Vector3 as a script saw it", {
        ValueTransferTest::Pair pair;
        STREQUALS(ValueClassesTest::FirstFailure(ValueClassesTest::kVector3, ValueClassesTest::In(*pair.source)).c_str(), "");
    });

    IT("keeps every member of Vector4 as a script saw it", {
        ValueTransferTest::Pair pair;
        STREQUALS(ValueClassesTest::FirstFailure(ValueClassesTest::kVector4, ValueClassesTest::In(*pair.source)).c_str(), "");
    });

    IT("keeps every member of Quaternion as a script saw it", {
        ValueTransferTest::Pair pair;
        STREQUALS(ValueClassesTest::FirstFailure(ValueClassesTest::kQuaternion, ValueClassesTest::In(*pair.source)).c_str(), "");
    });

    IT("keeps every member of Color as a script saw it", {
        ValueTransferTest::Pair pair;
        STREQUALS(ValueClassesTest::FirstFailure(ValueClassesTest::kColor, ValueClassesTest::In(*pair.source)).c_str(), "");
    });

    IT("converts by value at a native bound with v8pp, and refuses what is not the class with a TypeError", {
        ValueTransferTest::Pair pair;
        EntityWrapRig::In(*pair.source, [](v8::Isolate *isolate, v8::Local<v8::Context> context) {
            ValueClassesTest::InstallNatives(isolate, context);
        });
        STREQUALS(ValueClassesTest::FirstFailure(ValueClassesTest::kNatives, ValueClassesTest::In(*pair.source)).c_str(), "");
    });

    IT("gives a vector or a RangeError, never an empty handle, to a script at the stack's limit", {
        ValueTransferTest::Pair pair;
        EntityWrapRig::In(*pair.source, [](v8::Isolate *isolate, v8::Local<v8::Context> context) {
            ValueClassesTest::InstallNatives(isolate, context);
        });
        STREQUALS(NodeTest::Eval(*pair.source, ValueClassesTest::kAtStackLimit).c_str(), "ok");
        STREQUALS(NodeTest::Eval(*pair.source, "Native.makeMany().length").c_str(), "3");
    });

    IT("builds a vector in a runtime told to stop, and leaves it stopping", {
        ValueTransferTest::Pair pair;
        ValueClassesTest::Stopped &state = ValueClassesTest::StoppedState();
        EntityWrapRig::In(*pair.source, [](v8::Isolate *isolate, v8::Local<v8::Context> context) {
            context->Global()->Set(context, v8::String::NewFromUtf8Literal(isolate, "stopAndMake"), v8::Function::New(context, ValueClassesTest::StopAndMake).ToLocalChecked()).Check();
        });
        // The native returns its vector to a script that goes no further than V8's next look at the request.
        const std::string stopped = NodeTest::Eval(*pair.source, "globalThis.after = 0; globalThis.got = stopAndMake(); for (let i = 0; i < 1e7; ++i) {} globalThis.after = 1;");
        // Let go before anything is compared: a failed comparison leaves the test, and the handle would outlive
        // its isolate.
        EntityWrapRig::In(*pair.source, [&](v8::Isolate *isolate, v8::Local<v8::Context> context) {
            isolate->CancelTerminateExecution();
            if (state.made) {
                context->Global()->Set(context, v8::String::NewFromUtf8Literal(isolate, "kept"), state.object.Get(isolate)).Check();
            }
            state.object.Reset();
        });
        STREQUALS(stopped.c_str(), "<threw> null");
        EQUALS(state.made, true);
        EQUALS(state.instance, true);
        EQUALS(state.read, true);
        // Asked for again rather than landed: what the native does with its vector next still works.
        EQUALS(state.terminating, false);
        STREQUALS(NodeTest::Eval(*pair.source, "[after, kept instanceof Vector3, Object.keys(kept).join(''), kept.add(new Vector3(1, 1, 1)).toString()].join('|')").c_str(), "0|true|xyz|Vector3(2, 3, 4)");
        // And it crosses to another resource as the vector it is.
        STREQUALS(ValueTransferTest::Send(pair, "kept").c_str(), "");
        STREQUALS(NodeTest::Eval(*pair.target, "[received instanceof Vector3, received.x, received.y, received.z].join()").c_str(), "true,2,3,4");
    });

    IT("builds a vector for a native whose script call was stopped, and leaves the stop on its way out", {
        ValueTransferTest::Pair pair;
        ValueClassesTest::Interrupted &state = ValueClassesTest::InterruptedState();
        EntityWrapRig::In(*pair.source, [](v8::Isolate *isolate, v8::Local<v8::Context> context) {
            context->Global()->Set(context, v8::String::NewFromUtf8Literal(isolate, "stopNow"), v8::Function::New(context, ValueClassesTest::StopNow).ToLocalChecked()).Check();
            context->Global()->Set(context, v8::String::NewFromUtf8Literal(isolate, "callThenMake"), v8::Function::New(context, ValueClassesTest::CallThenMake).ToLocalChecked()).Check();
        });
        const std::string stopped = NodeTest::Eval(*pair.source, "globalThis.after = 0; callThenMake(() => { stopNow(); for (;;) {} }); for (let i = 0; i < 1e7; ++i) {} globalThis.after = 1;");
        // Let go before anything is compared, as above.
        EntityWrapRig::In(*pair.source, [&](v8::Isolate *isolate, v8::Local<v8::Context> context) {
            isolate->CancelTerminateExecution();
            if (state.made) {
                context->Global()->Set(context, v8::String::NewFromUtf8Literal(isolate, "kept"), state.object.Get(isolate)).Check();
            }
            state.object.Reset();
        });
        STREQUALS(stopped.c_str(), "<threw> null");
        EQUALS(state.stopped, true);
        EQUALS(state.made, true);
        EQUALS(state.instance, true);
        // Still the termination itself, not one asked for again: nothing the native does next can run script.
        EQUALS(state.terminating, true);
        STREQUALS(NodeTest::Eval(*pair.source, "[after, kept instanceof Vector3, kept.x, kept.y, kept.z].join('|')").c_str(), "0|true|1|2|3");
    });

    IT("leaves a runtime stopping when the stop lands in a getter a script gave its vector", {
        ValueTransferTest::Pair pair;
        EntityWrapRig::In(*pair.source, [](v8::Isolate *isolate, v8::Local<v8::Context> context) {
            ValueClassesTest::InstallNatives(isolate, context);
            context->Global()->Set(context, v8::String::NewFromUtf8Literal(isolate, "stopNow"), v8::Function::New(context, ValueClassesTest::StopNow).ToLocalChecked()).Check();
        });
        // The script may catch what v8pp threw for the argument, and goes no further than V8's next look at the
        // request for all that.
        STREQUALS(NodeTest::Eval(*pair.source, "globalThis.after = 0; const v = new Vector3(1, 2, 3); Object.defineProperty(v, 'x', { get() { stopNow(); for (;;) {} } }); try { Native.byValue(v); } catch (e) {} for (let i = 0; i < 1e7; ++i) {} globalThis.after = 1;").c_str(), "<threw> null");
        EntityWrapRig::In(*pair.source, [](v8::Isolate *isolate, v8::Local<v8::Context>) {
            isolate->CancelTerminateExecution();
        });
        STREQUALS(NodeTest::Eval(*pair.source, "after + ',' + Native.byValue(new Vector3(1, 2, 3))").c_str(), "0,6");
    });

    IT("carries a value between runtimes past a project's host type named Value", {
        ValueTransferTest::Pair pair;
        Framework::Scripting::ValueTransfer::RegisterHostType(
            "Value",
            [](v8::Isolate *, v8::Local<v8::Object>, std::vector<uint8_t> &) {
                return false;
            },
            [](v8::Isolate *isolate, v8::Local<v8::Context>, const std::vector<uint8_t> &) -> v8::MaybeLocal<v8::Value> {
                return v8::String::NewFromUtf8Literal(isolate, "the project's").As<v8::Value>();
            });
        STREQUALS(ValueTransferTest::Send(pair, "new Vector3(1, 2, 3)").c_str(), "");
        STREQUALS(NodeTest::Eval(*pair.target, "[received instanceof Vector3, String(received)].join()").c_str(), "true,Vector3(1, 2, 3)");
    });

    IT("rebuilds a value as the value it is, though a project's host type has the name it crosses under", {
        ValueTransferTest::Pair pair;
        Framework::Scripting::ValueTransfer::RegisterHostType(
            "Framework::ValueClasses",
            [](v8::Isolate *, v8::Local<v8::Object>, std::vector<uint8_t> &) {
                return false;
            },
            [](v8::Isolate *isolate, v8::Local<v8::Context>, const std::vector<uint8_t> &) -> v8::MaybeLocal<v8::Value> {
                return v8::String::NewFromUtf8Literal(isolate, "the project's").As<v8::Value>();
            });
        STREQUALS(ValueTransferTest::Send(pair, "new Vector3(1, 2, 3)").c_str(), "");
        STREQUALS(NodeTest::Eval(*pair.target, "[received instanceof Vector3, String(received)].join()").c_str(), "true,Vector3(1, 2, 3)");
    });

    IT("fails the copy of a value whose component getter threw, with what it threw", {
        ValueTransferTest::Pair pair;
        EntityWrapRig::In(*pair.source, [](v8::Isolate *isolate, v8::Local<v8::Context> context) {
            context->Global()->Set(context, v8::String::NewFromUtf8Literal(isolate, "stopNow"), v8::Function::New(context, ValueClassesTest::StopNow).ToLocalChecked()).Check();
        });
        // An own getter that is not enumerable: the plain object the value would be copied as has no x.
        STREQUALS(ValueTransferTest::Send(pair, "(() => { const v = new Vector3(1, 2, 3); Object.defineProperty(v, 'x', { enumerable: false, get() { throw new RangeError('mine'); } }); return v; })()").c_str(), "Cannot copy value: it could not be read (RangeError: mine)");
        // One that throws the first time only: it is not read again.
        STREQUALS(ValueTransferTest::Send(pair, "(() => { globalThis.reads = 0; const v = new Vector3(1, 2, 3); Object.defineProperty(v, 'x', { enumerable: true, get() { if (++reads === 1) { throw new RangeError('once'); } return 1; } }); return v; })()").c_str(), "Cannot copy value: it could not be read (RangeError: once)");
        STREQUALS(NodeTest::Eval(*pair.source, "reads").c_str(), "1");
        STREQUALS(ValueTransferTest::Send(pair, "(() => { const v = new Vector3(1, 2, 3); Object.defineProperty(v, 'y', { enumerable: true, get() { throw new RangeError('always'); } }); return v; })()").c_str(), "Cannot copy value: it could not be read (RangeError: always)");
        // Inside another value, the place is named.
        STREQUALS(ValueTransferTest::Send(pair, "(() => { const v = new Vector3(1, 2, 3); Object.defineProperty(v, 'z', { enumerable: false, get() { throw new RangeError('deep'); } }); return { at: [v] }; })()").c_str(), "Cannot copy value.at[0]: it could not be read (RangeError: deep)");
        // A getter that gives something else than a number throws nothing: the plain object, as before.
        STREQUALS(ValueTransferTest::Send(pair, "(() => { const v = new Vector3(1, 2, 3); Object.defineProperty(v, 'x', { enumerable: true, get() { return 'east'; } }); return v; })()").c_str(), "");
        STREQUALS(NodeTest::Eval(*pair.target, "[received instanceof Vector3, received.x, received.y, received.z].join()").c_str(), "false,east,2,3");
        // A stop that lands in the getter fails the copy too, and names no exception.
        STREQUALS(ValueTransferTest::Send(pair, "(() => { const v = new Vector3(1, 2, 3); Object.defineProperty(v, 'x', { enumerable: false, get() { stopNow(); for (;;) {} } }); return v; })()").c_str(), "Cannot copy value: it could not be read");
        EntityWrapRig::In(*pair.source, [](v8::Isolate *isolate, v8::Local<v8::Context>) {
            isolate->CancelTerminateExecution();
        });
    });

    IT("gives each runtime its own classes, and a runtime that published none still gets vectors from natives", {
        ValueTransferTest::Pair pair;
        STREQUALS(NodeTest::Eval(*pair.source, "globalThis.kept = new Vector3(1, 2, 3); Vector3.prototype.mine = 1; new Vector3(0, 0, 0).mine").c_str(), "1");
        STREQUALS(NodeTest::Eval(*pair.target, "String(new Vector3(0, 0, 0).mine)").c_str(), "undefined");

        Framework::Scripting::NodeEngine &engine = pair.engine;
        std::string error;
        std::unique_ptr<Framework::Scripting::NodeRuntime> bare = engine.CreateRuntime(error);
        EQUALS(bare != nullptr, true);
        EntityWrapRig::In(*bare, [](v8::Isolate *isolate, v8::Local<v8::Context> context) {
            ValueClassesTest::InstallNatives(isolate, context);
        });
        const std::string made = NodeTest::Eval(*bare, "typeof Vector3 + ',' + JSON.stringify(Native.make()) + ',' + Native.byValue(Native.make())");
        Framework::Scripting::Builtins::UnregisterAll(bare->GetIsolate());
        bare.reset();
        STREQUALS(made.c_str(), R"js(undefined,{"x":1,"y":2.5,"z":-3},0.5)js");
    });

    IT("carries a value between runtimes as the same class, components exact", {
        ValueTransferTest::Pair pair;
        STREQUALS(ValueTransferTest::Send(pair, "{ at: new Vector3(0.1, 0.2, 0.3), uv: new Vector2(0.1, 0.2), plane: new Vector4(0.1, 0.2, 0.3, 0.4), turn: new Quaternion(0.1, 0.2, 0.3, 0.4), tint: new Color(0.1, 0.2, 0.3, 0.4) }").c_str(), "");
        STREQUALS(NodeTest::Eval(*pair.target, "[received.at instanceof Vector3, received.at.x === 0.1, received.at.y === 0.2, received.at.z === 0.3, Object.keys(received.at).join('')].join()").c_str(), "true,true,true,true,xyz");
        STREQUALS(NodeTest::Eval(*pair.target, "[received.uv instanceof Vector2, received.uv.y === 0.2, received.plane instanceof Vector4, received.plane.w === 0.4].join()").c_str(), "true,true,true,true");
        STREQUALS(NodeTest::Eval(*pair.target, "[received.turn instanceof Quaternion, received.turn.w === 0.1, received.turn.z === 0.4, received.tint instanceof Color, received.tint.r === 0.1, received.tint.a === 0.4].join()").c_str(), "true,true,true,true,true,true");
        // The target's own class, not the source's.
        STREQUALS(NodeTest::Eval(*pair.target, "received.at.add(new Vector3(1, 1, 1)).toString()").c_str(), "Vector3(1.1, 1.2, 1.3)");

        // A subclass, or the class with something added to its prototype, crosses as the class.
        STREQUALS(ValueTransferTest::Send(pair, "(() => { class P extends Vector3 { constructor() { super(4, 5, 6); this.tag = 'p'; } } return new P(); })()").c_str(), "");
        STREQUALS(NodeTest::Eval(*pair.target, "[received instanceof Vector3, received.constructor === Vector3, received.x, received.y, received.z, received.tag].join()").c_str(), "true,true,4,5,6,");
        STREQUALS(ValueTransferTest::Send(pair, "(() => { let C = Vector3; for (let i = 0; i < 40; ++i) { C = class extends C {}; } return new C(4, 5, 6); })()").c_str(), "");
        STREQUALS(NodeTest::Eval(*pair.target, "[received instanceof Vector3, received.constructor === Vector3, received.z].join()").c_str(), "true,true,6");
        STREQUALS(NodeTest::Eval(*pair.source, "Vector3.prototype.foo = function () { return 1; }; 0").c_str(), "0");
        STREQUALS(ValueTransferTest::Send(pair, "new Vector3(7, 8, 9)").c_str(), "");
        STREQUALS(NodeTest::Eval(*pair.target, "[received instanceof Vector3, received.z, typeof received.foo].join()").c_str(), "true,9,undefined");

        // NaN and infinities are numbers a script may hold; they cross.
        STREQUALS(ValueTransferTest::Send(pair, "new Vector3(NaN, Infinity, -0)").c_str(), "");
        STREQUALS(NodeTest::Eval(*pair.target, "[received instanceof Vector3, Number.isNaN(received.x), received.y, Object.is(received.z, -0)].join()").c_str(), "true,true,Infinity,true");

        // With a component that is no number it is no vector any more: the plain object it looks like.
        STREQUALS(ValueTransferTest::Send(pair, "(() => { const v = new Vector3(1, 2, 3); v.x = 'east'; return v; })()").c_str(), "");
        STREQUALS(NodeTest::Eval(*pair.target, "[received instanceof Vector3, received.x, received.y, received.z].join()").c_str(), "false,east,2,3");
        // And a plain object with a vector's fields stays one.
        STREQUALS(ValueTransferTest::Send(pair, "({ x: 1, y: 2, z: 3 })").c_str(), "");
        STREQUALS(NodeTest::Eval(*pair.target, "[received instanceof Vector3, Object.getPrototypeOf(received) === Object.prototype].join()").c_str(), "false,true");
    });

    IT("hands a vector to another resource through an export as a vector", {
        TestManagerHelper::Cleanup();
        ResourceIsolationTest::WriteResource("surveyor", R"(
            Exports.register('origin', () => new Vector3(0.1, 0.2, 0.3));
            Exports.register('height', (at) => (at instanceof Vector3 && at.y === 0.2 ? 1 : 0));
        )", "\"origin\",\"height\"");
        ResourceIsolationTest::WriteResource("builder", R"(
            const origin = Exports.get('surveyor', 'origin')();
            __record('isVector', origin instanceof Vector3 ? 1 : 0);
            __record('exact', origin.x === 0.1 && origin.y === 0.2 && origin.z === 0.3 ? 1 : 0);
            __record('usable', origin.add(new Vector3(1, 1, 1)).x === 1.1 ? 1 : 0);
            __record('sentBack', Exports.get('surveyor', 'height')(new Vector3(0.1, 0.2, 0.3)));
        )");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::Builtins::RegisterTransferTypes();
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager, [](v8::Isolate *isolate, v8::Local<v8::Context> context) {
            Framework::Scripting::Builtins::RegisterValueTypes(isolate, context->Global());
        });
        EQUALS(manager.DiscoverResources(), 2u);
        EQUALS((bool)manager.StartResource("surveyor"), true);
        EQUALS((bool)manager.StartResource("builder"), true);

        EQUALS(TestManagerHelper::RecordedValue("isVector"), 1);
        EQUALS(TestManagerHelper::RecordedValue("exact"), 1);
        EQUALS(TestManagerHelper::RecordedValue("usable"), 1);
        EQUALS(TestManagerHelper::RecordedValue("sentBack"), 1);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("reads and writes an entity's position and rotation as vectors", {
        EntityWrapRig rig;
        const uint64_t id = rig.world.server.Make();
        EntityWrapRig::Keep<Framework::Scripting::Builtins::Entity>(*rig.first, id, "e");
        const auto eval = [&rig](const std::string &source) {
            return NodeTest::Eval(*rig.first, ValueClassesTest::Guarded(source));
        };

        STREQUALS(eval("(() => { e.position = new Vector3(1.5, 2, -3); const p = e.position; return (p instanceof Vector3) + ',' + JSON.stringify(p) + ',' + (e.position !== p); })()").c_str(), R"js(true,{"x":1.5,"y":2,"z":-3},true)js");
        // What comes back is the script's own to change; the entity moves when it is assigned.
        STREQUALS(eval("(() => { const p = e.position; p.x = 9; return e.position.x; })()").c_str(), "1.5");
        STREQUALS(eval("(() => { e.position = e.position.add(new Vector3(1, 1, 1)); return e.position.toString(); })()").c_str(), "Vector3(2.5, 3, -2)");
        STREQUALS(eval("e.position = { x: 1, y: 2, z: 3 }").c_str(), "<threw> TypeError: expected a Vector3");
        STREQUALS(eval("(() => { const p = new Vector3(1, 2, 3); p.y = 'up'; e.position = p; })()").c_str(), "<threw> TypeError: Vector3.y must be a number");
        STREQUALS(eval("e.position.toString()").c_str(), "Vector3(2.5, 3, -2)");

        STREQUALS(eval("(() => { e.rotation = new Quaternion(0.5, 0.5, 0.5, 0.5); const q = e.rotation; return (q instanceof Quaternion) + ',' + JSON.stringify(q); })()").c_str(), R"js(true,{"w":0.5,"x":0.5,"y":0.5,"z":0.5})js");
        // A Vector3 is Euler angles in degrees.
        STREQUALS(eval("(() => { e.rotation = new Vector3(0, 90, 0); const q = e.rotation; return [q.w, q.x, q.y, q.z].map((c) => Math.round(c * 1e4) / 1e4).join(); })()").c_str(), "0.7071,0,0.7071,0");
        STREQUALS(eval("e.rotation = { w: 1, x: 0, y: 0, z: 0 }").c_str(), "<threw> TypeError: rotation must be a Vector3 (euler degrees) or Quaternion");
        STREQUALS(eval("(() => { const q = Quaternion.identity(); q.w = '1'; e.rotation = q; })()").c_str(), "<threw> TypeError: Quaternion.w must be a number");
        STREQUALS(eval("(() => { const q = e.rotation; return [q.w, q.x, q.y, q.z].map((c) => Math.round(c * 1e4) / 1e4).join(); })()").c_str(), "0.7071,0,0.7071,0");
        // NaN is a number: a rotation that holds one can be read and given back.
        STREQUALS(eval("(() => { const q = new Quaternion(NaN, 0, 0, 1); e.rotation = q; e.rotation = e.rotation; return Number.isNaN(e.rotation.w) + ',' + e.rotation.z; })()").c_str(), "true,1");
    });
})

#endif // FW_VALUE_CLASSES_NO_NODE
