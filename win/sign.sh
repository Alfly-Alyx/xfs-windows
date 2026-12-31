#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# sign.sh input output: test signature, with a certificate made for the occasion,
# whose key is erased right away. Windows only accepts it in test mode.
set -eu
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT
openssl req -x509 -newkey rsa:2048 -nodes -keyout "$d/k.pem" -out "$d/c.pem" -days 3650 \
	-subj "/CN=XFS for Windows test" -addext extendedKeyUsage=codeSigning 2>/dev/null
rm -f "$2"
osslsigncode sign -h sha256 -ph -certs "$d/c.pem" -key "$d/k.pem" -in "$1" -out "$2" >/dev/null
