/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "scripting/builtins/exports.h"
#include "scripting/builtins/messages.h"
#include "scripting/node_engine.h"
#include "scripting/resource/resource_manager.h"

#include <filesystem>
#include <cppfs/FileHandle.h>
#include <cppfs/fs.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <map>

// Helper class to manage test resource directories for manager tests
class TestManagerHelper {
  public:
    static std::string GetTestResourcePath() {
        return (std::filesystem::temp_directory_path() / "framework_rm_test_resources").string();
    }

    static void CreateTestResource(const std::string &name, const std::string &packageJson) {
        std::string basePath = GetTestResourcePath();
        std::string resourcePath = basePath + "/" + name;

        cppfs::FileHandle baseDir = cppfs::fs::open(basePath);
        if (!baseDir.exists()) {
            baseDir.createDirectory();
        }

        cppfs::FileHandle resourceDir = cppfs::fs::open(resourcePath);
        if (!resourceDir.exists()) {
            resourceDir.createDirectory();
        }

        std::string packagePath = resourcePath + "/package.json";
        std::ofstream packageFile(packagePath);
        packageFile << packageJson;
        packageFile.close();
    }

    static void CreateTestScript(const std::string &resourceName, const std::string &scriptName, const std::string &content) {
        std::string scriptPath = GetTestResourcePath() + "/" + resourceName + "/" + scriptName;

        size_t lastSlash = scriptName.rfind('/');
        if (lastSlash != std::string::npos) {
            std::string subdir = GetTestResourcePath() + "/" + resourceName + "/" + scriptName.substr(0, lastSlash);
            cppfs::FileHandle subdirHandle = cppfs::fs::open(subdir);
            if (!subdirHandle.exists()) {
                subdirHandle.createDirectory();
            }
        }

        std::ofstream scriptFile(scriptPath);
        scriptFile << content;
        scriptFile.close();
    }

    // What resources wrote through __record(key, value). Kept natively, so it outlives the resource that wrote it and
    // is shared between resources that no longer share globals.
    static std::map<std::string, int32_t> &Recorded() {
        static std::map<std::string, int32_t> recorded;
        return recorded;
    }

    static int32_t RecordedValue(const std::string &key) {
        const auto it = Recorded().find(key);
        return it != Recorded().end() ? it->second : -1;
    }

    static void InstallRecorder(v8::Isolate *isolate, v8::Local<v8::Context> context) {
        const auto record = [](const v8::FunctionCallbackInfo<v8::Value> &info) {
            v8::Local<v8::Context> ctx = info.GetIsolate()->GetCurrentContext();
            v8::String::Utf8Value key(info.GetIsolate(), info[0]);
            Recorded()[*key ? *key : ""] = info[1]->Int32Value(ctx).FromMaybe(-1);
        };
        const auto recorded = [](const v8::FunctionCallbackInfo<v8::Value> &info) {
            v8::String::Utf8Value key(info.GetIsolate(), info[0]);
            info.GetReturnValue().Set(RecordedValue(*key ? *key : ""));
        };
        context->Global()->Set(context, v8::String::NewFromUtf8Literal(isolate, "__record"), v8::Function::New(context, record).ToLocalChecked()).Check();
        context->Global()->Set(context, v8::String::NewFromUtf8Literal(isolate, "__recorded"), v8::Function::New(context, recorded).ToLocalChecked()).Check();
    }

    // Events, Exports, Messages and the recorder, in the engine's runtime and in every runtime it creates for a resource.
    // `extra` installs anything further a test needs in each runtime.
    static void RegisterEvents(Framework::Scripting::NodeEngine &engine, Framework::Scripting::ResourceManager &manager, std::function<void(v8::Isolate *, v8::Local<v8::Context>)> extra = {}) {
        Recorded().clear();
        const auto install = [&manager, extra](Framework::Scripting::Engine *target) {
            v8::Isolate *isolate = target->GetIsolate();
            v8::Locker locker(isolate);
            v8::Isolate::Scope isolateScope(isolate);
            v8::HandleScope handleScope(isolate);
            v8::Local<v8::Context> context = target->GetContext();
            v8::Context::Scope contextScope(context);
            manager.GetEvents().Register(isolate, context, context->Global(), &manager);
            Framework::Scripting::Builtins::Exports::Register(isolate, context, context->Global(), &manager);
            Framework::Scripting::Builtins::Messages::Register(isolate, context, context->Global(), &manager);
            InstallRecorder(isolate, context);
            if (extra) {
                extra(isolate, context);
            }
        };
        install(&engine);
        engine.SetRuntimeSetupCallback(install);
    }

    // Evaluates inside a running resource's own runtime.
    static int32_t EvalIntIn(Framework::Scripting::NodeEngine &engine, const char *resourceName, const char *source) {
        Framework::Scripting::NodeRuntime *runtime = engine.GetResourceRuntime(resourceName);
        if (runtime == nullptr) {
            return -2;
        }
        v8::Isolate *isolate = runtime->GetIsolate();
        v8::Locker locker(isolate);
        v8::Isolate::Scope isolateScope(isolate);
        return EvalInt(engine, source);
    }

    static int32_t EvalInt(Framework::Scripting::NodeEngine &engine, const char *source) {
        v8::Isolate *isolate = engine.GetIsolate();
        v8::Locker locker(isolate);
        v8::Isolate::Scope isolateScope(isolate);
        v8::HandleScope handleScope(isolate);
        v8::Local<v8::Context> context = engine.GetContext();
        v8::Context::Scope contextScope(context);
        v8::TryCatch tryCatch(isolate);
        v8::Local<v8::Script> script;
        if (!v8::Script::Compile(context, v8::String::NewFromUtf8(isolate, source).ToLocalChecked()).ToLocal(&script)) {
            return -1;
        }
        v8::Local<v8::Value> result;
        if (!script->Run(context).ToLocal(&result) || !result->IsNumber()) {
            return -1;
        }
        return result->Int32Value(context).FromMaybe(-1);
    }

    static void Cleanup() {
        cppfs::FileHandle testDir = cppfs::fs::open(GetTestResourcePath());
        if (testDir.exists()) {
            testDir.removeDirectoryRec();
        }
    }
};

MODULE(resource_manager, {
    // ==================== Basic Initialization ====================

    IT("can create and destroy resource manager", {
        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager *manager = new Framework::Scripting::ResourceManager(&engine, config);
        NEQUALS(manager, nullptr);

        delete manager;
        engine.Shutdown();
    });

    IT("GetConfig returns configuration", {
        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        config.isClient = true;
        config.cascadeStopDependents = false;
        config.resourceStartTimeoutMs = 1234;
        config.resourceStopTimeoutMs  = 5678;

        Framework::Scripting::ResourceManager manager(&engine, config);

        const auto &retrievedConfig = manager.GetConfig();
        STREQUALS(retrievedConfig.resourcesPath.c_str(), config.resourcesPath.c_str());
        EQUALS(retrievedConfig.isClient, true);
        EQUALS(retrievedConfig.cascadeStopDependents, false);
        EQUALS(retrievedConfig.resourceStartTimeoutMs, 1234);
        EQUALS(retrievedConfig.resourceStopTimeoutMs, 5678);

        engine.Shutdown();
    });

    IT("SetConfig updates configuration", {
        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = "/old/path";

        Framework::Scripting::ResourceManager manager(&engine, config);

        Framework::Scripting::ResourceManagerConfig newConfig;
        newConfig.resourcesPath = "/new/path";
        manager.SetConfig(newConfig);

        STREQUALS(manager.GetConfig().resourcesPath.c_str(), "/new/path");

        engine.Shutdown();
    });

    IT("Reset clears session state without replacing the manager", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("reset-me", R"({
            "name": "reset-me",
            "version": "1.0.0"
        })");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);

        EQUALS(manager.DiscoverResources(), 1u);
        manager.SetCurrentResourceContext("reset-me");
        EQUALS(engine.GetResourceManager(), &manager);

        manager.Reset();

        EQUALS(engine.GetResourceManager(), &manager);
        EQUALS(manager.GetResourceCount(), 0u);
        EQUALS(manager.GetRunningResourceCount(), 0u);
        STREQUALS(manager.GetCurrentResourceContext().c_str(), "");

        Framework::Scripting::ResourceManagerConfig newConfig;
        newConfig.resourcesPath = "/new/session/path";
        manager.SetConfig(newConfig);
        STREQUALS(manager.GetConfig().resourcesPath.c_str(), "/new/session/path");

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    // ==================== Resource Discovery ====================

    IT("discovers resources in directory", {
        TestManagerHelper::CreateTestResource("discover-1", R"({
            "name": "discover-1",
            "version": "1.0.0"
        })");
        TestManagerHelper::CreateTestResource("discover-2", R"({
            "name": "discover-2",
            "version": "2.0.0"
        })");

        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);
        size_t discovered = manager.DiscoverResources();

        EQUALS(discovered, 2u);
        EQUALS(manager.GetResourceCount(), 2u);
        EQUALS(manager.HasResource("discover-1"), true);
        EQUALS(manager.HasResource("discover-2"), true);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("DiscoverResource adds single resource", {
        TestManagerHelper::CreateTestResource("single-disc", R"({
            "name": "single-disc",
            "version": "1.0.0"
        })");

        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);

        bool result = manager.DiscoverResource(TestManagerHelper::GetTestResourcePath() + "/single-disc");
        EQUALS(result, true);
        EQUALS(manager.HasResource("single-disc"), true);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("returns 0 when resources directory is empty", {
        TestManagerHelper::Cleanup(); // Ensure empty

        cppfs::FileHandle testDir = cppfs::fs::open(TestManagerHelper::GetTestResourcePath());
        if (!testDir.exists()) {
            testDir.createDirectory();
        }

        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);
        size_t discovered = manager.DiscoverResources();

        EQUALS(discovered, 0u);
        EQUALS(manager.GetResourceCount(), 0u);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    // ==================== Resource Registry ====================

    IT("GetAllResourceNames returns discovered resources", {
        TestManagerHelper::CreateTestResource("reg-1", R"({
            "name": "reg-1",
            "version": "1.0.0"
        })");
        TestManagerHelper::CreateTestResource("reg-2", R"({
            "name": "reg-2",
            "version": "1.0.0"
        })");

        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);
        manager.DiscoverResources();

        auto names = manager.GetAllResourceNames();
        EQUALS(names.size(), 2u);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("GetResource returns resource by name", {
        TestManagerHelper::CreateTestResource("get-test", R"({
            "name": "get-test",
            "version": "3.0.0"
        })");

        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);
        manager.DiscoverResources();

        const Framework::Scripting::Resource *resource = manager.GetResource("get-test");
        NEQUALS(resource, nullptr);
        STREQUALS(resource->GetName().c_str(), "get-test");
        STREQUALS(resource->GetVersion().c_str(), "3.0.0");

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("GetResource returns nullptr for unknown resource", {
        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);

        const Framework::Scripting::Resource *resource = manager.GetResource("nonexistent");
        EQUALS(resource, nullptr);

        engine.Shutdown();
    });

    IT("HasResource checks for resource existence", {
        TestManagerHelper::CreateTestResource("has-test", R"({
            "name": "has-test",
            "version": "1.0.0"
        })");

        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);
        manager.DiscoverResources();

        EQUALS(manager.HasResource("has-test"), true);
        EQUALS(manager.HasResource("nonexistent"), false);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    // ==================== Resource State ====================

    IT("GetResourceState returns correct state", {
        TestManagerHelper::CreateTestResource("state-test", R"({
            "name": "state-test",
            "version": "1.0.0"
        })");

        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);
        manager.DiscoverResources();

        Framework::Scripting::ResourceState state = manager.GetResourceState("state-test");
        EQUALS(state, Framework::Scripting::ResourceState::Unloaded);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("IsResourceRunning returns false for unloaded resources", {
        TestManagerHelper::CreateTestResource("running-test", R"({
            "name": "running-test",
            "version": "1.0.0"
        })");

        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);
        manager.DiscoverResources();

        EQUALS(manager.IsResourceRunning("running-test"), false);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    // ==================== Dependencies ====================

    IT("GetDependencies returns resource dependencies", {
        TestManagerHelper::CreateTestResource("dep-core", R"({
            "name": "dep-core",
            "version": "1.0.0"
        })");
        TestManagerHelper::CreateTestResource("dep-child", R"({
            "name": "dep-child",
            "version": "1.0.0",
            "mafiahub": {
                "resourceDependencies": [{"name": "dep-core"}]
            }
        })");

        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);
        manager.DiscoverResources();

        auto deps = manager.GetDependencies("dep-child");
        EQUALS(deps.count("dep-core"), 1u);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("GetDependents returns resources that depend on given resource", {
        TestManagerHelper::CreateTestResource("parent-res", R"({
            "name": "parent-res",
            "version": "1.0.0"
        })");
        TestManagerHelper::CreateTestResource("child-res", R"({
            "name": "child-res",
            "version": "1.0.0",
            "mafiahub": {
                "resourceDependencies": [{"name": "parent-res"}]
            }
        })");

        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);
        manager.DiscoverResources();

        auto dependents = manager.GetDependents("parent-res");
        EQUALS(dependents.count("child-res"), 1u);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("StartAll skips a missing optional dependency", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("opt-user", R"({
            "name": "opt-user",
            "version": "1.0.0",
            "mafiahub": {
                "resourceDependencies": [{"name": "opt-absent", "optional": true}]
            }
        })");

        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);
        manager.DiscoverResources();

        auto result = manager.StartAll();
        EQUALS(static_cast<bool>(result), true);
        // StartAll reports Ok even when a resource fails to start, so assert on the resource itself.
        EQUALS(manager.IsResourceRunning("opt-user"), true);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("StartAll fails on a missing required dependency", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("req-user", R"({
            "name": "req-user",
            "version": "1.0.0",
            "mafiahub": {
                "resourceDependencies": [{"name": "req-absent"}]
            }
        })");

        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);
        manager.DiscoverResources();

        auto result = manager.StartAll();
        EQUALS(static_cast<bool>(result), false);
        STREQUALS(result.GetError().c_str(), "Resource 'req-user' depends on missing resource 'req-absent'");

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("optional dependency still orders the load when it is installed", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("opt-present", R"({
            "name": "opt-present",
            "version": "1.0.0"
        })");
        TestManagerHelper::CreateTestResource("opt-consumer", R"({
            "name": "opt-consumer",
            "version": "1.0.0",
            "mafiahub": {
                "resourceDependencies": [{"name": "opt-present", "optional": true}]
            }
        })");

        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);
        manager.DiscoverResources();

        auto order      = manager.GetLoadOrder();
        auto providerIt = std::find(order.begin(), order.end(), "opt-present");
        auto consumerIt = std::find(order.begin(), order.end(), "opt-consumer");
        EQUALS(providerIt != order.end(), true);
        EQUALS(consumerIt != order.end(), true);
        EQUALS(providerIt < consumerIt, true);

        static_cast<void>(manager.StartAll());
        EQUALS(manager.IsResourceRunning("opt-present"), true);
        EQUALS(manager.IsResourceRunning("opt-consumer"), true);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("orders by priority within a dependency tier", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("prio-a", R"({
            "name": "prio-a",
            "version": "1.0.0",
            "mafiahub": { "priority": 20 }
        })");
        TestManagerHelper::CreateTestResource("prio-b", R"({
            "name": "prio-b",
            "version": "1.0.0",
            "mafiahub": { "priority": -5 }
        })");
        TestManagerHelper::CreateTestResource("prio-c", R"({
            "name": "prio-c",
            "version": "1.0.0"
        })");
        TestManagerHelper::CreateTestResource("prio-d", R"({
            "name": "prio-d",
            "version": "1.0.0",
            "mafiahub": { "priority": -100, "resourceDependencies": ["prio-a"] }
        })");

        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);
        manager.DiscoverResources();

        // prio-d has the lowest priority but still waits for prio-a, its dependency.
        auto order = manager.GetLoadOrder();
        UEQUALS(order.size(), 4u);
        STREQUALS(order[0].c_str(), "prio-b");
        STREQUALS(order[1].c_str(), "prio-c");
        STREQUALS(order[2].c_str(), "prio-a");
        STREQUALS(order[3].c_str(), "prio-d");

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("a dependency declared both optional and required stays required", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("dup-user", R"({
            "name": "dup-user",
            "version": "1.0.0",
            "mafiahub": {
                "resourceDependencies": [
                    {"name": "dup-absent", "optional": true},
                    {"name": "dup-absent"}
                ]
            }
        })");

        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);
        manager.DiscoverResources();

        auto result = manager.StartAll();
        EQUALS(static_cast<bool>(result), false);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("an installed optional dependency that fails to start does not fail the dependent", {
        TestManagerHelper::Cleanup();
        // No server/main.js is written, so this one fails with "Script not found".
        TestManagerHelper::CreateTestResource("opt-broken", R"({
            "name": "opt-broken",
            "version": "1.0.0",
            "mafiahub": {
                "serverScripts": ["server/main.js"]
            }
        })");
        TestManagerHelper::CreateTestResource("opt-tolerant", R"({
            "name": "opt-tolerant",
            "version": "1.0.0",
            "mafiahub": {
                "resourceDependencies": [{"name": "opt-broken", "optional": true}]
            }
        })");

        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);
        manager.DiscoverResources();

        static_cast<void>(manager.StartAll());
        EQUALS(manager.IsResourceRunning("opt-broken"), false);
        EQUALS(manager.IsResourceRunning("opt-tolerant"), true);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("warnOnMissingDependency starts a resource whose required dependency is absent", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("warn-user", R"({
            "name": "warn-user",
            "version": "1.0.0",
            "mafiahub": {
                "resourceDependencies": [{"name": "warn-absent"}]
            }
        })");

        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath            = TestManagerHelper::GetTestResourcePath();
        config.warnOnMissingDependency  = true;

        Framework::Scripting::ResourceManager manager(&engine, config);
        manager.DiscoverResources();

        auto result = manager.StartAll();
        EQUALS(static_cast<bool>(result), true);
        // Validation only warns, so the start gate has to let the dependency through too.
        EQUALS(manager.IsResourceRunning("warn-user"), true);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("refuses to start a resource that depends on itself", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("selfdep", R"({
            "name": "selfdep",
            "version": "1.0.0",
            "mafiahub": {
                "resourceDependencies": [{"name": "selfdep"}]
            }
        })");

        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);
        manager.DiscoverResources();

        auto result = manager.StartResource("selfdep");
        EQUALS(static_cast<bool>(result), false);
        EQUALS(result.GetError().contains("cycle"), true);
        EQUALS(manager.IsResourceRunning("selfdep"), false);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("refuses to start a resource on a two-resource dependency cycle", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("cycle-a", R"({
            "name": "cycle-a",
            "version": "1.0.0",
            "mafiahub": {
                "resourceDependencies": [{"name": "cycle-b"}]
            }
        })");
        TestManagerHelper::CreateTestResource("cycle-b", R"({
            "name": "cycle-b",
            "version": "1.0.0",
            "mafiahub": {
                "resourceDependencies": [{"name": "cycle-a"}]
            }
        })");

        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);
        manager.DiscoverResources();

        auto result = manager.StartResource("cycle-a");
        EQUALS(static_cast<bool>(result), false);
        EQUALS(result.GetError().contains("cycle"), true);
        EQUALS(manager.IsResourceRunning("cycle-a"), false);
        EQUALS(manager.IsResourceRunning("cycle-b"), false);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("still starts a healthy resource while an unrelated cycle exists", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("cycle-a", R"({
            "name": "cycle-a",
            "version": "1.0.0",
            "mafiahub": {
                "resourceDependencies": [{"name": "cycle-b"}]
            }
        })");
        TestManagerHelper::CreateTestResource("cycle-b", R"({
            "name": "cycle-b",
            "version": "1.0.0",
            "mafiahub": {
                "resourceDependencies": [{"name": "cycle-a"}]
            }
        })");
        TestManagerHelper::CreateTestResource("healthy", R"({
            "name": "healthy",
            "version": "1.0.0"
        })");

        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);
        manager.DiscoverResources();

        auto result = manager.StartResource("healthy");
        EQUALS(static_cast<bool>(result), true);
        EQUALS(manager.IsResourceRunning("healthy"), true);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("starts again after a refused cycle", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("cycle-a", R"({
            "name": "cycle-a",
            "version": "1.0.0",
            "mafiahub": {
                "resourceDependencies": [{"name": "cycle-b"}]
            }
        })");
        TestManagerHelper::CreateTestResource("cycle-b", R"({
            "name": "cycle-b",
            "version": "1.0.0",
            "mafiahub": {
                "resourceDependencies": [{"name": "cycle-a"}]
            }
        })");

        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);
        manager.DiscoverResources();

        auto first = manager.StartResource("cycle-a");
        EQUALS(static_cast<bool>(first), false);

        // The chain must have been unwound, or this would report something other than a cycle.
        auto second = manager.StartResource("cycle-a");
        EQUALS(static_cast<bool>(second), false);
        EQUALS(second.GetError().contains("cycle"), true);
        EQUALS(manager.IsResourceRunning("cycle-a"), false);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("a mistyped optional flag keeps the resource and treats the dependency as required", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("badflag-user", R"({
            "name": "badflag-user",
            "version": "1.0.0",
            "mafiahub": {
                "resourceDependencies": [{"name": "badflag-absent", "optional": "true"}]
            }
        })");

        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);
        manager.DiscoverResources();

        // The manifest still parses, so the resource is discovered rather than dropped.
        EQUALS(manager.HasResource("badflag-user"), true);

        auto result = manager.StartAll();
        EQUALS(static_cast<bool>(result), false);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    // ==================== Statistics ====================

    IT("GetRunningResourceCount returns zero when no resources running", {
        TestManagerHelper::CreateTestResource("stats-test", R"({
            "name": "stats-test",
            "version": "1.0.0"
        })");

        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);
        manager.DiscoverResources();

        EQUALS(manager.GetRunningResourceCount(), 0u);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("rejects entry points that escape resource directory", {
        TestManagerHelper::CreateTestResource("escape-test", R"({
            "name": "escape-test",
            "version": "1.0.0",
            "mafiahub": {
                "server": "../outside.js"
            }
        })");

        // Create the target outside the resource directory to simulate traversal.
        std::ofstream outsideFile(TestManagerHelper::GetTestResourcePath() + "/outside.js");
        outsideFile << "// outside";
        outsideFile.close();

        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);
        manager.DiscoverResources();

        auto startResult = manager.StartResource("escape-test");
        EQUALS((bool)startResult, false);
        EQUALS(startResult.GetError().contains("escapes resource directory"), true);
        EQUALS(manager.IsResourceRunning("escape-test"), false);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    // ==================== Callbacks ====================
});

MODULE(resource_lifecycle, {
    IT("loads code afresh on every start, ESM and CommonJS alike", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("esm-restart", R"({
            "name": "esm-restart", "version": "1.0.0", "mafiahub": { "server": "main.cjs" }
        })");
        TestManagerHelper::CreateTestResource("esm-restart-other", R"({
            "name": "esm-restart-other", "version": "1.0.0", "mafiahub": { "server": "main.cjs" }
        })");
        TestManagerHelper::CreateTestScript("esm-restart-other", "main.cjs", R"(
            Events.on('resourceStart', async (name) => {
                if (name !== 'esm-restart-other') return;
                globalThis.__esmOther = await import('./value.mjs');
            });
        )");
        TestManagerHelper::CreateTestScript("esm-restart-other", "value.mjs", "export const value = 100;");
        TestManagerHelper::CreateTestScript("esm-restart", "main.cjs", R"(
            Events.on('resourceStart', async (name) => {
                if (name !== 'esm-restart') return;
                const module = await import('./entry.mjs?mode=test#fragment');
                globalThis.__esmValue = module.value;
                globalThis.__esmSame = module === await import('./entry.mjs?mode=test#fragment') ? 1 : 0;
                // Another resource's file is loaded again here: modules are not shared between runtimes.
                globalThis.__esmOtherValue = (await import('../esm-restart-other/value.mjs')).value;
                const legacy = require('./legacy.cjs');
                globalThis.__esmLegacyValue = legacy.value;
                globalThis.__esmLegacySame = legacy === (await import('./legacy.cjs')).default ? 1 : 0;
            });
        )");
        const auto writeModules = [](int version) {
            TestManagerHelper::CreateTestScript("esm-restart", "nested #/value.mjs", "export const value = " + std::to_string(version) + ";");
            TestManagerHelper::CreateTestScript("esm-restart", "legacy.cjs", "exports.value = " + std::to_string(version) + ";");
            TestManagerHelper::CreateTestScript("esm-restart", "entry.mjs",
                "import { value as nested } from './nested%20%23/value.mjs';"
                "await Promise.resolve();"
                "globalThis.__esmLoads = (globalThis.__esmLoads || 0) + 1;"
                "export const value = nested + "
                    + std::to_string(version * 10) + ";");
        };
        writeModules(1);

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath          = TestManagerHelper::GetTestResourcePath();
        config.resourceStartTimeoutMs = 2000;
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 2u);
        EQUALS((bool)manager.StartResource("esm-restart-other"), true);
        EQUALS((bool)manager.StartResource("esm-restart"), true);
        EQUALS(TestManagerHelper::EvalIntIn(engine, "esm-restart", "globalThis.__esmValue"), 11);
        EQUALS(TestManagerHelper::EvalIntIn(engine, "esm-restart", "globalThis.__esmLoads"), 1);
        EQUALS(TestManagerHelper::EvalIntIn(engine, "esm-restart", "globalThis.__esmSame"), 1);
        EQUALS(TestManagerHelper::EvalIntIn(engine, "esm-restart", "globalThis.__esmOtherValue"), 100);
        EQUALS(TestManagerHelper::EvalIntIn(engine, "esm-restart", "globalThis.__esmLegacyValue"), 1);
        EQUALS(TestManagerHelper::EvalIntIn(engine, "esm-restart", "globalThis.__esmLegacySame"), 1);

        // A new start is a new runtime: everything is read from disk again, and nothing carries over.
        EQUALS((bool)manager.StopResource("esm-restart"), true);
        writeModules(2);
        TestManagerHelper::CreateTestScript("esm-restart-other", "value.mjs", "export const value = 999;");
        EQUALS((bool)manager.StartResource("esm-restart"), true);
        EQUALS(TestManagerHelper::EvalIntIn(engine, "esm-restart", "globalThis.__esmValue"), 22);
        EQUALS(TestManagerHelper::EvalIntIn(engine, "esm-restart", "globalThis.__esmLoads"), 1);
        EQUALS(TestManagerHelper::EvalIntIn(engine, "esm-restart", "globalThis.__esmSame"), 1);
        EQUALS(TestManagerHelper::EvalIntIn(engine, "esm-restart", "globalThis.__esmOtherValue"), 999);
        EQUALS(TestManagerHelper::EvalIntIn(engine, "esm-restart", "globalThis.__esmLegacyValue"), 2);
        EQUALS(TestManagerHelper::EvalIntIn(engine, "esm-restart", "globalThis.__esmLegacySame"), 1);

        // The resource that kept running kept what it loaded.
        EQUALS(TestManagerHelper::EvalIntIn(engine, "esm-restart-other", "globalThis.__esmOther.value"), 100);

        writeModules(3);
        EQUALS((bool)manager.RestartResource("esm-restart"), true);
        EQUALS(TestManagerHelper::EvalIntIn(engine, "esm-restart", "globalThis.__esmValue"), 33);
        EQUALS(TestManagerHelper::EvalIntIn(engine, "esm-restart", "globalThis.__esmLoads"), 1);
        EQUALS(TestManagerHelper::EvalIntIn(engine, "esm-restart", "globalThis.__esmSame"), 1);
        EQUALS(manager.IsResourceRunning("esm-restart-other"), true);
        EQUALS(TestManagerHelper::EvalIntIn(engine, "esm-restart", "globalThis.__esmLegacyValue"), 3);
        EQUALS(TestManagerHelper::EvalIntIn(engine, "esm-restart", "globalThis.__esmLegacySame"), 1);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("fails a restart and a refresh of a resource whose code no longer starts", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("breaks", R"({"name":"breaks","version":"1.0.0","mafiahub":{"server":"main.js"}})");
        TestManagerHelper::CreateTestScript("breaks", "main.js", "");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 1u);
        EQUALS((bool)manager.StartResource("breaks"), true);

        TestManagerHelper::CreateTestScript("breaks", "main.js", "throw new Error('broken');");
        EQUALS((bool)manager.RestartResource("breaks"), false);
        EQUALS(manager.IsResourceRunning("breaks"), false);

        TestManagerHelper::CreateTestScript("breaks", "main.js", "");
        EQUALS((bool)manager.StartResource("breaks"), true);
        TestManagerHelper::CreateTestScript("breaks", "main.js", "throw new Error('broken');");
        EQUALS((bool)manager.RefreshResource("breaks"), false);
        EQUALS(manager.IsResourceRunning("breaks"), false);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("awaits async resourceStart before starting dependents", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("async-dependency", R"({
            "name": "async-dependency",
            "version": "1.0.0",
            "mafiahub": { "server": "main.js" }
        })");
        TestManagerHelper::CreateTestScript("async-dependency", "main.js", R"(
            __record("dependencyReady", 0);
            Events.on("resourceStart", async (name) => {
                if (name !== "async-dependency") return;
                await new Promise((resolve) => setTimeout(resolve, 15));
                __record("dependencyReady", 1);
            });
        )");
        TestManagerHelper::CreateTestResource("async-dependent", R"({
            "name": "async-dependent",
            "version": "1.0.0",
            "mafiahub": {
                "server": "main.js",
                "resourceDependencies": [{"name": "async-dependency"}]
            }
        })");
        TestManagerHelper::CreateTestScript("async-dependent", "main.js", R"(
            __record("dependentSawReady", __recorded("dependencyReady") === 1 ? 1 : 0);
        )");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath          = TestManagerHelper::GetTestResourcePath();
        config.resourceStartTimeoutMs = 250;
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 2u);

        const auto result = manager.StartResource("async-dependent");
        EQUALS((bool)result, true);
        EQUALS(manager.IsResourceRunning("async-dependency"), true);
        EQUALS(manager.IsResourceRunning("async-dependent"), true);
        EQUALS(TestManagerHelper::RecordedValue("dependencyReady"), 1);
        EQUALS(TestManagerHelper::RecordedValue("dependentSawReady"), 1);

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("awaits async resourceStop before removing handlers and timers", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("async-stop", R"({
            "name": "async-stop",
            "version": "1.0.0",
            "mafiahub": { "server": "main.js" }
        })");
        TestManagerHelper::CreateTestScript("async-stop", "main.js", R"(
            __record("stopFinished", 0);
            __record("stopSawOwnedListener", 0);
            Events.on("owned-listener", () => {});
            Events.on("resourceStop", async (name) => {
                if (name !== "async-stop") return;
                await new Promise((resolve) => setTimeout(resolve, 15));
                __record("stopSawOwnedListener", Events.listenerCount("owned-listener"));
                __record("stopFinished", 1);
            });
        )");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath         = TestManagerHelper::GetTestResourcePath();
        config.resourceStopTimeoutMs = 250;
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 1u);
        EQUALS((bool)manager.StartResource("async-stop"), true);

        const auto result = manager.StopResource("async-stop");
        EQUALS((bool)result, true);
        EQUALS(manager.GetResourceState("async-stop"), Framework::Scripting::ResourceState::Stopped);
        EQUALS(TestManagerHelper::RecordedValue("stopFinished"), 1);
        EQUALS(TestManagerHelper::RecordedValue("stopSawOwnedListener"), 1);
        EQUALS(manager.GetEvents().GetListenerCount("owned-listener"), static_cast<size_t>(0));

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("fails and cleans a resource whose async start rejects", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("reject-start", R"({
            "name": "reject-start",
            "version": "1.0.0",
            "mafiahub": { "server": "main.js" }
        })");
        TestManagerHelper::CreateTestScript("reject-start", "main.js", R"(
            Events.on("leaked-start-listener", () => {});
            Events.on("resourceStart", async (name) => {
                if (name !== "reject-start") return;
                await Promise.resolve();
                throw new Error("migration failed");
            });
        )");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath          = TestManagerHelper::GetTestResourcePath();
        config.resourceStartTimeoutMs = 250;
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 1u);

        const auto result = manager.StartResource("reject-start");
        EQUALS((bool)result, false);
        EQUALS(result.GetError().contains("migration failed"), true);
        EQUALS(manager.GetResourceState("reject-start"), Framework::Scripting::ResourceState::Error);
        EQUALS(manager.GetEvents().GetListenerCount("leaked-start-listener"), static_cast<size_t>(0));

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("bounds async start and cleans a timed-out partial resource", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("timeout-start", R"({
            "name": "timeout-start",
            "version": "1.0.0",
            "mafiahub": { "server": "main.js" }
        })");
        TestManagerHelper::CreateTestScript("timeout-start", "main.js", R"(
            Events.on("leaked-timeout-listener", () => {});
            Events.on("resourceStart", (name) =>
                name === "timeout-start" ? new Promise(() => {}) : undefined);
        )");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath          = TestManagerHelper::GetTestResourcePath();
        config.resourceStartTimeoutMs = 10;
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);
        EQUALS(manager.DiscoverResources(), 1u);

        const auto result = manager.StartResource("timeout-start");
        EQUALS((bool)result, false);
        EQUALS(result.GetError().contains("timed out"), true);
        EQUALS(manager.GetResourceState("timeout-start"), Framework::Scripting::ResourceState::Error);
        EQUALS(manager.GetEvents().GetListenerCount("leaked-timeout-listener"), static_cast<size_t>(0));

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("forces stop cleanup after async rejection or timeout", {
        const auto runCase = [](const std::string &name, const std::string &stopBody) {
            TestManagerHelper::Cleanup();
            TestManagerHelper::CreateTestResource(name, "{\"name\":\"" + name + "\",\"version\":\"1.0.0\",\"mafiahub\":{\"server\":\"main.js\"}}");
            TestManagerHelper::CreateTestScript(name, "main.js",
                "Events.on('force-cleanup-listener', () => {});"
                "Events.on('resourceStop', (name) => name === '"
                    + name + "' ? (" + stopBody + ") : undefined);");

            Framework::Scripting::NodeEngine engine;
            bool ok = engine.Init() == Framework::Scripting::ScriptingError::SCRIPTING_NONE;
            Framework::Scripting::ResourceManagerConfig config;
            config.resourcesPath         = TestManagerHelper::GetTestResourcePath();
            config.resourceStopTimeoutMs = 10;
            Framework::Scripting::ResourceManager manager(&engine, config);
            TestManagerHelper::RegisterEvents(engine, manager);
            ok = ok && manager.DiscoverResources() == 1u;
            ok = ok && static_cast<bool>(manager.StartResource(name));
            ok = ok && static_cast<bool>(manager.StopResource(name));
            ok = ok && manager.GetResourceState(name) == Framework::Scripting::ResourceState::Stopped;
            ok = ok && manager.GetEvents().GetListenerCount("force-cleanup-listener") == 0u;
            engine.Shutdown();
            TestManagerHelper::Cleanup();
            return ok;
        };

        EQUALS(runCase("reject-stop", "Promise.reject(new Error('final save failed'))"), true);
        EQUALS(runCase("timeout-stop", "new Promise(() => {})"), true);
    });
});

MODULE(resource_manager_callbacks, {
    IT("fires OnResourceStarted callback", {
        TestManagerHelper::CreateTestResource("callback-start", R"({
            "name": "callback-start",
            "version": "1.0.0",
            "mafiahub": {
                "server": "main.js"
            }
        })");
        TestManagerHelper::CreateTestScript("callback-start", "main.js", "// empty script");

        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);

        std::string startedResource;
        manager.AddOnResourceStarted([&startedResource](const std::string &name) {
            startedResource = name;
        });

        manager.DiscoverResources();
        static_cast<void>(manager.StartResource("callback-start"));

        STREQUALS(startedResource.c_str(), "callback-start");

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("fires OnResourceStopped callback", {
        TestManagerHelper::CreateTestResource("callback-stop", R"({
            "name": "callback-stop",
            "version": "1.0.0",
            "mafiahub": {
                "server": "main.js"
            }
        })");
        TestManagerHelper::CreateTestScript("callback-stop", "main.js", "// empty script");

        Framework::Scripting::NodeEngine engine;

        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);

        std::string stoppedResource;
        manager.AddOnResourceStopped([&stoppedResource](const std::string &name) {
            stoppedResource = name;
        });

        manager.DiscoverResources();
        static_cast<void>(manager.StartResource("callback-stop"));
        static_cast<void>(manager.StopResource("callback-stop"));

        STREQUALS(stoppedResource.c_str(), "callback-stop");

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("fires OnResourceStopped when the entry script throws", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("stop-on-throw", R"({"name":"stop-on-throw","version":"1.0.0","mafiahub":{"server":"main.js"}})");
        TestManagerHelper::CreateTestScript("stop-on-throw", "main.js", "throw new Error('boom');");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);

        std::vector<std::string> stopped;
        manager.AddOnResourceStopped([&stopped](const std::string &name) {
            stopped.push_back(name);
        });
        EQUALS(manager.DiscoverResources(), 1u);

        const auto result = manager.StartResource("stop-on-throw");
        EQUALS(static_cast<bool>(result), false);
        EQUALS(stopped.size(), 1u);
        STREQUALS(stopped[0].c_str(), "stop-on-throw");

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("fires OnResourceStopped when resourceStart rejects", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("stop-on-reject", R"({"name":"stop-on-reject","version":"1.0.0","mafiahub":{"server":"main.js"}})");
        TestManagerHelper::CreateTestScript("stop-on-reject", "main.js", R"(
            Events.on("resourceStart", async (name) => {
                if (name !== "stop-on-reject") return;
                await Promise.resolve();
                throw new Error("migration failed");
            });
        )");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath          = TestManagerHelper::GetTestResourcePath();
        config.resourceStartTimeoutMs = 250;
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);

        std::vector<std::string> stopped;
        manager.AddOnResourceStopped([&stopped](const std::string &name) {
            stopped.push_back(name);
        });
        EQUALS(manager.DiscoverResources(), 1u);

        const auto result = manager.StartResource("stop-on-reject");
        EQUALS(static_cast<bool>(result), false);
        EQUALS(stopped.size(), 1u);
        STREQUALS(stopped[0].c_str(), "stop-on-reject");

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("fires OnResourceStopped once when a running resource errors", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("stop-on-error", R"({"name":"stop-on-error","version":"1.0.0","mafiahub":{"server":"main.js"}})");
        TestManagerHelper::CreateTestScript("stop-on-error", "main.js", "// empty script");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);

        std::vector<std::string> stopped;
        manager.AddOnResourceStopped([&stopped](const std::string &name) {
            stopped.push_back(name);
        });
        EQUALS(manager.DiscoverResources(), 1u);
        EQUALS(static_cast<bool>(manager.StartResource("stop-on-error")), true);
        EQUALS(stopped.empty(), true);

        manager.HandleResourceRuntimeError("stop-on-error", "boom");
        EQUALS(stopped.size(), 1u);

        // A second error queued behind the first finds the resource already retired.
        manager.HandleResourceRuntimeError("stop-on-error", "boom again");
        EQUALS(stopped.size(), 1u);

        // No longer running, so there is nothing further to notify.
        static_cast<void>(manager.StopResource("stop-on-error"));
        EQUALS(stopped.size(), 1u);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("does not fire OnResourceStopped for errorBehavior continue", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("keep-on-error", R"({"name":"keep-on-error","version":"1.0.0","mafiahub":{"server":"main.js","errorBehavior":"continue"}})");
        TestManagerHelper::CreateTestScript("keep-on-error", "main.js", "// empty script");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);

        std::vector<std::string> stopped;
        manager.AddOnResourceStopped([&stopped](const std::string &name) {
            stopped.push_back(name);
        });
        EQUALS(manager.DiscoverResources(), 1u);
        EQUALS(static_cast<bool>(manager.StartResource("keep-on-error")), true);

        auto *runtime = engine.GetResourceRuntime("keep-on-error");
        manager.HandleResourceRuntimeError("keep-on-error", "continue policy");
        EQUALS(stopped.empty(), true);
        EQUALS(engine.GetResourceRuntime("keep-on-error") == runtime, true);
        EQUALS(manager.IsResourceRunning("keep-on-error"), true);

        // Still running, so stop it while `stopped` is alive: the manager's destructor would stop it after.
        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("only logs an error that arrives after its resource stopped, whatever its errorBehavior", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("late-continue", R"({"name":"late-continue","version":"1.0.0","mafiahub":{"server":"main.js","errorBehavior":"continue"}})");
        TestManagerHelper::CreateTestScript("late-continue", "main.js", "// empty script");
        TestManagerHelper::CreateTestResource("late-stop", R"({"name":"late-stop","version":"1.0.0","mafiahub":{"server":"main.js"}})");
        TestManagerHelper::CreateTestScript("late-stop", "main.js", "// empty script");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);

        std::vector<std::string> reported;
        manager.AddOnResourceError([&reported](const std::string &name, const std::string &) {
            reported.push_back(name);
        });
        EQUALS(manager.DiscoverResources(), 2u);
        for (const char *name : {"late-continue", "late-stop"}) {
            EQUALS(static_cast<bool>(manager.StartResource(name)), true);
            EQUALS(static_cast<bool>(manager.StopResource(name)), true);
            // Queued before the stop, drained after it.
            manager.HandleResourceRuntimeError(name, "late error");
            EQUALS(manager.GetResourceState(name) == Framework::Scripting::ResourceState::Stopped, true);
        }
        EQUALS(reported.empty(), true);

        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    IT("notifies once for a restart error and then reports the start", {
        TestManagerHelper::Cleanup();
        TestManagerHelper::CreateTestResource("stop-then-restart", R"({"name":"stop-then-restart","version":"1.0.0","mafiahub":{"server":"main.js","errorBehavior":"restart"}})");
        TestManagerHelper::CreateTestScript("stop-then-restart", "main.js", "// empty script");

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);
        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = TestManagerHelper::GetTestResourcePath();
        Framework::Scripting::ResourceManager manager(&engine, config);
        TestManagerHelper::RegisterEvents(engine, manager);

        std::vector<std::string> events;
        manager.AddOnResourceStopped([&events](const std::string &) {
            events.emplace_back("stopped");
        });
        manager.AddOnResourceStarted([&events](const std::string &) {
            events.emplace_back("started");
        });
        EQUALS(manager.DiscoverResources(), 1u);
        EQUALS(static_cast<bool>(manager.StartResource("stop-then-restart")), true);
        events.clear();

        manager.HandleResourceRuntimeError("stop-then-restart", "restart fixture");
        EQUALS(events.size(), 1u);

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!manager.IsResourceRunning("stop-then-restart") && std::chrono::steady_clock::now() < deadline) {
            manager.ProcessScheduledRestarts();
            engine.Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EQUALS(manager.IsResourceRunning("stop-then-restart"), true);
        EQUALS(events.size(), 2u);
        STREQUALS(events[0].c_str(), "stopped");
        STREQUALS(events[1].c_str(), "started");

        static_cast<void>(manager.StopAll());
        engine.Shutdown();
        TestManagerHelper::Cleanup();
    });

    // ==================== Current Resource Context ====================

    IT("SetCurrentResourceContext and GetCurrentResourceContext work correctly", {
        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;

        config.resourcesPath = TestManagerHelper::GetTestResourcePath();

        Framework::Scripting::ResourceManager manager(&engine, config);

        STREQUALS(manager.GetCurrentResourceContext().c_str(), "");

        manager.SetCurrentResourceContext("test-resource");
        STREQUALS(manager.GetCurrentResourceContext().c_str(), "test-resource");

        manager.SetCurrentResourceContext("");
        STREQUALS(manager.GetCurrentResourceContext().c_str(), "");

        engine.Shutdown();
    });

    // ==================== Cleanup ====================

    IT("final cleanup", {
        TestManagerHelper::Cleanup();
    });
})
