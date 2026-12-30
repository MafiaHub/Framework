/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "client_package.h"

#include "asset_file_server.h"

#include <scripting/resource/resource_packager.h>
#include <utils/package/package.h>
#include <utils/path.h>

#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace Framework::Integrations::Server {
    namespace {
        // A rename, or a copy where the platform refuses one (Windows, while something holds either file
        // open). A container's name carries its hash, so what is written over is a damaged copy, never the
        // bytes a client was told to fetch.
        bool Replace(const std::filesystem::path &from, const std::filesystem::path &to, std::string &error) {
            std::error_code code;
            std::filesystem::rename(from, to, code);
            if (!code) {
                return true;
            }
            error = "could not move '" + from.string() + "' to '" + to.string() + "': " + code.message();
            // Read whole before the target is opened: a source that cannot be read leaves the target as it was.
            std::string bytes;
            {
                std::ifstream in(from, std::ios::binary);
                if (!in) {
                    return false;
                }
                bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
                if (in.bad()) {
                    return false;
                }
            }
            {
                std::ofstream out(to, std::ios::binary | std::ios::trunc);
                out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
                if (!out.good()) {
                    error += "; it could not be written over either";
                    return false;
                }
            }
            std::filesystem::remove(from, code);
            return true;
        }

        // Whether |file| is a container of |resource|: `<resource>.<16 hex>.fwpak`, or the `<resource>.fwpak`
        // of servers that named them without the hash.
        bool IsContainerOf(const std::string &file, const std::string &resource) {
            const std::string extension = Utils::Package::kExtension;
            if (file == resource + extension) {
                return true;
            }
            if (file.size() != resource.size() + 1 + 16 + extension.size() || !file.starts_with(resource + ".") || !file.ends_with(extension)) {
                return false;
            }
            return file.substr(resource.size() + 1, 16).find_first_not_of("0123456789abcdef") == std::string::npos;
        }

        // Windows keeps one a download still has open; the next commit of the resource removes it.
        void RemoveEarlier(const ClientPackage &package) {
            std::error_code code;
            std::vector<std::filesystem::path> earlier;
            for (const auto &entry : std::filesystem::directory_iterator(package.served.parent_path(), code)) {
                if (entry.path().filename() != package.served.filename() && IsContainerOf(entry.path().filename().string(), package.name)) {
                    earlier.push_back(entry.path());
                }
            }
            for (const std::filesystem::path &path : earlier) {
                std::filesystem::remove(path, code);
                std::filesystem::remove(AssetFileServer::ChunkListPath(path), code);
            }
        }
    } // namespace

    ClientPackage BuildClientPackage(const ClientPackageRequest &request) {
        ClientPackage package;
        package.name = request.name;

        Scripting::PackagedResource packaged;
        if (!Scripting::ResourcePackager::Package(request.name, request.path, request.manifest, &request.key, packaged, package.error, request.serverOnlyResources)) {
            if (package.error.empty()) {
                package.error = "packaging failed";
            }
            return package;
        }
        package.sha256    = packaged.sha256;
        package.size      = packaged.blob.size();
        package.fileCount = packaged.fileCount;
        package.served    = request.stagingDir / Utils::Package::ServedFileName(request.name, packaged.sha256);

        std::error_code code;
        if (std::filesystem::exists(package.served, code) && !code && Utils::Crypto::ConstantTimeEquals(Utils::Crypto::Sha256FileHex(Utils::PathToUtf8(package.served)), packaged.sha256)) {
            // The same bytes are served already; only a missing chunk list is made up for.
            if (!AssetFileServer::HasCurrentChunkList(package.served)) {
                AssetFileServer::WriteChunkList(package.served, AssetFileServer::ChunkListPath(package.served));
            }
            package.built = true;
            return package;
        }

        const std::filesystem::path pending = package.served.string() + "." + std::to_string(request.build) + ".next";
        {
            std::ofstream out(pending, std::ios::binary | std::ios::trunc);
            out.write(packaged.blob.data(), static_cast<std::streamsize>(packaged.blob.size()));
            if (!out.good()) {
                package.error = "could not write '" + pending.string() + "'";
                out.close();
                std::filesystem::remove(pending, code);
                return package;
            }
        }
        // Without it the package is still served: publishing makes the list then, on the tick thread.
        AssetFileServer::WriteChunkList(pending, AssetFileServer::ChunkListPath(pending));
        package.pending = pending;
        package.built   = true;
        return package;
    }

    bool CommitClientPackage(ClientPackage &package) {
        if (!package.built) {
            return false;
        }
        if (package.pending.empty()) {
            RemoveEarlier(package);
            return true;
        }
        const std::filesystem::path pendingList = AssetFileServer::ChunkListPath(package.pending);
        if (!Replace(package.pending, package.served, package.error)) {
            return false;
        }
        package.error.clear();
        std::error_code code;
        std::string listError; // a list that could not be moved is written again when it is served
        const std::filesystem::path servedList = AssetFileServer::ChunkListPath(package.served);
        if (std::filesystem::exists(pendingList, code) && Replace(pendingList, servedList, listError)) {
            // Never older than the file it describes, whichever way the two got here.
            std::filesystem::last_write_time(servedList, std::filesystem::file_time_type::clock::now(), code);
        }
        package.pending.clear();
        RemoveEarlier(package);
        return true;
    }

    void DiscardClientPackage(ClientPackage &package) {
        if (package.pending.empty()) {
            return;
        }
        std::error_code code;
        std::filesystem::remove(AssetFileServer::ChunkListPath(package.pending), code);
        std::filesystem::remove(package.pending, code);
        package.pending.clear();
    }
} // namespace Framework::Integrations::Server
