#!/bin/sh
# SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung.
#
# Installs a prebuilt Tork CLI binary from GitHub Releases with SHA-256 verification.
#
# Usage:
#   curl -fsSL https://raw.githubusercontent.com/tork-lang/tork/main/scripts/install.sh | sh
#
# Environment variables:
#   TORK_VERSION      Release tag to install (default: latest, e.g. v0.2.0)
#   TORK_INSTALL_DIR  Destination folder (default: $HOME/.local/bin)
#   TORK_REPO         GitHub repository (default: tork-lang/tork)
#   TORK_BASE_URL     Override release download base URL (optional)

set -eu

REPO="${TORK_REPO:-tork-lang/tork}"
VERSION="${TORK_VERSION:-latest}"
INSTALL_DIR="${TORK_INSTALL_DIR:-$HOME/.local/bin}"

say() {
    printf '%s\n' "$*"
}

die() {
    printf 'tork install error: %s\n' "$*" >&2
    exit 1
}

need_cmd() {
    command -v "$1" >/dev/null 2>&1
}

download() {
    url="$1"
    dest="$2"
    if need_cmd curl; then
        curl -fsSL --retry 3 -o "$dest" "$url"
    elif need_cmd wget; then
        wget -qO "$dest" "$url"
    else
        die "curl or wget is required to download Tork"
    fi
}

resolve_latest_tag() {
    latest_url="https://github.com/${REPO}/releases/latest"
    if need_cmd curl; then
        eff=$(curl -fsSL -o /dev/null -w '%{url_effective}' "$latest_url") || die "could not resolve latest release from $latest_url"
        tag=$(printf '%s\n' "$eff" | sed 's|.*/tag/||')
    elif need_cmd wget; then
        eff=$(wget -q --max-redirect=5 --server-response --spider "$latest_url" 2>&1 | awk '/^[[:space:]]*Location:/ { loc=$2 } END { gsub(/\r/, "", loc); print loc }')
        tag=$(printf '%s\n' "$eff" | sed 's|.*/tag/||')
    else
        die "curl or wget is required to resolve the latest Tork release"
    fi
    case "$tag" in
        v*) printf '%s\n' "$tag" ;;
        *)  die "could not determine latest release tag (got '$tag'); set TORK_VERSION=vX.Y.Z explicitly" ;;
    esac
}

sha256_file() {
    file="$1"
    if need_cmd sha256sum; then
        sha256sum "$file" | awk '{ print $1 }'
    elif need_cmd shasum; then
        shasum -a 256 "$file" | awk '{ print $1 }'
    else
        die "sha256sum or shasum is required to verify download integrity"
    fi
}

detect_os() {
    u=$(uname -s)
    case "$u" in
        Darwin) printf 'darwin\n' ;;
        Linux)  printf 'linux\n' ;;
        *)      die "unsupported OS '$u' (supported: macOS, Linux; on Windows use install.ps1)" ;;
    esac
}

detect_arch() {
    m=$(uname -m)
    case "$m" in
        arm64|aarch64) printf 'arm64\n' ;;
        x86_64|amd64)  printf 'x64\n' ;;
        *)             die "unsupported architecture '$m' (supported: arm64, x64)" ;;
    esac
}

main() {
    need_cmd tar || die "tar is required to extract the Tork archive"

    os=$(detect_os)
    arch=$(detect_arch)

    if [ "$VERSION" = "latest" ] || [ -z "$VERSION" ]; then
        if [ -n "${TORK_BASE_URL:-}" ]; then
            die "TORK_VERSION must be set when using TORK_BASE_URL"
        fi
        tag=$(resolve_latest_tag)
    else
        case "$VERSION" in
            v*) tag="$VERSION" ;;
            *)  tag="v$VERSION" ;;
        esac
    fi

    archive="tork-${tag}-${os}-${arch}.tar.gz"
    base_url="${TORK_BASE_URL:-https://github.com/${REPO}/releases/download/${tag}}"

    tmpdir=$(mktemp -d 2>/dev/null || mktemp -d -t tork-install)
    trap 'rm -rf "$tmpdir"' EXIT INT TERM HUP

    say "Downloading Tork ${tag} (${os}-${arch})..."
    download "${base_url}/${archive}" "${tmpdir}/${archive}" || die "failed to download ${base_url}/${archive}"
    download "${base_url}/SHA256SUMS.txt" "${tmpdir}/SHA256SUMS.txt" || die "failed to download ${base_url}/SHA256SUMS.txt"

    expected=$(awk -v f="$archive" '{ gsub(/^\*/, "", $2); if ($2 == f) { print $1; exit } }' "${tmpdir}/SHA256SUMS.txt")
    [ -n "$expected" ] || die "checksum for ${archive} not found in SHA256SUMS.txt"
    actual=$(sha256_file "${tmpdir}/${archive}")
    if [ "$actual" != "$expected" ]; then
        die "SHA-256 mismatch for ${archive}: expected ${expected}, got ${actual}"
    fi
    say "Verified SHA-256 checksum."

    mkdir -p "${tmpdir}/extract" "$INSTALL_DIR"
    tar -xzf "${tmpdir}/${archive}" -C "${tmpdir}/extract"

    bin_path="${tmpdir}/extract/tork"
    if [ ! -f "$bin_path" ]; then
        bin_path=$(find "${tmpdir}/extract" -maxdepth 2 -type f -name tork | head -n 1 || true)
    fi
    [ -f "$bin_path" ] || die "archive ${archive} did not contain a 'tork' binary"

    cp "$bin_path" "${INSTALL_DIR}/tork.tmp.$$"
    chmod 0755 "${INSTALL_DIR}/tork.tmp.$$"
    mv "${INSTALL_DIR}/tork.tmp.$$" "${INSTALL_DIR}/tork"

    say "Installed $("${INSTALL_DIR}/tork" --version) to ${INSTALL_DIR}/tork"

    case ":${PATH:-}:" in
        *":${INSTALL_DIR}:"*) ;;
        *)
            say ""
            say "Add ${INSTALL_DIR} to your PATH:"
            say "  export PATH=\"${INSTALL_DIR}:\$PATH\""
            ;;
    esac
}

main "$@"
