#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Build a source release archive (no prebuilt kernel modules).
set -euo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
VERSION="${VERSION:-2.0.0}"
ARCH="${ARCH:-$(uname -m)}"
OUTPUT_DIR="${OUTPUT_DIR:-${ROOT_DIR}/dist}"
PACKAGE="linux-panic-${VERSION}-${ARCH}"
ARCHIVE="${OUTPUT_DIR}/${PACKAGE}.tar.gz"
STAGING_DIR="$(mktemp -d)"

cleanup() {
	rm -rf "$STAGING_DIR"
}
trap cleanup EXIT

FILES=(
	LICENSE
	README.md
	.gitignore
	linux-panic
	linux-panic-crash
	crash/crash_init.c
	crash/build-initramfs.sh
	systemd/linux-panic-crashkexec.service
	packaging/build-deb.sh
	packaging/debian/control.in
	packaging/debian/copyright
	packaging/debian/postinst
	packaging/debian/prerm
	packaging/debian/postrm
	tools/package.sh
	tools/sign.sh
	tools/sign-files.sh
)

for file in "${FILES[@]}"; do
	[[ -f "${ROOT_DIR}/${file}" ]] || {
		printf 'package: missing %s\n' "$file" >&2
		exit 1
	}
done

DEST="${STAGING_DIR}/${PACKAGE}"
install -d -m 0755 "$DEST" "$OUTPUT_DIR"

for file in "${FILES[@]}"; do
	install -D -m 0644 "${ROOT_DIR}/${file}" "${DEST}/${file}"
done

for file in linux-panic linux-panic-crash crash/build-initramfs.sh \
            packaging/build-deb.sh tools/package.sh tools/sign.sh \
            tools/sign-files.sh \
            packaging/debian/postinst packaging/debian/prerm \
            packaging/debian/postrm; do
	chmod 0755 "${DEST}/${file}"
done

SIGN_FILES=(
	"${DEST}/linux-panic"
	"${DEST}/linux-panic-crash"
	"${DEST}/crash/crash_init.c"
	"${DEST}/crash/build-initramfs.sh"
	"${DEST}/packaging/build-deb.sh"
	"${DEST}/systemd/linux-panic-crashkexec.service"
)
if [[ -n "${SIGN_TOKEN_U:-}" ]]; then
	REQUIRE_SIGNATURE=1 "${ROOT_DIR}/tools/sign-files.sh" --cert U \
		--cert-dir "${DEST}/signatures" "${SIGN_FILES[@]}"
else
	printf 'package: warning: SIGN_TOKEN_U not set; archive contains unsigned files\n' >&2
fi

tar -C "$STAGING_DIR" -czf "$ARCHIVE" "$PACKAGE"
chmod 0644 "$ARCHIVE"

printf 'Created %s\n' "$ARCHIVE"

deb=""
for f in "${OUTPUT_DIR}/linux-panic_${VERSION}_"*.deb; do
	[[ -f "$f" ]] || continue
	deb="$(basename -- "$f")"
	break
done

if [[ -n "$deb" ]]; then
	(
		cd "$OUTPUT_DIR"
		sha256sum "$deb" "$(basename -- "$ARCHIVE")" > SHA256SUMS
	)
	printf 'Created %s\n' "${OUTPUT_DIR}/SHA256SUMS"
fi
