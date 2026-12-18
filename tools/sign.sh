#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
#
# Sign release artifacts with the CTER remote signing service.
# Wraps tools/sign-files.sh for known labels, collects detached .sig
# files for the dist/* artifacts, and writes dist/signatures/MANIFEST.
set -euo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
OUT_DIR="${OUT_DIR:-${ROOT_DIR}/dist/signatures}"

command -v openssl >/dev/null 2>&1 || { printf 'sign: openssl is required\n' >&2; exit 1; }

say() { printf '%s\n' "$*"; }
warn() { printf 'sign: warning: %s\n' "$*" >&2; }

install -d -m 0755 "$OUT_DIR"
: > "${OUT_DIR}/MANIFEST"

sign_one() {
	local label="$1" cert="$2" file="$3" rel="$4"
	local base sig

	[[ -f "$file" ]] || { warn "missing ${rel}"; return 0; }
	base="$(basename -- "$file")"
	sig="${file}.sig"

	printf '==> %s\n' "$rel"
	"${ROOT_DIR}/tools/sign-files.sh" --cert "$cert" "$file" || {
		warn "failed to sign ${rel}"
		return 1
	}
	if [[ -f "$sig" ]]; then
		mv "$sig" "${OUT_DIR}/${base}.sig"
		chmod 0644 "${OUT_DIR}/${base}.sig"
		printf '%s\t%s\n' "${base}.sig" "$rel" >> "${OUT_DIR}/MANIFEST"
		say "signed ${rel} -> ${base}.sig"
	fi
}

if [[ -z "${SIGN_TOKEN_U:-}" ]]; then
	warn "SIGN_TOKEN_U not set; userspace artifacts were not signed"
else
	U_FILES=(
		linux-panic
		linux-panic-crash
		crash/crash_init.c
		crash/build-initramfs.sh
		packaging/build-deb.sh
		packaging/debian/control.in
		packaging/debian/copyright
		packaging/debian/postinst
		packaging/debian/postrm
		packaging/debian/prerm
		systemd/linux-panic-crashkexec.service
		tools/package.sh
		tools/sign-files.sh
		tools/sign.sh
		tools/verify-signatures.sh
	)
	for f in "${U_FILES[@]}"; do
		sign_one "userspace" "U" "${ROOT_DIR}/${f}" "$f" || true
	done
	for f in dist/*.deb dist/*.tar.gz dist/SHA256SUMS; do
		[[ -f "$ROOT_DIR/$f" ]] && sign_one "userspace" "U" "$ROOT_DIR/$f" "$f" || true
	done

	# 取第一个已签文件的叶子证书
	SF_TMP="$(mktemp -d)"
	chmod 0700 "$SF_TMP"
	first="${U_FILES[0]}"
	"${ROOT_DIR}/tools/sign-files.sh" --cert U --cert-dir "$SF_TMP" \
		"${ROOT_DIR}/${first}" >/dev/null 2>&1 || true
	rm -f "${ROOT_DIR}/${first}.sig"
	if [[ -f "$SF_TMP/CTER-Userspace-Signing-Cert.pem" ]]; then
		mv "$SF_TMP/CTER-Userspace-Signing-Cert.pem" \
			"${OUT_DIR}/CTER-Userspace-Signing-Cert.pem"
		chmod 0644 "${OUT_DIR}/CTER-Userspace-Signing-Cert.pem"
		say "userspace signing cert: ${OUT_DIR}/CTER-Userspace-Signing-Cert.pem"
	fi
	rm -rf "$SF_TMP"
fi

if [[ -z "${SIGN_TOKEN_K:-}" ]]; then
	warn "SIGN_TOKEN_K not set; kernel modules were not signed"
else
	mapfile -t K_MODULES < <(find "$ROOT_DIR" -type f -name '*.ko' \
		-not -path "${ROOT_DIR}/.git/*" | sort)
	if [[ ${#K_MODULES[@]} -eq 0 ]]; then
		say "no .ko files present; the kernel-module certificate is unused"
	else
		for path in "${K_MODULES[@]}"; do
			rel="${path#"$ROOT_DIR"/}"
			sign_one "kernel_module" "K" "$path" "$rel" || true
		done

		SF_TMP="$(mktemp -d)"
		chmod 0700 "$SF_TMP"
		"${ROOT_DIR}/tools/sign-files.sh" --cert K --cert-dir "$SF_TMP" "${K_MODULES[0]}" >/dev/null || true
		if [[ -f "$SF_TMP/CTER-Kernel-Module-Signing-Cert.pem" ]]; then
			mv "$SF_TMP/CTER-Kernel-Module-Signing-Cert.pem" \
				"${OUT_DIR}/CTER-Kernel-Module-Signing-Cert.pem"
			chmod 0644 "${OUT_DIR}/CTER-Kernel-Module-Signing-Cert.pem"
			say "kernel-module signing cert: ${OUT_DIR}/CTER-Kernel-Module-Signing-Cert.pem"
		fi
		rm -rf "$SF_TMP"
	fi
fi

say "signature manifest: ${OUT_DIR}/MANIFEST"
