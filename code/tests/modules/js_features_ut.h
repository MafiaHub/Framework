/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "../replication_test_world.h"
#include "scripting/node_engine.h"
#include "scripting/builtins/builtins.h"
#include "scripting/builtins/console.h"
#include "scripting/builtins/events.h"
#include "scripting/builtins/execution_environment.h"
#include "scripting/builtins/exports.h"
#include "scripting/builtins/imports.h"
#include "scripting/builtins/messages.h"
#include "scripting/builtins/player.h"
#include "scripting/builtins/text_label.h"
#include "scripting/resource/resource.h"
#include "scripting/resource/resource_manager.h"
#include "utils/version.h"

#include "text_label_ut.h" // TextLabelWorld

#include <cppfs/FileHandle.h>
#include <cppfs/fs.h>

#include <fstream>

// Helper to execute JS and get integer result
static int32_t RunJS(Framework::Scripting::NodeEngine &engine, const char *code) {
    v8::Isolate *isolate = engine.GetIsolate();
    v8::Locker locker(isolate);
    v8::Isolate::Scope isolateScope(isolate);
    v8::HandleScope handleScope(isolate);
    v8::Local<v8::Context> context = engine.GetContext();
    v8::Context::Scope contextScope(context);

    v8::TryCatch tryCatch(isolate);
    v8::Local<v8::String> source = v8::String::NewFromUtf8(isolate, code).ToLocalChecked();
    v8::MaybeLocal<v8::Script> maybeScript = v8::Script::Compile(context, source);

    if (maybeScript.IsEmpty() || tryCatch.HasCaught()) {
        return -999999;
    }

    v8::MaybeLocal<v8::Value> maybeResult = maybeScript.ToLocalChecked()->Run(context);

    if (tryCatch.HasCaught() || maybeResult.IsEmpty()) {
        return -999998;
    }

    v8::Local<v8::Value> result = maybeResult.ToLocalChecked();
    if (!result->IsNumber()) {
        return -999997;
    }

    return result->Int32Value(context).FromJust();
}

// Helper to execute JS and get boolean result
static bool RunJSBool(Framework::Scripting::NodeEngine &engine, const char *code) {
    v8::Isolate *isolate = engine.GetIsolate();
    v8::Locker locker(isolate);
    v8::Isolate::Scope isolateScope(isolate);
    v8::HandleScope handleScope(isolate);
    v8::Local<v8::Context> context = engine.GetContext();
    v8::Context::Scope contextScope(context);

    v8::TryCatch tryCatch(isolate);
    v8::Local<v8::String> source = v8::String::NewFromUtf8(isolate, code).ToLocalChecked();
    v8::MaybeLocal<v8::Script> maybeScript = v8::Script::Compile(context, source);

    if (maybeScript.IsEmpty() || tryCatch.HasCaught()) {
        return false;
    }

    v8::MaybeLocal<v8::Value> maybeResult = maybeScript.ToLocalChecked()->Run(context);

    if (tryCatch.HasCaught() || maybeResult.IsEmpty()) {
        return false;
    }

    return maybeResult.ToLocalChecked()->BooleanValue(isolate);
}

// Helper to execute JS and get string result
static std::string RunJSString(Framework::Scripting::NodeEngine &engine, const char *code) {
    v8::Isolate *isolate = engine.GetIsolate();
    v8::Locker locker(isolate);
    v8::Isolate::Scope isolateScope(isolate);
    v8::HandleScope handleScope(isolate);
    v8::Local<v8::Context> context = engine.GetContext();
    v8::Context::Scope contextScope(context);

    v8::TryCatch tryCatch(isolate);
    v8::Local<v8::String> source = v8::String::NewFromUtf8(isolate, code).ToLocalChecked();
    v8::MaybeLocal<v8::Script> maybeScript = v8::Script::Compile(context, source);

    if (maybeScript.IsEmpty() || tryCatch.HasCaught()) {
        return "";
    }

    v8::MaybeLocal<v8::Value> maybeResult = maybeScript.ToLocalChecked()->Run(context);

    if (tryCatch.HasCaught() || maybeResult.IsEmpty()) {
        return "";
    }

    v8::Local<v8::Value> result = maybeResult.ToLocalChecked();
    if (!result->IsString()) {
        return "";
    }

    v8::String::Utf8Value str(isolate, result);
    return *str ? *str : "";
}

// Helper to check if JS throws
static bool RunJSThrows(Framework::Scripting::NodeEngine &engine, const char *code) {
    v8::Isolate *isolate = engine.GetIsolate();
    v8::Locker locker(isolate);
    v8::Isolate::Scope isolateScope(isolate);
    v8::HandleScope handleScope(isolate);
    v8::Local<v8::Context> context = engine.GetContext();
    v8::Context::Scope contextScope(context);

    v8::TryCatch tryCatch(isolate);
    v8::Local<v8::String> source = v8::String::NewFromUtf8(isolate, code).ToLocalChecked();
    v8::MaybeLocal<v8::Script> maybeScript = v8::Script::Compile(context, source);

    if (maybeScript.IsEmpty()) {
        return true;
    }

    maybeScript.ToLocalChecked()->Run(context);
    return tryCatch.HasCaught();
}

// Run code and return the constructor name of whatever it throws ("TypeError", "Error", ...),
// or "" when it does not throw. Used to assert the builtins' throw-idiom convention.
static std::string RunJSErrorName(Framework::Scripting::NodeEngine &engine, const std::string &code) {
    std::string wrapped = "(() => { try { " + code + "; return ''; } catch (e) { return (e && e.constructor && e.constructor.name) || 'Error'; } })()";
    return RunJSString(engine, wrapped.c_str());
}

// Test helper for Events tests
class EventsTestHelper {
  public:
    static std::string GetTestPath() {
#ifdef _WIN32
        const char *temp = std::getenv("TEMP");
        if (!temp) temp = std::getenv("TMP");
        if (!temp) temp = "C:\\Temp";
        return std::string(temp) + "\\framework_events_test";
#else
        return "/tmp/framework_events_test";
#endif
    }

    static void Setup() {
        cppfs::FileHandle dir = cppfs::fs::open(GetTestPath());
        if (!dir.exists()) {
            dir.createDirectory();
        }
    }

    static void Cleanup() {
        cppfs::FileHandle dir = cppfs::fs::open(GetTestPath());
        if (dir.exists()) {
            dir.removeDirectoryRec();
        }
    }
};

MODULE(js_features, {
    // ========================================
    // BUILTIN TYPES TESTS (single engine to avoid v8pp caching bug)
    // ========================================

    IT("All builtin types work correctly", {
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        {
            v8::Isolate *isolate = engine.GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = engine.GetContext();
            v8::Context::Scope contextScope(context);

            v8::Local<v8::Object> global = context->Global();
            Framework::Scripting::Builtins::RegisterValueTypes(isolate, global);
        }

        // Vector3 tests
        EQUALS(RunJSBool(engine, "typeof Vector3 === 'function'"), true);
        EQUALS(RunJS(engine, "new Vector3(1, 2, 3).x"), 1);
        EQUALS(RunJS(engine, "new Vector3(1, 2, 3).y"), 2);
        EQUALS(RunJS(engine, "new Vector3(1, 2, 3).z"), 3);
        EQUALS(RunJS(engine, "const v = new Vector3(0,0,0); v.x = 5; v.x"), 5);
        EQUALS(RunJS(engine, "const a = new Vector3(1,2,3); a.add(new Vector3(4,5,6)); a.x"), 5);
        EQUALS(RunJS(engine, "new Vector3(1,0,0).dot(new Vector3(0,1,0))"), 0);
        EQUALS(RunJSBool(engine, "Math.abs(new Vector3(3,4,0).length - 5) < 0.001"), true);
        EQUALS(RunJS(engine, "Vector3.zero().x + Vector3.zero().y + Vector3.zero().z"), 0);
        EQUALS(RunJS(engine, "Vector3.one().x + Vector3.one().y + Vector3.one().z"), 3);

        // Vector2 tests
        EQUALS(RunJSBool(engine, "typeof Vector2 === 'function'"), true);
        EQUALS(RunJS(engine, "new Vector2(10, 20).x"), 10);
        EQUALS(RunJS(engine, "new Vector2(10, 20).y"), 20);

        // Vector4 tests
        EQUALS(RunJSBool(engine, "typeof Vector4 === 'function'"), true);
        EQUALS(RunJS(engine, "new Vector4(1,2,3,4).w"), 4);

        // Quaternion tests
        EQUALS(RunJSBool(engine, "typeof Quaternion === 'function'"), true);
        EQUALS(RunJSBool(engine, "Quaternion.identity().w === 1"), true);

        // Color tests
        EQUALS(RunJSBool(engine, "typeof Color === 'function'"), true);
        EQUALS(RunJS(engine, "new Color(255, 128, 64, 255).r"), 255);
        EQUALS(RunJS(engine, "new Color(255, 128, 64, 255).g"), 128);

        engine.Shutdown();
    });

    // Value-type parity: Quaternion gained length/lengthSquared (like Vector) and mul (renamed from
    // multiply — the old name is gone); Color gained NewInstance so native C++ can return a Color.
    IT("Quaternion length/mul parity and Color::NewInstance", {
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        v8::Isolate *isolate = engine.GetIsolate();
        {
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = engine.GetContext();
            v8::Context::Scope contextScope(context);
            v8::Local<v8::Object> global = context->Global();
            Framework::Scripting::Builtins::RegisterValueTypes(isolate, global);

            // Native C++ hands a Color to JS via NewInstance (the native-SDK direction).
            v8::Local<v8::Object> col = Framework::Scripting::Builtins::Color::NewInstance(isolate, glm::vec4(0.25f, 0.5f, 0.75f, 1.0f));
            context->Global()->Set(context, v8pp::to_v8(isolate, "__col"), col).Check();
        }

        // length / lengthSquared, mirroring Vector.
        EQUALS(RunJSBool(engine, "Math.abs(new Quaternion(0,3,4,0).length - 5) < 0.001"), true);
        EQUALS(RunJSBool(engine, "Math.abs(new Quaternion(0,3,4,0).lengthSquared - 25) < 0.001"), true);
        EQUALS(RunJSBool(engine, "Math.abs(Quaternion.identity().length - 1) < 0.001"), true);

        // mul is the (renamed) composition; multiply is gone.
        EQUALS(RunJSBool(engine, "typeof new Quaternion(1,0,0,0).mul === 'function'"), true);
        EQUALS(RunJSBool(engine, "new Quaternion(1,0,0,0).multiply === undefined"), true);
        EQUALS(RunJSBool(engine, "Quaternion.identity().mul(Quaternion.identity()).w === 1"), true);

        // Color::NewInstance produced a real, live Color.
        EQUALS(RunJSBool(engine, "__col instanceof Color"), true);
        EQUALS(RunJSBool(engine, "Math.abs(__col.r - 0.25) < 0.001 && Math.abs(__col.g - 0.5) < 0.001 && Math.abs(__col.b - 0.75) < 0.001"), true);
        EQUALS(RunJSBool(engine, "typeof __col.toHex === 'function'"), true);

        engine.Shutdown();
    });

    // Doc/impl reconciliation (now user-facing via @mafiahub/types): toHex is lowercase, fromHex
    // 3/4-digit shorthands are unsupported (yield white), Quaternion.normalize maps zero to identity,
    // and the ctor is scalar-first (w, x, y, z).
    IT("Color hex and Quaternion normalize/ctor match their docs", {
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        {
            v8::Isolate *isolate = engine.GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = engine.GetContext();
            v8::Context::Scope contextScope(context);
            v8::Local<v8::Object> global = context->Global();
            Framework::Scripting::Builtins::RegisterValueTypes(isolate, global);
        }

        // The 3-argument constructor works and alpha defaults to 1 (v8pp optional-ctor fix).
        EQUALS(RunJSBool(engine, "new Color(0.25, 0.5, 0.75).a === 1"), true);

        // toHex emits lowercase, as documented (exercised through the 3-arg ctor).
        std::string hex = RunJSString(engine, "new Color(1, 0.5, 0).toHex()");
        STREQUALS(hex.c_str(), "#ff8000");
        std::string hexA = RunJSString(engine, "new Color(1, 0.5, 0).toHex(true)");
        STREQUALS(hexA.c_str(), "#ff8000ff");

        // Full-length hex parses; unsupported 3-digit shorthand falls back to opaque white.
        EQUALS(RunJSBool(engine, "Math.abs(Color.fromHex('#ff0000').r - 1) < 0.001"), true);
        EQUALS(RunJSBool(engine, "(() => { const c = Color.fromHex('#f00'); return c.r === 1 && c.g === 1 && c.b === 1; })()"), true);

        // normalize maps a zero quaternion to identity rather than NaN.
        EQUALS(RunJSBool(engine, "(() => { const q = new Quaternion(0,0,0,0).normalize(); return q.w === 1 && q.x === 0 && q.y === 0 && q.z === 0; })()"), true);

        // Constructor is scalar-first: w is the first argument.
        EQUALS(RunJSBool(engine, "(() => { const p = new Quaternion(1,2,3,4); return p.w === 1 && p.x === 2 && p.y === 3 && p.z === 4; })()"), true);

        engine.Shutdown();
    });

    // The two packed layouts Chat (RGBA) and TextLabel (ARGB) accept a Color through are computed by
    // Color::toRGBA/toARGB. Their end-to-end use needs networking/replication (integration-tested);
    // here we lock the byte ordering directly. Color(1, 0.5, 0, 1) -> R=255 G=128 B=0 A=255.
    IT("Color packs to RGBA and ARGB with the documented byte order", {
        Framework::Scripting::Builtins::Color c(1.0f, 0.5f, 0.0f, 1.0f);
        // 0xRRGGBBAA
        UEQUALS(c.toRGBA(), (uint32_t)0xFF80'00FFu);
        // 0xAARRGGBB
        UEQUALS(c.toARGB(), (uint32_t)0xFFFF'8000u);

        // Fully opaque red, distinct in the two layouts.
        Framework::Scripting::Builtins::Color red(1.0f, 0.0f, 0.0f, 1.0f);
        UEQUALS(red.toRGBA(), (uint32_t)0xFF00'00FFu);
        UEQUALS(red.toARGB(), (uint32_t)0xFFFF'0000u);
    });

    // ========================================
    // EVENTS SYSTEM TESTS
    // ========================================

    IT("Events.on registers handler and CleanupResource removes it", {
        EventsTestHelper::Setup();

        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = EventsTestHelper::GetTestPath();
        Framework::Scripting::ResourceManager manager(&engine, config);

        {
            v8::Isolate *isolate = engine.GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = engine.GetContext();
            v8::Context::Scope contextScope(context);

            v8::Local<v8::Object> global = context->Global();
            manager.GetEvents().Register(isolate, context, global, &manager);
            manager.SetCurrentResourceContext("testResource");
        }

        EQUALS(RunJSBool(engine, R"(
            const unsub = Events.on('testEvent', () => {});
            typeof unsub === 'function'
        )"), true);

        EQUALS(manager.GetEvents().GetListenerCount("testEvent"), (size_t)1);

        {
            v8::Isolate *isolate = engine.GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            manager.GetEvents().CleanupResource("testResource");
        }
        EQUALS(manager.GetEvents().GetListenerCount("testEvent"), (size_t)0);

        engine.Shutdown();
        EventsTestHelper::Cleanup();
    });

    IT("Events.listenerCount returns correct count", {
        EventsTestHelper::Setup();

        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = EventsTestHelper::GetTestPath();
        Framework::Scripting::ResourceManager manager(&engine, config);

        {
            v8::Isolate *isolate = engine.GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = engine.GetContext();
            v8::Context::Scope contextScope(context);

            v8::Local<v8::Object> global = context->Global();
            manager.GetEvents().Register(isolate, context, global, &manager);
            manager.SetCurrentResourceContext("testResource");
        }

        EQUALS(RunJS(engine, "Events.listenerCount('countTest')"), 0);
        RunJS(engine, "Events.on('countTest', () => {}); 0");
        EQUALS(RunJS(engine, "Events.listenerCount('countTest')"), 1);
        RunJS(engine, "Events.on('countTest', () => {}); 0");
        EQUALS(RunJS(engine, "Events.listenerCount('countTest')"), 2);

        {
            v8::Isolate *isolate = engine.GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            manager.GetEvents().CleanupResource("testResource");
        }
        engine.Shutdown();
        EventsTestHelper::Cleanup();
    });

    IT("Events unsubscribe function removes handler", {
        EventsTestHelper::Setup();

        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = EventsTestHelper::GetTestPath();
        Framework::Scripting::ResourceManager manager(&engine, config);

        {
            v8::Isolate *isolate = engine.GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = engine.GetContext();
            v8::Context::Scope contextScope(context);

            v8::Local<v8::Object> global = context->Global();
            manager.GetEvents().Register(isolate, context, global, &manager);
            manager.SetCurrentResourceContext("testResource");
        }

        RunJS(engine, "globalThis.unsub = Events.on('unsubTest', () => {}); 0");
        EQUALS(manager.GetEvents().GetListenerCount("unsubTest"), (size_t)1);

        RunJS(engine, "globalThis.unsub(); 0");
        EQUALS(manager.GetEvents().GetListenerCount("unsubTest"), (size_t)0);

        EQUALS(RunJS(engine, "globalThis.same = () => {}; globalThis.first = Events.on('duplicate', same); Events.on('duplicate', same); Events.once('duplicate', same); 0"), 0);
        EQUALS(RunJS(engine, "first(); first(); 0"), 0);
        EQUALS(manager.GetEvents().GetListenerCount("duplicate"), (size_t)2);
        EQUALS(RunJS(engine, "Events.off('duplicate', same); Events.on('duplicate', same); first(); 0"), 0);
        EQUALS(manager.GetEvents().GetListenerCount("duplicate"), (size_t)1);

        {
            v8::Isolate *isolate = engine.GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            manager.GetEvents().CleanupResource("testResource");
        }
        engine.Shutdown();
        EventsTestHelper::Cleanup();
    });

    IT("Events.on throws without resource context", {
        EventsTestHelper::Setup();

        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = EventsTestHelper::GetTestPath();
        Framework::Scripting::ResourceManager manager(&engine, config);

        {
            v8::Isolate *isolate = engine.GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = engine.GetContext();
            v8::Context::Scope contextScope(context);

            v8::Local<v8::Object> global = context->Global();
            manager.GetEvents().Register(isolate, context, global, &manager);
            // NOT setting resource context
        }

        EQUALS(RunJSThrows(engine, "Events.on('test', () => {})"), true);

        engine.Shutdown();
        EventsTestHelper::Cleanup();
    });

    IT("Events.on throws with invalid arguments", {
        EventsTestHelper::Setup();

        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = EventsTestHelper::GetTestPath();
        Framework::Scripting::ResourceManager manager(&engine, config);

        {
            v8::Isolate *isolate = engine.GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = engine.GetContext();
            v8::Context::Scope contextScope(context);

            v8::Local<v8::Object> global = context->Global();
            manager.GetEvents().Register(isolate, context, global, &manager);
            manager.SetCurrentResourceContext("testResource");
        }

        EQUALS(RunJSThrows(engine, "Events.on()"), true);
        EQUALS(RunJSThrows(engine, "Events.on('test')"), true);
        EQUALS(RunJSThrows(engine, "Events.on(123, () => {})"), true);
        EQUALS(RunJSThrows(engine, "Events.on('test', 'notafunction')"), true);

        {
            v8::Isolate *isolate = engine.GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            manager.GetEvents().CleanupResource("testResource");
        }
        engine.Shutdown();
        EventsTestHelper::Cleanup();
    });

    // Throw-idiom convention: arg-shape errors are TypeError (not Error), and Events.off no longer
    // swallows bad arguments — it throws like Events.on. Guards the builtins conventions sweep.
    IT("Events arg-shape errors are TypeError and off is no longer silent", {
        EventsTestHelper::Setup();

        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = EventsTestHelper::GetTestPath();
        Framework::Scripting::ResourceManager manager(&engine, config);

        {
            v8::Isolate *isolate = engine.GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = engine.GetContext();
            v8::Context::Scope contextScope(context);

            v8::Local<v8::Object> global = context->Global();
            manager.GetEvents().Register(isolate, context, global, &manager);
            manager.SetCurrentResourceContext("testResource");
        }

        std::string err;
        // Arg-shape failures throw TypeError.
        err = RunJSErrorName(engine, "Events.on()");
        STREQUALS(err.c_str(), "TypeError");
        err = RunJSErrorName(engine, "Events.on(123, () => {})");
        STREQUALS(err.c_str(), "TypeError");
        err = RunJSErrorName(engine, "Events.emit()");
        STREQUALS(err.c_str(), "TypeError");
        err = RunJSErrorName(engine, "Events.emitTo('r')");
        STREQUALS(err.c_str(), "TypeError");

        // Events.off used to silently ignore bad arguments; it now throws TypeError like on().
        err = RunJSErrorName(engine, "Events.off('e', 'notafn')");
        STREQUALS(err.c_str(), "TypeError");
        err = RunJSErrorName(engine, "Events.off('e')");
        STREQUALS(err.c_str(), "TypeError");
        // A well-formed off() with no matching handler stays a quiet no-op.
        err = RunJSErrorName(engine, "Events.off('e', () => {})");
        STREQUALS(err.c_str(), "");

        // State error: with no resource context, off() can't tell which resource's handler to drop,
        // so it throws Exception::Error like Events.on — not a silent return (README idiom).
        manager.SetCurrentResourceContext("");
        err = RunJSErrorName(engine, "Events.off('e', () => {})");
        STREQUALS(err.c_str(), "Error");

        {
            v8::Isolate *isolate = engine.GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            manager.GetEvents().CleanupResource("testResource");
        }
        engine.Shutdown();
        EventsTestHelper::Cleanup();
    });

    // ========================================
    // CLIENT-EVENT CHANNEL TESTS (onClient)
    // ========================================
    // Assert the guarantee structurally via the two listener counts: onClient() handlers land in a
    // table disjoint from on() and are removed independently. The async emit round-trip stays covered
    // by integration testing (its Promise-aggregation teardown is flaky under this unit harness).

    auto registerEvents = [](Framework::Scripting::NodeEngine &engine, Framework::Scripting::ResourceManager &manager) {
        v8::Isolate *isolate = engine.GetIsolate();
        v8::Locker locker(isolate);
        v8::Isolate::Scope isolateScope(isolate);
        v8::HandleScope handleScope(isolate);
        v8::Local<v8::Context> context = engine.GetContext();
        v8::Context::Scope contextScope(context);
        v8::Local<v8::Object> global = context->Global();
        manager.GetEvents().Register(isolate, context, global, &manager);
        manager.SetCurrentResourceContext("testResource");
    };

    auto cleanupResource = [](Framework::Scripting::NodeEngine &engine, Framework::Scripting::ResourceManager &manager) {
        v8::Isolate *isolate = engine.GetIsolate();
        v8::Locker locker(isolate);
        v8::Isolate::Scope isolateScope(isolate);
        v8::HandleScope handleScope(isolate);
        manager.GetEvents().CleanupResource("testResource");
    };

    // The core guarantee: on() and onClient() (incl. onceClient) register into disjoint tables under
    // the same event name — so a client event, which only ever dispatches into the client table, can
    // never resolve to an on() handler.
    IT("onClient/onceClient register into a table disjoint from on", {
        EventsTestHelper::Setup();
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = EventsTestHelper::GetTestPath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        registerEvents(engine, manager);

        RunJS(engine, "Events.onClient('shared', () => {}); 0");
        // In the client table, invisible to the global on() count.
        EQUALS(manager.GetEvents().GetClientListenerCount("shared"), (size_t)1);
        EQUALS(manager.GetEvents().GetListenerCount("shared"), (size_t)0);

        // Same name on the global bus lands in the other table; neither perturbs the other.
        RunJS(engine, "Events.on('shared', () => {}); 0");
        EQUALS(manager.GetEvents().GetListenerCount("shared"), (size_t)1);
        EQUALS(manager.GetEvents().GetClientListenerCount("shared"), (size_t)1);

        RunJS(engine, "Events.onceClient('once1', () => {}); 0");
        EQUALS(manager.GetEvents().GetClientListenerCount("once1"), (size_t)1);
        EQUALS(manager.GetEvents().GetListenerCount("once1"), (size_t)0);

        cleanupResource(engine, manager);
        engine.Shutdown();
        EventsTestHelper::Cleanup();
    });

    // onClient's unsubscribe fn and offClient remove from the client table only, leaving on() intact.
    IT("onClient unsubscribe and offClient touch only the client table", {
        EventsTestHelper::Setup();
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = EventsTestHelper::GetTestPath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        registerEvents(engine, manager);

        RunJS(engine, R"(
            Events.on('e', () => {});
            globalThis.u = Events.onClient('e', () => {});
            0
        )");
        EQUALS(manager.GetEvents().GetClientListenerCount("e"), (size_t)1);
        EQUALS(manager.GetEvents().GetListenerCount("e"), (size_t)1);

        RunJS(engine, "globalThis.u(); 0");
        EQUALS(manager.GetEvents().GetClientListenerCount("e"), (size_t)0);
        EQUALS(manager.GetEvents().GetListenerCount("e"), (size_t)1); // on() handler untouched

        RunJS(engine, R"(
            globalThis.h = () => {};
            Events.onClient('e', globalThis.h);
            0
        )");
        EQUALS(manager.GetEvents().GetClientListenerCount("e"), (size_t)1);
        EQUALS(RunJS(engine, "globalThis.removeCopy = Events.onClient('e', globalThis.h); removeCopy(); removeCopy(); 0"), 0);
        EQUALS(manager.GetEvents().GetClientListenerCount("e"), (size_t)1);
        RunJS(engine, "Events.offClient('e', globalThis.h); 0");
        EQUALS(manager.GetEvents().GetClientListenerCount("e"), (size_t)0);

        cleanupResource(engine, manager);
        engine.Shutdown();
        EventsTestHelper::Cleanup();
    });

    // CleanupResource drops client handlers along with global ones (a resource stop leaks neither).
    IT("CleanupResource clears client handlers", {
        EventsTestHelper::Setup();
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = EventsTestHelper::GetTestPath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        registerEvents(engine, manager);

        RunJS(engine, R"(
            Events.on('e', () => {});
            Events.onClient('e', () => {});
            0
        )");
        EQUALS(manager.GetEvents().GetClientListenerCount("e"), (size_t)1);
        EQUALS(manager.GetEvents().GetListenerCount("e"), (size_t)1);

        cleanupResource(engine, manager);
        EQUALS(manager.GetEvents().GetClientListenerCount("e"), (size_t)0);
        EQUALS(manager.GetEvents().GetListenerCount("e"), (size_t)0);

        engine.Shutdown();
        EventsTestHelper::Cleanup();
    });

    // ========================================
    // EMISSION AGGREGATION
    // ========================================
    IT("emit aggregates its handlers' failures without the script's Promise.allSettled", {
        EventsTestHelper::Setup();
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = EventsTestHelper::GetTestPath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        registerEvents(engine, manager);

        RunJS(engine, R"(
            globalThis.__failed = 0;
            Promise.allSettled = function () { throw new Error('not to be used'); };
            Events.on('mixed', () => { throw new Error('sync failure'); });
            Events.on('mixed', () => 1);
            Events.on('mixed', async () => { await null; throw new Error('async failure'); });
            Events.emit('mixed').then(() => { globalThis.__failed = -1; }, (error) => { globalThis.__failed = error instanceof AggregateError && error.errors[0].message === 'sync failure' && error.errors[1].message === 'async failure' ? error.errors.length : -2; });
            0
        )");

        for (int i = 0; i < 8; ++i) engine.Tick();

        EQUALS(RunJS(engine, "globalThis.__failed"), 2);

        cleanupResource(engine, manager);
        engine.Shutdown();
        EventsTestHelper::Cleanup();
    });

    IT("emit reaches more handlers and passes more arguments than it keeps on the stack, in order", {
        EventsTestHelper::Setup();
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = EventsTestHelper::GetTestPath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        registerEvents(engine, manager);

        EQUALS(RunJS(engine, R"(
            globalThis.__order = '';
            globalThis.__seen = [];
            for (let i = 0; i < 7; ++i) {
                Events.on('many', (...args) => { __order += i; __seen.push(args.length + ':' + args.join('')); });
                Events.onLocal('manyLocal', (...args) => { __order += i; __seen.push(args.length + ':' + args.join('')); });
            }
            Events.emit('many', 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 'a', 'b');
            Events.emitLocal('manyLocal', 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 'a', 'b');
            (__order === '01234560123456' && __seen.length === 14 && __seen.every((seen) => seen === '12:0123456789ab')) ? 1 : 0
        )"),
            1);

        cleanupResource(engine, manager);
        engine.Shutdown();
        EventsTestHelper::Cleanup();
    });

    IT("emit finds the handlers of a name that is not ASCII or not well-formed, as it was registered", {
        EventsTestHelper::Setup();
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = EventsTestHelper::GetTestPath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        registerEvents(engine, manager);

        // Registering reads the name through v8pp, emitting in one pass: the two must give the same bytes, for a
        // lone surrogate too, and tell two of those apart.
        EQUALS(RunJS(engine, R"(
            globalThis.__hits = 0;
            const names = ['caf\u00e9', '\u65e5\u672c', 'smile \u{1F600}', 'lone \ud800', 'lone \udc00', 'x'.repeat(100) + '\u00e9', 'y'.repeat(5000) + '\ud801'];
            names.forEach((name, index) => {
                Events.on(name, () => { __hits += 10 ** index; });
                Events.onLocal(name, () => { __hits += 10 ** index; });
            });
            for (const name of names) {
                Events.emit(name);
                Events.emitLocal(name);
            }
            __hits
        )"),
            2222222);

        cleanupResource(engine, manager);
        engine.Shutdown();
        EventsTestHelper::Cleanup();
    });

    IT("emit still rejects when a handler rejects", {
        EventsTestHelper::Setup();
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = EventsTestHelper::GetTestPath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        registerEvents(engine, manager);

        RunJS(engine, R"(
            globalThis.__r = 0;
            Events.on('boom', () => { throw new Error('handler failed'); });
            Events.emit('boom').then(() => { globalThis.__r = 1; },
                                          () => { globalThis.__r = 2; });
            0
        )");

        for (int i = 0; i < 8; ++i) engine.Tick();

        EQUALS(RunJS(engine, "globalThis.__r"), 2);

        cleanupResource(engine, manager);
        engine.Shutdown();
        EventsTestHelper::Cleanup();
    });

    // ========================================
    // IMPORTS (real cross-resource values)
    // ========================================
    // imports.get must return an object of *real* export values keyed by name — mirroring
    // Exports.get — not a placeholder listing export names. Regression guard for the old
    // `_availableExports` stub that returned names instead of values.
    IT("imports.get builds an object of real export values keyed by name", {
        EventsTestHelper::Setup();

        // Provider resource declaring two exports in its manifest.
        std::string providerPath = EventsTestHelper::GetTestPath() + "/provider";
        {
            cppfs::FileHandle dir = cppfs::fs::open(providerPath);
            if (!dir.exists()) dir.createDirectory();
            std::ofstream pkg(providerPath + "/package.json");
            pkg << R"({"name":"provider","version":"1.0.0","mafiahub":{"exports":["alpha","beta"]}})";
        }

        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        v8::Isolate *isolate = engine.GetIsolate();
        {
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = engine.GetContext();
            v8::Context::Scope contextScope(context);

            Framework::Scripting::Resource provider(providerPath);
            provider.SetIsolate(isolate);
            EQUALS(provider.RegisterExport("alpha", v8::Integer::New(isolate, 42)), true);
            EQUALS(provider.RegisterExport("beta", v8pp::to_v8(isolate, std::string("hello"))), true);

            v8::Local<v8::Object> imported = Framework::Scripting::Builtins::Imports::BuildImportsObject(isolate, context, &provider);
            context->Global()->Set(context, v8pp::to_v8(isolate, "__imp"), imported).Check();
        }

        // Real values, not a name list.
        EQUALS(RunJS(engine, "__imp.alpha"), 42);
        EQUALS(RunJSBool(engine, "__imp.beta === 'hello'"), true);
        // The old placeholder key must be gone, and only the two exports present.
        EQUALS(RunJSBool(engine, "__imp._availableExports === undefined"), true);
        EQUALS(RunJSBool(engine, "Object.keys(__imp).length === 2"), true);

        engine.Shutdown();
        EventsTestHelper::Cleanup();
    });

    // ========================================
    // MESSAGES (handler lifecycle)
    // ========================================
    // messages.handle stores a Global<Function> per (resource, type). A stopped resource must not
    // leave those handlers behind until full Shutdown — CleanupResource drops them eagerly, like
    // Events. (The cross-isolate guard added alongside can only be exercised with two live isolates,
    // which libnode cannot host in one process, so it is covered by integration testing.)
    auto registerMessages = [](Framework::Scripting::NodeEngine &engine, Framework::Scripting::ResourceManager &manager) {
        v8::Isolate *isolate = engine.GetIsolate();
        v8::Locker locker(isolate);
        v8::Isolate::Scope isolateScope(isolate);
        v8::HandleScope handleScope(isolate);
        v8::Local<v8::Context> context = engine.GetContext();
        v8::Context::Scope contextScope(context);
        Framework::Scripting::Builtins::Messages::Register(isolate, context, context->Global(), &manager);
    };

    auto pumpMessages = [](Framework::Scripting::NodeEngine &engine) {
        for (int i = 0; i < 8; ++i) {
            {
                v8::Isolate *isolate = engine.GetIsolate();
                v8::Locker locker(isolate);
                v8::Isolate::Scope isolateScope(isolate);
                v8::HandleScope handleScope(isolate);
                v8::Local<v8::Context> context = engine.GetContext();
                v8::Context::Scope contextScope(context);
                Framework::Scripting::Builtins::Messages::ProcessPendingResponses(isolate, context);
            }
            engine.Tick();
        }
    };

    // A registered handler answers a same-isolate request; after CleanupResource the same request
    // is rejected because the handler is gone — proving the resource's handlers were released.
    IT("messages.request round-trips, and CleanupResource drops the handler", {
        EventsTestHelper::Setup();
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = EventsTestHelper::GetTestPath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        registerMessages(engine, manager);

        // Arg-shape failures throw TypeError (convention), before any state checks.
        std::string margErr;
        margErr = RunJSErrorName(engine, "Messages.request(123)");
        STREQUALS(margErr.c_str(), "TypeError");
        margErr = RunJSErrorName(engine, "Messages.send('r')");
        STREQUALS(margErr.c_str(), "TypeError");

        // Register the handler as resource 'provider'.
        manager.SetCurrentResourceContext("provider");
        RunJS(engine, "Messages.handle('ping', (payload, reply) => { reply(payload + 1); }); 0");

        // Issue a request as resource 'consumer'.
        manager.SetCurrentResourceContext("consumer");
        RunJS(engine, R"(
            globalThis.__reply = 0;
            Messages.request('provider', 'ping', 41).then(v => { globalThis.__reply = v; },
                                                                    () => { globalThis.__reply = -1; });
            0
        )");
        pumpMessages(engine);
        EQUALS(RunJS(engine, "globalThis.__reply"), 42);

        // A request whose target hasn't replied yet stays pending...
        manager.SetCurrentResourceContext("provider");
        RunJS(engine, "Messages.handle('slow', (payload, reply) => { globalThis.__saved = reply; }); 0");
        manager.SetCurrentResourceContext("consumer");
        RunJS(engine, R"(
            globalThis.__inflight = 0;
            Messages.request('provider', 'slow', 1).then(() => { globalThis.__inflight = 1; },
                                                                   () => { globalThis.__inflight = 2; });
            0
        )");
        pumpMessages(engine);
        EQUALS(RunJS(engine, "globalThis.__inflight"), 0);

        // Drop 'provider' handlers and reject requests tied to it as its resource stops.
        {
            v8::Isolate *isolate = engine.GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = engine.GetContext();
            v8::Context::Scope contextScope(context);
            Framework::Scripting::Builtins::Messages::CleanupResource(isolate, context, "provider");
        }
        pumpMessages(engine);
        // ...and the in-flight Promise now rejects instead of hanging forever.
        EQUALS(RunJS(engine, "globalThis.__inflight"), 2);

        // A new request after cleanup also rejects: no handler remains for the target resource.
        RunJS(engine, R"(
            globalThis.__after = 0;
            Messages.request('provider', 'ping', 1).then(() => { globalThis.__after = 1; },
                                                                   () => { globalThis.__after = 2; });
            0
        )");
        pumpMessages(engine);
        EQUALS(RunJS(engine, "globalThis.__after"), 2);

        {
            v8::Isolate *isolate = engine.GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            Framework::Scripting::Builtins::Messages::Shutdown();
        }
        engine.Shutdown();
        EventsTestHelper::Cleanup();
    });

    // A reply settles the requester's promise as it is processed, and the continuation runs right then, inside
    // ProcessPendingResponses. A continuation that requests again must find the request table unlocked.
    IT("messages.request can be chained from a reply's continuation", {
        EventsTestHelper::Setup();
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = EventsTestHelper::GetTestPath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        registerMessages(engine, manager);

        manager.SetCurrentResourceContext("provider");
        RunJS(engine, "Messages.handle('ping', (payload, reply) => { reply(payload + 1); }); 0");
        manager.SetCurrentResourceContext("consumer");
        RunJS(engine, R"(
            globalThis.__chain = 0;
            Messages.request('provider', 'ping', 1)
                .then((v) => Messages.request('provider', 'ping', v))
                .then((v) => { globalThis.__chain = v; }, () => { globalThis.__chain = -1; });
            0
        )");
        pumpMessages(engine);
        EQUALS(RunJS(engine, "globalThis.__chain"), 3);

        {
            v8::Isolate *isolate = engine.GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            Framework::Scripting::Builtins::Messages::Shutdown();
        }
        engine.Shutdown();
        EventsTestHelper::Cleanup();
    });

    // ========================================
    // REGISTRATION SHAPE
    // ========================================
    // RegisterValueTypes publishes only the value types; Player gained a Register that publishes its
    // constructor like its handle-type siblings (Entity, TextLabel). Guards the registration sweep.
    IT("RegisterValueTypes and Player::Register publish their constructors", {
        EventsTestHelper::Setup();
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        v8::Isolate *isolate = engine.GetIsolate();
        {
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = engine.GetContext();
            v8::Context::Scope contextScope(context);
            v8::Local<v8::Object> target = context->Global();
            Framework::Scripting::Builtins::RegisterValueTypes(isolate, target);
            Framework::Scripting::Builtins::Player::Register(isolate, target);
        }

        // Value types published by RegisterValueTypes.
        EQUALS(RunJSBool(engine, "typeof Vector3 === 'function'"), true);
        EQUALS(RunJSBool(engine, "typeof Color === 'function'"), true);
        // Player constructor published by the new Player::Register.
        EQUALS(RunJSBool(engine, "typeof Player === 'function'"), true);

        engine.Shutdown();
        EventsTestHelper::Cleanup();
    });

    // TextLabel options are validated before anything is created, so a bad key throws a TypeError
    // with no replication at all, and a good set gets as far as the replication check.
    IT("TextLabel.create validates its options before it needs replication", {
        EventsTestHelper::Setup();
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        v8::Isolate *isolate = engine.GetIsolate();
        {
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = engine.GetContext();
            v8::Context::Scope contextScope(context);
            v8::Local<v8::Object> target = context->Global();
            Framework::Scripting::Builtins::RegisterValueTypes(isolate, target);
            Framework::Scripting::Builtins::TextLabel::Register(isolate, target);
        }

        const char *rejected[] {
            "{ colour: 1 }",
            "{ fontSize: 0 }",
            "{ color: 'red' }",
            "{ color: '1234567' }",
            "{ outline: { color: 'x00ff00' } }",
            "{ outline: { width: 9 } }",
            "{ shadow: 'soft' }",
            "{ sizeMode: 'huge' }",
            "{ style: 7 }",
            "{ attachTo: -1 }",
            "{ position: 'here' }",
            "{ drawDistance: 0 }",
            "{ virtualWorld: 1.5 }",
            "{ minSize: 20, maxSize: 10 }",
            "{ showTo: 5 }",
            "{ showTo: ['a'] }",
            "{ hideFrom: [null] }",
            "{ hideFrom: [, 1] }",
            "{ hideForTarget: 1 }",
            "{ font: 5 }",
            "{ font: 'x'.repeat(65) }",
            "{ minDrawDistance: -1 }",
            "{ minFadeDistance: 'far' }",
            "{ attachBone: 7 }",
            "{ attachBone: 'b'.repeat(65) }",
        };
        for (const char *options : rejected) {
            STREQUALS(RunJSErrorName(engine, std::string("TextLabel.create(0, 0, 0, 'x', ") + options + ")").c_str(), "TypeError");
        }

        const std::string accepted = "TextLabel.create(0, 0, 0, 'x', { fontSize: 20, opacity: 0.5, outline: { width: 2 }, shadow: { blur: 4 }, background: true, sizeMode: 'world', "
                                     "style: 'box', attachTo: 5, offset: [0, 0, 10], markup: true, align: 'left', anchor: 'bottom', color: new Color(1, 0, 0, 1), showTo: [], hideFrom: null, hideForTarget: true, "
                                     "font: 'Inter', minDrawDistance: 2, minFadeDistance: 4 })";
        STREQUALS(RunJSErrorName(engine, accepted).c_str(), "Error");
        STREQUALS(RunJSErrorName(engine, "TextLabel.create(0, 0, 0, 'x', 18, 40)").c_str(), "Error");

        engine.Shutdown();
        EventsTestHelper::Cleanup();
    });

    IT("TextLabel.update survives a getter that destroys the label, and checks targets and sizes", {
        EventsTestHelper::Setup();
        TextLabelWorld world;
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        v8::Isolate *isolate = engine.GetIsolate();
        {
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = engine.GetContext();
            v8::Context::Scope contextScope(context);
            v8::Local<v8::Object> target = context->Global();
            Framework::Scripting::Builtins::RegisterValueTypes(isolate, target);
            Framework::Scripting::Builtins::TextLabel::Register(isolate, target);
        }

        // The getter destroys the label and makes another, which may be given its memory: an update
        // still holding the old pointer would then write the opacity into the new label.
        STREQUALS(RunJSString(engine, "(() => { const l = TextLabel.create(0, 0, 0, 'x'); let fresh; l.update({ get opacity() { l.destroy(); fresh = TextLabel.create(0, 0, 0, 'z'); return 0.25; } }); "
                                      "return fresh.getOptions().opacity + '|' + l.getOptions(); })()")
                      .c_str(),
            "1|null");

        STREQUALS(RunJSErrorName(engine, "TextLabel.create(0, 0, 0, 'x', { attachTo: 99999 })").c_str(), "TypeError");
        STREQUALS(RunJSErrorName(engine, "const l = TextLabel.create(0, 0, 0, 'x'); l.attachTo(l.id)").c_str(), "TypeError");
        STREQUALS(RunJSErrorName(engine, "const l = TextLabel.create(0, 0, 0, 'x'); l.update({ attachTo: l.id })").c_str(), "TypeError");
        STREQUALS(RunJSErrorName(engine, "const l = TextLabel.create(0, 0, 0, 'x', { maxSize: 10 }); l.update({ minSize: 20 })").c_str(), "TypeError");
        STREQUALS(RunJSErrorName(engine, "const t = TextLabel.create(0, 0, 0, 't'); TextLabel.create(0, 0, 0, 'x', { attachTo: t, minSize: 4, maxSize: 10 })").c_str(), "");
        // A near edge at or past the far one is allowed (the label never draws), and a value that is not finite changes nothing.
        STREQUALS(RunJSString(engine, "(() => { const l = TextLabel.create(0, 0, 0, 'x', { drawDistance: 20, minDrawDistance: 20 }); l.setMinDrawDistance(25); l.update({ ...l.getOptions(), text: 'hi', drawDistance: 24 }); "
                                      "l.setMinDrawDistance(NaN); l.setMinFadeDistance(Infinity); return [l.text, l.drawDistance, l.minDrawDistance, l.minFadeDistance].join(); })()")
                      .c_str(),
            "hi,24,25,0");

        // The near edge and the font read back through getOptions(), the properties and the setters.
        STREQUALS(RunJSString(engine, "(() => { const l = TextLabel.create(0, 0, 0, 'x', { drawDistance: 20, minDrawDistance: 5, minFadeDistance: 7, font: 'Inter' }); const o = l.getOptions(); "
                                      "const copy = TextLabel.create(0, 0, 0, 'y', o).getOptions(); l.setMinDrawDistance(3); l.setMinFadeDistance(4); l.update({ font: null }); "
                                      "return [o.minDrawDistance, o.minFadeDistance, o.font, copy.minDrawDistance, copy.font, l.minDrawDistance, l.minFadeDistance, JSON.stringify(l.font)].join(); })()")
                      .c_str(),
            "5,7,Inter,5,Inter,3,4,\"\"");
        // The bone goes with the target: kept by update() and a re-attach through options, set by attachTo() (none when
        // omitted), cleared by detaching.
        STREQUALS(RunJSString(engine, "(() => { const t = TextLabel.create(0, 0, 0, 't'); const l = TextLabel.create(0, 0, 0, 'x', { attachTo: t, attachBone: 'head', offset: [0, 0, 5] }); const o = l.getOptions(); "
                                      "l.update({ text: 'y' }); const kept = l.attachBone; l.update({ attachTo: t }); const reattached = l.attachBone; l.attachTo(t, [0, 0, 1], 'spine_03'); const viaCall = l.attachBone; "
                                      "l.attachTo(t); const omitted = JSON.stringify(l.attachBone); l.update({ attachBone: 'Head' }); l.detach(); "
                                      "return [o.attachBone, kept, reattached, viaCall, omitted, JSON.stringify(l.attachBone), JSON.stringify(l.getOptions().attachBone)].join(); })()")
                      .c_str(),
            "head,head,head,spine_03,\"\",\"\",\"\"");
        STREQUALS(RunJSErrorName(engine, "const t3 = TextLabel.create(0, 0, 0, 't'); TextLabel.create(0, 0, 0, 'x').attachTo(t3, undefined, 5)").c_str(), "TypeError");

        // update() takes the label together with what it follows, before and after the options name it.
        STREQUALS(RunJSErrorName(engine, "const t2 = TextLabel.create(0, 0, 0, 't'); const l2 = TextLabel.create(0, 0, 0, 'x'); l2.update({ attachTo: t2, offset: [0, 0, 2] }); if (l2.getOptions().attachTo !== t2.id) throw new RangeError('not attached'); "
                                         "l2.update({ text: 'moved', hideForTarget: true }); if (l2.getOptions().attachTo !== t2.id || l2.getOptions().text !== 'moved') throw new RangeError('lost its target')")
                      .c_str(),
            "");

        engine.Shutdown();
        EventsTestHelper::Cleanup();
    });

    // A value that is no player or id is the caller's TypeError; an id that is no player's avatar, gone
    // or an NPC, is a plain Error.
    IT("TextLabel viewer options take connected players and getAudience reads them back as network ids", {
        EventsTestHelper::Setup();
        TextLabelWorld world;
        auto *manager = world.Manager();
        uint64_t players[2];
        const MafiaNet::PeerGuid guids[2] {MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(71)), MafiaNet::ToPeerGuid(MafiaNet::RakNetGUID(72))};
        for (int i = 0; i < 2; ++i) {
            players[i] = world.MakeTarget();
            manager->SetViewer(guids[i], players[i]);
        }
        const uint64_t npc  = world.MakeTarget();
        const std::string a = std::to_string(players[0]);
        const std::string b = std::to_string(players[1]);
        const std::string n = std::to_string(npc);

        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        v8::Isolate *isolate = engine.GetIsolate();
        {
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = engine.GetContext();
            v8::Context::Scope contextScope(context);
            v8::Local<v8::Object> target = context->Global();
            Framework::Scripting::Builtins::RegisterValueTypes(isolate, target);
            Framework::Scripting::Builtins::TextLabel::Register(isolate, target);
        }

        const std::string read = "const viewers = (l) => { const o = l.getAudience(); return JSON.stringify([o.showTo, o.hideFrom, o.hideForTarget]); };";
        const std::string flow = "(() => { " + read + " const l = TextLabel.create(0, 0, 0, 'x', { showTo: [" + a + "], hideFrom: [{ id: " + b + " }], hideForTarget: true }); const made = viewers(l); l.setVisibleFor(" + b + ", true); l.setVisibleFor(" + a
                                 + ", false); const toggled = viewers(l); l.update(l.getOptions()); const again = viewers(l); l.update({ showTo: null, hideFrom: [] }); return made + '|' + toggled + '|' + again + '|' + viewers(l); })()";
        const std::string toggled = "[[" + b + "],[" + a + "],true]";
        STREQUALS(RunJSString(engine, flow.c_str()).c_str(), ("[[" + a + "],[" + b + "],true]|" + toggled + "|" + toggled + "|[null,[],true]").c_str());
        STREQUALS(RunJSString(engine, "JSON.stringify(TextLabel.create(0, 0, 0, 'x', { showTo: [] }).getAudience().showTo)").c_str(), "[]");

        STREQUALS(RunJSErrorName(engine, "TextLabel.create(0, 0, 0, 'x', { showTo: [" + n + "] })").c_str(), "Error");
        STREQUALS(RunJSErrorName(engine, "TextLabel.create(0, 0, 0, 'x', { hideFrom: [99999] })").c_str(), "Error");
        STREQUALS(RunJSErrorName(engine, "TextLabel.create(0, 0, 0, 'x', { hideFrom: [0] })").c_str(), "Error");
        STREQUALS(RunJSErrorName(engine, "TextLabel.create(0, 0, 0, 'x').setVisibleFor(" + n + ", true)").c_str(), "Error");
        STREQUALS(RunJSErrorName(engine, "TextLabel.create(0, 0, 0, 'x').setVisibleFor(0, true)").c_str(), "Error");
        STREQUALS(RunJSErrorName(engine, "TextLabel.create(0, 0, 0, 'x').setVisibleFor(null, true)").c_str(), "TypeError");
        STREQUALS(RunJSErrorName(engine, "TextLabel.create(0, 0, 0, 'x').setVisibleFor(" + a + ")").c_str(), "TypeError");
        STREQUALS(RunJSErrorName(engine, "TextLabel.create(0, 0, 0, 'x').setVisibleFor(99999, false)").c_str(), "Error");
        // A bad player in an update changes nothing else in it.
        STREQUALS(RunJSString(engine, "(() => { const l = TextLabel.create(0, 0, 0, 'x'); try { l.update({ opacity: 0.5, hideFrom: [99999] }); } catch (e) {} return String(l.getOptions().opacity); })()").c_str(), "1");

        // getOptions() carries no audience, so applying it cannot change who sees a label.
        STREQUALS(RunJSString(engine, ("(() => { const o = TextLabel.create(0, 0, 0, 'x', { hideFrom: [" + a + "], hideForTarget: true }).getOptions(); return String('showTo' in o || 'hideFrom' in o || 'hideForTarget' in o); })()").c_str()).c_str(), "false");
        STREQUALS(RunJSString(engine, ("(() => { const seed = TextLabel.create(0, 0, 0, 'a'); const l = TextLabel.create(0, 0, 0, 'b', { hideFrom: [" + a + "] }); l.update(seed.getOptions()); return JSON.stringify(l.getAudience().hideFrom); })()").c_str()).c_str(),
            ("[" + a + "]").c_str());

        // A player with no avatar stays hidden through a getOptions() round trip, old or new, and is
        // only left out of what getAudience() can show.
        RunJSString(engine, ("globalThis.kept = TextLabel.create(0, 0, 0, 'k', { hideFrom: [" + a + "] }); globalThis.snapshot = kept.getOptions(); 'x'").c_str());
        const uint64_t kept = std::stoull(RunJSString(engine, "String(kept.id)"));
        manager->ClearViewer(guids[0]);
        world.server.world.Destroy(players[0]);
        STREQUALS(RunJSString(engine, "kept.update(snapshot); kept.update(kept.getOptions()); JSON.stringify(kept.getAudience().hideFrom)").c_str(), "[]");
        EQUALS(world.Viewers(kept).Admits(guids[0]), false);

        engine.Shutdown();
        EventsTestHelper::Cleanup();
    });

    // ========================================
    // JS-FACING NAMING
    // ========================================
    // Guards the breaking renames — the old names must be gone. Everything the Framework namespace
    // object carried now sits at the global root, and the object itself is deleted. The runtime-flags
    // global is ExecutionEnvironment (was Environment) with camelCase isClient/isServer.
    IT("Framework namespace bindings moved to the global root", {
        EventsTestHelper::Setup();
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = EventsTestHelper::GetTestPath();
        Framework::Scripting::ResourceManager manager(&engine, config);

        {
            v8::Isolate *isolate = engine.GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = engine.GetContext();
            v8::Context::Scope contextScope(context);
            // Registered at the global root, as production does.
            Framework::Scripting::Builtins::Exports::Register(isolate, context, context->Global(), &manager);
            Framework::Scripting::Builtins::ExecutionEnvironment::Register(isolate, context, context->Global(), /*isClient*/ true, "1.2.3-rc.1");
        }

        EQUALS(RunJSBool(engine, "typeof Exports === 'object' && Exports !== null"), true);
        EQUALS(RunJSBool(engine, "typeof Exports.register === 'function'"), true);
        EQUALS(RunJSBool(engine, "typeof Exports.get === 'function'"), true);
        EQUALS(RunJSBool(engine, "typeof Framework === 'undefined'"), true);

        // ExecutionEnvironment at root, camelCase flags; old Environment name and PascalCase are gone.
        EQUALS(RunJSBool(engine, "ExecutionEnvironment.isClient === true"), true);
        EQUALS(RunJSBool(engine, "ExecutionEnvironment.isServer === false"), true);
        EQUALS(RunJSBool(engine, (std::string("ExecutionEnvironment.frameworkVersion === '") + Framework::Utils::Version::rel + "'").c_str()), true);
        EQUALS(RunJSBool(engine, "ExecutionEnvironment.modVersion === '1.2.3-rc.1'"), true);
        EQUALS(RunJSBool(engine, "!Reflect.set(ExecutionEnvironment, 'modVersion', 'x') && !Reflect.deleteProperty(ExecutionEnvironment, 'modVersion')"), true);
        EQUALS(RunJSBool(engine, "typeof Environment === 'undefined'"), true);
        EQUALS(RunJSBool(engine, "ExecutionEnvironment.IsClient === undefined"), true);
        EQUALS(RunJSBool(engine, "ExecutionEnvironment.IsServer === undefined"), true);

        engine.Shutdown();
        EventsTestHelper::Cleanup();
    });

    // ========================================
    // RE-REGISTER SAFETY (callback-context reuse)
    // ========================================
    // A second Register() must not dangle the v8::Externals baked during the first one. Regression
    // guard for the double-Register use-after-free: externals captured before the second call must
    // still resolve to live memory afterwards.

    // An unsubscribe closure from the first Register() must still remove its handler after a second.
    IT("Second Register keeps a prior unsubscribe closure valid", {
        EventsTestHelper::Setup();
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = EventsTestHelper::GetTestPath();
        Framework::Scripting::ResourceManager manager(&engine, config);

        // Stash the unsubscribe closure from the first Register().
        registerEvents(engine, manager);
        RunJS(engine, "globalThis.oldUnsub = Events.on('persist', () => {}); 0");
        EQUALS(manager.GetEvents().GetListenerCount("persist"), (size_t)1);

        // Re-register on the same Events instance (the path that previously freed the context
        // out from under oldUnsub). Handler tables are untouched.
        registerEvents(engine, manager);
        EQUALS(manager.GetEvents().GetListenerCount("persist"), (size_t)1);

        // The old closure still reaches the live context and removes its handler.
        RunJS(engine, "globalThis.oldUnsub(); 0");
        EQUALS(manager.GetEvents().GetListenerCount("persist"), (size_t)0);

        cleanupResource(engine, manager);
        engine.Shutdown();
        EventsTestHelper::Cleanup();
    });

    // The old Events.on function (its template data holds the context) must still dispatch
    // into the same Events after a second Register(), and the new Events must work too.
    IT("Second Register keeps prior function-template externals valid", {
        EventsTestHelper::Setup();
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = EventsTestHelper::GetTestPath();
        Framework::Scripting::ResourceManager manager(&engine, config);

        // Capture the on() function from the first Register(), then re-register over it.
        registerEvents(engine, manager);
        RunJS(engine, "globalThis.oldOn = Events.on; 0");
        registerEvents(engine, manager);

        // The captured function still registers into the same Events instance.
        RunJS(engine, "globalThis.oldOn('again', () => {}); 0");
        EQUALS(manager.GetEvents().GetListenerCount("again"), (size_t)1);

        // And the freshly-installed Events works too.
        RunJS(engine, "Events.on('fresh', () => {}); 0");
        EQUALS(manager.GetEvents().GetListenerCount("fresh"), (size_t)1);

        cleanupResource(engine, manager);
        engine.Shutdown();
        EventsTestHelper::Cleanup();
    });

    IT("ResourceManager reset keeps prior callback externals safe", {
        EventsTestHelper::Setup();
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = EventsTestHelper::GetTestPath();
        Framework::Scripting::ResourceManager manager(&engine, config);

        registerEvents(engine, manager);
        RunJS(engine, R"(
            globalThis.oldOn = Events.on;
            globalThis.oldUnsub = Events.on('beforeReset', () => {});
            0
        )");
        EQUALS(manager.GetEvents().GetListenerCount("beforeReset"), (size_t)1);

        manager.Reset();
        EQUALS(manager.GetEvents().GetListenerCount("beforeReset"), (size_t)0);

        registerEvents(engine, manager);
        RunJS(engine, "globalThis.oldUnsub(); globalThis.oldOn('afterReset', () => {}); 0");
        EQUALS(manager.GetEvents().GetListenerCount("afterReset"), (size_t)1);

        RunJS(engine, "Events.on('freshAfterReset', () => {}); 0");
        EQUALS(manager.GetEvents().GetListenerCount("freshAfterReset"), (size_t)1);

        cleanupResource(engine, manager);
        engine.Shutdown();
        EventsTestHelper::Cleanup();
    });

    // ========================================
    // CONSOLE BUILTIN TESTS
    // ========================================

    IT("console methods are callable without crash", {
        EventsTestHelper::Setup();

        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = EventsTestHelper::GetTestPath();
        Framework::Scripting::ResourceManager manager(&engine, config);

        {
            v8::Isolate *isolate = engine.GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = engine.GetContext();
            v8::Context::Scope contextScope(context);

            Framework::Scripting::Builtins::Console::Register(isolate, context, &manager);
        }

        EQUALS(RunJSBool(engine, "typeof console.log === 'function'"), true);
        EQUALS(RunJSBool(engine, "typeof console.warn === 'function'"), true);
        EQUALS(RunJSBool(engine, "typeof console.error === 'function'"), true);

        RunJS(engine, "console.log('test'); 0");
        RunJS(engine, "console.warn('warn'); 0");
        RunJS(engine, "console.error('error'); 0");
        RunJS(engine, "console.log('a', 'b', 1, 2, true, null, {x:1}); 0");

        engine.Shutdown();
        EventsTestHelper::Cleanup();
    });

    IT("Console::FormatValue formats functions as [Function]", {
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        {
            v8::Isolate *isolate = engine.GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = engine.GetContext();
            v8::Context::Scope contextScope(context);

            // Test arrow function
            v8::Local<v8::String> arrowCode = v8::String::NewFromUtf8(isolate, "() => {}").ToLocalChecked();
            v8::Local<v8::Value> arrowFn = v8::Script::Compile(context, arrowCode).ToLocalChecked()->Run(context).ToLocalChecked();
            std::string arrowResult = Framework::Scripting::Builtins::Console::FormatValue(isolate, arrowFn);
            STREQUALS(arrowResult.c_str(), "[Function]");

            // Test regular function
            v8::Local<v8::String> funcCode = v8::String::NewFromUtf8(isolate, "(function myFunc() {})").ToLocalChecked();
            v8::Local<v8::Value> func = v8::Script::Compile(context, funcCode).ToLocalChecked()->Run(context).ToLocalChecked();
            std::string funcResult = Framework::Scripting::Builtins::Console::FormatValue(isolate, func);
            STREQUALS(funcResult.c_str(), "[Function]");

            // Test native function (Math.max)
            v8::Local<v8::String> nativeCode = v8::String::NewFromUtf8(isolate, "Math.max").ToLocalChecked();
            v8::Local<v8::Value> nativeFn = v8::Script::Compile(context, nativeCode).ToLocalChecked()->Run(context).ToLocalChecked();
            std::string nativeResult = Framework::Scripting::Builtins::Console::FormatValue(isolate, nativeFn);
            STREQUALS(nativeResult.c_str(), "[Function]");
        }

        engine.Shutdown();
    });

    IT("Console::FormatValue formats primitive types correctly", {
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        {
            v8::Isolate *isolate = engine.GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = engine.GetContext();
            v8::Context::Scope contextScope(context);

            // Test string
            v8::Local<v8::Value> strVal = v8::String::NewFromUtf8(isolate, "hello").ToLocalChecked();
            STREQUALS(Framework::Scripting::Builtins::Console::FormatValue(isolate, strVal).c_str(), "hello");

            // Test integer
            v8::Local<v8::Value> intVal = v8::Number::New(isolate, 42);
            STREQUALS(Framework::Scripting::Builtins::Console::FormatValue(isolate, intVal).c_str(), "42");

            // Test boolean true
            v8::Local<v8::Value> trueVal = v8::Boolean::New(isolate, true);
            STREQUALS(Framework::Scripting::Builtins::Console::FormatValue(isolate, trueVal).c_str(), "true");

            // Test boolean false
            v8::Local<v8::Value> falseVal = v8::Boolean::New(isolate, false);
            STREQUALS(Framework::Scripting::Builtins::Console::FormatValue(isolate, falseVal).c_str(), "false");

            // Test null
            v8::Local<v8::Value> nullVal = v8::Null(isolate);
            STREQUALS(Framework::Scripting::Builtins::Console::FormatValue(isolate, nullVal).c_str(), "null");

            // Test undefined
            v8::Local<v8::Value> undefVal = v8::Undefined(isolate);
            STREQUALS(Framework::Scripting::Builtins::Console::FormatValue(isolate, undefVal).c_str(), "undefined");
        }

        engine.Shutdown();
    });

    IT("Console::FormatValue formats arrays correctly", {
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        {
            v8::Isolate *isolate = engine.GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = engine.GetContext();
            v8::Context::Scope contextScope(context);

            // Test empty array
            v8::Local<v8::String> emptyArrCode = v8::String::NewFromUtf8(isolate, "[]").ToLocalChecked();
            v8::Local<v8::Value> emptyArr = v8::Script::Compile(context, emptyArrCode).ToLocalChecked()->Run(context).ToLocalChecked();
            STREQUALS(Framework::Scripting::Builtins::Console::FormatValue(isolate, emptyArr).c_str(), "[Array(0)]");

            // Test array with 3 elements
            v8::Local<v8::String> arrCode = v8::String::NewFromUtf8(isolate, "[1, 2, 3]").ToLocalChecked();
            v8::Local<v8::Value> arr = v8::Script::Compile(context, arrCode).ToLocalChecked()->Run(context).ToLocalChecked();
            STREQUALS(Framework::Scripting::Builtins::Console::FormatValue(isolate, arr).c_str(), "[Array(3)]");
        }

        engine.Shutdown();
    });

    IT("Console::FormatValue formats objects as JSON", {
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        {
            v8::Isolate *isolate = engine.GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = engine.GetContext();
            v8::Context::Scope contextScope(context);

            // Test simple object
            v8::Local<v8::String> objCode = v8::String::NewFromUtf8(isolate, "({x: 1, y: 2})").ToLocalChecked();
            v8::Local<v8::Value> obj = v8::Script::Compile(context, objCode).ToLocalChecked()->Run(context).ToLocalChecked();
            std::string objResult = Framework::Scripting::Builtins::Console::FormatValue(isolate, obj);
            // JSON output should contain x and y
            EQUALS(objResult.contains("\"x\""), true);
            EQUALS(objResult.contains("\"y\""), true);
        }

        engine.Shutdown();
    });

    IT("Console::FormatValue handles circular references safely", {
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        {
            v8::Isolate *isolate = engine.GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = engine.GetContext();
            v8::Context::Scope contextScope(context);

            // Create circular reference
            v8::Local<v8::String> circularCode = v8::String::NewFromUtf8(isolate,
                "(function() { const obj = {}; obj.self = obj; return obj; })()").ToLocalChecked();
            v8::Local<v8::Value> circularObj = v8::Script::Compile(context, circularCode).ToLocalChecked()->Run(context).ToLocalChecked();

            // Should not crash, should return [Object] for circular
            std::string result = Framework::Scripting::Builtins::Console::FormatValue(isolate, circularObj);
            STREQUALS(result.c_str(), "[Object]");
        }

        engine.Shutdown();
    });

    IT("Console::FormatValue handles objects with function properties", {
        Framework::Scripting::NodeEngine engine({});
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        {
            v8::Isolate *isolate = engine.GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = engine.GetContext();
            v8::Context::Scope contextScope(context);

            // Object with function property - JSON.stringify returns {} for function values
            v8::Local<v8::String> objCode = v8::String::NewFromUtf8(isolate, "({fn: () => {}})").ToLocalChecked();
            v8::Local<v8::Value> obj = v8::Script::Compile(context, objCode).ToLocalChecked()->Run(context).ToLocalChecked();

            // Should not crash - JSON.stringify will omit the function
            std::string result = Framework::Scripting::Builtins::Console::FormatValue(isolate, obj);
            EQUALS(result.empty(), false);
        }

        engine.Shutdown();
    });

});
