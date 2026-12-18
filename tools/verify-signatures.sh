#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
#
# Verify the detached CMS signatures produced by tools/sign.sh.
# Default:   integrity check only (-noverify).  The signer embeds the full
#            chain inside every .sig and does not expose its Root CA.
# With -c:   also verify against a pinned Root CA file.
set -euo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
SIG_DIR="${SIG_DIR:-${ROOT_DIR}/dist/signatures}"
MANIFEST="${SIG_DIR}/MANIFEST"
PINNED_ROOT=""
STRICT_CHAIN=0

usage() {
	cat <<EOF
Usage: $0 [-c] [-r /path/to/root-ca.pem]

  -c             Also verify the certificate chain (requires pinned Root CA)
  -r <ca.pem>    Pinned Root CA for -c (default: \$SIG_ROOT_CA)
EOF
}

while (( $# )); do
	case "$1" in
	-c) STRICT_CHAIN=1; shift ;;
	-r) PINNED_ROOT="${2:-}"; shift 2 ;;
	-h|--help) usage; exit 0 ;;
	*) printf 'verify: unknown option %s\n' "$1" >&2; exit 1 ;;
	esac
done

[[ -f "$MANIFEST" ]] || {
	printf 'verify: %s not found; run tools/sign.sh first\n' "$MANIFEST" >&2
	exit 1
}
if [[ $STRICT_CHAIN -eq 1 ]]; then
	PINNED_ROOT="${PINNED_ROOT:-${SIG_ROOT_CA:-}}"
	[[ -n "$PINNED_ROOT" && -f "$PINNED_ROOT" ]] || {
		printf 'verify: -c requires -r /path/to/root-ca.pem or SIG_ROOT_CA\n' >&2
		exit 1
	}
fi

command -v openssl >/dev/null 2>&1 || { printf 'verify: openssl is required\n' >&2; exit 1; }

fail=0
count=0

while IFS=$'\t' read -r sig rel; do
	[[ -n "$sig" && -n "$rel" ]] || continue
	file="${ROOT_DIR}/${rel}"
	sigfile="${SIG_DIR}/${sig}"

	if [[ ! -f "$file" || ! -f "$sigfile" ]]; then
		printf 'MISSING  %s\n' "$rel" >&2
		fail=1; continue
	fi

	if [[ $STRICT_CHAIN -eq 1 ]]; then
		openssl cms -verify -binary -inform DER \
			-in "$sigfile" -content "$file" \
			-CAfile "$PINNED_ROOT" -purpose any \
			-out /dev/null >/dev/null 2>&1 && ok=1 || ok=0
	else
		openssl cms -verify -binary -inform DER \
			-in "$sigfile" -content "$file" \
			-noverify -out /dev/null >/dev/null 2>&1 && ok=1 || ok=0
	fi

	if [[ $ok -eq 1 ]]; then
		printf 'OK       %s\n' "$rel"
		count=$((count + 1))
	else
		printf 'BAD      %s\n' "$rel" >&2
		fail=1
	fi
done < "$MANIFEST"

printf '%d signature(s) verified (mode: %s)\n' \
	"$count" "$([[ $STRICT_CHAIN -eq 1 ]] && echo 'chain' || echo 'integrity')"
exit "$fail"
