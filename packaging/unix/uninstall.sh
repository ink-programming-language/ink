#!/bin/sh
set -eu

SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
INK_HOME_ARG=""
PREFIX_ARG=""
ASSUME_YES=0

usage() {
    cat <<'EOF'
Ink Toolchain Uninstaller (Linux / macOS)

Usage:
  ./uninstall.sh [OPTIONS]

Options:
  --prefix <DIR>      Installation directory to remove (default: script directory)
  --ink-home <DIR>    Override INK_HOME directory (default: $INK_HOME or $HOME/.ink)
  -y, --yes           Run without prompting
  -h, --help          Show this help message
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        --prefix) PREFIX_ARG="$2"; shift 2 ;;
        --ink-home) INK_HOME_ARG="$2"; shift 2 ;;
        -y|--yes) ASSUME_YES=1; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Error: unknown option '$1'" >&2; usage >&2; exit 2 ;;
    esac
done

if [ -n "${INK_HOME_ARG}" ]; then
    INK_HOME_DIR="${INK_HOME_ARG}"
elif [ -n "${INK_HOME:-}" ]; then
    INK_HOME_DIR="${INK_HOME}"
else
    INK_HOME_DIR="${HOME}/.ink"
fi

INSTALL_DIR="${PREFIX_ARG:-${SCRIPT_DIR}}"

if [ "${ASSUME_YES}" -eq 0 ] && [ -t 0 ]; then
    printf 'Uninstall Ink toolchain from %s? [y/N] ' "${INSTALL_DIR}"
    read -r REPLY || REPLY=""
    case "${REPLY}" in
        y|Y|yes|YES) ;;
        *) echo "Uninstall cancelled."; exit 0 ;;
    esac
fi

strip_profile_block() {
    profile_file="$1"
    [ -f "${profile_file}" ] || return 0
    marker_begin="# >>> ink toolchain >>>"
    marker_end="# <<< ink toolchain <<<"
    tmp_file="${profile_file}.ink.tmp.$$"
    awk -v b="${marker_begin}" -v e="${marker_end}" '
        $0 == b { skip = 1; next }
        $0 == e { skip = 0; next }
        !skip { print }
    ' "${profile_file}" > "${tmp_file}"
    mv "${tmp_file}" "${profile_file}"
}

for rc in "${HOME}/.profile" "${HOME}/.bashrc" "${HOME}/.bash_profile" "${HOME}/.zshrc" "${HOME}/.config/fish/config.fish"; do
    strip_profile_block "${rc}"
done

if [ -L "${INK_HOME_DIR}/current" ]; then
    LINK_TARGET="$(readlink "${INK_HOME_DIR}/current" || true)"
    TC_BASENAME="$(basename -- "${INSTALL_DIR}")"
    if [ "${LINK_TARGET}" = "toolchains/${TC_BASENAME}" ] || [ "${LINK_TARGET}" = "${INSTALL_DIR}" ]; then
        rm -f "${INK_HOME_DIR}/current"
    fi
fi

if [ -d "${INSTALL_DIR}" ]; then
    rm -rf "${INSTALL_DIR}"
fi

# Clean up env files if no toolchains remain under INK_HOME
if [ ! -e "${INK_HOME_DIR}/current" ]; then
    rm -f "${INK_HOME_DIR}/env.sh" "${INK_HOME_DIR}/env.fish"
fi

echo "Ink toolchain uninstalled from ${INSTALL_DIR}."
