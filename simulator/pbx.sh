#!/bin/bash
# pbx.sh ring [NUMBER] : calls the phone, with NUMBER as the caller. The caller sends back what it hears.
# pbx.sh hangup        : ends every call on the test PBX
# pbx.sh "COMMAND"     : any other command for the test PBX's Asterisk console, such as "core show channels"
[ "$(id -u)" = 0 ] || { echo "run as root"; exit 1; }
cli() { asterisk -C /etc/avaya-sim/asterisk.conf -rx "$1"; }
case "${1:-}" in
	ring) cli "channel originate Local/${2:-100}@caller application Echo";;
	hangup) cli "channel request hangup all";;
	"") sed -n '2,4s/^# //p' "$0"; exit 1;;
	*) cli "$1";;
esac
