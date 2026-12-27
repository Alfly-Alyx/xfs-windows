#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# sign.sh entree sortie : signature d'essai, avec un certificat cree pour l'occasion
# dont la cle est aussitot effacee. Windows ne l'accepte qu'en mode test.
set -eu
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT
openssl req -x509 -newkey rsa:2048 -nodes -keyout "$d/k.pem" -out "$d/c.pem" -days 3650 \
	-subj "/CN=openXFS test" -addext extendedKeyUsage=codeSigning 2>/dev/null
rm -f "$2"
osslsigncode sign -h sha256 -ph -certs "$d/c.pem" -key "$d/k.pem" -in "$1" -out "$2" >/dev/null
