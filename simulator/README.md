# Simulated phone

A simulated 9670G for changing the adapter without a real phone. One throwaway machine runs all three parts, and the calls between them are real:

| Part | Address | What it is |
|---|---|---|
| Phone | 198.51.100.50 | `simphone`, a small C++ program in `phone/`, built on the same H.323 libraries as the adapter |
| Adapter | 198.51.100.11 | the real one, installed with `install.sh` |
| Test PBX | 198.51.100.10 | a second Asterisk that stands in for FreePBX, with extension 201 and a few numbers to call |

The addresses are from a range reserved for examples and exist only inside that machine.

## Set it up

Use a fresh Ubuntu 24.04 VM or container that you can delete afterwards, with internet access. **Never run it on your FreePBX machine or on an adapter
that a real phone uses.** As root:

    apt update && apt install -y git
    git clone https://github.com/harpermakelly/avaya-9670G-sip-adapter
    cd avaya-9670G-sip-adapter
    simulator/setup.sh
    simulator/test.sh

The setup compiles for 3 to 20 minutes. The test takes 5 minutes, makes ten kinds of calls, and prints `ok` or `FAIL` for each.

## Use the phone

Every start is one session: the phone logs in, does what the commands say, and is switched off.

    simulator/phone.sh up wait:1 100# wait:3 down                                  # call 100 and hang up
    simulator/phone.sh up wait:1 100# wait:3 button:Hold wait:5 button:Hold wait:3   # hold, and take it back
    simulator/phone.sh --raw up wait:1 down                                        # show every message in hex
    simulator/phone.sh ring up wait:5 down                                         # wait for a call and answer it

For the last one, call the phone from a second terminal with `simulator/pbx.sh ring`. Run `phone.sh` without commands for the full list.

The test PBX has these numbers: 100 and 101 send back what they hear, 102 plays a tone for 10 seconds, 103 rings forever, 104 is busy, and \*97 is voicemail.

`SOUND 200 packets, 190 with a tone` after a wait is how you see that a call works. The phone sends a tone, 100 sends it back, and so sound went both
ways. A second is about 50 packets.

## Try a change

| You changed | Do this |
|---|---|
| a script or something in `templates/` | `AVAYA_CONFIG_ONLY=1 ./install.sh`, which skips the compiling |
| `patches/` or the simulator | `simulator/setup.sh` again |
| the gatekeeper's code, to make a new patch | see below |

The gatekeeper's patched source is in `/opt/avaya-adapter/src/gnugk`. **`install.sh` and `setup.sh` throw away what you changed there**, so make the patch first:

    cd /opt/avaya-adapter/src/gnugk
    export PTLIBDIR=/opt/avaya-adapter/src/ptlib OPENH323DIR=/opt/avaya-adapter/src/h323plus
    make optnoshared && systemctl stop gnugk && cp obj_*_s/gnugk /usr/local/sbin/ && systemctl start gnugk && systemctl restart asterisk
    git diff > /path/to/avaya-9670G-sip-adapter/patches/gnugk-9670.patch

The makefiles don't notice changed headers. After changing a `.h` file, delete `obj_*_s` before `make`.

Logs: `/var/log/gnugk/gnugk.log` has every message to and from the phone (search for `CCMS`), `/var/log/asterisk/messages.log` is the adapter's
Asterisk, and `/var/log/avaya-sim/full` is the test PBX. The web pages work too, on ports 8043 and 8044 of the machine.

## How it works

The phone does what recordings of a real 9670G showed:

1. It asks for the adapter and logs in over H.225 RAS on UDP 1719. The PIN encrypts the adapter's challenge with DES.
2. It listens on TCP 1720 and waits until the adapter connects. A real phone shows "Connecting" until then.
3. Over that connection it starts one H.323 call, which stays up as long as the phone is logged in. Everything else goes through it.
4. Buttons, lights, ringing and the display are Avaya's CCMS messages, short codes inside that call.
5. Sound is G.711 over RTP.

| From the phone | | To the phone | |
|---|---|---|---|
| `80 02`, `80 01` | handset or speaker up, down | `4b`, `40` | ring, stop ringing |
| `7f NN` | a key, 0a is 0, 0b is \*, 0c is # | `a3 80 2f NN`, `a3 80 20 NN` | light NN on, off |
| `60 NN` | a button on the phone | `88` | asks if the line is open |
| `61 NN` | a button on the SBM24 | `89` | opens the speaker, and **answers a ringing call** |
| `81 02`, `81 01` | answer to `88`: open, closed | `84` | closes the line |

A real phone adds a dialled number to its call log when `a3 83 04 42 a3 80 18 07` (dialling is done) comes first and then `a=NUMBER` on its line.
It does that by itself for typed numbers. With a name next to the number the entry is there, but can't be dialled again.

## Where it differs from a real phone

It only knows what was seen on one 9670G with firmware 3.105S, so **a passing test doesn't prove that a real phone behaves the same.** It doesn't have:

- **A screen.** It only follows the line with the dialled number. Menus, the call log, contacts, Redial, and how button names look are missing.
- **A web client.** It never fetches settings, pictures or pushed messages, and doesn't use DHCP.
- **Opinions about what it is sent.** A real phone logs in again and again when it doesn't like its button list. This one accepts any list, and ignores codes it doesn't know.
- **The ways a real phone reacts by itself.** For example, a real one opens its line when some buttons are pressed, and stores keys pressed with the handset down.
- **Real sound.** There is only a tone, so echo, delay and sound quality can't be judged. Tones and hold music are not told apart.
- **Real time and network.** It logs in within seconds, never restarts, and everything is on one machine, so there are no lost packets, firewalls or VLANs.
- **Other models or firmware.**
- **FreePBX.** The test PBX is plain Asterisk, without FreePBX's voicemail, Follow Me, call waiting or firewall.

If you find out how a real phone does something, please add it to `phone/main.cxx`.
