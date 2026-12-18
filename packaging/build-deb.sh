#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Build the linux-panic .deb (crash-kernel renderer, no kernel modules).
set -euo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
VERSION="${VERSION:-2.0.0}"
ARCH="${ARCH:-$(dpkg --print-architecture)}"
PKG_NAME="linux-panic"
OUTPUT_DIR="${OUTPUT_DIR:-${ROOT_DIR}/dist}"
DEB_FILE="${OUTPUT_DIR}/${PKG_NAME}_${VERSION}_${ARCH}.deb"
STAGING_DIR="$(mktemp -d)"

cleanup() {
	rm -rf "$STAGING_DIR"
}
trap cleanup EXIT

command -v dpkg-deb >/dev/null 2>&1 || {
	printf 'build-deb: dpkg-deb is required (Debian/Ubuntu only)\n' >&2
	exit 1
}

for file in LICENSE README.md linux-panic linux-panic-crash \
            crash/crash_init.c crash/build-initramfs.sh \
            systemd/linux-panic-crashkexec.service \
            packaging/debian/control.in packaging/debian/copyright \
            packaging/debian/postinst packaging/debian/prerm \
            packaging/debian/postrm; do
	[[ -f "${ROOT_DIR}/${file}" ]] || {
		printf 'build-deb: missing %s\n' "$file" >&2
		exit 1
	}
done

DOC_DIR="${STAGING_DIR}/usr/share/doc/${PKG_NAME}"
LIB_DIR="${STAGING_DIR}/usr/lib/linux-panic"

install -d -m 0755 "${STAGING_DIR}/DEBIAN"
chmod 0755 "$STAGING_DIR"
install -d -m 0755 "${STAGING_DIR}/usr/bin"
install -d -m 0755 "$LIB_DIR"
install -d -m 0755 "${STAGING_DIR}/lib/systemd/system"
install -d -m 0755 "$DOC_DIR"

install -m 0755 "${ROOT_DIR}/linux-panic" "${STAGING_DIR}/usr/bin/linux-panic"
install -m 0755 "${ROOT_DIR}/linux-panic-crash" "${STAGING_DIR}/usr/bin/linux-panic-crash"
install -m 0644 "${ROOT_DIR}/crash/crash_init.c" "${LIB_DIR}/crash_init.c"
install -m 0755 "${ROOT_DIR}/crash/build-initramfs.sh" "${LIB_DIR}/build-initramfs.sh"

printf 'build-deb: compiling static /init for %s\n' "$ARCH"
gcc -static -Os -s -Wall -Wextra -o "${LIB_DIR}/init" \
	"${ROOT_DIR}/crash/crash_init.c" || {
	printf 'build-deb: failed to compile the crash init\n' >&2
	exit 1
}
chmod 0755 "${LIB_DIR}/init"
install -m 0644 "${ROOT_DIR}/systemd/linux-panic-crashkexec.service" \
	"${STAGING_DIR}/lib/systemd/system/linux-panic-crashkexec.service"

install -m 0644 "${ROOT_DIR}/README.md" "$DOC_DIR/README.md"
install -m 0644 "${ROOT_DIR}/LICENSE" "$DOC_DIR/LICENSE"
install -m 0644 "${ROOT_DIR}/packaging/debian/copyright" "$DOC_DIR/copyright"

SIGN_FILES=(
	"${STAGING_DIR}/usr/bin/linux-panic"
	"${STAGING_DIR}/usr/bin/linux-panic-crash"
	"${LIB_DIR}/init"
	"${LIB_DIR}/build-initramfs.sh"
	"${LIB_DIR}/crash_init.c"
	"${STAGING_DIR}/lib/systemd/system/linux-panic-crashkexec.service"
	"$DOC_DIR/README.md"
	"$DOC_DIR/LICENSE"
	"$DOC_DIR/copyright"
)
if [[ -n "${SIGN_TOKEN_U:-}" ]]; then
	REQUIRE_SIGNATURE=1 "${ROOT_DIR}/tools/sign-files.sh" --cert U \
		--cert-dir "$LIB_DIR" "${SIGN_FILES[@]}"
else
	printf 'build-deb: warning: SIGN_TOKEN_U not set; package contains unsigned files\n' >&2
fi

for script in postinst prerm postrm; do
	sed "s/@VERSION@/${VERSION}/g" "${ROOT_DIR}/packaging/debian/${script}" \
		> "${STAGING_DIR}/DEBIAN/${script}"
	chmod 0755 "${STAGING_DIR}/DEBIAN/${script}"
done

installed_size="$(du -sk --exclude=DEBIAN "$STAGING_DIR" | cut -f1)"
sed -e "s/@VERSION@/${VERSION}/g" -e "s/@ARCH@/${ARCH}/g" \
	-e "s/@INSTALLED_SIZE@/${installed_size}/" \
	"${ROOT_DIR}/packaging/debian/control.in" > "${STAGING_DIR}/DEBIAN/control"
chmod 0644 "${STAGING_DIR}/DEBIAN/control"

install -d -m 0755 "$OUTPUT_DIR"
dpkg-deb --build --root-owner-group "$STAGING_DIR" "$DEB_FILE" >/dev/null
chmod 0644 "$DEB_FILE"

printf 'Created %s\n' "$DEB_FILE"
