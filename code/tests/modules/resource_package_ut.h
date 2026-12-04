/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "gui/resources/directory_provider.h"
#include "integrations/client/resource_packages.h"
#include "scripting/node_engine.h"
#include "scripting/v8_engine.h"
#include "scripting/resource/resource_manager.h"
#include "scripting/resource/resource_packager.h"
#include "utils/crypto.h"
#include "utils/package/package.h"
#include "utils/vfs.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>
#include <string>

#ifdef _WIN32
#include "utils/safe_win32.h"

#include <psapi.h>
#else
#include <unistd.h>
#endif

namespace ResourcePackageTest {
    // What the process holds: the memory Windows has committed to it, or what Linux keeps resident.
    // Empty where neither can be read.
    inline std::optional<uint64_t> ProcessMemory() {
#ifdef _WIN32
        PROCESS_MEMORY_COUNTERS_EX counters {};
        if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&counters), sizeof(counters))) {
            return std::nullopt;
        }
        return counters.PrivateUsage;
#elif defined(__linux__)
        std::ifstream statm("/proc/self/statm");
        uint64_t pages = 0, resident = 0;
        if (!(statm >> pages >> resident)) {
            return std::nullopt;
        }
        return resident * static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
#else
        return std::nullopt;
#endif
    }
} // namespace ResourcePackageTest

MODULE(resource_package, {
    // Process singleton; Init is idempotent.
    Framework::Utils::Vfs::Get().Init(nullptr);

    const auto writeFile = [](const std::filesystem::path &path, const char *text) {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file << text;
    };

    IT("generates distinct keys and round-trips hex", {
        bool ok = false;
        const auto a = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);
        const auto b = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);
        EQUALS(a == b, false);

        const auto hex = Framework::Utils::Crypto::ToHex(a.data(), a.size());
        UEQUALS(hex.size(), Framework::Utils::Crypto::kKeySize * 2);

        Framework::Utils::Crypto::Key decoded {};
        EQUALS(Framework::Utils::Crypto::FromHex(hex, decoded.data(), decoded.size()), true);
        EQUALS(decoded == a, true);

        // Wrong length must be refused rather than silently truncated.
        EQUALS(Framework::Utils::Crypto::FromHex("abcd", decoded.data(), decoded.size()), false);
        EQUALS(Framework::Utils::Crypto::FromHex(std::string(Framework::Utils::Crypto::kKeySize * 2, 'z'), decoded.data(), decoded.size()), false);
    });

    IT("AES-GCM round-trips and rejects a tampered tag", {
        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        const auto nonce = Framework::Utils::Crypto::GenerateNonce(&ok);
        EQUALS(ok, true);

        const std::string plain = "console.log('secret');";
        const std::string aad = "header";
        std::string cipher;
        Framework::Utils::Crypto::Tag tag {};
        EQUALS(Framework::Utils::Crypto::Encrypt(key, nonce, aad.data(), aad.size(), plain, cipher, tag), true);
        EQUALS(cipher == plain, false);

        std::string decrypted;
        EQUALS(Framework::Utils::Crypto::Decrypt(key, nonce, aad.data(), aad.size(), cipher, tag, decrypted), true);
        STREQUALS(decrypted.c_str(), plain.c_str());

        // A flipped tag byte must fail authentication.
        Framework::Utils::Crypto::Tag badTag = tag;
        badTag[0] ^= 0xFF;
        EQUALS(Framework::Utils::Crypto::Decrypt(key, nonce, aad.data(), aad.size(), cipher, badTag, decrypted), false);

        // So must different AAD, which is how a rewritten container header is caught.
        const std::string otherAad = "heager";
        EQUALS(Framework::Utils::Crypto::Decrypt(key, nonce, otherAad.data(), otherAad.size(), cipher, tag, decrypted), false);
    });

    IT("packages round-trip through write and open", {
        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);

        Framework::Utils::Package::Writer writer;
        EQUALS(writer.Add("package.json", "{\"name\":\"demo\"}"), true);
        EQUALS(writer.Add("dist/client.js", "globalThis.x = 1;"), true);
        EQUALS(writer.Add("ui/index.html", "<h1>hi</h1>"), true);
        UEQUALS(writer.GetEntryCount(), 3u);

        std::string blob;
        EQUALS(writer.Build(&key, blob), true);
        EQUALS(Framework::Utils::Package::IsEncrypted(blob), true);

        // The plaintext must not be recoverable by scanning the container.
        EQUALS(!blob.contains("globalThis.x"), true);
        EQUALS(!blob.contains("<h1>hi</h1>"), true);

        std::string zip, error;
        EQUALS(Framework::Utils::Package::Open(blob, &key, zip, error), true);
        // Decrypting yields a real ZIP for PhysicsFS to parse.
        EQUALS(zip.size() > 4, true);
        EQUALS(zip.compare(0, 2, "PK") == 0, true);
    });

    IT("builds byte-identical containers for identical input", {
        // Guards both the fixed ZIP timestamp and the derived nonce. Testing only the unencrypted
        // path missed a random nonce that gave identical content a new hash on every server
        // restart, re-downloading every resource to every client.
        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);

        const auto build = [](const Framework::Utils::Crypto::Key *k, const char *body, std::string &out) {
            Framework::Utils::Package::Writer writer;
            writer.Add("dist/client.js", body);
            writer.Add("package.json", "{}");
            return writer.Build(k, out);
        };

        std::string plainFirst, plainSecond;
        EQUALS(build(nullptr, "let a = 1;", plainFirst), true);
        EQUALS(build(nullptr, "let a = 1;", plainSecond), true);
        STREQUALS(Framework::Utils::Crypto::Sha256Hex(plainFirst).c_str(), Framework::Utils::Crypto::Sha256Hex(plainSecond).c_str());

        // The encrypted path must be stable too.
        std::string encFirst, encSecond;
        EQUALS(build(&key, "let a = 1;", encFirst), true);
        EQUALS(build(&key, "let a = 1;", encSecond), true);
        STREQUALS(Framework::Utils::Crypto::Sha256Hex(encFirst).c_str(), Framework::Utils::Crypto::Sha256Hex(encSecond).c_str());

        // Changed content must still change the container, and a different key must too.
        std::string changed;
        EQUALS(build(&key, "let a = 2;", changed), true);
        EQUALS(Framework::Utils::Crypto::Sha256Hex(changed) == Framework::Utils::Crypto::Sha256Hex(encFirst), false);

        const auto otherKey = Framework::Utils::Crypto::GenerateKey(&ok);
        std::string otherKeyBlob;
        EQUALS(build(&otherKey, "let a = 1;", otherKeyBlob), true);
        EQUALS(Framework::Utils::Crypto::Sha256Hex(otherKeyBlob) == Framework::Utils::Crypto::Sha256Hex(encFirst), false);

        // Distinct payloads must not share a derived nonce.
        const auto n1 = Framework::Utils::Crypto::DeriveNonce(key, "payload one");
        const auto n2 = Framework::Utils::Crypto::DeriveNonce(key, "payload two");
        const auto n1again = Framework::Utils::Crypto::DeriveNonce(key, "payload one");
        EQUALS(n1 == n2, false);
        EQUALS(n1 == n1again, true);
        EQUALS(Framework::Utils::Crypto::DeriveNonce(otherKey, "payload one") == n1, false);
    });

    IT("frees the ZIP buffer of every build", {
        // A server rebuilds every client package whenever a resource starts, so a buffer kept per
        // build grew it by the size of all its client packages on every restart, for good.
        if (!ResourcePackageTest::ProcessMemory()) {
            SKIP();
        }

        // Incompressible, so the ZIP is as large as the entry and every build allocates megabytes.
        std::string data(2 * 1024 * 1024, '\0');
        uint32_t state = 0x9E3779B9u;
        for (auto &byte : data) {
            state ^= state << 13;
            state ^= state >> 17;
            state ^= state << 5;
            byte = static_cast<char>(state);
        }
        Framework::Utils::Package::Writer writer;
        const bool added = writer.Add("data.bin", std::move(data));
        EQUALS(added, true);

        // The heap keeps some of what the first builds free for the next ones, and stops growing
        // after about five: measure from after that.
        std::string blob;
        bool built = true;
        for (int i = 0; i < 8; ++i) {
            built = writer.Build(nullptr, blob) && built;
        }
        const auto before = static_cast<int64_t>(*ResourcePackageTest::ProcessMemory());
        for (int i = 0; i < 48; ++i) {
            built = writer.Build(nullptr, blob) && built;
        }
        EQUALS(built, true);
        const int64_t growth = static_cast<int64_t>(*ResourcePackageTest::ProcessMemory()) - before;

        // Kept, the 48 buffers would hold at least 96 MB; freed, each build reuses what the last let go.
        const int64_t limit = 32 * 1024 * 1024;
        LESSER(growth, limit);
    });

    IT("rejects a wrong key, a tampered body, and a truncated container", {
        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        const auto wrongKey = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);

        Framework::Utils::Package::Writer writer;
        EQUALS(writer.Add("dist/client.js", "let a = 1;"), true);
        std::string blob;
        EQUALS(writer.Build(&key, blob), true);

        std::string zip, error;
        EQUALS(Framework::Utils::Package::Open(blob, &wrongKey, zip, error), false);
        EQUALS(error.empty(), false);

        // Flipping a payload byte must fail the tag, not surface altered script bytes.
        std::string tampered = blob;
        tampered[tampered.size() - 1] ^= 0x01;
        EQUALS(Framework::Utils::Package::Open(tampered, &key, zip, error), false);

        // Rewriting the header must fail too: it is authenticated as GCM additional data.
        std::string reheadered = blob;
        reheadered[40] ^= 0x01; // payloadSize
        EQUALS(Framework::Utils::Package::Open(reheadered, &key, zip, error), false);

        EQUALS(Framework::Utils::Package::Open(blob.substr(0, 20), &key, zip, error), false);
        EQUALS(Framework::Utils::Package::Open(std::string("not a package at all"), &key, zip, error), false);

        // An encrypted container must not be readable without a key.
        EQUALS(Framework::Utils::Package::Open(blob, nullptr, zip, error), false);
    });

    IT("refuses package paths that escape the resource root", {
        Framework::Utils::Package::Writer writer;
        EQUALS(writer.Add("../evil.js", "x"), false);
        EQUALS(writer.Add("a/../../evil.js", "x"), false);
        EQUALS(writer.Add("/etc/passwd", "x"), false);
        EQUALS(writer.Add("", "x"), false);
        UEQUALS(writer.GetEntryCount(), 0u);

        // Normalisation keeps a legitimate nested path.
        EQUALS(writer.Add("dist\\sub\\a.js", "x"), true);
        UEQUALS(writer.GetEntryCount(), 1u);

        // And rejects a duplicate of it after normalisation.
        EQUALS(writer.Add("dist/sub/a.js", "x"), false);
        UEQUALS(writer.GetEntryCount(), 1u);
    });

    IT("matches client file globs", {
        EQUALS(Framework::Scripting::ResourcePackager::MatchGlob("dist/client.js", "dist/client.js"), true);
        EQUALS(Framework::Scripting::ResourcePackager::MatchGlob("dist/client.js", "dist/server.js"), false);

        EQUALS(Framework::Scripting::ResourcePackager::MatchGlob("ui/*.html", "ui/index.html"), true);
        // A single star must not cross a separator.
        EQUALS(Framework::Scripting::ResourcePackager::MatchGlob("ui/*.html", "ui/deep/index.html"), false);

        EQUALS(Framework::Scripting::ResourcePackager::MatchGlob("ui/**/*.html", "ui/deep/index.html"), true);
        EQUALS(Framework::Scripting::ResourcePackager::MatchGlob("ui/**", "ui/a/b/c.css"), true);
        // "**/" must also match zero directories.
        EQUALS(Framework::Scripting::ResourcePackager::MatchGlob("ui/**/*.html", "ui/index.html"), true);

        EQUALS(Framework::Scripting::ResourcePackager::MatchGlob("dist/client.??", "dist/client.js"), true);
        EQUALS(Framework::Scripting::ResourcePackager::MatchGlob("dist/client.??", "dist/client.mjs"), false);

        EQUALS(Framework::Scripting::ResourcePackager::MatchGlob("*.js", "dist/client.js"), false);
        EQUALS(Framework::Scripting::ResourcePackager::MatchGlob("**/*.js", "dist/client.js"), true);
    });

    IT("parses script roles and folds legacy entry points", {
        Framework::Scripting::PackageManifest manifest;

        nlohmann::json roles = {
            {"name", "demo"},
            {"mafiahub",
             {{"clientScripts", nlohmann::json::array({"c1.js", "c2.js"})},
              {"serverScripts", nlohmann::json::array({"s1.js"})},
              {"sharedScripts", nlohmann::json::array({"sh.js"})},
              {"files", nlohmann::json::array({"ui/**"})}}},
        };
        EQUALS(manifest.ParseJson(roles), true);
        const auto &cfg = manifest.GetMafiaHubConfig();
        UEQUALS(cfg.clientScripts.size(), 2u);
        UEQUALS(cfg.serverScripts.size(), 1u);
        UEQUALS(cfg.sharedScripts.size(), 1u);
        UEQUALS(cfg.files.size(), 1u);

        // Shared scripts run first, then the role-specific ones, in declared order.
        const auto clientOrder = cfg.GetClientExecutionList();
        UEQUALS(clientOrder.size(), 3u);
        STREQUALS(clientOrder[0].c_str(), "sh.js");
        STREQUALS(clientOrder[1].c_str(), "c1.js");
        STREQUALS(clientOrder[2].c_str(), "c2.js");

        const auto serverOrder = cfg.GetServerExecutionList();
        UEQUALS(serverOrder.size(), 2u);
        STREQUALS(serverOrder[0].c_str(), "sh.js");
        STREQUALS(serverOrder[1].c_str(), "s1.js");

        // Derived from role: server scripts are absent.
        const auto shipped = cfg.GetShippedPaths();
        UEQUALS(shipped.size(), 3u);
        EQUALS(!std::ranges::contains(shipped, std::string("s1.js")), true);

        // Legacy single entry points fold in ahead of any list, and clientFiles becomes files.
        nlohmann::json legacy = {
            {"name", "demo"},
            {"mafiahub",
             {{"client", "old-client.js"},
              {"server", "old-server.js"},
              {"clientFiles", nlohmann::json::array({"ui/**"})}}},
        };
        EQUALS(manifest.ParseJson(legacy), true);
        const auto &old = manifest.GetMafiaHubConfig();
        UEQUALS(old.clientScripts.size(), 1u);
        STREQUALS(old.clientScripts[0].c_str(), "old-client.js");
        UEQUALS(old.serverScripts.size(), 1u);
        STREQUALS(old.serverScripts[0].c_str(), "old-server.js");
        UEQUALS(old.files.size(), 1u);
        EQUALS(old.HasClientContent(), true);

        // A server-only resource has nothing to ship.
        nlohmann::json serverOnly = {{"name", "demo"}, {"mafiahub", {{"server", "s.js"}}}};
        EQUALS(manifest.ParseJson(serverOnly), true);
        EQUALS(manifest.GetMafiaHubConfig().HasClientContent(), false);

        // Non-string and empty entries are dropped rather than packaged as garbage paths.
        nlohmann::json mixed = {
            {"name", "demo"},
            {"mafiahub", {{"client", "c.js"}, {"files", nlohmann::json::array({"ok.js", 42, "", nlohmann::json::object()})}}},
        };
        EQUALS(manifest.ParseJson(mixed), true);
        UEQUALS(manifest.GetMafiaHubConfig().files.size(), 1u);
        STREQUALS(manifest.GetMafiaHubConfig().files[0].c_str(), "ok.js");
    });

    IT("reads errorBehavior strictly, as stop unless it names another policy", {
        using Framework::Scripting::ErrorBehavior;
        Framework::Scripting::PackageManifest manifest;
        const auto parse = [&manifest](nlohmann::json behavior) -> std::optional<ErrorBehavior> {
            nlohmann::json json = {{"name", "demo"}, {"mafiahub", {{"server", "s.js"}}}};
            if (!behavior.is_null()) {
                json["mafiahub"]["errorBehavior"] = std::move(behavior);
            }
            if (!manifest.ParseJson(json)) {
                return std::nullopt;
            }
            return manifest.GetMafiaHubConfig().errorBehavior;
        };
        EQUALS(parse(nullptr) == ErrorBehavior::Stop, true);
        EQUALS(parse("stop") == ErrorBehavior::Stop, true);
        EQUALS(parse("restart") == ErrorBehavior::Restart, true);
        EQUALS(parse("continue") == ErrorBehavior::Continue, true);
        // A misspelt or mistyped policy must not leave a failing resource running.
        EQUALS(parse("Continue") == ErrorBehavior::Stop, true);
        EQUALS(parse("contine") == ErrorBehavior::Stop, true);
        EQUALS(parse(1) == ErrorBehavior::Stop, true);
    });

    IT("ships shared scripts but never server scripts", {
        const auto root = std::filesystem::temp_directory_path() / "fwpak_ut_roles";
        std::filesystem::remove_all(root);
        writeFile(root / "package.json", "{\"name\":\"roles\"}");
        writeFile(root / "client.js", "client bytes");
        writeFile(root / "shared.js", "shared bytes");
        writeFile(root / "server.js", "SECRET server bytes");
        writeFile(root / "ui" / "index.html", "<h1>ui</h1>");

        nlohmann::json manifestJson = {
            {"name", "roles"},
            {"version", "1.0.0"},
            {"mafiahub",
             {{"clientScripts", nlohmann::json::array({"client.js"})},
              {"serverScripts", nlohmann::json::array({"server.js"})},
              {"sharedScripts", nlohmann::json::array({"shared.js"})},
              {"files", nlohmann::json::array({"ui/**"})}}},
        };
        Framework::Scripting::PackageManifest manifest;
        EQUALS(manifest.ParseJson(manifestJson), true);

        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);

        Framework::Scripting::PackagedResource packaged;
        std::string error;
        EQUALS(Framework::Scripting::ResourcePackager::Package("roles", root.string(), manifest, &key, packaged, error), true);
        EQUALS(!packaged.blob.contains("SECRET"), true);

        std::string zip;
        EQUALS(Framework::Utils::Package::Open(packaged.blob, &key, zip, error), true);
        auto &vfs = Framework::Utils::Vfs::Get();
        EQUALS(vfs.MountMemory(std::move(zip), "ut_roles.zip", "/resources/ut_roles", error), true);

        EQUALS(vfs.Contains("/resources/ut_roles/client.js"), true);
        EQUALS(vfs.Contains("/resources/ut_roles/shared.js"), true);
        EQUALS(vfs.Contains("/resources/ut_roles/ui/index.html"), true);
        EQUALS(vfs.Contains("/resources/ut_roles/package.json"), true);
        // Excluded by role.
        EQUALS(vfs.Contains("/resources/ut_roles/server.js"), false);

        vfs.Unmount("ut_roles.zip");
        std::filesystem::remove_all(root);
    });

    IT("keeps the server bundle out of the package", {
        // dist/server.js sits next to dist/client.js in the usual bundler layout.
        const auto root = std::filesystem::temp_directory_path() / "fwpak_ut_fallback";
        std::filesystem::remove_all(root);
        writeFile(root / "package.json", "{\"name\":\"demo\"}");
        writeFile(root / "dist" / "client.js", "client bytes");
        writeFile(root / "dist" / "server.js", "SECRET server bytes");
        writeFile(root / "dist" / "server.js.map", "server map");
        writeFile(root / "dist" / "style.css", "style bytes");

        nlohmann::json manifestJson = {
            {"name", "demo"},
            {"version", "1.0.0"},
            {"mafiahub", {{"server", "dist/server.js"}, {"client", "dist/client.js"}}},
        };
        Framework::Scripting::PackageManifest manifest;
        EQUALS(manifest.ParseJson(manifestJson), true);

        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);

        Framework::Scripting::PackagedResource packaged;
        std::string error;
        EQUALS(Framework::Scripting::ResourcePackager::Package("demo", root.string(), manifest, &key, packaged, error), true);
        EQUALS(!packaged.blob.contains("SECRET"), true);

        // Asserted through PhysicsFS, as the client sees it.
        std::string zip;
        EQUALS(Framework::Utils::Package::Open(packaged.blob, &key, zip, error), true);
        auto &vfs = Framework::Utils::Vfs::Get();
        EQUALS(vfs.MountMemory(std::move(zip), "ut_fallback.zip", "/resources/ut_fallback", error), true);

        EQUALS(vfs.Contains("/resources/ut_fallback/dist/client.js"), true);
        EQUALS(vfs.Contains("/resources/ut_fallback/package.json"), true);
        EQUALS(vfs.Contains("/resources/ut_fallback/dist/style.css"), true);
        EQUALS(vfs.Contains("/resources/ut_fallback/dist/server.js"), false);
        EQUALS(vfs.Contains("/resources/ut_fallback/dist/server.js.map"), false);

        vfs.Unmount("ut_fallback.zip");
        std::filesystem::remove_all(root);
    });

    IT("recognises a server script however the manifest spells its path", {
        const auto root = std::filesystem::temp_directory_path() / "fwpak_ut_spelling";
        std::filesystem::remove_all(root);
        writeFile(root / "package.json", "{\"name\":\"demo\"}");
        writeFile(root / "dist" / "client.js", "client bytes");
        writeFile(root / "dist" / "server.js", "SECRET server bytes");
        writeFile(root / "dist" / "server.js.map", "SECRET server map");

        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);

        const auto packageWith = [&](nlohmann::json mafiahub, Framework::Scripting::PackagedResource &out) {
            nlohmann::json manifestJson = {{"name", "demo"}, {"version", "1.0.0"}, {"mafiahub", std::move(mafiahub)}};
            Framework::Scripting::PackageManifest manifest;
            if (!manifest.ParseJson(manifestJson)) {
                return false;
            }
            std::string error;
            return Framework::Scripting::ResourcePackager::Package("demo", root.string(), manifest, &key, out, error);
        };

        // Under a glob.
        Framework::Scripting::PackagedResource globbed;
        EQUALS(packageWith({{"clientScripts", nlohmann::json::array({"./dist/client.js"})},
                            {"serverScripts", nlohmann::json::array({"./dist/server.js"})},
                            {"files", nlohmann::json::array({"dist/**"})}},
                   globbed),
            true);
        // package.json and the client script, once.
        UEQUALS(globbed.fileCount, 2u);
        EQUALS(!globbed.blob.contains("SECRET"), true);

        // Under the scan.
        Framework::Scripting::PackagedResource scanned;
        EQUALS(packageWith({{"client", "dist/client.js"}, {"server", "dist/../dist/server.js"}}, scanned), true);
        UEQUALS(scanned.fileCount, 2u);
        EQUALS(!scanned.blob.contains("SECRET"), true);

        std::filesystem::remove_all(root);
    });

    IT("keeps source maps and sources out of what a files wildcard ships", {
        // What a bundler leaves beside its output rebuilds the original source.
        const auto root = std::filesystem::temp_directory_path() / "fwpak_ut_glob_maps";
        std::filesystem::remove_all(root);
        writeFile(root / "package.json", "{\"name\":\"demo\"}");
        writeFile(root / "dist" / "client.js", "client bytes");
        writeFile(root / "dist" / "client.js.map", "SECRET client map");
        writeFile(root / "dist" / "ui" / "style.css", "body{}");
        writeFile(root / "dist" / "ui" / "style.css.map", "SECRET style map");
        writeFile(root / "dist" / "client.ts", "SECRET typescript");
        writeFile(root / "dist" / "ui" / "App.tsx", "SECRET component");
        writeFile(root / "dist" / "tsconfig.tsbuildinfo", "SECRET build info");

        nlohmann::json manifestJson = {
            {"name", "demo"},
            {"version", "1.0.0"},
            {"mafiahub", {{"clientScripts", nlohmann::json::array({"dist/client.js"})}, {"files", nlohmann::json::array({"dist/**"})}}},
        };
        Framework::Scripting::PackageManifest manifest;
        EQUALS(manifest.ParseJson(manifestJson), true);

        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);

        Framework::Scripting::PackagedResource packaged;
        std::string error;
        EQUALS(Framework::Scripting::ResourcePackager::Package("demo", root.string(), manifest, &key, packaged, error), true);
        // package.json, dist/client.js, dist/ui/style.css
        UEQUALS(packaged.fileCount, 3u);

        std::filesystem::remove_all(root);
    });

    IT("ships a source map the manifest names exactly, but never the server's", {
        const auto root = std::filesystem::temp_directory_path() / "fwpak_ut_named_map";
        std::filesystem::remove_all(root);
        writeFile(root / "package.json", "{\"name\":\"demo\"}");
        writeFile(root / "dist" / "client.js", "client bytes");
        writeFile(root / "dist" / "client.js.map", "client map");
        writeFile(root / "dist" / "server.js", "SECRET server bytes");
        writeFile(root / "dist" / "server.js.map", "SECRET server map");

        nlohmann::json manifestJson = {
            {"name", "demo"},
            {"version", "1.0.0"},
            {"mafiahub",
             {{"clientScripts", nlohmann::json::array({"dist/client.js"})},
              {"serverScripts", nlohmann::json::array({"dist/server.js"})},
              // The wildcard comes first: the exact name after it still counts.
              {"files", nlohmann::json::array({"dist/**", "dist/client.js.map", "dist/server.js.map"})}}},
        };
        Framework::Scripting::PackageManifest manifest;
        EQUALS(manifest.ParseJson(manifestJson), true);

        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);

        Framework::Scripting::PackagedResource packaged;
        std::string error;
        EQUALS(Framework::Scripting::ResourcePackager::Package("demo", root.string(), manifest, &key, packaged, error), true);

        std::string zip;
        EQUALS(Framework::Utils::Package::Open(packaged.blob, &key, zip, error), true);
        auto &vfs = Framework::Utils::Vfs::Get();
        EQUALS(vfs.MountMemory(std::move(zip), "ut_named_map.zip", "/resources/ut_named_map", error), true);
        EQUALS(vfs.Contains("/resources/ut_named_map/dist/client.js.map"), true);
        EQUALS(vfs.Contains("/resources/ut_named_map/dist/server.js.map"), false);
        EQUALS(vfs.Contains("/resources/ut_named_map/dist/server.js"), false);

        vfs.Unmount("ut_named_map.zip");
        std::filesystem::remove_all(root);
    });

    IT("strips a source map embedded in a shipped script or stylesheet", {
        // An inline map carries the original sources and no file name gives it away.
        const auto root = std::filesystem::temp_directory_path() / "fwpak_ut_inline_map";
        std::filesystem::remove_all(root);
        writeFile(root / "package.json", "{\"name\":\"demo\"}");
        writeFile(root / "client.js", "run();\n//# sourceMappingURL=data:application/json;base64,U0VDUkVU\n");
        writeFile(root / "legacy.js", "old();\n  //@ sourceMappingURL=data:application/json;base64,U0VDUkVU");
        writeFile(root / "ui" / "style.css", "body{}\n/*# sourceMappingURL=data:application/json;base64,U0VDUkVU */\n");
        // A reference to a map file gives nothing away, and a marker inside code is code.
        writeFile(root / "ui" / "kept.js", "const marker = \"//# sourceMappingURL=data:x\";\n//# sourceMappingURL=kept.js.map\n");

        nlohmann::json manifestJson = {
            {"name", "demo"},
            {"version", "1.0.0"},
            {"mafiahub", {{"clientScripts", nlohmann::json::array({"client.js", "legacy.js"})}, {"files", nlohmann::json::array({"ui/**"})}}},
        };
        Framework::Scripting::PackageManifest manifest;
        EQUALS(manifest.ParseJson(manifestJson), true);

        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);

        Framework::Scripting::PackagedResource packaged;
        std::string error;
        EQUALS(Framework::Scripting::ResourcePackager::Package("demo", root.string(), manifest, &key, packaged, error), true);

        std::string zip;
        EQUALS(Framework::Utils::Package::Open(packaged.blob, &key, zip, error), true);
        auto &vfs = Framework::Utils::Vfs::Get();
        EQUALS(vfs.MountMemory(std::move(zip), "ut_inline_map.zip", "/resources/ut_inline_map", error), true);

        std::string contents;
        EQUALS(vfs.Read("/resources/ut_inline_map/client.js", contents), true);
        STREQUALS(contents.c_str(), "run();\n");
        EQUALS(vfs.Read("/resources/ut_inline_map/legacy.js", contents), true);
        STREQUALS(contents.c_str(), "old();\n");
        EQUALS(vfs.Read("/resources/ut_inline_map/ui/style.css", contents), true);
        STREQUALS(contents.c_str(), "body{}\n");
        EQUALS(vfs.Read("/resources/ut_inline_map/ui/kept.js", contents), true);
        STREQUALS(contents.c_str(), "const marker = \"//# sourceMappingURL=data:x\";\n//# sourceMappingURL=kept.js.map\n");

        vfs.Unmount("ut_inline_map.zip");
        std::filesystem::remove_all(root);
    });

    IT("refuses to scan undeclared code out of a directory a server script lives in", {
        // Without mafiahub.files the scan cannot tell a server bundle's chunk from a client one.
        const auto root = std::filesystem::temp_directory_path() / "fwpak_ut_fallback_ambiguous";
        std::filesystem::remove_all(root);
        writeFile(root / "package.json", "{\"name\":\"demo\"}");
        writeFile(root / "dist" / "client.js", "client bytes");
        writeFile(root / "dist" / "server.js", "SECRET server bytes");
        writeFile(root / "dist" / "lib" / "economy.js", "SECRET server chunk");

        nlohmann::json manifestJson = {
            {"name", "demo"},
            {"version", "1.0.0"},
            {"mafiahub", {{"server", "dist/server.js"}, {"client", "dist/client.js"}}},
        };
        Framework::Scripting::PackageManifest manifest;
        EQUALS(manifest.ParseJson(manifestJson), true);

        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);

        Framework::Scripting::PackagedResource packaged;
        std::string error;
        EQUALS(Framework::Scripting::ResourcePackager::Package("demo", root.string(), manifest, &key, packaged, error), false);
        // Names the file and the way out.
        EQUALS(error.contains("dist/lib/economy.js"), true);
        EQUALS(error.contains("mafiahub.files"), true);
        EQUALS(packaged.blob.empty(), true);

        std::filesystem::remove_all(root);
    });

    IT("scans undeclared code when no server script shares the directory", {
        const auto root = std::filesystem::temp_directory_path() / "fwpak_ut_fallback_split";
        std::filesystem::remove_all(root);
        writeFile(root / "package.json", "{\"name\":\"demo\"}");
        writeFile(root / "client" / "main.js", "client bytes");
        writeFile(root / "client" / "chunk.js", "chunk bytes");
        writeFile(root / "server" / "main.js", "SECRET server bytes");
        writeFile(root / "server" / "economy.js", "SECRET server chunk");

        nlohmann::json manifestJson = {
            {"name", "demo"},
            {"version", "1.0.0"},
            {"mafiahub", {{"server", "server/main.js"}, {"client", "client/main.js"}}},
        };
        Framework::Scripting::PackageManifest manifest;
        EQUALS(manifest.ParseJson(manifestJson), true);

        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);

        Framework::Scripting::PackagedResource packaged;
        std::string error;
        EQUALS(Framework::Scripting::ResourcePackager::Package("demo", root.string(), manifest, &key, packaged, error), true);
        // package.json, client/main.js, client/chunk.js
        UEQUALS(packaged.fileCount, 3u);
        EQUALS(!packaged.blob.contains("SECRET"), true);

        std::filesystem::remove_all(root);
    });

    IT("ships exactly what a legacy clientFiles manifest declares", {
        const auto root = std::filesystem::temp_directory_path() / "fwpak_ut_declared";
        std::filesystem::remove_all(root);
        writeFile(root / "package.json", "{\"name\":\"demo\"}");
        writeFile(root / "dist" / "client.js", "client bytes");
        writeFile(root / "dist" / "server.js", "SECRET server bytes");
        writeFile(root / "dist" / "internal.js", "SECRET internal bytes");
        writeFile(root / "ui" / "index.html", "<h1>ui</h1>");

        nlohmann::json manifestJson = {
            {"name", "demo"},
            {"version", "1.0.0"},
            {"mafiahub",
             {{"server", "dist/server.js"}, {"client", "dist/client.js"}, {"clientFiles", nlohmann::json::array({"dist/client.js", "ui/**"})}}},
        };
        Framework::Scripting::PackageManifest manifest;
        EQUALS(manifest.ParseJson(manifestJson), true);
        UEQUALS(manifest.GetMafiaHubConfig().files.size(), 2u);

        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        Framework::Scripting::PackagedResource packaged;
        std::string error;
        EQUALS(Framework::Scripting::ResourcePackager::Package("demo", root.string(), manifest, &key, packaged, error), true);

        // package.json, dist/client.js, ui/index.html -- and nothing else.
        UEQUALS(packaged.fileCount, 3u);
        EQUALS(!packaged.blob.contains("SECRET"), true);

        std::filesystem::remove_all(root);
    });

    IT("never ships a server script that a files glob matches", {
        // The glob an author writes for a bundler's output directory covers the server bundle too.
        const auto root = std::filesystem::temp_directory_path() / "fwpak_ut_glob_server";
        std::filesystem::remove_all(root);
        writeFile(root / "package.json", "{\"name\":\"demo\"}");
        writeFile(root / "dist" / "client.js", "client bytes");
        writeFile(root / "dist" / "chunk.js", "chunk bytes");
        writeFile(root / "dist" / "server.js", "SECRET server bytes");
        writeFile(root / "dist" / "server.js.map", "SECRET server map");

        nlohmann::json manifestJson = {
            {"name", "demo"},
            {"version", "1.0.0"},
            {"mafiahub",
             {{"clientScripts", nlohmann::json::array({"dist/client.js"})},
              {"serverScripts", nlohmann::json::array({"dist/server.js"})},
              {"files", nlohmann::json::array({"dist/**"})}}},
        };
        Framework::Scripting::PackageManifest manifest;
        EQUALS(manifest.ParseJson(manifestJson), true);

        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);

        Framework::Scripting::PackagedResource packaged;
        std::string error;
        EQUALS(Framework::Scripting::ResourcePackager::Package("demo", root.string(), manifest, &key, packaged, error), true);

        // package.json, dist/client.js, dist/chunk.js -- the glob still ships what is not the server's.
        UEQUALS(packaged.fileCount, 3u);

        std::string zip;
        EQUALS(Framework::Utils::Package::Open(packaged.blob, &key, zip, error), true);
        EQUALS(!zip.contains("server.js"), true);

        std::filesystem::remove_all(root);
    });

    IT("mounts a verified package and refuses everything else", {
        auto &vfs = Framework::Utils::Vfs::Get();

        const auto cacheRoot = std::filesystem::temp_directory_path() / "fwpak_ut_mount";
        std::filesystem::remove_all(cacheRoot);
        std::filesystem::create_directories(cacheRoot);

        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);

        Framework::Utils::Package::Writer writer;
        EQUALS(writer.Add("package.json", "{}"), true);
        EQUALS(writer.Add("dist/client.js", "client bytes"), true);
        std::string blob;
        EQUALS(writer.Build(&key, blob), true);
        const auto hash = Framework::Utils::Crypto::Sha256Hex(blob);

        {
            std::ofstream out(cacheRoot / "demo.fwpak", std::ios::binary | std::ios::trunc);
            out.write(blob.data(), static_cast<std::streamsize>(blob.size()));
        }

        Framework::Integrations::Client::ResourcePackageMounter mounter;
        std::string error;

        // No key yet: nothing may mount.
        EQUALS(mounter.Mount(cacheRoot.string(), "demo", hash, error), false);

        EQUALS(mounter.SetKey(Framework::Utils::Crypto::ToHex(key.data(), key.size())), true);
        EQUALS(mounter.HasKey(), true);

        // An announced hash that does not match the bytes on disk must be refused.
        EQUALS(mounter.Mount(cacheRoot.string(), "demo", std::string(64, 'a'), error), false);
        EQUALS(vfs.Contains("/resources/demo/dist/client.js"), false);

        // So must an empty hash -- that is how a resource with no package is announced.
        EQUALS(mounter.Mount(cacheRoot.string(), "demo", "", error), false);

        // A resource with no package file at all.
        EQUALS(mounter.Mount(cacheRoot.string(), "missing", hash, error), false);

        EQUALS(mounter.Mount(cacheRoot.string(), "demo", hash, error), true);
        UEQUALS(mounter.GetMountedResources().size(), 1u);

        std::string contents;
        EQUALS(vfs.Read("/resources/demo/dist/client.js", contents), true);
        STREQUALS(contents.c_str(), "client bytes");
        EQUALS(vfs.Contains("/resources/demo/package.json"), true);

        // What resource discovery walks.
        const auto dirs = vfs.EnumerateDirectories("/resources");
        EQUALS(std::ranges::contains(dirs, std::string("demo")), true);

        // Unmounting drops the bytes.
        mounter.Unmount(cacheRoot.string(), "demo");
        EQUALS(vfs.Contains("/resources/demo/dist/client.js"), false);
        EQUALS(mounter.GetMountedResources().empty(), true);

        std::filesystem::remove_all(cacheRoot);
    });

    IT("refuses a resource name that is not one safe file name", {
        const auto cacheRoot = std::filesystem::temp_directory_path() / "fwpak_ut_mount_names";
        std::filesystem::remove_all(cacheRoot);
        std::filesystem::create_directories(cacheRoot);

        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);

        Framework::Utils::Package::Writer writer;
        EQUALS(writer.Add("package.json", "{}"), true);
        std::string blob;
        EQUALS(writer.Build(&key, blob), true);
        const auto hash = Framework::Utils::Crypto::Sha256Hex(blob);
        {
            std::ofstream out(cacheRoot / "demo.fwpak", std::ios::binary | std::ios::trunc);
            out.write(blob.data(), static_cast<std::streamsize>(blob.size()));
        }

        Framework::Integrations::Client::ResourcePackageMounter mounter;
        std::string error;
        EQUALS(mounter.SetKey(Framework::Utils::Crypto::ToHex(key.data(), key.size())), true);

        // A sibling directory holding the same valid package, reachable only by escaping the cache.
        const auto outside = cacheRoot.parent_path() / "fwpak_ut_outside";
        std::filesystem::remove_all(outside);
        std::filesystem::create_directories(outside);
        std::filesystem::copy_file(cacheRoot / "demo.fwpak", outside / "demo.fwpak");

        for (const std::string &name : std::vector<std::string>{"../fwpak_ut_outside/demo", (outside / "demo").string(), "sub/demo", "sub\\demo", "..", ".", "", std::string(200, 'a')}) {
            error.clear();
            EQUALS(mounter.Mount(cacheRoot.string(), name, hash, error), false);
            EQUALS(error.contains("name"), true);
        }
        EQUALS(mounter.GetMountedResources().empty(), true);

        // The plain name still mounts.
        EQUALS(mounter.Mount(cacheRoot.string(), "demo", hash, error), true);
        mounter.Unmount(cacheRoot.string(), "demo");

        std::filesystem::remove_all(outside);
        std::filesystem::remove_all(cacheRoot);
    });

    IT("refuses a malformed announced hash", {
        const auto cacheRoot = std::filesystem::temp_directory_path() / "fwpak_ut_mount_hash";
        std::filesystem::remove_all(cacheRoot);
        std::filesystem::create_directories(cacheRoot);

        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);

        Framework::Integrations::Client::ResourcePackageMounter mounter;
        EQUALS(mounter.SetKey(Framework::Utils::Crypto::ToHex(key.data(), key.size())), true);

        std::string error;
        EQUALS(mounter.Mount(cacheRoot.string(), "demo", "abc", error), false);
        EQUALS(mounter.Mount(cacheRoot.string(), "demo", std::string(63, 'a') + "g", error), false);
        EQUALS(mounter.Mount(cacheRoot.string(), "demo", std::string(65, 'a'), error), false);

        std::filesystem::remove_all(cacheRoot);
    });

    IT("refuses a package file larger than a package can be", {
        const auto cacheRoot = std::filesystem::temp_directory_path() / "fwpak_ut_mount_big";
        std::filesystem::remove_all(cacheRoot);
        std::filesystem::create_directories(cacheRoot);

        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);

        const auto path = cacheRoot / "huge.fwpak";
        { std::ofstream out(path, std::ios::binary | std::ios::trunc); }
        std::error_code ec;
        std::filesystem::resize_file(path, Framework::Utils::Package::kMaxFileSize + 1, ec);
        EQUALS(!ec, true);

        Framework::Integrations::Client::ResourcePackageMounter mounter;
        EQUALS(mounter.SetKey(Framework::Utils::Crypto::ToHex(key.data(), key.size())), true);

        std::string error;
        EQUALS(mounter.Mount(cacheRoot.string(), "huge", std::string(64, 'a'), error), false);
        EQUALS(error.contains("unreadable"), true);

        std::filesystem::remove_all(cacheRoot);
    });

    IT("refuses a wrong key and an unencrypted container", {
        auto &vfs = Framework::Utils::Vfs::Get();

        const auto cacheRoot = std::filesystem::temp_directory_path() / "fwpak_ut_mount_bad";
        std::filesystem::remove_all(cacheRoot);
        std::filesystem::create_directories(cacheRoot);

        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        const auto otherKey = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);

        const auto writePackage = [&](const char *name, const Framework::Utils::Crypto::Key *withKey) {
            Framework::Utils::Package::Writer writer;
            writer.Add("dist/client.js", "client bytes");
            std::string blob;
            writer.Build(withKey, blob);
            std::ofstream out(cacheRoot / (std::string(name) + ".fwpak"), std::ios::binary | std::ios::trunc);
            out.write(blob.data(), static_cast<std::streamsize>(blob.size()));
            return Framework::Utils::Crypto::Sha256Hex(blob);
        };

        const auto wrongKeyHash = writePackage("wrongkey", &key);
        // Refused despite an honest hash: a server cannot silently stop encrypting.
        const auto plainHash = writePackage("plain", nullptr);

        Framework::Integrations::Client::ResourcePackageMounter mounter;
        EQUALS(mounter.SetKey(Framework::Utils::Crypto::ToHex(otherKey.data(), otherKey.size())), true);

        std::string error;
        EQUALS(mounter.Mount(cacheRoot.string(), "wrongkey", wrongKeyHash, error), false);
        EQUALS(mounter.Mount(cacheRoot.string(), "plain", plainHash, error), false);
        EQUALS(vfs.Contains("/resources/wrongkey/dist/client.js"), false);
        EQUALS(vfs.Contains("/resources/plain/dist/client.js"), false);

        // A malformed hex key is rejected outright rather than silently truncated.
        EQUALS(mounter.SetKey("nope"), false);
        EQUALS(mounter.HasKey(), false);

        std::filesystem::remove_all(cacheRoot);
    });

    IT("serves mounted package files to the CEF resource scheme", {
        auto &vfs = Framework::Utils::Vfs::Get();

        const auto root = std::filesystem::temp_directory_path() / "fwpak_ut_cef";
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root);

        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);
        Framework::Utils::Package::Writer writer;
        EQUALS(writer.Add("ui/index.html", "<h1>packaged</h1>"), true);
        std::string blob;
        EQUALS(writer.Build(&key, blob), true);

        std::string zip, error;
        EQUALS(Framework::Utils::Package::Open(blob, &key, zip, error), true);
        EQUALS(vfs.MountMemory(std::move(zip), "ut_cef.zip", "/resources/ut_cef", error), true);

        // Nothing on disk; the page exists only in the mounted package.
        Framework::GUI::Resources::DirectoryProvider provider(root);
        provider.SetVirtualPrefix(Framework::Utils::Vfs::kResourceMountRoot);

        Framework::GUI::Resources::ResourceStat stat;
        auto stream = provider.Open("ut_cef/ui/index.html", stat);
        EQUALS(stream != nullptr, true);
        UEQUALS(stat.size, static_cast<std::uint64_t>(17));

        char buffer[64] = {};
        const auto read = stream->Read(buffer, sizeof(buffer));
        EQUALS(read == 17, true);
        STREQUALS(std::string(buffer, 17).c_str(), "<h1>packaged</h1>");

        // Traversal is still refused for package-backed paths.
        Framework::GUI::Resources::ResourceStat escapeStat;
        EQUALS(provider.Open("../ut_cef/ui/index.html", escapeStat) == nullptr, true);

        // A path with nothing behind it in either store.
        Framework::GUI::Resources::ResourceStat missingStat;
        EQUALS(provider.Open("ut_cef/ui/missing.html", missingStat) == nullptr, true);

        vfs.Unmount("ut_cef.zip");
        std::filesystem::remove_all(root);
    });

    IT("packages a resource whose client and server entry are the same file", {
        // shared-utils declares utils.js as both; the shared file must still ship.
        const auto root = std::filesystem::temp_directory_path() / "fwpak_ut_shared";
        std::filesystem::remove_all(root);
        writeFile(root / "package.json", "{\"name\":\"shared\"}");
        writeFile(root / "utils.js", "exports.x = 1;");

        nlohmann::json manifestJson = {
            {"name", "shared"},
            {"version", "1.0.0"},
            {"mafiahub", {{"server", "utils.js"}, {"client", "utils.js"}}},
        };
        Framework::Scripting::PackageManifest manifest;
        EQUALS(manifest.ParseJson(manifestJson), true);

        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);

        Framework::Scripting::PackagedResource packaged;
        std::string error;
        EQUALS(Framework::Scripting::ResourcePackager::Package("shared", root.string(), manifest, &key, packaged, error), true);
        UEQUALS(packaged.fileCount, 2u);

        std::string zip;
        EQUALS(Framework::Utils::Package::Open(packaged.blob, &key, zip, error), true);
        auto &vfs = Framework::Utils::Vfs::Get();
        EQUALS(vfs.MountMemory(std::move(zip), "ut_shared.zip", "/resources/ut_shared", error), true);
        EQUALS(vfs.Contains("/resources/ut_shared/utils.js"), true);

        vfs.Unmount("ut_shared.zip");
        std::filesystem::remove_all(root);
    });

    IT("refuses a key from a server speaking the old protocol", {
        // An older server writes a different ServerResources layout, so the key field lands on
        // whatever followed it. Every such shape must be rejected rather than half-accepted.
        Framework::Integrations::Client::ResourcePackageMounter mounter;

        EQUALS(mounter.SetKey(""), false);
        EQUALS(mounter.HasKey(), false);

        // A version string, which is what the desynced read actually produced.
        EQUALS(mounter.SetKey("1.0.0"), false);
        EQUALS(mounter.HasKey(), false);

        // Right length, not hex.
        EQUALS(mounter.SetKey(std::string(64, 'g')), false);
        EQUALS(mounter.HasKey(), false);

        // Right alphabet, wrong length.
        EQUALS(mounter.SetKey(std::string(63, 'a')), false);
        EQUALS(mounter.SetKey(std::string(65, 'a')), false);
        EQUALS(mounter.HasKey(), false);

        // A real key still works, and a later bad one clears it rather than leaving the old one.
        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);
        EQUALS(mounter.SetKey(Framework::Utils::Crypto::ToHex(key.data(), key.size())), true);
        EQUALS(mounter.HasKey(), true);
        EQUALS(mounter.SetKey("garbage"), false);
        EQUALS(mounter.HasKey(), false);
    });

    IT("discovers a resource from its mounted package", {
        // The mount and the discovery root have to agree. They did not: the client configured
        // ResourceManager with the on-disk cache while packages mounted at /resources, so
        // discovery found nothing and no client resource ever ran.
        auto &vfs = Framework::Utils::Vfs::Get();

        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);

        Framework::Utils::Package::Writer writer;
        EQUALS(writer.Add("package.json", "{\"name\":\"ut_discover\",\"version\":\"1.0.0\",\"mafiahub\":{\"client\":\"client.js\"}}"), true);
        EQUALS(writer.Add("client.js", "globalThis.utDiscover = 1;"), true);
        std::string blob;
        EQUALS(writer.Build(&key, blob), true);

        std::string zip, error;
        EQUALS(Framework::Utils::Package::Open(blob, &key, zip, error), true);
        EQUALS(vfs.MountMemory(std::move(zip), "ut_discover.zip", "/resources/ut_discover", error), true);

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = Framework::Utils::Vfs::kResourceMountRoot;
        config.isClient      = true;

        Framework::Scripting::ResourceManager manager(&engine, config);
        UEQUALS(manager.DiscoverResources(), 1u);
        EQUALS(manager.HasResource("ut_discover"), true);

        const auto *resource = manager.GetResource("ut_discover");
        EQUALS(resource != nullptr, true);
        if (resource) {
            // The entry point must resolve inside the mount, with '/' joins.
            const auto scripts = resource->GetClientScripts();
            UEQUALS(scripts.size(), 1u);
            STREQUALS(scripts[0].c_str(), "/resources/ut_discover/client.js");
            EQUALS(vfs.Contains(scripts[0]), true);
        }

        vfs.Unmount("ut_discover.zip");
        engine.Shutdown();
    });

    IT("builds the dependency graph for mounted resources", {
        // An empty graph leaves every in-degree at zero, so the sort degrades to the _resources map
        // order. The names are picked so that order — alphabetical — is the wrong one.
        auto &vfs = Framework::Utils::Vfs::Get();

        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);

        std::string zip, error;

        Framework::Utils::Package::Writer appWriter;
        EQUALS(appWriter.Add("package.json", "{\"name\":\"ut_app\",\"version\":\"1.0.0\",\"mafiahub\":{\"clientScripts\":[\"client.js\"],\"resourceDependencies\":[\"ut_lib\"]}}"), true);
        EQUALS(appWriter.Add("client.js", "globalThis.utApp = 1;"), true);
        std::string appBlob;
        EQUALS(appWriter.Build(&key, appBlob), true);
        EQUALS(Framework::Utils::Package::Open(appBlob, &key, zip, error), true);
        EQUALS(vfs.MountMemory(std::move(zip), "ut_app.zip", "/resources/ut_app", error), true);

        Framework::Utils::Package::Writer libWriter;
        EQUALS(libWriter.Add("package.json", "{\"name\":\"ut_lib\",\"version\":\"1.0.0\",\"mafiahub\":{\"clientScripts\":[\"client.js\"]}}"), true);
        EQUALS(libWriter.Add("client.js", "globalThis.utLib = 1;"), true);
        std::string libBlob;
        EQUALS(libWriter.Build(&key, libBlob), true);
        zip.clear();
        EQUALS(Framework::Utils::Package::Open(libBlob, &key, zip, error), true);
        EQUALS(vfs.MountMemory(std::move(zip), "ut_lib.zip", "/resources/ut_lib", error), true);

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = Framework::Utils::Vfs::kResourceMountRoot;
        config.isClient      = true;

        Framework::Scripting::ResourceManager manager(&engine, config);
        UEQUALS(manager.DiscoverResources(), 2u);

        const auto deps = manager.GetDependencies("ut_app");
        UEQUALS(deps.size(), 1u);
        EQUALS(deps.contains("ut_lib"), true);

        // The dependency comes first even though "ut_app" sorts before "ut_lib".
        const auto order = manager.GetLoadOrder();
        UEQUALS(order.size(), 2u);
        STREQUALS(order[0].c_str(), "ut_lib");
        STREQUALS(order[1].c_str(), "ut_app");

        vfs.Unmount("ut_app.zip");
        vfs.Unmount("ut_lib.zip");
        engine.Shutdown();
    });

    IT("drops dependencies on server-only resources from the shipped manifest", {
        const std::set<std::string> serverOnly = {"ut_srv_core", "ut_srv_db"};
        std::string out;

        // Both declaration forms go; client dependencies and every other key stay, in order.
        const std::string manifest = R"({"name":"ut_chars","version":"1.0.0","mafiahub":{"clientScripts":["client.js"],"resourceDependencies":["ut_srv_core",{"name":"ut_srv_db","version":">=1.0.0"},"ut_lib",{"name":"ut_ui","optional":true}],"priority":5}})";
        EQUALS(Framework::Scripting::ResourcePackager::StripServerOnlyDependencies(manifest, serverOnly, out), true);
        const auto stripped = nlohmann::ordered_json::parse(out);
        STREQUALS(stripped["name"].get<std::string>().c_str(), "ut_chars");
        STREQUALS(stripped["mafiahub"].begin().key().c_str(), "clientScripts");
        EQUALS(stripped["mafiahub"]["priority"].get<int>(), 5);
        const auto &deps = stripped["mafiahub"]["resourceDependencies"];
        UEQUALS(deps.size(), 2u);
        STREQUALS(deps[0].get<std::string>().c_str(), "ut_lib");
        STREQUALS(deps[1]["name"].get<std::string>().c_str(), "ut_ui");
        EQUALS(deps[1]["optional"].get<bool>(), true);

        // Nothing to drop leaves the manifest byte-for-byte as the author wrote it.
        out = "untouched";
        EQUALS(Framework::Scripting::ResourcePackager::StripServerOnlyDependencies(R"({"name":"a","mafiahub":{"resourceDependencies":["ut_lib"]}})", serverOnly, out), false);
        EQUALS(Framework::Scripting::ResourcePackager::StripServerOnlyDependencies(R"({"name":"a"})", serverOnly, out), false);
        EQUALS(Framework::Scripting::ResourcePackager::StripServerOnlyDependencies(manifest, {}, out), false);
        EQUALS(Framework::Scripting::ResourcePackager::StripServerOnlyDependencies("not json", serverOnly, out), false);
        STREQUALS(out.c_str(), "untouched");
    });

    IT("passes client validation when a dependency is server-only", {
        // A dependency with only serverScripts is never packaged, so the client has no such
        // resource. The shipped manifest still named it, and the client's dependency check
        // refused to join: "Resource 'ut_chars' depends on missing resource 'ut_srv_core'".
        auto &vfs = Framework::Utils::Vfs::Get();

        const auto root = std::filesystem::temp_directory_path() / "fwpak_ut_server_only_dep";
        std::filesystem::remove_all(root);
        writeFile(root / "package.json", R"({"name":"ut_chars","version":"1.0.0","mafiahub":{"clientScripts":["client.js"],"resourceDependencies":["ut_srv_core"]}})");
        writeFile(root / "client.js", "globalThis.utChars = 1;");

        Framework::Scripting::PackageManifest manifest;
        EQUALS(manifest.Parse((root / "package.json").string()), true);

        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = Framework::Utils::Vfs::kResourceMountRoot;
        config.isClient      = true;

        // The checks break out of the enclosing loop, so the lambda reports through its result:
        // the dependencies the client sees, then what StartAll said.
        const auto startPackaged = [&](const std::set<std::string> &serverOnly) -> std::pair<std::set<std::string>, std::string> {
            Framework::Scripting::PackagedResource packaged;
            std::string zip, error;
            if (!Framework::Scripting::ResourcePackager::Package("ut_chars", root.string(), manifest, &key, packaged, error, serverOnly) || !Framework::Utils::Package::Open(packaged.blob, &key, zip, error) || !vfs.MountMemory(std::move(zip), "ut_chars.zip", "/resources/ut_chars", error)) {
                return {{}, "packaging failed: " + error};
            }

            std::pair<std::set<std::string>, std::string> seen;
            {
                Framework::Scripting::ResourceManager manager(&engine, config);
                if (manager.DiscoverResources() != 1) {
                    seen.second = "not discovered";
                }
                else {
                    seen.first        = manager.GetDependencies("ut_chars");
                    const auto result = manager.StartAll();
                    seen.second       = static_cast<bool>(result) ? std::string() : result.GetError();
                    manager.StopAll();
                }
            }
            vfs.Unmount("ut_chars.zip");
            return seen;
        };

        // Without the server-only set the manifest ships as written and the join is refused.
        const auto unfiltered = startPackaged({});
        UEQUALS(unfiltered.first.size(), 1u);
        EQUALS(unfiltered.first.contains("ut_srv_core"), true);
        STREQUALS(unfiltered.second.c_str(), "Resource 'ut_chars' depends on missing resource 'ut_srv_core'");

        // With it, the dependency the client can never satisfy is gone and StartAll gets past
        // validation. Only that is asserted: the client's V8Engine cannot be Init()ed in this
        // binary, so the script itself does not run here.
        const auto filtered = startPackaged({"ut_srv_core"});
        UEQUALS(filtered.first.size(), 0u);
        EQUALS(!filtered.second.contains("depends on missing resource"), true);

        engine.Shutdown();
        std::filesystem::remove_all(root);
    });

    IT("reports a resource that failed to start", {
        // The entry point named here is absent from the package, so the start fails before any
        // lifecycle promise is awaited.
        auto &vfs = Framework::Utils::Vfs::Get();

        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);

        Framework::Utils::Package::Writer writer;
        EQUALS(writer.Add("package.json", "{\"name\":\"ut_broken\",\"version\":\"1.0.0\",\"mafiahub\":{\"clientScripts\":[\"missing.js\"]}}"), true);
        std::string blob;
        EQUALS(writer.Build(&key, blob), true);

        std::string zip, error;
        EQUALS(Framework::Utils::Package::Open(blob, &key, zip, error), true);
        EQUALS(vfs.MountMemory(std::move(zip), "ut_broken.zip", "/resources/ut_broken", error), true);

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = Framework::Utils::Vfs::kResourceMountRoot;
        config.isClient      = true;

        Framework::Scripting::ResourceManager manager(&engine, config);
        UEQUALS(manager.DiscoverResources(), 1u);

        const auto result = manager.StartAll();
        EQUALS(static_cast<bool>(result), false);
        EQUALS(result.GetError().contains("ut_broken"), true);
        UEQUALS(result.GetValue().size(), 0u);
        EQUALS(manager.IsResourceRunning("ut_broken"), false);

        vfs.Unmount("ut_broken.zip");
        engine.Shutdown();
    });

    IT("resolves modules inside a mounted package", {
        // V8Engine cannot be Init()ed here (libnode owns the V8 platform in this binary), but the
        // virtual branch of ResolveModulePath touches no isolate, so the resolution the client
        // depends on is still exercised directly.
        auto &vfs = Framework::Utils::Vfs::Get();

        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);

        Framework::Utils::Package::Writer writer;
        EQUALS(writer.Add("package.json", "{\"name\":\"ut_resolve\"}"), true);
        EQUALS(writer.Add("dist/client.js", "require('./helper.js');"), true);
        EQUALS(writer.Add("dist/helper.js", "module.exports = 1;"), true);
        EQUALS(writer.Add("lib/index.js", "module.exports = 2;"), true);
        std::string blob;
        EQUALS(writer.Build(&key, blob), true);

        std::string zip, error;
        EQUALS(Framework::Utils::Package::Open(blob, &key, zip, error), true);
        EQUALS(vfs.MountMemory(std::move(zip), "ut_resolve.zip", "/resources/ut_resolve", error), true);

        Framework::Scripting::V8Engine engine;
        engine.SetModuleRootPath(Framework::Utils::Vfs::kResourceMountRoot);

        // Relative require() between two files in the package.
        STREQUALS(engine.ResolveModulePath("./helper.js", "/resources/ut_resolve/dist").c_str(), "/resources/ut_resolve/dist/helper.js");

        // Extension inferred, and a directory resolving to index.js.
        STREQUALS(engine.ResolveModulePath("./helper", "/resources/ut_resolve/dist").c_str(), "/resources/ut_resolve/dist/helper.js");
        STREQUALS(engine.ResolveModulePath("../lib", "/resources/ut_resolve/dist").c_str(), "/resources/ut_resolve/lib/index.js");

        // Absolute virtual specifier.
        STREQUALS(engine.ResolveModulePath("/resources/ut_resolve/dist/helper.js", "/resources/ut_resolve/dist").c_str(), "/resources/ut_resolve/dist/helper.js");

        // Missing file resolves to nothing rather than a bogus path.
        STREQUALS(engine.ResolveModulePath("./missing.js", "/resources/ut_resolve/dist").c_str(), "");

        // Climbing out of the module root must be refused, not clamped.
        STREQUALS(engine.ResolveModulePath("../../../evil.js", "/resources/ut_resolve/dist").c_str(), "");
        STREQUALS(engine.ResolveModulePath("../../ut_resolve/dist/helper.js", "/resources/ut_resolve/dist").c_str(), "/resources/ut_resolve/dist/helper.js");

        vfs.Unmount("ut_resolve.zip");
    });

    IT("attributes a packaged script to its resource", {
        // Timer ownership, exports and error reporting all key off this.
        auto &vfs = Framework::Utils::Vfs::Get();

        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);

        Framework::Utils::Package::Writer writer;
        EQUALS(writer.Add("package.json", "{\"name\":\"ut_attr\",\"version\":\"1.0.0\",\"mafiahub\":{\"client\":\"client.js\"}}"), true);
        EQUALS(writer.Add("client.js", "globalThis.x = 1;"), true);
        std::string blob;
        EQUALS(writer.Build(&key, blob), true);

        std::string zip, error;
        EQUALS(Framework::Utils::Package::Open(blob, &key, zip, error), true);
        EQUALS(vfs.MountMemory(std::move(zip), "ut_attr.zip", "/resources/ut_attr", error), true);

        Framework::Scripting::NodeEngine engine;
        EQUALS(engine.Init(), Framework::Scripting::ScriptingError::SCRIPTING_NONE);

        Framework::Scripting::ResourceManagerConfig config;
        config.resourcesPath = Framework::Utils::Vfs::kResourceMountRoot;
        config.isClient      = true;

        Framework::Scripting::ResourceManager manager(&engine, config);
        UEQUALS(manager.DiscoverResources(), 1u);

        STREQUALS(manager.GetResourceNameFromScriptPath("/resources/ut_attr/client.js").c_str(), "ut_attr");
        STREQUALS(manager.GetResourceNameFromScriptPath("/resources/ut_attr/deep/nested.js").c_str(), "ut_attr");
        STREQUALS(manager.GetResourceNameFromScriptPath("/resources/other/client.js").c_str(), "");
        STREQUALS(manager.GetResourceNameFromScriptPath("/resources/ut_attr").c_str(), "");
        STREQUALS(manager.GetResourceNameFromScriptPath("C:\\somewhere\\else\\client.js").c_str(), "");

        vfs.Unmount("ut_attr.zip");
        engine.Shutdown();
    });

    IT("treats files as additive to the declared scripts", {
        // Scripts and package.json ship regardless, so a manifest need not repeat them in files.
        const auto root = std::filesystem::temp_directory_path() / "fwpak_ut_additive";
        std::filesystem::remove_all(root);
        writeFile(root / "package.json", "{\"name\":\"demo\"}");
        writeFile(root / "client" / "main.js", "client bytes");
        writeFile(root / "client" / "ui" / "index.html", "<h1>ui</h1>");
        writeFile(root / "server" / "main.js", "SECRET server bytes");

        bool ok = false;
        const auto key = Framework::Utils::Crypto::GenerateKey(&ok);
        EQUALS(ok, true);

        const auto packageWith = [&](const char *glob, Framework::Scripting::PackagedResource &out) {
            nlohmann::json manifestJson = {
                {"name", "demo"},
                {"version", "1.0.0"},
                {"mafiahub", {{"server", "server/main.js"}, {"client", "client/main.js"}, {"clientFiles", nlohmann::json::array({glob})}}},
            };
            Framework::Scripting::PackageManifest manifest;
            if (!manifest.ParseJson(manifestJson)) {
                return false;
            }
            std::string error;
            return Framework::Scripting::ResourcePackager::Package("demo", root.string(), manifest, &key, out, error);
        };

        Framework::Scripting::PackagedResource lean;
        EQUALS(packageWith("client/ui/**", lean), true);

        // Also covering the script's own directory.
        Framework::Scripting::PackagedResource redundant;
        EQUALS(packageWith("client/**", redundant), true);

        // Same three files, byte-identical: nothing was counted twice.
        UEQUALS(lean.fileCount, 3u);
        UEQUALS(redundant.fileCount, 3u);
        STREQUALS(lean.sha256.c_str(), redundant.sha256.c_str());

        // Neither ships the server bundle.
        EQUALS(!lean.blob.contains("SECRET"), true);

        std::filesystem::remove_all(root);
    });

    IT("normalizes virtual paths and refuses escapes", {
        STREQUALS(Framework::Utils::Vfs::NormalizeVirtual("/resources/demo/./a.js").c_str(), "/resources/demo/a.js");
        STREQUALS(Framework::Utils::Vfs::NormalizeVirtual("/resources/demo/sub/../a.js").c_str(), "/resources/demo/a.js");
        STREQUALS(Framework::Utils::Vfs::NormalizeVirtual("/resources//demo///a.js").c_str(), "/resources/demo/a.js");
        STREQUALS(Framework::Utils::Vfs::NormalizeVirtual("resources\\demo\\a.js").c_str(), "/resources/demo/a.js");

        // Climbing past the virtual root must fail rather than clamp.
        EQUALS(Framework::Utils::Vfs::NormalizeVirtual("/../evil.js").empty(), true);
        EQUALS(Framework::Utils::Vfs::NormalizeVirtual("/resources/../../evil.js").empty(), true);

        EQUALS(Framework::Utils::Vfs::IsVirtualPath("/resources/demo"), true);
        EQUALS(Framework::Utils::Vfs::IsVirtualPath("/resources"), true);
        EQUALS(Framework::Utils::Vfs::IsVirtualPath("/resourcesevil/x"), false);
        EQUALS(Framework::Utils::Vfs::IsVirtualPath("C:\\Users\\x\\cache\\demo"), false);
        EQUALS(Framework::Utils::Vfs::IsVirtualPath("/home/user/resources/demo"), false);

        STREQUALS(Framework::Utils::Vfs::ResourcePath("demo").c_str(), "/resources/demo");
    });
})
