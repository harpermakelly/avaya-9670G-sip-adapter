# Avaya 9670G SIP adapter

Use an Avaya 9670G desk phone with FreePBX (or another Asterisk PBX), without touching the phone's firmware.

## Overview

The 9670G only speaks Avaya's version of H.323, and Avaya never released SIP firmware for it. This adapter is a small Linux
container that plays the Avaya call server for the phone, and is an ordinary PJSIP extension for FreePBX:

    Avaya 9670G  --H.323-->  adapter  --SIP-->  FreePBX

It is built from [GNU Gatekeeper](https://www.gnugk.org/) with a patch for this phone, Asterisk, and a few scripts.

> **No warranty and no support.** This is a hobby project, shared as is in case it helps someone. It may stop working, lose
> calls, or fail to reach emergency services. Don't make it your only phone. Questions and requests may go unanswered.
> It is not made, approved or supported by Avaya, FreePBX or the GNU Gatekeeper project.

**What works** on a 9670G with firmware 3.105S:

- Calls in and out (G.711), speakerphone, mute, caller ID, clock, contacts, call log, Redial
- Three lines, Hold with the PBX's music, Transfer, Conference, Drop, Drop all
- Going to another line puts your call on hold. It stays on hold when you come back, until you press Hold
- Voicemail light and Message button, Do Not Disturb, Forward all, forward when busy or late
- SBM24 button module, with lights
- An idle picture on the screen, and text messages sent to the phone
- A web page for the buttons (port 8043), and one for settings, updates and going back to an older version (port 8044)

**What doesn't:** custom ring sounds, a background picture behind the buttons, more than one phone per adapter.
Other 96x0 phones and firmware versions are untested.

## Setup

You need FreePBX, a machine to run Ubuntu 24.04 (an LXC container or VM with 2 cores, 2 GB of memory and 10 GB of disk is enough),
and an address for it that never changes. **Don't install it on the FreePBX machine**, because it replaces the Asterisk configuration.

This guide uses these addresses. Replace them with your own:

| What | Example |
|---|---|
| FreePBX | 192.168.10.10 |
| Adapter | 192.168.10.11 |
| Extension in FreePBX | 201 |

### 1. FreePBX

Add a PJSIP extension with a secret of letters and digits only. Turn call waiting on if you want second calls on the other lines.
If you want to use "Fwd busy/late", set the extension's Ring Time to about 40 seconds.

### 2. Container

Any Ubuntu 24.04 machine will do. On Proxmox, for example:

    pveam update
    pveam available | grep ubuntu-24.04
    pveam download local <template file>
    pct create 200 local:vztmpl/<template file> \
      --hostname avaya-adapter --cores 2 --memory 2048 --rootfs local-lvm:10 \
      --net0 name=eth0,bridge=vmbr0,ip=192.168.10.11/24,gw=192.168.10.1 \
      --unprivileged 1 --features nesting=1 --onboot 1 --start 1

The container needs internet access to install. If the phones have a network of their own without internet, give the container two network
cards. The adapter then keeps the networks apart: outside the phones' network, only the two web pages and ping answer, so SSH doesn't.

### 3. Get the package

Download `avaya-adapter-VERSION.zip` from the [latest release](https://github.com/harpermakelly/avaya-9670G-sip-adapter/releases/latest).
If you want to change something in it, [build your own](#build-your-own-package) instead.

### 4. Install

Copy the zip to the container's `/root`, then in the container, as root:

    cd /root && apt update && apt install -y unzip nano
    unzip avaya-adapter-*.zip && cd avaya-adapter
    cp settings.env.example settings.env && nano settings.env
    ./install.sh

It compiles for 3 to 20 minutes. At the end it shows a status list, the phone login, and the address and password of the web pages.
The first three lines of the list should say OK.

### 5. Phone

Tell the phone where the adapter is, in one of two ways:

- **DHCP:** option 242, type text: `MCIPADD=192.168.10.11,HTTPSRVR=192.168.10.11`
- **On the phone:** press Mute, then 27238 and #, choose ADDR, and enter 192.168.10.11 as Call Server and as File Server.
  27238 is the factory default and may have been changed.

Restart the phone, and log in with PHONE_LOGIN and PHONE_PASSWORD from `settings.env`. If PHONE_LOGIN is empty, the login is the extension
padded with zeros to 4 digits: 201 logs in as 2010. This is only for the phone, and everyone still dials 201.

### 6. Buttons

Open `http://192.168.10.11:8043` to choose speed dials, call buttons, SBM24 buttons, forwarding, and the picture.

Log in with the password the installer showed. One login is good for this page and the versions page, and lasts 30 days after the last use.

To use https, put a web server such as Caddy in front of both pages. The versions page has to be at `/versions/`:

    phone.example.com {
        redir /versions /versions/
        handle_path /versions/* {
            reverse_proxy 192.168.10.11:8044
        }
        reverse_proxy 192.168.10.11:8043
    }

The ports keep working next to it, with the same password.

### Log in with Authelia instead of the password

If you have a login server such as [Authelia](https://www.authelia.com), it can decide who gets in. The pages then have no password, and only open
through your web server. With Caddy, use 2.11.4 or newer, as
[versions before 2.11.2 can pass on a made-up name](https://nvd.nist.gov/vuln/detail/cve-2026-30851):

    phone.example.com {
        route {
            request_header -Remote-User
            forward_auth 192.168.20.6:9091 {
                uri /api/authz/forward-auth
                copy_headers Remote-User
            }
            redir /versions /versions/
            handle_path /versions/* {
                reverse_proxy 192.168.10.11:8044
            }
            reverse_proxy 192.168.10.11:8043
        }
    }

The `route` block matters: without it Caddy changes the order, and removes the name that Authelia sent.

Then add the address Caddy has when it connects to the adapter to `/etc/avaya-adapter/settings.env` in the container. It counts at once, without a restart:

    AUTH_PROXY=192.168.20.5
    LOGOUT_URL=https://auth.example.com/logout?rd=https://phone.example.com/

- The address after `?rd=` is where you land after logging in again. Without it you stay on the page of Authelia.
- Give Authelia a rule for `phone.example.com` that only lets in the people who may change the phone. Everyone it lets in can also install versions.
- The pages believe the `Remote-User` header only from that address. Every site on that web server has to remove or replace it, and nothing else may
  use the address, such as a router that hides other computers behind it (NAT).
- The first time the page opens this way, the adapter deletes its old password. To go back to a password, empty AUTH_PROXY and write a new password
  to `/etc/avaya-adapter/web-password`.
- Between Caddy and the adapter it is plain http, so keep that on a network or tunnel you trust.

### Updates

Download the zip of the new release and upload it at `http://192.168.10.11:8044`. You log in as on the buttons page. If the new version
doesn't start, the old one comes back by itself. `avaya-rollback` goes back by hand.

The page only installs packages that were signed with the same key as the one you installed, because a package runs as root. Releases are all signed with this
project's key, so whoever holds that key could make a package your adapter accepts. If you'd rather trust only yourself, build your own.

### Build your own package

On your own Linux computer (or WSL) with git, zip and OpenSSL 3:

    git clone https://github.com/harpermakelly/avaya-9670G-sip-adapter
    cd avaya-9670G-sip-adapter
    tools/make-key.sh
    tools/build.sh

The package is now in `dist/`. The private key is in `~/.avaya-adapter/`. Back it up and never share it.

If the adapter already runs a release, install your first own package by hand: copy it to the container, unpack it over the old one with `unzip -o`, and run
`./install.sh`, which keeps your settings. From then on the page takes your packages and no longer those from the releases. For the next version, run `git pull` or make your
changes, raise the number in `VERSION`, and run `tools/build.sh`.

## Troubleshooting

Start with `avaya-status` in the container. It checks every link from the phone to FreePBX. Logs are in `/var/log/gnugk/gnugk.log` and
`/var/log/asterisk/messages.log`.

| Problem | What to do |
|---|---|
| "No entry from here" | AUTH_PROXY is set, so open the pages through your web server. If you did, AUTH_PROXY has another address than the one it connects from, or Remote-User doesn't arrive. |
| "not signed in to FreePBX" | Check the extension, secret and PBX_PORT. Then check whether FreePBX's firewall or fail2ban blocks the adapter: `fail2ban-client unban 192.168.10.11` on FreePBX. |
| The phone never asks for its settings | It doesn't know the adapter's address. Check option 242, or enter it on the phone. Phone and adapter must reach each other on TCP 80 and 1720 and UDP 1719. |
| Login error on the phone | Use the phone login, not the FreePBX extension (201 is 2010 by default). Leave `Authenticators=desECB,DES` in `gnugk.ini` as it is, because the phone fails with other ciphers. |
| The phone stays at "Connecting" | The adapter has to open a connection to the phone on TCP 1720. Look for a firewall or VLAN rule between them. |
| No sound, or only one way | Let UDP through between phone, adapter and FreePBX, and don't put NAT between them. |
| The clock is wrong | Set GMTOFFSET, or TIMEZONE for summer time, in `settings.env` and run `./install.sh` again. |
| No Redial button on the phone's screen | After a restart, the phone shows it once a number was typed on its keypad. From then on it also lists calls made with buttons. The call log and the Redial button you can add on the buttons page work without that. |
| Redial or the call log misses a number | The phone doesn't log dialled numbers of one or two digits. Dial them with # at the end, such as 25#. |
| A call made with a button is in the call log without the button's name | The phone takes the number from there when you dial it again, so the adapter only shows the number. Codes such as \*97 are not logged. |
| Keys do nothing for a while, then all at once | Something held up the adapter, such as FreePBX or a host with a very busy disk. From 2.28 the adapter doesn't wait for its own disk. |
| The second caller doesn't show up | Turn on call waiting for the extension in FreePBX. |
| Buttons on the SBM24 don't work | Its cable goes from the phone's MOD port to the port with the phone icon, and its IEEE switch must be on H. |
| The picture or a new setting doesn't show | The phone reads its settings only when it starts. Use Restart phone on the buttons page. |
| "Made with another key" when uploading | The package was signed with another key than the one you installed, for example your own instead of the release's. Install it by hand once, see [Build your own package](#build-your-own-package). |
| The build fails | See `/var/log/avaya-build.log`. It needs internet access and Ubuntu 24.04. Debian 12 has no Asterisk package. |

`avaya-debug` records three minutes of a phone restart into one file. **It contains call audio, numbers, and the phone's scrambled login, so don't
attach it to a public issue.** The other `avaya-` commands are small tests that were used to find out what the phone understands.

## Development

[`simulator/`](simulator/README.md) has a simulated 9670G and a small test PBX, so you can change the adapter and test real calls without the phone.
One script sets it all up on a throwaway Ubuntu 24.04 machine, and another makes test calls and checks them. Its readme also describes how the phone
talks to the adapter, and where the simulated phone differs from a real one.

## License

Copyright (C) 2026 Harper Kelly

[GPL-3.0](LICENSE), except for `patches/`, which is [GPL-2.0](patches/LICENSE) because it changes GNU Gatekeeper. The installer downloads
GNU Gatekeeper, H323Plus and PTLib from their authors, and those have their own licenses.
