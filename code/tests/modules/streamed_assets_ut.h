/*
 * MafiaHub OSS license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "integrations/server/asset_file_server.h"
#include "integrations/server/asset_paks/asset_pak_builder.h"
#include "networking/rpc/server_resources.h"
#include "utils/crypto.h"
#include "utils/path.h"
#include "utils/streamed_assets/pak_archive.h"
#include "utils/streamed_assets/policy.h"
#include "utils/streamed_assets/transfer.h"

#include <mafianet/bit_stream.h>

#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// Asset paks: a resource's lane folders built into plain ZIPs an engine mounts, staged beside its
// .fwpak and announced in its ResourceInfo. A test policy stands in for a mod's. The HTTP transfer is
// tested in asset_http_ut.h.
namespace StreamedAssetsTest {
    class TestPolicy: public Framework::Utils::StreamedAssets::Policy {
      public:
        const std::vector<std::string> &GetLanes() const override {
            static const std::vector<std::string> lanes = {"stream"};
            return lanes;
        }

        bool NormalizeEntry(std::string_view lane, std::string_view, std::string_view raw, std::string &out, std::string &reason) const override {
            if (lane != "stream" || raw.empty() || raw.contains("..") || raw.contains("forbidden")) {
                reason = "refused";
                return false;
            }
            out.clear();
            for (const char c : raw) {
                out.push_back(c == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
            }
            return true;
        }

        bool PrefersStore(std::string_view normalized) const override {
            return normalized.size() > 4 && normalized.substr(normalized.size() - 4) == ".bin";
        }
    };

    // Accepts what TestPolicy refuses, so a test can write a pak the strict policy must then refuse.
    class LenientPolicy final: public TestPolicy {
      public:
        bool NormalizeEntry(std::string_view, std::string_view, std::string_view raw, std::string &out, std::string &) const override {
            out.assign(raw);
            return true;
        }
    };

    inline std::filesystem::path Scratch(const char *name) {
        const std::filesystem::path path = std::filesystem::temp_directory_path() / name;
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
        return path;
    }

    inline void WriteBytes(const std::filesystem::path &path, std::size_t size, unsigned seed) {
        std::filesystem::create_directories(path.parent_path());
        std::mt19937 random(seed);
        std::string bytes(size, '\0');
        for (char &c : bytes) {
            c = static_cast<char>(random());
        }
        std::ofstream(path, std::ios::binary) << bytes;
    }
} // namespace StreamedAssetsTest

MODULE(streamed_assets, {
    IT("keeps every lane blocking unless a policy says otherwise", {
        StreamedAssetsTest::TestPolicy policy;
        EQUALS(policy.LaneMayDefer("stream"), false);
    });

    IT("writes deterministic paks the validator accepts and lists with CRCs", {
        StreamedAssetsTest::TestPolicy policy;
        const auto root = StreamedAssetsTest::Scratch("fw_streamed_pak");
        StreamedAssetsTest::WriteBytes(root / "a.txt", 5000, 1);
        StreamedAssetsTest::WriteBytes(root / "b.bin", 3000, 2);
        std::string error;
        const std::vector<Framework::Utils::StreamedAssets::PakSourceEntry> entries = {{"b.bin", (root / "b.bin").string()}, {"a.txt", (root / "a.txt").string()}};
        EQUALS(Framework::Utils::StreamedAssets::PakArchive::Write((root / "one.pak").string(), entries, policy, error), true);
        EQUALS(Framework::Utils::StreamedAssets::PakArchive::Write((root / "two.pak").string(), {entries[1], entries[0]}, policy, error), true);
        EQUALS(Framework::Utils::Crypto::Sha256FileHex((root / "one.pak").string()) == Framework::Utils::Crypto::Sha256FileHex((root / "two.pak").string()), true);

        std::vector<Framework::Utils::StreamedAssets::PakEntry> listed;
        EQUALS(Framework::Utils::StreamedAssets::PakArchive::Validate((root / "one.pak").string(), policy, "stream", "demo", listed, error), true);
        UEQUALS(listed.size(), 2u);
        EQUALS(listed[0].path == "a.txt" && listed[0].size == 5000 && listed[0].crc32 != 0, true);
        std::filesystem::remove_all(root);
    });

    IT("writes, validates and verifies a pak under a folder named outside ASCII", {
        // A Windows profile named in Cyrillic puts the client's asset cache under it. Paths are
        // UTF-8 strings; one read in the process code page names no file and the join fails.
        StreamedAssetsTest::TestPolicy policy;
        const auto base = StreamedAssetsTest::Scratch("fw_pak_utf8");
        const std::string root = Framework::Utils::PathToUtf8(base) + "/\xD0\x98\xD0\xB2\xD0\xB0\xD0\xBD Cl\xC3\xA9ment"; // "Иван Clément"
        std::filesystem::create_directories(Framework::Utils::PathFromUtf8(root));
        EQUALS(std::filesystem::is_directory(base / std::u8string(u8"Иван Clément")), true);
        StreamedAssetsTest::WriteBytes(Framework::Utils::PathFromUtf8(root + "/a.txt"), 5000, 1);

        const std::string pak = root + "/demo.stream.pak";
        std::string error;
        EQUALS(Framework::Utils::StreamedAssets::PakArchive::Write(pak, {{"a.txt", root + "/a.txt"}}, policy, error), true);
        std::vector<Framework::Utils::StreamedAssets::PakEntry> listed;
        EQUALS(Framework::Utils::StreamedAssets::PakArchive::Validate(pak, policy, "stream", "demo", listed, error), true);
        UEQUALS(listed.size(), 1u);
        std::vector<std::uint64_t> offsets;
        EQUALS(Framework::Utils::StreamedAssets::PakArchive::EntryOffsets(pak, offsets), true);

        const std::string sha256 = Framework::Utils::Crypto::Sha256FileHex(pak);
        UEQUALS(sha256.size(), 64u);
        EQUALS(Framework::Utils::StreamedAssets::HashFileChunks(pak).empty(), false);
        Framework::Utils::StreamedAssets::WriteVerifiedNote(pak, sha256);
        EQUALS(Framework::Utils::StreamedAssets::IsVerified(pak, sha256), true);

        std::FILE *file = Framework::Utils::OpenFileUtf8(pak, "rb");
        EQUALS(file != nullptr, true);
        if (file) {
            std::fclose(file);
        }
        std::filesystem::remove_all(base);
    });

    IT("finds no refused pak among valid ones", {
        StreamedAssetsTest::TestPolicy policy;
        const auto root = StreamedAssetsTest::Scratch("fw_pak_refused_none");
        StreamedAssetsTest::WriteBytes(root / "a.txt", 500, 1);
        StreamedAssetsTest::WriteBytes(root / "b.txt", 600, 2);
        std::string error;
        EQUALS(Framework::Utils::StreamedAssets::PakArchive::Write((root / "one.pak").string(), {{"a.txt", (root / "a.txt").string()}}, policy, error), true);
        EQUALS(Framework::Utils::StreamedAssets::PakArchive::Write((root / "two.pak").string(), {{"b.txt", (root / "b.txt").string()}}, policy, error), true);
        std::vector<std::string> errors;
        const auto refused = Framework::Utils::StreamedAssets::PakArchive::FindRefused({{(root / "one.pak").string(), "demo", "stream"}, {(root / "two.pak").string(), "demo", "stream"}}, policy, errors);
        UEQUALS(refused.size(), 0u);
        UEQUALS(errors.size(), 0u);
        std::filesystem::remove_all(root);
    });

    IT("refuses a pak announced under a lane the policy does not declare", {
        StreamedAssetsTest::TestPolicy policy;
        const auto root = StreamedAssetsTest::Scratch("fw_pak_refused_lane");
        StreamedAssetsTest::WriteBytes(root / "a.txt", 500, 1);
        std::string error;
        EQUALS(Framework::Utils::StreamedAssets::PakArchive::Write((root / "one.pak").string(), {{"a.txt", (root / "a.txt").string()}}, policy, error), true);
        std::vector<std::string> errors;
        const auto refused = Framework::Utils::StreamedAssets::PakArchive::FindRefused({{(root / "one.pak").string(), "demo", "notalane"}}, policy, errors);
        UEQUALS(refused.size(), 1u);
        EQUALS(refused[0], 0u);
        UEQUALS(errors.size(), 1u);
        EQUALS(errors[0].contains("notalane"), true);
        std::filesystem::remove_all(root);
    });

    IT("refuses a pak whose entries the lane does not accept", {
        StreamedAssetsTest::TestPolicy policy;
        StreamedAssetsTest::LenientPolicy lenient;
        const auto root = StreamedAssetsTest::Scratch("fw_pak_refused_entries");
        StreamedAssetsTest::WriteBytes(root / "a.txt", 500, 1);
        std::string error;
        EQUALS(Framework::Utils::StreamedAssets::PakArchive::Write((root / "bad.pak").string(), {{"forbidden/a.txt", (root / "a.txt").string()}}, lenient, error), true);
        std::vector<std::string> errors;
        const auto refused = Framework::Utils::StreamedAssets::PakArchive::FindRefused({{(root / "bad.pak").string(), "demo", "stream"}}, policy, errors);
        UEQUALS(refused.size(), 1u);
        EQUALS(refused[0], 0u);
        UEQUALS(errors.size(), 1u);
        std::filesystem::remove_all(root);
    });

    IT("refuses a file that is not a zip", {
        StreamedAssetsTest::TestPolicy policy;
        const auto root = StreamedAssetsTest::Scratch("fw_pak_refused_garbage");
        StreamedAssetsTest::WriteBytes(root / "junk.pak", 64, 3);
        std::vector<std::string> errors;
        const auto refused = Framework::Utils::StreamedAssets::PakArchive::FindRefused({{(root / "junk.pak").string(), "demo", "stream"}}, policy, errors);
        UEQUALS(refused.size(), 1u);
        EQUALS(refused[0], 0u);
        UEQUALS(errors.size(), 1u);
        std::filesystem::remove_all(root);
    });

    IT("reports refused paks by index, leaving valid ones out", {
        StreamedAssetsTest::TestPolicy policy;
        StreamedAssetsTest::LenientPolicy lenient;
        const auto root = StreamedAssetsTest::Scratch("fw_pak_refused_index");
        StreamedAssetsTest::WriteBytes(root / "a.txt", 500, 1);
        std::string error;
        EQUALS(Framework::Utils::StreamedAssets::PakArchive::Write((root / "ok1.pak").string(), {{"a.txt", (root / "a.txt").string()}}, policy, error), true);
        EQUALS(Framework::Utils::StreamedAssets::PakArchive::Write((root / "bad.pak").string(), {{"forbidden/a.txt", (root / "a.txt").string()}}, lenient, error), true);
        EQUALS(Framework::Utils::StreamedAssets::PakArchive::Write((root / "ok2.pak").string(), {{"b/a.txt", (root / "a.txt").string()}}, policy, error), true);
        std::vector<std::string> errors;
        const auto refused = Framework::Utils::StreamedAssets::PakArchive::FindRefused({{(root / "ok1.pak").string(), "demo", "stream"}, {(root / "bad.pak").string(), "demo", "stream"}, {(root / "ok2.pak").string(), "demo", "stream"}}, policy, errors);
        UEQUALS(refused.size(), 1u);
        EQUALS(refused[0], 1u);
        UEQUALS(errors.size(), 1u);
        std::filesystem::remove_all(root);
    });

    IT("cuts a pak at its entries so an edit leaves the pieces after it intact", {
        StreamedAssetsTest::TestPolicy policy;
        const auto root = StreamedAssetsTest::Scratch("fw_streamed_chunks");
        StreamedAssetsTest::WriteBytes(root / "a.bin", 1000, 1);
        StreamedAssetsTest::WriteBytes(root / "b.txt", 5000, 2);
        StreamedAssetsTest::WriteBytes(root / "b2.txt", 7000, 5);
        StreamedAssetsTest::WriteBytes(root / "big.bin", static_cast<std::size_t>(Framework::Utils::StreamedAssets::kChunkSize) + 1, 4);
        StreamedAssetsTest::WriteBytes(root / "c.bin", 3000, 3);
        std::string error;
        // The second entry changes between the two; the one after it and the long one move.
        EQUALS(Framework::Utils::StreamedAssets::PakArchive::Write((root / "v1.pak").string(), {{"a.bin", (root / "a.bin").string()}, {"b.txt", (root / "b.txt").string()}, {"big.bin", (root / "big.bin").string()}, {"c.bin", (root / "c.bin").string()}}, policy, error), true);
        EQUALS(Framework::Utils::StreamedAssets::PakArchive::Write((root / "v2.pak").string(), {{"a.bin", (root / "a.bin").string()}, {"b.txt", (root / "b2.txt").string()}, {"big.bin", (root / "big.bin").string()}, {"c.bin", (root / "c.bin").string()}}, policy, error), true);

        std::vector<std::uint64_t> offsets;
        EQUALS(Framework::Utils::StreamedAssets::PakArchive::EntryOffsets((root / "v2.pak").string(), offsets), true);
        UEQUALS(offsets.size(), 5u);
        EQUALS(offsets[0], 0ull);
        EQUALS(Framework::Utils::StreamedAssets::PakArchive::EntryOffsets((root / "a.bin").string(), offsets), false);

        // a, b, the long entry in two, c, the central directory.
        const auto v1 = Framework::Utils::StreamedAssets::HashFileChunks((root / "v1.pak").string());
        const auto v2 = Framework::Utils::StreamedAssets::HashFileChunks((root / "v2.pak").string());
        UEQUALS(v1.size(), 6u);
        UEQUALS(v2.size(), 6u);
        EQUALS(v2[0].sha256 == v1[0].sha256, true);
        EQUALS(v2[1].sha256 != v1[1].sha256, true);
        EQUALS(v2[2].length, Framework::Utils::StreamedAssets::kChunkSize);
        EQUALS(v2[2].sha256 == v1[2].sha256 && v2[2].offset != v1[2].offset, true);
        EQUALS(v2[3].sha256 == v1[3].sha256 && v2[3].length < 100, true);
        EQUALS(v2[4].sha256 == v1[4].sha256 && v2[4].offset != v1[4].offset, true);
        EQUALS(v2[5].sha256 != v1[5].sha256, true);
        EQUALS(v2[5].offset + v2[5].length, std::filesystem::file_size(root / "v2.pak"));
        // A file that is not a pak is cut every kChunkSize.
        UEQUALS(Framework::Utils::StreamedAssets::HashFileChunks((root / "big.bin").string()).size(), 2u);
        UEQUALS(Framework::Utils::StreamedAssets::HashFileChunks((root / "a.bin").string()).size(), 1u);
        std::filesystem::remove_all(root);
    });

    IT("stages a resource's lane as a pak named by its hash, and answers its entries", {
        const auto root    = StreamedAssetsTest::Scratch("fw_asset_pak_build");
        const auto staging = root / "staging";
        std::filesystem::create_directories(staging);
        StreamedAssetsTest::WriteBytes(root / "demo" / "stream" / "models" / "chair.bin", 4000, 3);
        StreamedAssetsTest::WriteBytes(root / "demo" / "stream" / "notes.txt", 600, 4);

        Framework::Integrations::Server::AssetPakBuilder builder;
        builder.Init(std::make_shared<StreamedAssetsTest::TestPolicy>(), staging);
        const auto paks = builder.Build("demo", root / "demo");
        UEQUALS(paks.size(), 1u);
        EQUALS(paks[0].lane == "stream" && paks[0].IsSane(), true);
        const auto path = builder.PathOf("demo", paks[0]);
        EQUALS(path.filename().string() == Framework::Utils::StreamedAssets::PakFileName("demo", "stream", paks[0].sha256), true);
        EQUALS(Framework::Utils::Crypto::Sha256FileHex(path.string()) == paks[0].sha256, true);
        UEQUALS(paks[0].size, static_cast<uint64_t>(std::filesystem::file_size(path)));
        EQUALS(builder.HasEntry("stream", "models/chair.bin"), true);
        EQUALS(builder.HasEntry("stream", "models/table.bin"), false);
        EQUALS(builder.HasEntry("other", "models/chair.bin"), false);

        builder.Forget("demo");
        EQUALS(builder.HasEntry("stream", "models/chair.bin"), false);
        std::filesystem::remove_all(root);
    });

    IT("reuses an unchanged lane, and replaces the pak of a changed one", {
        const auto root    = StreamedAssetsTest::Scratch("fw_asset_pak_reuse");
        const auto staging = root / "staging";
        std::filesystem::create_directories(staging);
        StreamedAssetsTest::WriteBytes(root / "demo" / "stream" / "a.bin", 4000, 5);

        Framework::Integrations::Server::AssetPakBuilder builder;
        builder.Init(std::make_shared<StreamedAssetsTest::TestPolicy>(), staging);
        const auto first = builder.Build("demo", root / "demo");
        UEQUALS(first.size(), 1u);
        const auto firstPath    = builder.PathOf("demo", first[0]);
        const auto firstWritten = std::filesystem::last_write_time(firstPath);

        const auto again = builder.Build("demo", root / "demo");
        UEQUALS(again.size(), 1u);
        EQUALS(again[0].sha256 == first[0].sha256, true);
        EQUALS(std::filesystem::last_write_time(firstPath) == firstWritten, true);

        // A same-size edit must change the timestamp fingerprint and replace the pak.
        const auto modified = std::filesystem::last_write_time(root / "demo" / "stream" / "a.bin");
        StreamedAssetsTest::WriteBytes(root / "demo" / "stream" / "a.bin", 4000, 6);
        std::filesystem::last_write_time(root / "demo" / "stream" / "a.bin", modified + std::chrono::seconds(2));
        const auto changed = builder.Build("demo", root / "demo");
        UEQUALS(changed.size(), 1u);
        EQUALS(changed[0].sha256 != first[0].sha256, true);
        EQUALS(std::filesystem::exists(builder.PathOf("demo", changed[0])), true);
        EQUALS(std::filesystem::exists(firstPath), false);
        std::filesystem::remove_all(root);
    });

    IT("prepares a changed lane on another thread while clients still fetch the pak it replaces", {
        const auto root    = StreamedAssetsTest::Scratch("fw_asset_pak_prepare");
        const auto staging = root / "staging";
        std::filesystem::create_directories(staging);
        StreamedAssetsTest::WriteBytes(root / "demo" / "stream" / "a.bin", 4000, 5);

        Framework::Integrations::Server::AssetPakBuilder builder;
        builder.Init(std::make_shared<StreamedAssetsTest::TestPolicy>(), staging);
        const auto first = builder.Build("demo", root / "demo");
        UEQUALS(first.size(), 1u);
        const auto firstPath = builder.PathOf("demo", first[0]);

        const auto modified = std::filesystem::last_write_time(root / "demo" / "stream" / "a.bin");
        StreamedAssetsTest::WriteBytes(root / "demo" / "stream" / "a.bin", 4000, 6);
        StreamedAssetsTest::WriteBytes(root / "demo" / "stream" / "b.bin", 300, 7);
        std::filesystem::last_write_time(root / "demo" / "stream" / "a.bin", modified + std::chrono::seconds(2));

        Framework::Integrations::Server::AssetPakBuilder::Prepared prepared;
        std::thread worker([&] {
            prepared = std::as_const(builder).Prepare("demo", root / "demo");
        });
        worker.join();

        // Nothing the server announces has changed yet: the old pak is still there and still what it answers for.
        EQUALS(std::filesystem::exists(firstPath), true);
        EQUALS(builder.HasEntry("stream", "b.bin"), false);

        const auto adopted = builder.Adopt("demo", std::move(prepared));
        UEQUALS(adopted.size(), 1u);
        EQUALS(adopted[0].sha256 != first[0].sha256, true);
        const auto newPath = builder.PathOf("demo", adopted[0]);
        EQUALS(std::filesystem::exists(newPath), true);
        EQUALS(std::filesystem::exists(firstPath), false);
        EQUALS(builder.HasEntry("stream", "b.bin"), true);
        // Its chunk list came with it, so publishing it does not hash the pak again on the tick thread.
        EQUALS(Framework::Integrations::Server::AssetFileServer::HasCurrentChunkList(newPath), true);
        std::filesystem::remove_all(root);
    });

    IT("keeps the pak of a lane prepared again without a change", {
        const auto root    = StreamedAssetsTest::Scratch("fw_asset_pak_prepare_same");
        const auto staging = root / "staging";
        std::filesystem::create_directories(staging);
        StreamedAssetsTest::WriteBytes(root / "demo" / "stream" / "a.bin", 4000, 5);

        Framework::Integrations::Server::AssetPakBuilder builder;
        builder.Init(std::make_shared<StreamedAssetsTest::TestPolicy>(), staging);
        const auto first     = builder.Build("demo", root / "demo");
        const auto firstPath = builder.PathOf("demo", first[0]);
        const auto adopted   = builder.Adopt("demo", builder.Prepare("demo", root / "demo"));
        UEQUALS(adopted.size(), 1u);
        EQUALS(adopted[0].sha256 == first[0].sha256, true);
        EQUALS(std::filesystem::exists(firstPath), true);
        std::filesystem::remove_all(root);
    });

    IT("tells a lane it could not build from a lane that ships nothing", {
        const auto root    = StreamedAssetsTest::Scratch("fw_asset_pak_failed");
        const auto staging = root / "staging";
        std::filesystem::create_directories(staging);
        StreamedAssetsTest::WriteBytes(root / "demo" / "stream" / "a.bin", 4000, 5);

        Framework::Integrations::Server::AssetPakBuilder builder;
        builder.Init(std::make_shared<StreamedAssetsTest::TestPolicy>(), staging);
        const auto first = builder.Build("demo", root / "demo");
        UEQUALS(first.size(), 1u);

        // The folder changes, and the staging directory cannot be written to when the pak is built (a file stands
        // where it was): an I/O failure, not a resource that stopped shipping the lane.
        const auto modified = std::filesystem::last_write_time(root / "demo" / "stream" / "a.bin");
        StreamedAssetsTest::WriteBytes(root / "demo" / "stream" / "a.bin", 4000, 6);
        std::filesystem::last_write_time(root / "demo" / "stream" / "a.bin", modified + std::chrono::seconds(2));
        std::filesystem::remove_all(staging);
        StreamedAssetsTest::WriteBytes(staging, 10, 1);
        const auto failed = builder.Prepare("demo", root / "demo");
        EQUALS(failed.Failed(), true);
        // What it built before is still what it answers for: nothing was adopted.
        EQUALS(builder.HasEntry("stream", "a.bin"), true);

        // A lane the policy refuses is not a failure: the resource ships nothing for it, on purpose.
        std::filesystem::remove(staging);
        std::filesystem::create_directories(staging);
        StreamedAssetsTest::WriteBytes(root / "other" / "stream" / "forbidden.bin", 100, 8);
        const auto refused = builder.Prepare("other", root / "other");
        EQUALS(refused.Failed(), false);
        // And neither is a resource with no lane folder at all.
        std::filesystem::create_directories(root / "plain");
        EQUALS(builder.Prepare("plain", root / "plain").Failed(), false);
        std::filesystem::remove_all(root);
    });

    IT("ships nothing for a lane that breaks the policy", {
        const auto root    = StreamedAssetsTest::Scratch("fw_asset_pak_refused");
        const auto staging = root / "staging";
        std::filesystem::create_directories(staging);
        StreamedAssetsTest::WriteBytes(root / "demo" / "stream" / "fine.bin", 100, 7);
        StreamedAssetsTest::WriteBytes(root / "demo" / "stream" / "forbidden.bin", 100, 8);

        Framework::Integrations::Server::AssetPakBuilder builder;
        builder.Init(std::make_shared<StreamedAssetsTest::TestPolicy>(), staging);
        UEQUALS(builder.Build("demo", root / "demo").size(), 0u);
        EQUALS(builder.HasEntry("stream", "fine.bin"), false);
        // An invalid resource name ships nothing either.
        StreamedAssetsTest::WriteBytes(root / "Bad Name" / "stream" / "fine.bin", 100, 9);
        UEQUALS(builder.Build("Bad Name", root / "Bad Name").size(), 0u);
        std::filesystem::remove_all(root);
    });

    IT("carries asset paks in the resource list", {
        Framework::Networking::RPC::ResourceInfo info;
        info.name        = "demo";
        info.version     = "1.0.0";
        info.packageHash = std::string(64, 'b');
        info.assetPaks.push_back({"stream", std::string(64, 'a'), 1234});
        info.assetPaks.push_back({"replace", std::string(64, 'c'), 99});

        MafiaNet::BitStream stream;
        info.Serialize(&stream, true);
        Framework::Networking::RPC::ResourceInfo read;
        read.Serialize(&stream, false);
        EQUALS(read.name == "demo" && read.packageHash == info.packageHash, true);
        UEQUALS(read.assetPaks.size(), 2u);
        EQUALS(read.assetPaks[0].lane == "stream" && read.assetPaks[0].sha256 == info.assetPaks[0].sha256 && read.assetPaks[0].size == 1234, true);
        EQUALS(read.assetPaks[1].IsSane(), true);

        Framework::Networking::RPC::AssetPakInfo bad {"stream", "short", 10};
        EQUALS(bad.IsSane(), false);
    });
})
