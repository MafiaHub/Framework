# SpeexDSP as vcpkg builds it (the speexdsp port, pinned by vcpkg.json). The port installs a static
# library, its headers and a pkg-config file, but no CMake package, so this module names it:
#
#   SpeexDSP::SpeexDSP   include <speex/speex_jitter.h>
#
# Used by the tree itself and, installed with the SDK's modules, by a project consuming the SDK.

find_path(SpeexDSP_INCLUDE_DIR NAMES speex/speex_jitter.h)
find_library(SpeexDSP_LIBRARY NAMES speexdsp libspeexdsp)

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(SpeexDSP REQUIRED_VARS SpeexDSP_LIBRARY SpeexDSP_INCLUDE_DIR)

if(SpeexDSP_FOUND AND NOT TARGET SpeexDSP::SpeexDSP)
    add_library(SpeexDSP::SpeexDSP UNKNOWN IMPORTED)
    set_target_properties(SpeexDSP::SpeexDSP PROPERTIES
        IMPORTED_LOCATION "${SpeexDSP_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${SpeexDSP_INCLUDE_DIR}")
endif()

mark_as_advanced(SpeexDSP_INCLUDE_DIR SpeexDSP_LIBRARY)
