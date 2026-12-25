#!/bin/bash
# make-key.sh [KEY] : makes your own signing key, once. The versions page only installs packages signed with it.
# KEY is where the private half goes, by default ~/.avaya-adapter/release-key.private.pem. Never commit or share that file:
# whoever has it can make packages that your adapter installs as root.
set -euo pipefail
cd "$(dirname "$(readlink -f "$0")")/.."
KEY=$(readlink -m "${1:-$HOME/.avaya-adapter/release-key.private.pem}")
case "$KEY" in "$PWD"/*) echo "Keep the private key outside this folder."; exit 1;; esac
if [ -e "$KEY" ]; then echo "Using the key that is already in $KEY"
else mkdir -p "$(dirname "$KEY")"; (umask 077; openssl genpkey -algorithm ed25519 -out "$KEY"); echo "Private key: $KEY (back it up, and keep it to yourself)"; fi
openssl pkey -in "$KEY" -pubout -out updater/release-key.pem
echo "Public key: updater/release-key.pem (goes into every package)"
