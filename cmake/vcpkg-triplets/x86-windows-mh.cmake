set(VCPKG_TARGET_ARCHITECTURE x86)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
# Framework forces the /MD runtime in every configuration (cmake/FrameworkSetup.cmake) and already
# maps Debug onto the Release MafiaNet archive. Building the ports release-only keeps that story and
# halves a cold vcpkg install.
set(VCPKG_BUILD_TYPE release)

# Same as x64-windows-mh.cmake: no out-of-process crashpad handler for antivirus to quarantine.
if(PORT STREQUAL "sentry-native")
    set(SENTRY_BACKEND breakpad)
endif()
