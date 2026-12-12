#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
#
# Sign files in place with a detached CMS signature (<file>.sig).
# Used by packaging/build-deb.sh and tools/package.sh so that the packages
# contain the signatures next to the signed files.
#
#   U_PFX=/path/userspace.pfx tools/sign-files.sh --cert U --cert-dir DIR file...
#
# Environment:
#   U_PFX, K_PFX   PKCS#12 files; never committed
#   PFX_PASS       PKCS#12 password (empty by default)
#   REQUIRE_SIGNATURE=1  fail instead of skipping when the PFX is missing
set -euo pipefail

CERT="U"
CERT_DIR=""
FILES=()

usage() {
	cat <<EOF
Usage: $0 [--cert U|K] [--cert-dir DIR] <file>...
EOF
}

while (( $# )); do
	case "$1" in
	--cert)
		CERT="${2:-}"
		shift 2
		;;
	--cert-dir)
		CERT_DIR="${2:-}"
		shift 2
		;;
	-h|--help)
		usage
		exit 0
		;;
	--)
		shift
		break
		;;
	-*)
		printf 'sign-files: unknown option %s\n' "$1" >&2
		exit 1
		;;
	*)
		FILES+=("$1")
		shift
		;;
	esac
done

case "$CERT" in
U) PFX="${U_PFX:-}" ;;
K) PFX="${K_PFX:-}" ;;
*)
	printf 'sign-files: --cert must be U or K\n' >&2
	exit 1
	;;
esac

if [[ -z "$PFX" || ! -f "$PFX" ]]; then
	if [[ "${REQUIRE_SIGNATURE:-0}" == "1" ]]; then
		printf 'sign-files: %s PFX not provided (set %s_PFX)\n' \
			"$CERT" "$CERT" >&2
		exit 1
	fi
	printf 'sign-files: warning: %s PFX not provided; files stay unsigned\n' \
		"$CERT" >&2
	exit 0
fi

command -v openssl >/dev/null 2>&1 || {
	printf 'sign-files: openssl is required\n' >&2
	exit 1
}

TMP="$(mktemp -d)"
chmod 0700 "$TMP"
cleanup() {
	rm -rf "$TMP"
}
trap cleanup EXIT

openssl pkcs12 -in "$PFX" -nokeys -clcerts -passin "pass:${PFX_PASS:-}" \
	-out "${TMP}/leaf.pem" >/dev/null 2>&1 || {
	printf 'sign-files: cannot read the %s certificate\n' "$CERT" >&2
	exit 1
}
openssl pkcs12 -in "$PFX" -nokeys -cacerts -passin "pass:${PFX_PASS:-}" \
	-out "${TMP}/ca.pem" >/dev/null 2>&1 || true
openssl pkcs12 -in "$PFX" -nokeys -passin "pass:${PFX_PASS:-}" \
	-out "${TMP}/chain.pem" >/dev/null 2>&1 || {
	printf 'sign-files: cannot read the %s certificate chain\n' "$CERT" >&2
	exit 1
}
openssl pkcs12 -in "$PFX" -nocerts -nodes -passin "pass:${PFX_PASS:-}" \
	-out "${TMP}/key.pem" >/dev/null 2>&1 || {
	printf 'sign-files: cannot read the %s private key\n' "$CERT" >&2
	exit 1
}
chmod 0600 "${TMP}/key.pem"
[[ -s "${TMP}/ca.pem" ]] || cp "${TMP}/leaf.pem" "${TMP}/ca.pem"

if [[ "$CERT" == "U" ]]; then
	name="CTER-Userspace"
else
	name="CTER-Kernel-Module"
fi

for file in "${FILES[@]}"; do
	[[ -f "$file" ]] || {
		printf 'sign-files: missing %s\n' "$file" >&2
		exit 1
	}
	sig="${file}.sig"
	openssl cms -sign -binary -in "$file" -out "$sig" -outform DER -md sha256 \
		-signer "${TMP}/leaf.pem" -inkey "${TMP}/key.pem" \
		-certfile "${TMP}/ca.pem" -nosmimecap >/dev/null 2>&1 || {
		printf 'sign-files: failed to sign %s\n' "$file" >&2
		exit 1
	}
	openssl cms -verify -binary -inform DER -in "$sig" -content "$file" \
		-CAfile "${TMP}/ca.pem" -purpose any -out /dev/null \
		>/dev/null 2>&1 || {
		printf 'sign-files: signature self-check failed for %s\n' "$file" >&2
		exit 1
	}
	chmod 0644 "$sig"
	printf 'signed %s\n' "$file"
done

if [[ -n "$CERT_DIR" ]]; then
	install -d -m 0755 "$CERT_DIR"
	cp "${TMP}/chain.pem" "${CERT_DIR}/${name}-chain.pem"
	cp "${TMP}/ca.pem" "${CERT_DIR}/${name}-ca.pem"
	chmod 0644 "${CERT_DIR}/${name}-chain.pem" "${CERT_DIR}/${name}-ca.pem"
	printf 'certificate chain: %s/%s-chain.pem\n' "$CERT_DIR" "$name"
fi
