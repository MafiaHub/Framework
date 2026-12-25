set(BUILD_SHARED_LIBS CACHE BOOL OFF)
set(BUILD_SAMPLES CACHE BOOL OFF)

# Silence warnings for the trees that are still vendored in-tree. vcpkg-provided packages arrive as
# prebuilt archives and never reach the compiler here.
file(GLOB VENDOR_DIRS RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/*")
foreach(vendor_dir ${VENDOR_DIRS})
    # vcpkg's own checkout is a tool, not a compiled dependency, and recursing it costs seconds.
    if(IS_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/${vendor_dir}" AND NOT vendor_dir STREQUAL "vcpkg")
        file(GLOB_RECURSE VENDOR_FILES "${CMAKE_CURRENT_SOURCE_DIR}/${vendor_dir}/*.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/${vendor_dir}/*.c" "${CMAKE_CURRENT_SOURCE_DIR}/${vendor_dir}/*.h" "${CMAKE_CURRENT_SOURCE_DIR}/${vendor_dir}/*.hpp")
        set_source_files_properties(${VENDOR_FILES} PROPERTIES COMPILE_FLAGS "-w")
    endif()
endforeach()

# ---------------------------------------------------------------------------
# vcpkg-provided packages (see vcpkg.json). Versions are pinned by the manifest
# baseline, not by a directory drop.
# ---------------------------------------------------------------------------

# find_package imports are scoped to this directory by default, and the consumers live under code/
# (a sibling). This is the same problem the MafiaNet block below solves with IMPORTED_GLOBAL, but
# that property cannot be set on the ALIAS targets several of these configs define.
if(CMAKE_VERSION VERSION_LESS 3.24)
    message(FATAL_ERROR "CMake 3.24 or newer is required (CMAKE_FIND_PACKAGE_TARGETS_GLOBAL)")
endif()
set(CMAKE_FIND_PACKAGE_TARGETS_GLOBAL ON)

find_package(OpenSSL REQUIRED)
find_package(CURL CONFIG REQUIRED)
find_package(glm CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(nlohmann_json_schema_validator CONFIG REQUIRED)
find_package(fmt CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)
find_package(cppfs CONFIG REQUIRED)
find_package(miniz CONFIG REQUIRED)
find_package(cxxopts CONFIG REQUIRED)
find_package(function2 CONFIG REQUIRED)
# Header-only, and only utils/task_scheduler.cpp includes it: the Framework targets take its include
# directory privately, so the SDK neither ships nor asks a project for it.
find_package(asio CONFIG REQUIRED)
get_target_property(FW_ASIO_INCLUDE_DIR asio::asio INTERFACE_INCLUDE_DIRECTORIES)
set(FW_ASIO_INCLUDE_DIR "${FW_ASIO_INCLUDE_DIR}" CACHE INTERNAL "Standalone Asio headers")
find_package(sentry CONFIG REQUIRED)
# The jitter buffer voice plays through (voice/client/speaker_stream.h). The port has no CMake
# package; cmake/FindSpeexDSP.cmake names what it installs, and ships with the SDK's modules.
list(APPEND CMAKE_MODULE_PATH "${Framework_SOURCE_DIR}/cmake")
find_package(SpeexDSP MODULE REQUIRED)

# The crashpad backend launches this helper out-of-process, so it has to sit next to the binaries.
# The vendored drop staged it from a POST_BUILD; the port puts it under tools/.
set(_sentry_crashpad "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/tools/sentry-native/crashpad_handler${CMAKE_EXECUTABLE_SUFFIX}")
if(EXISTS "${_sentry_crashpad}")
    file(COPY "${_sentry_crashpad}" DESTINATION "${CMAKE_BINARY_DIR}/bin")
    fw_sdk_runtime(COMMON "${_sentry_crashpad}")
else()
    message(WARNING "sentry-native crashpad_handler not found at ${_sentry_crashpad}; crash reports will not be captured")
endif()

if(WIN32)
    find_package(imgui CONFIG REQUIRED)
    # The DX backends import from these system libs (the DX12 one calls CreateDXGIFactory1 /
    # D3D12SerializeRootSignature since ImGui 1.92) and the port does not declare them. On the
    # target's interface so consumers link them after imgui, which the MSVC linker requires.
    target_link_libraries(imgui::imgui INTERFACE d3d9 d3d11 d3d12 dxgi)

    find_package(directxtk CONFIG REQUIRED)
    find_package(minhook CONFIG REQUIRED)
    find_package(stackwalker CONFIG REQUIRED)
endif()

# ---------------------------------------------------------------------------
# Still vendored in-tree
# ---------------------------------------------------------------------------

# MafiaNet (networking) - precompiled release archive, neither vendored nor
# built from source.
#
# MafiaNet's release pipeline publishes per-platform archives (linux-x86_64,
# windows-x86/x64, macos-x86_64/arm64) containing the static library, the
# bundled Opus/RNNoise static libs RakVoice needs, all public headers, and the
# MafiaNet CMake package.
#
# The pin (version + per-archive SHA-256) lives in cmake/MafiaNetPin.cmake so
# the release tooling can watch that one path: the message-id enum is
# positional, so a bump can move the wire format.
include(MafiaNetPin)

if(WIN32)
    if(CMAKE_SIZEOF_VOID_P EQUAL 4)
        set(_mafianet_platform "windows-x86")
    else()
        set(_mafianet_platform "windows-x64")
    endif()
    set(_mafianet_ext "zip")
elseif(APPLE)
    if(CMAKE_OSX_ARCHITECTURES STREQUAL "x86_64"
       OR (NOT CMAKE_OSX_ARCHITECTURES AND CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64"))
        set(_mafianet_platform "macos-x86_64")
    elseif(CMAKE_OSX_ARCHITECTURES STREQUAL "arm64"
       OR (NOT CMAKE_OSX_ARCHITECTURES AND CMAKE_SYSTEM_PROCESSOR STREQUAL "arm64"))
        set(_mafianet_platform "macos-arm64")
    else()
        message(FATAL_ERROR "No precompiled MafiaNet archive for macOS architectures '${CMAKE_OSX_ARCHITECTURES}' (universal builds are not supported)")
    endif()
    set(_mafianet_ext "tar.gz")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64)$")
    set(_mafianet_platform "linux-x86_64")
    set(_mafianet_ext "tar.gz")
else()
    message(FATAL_ERROR "No precompiled MafiaNet archive for ${CMAKE_SYSTEM_NAME}/${CMAKE_SYSTEM_PROCESSOR}")
endif()

set(_mafianet_name "MafiaNet-${MAFIANET_PIN_VERSION}-${_mafianet_platform}")
set(_mafianet_root "${CMAKE_BINARY_DIR}/mafianet/${_mafianet_name}")

# A MafiaNet installed from a checkout (cmake --install, Release, the /MD runtime) instead of the
# pinned archive, for a change that spans both repositories. Its version still has to satisfy the
# pin, and whatever it is built from ships in the SDK, so never release with it set.
# -DFW_MAFIANET_ROOT wins; the environment variable is read afresh on every configure and never
# cached, so unsetting it goes back to the archive.
set(FW_MAFIANET_ROOT "" CACHE PATH "MafiaNet install prefix to use instead of the pinned archive")
set(_mafianet_override "${FW_MAFIANET_ROOT}")
if(NOT _mafianet_override)
    file(TO_CMAKE_PATH "$ENV{FW_MAFIANET_ROOT}" _mafianet_override)
endif()
if(_mafianet_override)
    if(NOT EXISTS "${_mafianet_override}/lib/cmake/MafiaNet/MafiaNetConfig.cmake")
        message(FATAL_ERROR "FW_MAFIANET_ROOT=${_mafianet_override} holds no MafiaNet package (lib/cmake/MafiaNet)")
    endif()
    message(WARNING "Building against the MafiaNet installed in ${_mafianet_override}, not the pinned ${MAFIANET_PIN_VERSION} archive")
    set(_mafianet_root "${_mafianet_override}")
endif()
# find_package caches where it found the package; switching between the archive and an install
# has to look again, or the build keeps the one it found first.
if(NOT MafiaNet_DIR STREQUAL "${_mafianet_root}/lib/cmake/MafiaNet")
    unset(MafiaNet_DIR CACHE)
endif()

if(NOT EXISTS "${_mafianet_root}/lib/cmake/MafiaNet/MafiaNetConfig.cmake")
    set(_mafianet_archive "${CMAKE_BINARY_DIR}/mafianet/${_mafianet_name}.${_mafianet_ext}")
    message(STATUS "Downloading precompiled MafiaNet ${MAFIANET_PIN_VERSION} (${_mafianet_platform})")
    # EXPECTED_HASH makes any failure fatal: a failed download, a repointed tag,
    # or a tampered archive all stop the configure here.
    file(DOWNLOAD
        "https://github.com/MafiaHub/MafiaNet/releases/download/v${MAFIANET_PIN_VERSION}/${_mafianet_name}.${_mafianet_ext}"
        "${_mafianet_archive}"
        EXPECTED_HASH SHA256=${MAFIANET_PIN_SHA256_${_mafianet_platform}}
        SHOW_PROGRESS
    )
    file(ARCHIVE_EXTRACT INPUT "${_mafianet_archive}" DESTINATION "${CMAKE_BINARY_DIR}/mafianet")
    file(REMOVE "${_mafianet_archive}")
endif()

# MafiaNet 1.0 encrypts every connection with libsodium, a dependency whoever links the static
# library has to link too. Its package config takes a `sodium` target the consumer already defines
# instead of searching the disk, so the one vcpkg builds (vcpkg.json, the /MD static triplet) is
# handed over under that name. Since 1.0.1 it falls back to vcpkg's unofficial-sodium by itself,
# but only after its bundled Findsodium (the release archives' flavour), which would pick a system
# libsodium (Homebrew, libsodium-dev) where there is one: the alias keeps it the pinned vcpkg build.
find_package(unofficial-sodium CONFIG REQUIRED)
if(NOT TARGET sodium)
    add_library(sodium INTERFACE IMPORTED GLOBAL)
    set_target_properties(sodium PROPERTIES INTERFACE_LINK_LIBRARIES unofficial-sodium::sodium)
endif()

# Flecs (v4.2) is a public dependency of MafiaNet 1.0 and ships in the same archive
# (MafiaNet::flecs_static, linked by MafiaNet::MafiaNetStatic): the Framework uses that one, never
# another copy, so the flecs::world it hands MafiaNet is the same type MafiaNet was compiled against.
find_package(MafiaNet ${MAFIANET_PIN_VERSION} CONFIG REQUIRED
    PATHS "${_mafianet_root}"
    NO_DEFAULT_PATH
)

# Two per-target fixups, on the MafiaNet targets ONLY -- deliberately not via
# the CMAKE_MAP_IMPORTED_CONFIG_* variables, which would also seed the
# OpenSSL::SSL/Crypto targets that find_dependency creates inside the same
# find_package call; those carry a single config-less IMPORTED_LOCATION, and a
# mapping they cannot satisfy fails the configure ("IMPORTED_LOCATION not set
# for ... configuration Debug").
#
#  - MAP_IMPORTED_CONFIG_*: the archives carry a single Release configuration,
#    compiled with the /MD runtime on Windows -- exactly the CRT FrameworkSetup
#    forces even in Debug builds -- so every consumer configuration maps onto it.
#  - IMPORTED_GLOBAL: find_package imports are scoped to this directory; the
#    consumers live under code/ (a sibling).
foreach(_mafianet_target MafiaNet::MafiaNetStatic MafiaNet::MafiaNet MafiaNet::opus MafiaNet::rnnoise MafiaNet::flecs_static MafiaNet::flecs)
    if(TARGET ${_mafianet_target})
        set_target_properties(${_mafianet_target} PROPERTIES
            IMPORTED_GLOBAL TRUE
            MAP_IMPORTED_CONFIG_DEBUG Release
            MAP_IMPORTED_CONFIG_RELWITHDEBINFO Release
            MAP_IMPORTED_CONFIG_MINSIZEREL Release
        )
    endif()
endforeach()

# SDK: the archive ships whole under mafianet/ and is found through its own package there.
# bin/ exists only in the Windows archives (the DLL its package also declares).
set(_mafianet_install_dirs "${_mafianet_root}/include" "${_mafianet_root}/lib")
if(EXISTS "${_mafianet_root}/bin")
    list(APPEND _mafianet_install_dirs "${_mafianet_root}/bin")
endif()
install(DIRECTORY ${_mafianet_install_dirs} DESTINATION "mafianet/${FW_SDK_ARCH}")
fw_sdk_manifest(MAFIANET_VERSION "${MAFIANET_PIN_VERSION}")

# Build HTTPLib
#
# Not taken from vcpkg: that port hardcodes HTTPLIB_COMPILE=OFF, so it is header-only. The
# prebuilt MafiaHubServices archive was compiled against compiled-mode httplib and carries
# undefined references to its out-of-line symbols, which a header-only httplib cannot satisfy.
set(OPENSSL_USE_STATIC_LIBS ON)
set(HTTPLIB_REQUIRE_OPENSSL ON)
set(HTTPLIB_COMPILE ON)
# 0.63 also links zstd and Brotli whenever the build machine has them (system packages via
# pkg-config), which the exported SDK cannot re-find; downloads use neither.
set(HTTPLIB_USE_BROTLI_IF_AVAILABLE OFF)
set(HTTPLIB_USE_ZSTD_IF_AVAILABLE OFF)
set(HTTPLIB_INSTALL OFF CACHE BOOL "" FORCE) # exported with the Framework targets below instead
add_subdirectory(httplib)
set_property(TARGET httplib PROPERTY INTERFACE_SOURCES "")
# httplib listens with a backlog of 5: a burst of players connecting to download overflows it, and
# Linux drops the extra connection attempts until they retry a second later.
target_compile_definitions(httplib PUBLIC CPPHTTPLIB_LISTEN_BACKLOG=512)
fw_sdk_export_includes(httplib httplib "${CMAKE_CURRENT_BINARY_DIR}/httplib/out")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/httplib/out/httplib.h" DESTINATION "${FW_SDK_INCLUDE_DIR}/httplib")

# Build semver
add_subdirectory(semver)
fw_sdk_export_includes(semver semver "${CMAKE_CURRENT_SOURCE_DIR}/semver")
fw_sdk_install_headers(semver "${CMAKE_CURRENT_SOURCE_DIR}/semver")

# Build Hash
add_subdirectory(hash)
fw_sdk_export_includes(Hash hash "${CMAKE_CURRENT_SOURCE_DIR}/hash")
fw_sdk_install_headers(hash "${CMAKE_CURRENT_SOURCE_DIR}/hash")

# Build libsig
add_subdirectory(libsig)
fw_sdk_export_includes(libsig libsig "${CMAKE_CURRENT_SOURCE_DIR}/libsig")
fw_sdk_install_headers(libsig "${CMAKE_CURRENT_SOURCE_DIR}/libsig")

# Build sfd
add_subdirectory(sfd)

# Build Tracy (profiler client)
#
# Not taken from vcpkg: the port exposes on-demand, fibers, verbose and crash-handler only. It forces
# TRACY_ENABLE on, so FW_PROFILING could not compile the client out, and it cannot set the two
# network options below, which have to be compiled into TracyClient itself.
#
# No TRACY_DELAYED_INIT: Tracy 0.14 removed the option. It is internal now (forced on Apple), and
# outside manual lifetime it never deferred anything - the profiler still starts at static init.
set(TRACY_ENABLE ${FW_PROFILING} CACHE BOOL "" FORCE)
set(TRACY_ON_DEMAND ON CACHE BOOL "" FORCE)
set(TRACY_STATIC ON CACHE BOOL "" FORCE)
set(TRACY_FIBERS ON CACHE BOOL "" FORCE) # FTL job system runs on fibers
# Profiling is a local development tool. Left at Tracy's defaults, every process that enters a zone
# listens on all interfaces and announces itself to the network, and a connected viewer can ask it for
# files from disk. Connect the viewer to 127.0.0.1, or reach a remote host through a tunnel.
set(TRACY_ONLY_LOCALHOST ON CACHE BOOL "" FORCE)
set(TRACY_NO_BROADCAST ON CACHE BOOL "" FORCE)
add_subdirectory(tracy)
# Tracy installs its own package (lib/cmake/Tracy); the SDK's Config finds it there.

# Build FTL (Fiber Tasking Library) - no vcpkg port exists.
set(FTL_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(FTL_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
set(FTL_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(FTL_CPP_17 ON CACHE BOOL "" FORCE)
add_subdirectory(ftl)
fw_sdk_export_includes(ftl ftl "${CMAKE_CURRENT_SOURCE_DIR}/ftl/include")
fw_sdk_install_headers(ftl "${CMAKE_CURRENT_SOURCE_DIR}/ftl/include")
fw_sdk_export_includes(boost_context boost_context "${CMAKE_CURRENT_SOURCE_DIR}/ftl/third_party/boost_context/include")
fw_sdk_install_headers(boost_context "${CMAKE_CURRENT_SOURCE_DIR}/ftl/third_party/boost_context/include")

# Build libnode (Node.js as library) - provides both libnode and v8 targets
add_subdirectory(libnode)

# Build v8pp - MafiaHub fork, fetched by commit
add_subdirectory(v8pp)

# PhysicsFS 3.2.0 declares cmake_minimum_required(VERSION 3.0), which CMake 4 refuses outright.
# Raise the policy floor for just this one rather than patching vendored files, so updating it
# stays a plain directory replace.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)

# Build PhysicsFS (zlib license) - the virtual file system backing client resource packages.
#
# Not taken from vcpkg: that port passes no PHYSFS_ARCHIVE_* options, so it builds every archiver.
# Resource packages are ZIP payloads and the bytes arrive from the server, so every other format is
# an extra parser on untrusted input.
set(PHYSFS_ARCHIVE_ZIP ON CACHE BOOL "" FORCE)
set(PHYSFS_ARCHIVE_7Z OFF CACHE BOOL "" FORCE)
set(PHYSFS_ARCHIVE_GRP OFF CACHE BOOL "" FORCE)
set(PHYSFS_ARCHIVE_WAD OFF CACHE BOOL "" FORCE)
set(PHYSFS_ARCHIVE_HOG OFF CACHE BOOL "" FORCE)
set(PHYSFS_ARCHIVE_MVL OFF CACHE BOOL "" FORCE)
set(PHYSFS_ARCHIVE_QPAK OFF CACHE BOOL "" FORCE)
set(PHYSFS_ARCHIVE_SLB OFF CACHE BOOL "" FORCE)
set(PHYSFS_ARCHIVE_ISO9660 OFF CACHE BOOL "" FORCE)
set(PHYSFS_ARCHIVE_VDF OFF CACHE BOOL "" FORCE)
set(PHYSFS_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(PHYSFS_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(PHYSFS_BUILD_TEST OFF CACHE BOOL "" FORCE)
set(PHYSFS_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(PHYSFS_DISABLE_INSTALL ON CACHE BOOL "" FORCE)
add_subdirectory(physfs)
fw_sdk_export_includes(physfs-static physfs "${CMAKE_CURRENT_SOURCE_DIR}/physfs/src")
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/physfs/src/physfs.h" DESTINATION "${FW_SDK_INCLUDE_DIR}/physfs")
# physfs FORCEs CMAKE_SKIP_RPATH ON into the cache under GCC/Clang. That leaks out of the
# subdirectory and disables rpath for every target in the build, including M2OServer's
# $ORIGIN - without which libnode.so shipped next to the binary no longer resolves.
set(CMAKE_SKIP_RPATH OFF CACHE BOOL "Skip RPATH" FORCE)

unset(CMAKE_POLICY_VERSION_MINIMUM)

# Build OS specific libraries
if (WIN32)
    # Not taken from vcpkg: that port installs miniaudio.h only, with no CMake package. The
    # implementation TU and the PUBLIC feature-trimming defines below it would stay hand-written
    # here either way, and splitting them from the header only invites version skew.
    add_subdirectory(miniaudio)
    fw_sdk_export_includes(miniaudio miniaudio "${CMAKE_CURRENT_SOURCE_DIR}/miniaudio")
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/miniaudio/miniaudio.h" DESTINATION "${FW_SDK_INCLUDE_DIR}/miniaudio")
    add_subdirectory(steamworks)
    add_subdirectory(udis86)
    add_subdirectory(ntdll)
    # Not taken from vcpkg: the port is ImGuizmo 1.10, which predates Dear ImGui's ImDrawFlags
    # change to AddPolyline - the very break the vendored copy is patched for.
    add_subdirectory(imguizmo)
    fw_sdk_export_includes(ImGuizmo imguizmo "${CMAKE_CURRENT_SOURCE_DIR}/imguizmo")
    fw_sdk_install_headers(imguizmo "${CMAKE_CURRENT_SOURCE_DIR}/imguizmo")
    add_subdirectory(discord)
    add_subdirectory(cef)
endif ()

# ---------------------------------------------------------------------------
# SDK export of the vendored targets the Framework targets link (cmake/FrameworkInstall.cmake).
# Tracy keeps its own package; MafiaNet, libnode, CEF's import library and the services adapter are
# imported targets and are re-created by FrameworkConfig.cmake from the snippets their directories
# register.
# ---------------------------------------------------------------------------
set(_fw_vendor_targets httplib semver Hash libsig sfd ftl boost_context physfs-static v8 v8pp v8pp_metadata)
if(WIN32)
    list(APPEND _fw_vendor_targets miniaudio SteamSDK udis86 ntdll ImGuizmo DiscordSDK libcef_dll_wrapper CEF)
endif()
fw_sdk_install_targets(${_fw_vendor_targets})
