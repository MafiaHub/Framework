/*
 * MafiaHub OSS license
 * Copyright (c) 2021-2023, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE file in the source repository for information regarding licensing.
 */

#include "safe_win32.h"
#include "path.h"

#ifdef WIN32
#include <ShlObj.h>
#include <Shlwapi.h>
#else
#include <climits>
#include <cstdlib>
#include <libgen.h>
#include <limits.h>
#include <string.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#endif

namespace Framework::Utils {
    std::filesystem::path PathFromUtf8(std::string_view utf8) {
        return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
    }

    std::string PathToUtf8(const std::filesystem::path &path) {
        const std::u8string utf8 = path.u8string();
        return std::string(utf8.begin(), utf8.end());
    }

    std::FILE *OpenFileUtf8(std::string_view utf8, const char *mode) {
#ifdef WIN32
        const std::wstring wideMode(mode, mode + std::char_traits<char>::length(mode));
        return _wfopen(PathFromUtf8(utf8).c_str(), wideMode.c_str());
#else
        return std::fopen(std::string(utf8).c_str(), mode);
#endif
    }

    std::string PathForNarrowApi(std::string_view utf8) {
        const auto isAscii = [](std::string_view text) {
            for (const char c : text) {
                if (static_cast<unsigned char>(c) >= 0x80) {
                    return false;
                }
            }
            return true;
        };
        if (isAscii(utf8)) {
            return std::string(utf8);
        }
#ifdef WIN32
        const std::filesystem::path path = PathFromUtf8(utf8);
        const DWORD length               = GetShortPathNameW(path.c_str(), nullptr, 0);
        if (length == 0) {
            return {};
        }
        std::wstring shortPath(length, L'\0');
        shortPath.resize(GetShortPathNameW(path.c_str(), shortPath.data(), length));
        const std::string result = PathToUtf8(shortPath);
        return isAscii(result) ? result : std::string {};
#else
        return std::string(utf8);
#endif
    }

    std::wstring GetAbsolutePathW(const std::wstring &relative) {
#ifdef WIN32
        static wchar_t executable_path[MAX_PATH] = {'\0'};

        if (executable_path[0] == '\0') {
            wchar_t buf[MAX_PATH];
            GetModuleFileNameW(nullptr, buf, MAX_PATH);
            _wsplitpath(buf, &executable_path[0], &executable_path[_MAX_DRIVE - 1], nullptr, nullptr);
        }

        wchar_t buf[MAX_PATH];
        lstrcpyW(buf, std::filesystem::path(relative).is_absolute() ? L"" : executable_path);
        lstrcatW(buf, relative.c_str());

        wchar_t final_buf[MAX_PATH] = {'\0'};
        PathCanonicalizeW(final_buf, buf);
        return final_buf;
#else
        // On Linux/Mac, use the ASCII version and convert
        std::string relativeA(relative.begin(), relative.end());
        std::string resultA = GetAbsolutePathA(relativeA);
        return std::wstring(resultA.begin(), resultA.end());
#endif
    }

    std::string GetAbsolutePathA(std::string_view relative) {
#ifdef WIN32
        static char executable_path[MAX_PATH] = {'\0'};

        if (executable_path[0] == '\0') {
            char buf[MAX_PATH];
            GetModuleFileNameA(nullptr, buf, MAX_PATH);
            _splitpath(buf, &executable_path[0], &executable_path[_MAX_DRIVE - 1], nullptr, nullptr);
        }

        char buf[MAX_PATH];
        strcpy(buf, PathFromUtf8(relative).is_absolute() ? "" : executable_path);
        std::string relStr(relative);
        strcat(buf, relStr.c_str());

        char final_buf[MAX_PATH] = {'\0'};
        PathCanonicalizeA(final_buf, buf);
        return final_buf;
#else
        static char executable_path[PATH_MAX] = {'\0'};

        if (executable_path[0] == '\0') {
            char buf[PATH_MAX];

#if defined(__APPLE__) || defined(__linux__)
            ssize_t count = readlink("/proc/self/exe", buf, PATH_MAX);
            if (count == -1) {
// On macOS, try an alternative approach
#if defined(__APPLE__)
                uint32_t bufsize = PATH_MAX;
                if (_NSGetExecutablePath(buf, &bufsize) != 0) {
                    return "";
                }
                // Get the real path if it's a symbolic link
                char resolvedPath[PATH_MAX];
                if (realpath(buf, resolvedPath) != nullptr) {
                    strcpy(buf, resolvedPath);
                }
#else
                return "";
#endif
            }
            else {
                buf[count] = '\0';
            }
#endif

            // Get directory part of the path
            char *dir = dirname(buf);
            strcpy(executable_path, dir);
            strcat(executable_path, "/");
        }

        char combined_path[PATH_MAX];
        strcpy(combined_path, PathFromUtf8(relative).is_absolute() ? "" : executable_path);
        std::string relStr(relative);
        strcat(combined_path, relStr.c_str());

        // Canonicalize path (resolve "..", ".", etc.)
        char final_path[PATH_MAX];
        if (realpath(combined_path, final_path) != nullptr) {
            return final_path;
        }

        return combined_path; // If realpath fails, return the combined path
#endif
    }

    std::wstring GetAppDataPathW() {
#ifdef WIN32
        wchar_t path[MAX_PATH];
        if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_APPDATA, NULL, 0, path))) {
            return std::wstring(path);
        }
        return std::wstring();
#else
        // On non-Windows platforms, return an empty string or implement equivalent
        return std::wstring();
#endif
    }

    std::string GetAppDataPathA() {
#ifdef WIN32
        const std::wstring path = GetAppDataPathW();
        return path.empty() ? std::string() : PathToUtf8(path);
#else
        // On non-Windows platforms, typically use $HOME/.config or $XDG_CONFIG_HOME
        const char *configDir = getenv("XDG_CONFIG_HOME");
        if (configDir) {
            return std::string(configDir);
        }

        const char *homeDir = getenv("HOME");
        if (homeDir) {
            return std::string(homeDir) + "/.config";
        }

        return std::string();
#endif
    }

#ifdef WIN32
    namespace {
        // Framework is a STATIC library, so this address lies inside the consuming module. A null
        // handle must not reach GetModuleFileName, which reads it as the process executable.
        const int g_moduleAnchor = 0;

        HMODULE OwningModule() {
            HMODULE self = nullptr;
            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&g_moduleAnchor), &self);
            return self;
        }
    } // namespace
#endif

    std::wstring GetModuleDirW() {
#ifdef WIN32
        const HMODULE self     = OwningModule();
        wchar_t path[MAX_PATH] = {};
        const DWORD length     = self ? GetModuleFileNameW(self, path, MAX_PATH) : 0;
        if (length == 0 || length >= MAX_PATH) {
            return {};
        }
        const std::wstring full(path, length);
        const auto separator = full.find_last_of(L"/\\");
        return separator == std::wstring::npos ? std::wstring {} : full.substr(0, separator);
#else
        return {};
#endif
    }

    std::string GetModuleDirA() {
#ifdef WIN32
        const HMODULE self  = OwningModule();
        char path[MAX_PATH] = {};
        const DWORD length  = self ? GetModuleFileNameA(self, path, MAX_PATH) : 0;
        if (length == 0 || length >= MAX_PATH) {
            return {};
        }
        const std::string full(path, length);
        const auto separator = full.find_last_of("/\\");
        return separator == std::string::npos ? std::string {} : full.substr(0, separator);
#else
        return {};
#endif
    }

    std::wstring GetFileExtensionW(const std::wstring &path) {
        if (path.empty()) {
            return std::wstring();
        }

        size_t pos = path.find_last_of(L'.');
        if (pos == std::wstring::npos || pos == 0 || pos == path.length() - 1) {
            return std::wstring(); // No extension found or only dot at the beginning/end
        }

        // Check if the last dot is actually part of a directory/filename
        size_t lastSlash = path.find_last_of(L"/\\");
        if (lastSlash != std::wstring::npos && lastSlash > pos) {
            return std::wstring(); // Dot is in a directory component
        }

        return path.substr(pos); // Include the dot in the extension
    }

    std::string GetFileExtensionA(std::string_view path) {
        if (path.empty()) {
            return std::string();
        }

        size_t pos = path.find_last_of('.');
        if (pos == std::string_view::npos || pos == 0 || pos == path.length() - 1) {
            return std::string(); // No extension found or only dot at the beginning/end
        }

        // Check if the last dot is actually part of a directory/filename
        size_t lastSlash = path.find_last_of("/\\");
        if (lastSlash != std::string_view::npos && lastSlash > pos) {
            return std::string(); // Dot is in a directory component
        }

        return std::string(path.substr(pos)); // Include the dot in the extension
    }
} // namespace Framework::Utils
