#!/bin/bash
# Avaya 9670G -> FreePBX adapter. Run as root in a fresh Ubuntu 24.04 container or VM.
set -euo pipefail
export LC_ALL=C.UTF-8
cd "$(dirname "$(readlink -f "$0")")"
SRC=/opt/avaya-adapter/src
PTLIB_REV=d9de1a58180cffc7189c109609cecfacdfd9bc87
H323PLUS_REV=a3f1801f564f0a3d752ad2f3036b3b3f030c3d7a
GNUGK_REV=cb35039552dab79fe7854b28c55d0f91ef0adfbd

die() { echo "ERROR: $*" >&2; exit 1; }
[ "$(id -u)" = 0 ] || die "run as root"
[ ! -e /etc/freepbx.conf ] || die "this is the FreePBX machine. Use a separate container: this installer replaces the Asterisk config."
. /etc/os-release
[ "${ID:-}" = ubuntu ] && [ "${VERSION_ID:-}" = 24.04 ] || die "needs Ubuntu 24.04 (Debian 12 has no Asterisk package)"

[ -f settings.env ] || [ ! -f /etc/avaya-adapter/settings.env ] || install -m 600 /etc/avaya-adapter/settings.env settings.env
[ -f settings.env ] || die "copy settings.env.example to settings.env and fill it in first"
# A settings.env from before these existed must not bring the password back
for v in AUTH_PROXY LOGOUT_URL; do
	grep -q "^$v=" settings.env || { l=$(grep "^$v=" /etc/avaya-adapter/settings.env 2>/dev/null) && printf '\n%s\n' "$l" >>settings.env; } || true
done
. ./settings.env
[[ "${EXT:-}" =~ ^[0-9]{2,10}$ ]] || die "EXT must be a number"
# Without a login of its own, the phone uses 4 digits: 201 becomes 2010, 25 becomes 2500.
if [ -z "${PHONE_LOGIN:-}" ]; then PHONE_LOGIN=${EXT}00; PHONE_LOGIN=${PHONE_LOGIN:0:4}; fi
[[ "$PHONE_LOGIN" =~ ^[0-9]{3,7}$ ]] || die "PHONE_LOGIN must be 3 to 7 digits"
[ "$PHONE_LOGIN" != 1999 ] || die "PHONE_LOGIN cannot be 1999, the adapter uses it"
[[ "${PHONE_PASSWORD:-}" =~ ^[0-9]{4,8}$ ]] || die "PHONE_PASSWORD must be 4 to 8 digits"
[[ "${SIP_SECRET:-}" =~ ^[A-Za-z0-9]+$ ]] || die "SIP_SECRET must be letters and digits only"
[[ "${PBX_PORT:-}" =~ ^[0-9]+$ ]] || die "PBX_PORT must be a number"
[[ "${GMTOFFSET:-}" =~ ^-?[0-9]{1,2}:[0-9]{2}$ ]] || die "GMTOFFSET must look like -5:00"
# Settings that older settings.env files don't have
FEATURE_BUTTONS=${FEATURE_BUTTONS:-yes}; SPEED_DIALS=${SPEED_DIALS:-}; VOICEMAIL=${VOICEMAIL:-*97}; TIMEZONE=${TIMEZONE:-}; WEB_PASSWORD=${WEB_PASSWORD:-}; AUTH_PROXY=${AUTH_PROXY:-}; LOGOUT_URL=${LOGOUT_URL:-}
[[ "$VOICEMAIL" =~ ^[0-9*]+$ ]] || die "VOICEMAIL must be a number, such as *97"
[[ -z "$AUTH_PROXY" || "$AUTH_PROXY" =~ ^[0-9]+(\.[0-9]+){3}(,\ *[0-9]+(\.[0-9]+){3})*$ ]] || die "AUTH_PROXY must be an IP address, or several with commas between"
[[ -z "$LOGOUT_URL" || "$LOGOUT_URL" == https://* ]] || die "LOGOUT_URL must start with https://"
[ -z "$TIMEZONE" ] || [ -f "/usr/share/zoneinfo/$TIMEZONE" ] || die "unknown TIMEZONE $TIMEZONE"
for s in $SPEED_DIALS; do [[ "$s" =~ ^[A-Za-z0-9_-]{1,13}=[0-9*]+$ ]] || die "SPEED_DIALS must look like: Desk=201 Office=202"; done
[ "$(wc -w <<<"$SPEED_DIALS")" -le 12 ] || die "at most 12 SPEED_DIALS"
for v in ADAPTER_IP PBX_IP; do [[ "${!v:-}" =~ ^[0-9]+(\.[0-9]+){3}$ ]] || die "$v must be an IP address"; done
ip -o -4 addr | grep -qF " $ADAPTER_IP/" || die "this machine does not have the address $ADAPTER_IP"

# The versions page sets this when only settings changed
if [ -z "${AVAYA_CONFIG_ONLY:-}" ]; then
echo "== 1/4 packages"
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq asterisk asterisk-ooh323 nginx-light git build-essential ca-certificates pkg-config bison flex \
	libssl-dev libexpat1-dev iproute2 netcat-openbsd tcpdump python3 nftables >/dev/null

echo "== 2/4 building the gatekeeper (3 to 20 minutes, log: /var/log/avaya-build.log)"
mkdir -p "$SRC"
fetch() { # name revision
	[ -d "$SRC/$1/.git" ] || git init -q "$SRC/$1"
	git -C "$SRC/$1" fetch -q --depth 1 "https://github.com/willamowius/$1" "$2"
	git -C "$SRC/$1" checkout -q -f "$2"
}
fetch ptlib $PTLIB_REV; fetch h323plus $H323PLUS_REV; fetch gnugk $GNUGK_REV
git -C "$SRC/gnugk" apply "$PWD/patches/gnugk-9670.patch"
# Checkout order can leave configure looking older than configure.in, and make would then call autoconf
touch "$SRC/gnugk/configure"
# The patch may change headers, so an update compiles the gatekeeper from scratch
rm -rf "$SRC"/gnugk/obj_*
export PTLIBDIR=$SRC/ptlib OPENH323DIR=$SRC/h323plus
J=$(nproc)
{
	(cd "$SRC/ptlib" && ./configure --disable-odbc --disable-sdl --disable-lua --disable-expat && make -j"$J" optnoshared)
	(cd "$SRC/h323plus" && ./configure --enable-h235 && make -j"$J" optnoshared)
	(cd "$SRC/gnugk" && ./configure --enable-h46018 --enable-avaya && make -j"$J" optnoshared && make -C addpasswd optnoshared)
} >/var/log/avaya-build.log 2>&1 || { tail -20 /var/log/avaya-build.log; die "build failed"; }
fi
# The updater keeps every version, and is the only part that stays the same when going back to an older one
U=/opt/avaya-updater
install -d -m 700 $U /etc/avaya-adapter
[ settings.env -ef /etc/avaya-adapter/settings.env ] || install -m 600 settings.env /etc/avaya-adapter/settings.env
if [ "$(cat $U/NUMBER 2>/dev/null || echo 0)" -le "$(cat updater/NUMBER)" ]; then
	install -m 644 updater/avaya_login.py $U/avaya_login.new; mv $U/avaya_login.new $U/avaya_login.py
	install -m 755 updater/avaya-updater $U/avaya-updater.new; mv $U/avaya-updater.new $U/avaya-updater
	install -m 644 updater/{NUMBER,firewall.nft,avaya-firewall.service} $U/
	# The public half of your own signing key, from tools/make-key.sh. Without it the versions page takes no uploads.
	if [ -f updater/release-key.pem ]; then install -m 644 updater/release-key.pem $U/; fi
	install -m 644 updater/avaya-updater.service /etc/systemd/system/avaya-updater.service
fi
OLD=$(cat /opt/avaya-adapter/version 2>/dev/null || true)
if [ -z "${AVAYA_UPDATER:-}" ]; then
	if [ -x /usr/local/sbin/gnugk ] && [ -f /etc/gnugk/gnugk.ini ]; then
		$U/avaya-updater --keep
		[ "${OLD:-1.2}" = "$(cat VERSION)" ] || echo "${OLD:-1.2}" >$U/before
	fi
fi
systemctl stop avaya-helper asterisk gnugk 2>/dev/null || true
if [ -z "${AVAYA_CONFIG_ONLY:-}" ]; then
	install -m 755 "$SRC"/gnugk/obj_*_s/gnugk /usr/local/sbin/gnugk
	install -m 755 "$SRC"/gnugk/addpasswd/obj_*_s/addpasswd /usr/local/sbin/gnugk-addpasswd
fi

echo "== 3/4 configuration"
systemctl stop asterisk gnugk 2>/dev/null || true
AMI_SECRET=$(head -c 18 /dev/urandom | base64 | tr -dc A-Za-z0-9)
render() { # template destination
	sed -e "s/@ADAPTER_IP@/$ADAPTER_IP/g; s/@PBX_IP@/$PBX_IP/g; s/@PBX_PORT@/$PBX_PORT/g; s/@SIP_SECRET@/$SIP_SECRET/g" \
	    -e "s/@EXT@/$EXT/g; s/@PHONE_LOGIN@/$PHONE_LOGIN/g; s/@GMTOFFSET@/$GMTOFFSET/g; s/@AMI_SECRET@/$AMI_SECRET/g" "templates/$1" >"$2"
}
[ -d /etc/asterisk.orig ] || cp -a /etc/asterisk /etc/asterisk.orig
for f in ooh323.conf pjsip.conf extensions.conf features.conf manager.conf modules.conf; do
	render $f /etc/asterisk/$f; chown root:asterisk /etc/asterisk/$f; chmod 640 /etc/asterisk/$f
done
# AEL and Lua dialplans from the sample config are not wanted
rm -f /etc/asterisk/extensions.ael /etc/asterisk/extensions.lua

id gnugk >/dev/null 2>&1 || useradd --system --home /var/log/gnugk --shell /usr/sbin/nologin gnugk
install -d -o gnugk -g gnugk -m 750 /etc/gnugk /var/log/gnugk
render gnugk.ini /etc/gnugk/gnugk.ini
/usr/local/sbin/gnugk-addpasswd /etc/gnugk/gnugk.ini SimplePasswordAuth "$PHONE_LOGIN" "$PHONE_PASSWORD" >/dev/null
chown gnugk:gnugk /etc/gnugk/gnugk.ini; chmod 640 /etc/gnugk/gnugk.ini
install -m 644 templates/openssl-legacy.cnf /etc/gnugk/openssl-legacy.cnf
install -m 644 templates/gnugk.service /etc/systemd/system/gnugk.service
[ -f /etc/default/gnugk ] || echo 'GNUGK_TRACE=-ttt' >/etc/default/gnugk
install -d /etc/tmpfiles.d /etc/systemd/system
echo 'e /var/log/gnugk - - - 14d' >/etc/tmpfiles.d/gnugk.conf
install -d /etc/systemd/system/asterisk.service.d
printf '[Unit]\nAfter=gnugk.service\nWants=gnugk.service\n' >/etc/systemd/system/asterisk.service.d/gnugk.conf

(umask 077; printf '%s\n' "ADAPTER_IP=$ADAPTER_IP" "EXT=$EXT" "PHONE_LOGIN=$PHONE_LOGIN" "AMI_SECRET=$AMI_SECRET" >/etc/avaya-helper.conf)
install -m 644 templates/avaya-helper.service /etc/systemd/system/avaya-helper.service

# The buttons live in buttons.json, which the web page changes. SPEED_DIALS only fills it the first time.
install -m 755 avaya-web /usr/local/bin/
install -d -m 700 /etc/avaya-adapter
/usr/local/bin/avaya-web --init "$SPEED_DIALS" "$FEATURE_BUTTONS" "$VOICEMAIL"
/usr/local/bin/avaya-web --write
# With a login server there is no password. The updater deletes the old one once logging in that way has worked.
if [ -n "$AUTH_PROXY" ]; then :
elif [ -n "$WEB_PASSWORD" ]; then printf '%s\n' "$WEB_PASSWORD" >/etc/avaya-adapter/web-password
elif [ ! -s /etc/avaya-adapter/web-password ]; then head -c 9 /dev/urandom | base64 | tr -dc A-Za-z0-9 >/etc/avaya-adapter/web-password; fi
install -m 644 templates/avaya-web.service /etc/systemd/system/avaya-web.service

install -d /srv/avaya
for f in 46xxsettings.txt 96xxupgrade.txt; do render $f /srv/avaya/$f; done
/usr/local/bin/avaya-web --write  # again, for the picture
render nginx.conf /etc/nginx/sites-available/avaya
ln -sf ../sites-available/avaya /etc/nginx/sites-enabled/avaya
rm -f /etc/nginx/sites-enabled/default
install -m 755 avaya-status avaya-debug avaya-send avaya-lights avaya-test avaya-speaker avaya-options avaya-push avaya-message avaya-ring avaya-restart avaya-types avaya-module avaya-helper /usr/local/bin/
/usr/local/bin/avaya-push --init  # the page with messages
cp VERSION /opt/avaya-adapter/version

# The phone shows this machine's time. A machine left on UTC gets the fixed offset from settings.env.
if [ -z "$TIMEZONE" ] && [ "$(date +%z)" = +0000 ]; then
	h=${GMTOFFSET%%:*}; case $h in -*) TIMEZONE=Etc/GMT+$((10#${h#-}));; *) TIMEZONE=Etc/GMT-$((10#$h));; esac
	[ "$TIMEZONE" != Etc/GMT-0 ] || TIMEZONE=Etc/UTC
fi
if [ -n "$TIMEZONE" ]; then ln -sf "/usr/share/zoneinfo/$TIMEZONE" /etc/localtime; echo "$TIMEZONE" >/etc/timezone; fi

echo "== 4/4 starting"
systemctl daemon-reload
systemctl enable -q gnugk asterisk nginx avaya-helper avaya-web avaya-updater
# avaya-rollback, and with a second network card: only the web pages answer there
$U/avaya-updater --own
systemctl is-active -q avaya-firewall || echo "WARNING: the firewall did not start, so other networks can reach more than the web pages"
systemctl restart gnugk; sleep 2
systemctl restart asterisk nginx avaya-helper avaya-web
for _ in $(seq 8); do sleep 4; /usr/local/bin/avaya-status >/dev/null && break; done
/usr/local/bin/avaya-status || true
systemctl restart avaya-updater
[ -n "${AVAYA_UPDATER:-}" ] || $U/avaya-updater --installed .
echo "Phone login: $PHONE_LOGIN  (FreePBX extension: $EXT)"
if [ -n "$AUTH_PROXY" ]; then echo "The web pages only open through the web server at $AUTH_PROXY, after logging in at the login server."
else echo "Web pages, password $(cat /etc/avaya-adapter/web-password):"; fi
ip -o -4 addr show scope global | sed -n 's|.* inet \([0-9.]*\)/.*|  buttons http://\1:8043   versions http://\1:8044|p'
