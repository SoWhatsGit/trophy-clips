#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# sign.sh SETUP: writes SETUP.sig, which says which version it is, and that it is from us. Trophy installs no update
# without it, so both files belong into a release. The key is not in the repository: TROPHY_KEY, or the file below.
# Whoever loses it can never again update the Trophys that are out there, so keep a copy of it somewhere safe.
set -e
setup=$1
key=${TROPHY_KEY:-$HOME/.config/trophy-release/update-key.pem}
name=$(basename "$setup")
version=${name#trophy-clips-setup-}
version=${version%.exe}
case $name in trophy-clips-setup-*.*.*.exe) ;; *) echo "usage: sign.sh trophy-clips-setup-X.Y.Z.exe" >&2; exit 2 ;; esac
line="trophy-clips $version $(stat -c %s "$setup") $(sha256sum "$setup" | cut -d' ' -f1)"
der=$(mktemp)
trap 'rm -f "$der"' EXIT
printf %s "$line" | openssl dgst -sha256 -sign "$key" -out "$der"
# Windows wants the two numbers alone, 32 bytes each, not OpenSSL's wrapping.
sig=$(python3 -I - "$der" <<'PY'
import base64, sys
d = open(sys.argv[1], "rb").read()
at, out = 2, b""
for _ in range(2):
    n = d[at + 1]
    out += int.from_bytes(d[at + 2:at + 2 + n], "big").to_bytes(32, "big")
    at += 2 + n
print(base64.b64encode(out).decode())
PY
)
printf '%s\n%s\n' "$line" "$sig" >"$setup.sig"
cat "$setup.sig"
