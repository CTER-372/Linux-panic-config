#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Build a complete source + prebuilt-module release archive.
set -euo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
VERSION="${VERSION:-1.1.0}"
ARCH="${ARCH:-$(uname -m)}"
OUTPUT_DIR="${OUTPUT_DIR:-${ROOT_DIR}/dist}"
PACKAGE="linux-panic-${VERSION}-${ARCH}"
ARCHIVE="${OUTPUT_DIR}/${PACKAGE}.tar.gz"
STAGING_DIR="$(mktemp -d)"

cleanup() {
	rm -rf "$STAGING_DIR"
}
trap cleanup EXIT

for tool in tar gzip sha256sum install; do
	command -v "$tool" >/dev/null 2>&1 || {
		printf 'package: missing required tool: %s\n' "$tool" >&2
		exit 1
	}
done

shopt -s nullglob
modules=("${ROOT_DIR}"/prebuilt/*.ko)
if (( ${#modules[@]} == 0 )); then
	printf 'package: no prebuilt modules found in %s/prebuilt\n' "$ROOT_DIR" >&2
	exit 1
fi

install -d -m 0755 "${STAGING_DIR}/${PACKAGE}/prebuilt"
install -d -m 0755 "${STAGING_DIR}/${PACKAGE}/tools"
install -d -m 0755 "${STAGING_DIR}/${PACKAGE}/systemd"

for file in .gitignore LICENSE Makefile README.md linux-panic linux_panic.c linux_panic.h linux_panic_guard.c systemd/linux-panic-watchdog.service; do
	if [[ ! -f "${ROOT_DIR}/${file}" ]]; then
		printf 'package: required file is missing: %s\n' "$file" >&2
		exit 1
	fi
done

install -m 0644 "${ROOT_DIR}/.gitignore" "${STAGING_DIR}/${PACKAGE}/.gitignore"
install -m 0644 "${ROOT_DIR}/LICENSE" "${STAGING_DIR}/${PACKAGE}/LICENSE"
install -m 0644 "${ROOT_DIR}/Makefile" "${STAGING_DIR}/${PACKAGE}/Makefile"
install -m 0644 "${ROOT_DIR}/README.md" "${STAGING_DIR}/${PACKAGE}/README.md"
install -m 0644 "${ROOT_DIR}/linux_panic.c" "${STAGING_DIR}/${PACKAGE}/linux_panic.c"
install -m 0644 "${ROOT_DIR}/linux_panic.h" "${STAGING_DIR}/${PACKAGE}/linux_panic.h"
install -m 0644 "${ROOT_DIR}/linux_panic_guard.c" "${STAGING_DIR}/${PACKAGE}/linux_panic_guard.c"
install -m 0644 "${ROOT_DIR}/systemd/linux-panic-watchdog.service" "${STAGING_DIR}/${PACKAGE}/systemd/linux-panic-watchdog.service"
install -m 0755 "${ROOT_DIR}/linux-panic" "${STAGING_DIR}/${PACKAGE}/linux-panic"
install -m 0755 "${ROOT_DIR}/tools/package.sh" "${STAGING_DIR}/${PACKAGE}/tools/package.sh"

for module in "${modules[@]}"; do
	install -m 0644 "$module" "${STAGING_DIR}/${PACKAGE}/prebuilt/$(basename "$module")"
done

install -d -m 0755 "$OUTPUT_DIR"
# Normalize metadata and gzip timestamps so identical inputs are reproducible.
tar --sort=name --owner=0 --group=0 --numeric-owner \
	--mtime="@${SOURCE_DATE_EPOCH:-0}" -cf - \
	-C "$STAGING_DIR" "$PACKAGE" | gzip -n -9 > "$ARCHIVE"
chmod 0644 "$ARCHIVE"

(
	cd "$OUTPUT_DIR"
	sha256sum "./${PACKAGE}.tar.gz" > SHA256SUMS
)

printf 'Created %s\n' "$ARCHIVE"
printf 'Created %s\n' "${OUTPUT_DIR}/SHA256SUMS"
