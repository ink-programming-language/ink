#!/bin/sh
set -eu

SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
META_FILE="${SCRIPT_DIR}/share/ink/release_metadata.json"

PREFIX=""
INK_HOME_ARG=""
NO_PATH=0
ASSUME_YES=0
UNINSTALL=0

usage() {
    cat <<'EOF'
Ink Toolchain Installer (Linux / macOS)

Usage:
  ./install.sh [OPTIONS]

Options:
  --prefix <DIR>      Install to a custom directory (default: $INK_HOME/toolchains/<ver>-<triple>)
  --ink-home <DIR>    Override INK_HOME directory (default: $INK_HOME or $HOME/.ink)
  --no-path           Do not modify shell profile files
  -y, --yes           Run non-interactively without prompting
  --uninstall         Uninstall this Ink version and remove shell profile entries
  -h, --help          Show this help message
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        --prefix) PREFIX="$2"; shift 2 ;;
        --ink-home) INK_HOME_ARG="$2"; shift 2 ;;
        --no-path) NO_PATH=1; shift ;;
        -y|--yes) ASSUME_YES=1; shift ;;
        --uninstall) UNINSTALL=1; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Error: unknown option '$1'" >&2; usage >&2; exit 2 ;;
    esac
done

json_field() {
    key="$1"
    file="$2"
    sed -n 's/.*"'"${key}"'"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' "${file}" | head -n 1
}

if [ ! -f "${META_FILE}" ]; then
    echo "Error: missing release metadata at ${META_FILE}" >&2
    exit 1
fi

VERSION="$(json_field version "${META_FILE}")"
TRIPLE="$(json_field target_triple "${META_FILE}")"
TOOLCHAIN_NAME="${VERSION}-${TRIPLE}"

if [ -n "${INK_HOME_ARG}" ]; then
    INK_HOME_DIR="${INK_HOME_ARG}"
elif [ -n "${INK_HOME:-}" ]; then
    INK_HOME_DIR="${INK_HOME}"
else
    INK_HOME_DIR="${HOME}/.ink"
fi

REGISTER_INKUP=0
if [ -n "${PREFIX}" ]; then
    INSTALL_DIR="${PREFIX}"
    BIN_PATH_ENTRY="${INSTALL_DIR}/bin"
    ENV_DIR="${INSTALL_DIR}"
else
    INSTALL_DIR="${INK_HOME_DIR}/toolchains/${TOOLCHAIN_NAME}"
    BIN_PATH_ENTRY="${INK_HOME_DIR}/current/bin"
    ENV_DIR="${INK_HOME_DIR}"
    REGISTER_INKUP=1
fi

if [ "${UNINSTALL}" -eq 1 ]; then
    if [ -x "${INSTALL_DIR}/uninstall.sh" ]; then
        exec sh "${INSTALL_DIR}/uninstall.sh" --yes --ink-home "${INK_HOME_DIR}" --prefix "${INSTALL_DIR}"
    elif [ -x "${SCRIPT_DIR}/uninstall.sh" ]; then
        exec sh "${SCRIPT_DIR}/uninstall.sh" --yes --ink-home "${INK_HOME_DIR}" --prefix "${INSTALL_DIR}"
    else
        echo "Error: uninstall script not found." >&2
        exit 1
    fi
fi

if [ "${ASSUME_YES}" -eq 0 ] && [ -t 0 ]; then
    printf 'Install Ink %s (%s) into %s? [Y/n] ' "${VERSION}" "${TRIPLE}" "${INSTALL_DIR}"
    read -r REPLY || REPLY=""
    case "${REPLY}" in
        n|N|no|NO) echo "Installation cancelled."; exit 0 ;;
    esac
fi

echo "==> Installing Ink ${VERSION} (${TRIPLE}) to ${INSTALL_DIR}..."
mkdir -p "$(dirname -- "${INSTALL_DIR}")"

if [ "${SCRIPT_DIR}" != "${INSTALL_DIR}" ]; then
    rm -rf "${INSTALL_DIR}"
    mkdir -p "${INSTALL_DIR}"
    for item in bin lib include share toolchain-manifest.toml uninstall.sh; do
        if [ -e "${SCRIPT_DIR}/${item}" ]; then
            cp -R "${SCRIPT_DIR}/${item}" "${INSTALL_DIR}/${item}"
        fi
    done
fi

chmod +x "${INSTALL_DIR}/bin/"* 2>/dev/null || true
if [ -f "${INSTALL_DIR}/uninstall.sh" ]; then
    chmod +x "${INSTALL_DIR}/uninstall.sh"
fi

if [ "${REGISTER_INKUP}" -eq 1 ]; then
    mkdir -p "${INK_HOME_DIR}"
    rm -rf "${INK_HOME_DIR}/current"
    ln -s "toolchains/${TOOLCHAIN_NAME}" "${INK_HOME_DIR}/current"
    if [ -x "${INSTALL_DIR}/bin/inkup" ]; then
        "${INSTALL_DIR}/bin/inkup" --ink-home "${INK_HOME_DIR}" default "${TOOLCHAIN_NAME}" >/dev/null
    fi
fi

write_env_files() {
    mkdir -p "${ENV_DIR}"
    cat > "${ENV_DIR}/env.sh" <<EOF
# Ink toolchain environment (managed by Ink installer)
export INK_HOME="${INK_HOME_DIR}"
case ":\${PATH}:" in
    *:"${BIN_PATH_ENTRY}":*) ;;
    *) export PATH="${BIN_PATH_ENTRY}:\${PATH}" ;;
esac
EOF

    cat > "${ENV_DIR}/env.fish" <<EOF
# Ink toolchain environment (managed by Ink installer)
set -gx INK_HOME "${INK_HOME_DIR}"
if not contains "${BIN_PATH_ENTRY}" \$PATH
    set -gx PATH "${BIN_PATH_ENTRY}" \$PATH
end
EOF
}

upsert_profile_block() {
    profile_file="$1"
    source_line="$2"
    marker_begin="# >>> ink toolchain >>>"
    marker_end="# <<< ink toolchain <<<"

    mkdir -p "$(dirname -- "${profile_file}")"
    tmp_file="${profile_file}.ink.tmp.$$"
    if [ -f "${profile_file}" ]; then
        awk -v b="${marker_begin}" -v e="${marker_end}" '
            $0 == b { skip = 1; next }
            $0 == e { skip = 0; next }
            !skip { print }
        ' "${profile_file}" > "${tmp_file}"
    else
        : > "${tmp_file}"
    fi
    {
        printf '\n%s\n' "${marker_begin}"
        printf '%s\n' "${source_line}"
        printf '%s\n' "${marker_end}"
    } >> "${tmp_file}"
    mv "${tmp_file}" "${profile_file}"
}

if [ "${NO_PATH}" -eq 0 ]; then
    echo "==> Configuring shell environment (${ENV_DIR}/env.sh)..."
    write_env_files
    POSIX_LINE="[ -f \"${ENV_DIR}/env.sh\" ] && . \"${ENV_DIR}/env.sh\""
    FISH_LINE="test -f \"${ENV_DIR}/env.fish\"; and source \"${ENV_DIR}/env.fish\""

    upsert_profile_block "${HOME}/.profile" "${POSIX_LINE}"
    if [ -f "${HOME}/.bashrc" ] || [ "$(basename -- "${SHELL:-}")" = "bash" ]; then
        upsert_profile_block "${HOME}/.bashrc" "${POSIX_LINE}"
    fi
    if [ -f "${HOME}/.bash_profile" ]; then
        upsert_profile_block "${HOME}/.bash_profile" "${POSIX_LINE}"
    fi
    if [ -f "${HOME}/.zshrc" ] || [ "$(basename -- "${SHELL:-}")" = "zsh" ] || [ "$(uname -s)" = "Darwin" ]; then
        upsert_profile_block "${HOME}/.zshrc" "${POSIX_LINE}"
    fi
    if [ -d "${HOME}/.config/fish" ] || [ "$(basename -- "${SHELL:-}")" = "fish" ]; then
        upsert_profile_block "${HOME}/.config/fish/config.fish" "${FISH_LINE}"
    fi
fi

echo ""
echo "Ink ${VERSION} (${TRIPLE}) installed successfully!"
echo "  Install Dir : ${INSTALL_DIR}"
echo "  Bin Dir     : ${BIN_PATH_ENTRY}"
echo "  Sysroot     : ${INSTALL_DIR}/lib/ink/sysroot/${TRIPLE}"
if [ "${REGISTER_INKUP}" -eq 1 ]; then
    echo "  INK_HOME    : ${INK_HOME_DIR} (default toolchain: ${TOOLCHAIN_NAME})"
fi
if [ "${NO_PATH}" -eq 0 ]; then
    echo "  Activate now: . \"${ENV_DIR}/env.sh\""
fi
echo "  Uninstall   : sh \"${INSTALL_DIR}/uninstall.sh\""
echo ""
"${INSTALL_DIR}/bin/ink" --version || true
