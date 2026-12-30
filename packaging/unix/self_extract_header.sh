#!/bin/sh
set -eu

INK_VERSION="@@INK_VERSION@@"
INK_TRIPLE="@@INK_TRIPLE@@"
PAYLOAD_SHA256="@@PAYLOAD_SHA256@@"
BUNDLE_DIR_NAME="ink-${INK_VERSION}-${INK_TRIPLE}"

if [ "${1:-}" = "--help" ] || [ "${1:-}" = "-h" ]; then
    cat <<EOF
Ink Toolchain Self-Extracting Installer v${INK_VERSION} (${INK_TRIPLE})

Usage:
  ./$(basename -- "$0") [OPTIONS]

Options:
  --prefix <DIR>      Install to a custom directory (default: \$INK_HOME/toolchains/${INK_VERSION}-${INK_TRIPLE})
  --ink-home <DIR>    Override INK_HOME directory (default: \$INK_HOME or \$HOME/.ink)
  --no-path           Do not modify shell profile files
  -y, --yes           Install non-interactively
  --uninstall         Uninstall this Ink version and remove shell profile entries
  -h, --help          Show this help message
EOF
    exit 0
fi

TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/ink-installer.XXXXXX")"
cleanup() {
    rm -rf "${TMP_DIR}"
}
trap cleanup EXIT INT TERM

ARCHIVE_LINE="$(awk '/^__INK_ARCHIVE_BELOW__$/{print NR + 1; exit 0; }' "$0")"
if [ -z "${ARCHIVE_LINE}" ]; then
    echo "Error: corrupted installer archive marker." >&2
    exit 1
fi

PAYLOAD_TAR="${TMP_DIR}/payload.tar.gz"
echo "==> Extracting Ink ${INK_VERSION} (${INK_TRIPLE})..."
tail -n +"${ARCHIVE_LINE}" "$0" > "${PAYLOAD_TAR}"

verify_sha256() {
    expected="$1"
    file="$2"
    actual=""
    if command -v sha256sum >/dev/null 2>&1; then
        actual="$(sha256sum "${file}" | awk '{print $1}')"
    elif command -v shasum >/dev/null 2>&1; then
        actual="$(shasum -a 256 "${file}" | awk '{print $1}')"
    elif command -v openssl >/dev/null 2>&1; then
        actual="$(openssl dgst -sha256 "${file}" | awk '{print $NF}')"
    else
        echo "Warning: no sha256 tool found; skipping payload integrity check." >&2
        return 0
    fi
    if [ "${actual}" != "${expected}" ]; then
        echo "Error: installer payload SHA-256 mismatch!" >&2
        echo "  Expected: ${expected}" >&2
        echo "  Actual  : ${actual}" >&2
        exit 1
    fi
}

verify_sha256 "${PAYLOAD_SHA256}" "${PAYLOAD_TAR}"
tar -xzf "${PAYLOAD_TAR}" -C "${TMP_DIR}"

if [ ! -f "${TMP_DIR}/${BUNDLE_DIR_NAME}/install.sh" ]; then
    echo "Error: installer bundle missing install.sh." >&2
    exit 1
fi

sh "${TMP_DIR}/${BUNDLE_DIR_NAME}/install.sh" "$@"
exit 0
__INK_ARCHIVE_BELOW__
