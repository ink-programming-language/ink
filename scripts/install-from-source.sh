#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

VERSION=""
PREFIX=""
INK_HOME_ARG=""
BUILD_DIR=""
BUILD_TYPE="Release"
BUILD_MODE="shipping"
JOBS=""
ENABLE_LLD="ON"
ENABLE_CLANG_IMPORT="OFF"
NO_PATH=0
SKIP_SUBMODULES=0
SKIP_VERIFY=0
CLEAN_BUILD=0
UNINSTALL=0

usage() {
    cat <<'EOF'
Ink Toolchain One-Click Source Installer (Linux / macOS)

Usage:
  ./scripts/install-from-source.sh [OPTIONS]

Options:
  --version <VER>         Toolchain version label (default: read from config.def, e.g. 0.0.1)
  --prefix <DIR>          Custom install directory (default: $INK_HOME/toolchains/<ver>-<triple>)
  --ink-home <DIR>        Override INK_HOME directory (default: $INK_HOME or $HOME/.ink)
  --build-dir <DIR>       CMake build directory (default: <repo>/build-install)
  --build-type <TYPE>     CMake build type: Release|RelWithDebInfo|Debug|MinSizeRel (default: Release)
  --build-mode <MODE>     Ink build mode: shipping|development|debug (default: shipping)
  --jobs <N>              Parallel build job count (default: detected CPU count)
  --with-lld              Build bundled LLD worker (default)
  --without-lld           Build without bundled LLD worker
  --with-clang-import     Enable libclang header import in ink-ffi
  --no-path               Do not modify shell profile files
  --skip-submodules       Do not run 'git submodule update --init --recursive'
  --skip-verify           Skip post-install compile-and-run smoke test
  --clean-build           Delete existing build directory before configuring
  --uninstall             Uninstall this version and clean up shell profile entries
  -h, --help              Show this help message
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        --version) VERSION="$2"; shift 2 ;;
        --prefix) PREFIX="$2"; shift 2 ;;
        --ink-home) INK_HOME_ARG="$2"; shift 2 ;;
        --build-dir) BUILD_DIR="$2"; shift 2 ;;
        --build-type) BUILD_TYPE="$2"; shift 2 ;;
        --build-mode) BUILD_MODE="$2"; shift 2 ;;
        --jobs) JOBS="$2"; shift 2 ;;
        --with-lld) ENABLE_LLD="ON"; shift ;;
        --without-lld) ENABLE_LLD="OFF"; shift ;;
        --with-clang-import) ENABLE_CLANG_IMPORT="ON"; shift ;;
        --no-path) NO_PATH=1; shift ;;
        --skip-submodules) SKIP_SUBMODULES=1; shift ;;
        --skip-verify) SKIP_VERIFY=1; shift ;;
        --clean-build) CLEAN_BUILD=1; shift ;;
        --uninstall) UNINSTALL=1; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Error: unknown option '$1'" >&2; usage >&2; exit 2 ;;
    esac
done

log_step() {
    printf '==> %s\n' "$1"
}

detect_default_version() {
    local cfg="${REPO_ROOT}/src/include/ink/core/config/config.def"
    if [ -f "${cfg}" ]; then
        local parsed
        parsed="$(sed -n 's/.*INK_CONFIG([[:space:]]*InkVersion[[:space:]]*,[[:space:]]*"INK_VERSION"[[:space:]]*,[[:space:]]*"\([^"]*\)".*/\1/p' "${cfg}" | head -n 1)"
        if [ -n "${parsed}" ]; then
            printf '%s\n' "${parsed}"
            return
        fi
    fi
    printf '0.0.1\n'
}

detect_cpus() {
    if command -v nproc >/dev/null 2>&1; then
        nproc
    elif command -v sysctl >/dev/null 2>&1; then
        sysctl -n hw.ncpu
    else
        printf '4\n'
    fi
}

if [ -z "${VERSION}" ]; then
    VERSION="$(detect_default_version)"
fi

if [ -n "${INK_HOME_ARG}" ]; then
    INK_HOME_DIR="${INK_HOME_ARG}"
elif [ -n "${INK_HOME:-}" ]; then
    INK_HOME_DIR="${INK_HOME}"
else
    INK_HOME_DIR="${HOME}/.ink"
fi

if [ "${UNINSTALL}" -eq 1 ]; then
    log_step "Uninstalling Ink ${VERSION}..."
    if [ -n "${PREFIX}" ] && [ -x "${PREFIX}/uninstall.sh" ]; then
        sh "${PREFIX}/uninstall.sh" --yes
        exit 0
    fi
    FOUND=0
    if [ -d "${INK_HOME_DIR}/toolchains" ]; then
        for d in "${INK_HOME_DIR}/toolchains/${VERSION}-"*; do
            if [ -d "${d}" ]; then
                FOUND=1
                if [ -x "${d}/uninstall.sh" ]; then
                    sh "${d}/uninstall.sh" --yes --ink-home "${INK_HOME_DIR}"
                else
                    rm -rf "${d}"
                fi
            fi
        done
    fi
    if [ "${FOUND}" -eq 0 ]; then
        echo "No matching Ink ${VERSION} installation found."
    fi
    exit 0
fi

command -v cmake >/dev/null 2>&1 || { echo "Error: cmake 3.24+ is required." >&2; exit 1; }
if command -v python3 >/dev/null 2>&1; then
    PYTHON_BIN="$(command -v python3)"
elif command -v python >/dev/null 2>&1; then
    PYTHON_BIN="$(command -v python)"
else
    echo "Error: python3 (3.10+) is required." >&2
    exit 1
fi

if [ "${SKIP_SUBMODULES}" -eq 0 ]; then
    if [ ! -f "${REPO_ROOT}/src/third_party/llvm/llvm/CMakeLists.txt" ] || \
       [ ! -f "${REPO_ROOT}/src/third_party/spdlog/CMakeLists.txt" ] || \
       [ ! -f "${REPO_ROOT}/src/third_party/utf8proc/CMakeLists.txt" ]; then
        command -v git >/dev/null 2>&1 || { echo "Error: git is required to initialize submodules." >&2; exit 1; }
        log_step "Initializing third-party git submodules..."
        git -C "${REPO_ROOT}" submodule update --init --recursive
    fi
fi

if [ -z "${BUILD_DIR}" ]; then
    BUILD_DIR="${REPO_ROOT}/build-install"
fi

if [ "${CLEAN_BUILD}" -eq 1 ] && [ -d "${BUILD_DIR}" ]; then
    log_step "Cleaning existing build directory: ${BUILD_DIR}"
    rm -rf "${BUILD_DIR}"
fi

if [ -z "${JOBS}" ]; then
    JOBS="$(detect_cpus)"
fi

CMAKE_ARGS=(
    -S "${REPO_ROOT}"
    -B "${BUILD_DIR}"
    -DCMAKE_BUILD_TYPE="${BUILD_TYPE}"
    -DBUILD_TESTING=OFF
    -DINK_BUILD_MODE="${BUILD_MODE}"
    -DINK_ENABLE_LLD="${ENABLE_LLD}"
    -DINK_ENABLE_CLANG_IMPORT="${ENABLE_CLANG_IMPORT}"
)

if command -v ninja >/dev/null 2>&1; then
    CMAKE_ARGS+=(-G Ninja)
fi

if [ -z "${CXX:-}" ] && [ -z "${CC:-}" ]; then
    OS_NAME="$(uname -s)"
    if [ "${OS_NAME}" = "Linux" ]; then
        for ver in 15 14; do
            if command -v "g++-${ver}" >/dev/null 2>&1 && command -v "gcc-${ver}" >/dev/null 2>&1; then
                CMAKE_ARGS+=(-DCMAKE_C_COMPILER="gcc-${ver}" -DCMAKE_CXX_COMPILER="g++-${ver}")
                break
            fi
        done
    elif [ "${OS_NAME}" = "Darwin" ]; then
        MACOS_ARCH="$(uname -m)"
        if [ "${MACOS_ARCH}" = "arm64" ] || [ "${MACOS_ARCH}" = "aarch64" ]; then
            CMAKE_ARGS+=(-DLLVM_DEFAULT_TARGET_TRIPLE=aarch64-apple-darwin)
        elif [ "${MACOS_ARCH}" = "x86_64" ]; then
            CMAKE_ARGS+=(-DLLVM_DEFAULT_TARGET_TRIPLE=x86_64-apple-darwin)
        fi
        # Prefer AppleClang 17+ (Xcode 16.3+) for C++23 deducing this & std::forward_like with system libc++.
        APPLE_MAJOR="$(clang++ --version 2>/dev/null | sed -n 's/.*clang version \([0-9]*\).*/\1/p' | head -n 1 || true)"
        if [ -n "${APPLE_MAJOR}" ] && [ "${APPLE_MAJOR}" -lt 17 ]; then
            for xcode_app in /Applications/Xcode*.app; do
                if [ -x "${xcode_app}/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/clang++" ]; then
                    cand_ver="$("${xcode_app}/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/clang++" --version 2>/dev/null | sed -n 's/.*clang version \([0-9]*\).*/\1/p' | head -n 1 || true)"
                    if [ -n "${cand_ver}" ] && [ "${cand_ver}" -ge 17 ]; then
                        export DEVELOPER_DIR="${xcode_app}/Contents/Developer"
                        break
                    fi
                fi
            done
        fi
    fi
fi

log_step "Configuring Ink ${VERSION} (${BUILD_TYPE}, mode=${BUILD_MODE}, LLD=${ENABLE_LLD})..."
cmake "${CMAKE_ARGS[@]}"

log_step "Building Ink toolchain and runtime library (jobs=${JOBS})..."
cmake --build "${BUILD_DIR}" --target ink_toolchain --parallel "${JOBS}"

STAGE_ROOT="$(mktemp -d "${TMPDIR:-/tmp}/ink-stage.XXXXXX")"
trap 'rm -rf "${STAGE_ROOT}"' EXIT INT TERM
STAGE_DIR="${STAGE_ROOT}/toolchain"

STAGE_CMD=(
    "${PYTHON_BIN}"
    "${REPO_ROOT}/scripts/package_release.py"
    stage
    --build-dir "${BUILD_DIR}"
    --stage-dir "${STAGE_DIR}"
    --version "${VERSION}"
)
if [ "${SKIP_VERIFY}" -eq 1 ]; then
    STAGE_CMD+=(--skip-verify)
fi

log_step "Installing Ink components and building standard library sysroot..."
"${STAGE_CMD[@]}"

INSTALL_CMD=(sh "${STAGE_DIR}/install.sh" --yes --ink-home "${INK_HOME_DIR}")
if [ -n "${PREFIX}" ]; then
    INSTALL_CMD+=(--prefix "${PREFIX}")
fi
if [ "${NO_PATH}" -eq 1 ]; then
    INSTALL_CMD+=(--no-path)
fi

log_step "Running installer..."
"${INSTALL_CMD[@]}"
