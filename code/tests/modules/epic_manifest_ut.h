/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#pragma once

#include "external/epic/manifest.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <process.h>
#include <string>

MODULE(epic_manifest, {
    // GetManifestsDir resolves under %PROGRAMDATA%, so point that at a scratch folder of this run's own.
    const char *previous           = std::getenv("PROGRAMDATA");
    const std::string savedProgram = previous ? previous : "";
    const auto programData         = std::filesystem::temp_directory_path() / ("fw_epic_manifest_ut_" + std::to_string(_getpid()));
    const auto launcherData        = programData / "Epic" / "EpicGamesLauncher" / "Data";
    std::filesystem::remove_all(programData);
    std::filesystem::create_directories(programData);
    _putenv_s("PROGRAMDATA", programData.string().c_str());

    IT("leaves no manifests folder behind when Epic isn't installed", {
        EQUALS(Framework::External::Epic::EnsureManifestsDir() == Framework::External::Epic::ManifestsDirStatus::NoLauncher, true);
        EQUALS(std::filesystem::exists(launcherData), false);
    });

    IT("reports a failure when Epic's data folder isn't a folder", {
        std::filesystem::create_directories(launcherData.parent_path());
        std::ofstream(launcherData).put('x');
        EQUALS(Framework::External::Epic::EnsureManifestsDir() == Framework::External::Epic::ManifestsDirStatus::CreateFailed, true);
        std::filesystem::remove(launcherData);
    });

    IT("creates the manifests folder the Epic launcher dropped", {
        std::filesystem::create_directories(launcherData);
        EQUALS(Framework::External::Epic::EnsureManifestsDir() == Framework::External::Epic::ManifestsDirStatus::Created, true);
        EQUALS(std::filesystem::is_directory(Framework::External::Epic::GetManifestsDir()), true);
        EQUALS(Framework::External::Epic::EnsureManifestsDir() == Framework::External::Epic::ManifestsDirStatus::Present, true);
    });

    IT("finds a title the eglv2 launcher logged, by its last complete record", {
        // Restored on every exit, an EQUALS failure's break included, before the module deletes the folder.
        struct LocalAppDataRestore {
            std::string saved;
            ~LocalAppDataRestore() {
                _putenv_s("LOCALAPPDATA", saved.c_str());
            }
        };
        const char *previousLocal = std::getenv("LOCALAPPDATA");
        const LocalAppDataRestore restoreLocal {previousLocal ? previousLocal : ""};
        const auto localAppData = programData / "Local";
        const auto install      = programData / "Games" / "Title";
        std::filesystem::create_directories(localAppData / "com.epicgames.eglv2");
        std::filesystem::create_directories(install);
        _putenv_s("LOCALAPPDATA", localAppData.string().c_str());

        // The log is UTF-8; a temp folder outside the code page must not make dump() throw.
        const auto installU8 = install.u8string();
        const std::string installUtf8(installU8.begin(), installU8.end());
        nlohmann::json record = {{"installationId", "ID1"}, {"complete", false}, {"dir", installUtf8}, {"artifactId", "app1"}, {"namespace", "ns1"}, {"itemId", "item1"}, {"launchExecutable", "Title.exe"}};
        std::ofstream log(Framework::External::Epic::GetInstallationsLog(), std::ios::binary);
        log << R"({"version":1,"entries":0})" << '\n' << record.dump() << '\n' << "not json" << '\n';
        log.flush();
        EQUALS(Framework::External::Epic::FindInstalledApp("Title.exe").IsValid(), false);

        record["complete"]             = true;
        record["parentInstallationId"] = nullptr;
        nlohmann::json addOn           = record;
        addOn["installationId"]        = "ID2";
        addOn["artifactId"]            = "addon1";
        addOn["parentInstallationId"]  = "ID1";
        log << record.dump() << '\n' << addOn.dump() << '\n';
        log.flush();
        const auto app = Framework::External::Epic::FindInstalledApp("", "app1");
        EQUALS(app.installLocation, installUtf8);
        EQUALS(app.catalogNamespace, std::string("ns1"));
        EQUALS(app.catalogItemId, std::string("item1"));
        EQUALS(Framework::External::Epic::FindInstalledApp("C:\\x\\title.EXE").appName, std::string("app1"));
        EQUALS(Framework::External::Epic::FindInstalledApp("", "addon1").IsValid(), false);

        record["deleted"] = true;
        log << record.dump() << '\n';
        log.close();
        EQUALS(Framework::External::Epic::FindInstalledApp("", "app1").IsValid(), false);

        record.erase("deleted");
        std::ofstream(Framework::External::Epic::GetInstallationsLog(), std::ios::binary | std::ios::app) << record.dump() << '\n';
        EQUALS(Framework::External::Epic::FindInstalledApp("", "app1").IsValid(), true);

        std::filesystem::remove_all(install);
        EQUALS(Framework::External::Epic::FindInstalledApp("", "app1").IsValid(), false);
    });

    _putenv_s("PROGRAMDATA", savedProgram.c_str());
    std::filesystem::remove_all(programData);
});
