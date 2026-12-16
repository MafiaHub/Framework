/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2024, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "resource_packager.h"

#include <logging/logger.h>
#include <utils/package/package.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <set>

namespace Framework::Scripting {
    namespace {
        // What a scan cannot tell apart from a server bundle's own chunks and settings.
        const std::set<std::string> kCodeExtensions = {".js", ".mjs", ".cjs", ".json"};

        // What rebuilds the source a bundle was made from. A wildcard never ships these; a pattern
        // that names the file exactly does.
        const std::set<std::string> kSourceRecoveryExtensions = {".map", ".ts", ".tsx", ".mts", ".cts", ".jsx", ".tsbuildinfo"};

        // Beside stylesheets, the files a source map may be embedded in.
        const std::set<std::string> kScriptExtensions = {".js", ".mjs", ".cjs"};

        const std::set<std::string> kClientAssetExtensions = {
            ".js",
            ".mjs",
            ".cjs",
            ".json",
            ".html",
            ".htm",
            ".css",
            ".png",
            ".jpg",
            ".jpeg",
            ".gif",
            ".svg",
            ".webp",
            ".ico",
            ".ttf",
            ".otf",
            ".woff",
            ".woff2",
            ".patch",
            ".txt",
            ".md",
        };

        std::string ToLower(std::string value) {
            std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return value;
        }

        std::string ToRelativePosix(const std::filesystem::path &path, const std::filesystem::path &root) {
            std::error_code ec;
            auto relative = std::filesystem::relative(path, root, ec);
            if (ec) {
                return {};
            }
            std::string out = relative.generic_string();
            if (out.rfind("..", 0) == 0) {
                return {};
            }
            return out;
        }

        bool MatchGlobAt(const std::string &pattern, size_t p, const std::string &path, size_t s) {
            while (p < pattern.size()) {
                const char c = pattern[p];

                if (c == '*') {
                    const bool doubleStar = (p + 1 < pattern.size() && pattern[p + 1] == '*');
                    size_t next           = p + (doubleStar ? 2 : 1);
                    // "a/**/b" must also match "a/b".
                    if (doubleStar && next < pattern.size() && pattern[next] == '/') {
                        ++next;
                    }

                    for (size_t k = s; k <= path.size(); ++k) {
                        if (MatchGlobAt(pattern, next, path, k)) {
                            return true;
                        }
                        if (!doubleStar && k < path.size() && path[k] == '/') {
                            break;
                        }
                    }
                    return false;
                }

                if (s >= path.size()) {
                    return false;
                }
                if (c == '?') {
                    if (path[s] == '/') {
                        return false;
                    }
                }
                else if (c != path[s]) {
                    return false;
                }
                ++p;
                ++s;
            }
            return s == path.size();
        }

        bool HasWildcard(const std::string &pattern) {
            return pattern.find_first_of("*?") != std::string::npos;
        }

        // Removes every comment that embeds a source map as a data: URL, the original sources with
        // it. Only one that opens its line: the same text inside code is code. A reference to a map
        // file stays, it names a file and nothing more.
        void StripInlineSourceMaps(std::string &contents, bool stylesheet) {
            static const std::string kUrl = " sourceMappingURL=data:";
            size_t from                   = 0;
            while ((from = contents.find(kUrl, from)) != std::string::npos) {
                // "//#" or the older "//@" for a script, "/*#" for a stylesheet.
                const bool opened = from >= 3 && contents[from - 3] == '/' && (stylesheet ? contents[from - 2] == '*' && contents[from - 1] == '#' : contents[from - 2] == '/' && (contents[from - 1] == '#' || contents[from - 1] == '@'));
                size_t lineStart  = opened ? from - 3 : from;
                while (opened && lineStart > 0 && (contents[lineStart - 1] == ' ' || contents[lineStart - 1] == '\t')) {
                    --lineStart;
                }
                if (!opened || (lineStart > 0 && contents[lineStart - 1] != '\n')) {
                    from += kUrl.size();
                    continue;
                }

                size_t end = contents.find('\n', from);
                if (stylesheet) {
                    const size_t close = contents.find("*/", from);
                    if (close == std::string::npos) {
                        from += kUrl.size();
                        continue;
                    }
                    end = contents.find('\n', close);
                }
                end = end == std::string::npos ? contents.size() : end + 1;
                contents.erase(lineStart, end - lineStart);
                from = lineStart;
            }
        }

        bool ReadFile(const std::filesystem::path &path, std::string &out) {
            std::ifstream file(path, std::ios::binary | std::ios::ate);
            if (!file.is_open()) {
                return false;
            }
            const auto size = file.tellg();
            if (size < 0) {
                return false;
            }
            file.seekg(0, std::ios::beg);
            out.resize(static_cast<size_t>(size));
            if (size > 0) {
                file.read(out.data(), size);
                if (file.fail() || file.gcount() != size) {
                    out.clear();
                    return false;
                }
            }
            return true;
        }
    } // namespace

    bool ResourcePackager::IsClientAssetExtension(const std::string &extension) {
        return kClientAssetExtensions.contains(ToLower(extension));
    }

    bool ResourcePackager::MatchGlob(const std::string &pattern, const std::string &path) {
        return MatchGlobAt(pattern, 0, path, 0);
    }

    bool ResourcePackager::StripServerOnlyDependencies(const std::string &packageJson, const std::set<std::string> &serverOnlyResources, std::string &out) {
        if (serverOnlyResources.empty()) {
            return false;
        }

        // Ordered, so the rewrite keeps the author's key order and the container stays deterministic.
        nlohmann::ordered_json json = nlohmann::ordered_json::parse(packageJson, nullptr, false);
        if (json.is_discarded() || !json.is_object()) {
            return false;
        }
        const auto mafiahub = json.find("mafiahub");
        if (mafiahub == json.end() || !mafiahub->is_object()) {
            return false;
        }
        const auto deps = mafiahub->find("resourceDependencies");
        if (deps == mafiahub->end() || !deps->is_array()) {
            return false;
        }

        // Both declaration forms: a bare name, or an object carrying it.
        const auto isServerOnly = [&serverOnlyResources](const nlohmann::ordered_json &dep) {
            if (dep.is_string()) {
                return serverOnlyResources.contains(dep.get<std::string>());
            }
            if (dep.is_object()) {
                const auto name = dep.find("name");
                return name != dep.end() && name->is_string() && serverOnlyResources.contains(name->get<std::string>());
            }
            return false;
        };

        const auto before = deps->size();
        deps->erase(std::remove_if(deps->begin(), deps->end(), isServerOnly), deps->end());
        if (deps->size() == before) {
            return false;
        }

        out = json.dump(4);
        return true;
    }

    bool ResourcePackager::Package(const std::string &resourceName, const std::string &resourcePath, const PackageManifest &manifest, const Utils::Crypto::Key *key, PackagedResource &out, std::string &outError, const std::set<std::string> &serverOnlyResources) {
        const auto &config = manifest.GetMafiaHubConfig();
        if (!config.HasClientContent()) {
            outError = "resource has no client scripts";
            return false;
        }

        const std::filesystem::path root = std::filesystem::path(resourcePath);
        std::error_code ec;
        if (!std::filesystem::exists(root, ec) || ec) {
            outError = "resource directory does not exist";
            return false;
        }

        // Ordered, so the container stays byte-identical across rebuilds.
        std::set<std::string> selected;

        if (std::filesystem::exists(root / "package.json", ec)) {
            selected.insert("package.json");
        }

        // One spelling per file, the one the directory walks below produce: "./dist/a.js" and
        // "dist/a.js" are the same script.
        const auto normalize = [](const std::string &script) {
            return std::filesystem::path(script).lexically_normal().generic_string();
        };

        for (const auto &script : config.GetShippedPaths()) {
            const std::string relative = normalize(script);
            if (!std::filesystem::exists(root / relative, ec)) {
                outError = "script '" + relative + "' does not exist";
                return false;
            }
            selected.insert(relative);
        }

        // What only the server runs never ships, whatever a glob or the scan below reaches. A script
        // declared for the client too is not the server's alone.
        std::set<std::string> excluded;
        for (const auto &script : config.serverScripts) {
            const std::string relative = normalize(script);
            if (selected.contains(relative)) {
                continue;
            }
            excluded.insert(relative);
            excluded.insert(relative + ".map");
        }

        if (!config.files.empty()) {
            for (const auto &entry : std::filesystem::recursive_directory_iterator(root, std::filesystem::directory_options::skip_permission_denied, ec)) {
                if (ec) {
                    break;
                }
                if (!entry.is_regular_file(ec) || ec) {
                    continue;
                }
                const std::string relative = ToRelativePosix(entry.path(), root);
                if (relative.empty()) {
                    continue;
                }
                const bool recoversSource   = kSourceRecoveryExtensions.contains(ToLower(entry.path().extension().string()));
                const std::string *heldBack = nullptr;
                for (const auto &pattern : config.files) {
                    if (!MatchGlob(pattern, relative)) {
                        continue;
                    }
                    if (excluded.contains(relative)) {
                        Logging::GetLogger(FRAMEWORK_INNER_SCRIPTING)->warn("Resource '{}': mafiahub.files pattern '{}' matches '{}', which belongs to a server script; not shipping it", resourceName, pattern, relative);
                        heldBack = nullptr;
                        break;
                    }
                    if (recoversSource && HasWildcard(pattern)) {
                        // A later pattern may still name it.
                        heldBack = &pattern;
                        continue;
                    }
                    selected.insert(relative);
                    heldBack = nullptr;
                    break;
                }
                if (heldBack) {
                    Logging::GetLogger(FRAMEWORK_INNER_SCRIPTING)
                        ->warn("Resource '{}': not shipping '{}', which mafiahub.files pattern '{}' matches: it would give clients the original source. Name the file exactly in mafiahub.files to ship it.", resourceName, relative, *heldBack);
                }
            }
        }
        else {
            const std::set<std::string> declared = selected;
            std::set<std::filesystem::path> scanned;
            for (const auto &script : config.GetShippedPaths()) {
                const auto dir = (root / normalize(script)).parent_path();
                if (dir == root || !std::filesystem::exists(dir, ec)) {
                    continue;
                }
                if (!scanned.insert(dir).second) {
                    continue;
                }

                Logging::GetLogger(FRAMEWORK_INNER_SCRIPTING)->warn("Resource '{}' declares no mafiahub.files; scanning '{}'. Declare files to control exactly what reaches clients.", resourceName, dir.generic_string());

                // A server script in here means its chunks may be too, and nothing marks them as such.
                const std::string dirPrefix  = ToRelativePosix(dir, root) + "/";
                const bool holdsServerScript = std::ranges::any_of(excluded, [&dirPrefix](const std::string &path) {
                    return path.starts_with(dirPrefix);
                });

                for (const auto &entry : std::filesystem::recursive_directory_iterator(dir, std::filesystem::directory_options::skip_permission_denied, ec)) {
                    if (ec) {
                        break;
                    }
                    if (!entry.is_regular_file(ec) || ec) {
                        continue;
                    }
                    if (!IsClientAssetExtension(entry.path().extension().string())) {
                        continue;
                    }
                    const std::string relative = ToRelativePosix(entry.path(), root);
                    if (relative.empty() || excluded.contains(relative)) {
                        continue;
                    }
                    if (holdsServerScript && !declared.contains(relative) && kCodeExtensions.contains(ToLower(entry.path().extension().string()))) {
                        outError = "'" + relative + "' sits in a directory a server script lives in and no mafiahub.files says whether clients may have it; declare mafiahub.files";
                        return false;
                    }
                    selected.insert(relative);
                }
            }
        }

        Utils::Package::Writer writer;
        for (const auto &relative : selected) {
            std::string contents;
            if (!ReadFile(root / relative, contents)) {
                Logging::GetLogger(FRAMEWORK_INNER_SCRIPTING)->warn("Resource '{}': could not read '{}'; skipping", resourceName, relative);
                continue;
            }
            const std::string extension = ToLower(std::filesystem::path(relative).extension().string());
            if (kScriptExtensions.contains(extension) || extension == ".css") {
                StripInlineSourceMaps(contents, extension == ".css");
            }
            if (relative == "package.json") {
                std::string stripped;
                if (StripServerOnlyDependencies(contents, serverOnlyResources, stripped)) {
                    Logging::GetLogger(FRAMEWORK_INNER_SCRIPTING)->debug("Resource '{}': dropped dependencies on server-only resources from the client manifest", resourceName);
                    contents = std::move(stripped);
                }
            }
            writer.Add(relative, std::move(contents));
        }

        if (writer.GetEntryCount() == 0) {
            outError = "no client files selected";
            return false;
        }

        if (!writer.Build(key, out.blob)) {
            outError = "failed to build the container";
            return false;
        }

        out.name      = resourceName;
        out.sha256    = Utils::Crypto::Sha256Hex(out.blob);
        out.fileCount = writer.GetEntryCount();
        return true;
    }
} // namespace Framework::Scripting
