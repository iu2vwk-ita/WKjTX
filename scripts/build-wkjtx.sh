#!/usr/bin/env bash
# ======================================================================
# WKjTX build script (runs inside MSYS2 MINGW64)
#
# Invoked by build.bat. Can also be run directly in an MSYS2 MINGW64
# shell from the repo root:  ./scripts/build-wkjtx.sh [mode]
#
# Modes:
#   full    (default)  dep check + hamlib + wkjtx + tests
#   quick              use existing Hamlib (WKJTX_HAMLIB_PREFIX may override it)
#   clean              wipe build-* dirs and do a fresh full build
#   tests              only run unit tests (assumes prior successful build)
# ======================================================================
set -euo pipefail

MODE="${1:-full}"
cd "$(dirname "$0")/.."
ROOT="$(pwd)"

# IMPORTANT: autotools/libtool inside jtdxhamlib does not properly escape
# paths that contain spaces, and the project root "Claude Local" has a
# space in it. Installing Hamlib under the project root reliably breaks
# with "/usr/bin/install: target '...' is not a directory" because the
# space splits the argument.
#
# Workaround: install Hamlib into a fixed no-space path. WKjTX's CMake
# finds it via CMAKE_PREFIX_PATH; the Hamlib location is an internal
# build detail — not visible to the end user or the WKjTX source tree.
#
# CMake itself handles spaces fine, so the WKjTX binary and installer
# can stay under the spaced project root.
HAMLIB_NOSPACE_ROOT="/c/wkjtx-build"
HAMLIB_SRC="$ROOT/third-party/jtdxhamlib"
HAMLIB_PREFIX="$HAMLIB_NOSPACE_ROOT/hamlib"
HAMLIB_BUILD="$HAMLIB_SRC/build-wkjtx"
WKJTX_SRC="$ROOT/jtdx-source"
WKJTX_BUILD="$WKJTX_SRC/build-wkjtx"
WKJTX_INSTALL="$ROOT/build-artifacts/wkjtx"

log () { printf "\n[build] %s\n" "$*"; }
fail () { printf "\n[build][ERROR] %s\n" "$*" >&2; exit 1; }

# ---------------------------------------------------------------- clean
if [ "$MODE" = "clean" ]; then
  log "Wiping build directories..."
  rm -rf "$WKJTX_BUILD" "$HAMLIB_BUILD" "$HAMLIB_PREFIX" "$WKJTX_INSTALL"
  # Also remove the old in-tree hamlib dir from pre-fix runs, if any.
  rm -rf "$ROOT/build-artifacts/hamlib"
  log "Clean done — falling through to full build."
  MODE="full"
fi

# ------------------------------------------------------------ tests-only
if [ "$MODE" = "tests" ]; then
  if [ ! -d "$WKJTX_BUILD" ]; then
    fail "No build directory at $WKJTX_BUILD. Run a full build first."
  fi
  log "Running ctest..."
  cd "$WKJTX_BUILD"
  if [ -d wkjtx/tests ]; then
    ctest --no-tests=error --output-on-failure --test-dir wkjtx/tests
  else
    log "No tests built. Rebuild with -DWKJTX_BUILD_TESTS=ON first."
    exit 1
  fi
  exit 0
fi

# ------------------------------------------------------------ dependencies
if [ "$MODE" = "full" ]; then
  log "Checking MSYS2 MINGW64 dependencies..."

  REQUIRED_PKGS=(
    mingw-w64-x86_64-gcc
    mingw-w64-x86_64-gcc-fortran
    mingw-w64-x86_64-cmake
    mingw-w64-x86_64-ninja
    mingw-w64-x86_64-pkgconf
    mingw-w64-x86_64-make
    mingw-w64-x86_64-qt5-base
    mingw-w64-x86_64-qt5-tools
    mingw-w64-x86_64-qt5-multimedia
    mingw-w64-x86_64-qt5-serialport
    mingw-w64-x86_64-qt5-websockets
    mingw-w64-x86_64-qt5-translations
    mingw-w64-x86_64-qt5-svg
    mingw-w64-x86_64-qt5-activeqt
    mingw-w64-x86_64-qwt-qt5
    mingw-w64-x86_64-fftw
    mingw-w64-x86_64-boost
    mingw-w64-x86_64-libusb
    mingw-w64-x86_64-nsis
    mingw-w64-x86_64-openssl
    git
    patch
    unzip
    autoconf
    automake
    libtool
  )

  # Only install packages that are missing — fast when everything is already installed.
  MISSING=()
  for pkg in "${REQUIRED_PKGS[@]}"; do
    if ! pacman -Q "$pkg" >/dev/null 2>&1; then
      MISSING+=("$pkg")
    fi
  done

  if [ ${#MISSING[@]} -gt 0 ]; then
    log "Installing ${#MISSING[@]} missing package(s)..."
    pacman -S --needed --noconfirm "${MISSING[@]}"
  else
    log "All dependencies present."
  fi

  # MSYS2 ships Qt5's dumpcpp as `dumpcpp-qt5.exe` (suffixed to disambiguate
  # from Qt4/Qt6). CMake's Qt5 find-module calls it plain `dumpcpp.exe`, which
  # fails as DUMPCPP_Executable-NOTFOUND. Create a copy without the suffix.
  DUMPCPP_SUFFIXED="/c/msys64/mingw64/bin/dumpcpp-qt5.exe"
  DUMPCPP_PLAIN="/c/msys64/mingw64/bin/dumpcpp.exe"
  if [ -f "$DUMPCPP_SUFFIXED" ] && [ ! -f "$DUMPCPP_PLAIN" ]; then
    log "Aliasing dumpcpp-qt5.exe → dumpcpp.exe for CMake Qt5 find-module..."
    cp "$DUMPCPP_SUFFIXED" "$DUMPCPP_PLAIN"
  fi

  # Check for OmniRig presence. JTDX's CMakeLists needs the typelib
  # host file so it can generate a C++ wrapper for the OmniRig COM
  # class. We prefer passing the file path directly via -DAXSERVER
  # (works regardless of 32-bit/64-bit bitness), so the important
  # check is that the .exe exists on disk — not that it's COM-registered.
  OMNIRIG_EXE="/c/Program Files (x86)/Afreet/OmniRig/OmniRig.exe"
  if [ -f "$OMNIRIG_EXE" ]; then
    log "OmniRig found at $OMNIRIG_EXE — will bypass COM registry lookup."
  else
    log "[WARN] OmniRig.exe not found on disk."
    log "       JTDX needs the OmniRig typelib host to compile on Windows."
    log ""
    log "       To install OmniRig:"
    log "         1. Download from http://dxatlas.com/Download.asp"
    log "            (Omni-Rig 1.20, freeware, ~1 MB)"
    log "         2. Extract the zip and run setup.exe (admin not required"
    log "            for WKjTX — we bypass the COM registry)."
    log "         3. Re-run build.bat."
    log ""
    log "       Press Ctrl+C to abort, or Enter to continue (cmake will fail)."
    read -r -p "> " _ignored
  fi
fi

# ------------------------------------------------------------- hamlib
if [ "$MODE" = "full" ]; then
  log "Building JTDX-Hamlib (static) → $HAMLIB_PREFIX"
  mkdir -p "$HAMLIB_PREFIX" "$HAMLIB_BUILD"
  cd "$HAMLIB_SRC"
  if [ ! -f configure ]; then
    bash ./bootstrap
  fi
  cd "$HAMLIB_BUILD"
  if [ ! -f Makefile ]; then
    ../configure \
      --prefix="$HAMLIB_PREFIX" \
      --disable-shared --enable-static \
      --without-cxx-binding --disable-winradio --without-readline
  fi
  # The archive can exist even when the vendored radio drivers changed.
  make -j"$(nproc)"
  make install
fi

# ------------------------------------------------------------- wkjtx
if [ "$MODE" = "quick" ]; then
  HAMLIB_PREFIX="${WKJTX_HAMLIB_PREFIX:-$HAMLIB_PREFIX}"
fi
[ -f "$HAMLIB_PREFIX/lib/libhamlib.a" ] || fail "Hamlib is missing at $HAMLIB_PREFIX. Run a full build."
export PATH="$HAMLIB_PREFIX/bin:$PATH"
log "Configuring WKjTX..."
mkdir -p "$WKJTX_BUILD"
cd "$WKJTX_BUILD"

# If OmniRig.exe is on disk, bypass dumpcpp's registry lookup by
# passing the file path directly. This works around the 32-bit
# OmniRig vs 64-bit dumpcpp bitness mismatch where the COM class is
# registered in WOW6432Node but the 64-bit dumpcpp can't see it.
# Default OMNIRIG_EXE so `set -u` doesn't abort on `quick` /
# incremental runs where the dependency block (which sets the
# variable) was skipped.
: "${OMNIRIG_EXE:=/c/Program Files (x86)/Afreet/OmniRig/OmniRig.exe}"
CMAKE_EXTRA_ARGS=()
if [ -f "$OMNIRIG_EXE" ]; then
  # Convert POSIX path to CMake-friendly forward-slash Windows path.
  OMNIRIG_EXE_CMAKE="C:/Program Files (x86)/Afreet/OmniRig/OmniRig.exe"
  log "Passing OmniRig.exe path directly to CMake via -DAXSERVER"
  CMAKE_EXTRA_ARGS+=("-DAXSERVER=${OMNIRIG_EXE_CMAKE}")
fi

# Always rerun CMake; it's cheap when the cache is up-to-date.
# WSJT_GENERATE_DOCS=OFF skips the asciidoctor-based manual generation;
# the manual is a Ruby/asciidoctor dep that's not worth pulling in for
# an internal build. Shipping docs are maintained separately in USER-GUIDE.md.
cmake -G Ninja -U "*Hamlib*" -U "RIGCTL*_EXE" \
  -DWKJTX_RELEASE_TAG="${WKJTX_RELEASE_TAG:-}" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$HAMLIB_PREFIX" \
  -DCMAKE_INSTALL_PREFIX="$WKJTX_INSTALL" \
  -DWKJTX_BUILD_TESTS=ON \
  -DWSJT_GENERATE_DOCS=OFF \
  -DCMAKE_Fortran_FLAGS="-fallow-argument-mismatch" \
  "${CMAKE_EXTRA_ARGS[@]}" \
  "$WKJTX_SRC"

log "Building WKjTX (this takes 5-30 minutes on first run)..."
LOG_FILE="$WKJTX_BUILD/build.log"
log "Full log captured to: $LOG_FILE"
# pipefail propagates a build error through tee while retaining the log.
if ! cmake --build . 2>&1 | tee "$LOG_FILE"; then
  grep -B1 -A20 '^FAILED:' "$LOG_FILE" | tail -50 || true
  fail "Compilation failed. Full log: $LOG_FILE"
fi

# Qt's deployer copies Qt itself. Walk PE imports of the executables and
# all deployed DLLs to collect transitive toolchain and plugin dependencies.
log "Deploying Qt + toolchain runtime into $WKJTX_BUILD ..."
qt_bin="${MINGW_PREFIX:-/mingw64}/bin"
"$qt_bin/windeployqt-qt5.exe" --release --compiler-runtime --no-translations "$WKJTX_BUILD/wkjtx.exe"

# Qt loads OpenSSL dynamically, so the DLLs do not appear in PE imports.
for dll in libssl-3-x64.dll libcrypto-3-x64.dll; do
  [ -f "$qt_bin/$dll" ] || fail "Missing $dll. Install the MinGW64 OpenSSL package."
  cp "$qt_bin/$dll" "$WKJTX_BUILD/"
done

(
  cd "$WKJTX_BUILD"
  mapfile -d '' binaries < <(find . -maxdepth 2 -type f '(' -iname '*.exe' -o -iname '*.dll' ')' -print0)
  declare -A scanned
  for ((i = 0; i < ${#binaries[@]}; ++i)); do
    binary="${binaries[i]}"
    [ "${scanned[$binary]:-}" ] && continue
    scanned[$binary]=1
    while read -r dep; do
      if [ -f "$qt_bin/$dep" ] && [ ! -f "./$dep" ]; then
        cp "$qt_bin/$dep" ./
        binaries+=("./$dep")
      fi
    done < <(objdump -p "$binary" | awk '/DLL Name:/ {print $3}')
  done
)

# Stage runtime data files into the directory the binary expects at
# launch time (same layout `ninja install` would produce, but in-place
# so the user can run wkjtx.exe directly from the build dir).
SHARE_DIR="$WKJTX_SRC/share/wkjtx"
log "Staging runtime data files into $SHARE_DIR ..."
mkdir -p "$SHARE_DIR"
for f in cty.dat cty.dat_copyright.txt; do
  [ -f "$WKJTX_SRC/$f" ] && cp -n "$WKJTX_SRC/$f" "$SHARE_DIR/"
done
for f in ALLCALL7.TXT CALL3.TXT; do
  [ -f "$WKJTX_SRC/contrib/CallDB/$f" ] && cp -n "$WKJTX_SRC/contrib/CallDB/$f" "$SHARE_DIR/"
done
[ -f "$WKJTX_SRC/contrib/Ephemeris/JPLEPH" ] && cp -n "$WKJTX_SRC/contrib/Ephemeris/JPLEPH" "$SHARE_DIR/"

# ------------------------------------------------------------- tests
log "Running unit tests..."
if [ -d wkjtx/tests ]; then
  ctest --no-tests=error --output-on-failure --test-dir wkjtx/tests
else
  fail "Test directory missing despite WKJTX_BUILD_TESTS=ON."
fi

# ------------------------------------------------------------- success
log "Build finished."
log "Binary:     $WKJTX_BUILD/wkjtx.exe"
log "Install:    ninja install   (to $WKJTX_INSTALL)"
log "Installer:  cpack -G NSIS    (produces wkjtx-*-win64.exe)"
