#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
#
# Verify the detached CMS signatures produced by tools/sign.sh.
set -euo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
SIG_DIR="${SIG_DIR:-${ROOT_DIR}/dist/signatures}"
MANIFEST="${SIG_DIR}/MANIFEST"

command -v openssl >/dev/null 2>&1 || {
	printf 'verify: openssl is required\n' >&2
	exit 1
}
[[ -f "$MANIFEST" ]] || {
	printf 'verify: %s not found; run tools/sign.sh first\n' "$MANIFEST" >&2
	exit 1
}

fail=0
count=0

while IFS=$'\t' read -r sig rel; do
	[[ -n "$sig" && -n "$rel" ]] || continue
	file="${ROOT_DIR}/${rel}"
	sigfile="${SIG_DIR}/${sig}"
	chain="${SIG_DIR}/CTER-Userspace-ca.pem"
	[[ "$rel" == *.ko ]] && chain="${SIG_DIR}/CTER-Kernel-Module-ca.pem"
	[[ -f "$chain" ]] || chain="${SIG_DIR}/CTER-Userspace-chain.pem"

	if [[ ! -f "$file" || ! -f "$sigfile" ]]; then
		printf 'MISSING  %s\n' "$rel" >&2
		fail=1
		continue
	fi
	if openssl cms -verify -binary -inform DER -in "$sigfile" \
		-content "$file" -CAfile "$chain" -purpose any \
		-out /dev/null >/dev/null 2>&1; then
		printf 'OK       %s\n' "$rel"
		count=$((count + 1))
	else
		printf 'BAD      %s\n' "$rel" >&2
		fail=1
	fi
done < "$MANIFEST"

printf '%d signature(s) verified\n' "$count"
exit "$fail"
