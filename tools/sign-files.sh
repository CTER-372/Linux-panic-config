#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
#
# Sign files remotely with https://cter-code.traesite.cn/api/sign.
# The service returns a detached CMS (.sig) plus signing-cert.pem.
#
#   SIGN_TOKEN_U=<token> tools/sign-files.sh --cert U [--cert-dir DIR] <file>...
#
# Environment:
#   SIGN_URL            Signing service base URL.  Default: https://cter-code.traesite.cn
#   SIGN_TOKEN_U        Bearer token for label "userspace"
#   SIGN_TOKEN_K        Bearer token for label "kernel_module"
#   SIGN_TOKEN_PD       Bearer token for label "privileged_domain"
#   SIGN_TOKEN_RD       Bearer token for label "restricted_domain"
#   SIGN_TOKEN_SE       Bearer token for label "system_extension"
#   SIGN_TOKEN_VZ       Bearer token for label "virtualization"
#   REQUIRE_SIGNATURE=1 Fail instead of skipping when the token is missing
set -euo pipefail

SIGN_URL="${SIGN_URL:-https://cter-code.traesite.cn}"
CERT="U"
CERT_DIR=""
FILES=()

usage() {
	cat <<EOF
Usage: $0 [--cert U|K|PD|RD|SE|VZ] [--cert-dir DIR] <file>...

Label map:
  U  -> userspace          SIGN_TOKEN_U
  K  -> kernel_module      SIGN_TOKEN_K
  PD -> privileged_domain  SIGN_TOKEN_PD
  RD -> restricted_domain  SIGN_TOKEN_RD
  SE -> system_extension   SIGN_TOKEN_SE
  VZ -> virtualization     SIGN_TOKEN_VZ
EOF
}

while (( $# )); do
	case "$1" in
	--cert)  CERT="${2:-}"; shift 2 ;;
	--cert-dir) CERT_DIR="${2:-}"; shift 2 ;;
	-h|--help) usage; exit 0 ;;
	--) shift; break ;;
	-*) printf 'sign-files: unknown option %s\n' "$1" >&2; exit 1 ;;
	*) FILES+=("$1"); shift ;;
	esac
done

case "$CERT" in
U)  LABEL="userspace";          TOKEN="${SIGN_TOKEN_U:-}" ;;
K)  LABEL="kernel_module";      TOKEN="${SIGN_TOKEN_K:-}" ;;
PD) LABEL="privileged_domain";  TOKEN="${SIGN_TOKEN_PD:-}" ;;
RD) LABEL="restricted_domain";  TOKEN="${SIGN_TOKEN_RD:-}" ;;
SE) LABEL="system_extension";   TOKEN="${SIGN_TOKEN_SE:-}" ;;
VZ) LABEL="virtualization";     TOKEN="${SIGN_TOKEN_VZ:-}" ;;
*)  printf 'sign-files: --cert must be U|K|PD|RD|SE|VZ\n' >&2; exit 1 ;;
esac

if [[ -z "$TOKEN" ]]; then
	if [[ "${REQUIRE_SIGNATURE:-0}" == "1" ]]; then
		printf 'sign-files: %s token not provided (set SIGN_TOKEN_%s)\n' \
			"$CERT" "$CERT" >&2
		exit 1
	fi
	printf 'sign-files: warning: %s token not provided; files stay unsigned\n' \
		"$CERT" >&2
	exit 0
fi

for cmd in curl python3 openssl unzip; do
	command -v "$cmd" >/dev/null 2>&1 || {
		printf 'sign-files: %s is required\n' "$cmd" >&2
		exit 1
	}
done

TMP="$(mktemp -d)"
chmod 0700 "$TMP"
cleanup() { rm -rf "$TMP"; }
trap cleanup EXIT

sign_one() {
	local src="$1" dst_sig="$2"
	local fname url pkg resp_json download_url cert_pem

	fname="$(basename -- "$src")"
	resp_json="${TMP}/${fname}.json"
	pkg="${TMP}/${fname}.zip"

	if ! curl -sS -X POST "${SIGN_URL}/api/sign" \
		-H "Authorization: Bearer ${TOKEN}" \
		-F "file=@${src}" \
		-F "label=${LABEL}" > "${resp_json}"; then
		printf 'sign-files: upload failed for %s\n' "$fname" >&2
		return 1
	fi

	download_url="$(python3 -c "
import json, sys
d = json.load(open(sys.argv[1]))
print(d.get('download_url',''), end='')
" "${resp_json}")"

	if [[ -z "$download_url" ]]; then
		local err
		err="$(python3 -c "import json,sys; print(json.load(open(sys.argv[1])).get('detail','unknown error'), end='')" "${resp_json}")"
		printf 'sign-files: sign rejected for %s: %s\n' "$fname" "$err" >&2
		return 1
	fi

	if [[ "$download_url" == /* ]]; then
		download_url="${SIGN_URL}${download_url}"
	elif [[ "$download_url" != http* ]]; then
		download_url="${SIGN_URL}/${download_url}"
	fi
	curl -sSL -o "${pkg}" "${download_url}"

	mkdir -p "${TMP}/out"
	if ! unzip -o "${pkg}" -d "${TMP}/out" >/dev/null 2>&1; then
		printf 'sign-files: cannot unzip sign package for %s\n' "$fname" >&2
		return 1
	fi

	mv "${TMP}/out/${fname}.sig" "${dst_sig}"
	chmod 0644 "${dst_sig}"

	if [[ -f "${TMP}/out/signing-cert.pem" ]]; then
		cert_pem="${TMP}/out/signing-cert.pem"
	else
		cert_pem=""
	fi

	if ! openssl cms -verify -binary -inform DER \
		-in "${dst_sig}" -content "${src}" \
		-noverify -out /dev/null >/dev/null 2>&1; then
		printf 'sign-files: signature self-check failed for %s\n' "$fname" >&2
		return 1
	fi

	printf 'signed %s\n' "$fname" >&2
	if [[ -n "$cert_pem" ]]; then
		printf '%s\n' "$cert_pem"
	fi
	return 0
}

last_cert_pem=""
for file in "${FILES[@]}"; do
	[[ -f "$file" ]] || {
		printf 'sign-files: missing %s\n' "$file" >&2
		exit 1
	}
	sig="${file}.sig"
	if ! last_cert_pem="$(sign_one "$file" "$sig")"; then
		exit 1
	fi
done

if [[ -n "$CERT_DIR" && -n "$last_cert_pem" ]]; then
	install -d -m 0755 "$CERT_DIR"
	local_name="CTER-Userspace-Signing-Cert.pem"
	[[ "$CERT" == "K" ]]  && local_name="CTER-Kernel-Module-Signing-Cert.pem"
	[[ "$CERT" == "PD" ]] && local_name="CTER-Privileged-Domain-Signing-Cert.pem"
	[[ "$CERT" == "RD" ]] && local_name="CTER-Restricted-Domain-Signing-Cert.pem"
	[[ "$CERT" == "SE" ]] && local_name="CTER-System-Extension-Signing-Cert.pem"
	[[ "$CERT" == "VZ" ]] && local_name="CTER-Virtualization-Signing-Cert.pem"
	cp "$last_cert_pem" "${CERT_DIR}/${local_name}"
	chmod 0644 "${CERT_DIR}/${local_name}"
	printf 'signing certificate: %s/%s\n' "$CERT_DIR" "$local_name"
fi
