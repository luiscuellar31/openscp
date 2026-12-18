#!/usr/bin/env bash

set -euo pipefail

# OpenSCP Linux AppImage packaging script
# - Builds Release via CMake
# - Assembles an AppDir with desktop file and icon
# - Uses linuxdeploy (+ linuxdeploy-plugin-qt) to bundle Qt and system deps
# - Generates an AppImage with appimagetool
#
# Requirements (on your Linux machine):
#   - cmake, g++, make
#   - Qt 6 dev libs/tools (Qt Widgets)
#   - libssh2-dev, openssl (libssl) dev
#   - libcurl dev (FTP/FTPS/WebDAV backends)
#   - tinyxml2 dev (WebDAV backend)
#   - linuxdeploy and linuxdeploy-plugin-qt available in PATH
#   - appimagetool available in PATH
#
# Optional env vars:
#   APP_NAME            Default: "OpenSCP"
#   EXEC_NAME           Default: "openscp" (the built binary name)
#   BUILD_DIR           CMake build directory (default: build-appimage/),
#                       configured with Ninja when it is new and ninja exists
#   JOBS                Parallel compile jobs (default: the CPU count)
#   CMAKE_PREFIX_PATH   Point to your Qt root if not in system paths
#   Qt6_DIR             Qt6 CMake config dir (…/lib/cmake/Qt6), optional
#   OPENSCP_ENFORCE_RECOMMENDED_QT_VERSION
#                       Set to ON for official artifacts; local/community
#                       packages remain free to use a compatible Qt 6.
#   LINUXDEPLOY         Path or command name (default: linuxdeploy)
#   LINUXDEPLOY_QT      Path or command name (default: linuxdeploy-plugin-qt)
#   APPIMAGETOOL        Path or command name (default: appimagetool)
#   APPIMAGE_UPDATE_INFORMATION
#                       Optional update information for published AppImages
#   APPIMAGE_RUNTIME_FILE
#                       Optional AppImage runtime to embed; without it,
#                       appimagetool downloads the newest one
#   SKIP_QT_PLUGIN      Set to 1 to skip the qt plugin (not recommended)
#   OPENSCP_BUNDLE_GNU_RUNTIME
#                       Copy libstdc++ into the AppDir (default: 1)
#   OPENSCP_MAX_GLIBC_VERSION
#                       If set, reject every bundled ELF requiring a newer GLIBC

REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BUILD_DIR="${BUILD_DIR:-${REPO_DIR}/build-appimage}"
DIST_DIR="${REPO_DIR}/dist"

source "${REPO_DIR}/scripts/lib/cmake-build.sh"

APP_NAME="${APP_NAME:-OpenSCP}"
EXEC_NAME="${EXEC_NAME:-openscp}"
LINUXDEPLOY="${LINUXDEPLOY:-linuxdeploy}"
LINUXDEPLOY_QT="${LINUXDEPLOY_QT:-linuxdeploy-plugin-qt}"
APPIMAGETOOL="${APPIMAGETOOL:-appimagetool}"

APPDIR="${DIST_DIR}/${APP_NAME}.AppDir"

log() { printf "\033[1;34m[pack]\033[0m %s\n" "$*"; }
warn() { printf "\033[1;33m[warn]\033[0m %s\n" "$*"; }
err() { printf "\033[1;31m[err ]\033[0m %s\n" "$*"; }
die() { err "$*"; exit 1; }

usage() {
  cat <<'EOF'
Usage: ./scripts/package/appimage.sh

Builds a Release AppImage and writes it under dist/. Configuration is provided
through the environment variables documented at the top of this script and in
docs/BUILDING.md. The isolated CMake build directory defaults to
build-appimage/ and can be changed with BUILD_DIR.
EOF
}

ensure_cmd() {
  command -v "$1" >/dev/null 2>&1 || die "Missing required tool: $1"
}

detect_qt_plugins_root() {
  local candidate=""

  if command -v qtpaths6 >/dev/null 2>&1; then
    candidate="$(qtpaths6 --query QT_INSTALL_PLUGINS 2>/dev/null || true)"
    [[ -n "$candidate" && -d "$candidate" ]] && { echo "$candidate"; return; }
  fi
  if command -v qtpaths >/dev/null 2>&1; then
    candidate="$(qtpaths --query QT_INSTALL_PLUGINS 2>/dev/null || true)"
    [[ -n "$candidate" && -d "$candidate" ]] && { echo "$candidate"; return; }
  fi
  if command -v qmake6 >/dev/null 2>&1; then
    candidate="$(qmake6 -query QT_INSTALL_PLUGINS 2>/dev/null || true)"
    [[ -n "$candidate" && -d "$candidate" ]] && { echo "$candidate"; return; }
  fi
  if command -v qmake >/dev/null 2>&1; then
    candidate="$(qmake -query QT_INSTALL_PLUGINS 2>/dev/null || true)"
    [[ -n "$candidate" && -d "$candidate" ]] && { echo "$candidate"; return; }
  fi

  for candidate in \
    "/usr/lib/qt6/plugins" \
    "/usr/lib/$(uname -m)-linux-gnu/qt6/plugins" \
    "/usr/lib64/qt6/plugins"
  do
    [[ -d "$candidate" ]] && { echo "$candidate"; return; }
  done

  return 1
}

detect_version() {
  local ver
  ver=$(sed -n 's/^project(.*VERSION[[:space:]]*\([0-9][0-9.]*\).*/\1/p' "${REPO_DIR}/CMakeLists.txt" | head -n1 || true)
  if [[ -z "$ver" ]]; then ver="0.0.0"; fi
  echo "$ver"
}

appimage_arch() {
  local m; m=$(uname -m)
  case "$m" in
    x86_64) echo x86_64 ;;
    aarch64|arm64) echo aarch64 ;;
    *) echo "$m" ;;
  esac
}

prepare_desktop() {
  local dst="$1"
  mkdir -p "$(dirname "$dst")"
  if [[ -f "${REPO_DIR}/assets/linux/openscp.desktop" ]]; then
    cp "${REPO_DIR}/assets/linux/openscp.desktop" "$dst"
    return
  fi
  cat > "$dst" << 'EOF'
[Desktop Entry]
Type=Application
Name=OpenSCP
GenericName=Remote File Transfer Client
Comment=Lightweight two-panel client for remote file transfers
Exec=openscp
Icon=openscp
Terminal=false
Categories=Network;FileTransfer;
Keywords=Remote;File;Transfer;Client;Network;
StartupWMClass=OpenSCP
EOF
}

# Stages the standard icon at every size scripts/icons generates, as the
# hicolor theme lays it out; CMakeLists.txt installs the same sizes.
prepare_icons() {
  local size src dst_dir
  for size in 16 24 32 48 64 128 256 512; do
    src="${REPO_DIR}/assets/icons/app/standard/openscp-${size}.png"
    [[ -f "$src" ]] || die "Missing icon asset: $src"
    dst_dir="$APPDIR/usr/share/icons/hicolor/${size}x${size}/apps"
    mkdir -p "$dst_dir"
    cp "$src" "$dst_dir/openscp.png"
  done
}

copy_licenses() {
  if [[ -d "${REPO_DIR}/docs/credits/LICENSES" ]]; then
    local destdir="$APPDIR/usr/share/doc/openscp/licenses"
    mkdir -p "$destdir"
    cp -R "${REPO_DIR}/docs/credits/LICENSES" "$destdir/"
    [[ -f "${REPO_DIR}/docs/credits/CREDITS.md" ]] && cp "${REPO_DIR}/docs/credits/CREDITS.md" "$destdir/"
    [[ -f "${REPO_DIR}/docs/credits/LGPL_COMPLIANCE.md" ]] && cp "${REPO_DIR}/docs/credits/LGPL_COMPLIANCE.md" "$destdir/"
  fi
}

# Validate that Qt runtime plugins and dependencies are present in the packaged tree.
verify_qt_runtime_plugins() {
  local checker="${REPO_DIR}/scripts/verify/qt-svg-plugins.sh"
  [[ -x "$checker" ]] || die "Qt runtime checker not found or not executable: $checker"
  "$checker" --context appimage "$APPDIR"
}

bundle_gnu_runtime() {
  [[ "${OPENSCP_BUNDLE_GNU_RUNTIME:-1}" == "1" ]] || return 0
  local compiler="${CXX:-c++}"
  command -v "$compiler" >/dev/null 2>&1 ||
    die "C++ compiler not found while locating the GNU runtime: $compiler"

  local runtime_path
  mkdir -p "$APPDIR/usr/lib"
  runtime_path="$("$compiler" -print-file-name=libstdc++.so.6)"
  [[ -f "$runtime_path" && "$runtime_path" != "libstdc++.so.6" ]] ||
    die "Could not locate libstdc++.so.6 with $compiler"
  cp -L "$runtime_path" "$APPDIR/usr/lib/libstdc++.so.6"
}

# The executable as shipped, after linuxdeploy patched it.
verify_elf_hardening() {
  local checker="${REPO_DIR}/scripts/verify/linux-hardening.sh"
  [[ -x "$checker" ]] || die "ELF hardening checker not found or not executable: $checker"
  "$checker" "$APPDIR/usr/bin/$EXEC_NAME"
}

verify_linux_abi_if_requested() {
  [[ -n "${OPENSCP_MAX_GLIBC_VERSION:-}" ]] || return 0
  local checker="${REPO_DIR}/scripts/verify/linux-abi.sh"
  [[ -x "$checker" ]] || die "Linux ABI checker not found or not executable: $checker"
  OPENSCP_REQUIRE_BUNDLED_LIBSTDCXX=1 \
    "$checker" "$APPDIR" "$OPENSCP_MAX_GLIBC_VERSION"
}

ensure_qt_svg_iconengine() {
  local dest_dir="$APPDIR/usr/plugins/iconengines"
  if compgen -G "$dest_dir/libqsvgicon.so*" >/dev/null 2>&1 || compgen -G "$dest_dir/qsvgicon.so*" >/dev/null 2>&1; then
    return
  fi

  local plugin_root=""
  plugin_root="$(detect_qt_plugins_root || true)"
  [[ -n "$plugin_root" ]] || die "Could not locate the Qt plugins directory needed to bundle qsvgicon"

  local src_dir="${plugin_root}/iconengines"
  [[ -d "$src_dir" ]] || die "Qt iconengines directory not found under: $plugin_root"

  local src_plugin=""
  src_plugin="$(find "$src_dir" -maxdepth 1 \( -type f -o -type l \) \( -name 'libqsvgicon.so*' -o -name 'qsvgicon.so*' \) | head -n1 || true)"
  [[ -n "$src_plugin" ]] || die "Required Qt icon engine qsvgicon not found in: $src_dir"

  log "Copying required Qt icon engine: $(basename "$src_plugin")"
  mkdir -p "$dest_dir"
  cp -L "$src_plugin" "$dest_dir/"
}

copy_optional_qt_plugin() {
  local plugin_root="$1"
  local subdir="$2"
  local plugin_name="$3"
  local dest_dir="$APPDIR/usr/plugins/$subdir"
  local src_dir="${plugin_root}/${subdir}"

  [[ -d "$src_dir" ]] || return 0

  if compgen -G "$dest_dir/lib${plugin_name}.so*" >/dev/null 2>&1 || compgen -G "$dest_dir/${plugin_name}.so*" >/dev/null 2>&1; then
    return 0
  fi

  local src_plugin=""
  src_plugin="$(find "$src_dir" -maxdepth 1 \( -type f -o -type l \) \( -name "lib${plugin_name}.so*" -o -name "${plugin_name}.so*" \) | head -n1 || true)"
  [[ -n "$src_plugin" ]] || return 0

  mkdir -p "$dest_dir"
  cp -L "$src_plugin" "$dest_dir/"
  log "Copying optional Qt ${subdir} plugin: $(basename "$src_plugin")"
}

ensure_optional_qt_desktop_theme_plugins() {
  local plugin_root=""
  plugin_root="$(detect_qt_plugins_root || true)"
  if [[ -z "$plugin_root" ]]; then
    warn "Could not detect Qt plugins root for optional desktop theme plugins"
    return 0
  fi

  # Keep Linux look closer to host desktop theme when these plugins are available.
  copy_optional_qt_plugin "$plugin_root" "styles" "qgtk3"
  copy_optional_qt_plugin "$plugin_root" "platformthemes" "qgtk3"
  copy_optional_qt_plugin "$plugin_root" "platformthemes" "qxdgdesktopportal"
}

main() {
  if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
    usage
    return 0
  fi
  [[ $# -eq 0 ]] || die "Unexpected argument: $1"

  mkdir -p "$BUILD_DIR" "$DIST_DIR"

  # Build Release
  log "Configuring and building (Release)"
  local -a cmake_args=(
    -S "$REPO_DIR"
    -B "$BUILD_DIR"
    -DCMAKE_BUILD_TYPE=Release
    -DOPENSCP_PACKAGE_KIND=appimage
    "-DOPENSCP_UPDATE_PUBLIC_KEY=${OPENSCP_UPDATE_PUBLIC_KEY:-}"
    "-DOPENSCP_ENFORCE_RECOMMENDED_QT_VERSION=${OPENSCP_ENFORCE_RECOMMENDED_QT_VERSION:-OFF}"
  )
  if [[ -n "${Qt6_DIR:-}" ]]; then
    cmake_args+=("-DQt6_DIR=${Qt6_DIR}")
  fi
  if [[ -n "${CMAKE_PREFIX_PATH:-}" ]]; then
    cmake_args+=("-DCMAKE_PREFIX_PATH=${CMAKE_PREFIX_PATH}")
  fi
  if use_ninja_generator "$BUILD_DIR"; then
    cmake_args+=(-G Ninja)
  fi
  cmake "${cmake_args[@]}"
  cmake --build "$BUILD_DIR" --parallel "$(build_jobs)"

  local exe
  exe="$BUILD_DIR/$EXEC_NAME"
  [[ -x "$exe" ]] || die "Built executable not found at: $exe"

  # Prepare AppDir skeleton
  rm -rf "$APPDIR"
  mkdir -p "$APPDIR/usr/bin" "$APPDIR/usr/share/applications"

  # Desktop and icons
  prepare_desktop "$APPDIR/usr/share/applications/openscp.desktop"
  prepare_icons
  copy_licenses

  # Ensure tools
  ensure_cmd "$LINUXDEPLOY"
  ensure_cmd "$APPIMAGETOOL"
  if [[ "${SKIP_QT_PLUGIN:-0}" != "1" ]]; then
    ensure_cmd "$LINUXDEPLOY_QT"
  fi

  # VERSION env var is used by linuxdeploy/appimagetool for naming
  local version arch out_name
  version="${APP_VERSION:-$(detect_version)}"
  arch="$(appimage_arch)"
  out_name="${APP_NAME}-${version}-${arch}.AppImage"

  # Populate and validate AppDir before creating the immutable AppImage. This
  # order ensures manually staged plugins and runtimes are actually included.
  pushd "$DIST_DIR" >/dev/null
  # Clean old file with same name
  rm -f "$out_name" "${out_name}.zsync"

  export VERSION="$version"
  local cmd=("$LINUXDEPLOY" --appdir "$APPDIR" -e "$exe" -d "$APPDIR/usr/share/applications/openscp.desktop" -i "$APPDIR/usr/share/icons/hicolor/256x256/apps/openscp.png")
  if [[ "${SKIP_QT_PLUGIN:-0}" != "1" ]]; then
    cmd+=( --plugin qt )
  fi
  log "Running: ${cmd[*]}"
  "${cmd[@]}"
  ensure_qt_svg_iconengine
  ensure_optional_qt_desktop_theme_plugins
  bundle_gnu_runtime
  verify_qt_runtime_plugins
  verify_elf_hardening
  verify_linux_abi_if_requested

  log "Creating AppImage: $out_name"
  local -a appimagetool_args=()
  if [[ -n "${APPIMAGE_UPDATE_INFORMATION:-}" ]]; then
    appimagetool_args=(-u "$APPIMAGE_UPDATE_INFORMATION")
  fi
  if [[ -n "${APPIMAGE_RUNTIME_FILE:-}" ]]; then
    appimagetool_args+=(--runtime-file "$APPIMAGE_RUNTIME_FILE")
  fi
  ARCH="$arch" "$APPIMAGETOOL" "${appimagetool_args[@]}" "$APPDIR" "$out_name"
  [[ -f "$out_name" ]] || die "appimagetool did not produce: $out_name"
  if [[ -n "${APPIMAGE_UPDATE_INFORMATION:-}" ]]; then
    local actual_update_information
    # The extraction override takes precedence over runtime metadata options
    # and would launch the GUI on headless builders. Metadata needs no FUSE.
    actual_update_information="$(env -u APPIMAGE_EXTRACT_AND_RUN "./$out_name" --appimage-updateinformation)"
    [[ "$actual_update_information" == "$APPIMAGE_UPDATE_INFORMATION" ]] ||
      die "Unexpected AppImage update information: $actual_update_information"
    [[ -s "${out_name}.zsync" ]] || die "Missing or empty zsync file: ${out_name}.zsync"
  fi

  # Generate SHA256
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$out_name" | awk '{print $1}' > "${out_name}.sha256"
  elif command -v shasum >/dev/null 2>&1; then
    shasum -a 256 "$out_name" | awk '{print $1}' > "${out_name}.sha256"
  fi

  popd >/dev/null

  log "Done: ${DIST_DIR}/${out_name}"
}

main "$@"
