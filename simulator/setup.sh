#!/bin/bash
# Turns a throwaway Ubuntu 24.04 machine into a test bench: the adapter, a simulated 9670G and a test PBX, all on this one machine.
# Run it as root, and again after a change to the gatekeeper patch or to the simulator.
set -euo pipefail
cd "$(dirname "$(readlink -f "$0")")"
SETTINGS=/etc/avaya-adapter/settings.env; SRC=/opt/avaya-adapter/src
die() { echo "ERROR: $*" >&2; exit 1; }
[ "$(id -u)" = 0 ] || die "run as root"
[ ! -e /etc/freepbx.conf ] || die "this is a FreePBX machine. Use a throwaway one."
for f in $SETTINGS ../settings.env; do
	[ ! -f $f ] || grep -q '^ADAPTER_IP=198\.51\.100\.11$' $f || die "$f belongs to a real adapter. Use a throwaway machine and a fresh clone."
done

echo "== addresses, on this machine only"
command -v ip >/dev/null || { apt-get update -qq; apt-get install -y -qq iproute2 >/dev/null; }
install -m 644 pbx/avaya-sim.service pbx/avaya-sim-pbx.service /etc/systemd/system/
# Everything is on one machine here, so there is nothing to keep apart, and the firewall would only block your SSH
install -d /etc/systemd/system/avaya-firewall.service.d
printf '[Service]\nExecStart=\nExecStart=/bin/true\nExecStop=\n' >/etc/systemd/system/avaya-firewall.service.d/simulator.conf
systemctl daemon-reload
systemctl enable -q avaya-sim; systemctl restart avaya-sim

echo "== the adapter, with its normal installer"
install -d -m 700 /etc/avaya-adapter
[ -f $SETTINGS ] || (umask 077; cat >$SETTINGS <<'S'
ADAPTER_IP=198.51.100.11
PBX_IP=198.51.100.10
PBX_PORT=5060
EXT=201
PHONE_LOGIN=201
SIP_SECRET=simulator
PHONE_PASSWORD=1234
GMTOFFSET=0:00
S
)
echo "\"FAIL not signed in to FreePBX\" is normal at the end of this step, because the test PBX comes after it."
../install.sh

echo "== the test PBX"
install -d /etc/avaya-sim
install -m 644 pbx/*.conf /etc/avaya-sim/
# Asterisk wants a tone list, and the packaged one will do
[ -f /etc/avaya-sim/indications.conf ] || cp /etc/asterisk.orig/indications.conf /etc/avaya-sim/
sed -i "s|@MODULES@|$(dirname "$(find /usr/lib -name chan_pjsip.so | head -1)")|" /etc/avaya-sim/asterisk.conf
systemctl enable -q avaya-sim-pbx; systemctl restart avaya-sim-pbx

echo "== the simulated phone"
make -C phone PTLIBDIR=$SRC/ptlib OPENH323DIR=$SRC/h323plus optnoshared >/var/log/avaya-sim-build.log 2>&1 || { tail -20 /var/log/avaya-sim-build.log; die "build failed"; }
install -m 755 phone/obj_*/simphone /usr/local/bin/simphone
systemctl restart asterisk avaya-helper  # signs in to the PBX that is there now
sleep 5
echo; echo "Ready. Try: $PWD/phone.sh up wait:1 100# wait:3 down, or run $PWD/test.sh"
