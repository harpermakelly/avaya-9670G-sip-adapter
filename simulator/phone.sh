#!/bin/bash
# phone.sh [--raw] [--no-speaker] COMMAND... : starts the simulated phone, logs it in, does what the commands say, and switches it off.
#   up, down        lift the handset, put it down
#   100#            press these keys
#   wait:SECONDS    do nothing, then say how much sound came in
#   ring            wait until it rings, 20 seconds at most
#   button:NAME     a button as named on the phone's screen, such as button:Hold or "button:Line 2". A hex code works too.
#   module:NN       button NN of the SBM24, 01 to 18 hex
#   call:NUMBER     a whole number at once, like the phone's own Redial and Contacts
# --raw shows every message in hex. With --no-speaker the phone ignores the code that opens its speaker.
set -euo pipefail
INI=/etc/gnugk/gnugk.ini; S=/etc/avaya-adapter/settings.env
[ "$(id -u)" = 0 ] || { echo "run as root"; exit 1; }
[ -x /usr/local/bin/simphone ] || { echo "run setup.sh first"; exit 1; }
[ $# -gt 0 ] || { sed -n '2,10s/^# \{0,1\}//p' "$0"; exit 1; }
args=()
for a in "$@"; do
	name=${a#button:}
	if [[ "$a" == button:* && ! "$name" =~ ^[0-9a-f]{2}$ ]]; then
		n=$(sed -n '/^\[AvayaButtonLabels\]/,/^\[AvayaButtonTypes\]/p' $INI | grep -iE '^[0-9]+=' | awk -F= -v n="$name" 'tolower($2) == tolower(n) { print $1; exit }')
		[ -n "$n" ] || { echo "The phone has no button $name. It has:"; sed -n '/^\[AvayaButtonLabels\]/,/^\[AvayaButtonTypes\]/s/^[0-9]*=/  /p' $INI; exit 1; }
		a=$(printf 'button:%02x' "$n")
	fi
	args+=("$a")
done
setting() { sed -n "s/^$1=//p" $S; }
export OPENSSL_CONF=/etc/gnugk/openssl-legacy.cnf  # DES, which the phone's login needs
exec simphone --phone 198.51.100.50 --adapter "$(setting ADAPTER_IP)" --login "$(setting PHONE_LOGIN)" --pin "$(setting PHONE_PASSWORD)" "${args[@]}"
