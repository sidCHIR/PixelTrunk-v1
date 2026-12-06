#!/bin/bash
# Signs PixelTrunk's Windows executables with an Authenticode certificate (.pfx), from Linux, using osslsigncode.
# Signed builds show your name as publisher; SmartScreen still warns until the certificate has built reputation.
#   scripts/sign_windows.sh path/to/PixelTrunk folder  cert.pfx  [pfx-password]
set -euo pipefail
dir=$1; pfx=$2; pass=${3:-}
for f in "$dir"/PixelTrunk.exe "$dir"/pixeltrunk-cli.exe; do
  osslsigncode sign -pkcs12 "$pfx" ${pass:+-pass "$pass"} -n "PixelTrunk" -i "https://github.com/sidCHIR/PixelTrunk-v1" \
    -t http://timestamp.digicert.com -h sha256 -in "$f" -out "$f.signed"
  mv "$f.signed" "$f"
  osslsigncode verify -in "$f" | grep -E "Signature verification|Message digest" || true
done
