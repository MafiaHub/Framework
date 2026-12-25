/*
 * MafiaHub source-available license
 * Copyright (c) 2026, MafiaHub. All rights reserved.
 *
 * This file comes from MafiaHub, hosted at https://github.com/MafiaHub/Framework.
 * See LICENSE.txt file in the source repository for information regarding licensing.
 */

#include "owner_only_file.h"

#ifdef _WIN32
#include <utils/safe_win32.h>

#include <cstddef>
#include <memory>
#include <string>

#include <aclapi.h>
#include <sddl.h>
#else
#include <cerrno>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace Framework::Utils {
#ifdef _WIN32
    namespace {
        struct LocalMemory {
            void operator()(void *memory) const {
                ::LocalFree(memory);
            }
        };
        using Descriptor = std::unique_ptr<void, LocalMemory>;

        // Full access for this user and the system, for nobody else, and nothing inherited from the directory above.
        // The user by SID rather than as the file's owner: an elevated run makes Administrators the owner, and the
        // same user's next, unelevated run could not read what it wrote. Null when Windows refuses to say who we are.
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
    } // namespace

    bool WriteOwnerOnlyFile(const std::filesystem::path &path, std::string_view contents) {
        const Descriptor descriptor = OwnerOnly();
        if (!descriptor) {
            return false;
        }
        SECURITY_ATTRIBUTES attributes {sizeof(SECURITY_ATTRIBUTES), descriptor.get(), FALSE};
        const HANDLE file = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, &attributes, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            return false;
        }
        DWORD written     = 0;
        const bool stored = ::WriteFile(file, contents.data(), static_cast<DWORD>(contents.size()), &written, nullptr) != 0 && written == contents.size() && ::FlushFileBuffers(file) != 0;
        return ::CloseHandle(file) != 0 && stored;
    }

    std::error_code MakeDirectoryOwnerOnly(const std::filesystem::path &directory) {
        const Descriptor descriptor = OwnerOnly();
        BOOL present                = FALSE;
        BOOL defaulted              = FALSE;
        PACL rules                  = nullptr;
        DWORD error                 = ERROR_ACCESS_DENIED;
        if (descriptor && ::GetSecurityDescriptorDacl(descriptor.get(), &present, &rules, &defaulted) && present) {
            std::wstring name = directory.wstring();
            error             = ::SetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr, nullptr, rules, nullptr);
        }
        return {static_cast<int>(error), std::system_category()};
    }
#else
    bool WriteOwnerOnlyFile(const std::filesystem::path &path, std::string_view contents) {
        const int file = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (file < 0) {
            return false;
        }
        size_t done = 0;
        while (done < contents.size()) {
            const ssize_t written = ::write(file, contents.data() + done, contents.size() - done);
            if (written < 0 && errno == EINTR) {
                continue;
            }
            if (written <= 0) {
                break;
            }
            done += static_cast<size_t>(written);
        }
        const bool stored = done == contents.size() && ::fsync(file) == 0;
        return ::close(file) == 0 && stored;
    }

    std::error_code MakeDirectoryOwnerOnly(const std::filesystem::path &directory) {
        struct stat status {};
        if (::lstat(directory.c_str(), &status) != 0) {
            return {errno, std::generic_category()};
        }
        if (!S_ISDIR(status.st_mode)) {
            return std::make_error_code(std::errc::not_a_directory);
        }
        if (status.st_uid != ::geteuid()) {
            return std::make_error_code(std::errc::operation_not_permitted);
        }
        if ((status.st_mode & 077) != 0 && ::chmod(directory.c_str(), 0700) != 0) {
            return {errno, std::generic_category()};
        }
        return {};
    }
#endif
} // namespace Framework::Utils
