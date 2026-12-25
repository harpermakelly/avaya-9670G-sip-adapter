#!/bin/bash
# build.sh [KEY] : makes dist/avaya-adapter-VERSION.zip, signed with your key from make-key.sh.
# For a new version, raise VERSION, put a new first paragraph in CHANGES (the versions page shows it),
# and raise updater/NUMBER if something in updater/ changed.
set -euo pipefail
cd "$(dirname "$(readlink -f "$0")")/.."
KEY=${1:-$HOME/.avaya-adapter/release-key.private.pem}
[ -f "$KEY" ] && [ -f updater/release-key.pem ] || { echo "Run tools/make-key.sh first."; exit 1; }
openssl pkey -in "$KEY" -pubout | cmp -s - updater/release-key.pem || { echo "updater/release-key.pem belongs to another key. Run tools/make-key.sh again."; exit 1; }
command -v zip >/dev/null || { echo "Install zip first."; exit 1; }
OUT=$PWD/dist/avaya-adapter-$(cat VERSION).zip
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; S=$T/avaya-adapter; mkdir "$S"
# Only what belongs in a package, so settings.env and keys can't end up in it. The simulator stays out too.
cp -a CHANGES LICENSE README.md VERSION install.sh settings.env.example avaya-* patches templates updater tools "$S/"
cd "$S"
if grep -rlE 'BEGIN ([A-Z]+ )?PRIVATE KEY' --exclude=build.sh .; then echo "There is a private key in the files above."; exit 1; fi
find . -name __pycache__ -prune -exec rm -r {} +
find . -type f -printf '%P\n' | LC_ALL=C sort | while read -r f; do echo "$(sha256sum "$f" | cut -d' ' -f1)  $f"; done >"$T/MANIFEST"
mv "$T/MANIFEST" MANIFEST; chmod 644 MANIFEST
openssl pkeyutl -sign -inkey "$KEY" -rawin -in MANIFEST -out MANIFEST.sig
mkdir -p "$(dirname "$OUT")"; rm -f "$OUT"; cd "$T"; zip -qr -X "$OUT" avaya-adapter
echo "$OUT"
