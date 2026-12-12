#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
#
# Sign release artifacts with the CTER code-signing certificates.
#
#   U_PFX=/path/to/userspace.pfx K_PFX=/path/to/kernel-module.pfx tools/sign.sh
#
# The PFX files are only read; private keys are extracted into a temporary
# directory with mode 0700 and removed on exit.  Never commit a .pfx.
set -euo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
OUT_DIR="${OUT_DIR:-${ROOT_DIR}/dist/signatures}"
U_PFX="${U_PFX:-}"
K_PFX="${K_PFX:-}"
PFX_PASS="${PFX_PASS:-}"

command -v openssl >/dev/null 2>&1 || {
	printf 'sign: openssl is required\n' >&2
	exit 1
}

TMP="$(mktemp -d)"
chmod 0700 "$TMP"
cleanup() {
	rm -rf "$TMP"
}
trap cleanup EXIT

say() { printf '%s\n' "$*"; }
warn() { printf 'sign: warning: %s\n' "$*" >&2; }

extract_pfx() {
	local pfx="$1" prefix="$2"

	openssl pkcs12 -in "$pfx" -nokeys -clcerts -passin "pass:${PFX_PASS}" \
		-out "${TMP}/${prefix}-leaf.pem" >/dev/null 2>&1 ||
		return 1
	openssl pkcs12 -in "$pfx" -nokeys -cacerts -passin "pass:${PFX_PASS}" \
		-out "${TMP}/${prefix}-ca.pem" >/dev/null 2>&1 || true
	openssl pkcs12 -in "$pfx" -nokeys -passin "pass:${PFX_PASS}" \
		-out "${TMP}/${prefix}-chain.pem" >/dev/null 2>&1 ||
		return 1
	openssl pkcs12 -in "$pfx" -nocerts -nodes -passin "pass:${PFX_PASS}" \
		-out "${TMP}/${prefix}-key.pem" >/dev/null 2>&1 ||
		return 1
	chmod 0600 "${TMP}/${prefix}-key.pem"

	if [[ ! -s "${TMP}/${prefix}-ca.pem" ]]; then
		cp "${TMP}/${prefix}-leaf.pem" "${TMP}/${prefix}-ca.pem"
	fi
	[[ -s "${TMP}/${prefix}-leaf.pem" && -s "${TMP}/${prefix}-key.pem" ]]
}

sign_file() {
	local prefix="$1" file="$2" rel="$3"
	local base sig

	[[ -f "$file" ]] || {
		warn "missing ${rel}"
		return 0
	}
	base="$(basename -- "$file")"
	sig="${OUT_DIR}/${base}.sig"
	openssl cms -sign -binary -in "$file" -out "$sig" -outform DER -md sha256 \
		-signer "${TMP}/${prefix}-leaf.pem" \
		-inkey "${TMP}/${prefix}-key.pem" \
		-certfile "${TMP}/${prefix}-ca.pem" \
		-nosmimecap >/dev/null 2>&1 ||
		{
			warn "failed to sign ${rel}"
			return 1
		}
	openssl cms -verify -binary -inform DER -in "$sig" -content "$file" \
		-CAfile "${TMP}/${prefix}-ca.pem" -purpose any -out /dev/null \
		>/dev/null 2>&1 ||
		{
			warn "signature self-check failed for ${rel}"
			return 1
		}
	printf '%s\t%s\n' "${base}.sig" "$rel" >> "${OUT_DIR}/MANIFEST"
	say "signed ${rel} -> ${base}.sig"
}

install -d -m 0755 "$OUT_DIR"
: > "${OUT_DIR}/MANIFEST"

if [[ -n "$U_PFX" && -f "$U_PFX" ]]; then
	extract_pfx "$U_PFX" u || {
		printf 'sign: cannot read userspace PFX\n' >&2
		exit 1
	}
	cp "${TMP}/u-chain.pem" "${OUT_DIR}/CTER-Userspace-chain.pem"
	cp "${TMP}/u-ca.pem" "${OUT_DIR}/CTER-Userspace-ca.pem"
	chmod 0644 "${OUT_DIR}/CTER-Userspace-chain.pem" \
		"${OUT_DIR}/CTER-Userspace-ca.pem"
	say "userspace certificate chain: ${OUT_DIR}/CTER-Userspace-chain.pem"

	U_FILES=(
		linux-panic
		linux-panic-crash
		crash/crash_init.c
		crash/build-initramfs.sh
		packaging/build-deb.sh
		tools/package.sh
		tools/sign-files.sh
		systemd/linux-panic-crashkexec.service
		README.md
		LICENSE
		dist/SHA256SUMS
	)
	for f in dist/*.deb dist/*.tar.gz; do
		[[ -f "$ROOT_DIR/$f" ]] && U_FILES+=("$f")
	done

	for rel in "${U_FILES[@]}"; do
		sign_file u "${ROOT_DIR}/${rel}" "$rel"
	done
else
	warn "U_PFX not set or not found; userspace artifacts were not signed"
fi

if [[ -n "$K_PFX" && -f "$K_PFX" ]]; then
	extract_pfx "$K_PFX" k || {
		printf 'sign: cannot read kernel-module PFX\n' >&2
		exit 1
	}
	cp "${TMP}/k-chain.pem" "${OUT_DIR}/CTER-Kernel-Module-chain.pem"
	cp "${TMP}/k-ca.pem" "${OUT_DIR}/CTER-Kernel-Module-ca.pem"
	chmod 0644 "${OUT_DIR}/CTER-Kernel-Module-chain.pem" \
		"${OUT_DIR}/CTER-Kernel-Module-ca.pem"
	say "kernel-module certificate chain: ${OUT_DIR}/CTER-Kernel-Module-chain.pem"

	mapfile -t K_MODULES < <(find "$ROOT_DIR" -type f -name '*.ko' \
		-not -path "$ROOT_DIR/.git/*" | sort)
	if [[ ${#K_MODULES[@]} -eq 0 ]]; then
		say "no .ko files present; the kernel-module certificate is unused"
	else
		for path in "${K_MODULES[@]}"; do
			rel="${path#"$ROOT_DIR"/}"
			sign_file k "$path" "$rel"
		done
	fi
else
	warn "K_PFX not set or not found; kernel modules were not signed"
fi

say "signature manifest: ${OUT_DIR}/MANIFEST"
