set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
# Framework forces the /MD runtime in every configuration (cmake/FrameworkSetup.cmake) and already
# maps Debug onto the Release MafiaNet archive. Building the ports release-only keeps that story and
# halves a cold vcpkg install.
set(VCPKG_BUILD_TYPE release)

# Sentry's in-process breakpad backend: crashpad's out-of-process handler is a separate executable that
# antivirus software quarantines as a false positive, and without it no crash reaches Sentry.
if(PORT STREQUAL "sentry-native")
    set(SENTRY_BACKEND breakpad)
endif()
