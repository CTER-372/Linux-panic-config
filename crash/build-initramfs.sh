#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
#
# Build the minimal initramfs used by the linux-panic crash kernel.
#
# Usage: build-initramfs.sh [output.img]
#
# The archive contains:
#   /init            static blue-screen renderer
#   /modules.first   display modules tried first (simpledrm)
#   /modules.native  modules of the real GPU driver, last resort
set -euo pipefail

HERE="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
OUT="${1:-${HERE}/crash-initramfs.img}"
TMP="$(mktemp -d)"

cleanup() {
	rm -rf "$TMP"
}
trap cleanup EXIT

fail() {
	printf 'build-initramfs: %s\n' "$*" >&2
	exit 1
}

command -v cpio >/dev/null 2>&1 || fail "cpio is required"
command -v modprobe >/dev/null 2>&1 || fail "modprobe (kmod) is required"
[[ -f "${HERE}/crash_init.c" ]] || fail "crash_init.c not found next to this script"

FIRST_LIST="${TMP}/modules.first"
NATIVE_LIST="${TMP}/modules.native"
: > "$FIRST_LIST"
: > "$NATIVE_LIST"

mkdir -p "${TMP}/mods" "$(dirname -- "$OUT")"

if [[ -x "${HERE}/init" ]]; then
	printf 'build-initramfs: using prebuilt /init\n'
	cp "${HERE}/init" "${TMP}/init"
	chmod 0755 "${TMP}/init"
else
	command -v gcc >/dev/null 2>&1 ||
		fail "gcc is required (or install the prebuilt package)"
	printf 'build-initramfs: compiling /init\n'
	gcc -static -Os -s -Wall -Wextra -o "${TMP}/init" \
		"${HERE}/crash_init.c" ||
		fail "failed to compile /init (needs libc6-dev)"
fi

decompress_module() {
	local src="$1" dst="$2"

	case "$src" in
	*.zst)
		command -v zstd >/dev/null 2>&1 || return 1
		zstd -d -q -c "$src" > "$dst"
		;;
	*.xz)
		command -v xz >/dev/null 2>&1 || return 1
		xz -d -c "$src" > "$dst"
		;;
	*.gz)
		command -v gzip >/dev/null 2>&1 || return 1
		gzip -d -c "$src" > "$dst"
		;;
	*.ko)
		cp "$src" "$dst"
		;;
	*)
		return 1
		;;
	esac
}

# Copy a module and its dependencies, in modprobe's dependency order.
MOD_SEQ=0
add_module_tree() {
	local mod="$1" manifest="$2"
	local line path base rel dst

	while IFS= read -r line; do
		[[ "$line" == insmod\ * ]] || continue
		path="${line#insmod }"
		path="${path%% *}"
		[[ -n "$path" && -f "$path" ]] || continue
		base="$(basename -- "$path")"
		base="${base%.zst}"
		base="${base%.xz}"
		base="${base%.gz}"
		rel="/mods/$(printf '%03d' "$MOD_SEQ")-${base}"
		dst="${TMP}${rel}"
		if decompress_module "$path" "$dst"; then
			printf '%s\n' "$rel" >> "$manifest"
			MOD_SEQ=$((MOD_SEQ + 1))
		else
			rm -f "$dst"
		fi
	done < <(modprobe --show-depends "$mod" 2>/dev/null || true)
}

printf 'build-initramfs: collecting display modules\n'
add_module_tree simpledrm "$FIRST_LIST"

# pstore is how the crash kernel recovers the last lines of the panic log.
add_module_tree pstore "$FIRST_LIST"
add_module_tree efi_pstore "$FIRST_LIST"

driver=""
for d in /sys/class/drm/card*/device/driver; do
	[[ -e "$d" ]] || continue
	driver="$(basename "$(readlink -f "$d")")"
	break
done
if [[ -n "$driver" && "$driver" != "simpledrm" ]]; then
	printf 'build-initramfs: native display driver: %s\n' "$driver"
	add_module_tree "$driver" "$NATIVE_LIST"
fi

printf 'build-initramfs: writing %s\n' "$OUT"
(
	cd "$TMP"
	find . -mindepth 1 -printf '%P\n' |
		cpio -o -H newc --quiet |
		gzip -9n > "${OUT}.tmp"
)

[[ -s "${OUT}.tmp" ]] || fail "produced an empty archive"
mv "${OUT}.tmp" "$OUT"
chmod 0644 "$OUT"

printf 'build-initramfs: done: %s (%s bytes, %s first modules, %s native modules)\n' \
	"$OUT" "$(stat -c %s "$OUT")" \
	"$(wc -l < "$FIRST_LIST")" "$(wc -l < "$NATIVE_LIST")"
