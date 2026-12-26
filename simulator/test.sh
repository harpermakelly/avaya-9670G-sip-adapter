#!/bin/bash
# Makes calls with the simulated phone and checks what happens. About 5 minutes. Exits with 1 if something fails.
cd "$(dirname "$(readlink -f "$0")")"
O=$(mktemp); trap 'rm -f "$O"' EXIT; bad=0
[ "$(id -u)" = 0 ] || { echo "run as root"; exit 1; }
# check NAME : the last call's output must have every line pattern that follows, in this order
check() {
	local name=$1 line=0 p next; shift
	for p in "$@"; do
		next=$(tail -n +$((line+1)) "$O" | grep -nE -m1 "$p" | cut -d: -f1)
		[ -n "$next" ] || { echo "FAIL  $name: no \"$p\" in"; sed 's/^/        /' "$O"; bad=1; return; }
		line=$((line+next))
	done
	echo "ok    $name"
}
phone() { timeout 60 ./phone.sh "$@" >"$O" 2>&1; ./pbx.sh hangup >/dev/null; sleep 4; }
later() { (sleep "$1"; shift; ./pbx.sh "$@" >/dev/null) & }
# About 50 packets a second with sound both ways: 100 only sends back what it hears
HEARD='^SOUND .* (1[0-9][0-9]|[2-9][0-9][0-9]) with a tone'; SILENT='^SOUND .* [0-9] with a tone'

phone up wait:1 100# wait:4 wait:4 down wait:1
check "outgoing call, sound both ways" "LOGGED IN" "> 100#" "wait:4" "wait:4" "$HEARD"

phone 100# wait:4 wait:4 down wait:1
check "typing with the handset down opens the speaker" "SPEAKER ON" "wait:4" "wait:4" "$HEARD"

phone up wait:1 call:100 wait:4 wait:4 down wait:1
check "a whole number, shown for the call log" "> call:100" "^NUMBER ON SCREEN 100$" "wait:4" "$HEARD"

later 6 ring 102; phone ring wait:1 up wait:2 wait:4 down wait:1
check "incoming call" "^RINGING$" "> up" "wait:4" "$HEARD"

later 6 ring; later 11 hangup; phone ring wait:8
check "caller gives up" "^RINGING$" "RINGING STOPPED"

phone up wait:1 100# wait:4 button:Hold wait:2 wait:3 button:Hold wait:2 wait:4 down wait:1
check "Hold and back" "> button" "wait:3" "$SILENT" "> button" "wait:4" "$HEARD"

phone up wait:1 100# wait:4 "button:Line 2" wait:2 101# wait:5 "button:Line 1" wait:2 wait:3 button:Hold wait:2 wait:4 down wait:1
check "second line, back to the first still on hold, Hold" "> 101#" "$HEARD" "> button" "wait:3" "$SILENT" "> button" "wait:4" "$HEARD"

later 9 ring; phone up wait:1 100# wait:9 "button:Line 2" wait:2 wait:4 down wait:1
check "a second caller is answered by the line button" "> button" "wait:4" "$HEARD"

phone up wait:1 100# wait:4 button:Conference wait:2 101# wait:5 button:Conference wait:3 wait:4 down wait:1
check "conference" "> 101#" "> button" "wait:4" "$HEARD"

phone up wait:1 100# wait:4 button:Drop wait:3 wait:2
check "Drop" "> button" "LINE CLOSED|wait:2" "SOUND"

exit $bad
