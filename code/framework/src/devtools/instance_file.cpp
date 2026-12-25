/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "instance_file.h"

#include "devtools_log.h"
#include "text.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <string>
#include <system_error>

#ifdef _WIN32
#include <utils/safe_win32.h>

#include <memory>

#include <aclapi.h>
#include <process.h>
#include <sddl.h>
#else
#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace Framework::Devtools {
    namespace {
#ifndef _WIN32
        // A real directory (no symlink) that is ours and closed to everybody else.
        bool MakePrivate(const std::filesystem::path &directory) {
            struct stat status {};
            if (::lstat(directory.c_str(), &status) != 0) {
                Log()->error("Cannot read '{}': {}", directory.string(), std::strerror(errno));
                return false;
            }
            if (!S_ISDIR(status.st_mode) || status.st_uid != ::geteuid()) {
                Log()->error("'{}' is not a directory of this user's; devtools will not write their token there", directory.string());
                return false;
            }
            if ((status.st_mode & 077) != 0 && ::chmod(directory.c_str(), 0700) != 0) {
                Log()->error("Cannot close '{}' to other users: {}", directory.string(), std::strerror(errno));
                return false;
            }
            return true;
        }

        bool WriteNew(const std::filesystem::path &path, const std::string &text) {
            ::unlink(path.c_str()); // left by a process that had our pid
            const int file = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
            if (file < 0) {
                return false;
            }
            size_t written = 0;
            while (written < text.size()) {
                const ssize_t count = ::write(file, text.data() + written, text.size() - written);
                if (count < 0 && errno == EINTR) {
                    continue;
                }
                if (count <= 0) {
                    break;
                }
                written += static_cast<size_t>(count);
            }
            return ::close(file) == 0 && written == text.size();
        }
#else
        struct LocalMemory {
            void operator()(void *memory) const {
                ::LocalFree(memory);
            }
        };
        using Descriptor = std::unique_ptr<void, LocalMemory>;

        // Full access for this user and the system, for nobody else, and nothing inherited from the directory
        // above: FW_DEV_DIR may name one that others read. Null when Windows refuses to say who we are.
        Descriptor OwnerOnly() {
            HANDLE token = nullptr;
            if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token)) {
                return nullptr;
            }
            alignas(TOKEN_USER) std::byte user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
            DWORD size       = 0;
            const bool known = ::GetTokenInformation(token, TokenUser, user, sizeof(user), &size) != 0;
            ::CloseHandle(token);
            wchar_t *text = nullptr;
            if (!known || !::ConvertSidToStringSidW(reinterpret_cast<const TOKEN_USER *>(user)->User.Sid, &text)) {
                return nullptr;
            }
            const std::unique_ptr<wchar_t, LocalMemory> sid(text);
            const std::wstring rules = L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;" + std::wstring(sid.get()) + L")";
            void *descriptor         = nullptr;
            if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(rules.c_str(), SDDL_REVISION_1, &descriptor, nullptr)) {
                return nullptr;
            }
            return Descriptor(descriptor);
        }

        bool MakePrivate(const std::filesystem::path &directory) {
            const Descriptor descriptor = OwnerOnly();
            BOOL present                = FALSE;
            BOOL defaulted              = FALSE;
            PACL rules                  = nullptr;
            DWORD error                 = ERROR_ACCESS_DENIED;
            if (descriptor && ::GetSecurityDescriptorDacl(descriptor.get(), &present, &rules, &defaulted) && present) {
                std::wstring name = directory.wstring();
                error             = ::SetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr, nullptr, rules, nullptr);
            }
            if (error != ERROR_SUCCESS) {
                Log()->error("Cannot close '{}' to other users: {}", directory.string(), std::system_category().message(static_cast<int>(error)));
                return false;
            }
            return true;
        }

        // Closed to others from its creation: there is no moment at which they could open it.
        bool WriteNew(const std::filesystem::path &path, const std::string &text) {
            const Descriptor descriptor = OwnerOnly();
            if (!descriptor) {
                return false;
            }
            SECURITY_ATTRIBUTES attributes {sizeof(SECURITY_ATTRIBUTES), descriptor.get(), FALSE};
            ::DeleteFileW(path.c_str()); // left by a process that had our pid
            const HANDLE file = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, &attributes, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) {
                return false;
            }
            DWORD written     = 0;
            const bool stored = ::WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) != 0 && written == text.size();
            return ::CloseHandle(file) != 0 && stored;
        }
#endif
    } // namespace

    int64_t ProcessId() {
#ifdef _WIN32
        return ::_getpid();
#else
        return ::getpid();
#endif
    }

    std::filesystem::path InstancesDirectory() {
        std::error_code error;
        const char *configured = std::getenv("FW_DEV_DIR");
        const auto base        = configured != nullptr && *configured != '\0' ? std::filesystem::path(configured) : std::filesystem::temp_directory_path(error);
        return error ? std::filesystem::path() : base / "fwdev" / "instances";
    }

    bool InstanceFile::Write(const InstanceInfo &info) {
        Remove();
        std::error_code error;
        const std::filesystem::path directory = InstancesDirectory();
        if (directory.empty()) {
            Log()->error("There is no temporary directory to announce the devtools in; set FW_DEV_DIR");
            return false;
        }
        std::filesystem::create_directories(directory, error);
        if (error) {
            Log()->error("Cannot create '{}': {}", directory.string(), error.message());
            return false;
        }
        if (!MakePrivate(directory.parent_path()) || !MakePrivate(directory)) {
            return false;
        }

        const nlohmann::json document {{"pid", ProcessId()}, {"role", info.role}, {"name", info.name}, {"port", info.port}, {"token", info.token}, {"startedAt", UtcText(std::chrono::system_clock::now())}};
        const std::filesystem::path path = directory / (std::to_string(ProcessId()) + ".json");
        // Renamed into place, so the gateway never reads half a file.
        std::filesystem::path temporary = path;
        temporary += ".tmp";
        const bool written = WriteNew(temporary, ToText(document));
        if (written) {
            std::filesystem::rename(temporary, path, error);
        }
        if (!written || error) {
            Log()->error("Cannot write '{}'", path.string());
            std::filesystem::remove(temporary, error);
            return false;
        }
        _path = path;
        return true;
    }

    void InstanceFile::Remove() {
        if (_path.empty()) {
            return;
        }
        std::error_code error;
        std::filesystem::remove(_path, error);
        _path.clear();
    }
} // namespace Framework::Devtools
