/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "manifest.h"

#include "utils/string_utils.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ranges>

namespace Framework::External::Epic {
    std::string GetManifestsDir() {
        std::string base = "C:\\ProgramData";
        if (const char *pd = std::getenv("PROGRAMDATA"); pd && *pd) {
            base = pd;
        }
        return base + "\\Epic\\EpicGamesLauncher\\Data\\Manifests";
    }

    std::string GetInstallationsLog() {
        std::string base;
        if (const char *local = std::getenv("LOCALAPPDATA"); local && *local) {
            base = local;
        }
        return base.empty() ? std::string {} : base + "\\com.epicgames.eglv2\\installations.jsonl";
    }

    // installations.jsonl is append-only: a header line, then one record per change of an install, so the
    // last record of an installationId is its state. A record still downloading has "complete": false, an
    // uninstall writes "deleted": true, and an add-on installed into a game carries "parentInstallationId".
    std::vector<InstalledApp> EnumerateLoggedInstalls() {
        std::vector<InstalledApp> apps;
        const auto path = GetInstallationsLog();
        if (path.empty()) {
            return apps;
        }
        std::ifstream f(path, std::ios::binary);
        if (!f) {
            return apps;
        }
        std::vector<std::pair<std::string, InstalledApp>> latest;
        std::string line;
        while (std::getline(f, line)) {
            try {
                const auto doc = nlohmann::json::parse(line);
                if (!doc.is_object() || !doc.contains("installationId")) {
                    continue;
                }
                const auto id = doc.value("installationId", std::string {});
                InstalledApp app;
                if (doc.value("complete", false) && !doc.value("deleted", false) && doc.value("parentInstallationId", nlohmann::json {}).is_null()) {
                    app.appName          = doc.value("artifactId", std::string {});
                    app.installLocation  = doc.value("dir", std::string {});
                    app.launchExecutable = doc.value("launchExecutable", std::string {});
                    app.catalogNamespace = doc.value("namespace", std::string {});
                    app.catalogItemId    = doc.value("itemId", std::string {});
                }
                const auto it = std::ranges::find(latest, id, &std::pair<std::string, InstalledApp>::first);
                if (it != latest.end()) {
                    it->second = std::move(app);
                }
                else {
                    latest.emplace_back(id, std::move(app));
                }
            }
            catch (const std::exception &) {
                continue; // skip a bad line
            }
        }
        for (auto &[id, app] : latest) {
            std::error_code ec;
            if (app.IsValid() && std::filesystem::is_directory(Utils::StringUtils::Utf8ToWide(app.installLocation), ec)) {
                apps.push_back(std::move(app));
            }
        }
        return apps;
    }

    ManifestsDirStatus EnsureManifestsDir() {
        const std::filesystem::path dir = GetManifestsDir();

        std::error_code ec;
        if (std::filesystem::is_directory(dir, ec)) {
            return ManifestsDirStatus::Present;
        }
        // Only a confirmed-absent data dir means Epic isn't installed; one we can't inspect is a failure.
        const auto parent = std::filesystem::status(dir.parent_path(), ec);
        if (parent.type() == std::filesystem::file_type::not_found) {
            return ManifestsDirStatus::NoLauncher;
        }
        if (!std::filesystem::is_directory(parent)) {
            return ManifestsDirStatus::CreateFailed;
        }
        return std::filesystem::create_directory(dir, ec) ? ManifestsDirStatus::Created : ManifestsDirStatus::CreateFailed;
    }

    std::vector<InstalledApp> EnumerateInstalledApps() {
        std::vector<InstalledApp> apps;

        // The dir holds an .item for every installed Epic title, so one malformed manifest must
        // not sink the scan: iterate with the non-throwing (ec) overloads, and try/catch each
        // parse — nlohmann::value() throws on a wrong-typed key or a non-object document.
        std::error_code ec;
        std::filesystem::directory_iterator it(GetManifestsDir(), ec);
        for (const std::filesystem::directory_iterator end; it != end; it.increment(ec)) {
            if (ec) {
                break;
            }
            const std::filesystem::directory_entry &entry = *it;

            std::error_code entryEc;
            if (!entry.is_regular_file(entryEc) || entry.path().extension() != ".item") {
                continue;
            }

            try {
                std::ifstream f(entry.path(), std::ios::binary);
                if (!f) {
                    continue;
                }

                nlohmann::json doc;
                f >> doc;

                InstalledApp app;
                app.appName          = doc.value("AppName", std::string {});
                app.displayName      = doc.value("DisplayName", std::string {});
                app.installLocation  = doc.value("InstallLocation", std::string {});
                app.launchExecutable = doc.value("LaunchExecutable", std::string {});
                app.catalogNamespace = doc.value("CatalogNamespace", std::string {});
                app.catalogItemId    = doc.value("CatalogItemId", std::string {});

                if (app.IsValid()) {
                    apps.push_back(std::move(app));
                }
            }
            catch (const std::exception &) {
                continue; // skip a bad manifest
            }
        }

        // A title the old launcher also recorded keeps its .item entry.
        for (auto &logged : EnumerateLoggedInstalls()) {
            if (std::ranges::none_of(apps, [&](const InstalledApp &app) {
                    return app.appName == logged.appName;
                })) {
                apps.push_back(std::move(logged));
            }
        }
        return apps;
    }

    InstalledApp FindInstalledApp(const std::string &exeFileName, const std::string &appName) {
        // Strip the directory off both sides: the manifest's launch exe is install-root-relative,
        // and exeFileName isn't guaranteed bare elsewhere in the launcher.
        const std::string wantExe = Utils::StringUtils::ToLower(Utils::StringUtils::FileName(exeFileName));
        const auto apps           = EnumerateInstalledApps();

        const auto it = std::ranges::find_if(apps, [&](const InstalledApp &app) {
            if (!appName.empty()) {
                return app.appName == appName;
            }
            return !wantExe.empty() && Utils::StringUtils::ToLower(Utils::StringUtils::FileName(app.launchExecutable)) == wantExe;
        });
        return it != apps.end() ? *it : InstalledApp {};
    }
} // namespace Framework::External::Epic
