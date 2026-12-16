# Cross-compile for the exact Debian ARM64 userspace on the appliance. A
# compiler target alone is not enough: it otherwise selects the build host's
# glibc/libm and can emit symbol requirements newer than the prototype has.
set(PI_SYSROOT "" CACHE PATH "Path to the synced Raspberry Pi ARM64 sysroot")
if(PI_SYSROOT STREQUAL "")
    foreach(sysroot_env GROOVEBOX_ARM64_SYSROOT ARM_SYSROOT PI_SYSROOT)
        if(NOT "$ENV{${sysroot_env}}" STREQUAL "")
            set(PI_SYSROOT "$ENV{${sysroot_env}}")
            break()
        endif()
    endforeach()
endif()
if(PI_SYSROOT STREQUAL "")
    set(PI_SYSROOT "/opt/pi-sysroot")
endif()
file(REAL_PATH "${PI_SYSROOT}" PI_SYSROOT)
if(NOT EXISTS "${PI_SYSROOT}/usr/include" OR NOT EXISTS "${PI_SYSROOT}/lib")
    message(FATAL_ERROR
        "PI_SYSROOT is not a synced Debian ARM64 sysroot: ${PI_SYSROOT}. "
        "Run src/houston/plugins/meter/scripts/sync-pi-sysroot.sh first.")
endif()

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_SYSROOT "${PI_SYSROOT}")

# libstdc++ headers are tied to their compiler release, and their gthread
# declarations must also agree with the target glibc headers. Select the host
# cross compiler that matches the C++ runtime development files in the synced
# device sysroot instead of relying on the distribution's generic alternative.
file(GLOB PI_CXX_VERSION_DIRS
    RELATIVE "${PI_SYSROOT}/usr/include/c++"
    "${PI_SYSROOT}/usr/include/c++/[0-9]*")
list(FILTER PI_CXX_VERSION_DIRS INCLUDE REGEX "^[0-9]+$")
list(SORT PI_CXX_VERSION_DIRS COMPARE NATURAL ORDER DESCENDING)
if(NOT PI_CXX_VERSION_DIRS)
    message(FATAL_ERROR
        "The ARM64 sysroot has no versioned libstdc++ development headers under usr/include/c++. "
        "Install build-essential on the target and sync the sysroot again.")
endif()
list(GET PI_CXX_VERSION_DIRS 0 PI_GCC_MAJOR)
find_program(PI_C_COMPILER
    NAMES "aarch64-linux-gnu-gcc-${PI_GCC_MAJOR}"
    NO_CACHE NO_CMAKE_FIND_ROOT_PATH)
find_program(PI_CXX_COMPILER
    NAMES "aarch64-linux-gnu-g++-${PI_GCC_MAJOR}"
    NO_CACHE NO_CMAKE_FIND_ROOT_PATH)
if(NOT PI_C_COMPILER OR NOT PI_CXX_COMPILER)
    find_program(PI_GENERIC_C_COMPILER
        NAMES aarch64-linux-gnu-gcc
        NO_CACHE NO_CMAKE_FIND_ROOT_PATH)
    find_program(PI_GENERIC_CXX_COMPILER
        NAMES aarch64-linux-gnu-g++
        NO_CACHE NO_CMAKE_FIND_ROOT_PATH)
    if(PI_GENERIC_C_COMPILER AND PI_GENERIC_CXX_COMPILER)
        execute_process(
            COMMAND "${PI_GENERIC_CXX_COMPILER}" -dumpfullversion
            OUTPUT_VARIABLE PI_GENERIC_GCC_VERSION
            OUTPUT_STRIP_TRAILING_WHITESPACE)
        if(PI_GENERIC_GCC_VERSION MATCHES "^${PI_GCC_MAJOR}(\\.|$)")
            set(PI_C_COMPILER "${PI_GENERIC_C_COMPILER}")
            set(PI_CXX_COMPILER "${PI_GENERIC_CXX_COMPILER}")
        endif()
    endif()
endif()
if(NOT PI_C_COMPILER OR NOT PI_CXX_COMPILER)
    message(FATAL_ERROR
        "The sysroot uses GCC ${PI_GCC_MAJOR}, but the matching ARM64 cross compiler is not installed. "
        "Run ./plugin.sh -i from the repository root.")
endif()
set(CMAKE_C_COMPILER "${PI_C_COMPILER}")
set(CMAKE_CXX_COMPILER "${PI_CXX_COMPILER}")

set(PI_MULTIARCH_LIBDIR "${PI_SYSROOT}/lib/aarch64-linux-gnu")
set(PI_MULTIARCH_USR_LIBDIR "${PI_SYSROOT}/usr/lib/aarch64-linux-gnu")
set(PI_MULTIARCH_INCLUDEDIR "${PI_SYSROOT}/usr/include/aarch64-linux-gnu")

set(CMAKE_FIND_ROOT_PATH "${PI_SYSROOT}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# Keep pkg-config's Cflags and Libs inside the sysroot without exporting those
# settings globally. JUCE recursively configures juceaide with the native host
# compiler; a global PKG_CONFIG_SYSROOT_DIR makes that host build combine x86
# C++/glibc headers with ARM headers. The wrapper is used by this cross-build
# only, and JUCE's nested native configure finds the normal host pkg-config.
set(PKG_CONFIG_EXECUTABLE
    "${CMAKE_CURRENT_LIST_DIR}/pkg-config-aarch64"
    CACHE FILEPATH "Target-aware pkg-config wrapper" FORCE)

# libc's linker scripts may refer to sibling target libraries. Put both
# multiarch directories before the cross compiler's own ARM64 library paths.
# Debian cross GCC also searches its packaged libc, even with --sysroot.
# Pair the synced pthread.h with its own multiarch bits and put the matching
# libstdc++ headers before both for #include_next <math.h> / <stdlib.h>.
string(APPEND CMAKE_C_FLAGS_INIT
    " -isystem ${PI_MULTIARCH_INCLUDEDIR} -isystem ${PI_SYSROOT}/usr/include")
string(APPEND CMAKE_CXX_FLAGS_INIT
    " -nostdinc++ -isystem ${PI_SYSROOT}/usr/include/c++/${PI_GCC_MAJOR}"
    " -isystem ${PI_MULTIARCH_INCLUDEDIR}/c++/${PI_GCC_MAJOR}"
    " -isystem ${PI_SYSROOT}/usr/include/c++/${PI_GCC_MAJOR}/backward"
    " -isystem ${PI_MULTIARCH_INCLUDEDIR} -isystem ${PI_SYSROOT}/usr/include")
# CMAKE_*_FLAGS_INIT is only a first-configure seed. These options must also
# be present when an existing build tree is regenerated.
link_directories(BEFORE "${PI_MULTIARCH_USR_LIBDIR}" "${PI_MULTIARCH_LIBDIR}")
add_link_options("-L${PI_MULTIARCH_USR_LIBDIR}" "-L${PI_MULTIARCH_LIBDIR}")
foreach(linker_flags CMAKE_EXE_LINKER_FLAGS_INIT CMAKE_SHARED_LINKER_FLAGS_INIT CMAKE_MODULE_LINKER_FLAGS_INIT)
    string(APPEND ${linker_flags}
        " -L${PI_MULTIARCH_LIBDIR} -L${PI_MULTIARCH_USR_LIBDIR}"
        " -Wl,-rpath-link,${PI_MULTIARCH_LIBDIR} -Wl,-rpath-link,${PI_MULTIARCH_USR_LIBDIR}")
endforeach()
