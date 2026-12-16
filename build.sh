#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
arch="${1:-native}"
build_dir="${RECORDER8_BUILD_DIR:-$repo_root/build-$arch}"
cmake_args=(-S "$repo_root" -B "$build_dir" -G Ninja -DCMAKE_BUILD_TYPE="${CMAKE_BUILD_TYPE:-Release}")

case "$arch" in
  native|x86_64)
    ;;
  arm64|aarch64)
    pi_sysroot="${GROOVEBOX_ARM64_SYSROOT:-${ARM_SYSROOT:-${PI_SYSROOT:-/opt/pi-sysroot}}}"
    if [[ ! -d "$pi_sysroot" ]]; then
      echo "ARM64 sysroot not found at $pi_sysroot." >&2
      echo "Run sync-pi-sysroot.sh, or set GROOVEBOX_ARM64_SYSROOT." >&2
      exit 1
    fi
    pi_sysroot="$(cd "$pi_sysroot" && pwd -P)"

    missing_development_files=()
    for required_file in \
      usr/include/alsa/asoundlib.h \
      usr/include/freetype2/ft2build.h \
      usr/include/fontconfig/fontconfig.h \
      usr/include/jack/jack.h \
      usr/include/X11/Xlib.h \
      usr/include/X11/extensions/Xrandr.h \
      usr/include/X11/extensions/Xinerama.h \
      usr/include/X11/extensions/XShm.h \
      usr/include/X11/Xcursor/Xcursor.h \
      usr/lib/aarch64-linux-gnu/pkgconfig/alsa.pc \
      usr/lib/aarch64-linux-gnu/pkgconfig/freetype2.pc \
      usr/lib/aarch64-linux-gnu/pkgconfig/fontconfig.pc; do
      [[ -f "$pi_sysroot/$required_file" ]] || missing_development_files+=("$required_file")
    done
    if ((${#missing_development_files[@]})); then
      printf 'ARM64 sysroot is missing target development files:\n' >&2
      printf '  %s\n' "${missing_development_files[@]}" >&2
      cat >&2 <<'EOF'

Install the build dependencies on the target, then sync the sysroot again:
  sudo apt-get install libasound2-dev libjack-jackd2-dev libfreetype6-dev \
    libfontconfig1-dev libx11-dev libxext-dev libxrandr-dev libxinerama-dev \
    libxcursor-dev
  ./plugin.sh -s <user>@<device>
EOF
      exit 1
    fi

    # The cross pkg-config wrapper needs the resolved sysroot, while JUCE's
    # nested host-tools build must continue to use the host pkg-config setup.
    export RECORDER8_ARM64_SYSROOT="$pi_sysroot"
    helper_dir="$repo_root/../../bin/arm64-juce-helpers"
    export PATH="$helper_dir:$PATH"
    # Toolchain flag initialisers are cached by CMake. Clear them on every
    # cross configure so an older build tree cannot retain obsolete target
    # libstdc++ include paths or linker directories.
    cmake_args+=(
      "-UCMAKE_C_FLAGS"
      "-UCMAKE_CXX_FLAGS"
      "-UCMAKE_EXE_LINKER_FLAGS"
      "-UCMAKE_SHARED_LINKER_FLAGS"
      "-UCMAKE_MODULE_LINKER_FLAGS"
    )
    cmake_args+=("-DCMAKE_TOOLCHAIN_FILE=$repo_root/cmake/linux-aarch64.cmake")
    cmake_args+=("-DPI_SYSROOT=$pi_sysroot")
    # Houston deploys the standalone JACK client. LV2/VST3 packaging invokes
    # freshly-built ARM helper executables, which cannot run on the x86 build
    # host without an emulator and are not part of the deployed artifact.
    cmake_args+=("-DRECORDER8_PLUGIN_FORMATS=Standalone")
    ;;
  *)
    echo "Usage: ./build.sh [native|x86_64|arm64|aarch64]" >&2
    exit 2
    ;;
esac

if [[ -n "${JUCE_SOURCE_DIR:-}" ]]; then
  cmake_args+=("-DJUCE_SOURCE_DIR=$JUCE_SOURCE_DIR")
fi

cmake "${cmake_args[@]}"
cmake --build "$build_dir" --parallel
if [[ "$arch" == "arm64" || "$arch" == "aarch64" ]]; then
  echo "Skipping target test execution for $arch build."
else
  ctest --test-dir "$build_dir" --output-on-failure
fi
