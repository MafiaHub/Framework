/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include <v8.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>

// Vector2, Vector3, Vector4, Quaternion and Color as a script sees them: JavaScript classes whose components are
// plain number fields, so reading one, or adding two vectors, never leaves script. C++ keeps its own types of the
// same names (vector3.h and the rest), and a value crosses the boundary by copy: New builds the script object from
// components, Read takes them back out.
//
// The classes belong to a context. An isolate has one set at a time, that of the context installed last: a client
// that replaces its context installs again.
namespace Framework::Scripting::Builtins::ValueClasses {
    enum class Kind : uint8_t {
        Vector2,
        Vector3,
        Vector4,
        Quaternion,
        Color
    };

    constexpr size_t kKinds         = 5;
    constexpr size_t kMaxComponents = 4;

    // How many components a kind has, in the order New and Read use: x, y[, z[, w]] for the vectors; w, x, y, z
    // for a Quaternion, as its constructor takes them; r, g, b, a for a Color.
    size_t ComponentCount(Kind kind);

    // Defines the classes in `context` and records them in the isolate's scripting catalog. A `global` that is not
    // empty gets the five constructors. Again with the same context, it only gives `global` the constructors.
    void Install(v8::Isolate *isolate, v8::Local<v8::Context> context, v8::Local<v8::Object> global);

    // Gives `target` the constructor of one class under its name, installing the classes in the current context
    // first if the isolate has none.
    void Publish(v8::Isolate *isolate, v8::Local<v8::Object> target, Kind kind);

    // With the isolate held, before it is disposed.
    void Uninstall(v8::Isolate *isolate);

    // A new instance, as `new Vector3(x, y, z)` in a script would make it. Installs the classes in the current
    // context if the isolate has none, as a native may return a vector to a runtime that published no class.
    // Never empty and nothing left thrown, though it runs script to build one: where script cannot run (the stack
    // is at its limit, the isolate is terminating) the instance is built without, with the class's prototype and
    // the components, and a termination stays pending.
    v8::Local<v8::Object> New(v8::Isolate *isolate, Kind kind, const double *components);

    // False when `value` is not an instance of the class. Throws TypeError and returns false when a component is
    // not a number; NaN and the infinities are numbers. Runs no script, unless the script gave its vector a getter.
    bool Read(v8::Isolate *isolate, v8::Local<v8::Value> value, Kind kind, double *components);

    // An instance of the class or of a class a script derived from it.
    bool IsInstance(v8::Isolate *isolate, v8::Local<v8::Value> value, Kind kind);

    // Which of the five `object` is an instance of, if any.
    std::optional<Kind> KindOf(v8::Isolate *isolate, v8::Local<v8::Object> object);

    // Read for a copy rather than a use, of an object KindOf named: false when a component is not a number, with
    // nothing thrown for it, and NaN is let through.
    bool ReadForTransfer(v8::Isolate *isolate, v8::Local<v8::Object> object, Kind kind, double *components);

    // What ReadOrThrow throws. v8pp reports whatever it catches from a converter as a plain Error, where a refused
    // argument is the caller's TypeError (README.md, "Throwing"), and v8pp has no way to be told so. So this throws
    // the TypeError itself, last: as it is destroyed, once v8pp's handler is done with it and has thrown its own.
    // Whoever else catches one and carries on leaves that TypeError to the script: use Read to ask without it.
    // One made with `terminating` throws nothing: the isolate was being stopped while the value was read, v8pp's
    // throw takes that back, and this asks for it again instead. Moved, not copied, so that one object throws:
    // nothing may keep one with std::current_exception or std::exception_ptr, which MSVC copies the object for
    // even though the copy constructor is deleted, and each copy would throw as it is destroyed.
    class Refused final: public std::invalid_argument {
      public:
        Refused(v8::Isolate *isolate, const std::string &message, bool terminating = false);
        Refused(Refused &&other) noexcept;
        Refused(const Refused &)            = delete;
        Refused &operator=(const Refused &) = delete;
        ~Refused() override;

      private:
        v8::Isolate *_isolate;
        bool _terminating;
    };

    // Read for a v8pp converter, which can refuse only by throwing: returns with the components, or throws Refused
    // for a value that is not an instance and for one Read would have thrown for.
    void ReadOrThrow(v8::Isolate *isolate, v8::Local<v8::Value> value, Kind kind, double *components);
} // namespace Framework::Scripting::Builtins::ValueClasses
