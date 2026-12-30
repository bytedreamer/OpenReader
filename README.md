# OpenReader

An fully functional OSDP v2.2.2 access control reader with about 50 USD in components.

OpenReader is a **PD** (Peripheral Device) — the reader at the door. It sits
on an RS-485 bus, answers polls from an access control unit, reports card
reads, and lets the ACU drive its LED. It is built on Z-bit Systems'
[OSDP-Embedded](../OSDP-Embedded) PD library, which supplies the protocol;
this repository is the hardware, the drivers and the device logic around it.

**Want to build one?** The build guide has the parts list, the wiring, the
resistor colour codes and a bring-up sequence that tells you where to look
when something is wrong. Two formats, same content:

- **[docs/build-guide.html](docs/build-guide.html)** — open in a browser.
  Rendered wiring diagrams and colour-band charts; the nicer read.
- **[docs/HARDWARE.md](docs/HARDWARE.md)** — plain Markdown. Renders on
  GitHub, diffs cleanly, greps.

[![The OpenReader bench build on a full-size breadboard: MB102 supply at the
left end, the DSD TECH SH-U12 RS-485 module, the SunFounder RC522 card reader,
the Waveshare ESP32-C6-LCD-1.47, and the 1 kΩ/2 kΩ divider on the
transceiver's TXD line.](docs/breadboard.svg)](docs/breadboard.svg)

The bench build, every wire in one picture. Click it for the full-size
version. The pin tables in the guides and [`main/board.h`](main/board.h)
remain the authority; the drawing follows them.

---

## Hardware

| | |
| - | - |
| MCU | Waveshare ESP32-C6-LCD-1.47 (RISC-V, 160 MHz, 512 KB SRAM, 4 MB flash) |
| Bus | DSD TECH SH-U12, MAX13487 auto-direction RS-485 transceiver |
| Credential | SunFounder RC522 (MFRC522), ISO/IEC 14443-A over SPI — UIDs, PKOC and LEAF Verified |
| Reader LED | The board's onboard WS2812, driven by the ACU's `osdp_LED` |

## Building

Needs [ESP-IDF](https://docs.espressif.com/projects/esp-idf/en/stable/esp32c6/get-started/)
**v5.1 or newer** (the ESP32-C6 is not supported before that).

```bash
git clone <this repo>
# Libraries are expected as sibling directories by default:
#   <parent>/OSDP-Embedded    the PD protocol stack
#   <parent>/AsymCred         PKOC and LEAF Verified — LEAF needs its
#                             feature/leaf-verified branch
#   <parent>/wolfssl          SC2 only — see "Secure Channel 2" below
#   <parent>/OpenReader
# Point elsewhere with:
#   export OSDP_EMBEDDED_DIR=/path/to/OSDP-Embedded
#   export ASYMCRED_DIR=/path/to/AsymCred
#   export WOLFSSL_ROOT=/path/to/wolfssl

cd OpenReader
idf.py set-target esp32c6
idf.py menuconfig      # OpenReader → display, card reader, address, baud, ...
idf.py build flash monitor
```

## Configuration

Everything tunable lives under `OpenReader` in `menuconfig`:

| Option | Default | |
| ------ | ------- | - |
| OSDP PD address | 0 | Must match what the ACU polls (0x00–0x7E) |
| RS-485 baud rate | 38400 | Set in `sdkconfig.defaults`; the Kconfig default is the spec's 9600. Must match the ACU |
| OSDP Secure Channel | on | Turn off only for bring-up against a panel that cannot do SC |
| Start in install mode | on | Answer SCBK-D until an `osdp_KEYSET` arrives. See below |
| Physical key reset | on | Hold BOOT to erase the key and return to install mode |
| Key reset hold time | 10000 ms | How long the button must be held, continuously |
| OSDP Secure Channel 2 with PQC pairing | off | Experimental. See [Secure Channel 2](#secure-channel-2-and-pqc-pairing-experimental) |
| OSDP task stack size | 32768 B | SC2 only. Pairing's ML-DSA signing runs on this task |
| Refuse to pair once keyed | on | SC2 only. Applies to a reader keyed over SC1 as well. The key reset reopens pairing |
| Reader face on the LCD | on | The link and card panels; owns hardware SPI2 when built |
| Blank the screen when idle | on | Backlight off and the panel asleep once the face stops changing |
| Blank the screen after | 30000 ms | Measured from the last change to the face, not the last card read |
| MFRC522 card reader | on | Turn off for a display-only or bus-only build |
| PKOC credentials | on | Needs the AsymCred checkout. Off leaves a UID-only reader |
| PKOC credential width | 256-bit | Must match how the credential was enrolled. See below |
| Verify the card's signature | on | Leave it on. Off is for enrolment and the bench |
| Report the UID with no PKOC or LEAF credential | on | Off makes a door for proven credentials only |
| PKOC site / location identifier | zeros | Sent in AUTHENTICATE; the card need not act on it |
| LEAF Verified credentials | on | Needs AsymCred's `feature/leaf-verified` branch. See [LEAF Verified](#leaf-verified) |
| LEAF test root public key | empty | Accepts test cards you issued yourself. Bench only |
| How the RC522 is clocked | bit-banged | Software SPI, so the panel keeps SPI2. See below |
| Audible output | off | An active sounder on GPIO5. Enabling it also makes `osdp_CAP` claim one |
| Enclosure tamper switch | off | A normally-open switch on GPIO4 that closes when the box is opened. Leave off until one is wired |
| Discard local echo | off | Only enable if your transceiver echoes — [HARDWARE.md §8.3](docs/HARDWARE.md) |
| Card repeat window | 2000 ms | Suppresses re-reads of a card left on the antenna |
| PD serial number | 1 | Give each unit on a bus a distinct value |

### One SPI master, two peripherals

The ESP32-C6 has a single general-purpose SPI master (SPI2) and an SPI host
has one set of bus pins, so only one peripheral can be on it. That looks like
a straight choice between the display and the card reader, and it was one for
a while — but the constraint only really binds the panel. The LCD's clock and
data are soldered to GPIO7/6 and cannot be moved anywhere; the RC522's pins
were always ours to pick.

So the RC522 is the one that gives way, and it does so by being clocked
differently rather than by being switched off. The default build bit-bangs
it, leaving hardware SPI2 to the panel, and both run at once.

The cost is close to nothing. Hardware SPI2 clocks the reader at 5&nbsp;MHz and
the software bus at roughly 500&nbsp;kHz against a 10&nbsp;MHz part, but a card poll
is only a few dozen two-byte register accesses, ten times a second. Select
**Hardware SPI2** instead if you are building without the display and want
the headroom — `menuconfig` only offers it when the display is off, and the
wiring is identical either way.

Pin assignments are in [`main/board.h`](main/board.h) and are the single
source of truth — the wiring tables in HARDWARE.md follow it.

## How it fits together

```
main.c            three tasks: OSDP service, RC522 polling, LCD repaint
├── rs485.c       UART1 + MAX13487 → the PD's read/write/now_ms transport
├── rc522.c       MFRC522 driver. 14443-3 (REQA, anticollision, SELECT, UID)
│                 and 14443-4 ISO-DEP (RATS, chaining, WTX) for APDUs.
│                 Hardware SPI2 or bit-banged, chosen at one seam
├── leaf.c        the LEAF Verified join: trust anchors, one transaction
│                 from card to verified Open ID
├── pkoc.c        the PKOC join: reader identity, one transaction from
│                 card to verified credential
├── asym_port.c   what both need: mbedTLS crypto and the APDU transport
├── entropy.c     the entropy source behind every nonce
├── credential.c  what was read, in the shape the rest of the reader wants
├── tamper.c      the enclosure switch on GP4, debounced
├── osdp_reader.c the PD: identity, capabilities, handlers, event queue
├── display.c     the reader face on the ST7789: link panel, card panel
└── status_led.c  the WS2812, driven by osdp_LED (or by link state offline)

components/osdp/      wraps the OSDP-Embedded C sources as an IDF component
components/asymcred/  the same, for AsymCred's PKOC and LEAF libraries
```

Two design rules hold the concurrency together:

**Every `osdp_pd_*` call happens on one task.** The library is deliberately
free of locks and globals, which makes it portable but means calling into it
from two tasks is a data race. The card task never touches the PD; it hands
credentials over a FreeRTOS queue and the OSDP task does the enqueueing.

**The OSDP task outranks the card task.** A card read that waits an extra
millisecond is invisible to everyone. A poll answered late is a comms
failure the panel will log. That ordering is also what makes it safe to
verify a P-256 signature on the card task: tens of milliseconds of
arithmetic that the OSDP task simply preempts.

### What the library handles, so this firmware doesn't

Most of an OSDP PD is protocol mechanics, and the library absorbs them:
sequence-number policing with byte-identical retransmit detection, `osdp_BUSY`
and its sequencing rules, `osdp_COMSET` address changes applied after the
reply goes out, `osdp_ABORT` / `osdp_ACURXSIZE` / `osdp_KEEPACTIVE`, and the
spec 7.11/7.12 rule that queued credentials are discarded on a comms loss
rather than replayed at a reconnecting ACU.

What is left in `osdp_reader.c` — an identity, a capability set, a handler
that answers POLL and ID, and somewhere to put a card read — is close to the
irreducible minimum, which is why it is short.

## PKOC

A UID is not a secret. It is readable by anyone with a phone and clonable
with commodity hardware, and a reader that reports one is telling the panel
what the card broadcast, not who is holding it.

PKOC — Public Key Open Credential, PSIA's open standard — fixes that with
asymmetric cryptography. The card generates a P-256 key pair inside its
secure element at provisioning and the private key never leaves it. The
public key *is* the credential: it is registered with the access control
system at enrolment, and at the door the card proves it holds the matching
private key by signing a nonce the reader supplies.

Two things follow, and they are the whole reason to want it. This reader
holds no secret worth stealing — nothing on it would help you forge a
credential. And cloning a card requires the private key rather than the bits
it transmits, which is the difference between needing to break a secure
element and needing to stand next to someone.

```
Reader                                                    Card
  |-- RATS ------------------------------------------------>|
  |<-- ATS: frame size, how long you may wait for me --------|
  |                                                         |
  |-- SELECT (AID A000000898000001) ----------------------->|
  |<-- the protocol versions I support ------------ 9000 ----|
  |                                                         |
  |   pick a version both sides understand                  |
  |   draw a 16-byte transaction identifier from the CSPRNG |
  |                                                         |
  |-- AUTHENTICATE (version, transaction id, reader id) --->|
  |                                     sign(txid) on-card  |
  |<-- S(WTX) "still working" ------------------------------|
  |<-- public key (65) + signature (64) ----------- 9000 ----|
  |                                                         |
  |   verify ECDSA-P256-SHA256 over the transaction id      |
  |   THEN derive the credential from the X component       |
  v
osdp_RAW to the panel
```

The protocol is [AsymCred](../AsymCred)'s; the card transport is this
repository's ISO-DEP layer in `rc522.c`; `pkoc.c` is the join.

### The ordering matters

The signature is verified *before* a credential is derived, and there is no
path around it. AsymCred will not hand back a result whose signature did not
verify, and this firmware never falls back to a UID when one fails — a card
that cannot prove it holds the private key has told the reader nothing at
all, and reporting the UID it also happens to carry would quietly turn a
failed proof into a successful read.

A card with no PKOC applet is different, and is treated differently: it is an
ordinary badge and its UID is reported as before. Turn off **Report the UID
when a card has no PKOC or LEAF credential** for a door that takes proven
credentials only — the stricter setting, and the defensible one if the panel
would accept both, since a door that takes either is only as strong as the
weaker.

### Credential width

All three widths defined by the specification are taken from the X component
of the public key; they differ only in how much of it reaches the panel.

| Setting | Bits | Bytes | |
| ------- | ---- | ----- | - |
| 256-bit | 256 | 32 | The whole X component, no truncation. **The default** |
| 75-bit | 75 | 10 | PSIA's recommendation where a legacy panel cannot carry the full key |
| 64-bit | 64 | 8 | The minimum the specification defines |

Whatever you choose has to match how the credential was enrolled in the
access control system. A 75-bit reader and a 256-bit enrolment do not meet in
the middle; they simply never match.

The reply is `osdp_RAW` with format code 0x00 and the true bit count — the
75-bit form occupies ten bytes whose top five bits are zero, and the reply
says 75, not 80.

### Where the randomness comes from

The transaction identifier is the only thing making the card's signature
fresh. A predictable one — a counter, a timestamp, a PRNG from a fixed seed
— makes a captured card response replayable, which is exactly what the
protocol exists to prevent.

`esp_random()` is a true random number generator only while the RF subsystem
is running, and this firmware never brings up Wi-Fi or Bluetooth. So
`entropy.c` calls `bootloader_random_enable()`, which is ESP-IDF's answer
for precisely this case: it enables the SAR-ADC entropy source. Nothing here
uses the ADC, so it stays on for the life of the device. If you add anything
that does use the ADC, this is the line to revisit — the two cannot run at
once, and getting it wrong degrades the nonce silently.

### What it costs

A transaction is a handful of ISO-DEP frames plus a signature verification,
which lands somewhere in the low hundreds of milliseconds — most of it the
card's own arithmetic, announced with S(WTX) blocks the reader honours. It
runs on the card task at priority 5, so the OSDP task preempts all of it and
the bus never waits. The card task's stack is doubled to 8 KB in a PKOC
or LEAF build; that is where mbedTLS's elliptic curve code goes.

### Cards

The PKOC applet is an open standard, so any card carrying one works. If you
have none, AsymCred ships the card half too — a JavaCard applet under
`card/`, Apache-2.0 licensed, with a prebuilt CAP file. Load it onto a blank
JavaCard and both ends of this exchange come from the same repository.

## LEAF Verified

LEAF Verified is the LEAF Community's asymmetric credential, carried on NXP
MIFARE DUOX cards. Like PKOC, the card signs a challenge from the reader with
a P-256 key that never leaves it. Unlike PKOC, the key is not the credential.
The card also holds an X.509 certificate signed by the LEAF CA, and the
credential is the **Open ID** that certificate names.

So two signatures have to verify before anything is reported: the CA's over
the certificate, and the card's over the challenge. The certificate alone
proves nothing, since anyone can read it off a card.

The ACU receives **40 bits** in `osdp_RAW`: the Open ID in the W40-2 format
the LEAF onboarding guide specifies, 38 bits with a parity bit at each end.

Production cards need no configuration. The CA that signs them, NXP LEAF
RootCAvE200, is built in. This is not LEAF Universal, the older symmetric
scheme on DESFire, which this reader cannot read.

| What the card does | What is reported |
| ------------------ | ---------------- |
| Proves itself | The 40-bit credential |
| Has a certificate from a CA the reader does not trust | Nothing, and a warning in the log |
| Fails to prove it holds the certified key | Nothing, and a warning in the log |
| Leaves the field partway through | Nothing. Present it again |
| Is not a LEAF Verified card | Tried as PKOC, then by UID |

### Test cards

[AsymCred](../AsymCred)'s `leaf-tool` and Cred-Bench can turn a JavaCard into
a LEAF test card, issued under a test root you create. The reader refuses
those until you put the root's public key in **LEAF test root public key**, as
130 hex characters starting `04`. `leaf-tool init-ca` prints it, and this gets
it from a root certificate:

```bash
openssl x509 -in root.pem -noout -pubkey | openssl ec -pubin -outform DER | tail -c 65 | xxd -p -c 65
```

Leave it empty on a door. Whoever holds the test root's private key can issue
a card with any Open ID, and the ACU cannot tell it from a real one. The
reader warns at every boot while it is set.

A card with both applets is read as LEAF, which is always tried first.

## Secure Channel

**The reader speaks Secure Channel, and it starts in install mode.** SC1 is
built by default: AES-128 from mbedTLS on the C6's own accelerator, the
handshake nonce from the hardware RNG, and the key held in flash wrapped so
that a copy of the flash is not a copy of the key.

### Bringing one up

A reader that has never been keyed answers the handshake on **SCBK-D** — the
constant `0x30 0x31 … 0x3F` from spec D.4, which every OSDP implementation
knows. That is how a panel reaches a factory-fresh reader:

1. Power the reader. The LCD says `INSTALL / SCBK-D` and the console says
   `INSTALL MODE`.
2. Point the ACU at it with Secure Channel enabled and the default key. The
   session comes up; the LCD says `INSTALL / OPEN KEY`, still in amber,
   because a session wrapped under a published key is not a secure one.
3. Send **`osdp_KEYSET`** with a 16-byte SCBK. The reader stores it, ACKs,
   and stops answering SCBK-D from that moment.
4. The ACU re-handshakes with key selector 1. The LCD says `SECURE` in
   green.

Step 3 is one-way. From then on the only party that can talk to the reader
is one holding that key — which is the point, and which is why there is a
button for step 5.

### Where the key lives

In NVS, and by default encrypted with AES-256-GCM under a key the CPU cannot
read: `esp_hmac_calculate()` drives the C6's HMAC peripheral against a
read-protected eFuse block, so the wrapping key exists in the hardware and
nowhere else. Someone who desolders the flash gets a ciphertext only that one
chip can open.

That needs one eFuse block burned, once, per device:

```bash
head -c 32 /dev/urandom > hmac_key.bin
espefuse.py burn_key BLOCK_KEY0 hmac_key.bin HMAC_UP
rm hmac_key.bin        # nothing ever needs it again
```

Unlike flash encryption this is not a whole-device, one-way commitment — it
burns one key block and leaves the rest of the chip alone. Do it before the
reader is keyed if you can. If you do it after, the next boot rewraps the
stored key and overwrites the plaintext copy, but it cannot undo a copy
somebody already took, so give the reader a new key as well.

Old keys do not stay in flash. NVS itself only marks a value as erased, so
the reader overwrites the old one after a rotation and after a key reset.

**With no such block burned the key is stored in plaintext**, and every boot
says so at `ESP_LOGE`. That is deliberate — a bare board can still bring
Secure Channel up on the bench — but a reader on a door in that state is one
`esptool read_flash` away from having no Secure Channel at all.

Note what this does and does not do. It binds the key to the chip, not to the
firmware: anything that can execute code on this ESP32-C6 can ask the same
peripheral to unwrap the blob. **Secure Boot and flash encryption remain the
right answer** for a reader guarding anything that matters. This raises the
floor from "readable with esptool" to "requires code execution on this
specific device".

### Getting back: the physical key reset

`osdp_KEYSET` has no undo on the wire, and it must not have one — a path back
to a published key that could be reached over the bus would be the very hole
the key exists to close. So the way back is physical:

**Hold the BOOT button for 10 seconds while the reader is running.** The LCD
counts down, the LED goes amber, and at zero the stored key is erased and the
reader restarts into install mode. Releasing at any point cancels it. On an
SC2 build the paired SC2 key is erased in the same step, so the reader can be
paired again.

This does not disturb what BOOT already does. The ROM samples that pin at
reset; the firmware reads it long afterwards. Holding BOOT *across* a reset
still enters download mode, key untouched.

Once the board is in an enclosure the button is inside it — so reaching it
means opening the box, and on a build with the tamper switch fitted that is
an event the ACU is told about. The reader cannot be quietly downgraded.

The hold time is `CONFIG_OPENREADER_KEY_RESET_HOLD_MS`; the whole feature is
`CONFIG_OPENREADER_KEY_RESET`, and turning it off means a lost key can only
be recovered by re-flashing.

### What the reader face says

| | |
| - | - |
| `CLEAR TEXT` | Secure Channel compiled out. Nothing on this bus is protected |
| `INSTALL SCBK-D` | Never keyed, waiting for an `osdp_KEYSET` |
| `INSTALL OPEN KEY` | Session up — under the key from the specification |
| `NO SESSION` | Keyed, and the ACU has not established a session. Usually a key mismatch |
| `SECURE` | Keyed, session established, or an SC2 session is up. The only green one |
| `KEY FAULT` | A key is stored and will not come back. See below |

`KEY FAULT` means the key store is damaged, or the flash was moved to a
different chip than the eFuse that wrapped it. The reader then refuses
**every** handshake, including SCBK-D, and sends no card reads. In the clear
it answers only `osdp_ID`, `osdp_CAP` and `osdp_COMSET`, like any keyed
reader. That is on purpose: a reader that fell back to install mode whenever
its key store looked damaged would hand anyone who can corrupt flash a
downgrade to a published key. Hold BOOT to return it to install mode
deliberately.

A new board can show `KEY FAULT` on its first boot if its flash still holds
something else. Hold BOOT once, or run `idf.py erase-flash` before flashing.

## Secure Channel 2 and PQC pairing (experimental)

On the `experiment/osdp-sc2` branch, with `CONFIG_OPENREADER_SC2` on, the
reader also speaks **OSDP Secure Channel 2**: AES-256-GCM on the wire, with
session keys derived by KMAC256. SC2 runs alongside SC1, and the ACU chooses
which channel to open.

What changes is where the key comes from. SC1's key arrives in
`osdp_KEYSET`, over a session that starts on the published SCBK-D. SC2's key
comes from **pairing**: the reader and the ACU check each other's certificates
with ML-DSA-44 and agree a key with ML-KEM-768, so the key never crosses the
wire.

This is experimental. SC2 and pairing exist only on OSDP-Embedded's
`feature/osdp3` branch, and the credentials below are demonstration material.
That library now calls SC2 **OSDP 3**, so its API and docs use that name. This
firmware's options and logs still say SC2.

### Building it

You need three things beyond a normal build:

1. **OSDP-Embedded at `feature/osdp3`**, commit `7b710b5` or later. Point
   `OSDP_EMBEDDED_DIR` at that checkout.
2. **wolfSSL v5.9.4-stable or later**, as a sibling `wolfssl` directory or
   wherever `WOLFSSL_ROOT` points. 5.9.4 is the first release with KMAC256.
   The ESP Component Registry stops at 5.8.2, so this is a git checkout.
   `components/wolfssl` wraps it, and
   `components/wolfssl/include/user_settings.h` is the only place it is
   configured.
   ```bash
   git clone --branch v5.9.4-stable --depth 1 https://github.com/wolfSSL/wolfssl.git
   ```
3. **This reader's pairing credential**, `main/pair_credentials.h`: its
   certificate, its ML-DSA-44 key pair, and the CA it trusts. It holds a
   private key, so git ignores it. Generate one per reader with
   OSDP-Embedded's host tool, giving each reader its own serial and its own
   seed:
   ```bash
   osdp-pair-provision --out main/pair_credentials.h \
       --manufacturer "Z-bit Systems" --model OpenReader \
       --serial 00000001 --device-seed 0x81
   ```
   The build stops and prints this command if the file is missing. Run it
   again if yours dates from before pairing moved to X.509 certificates: a
   file without `osdp_pair_ca_name` in it does not compile. The same serial
   and seed give the same key pair. The ACU has to be on X.509 too, which for
   OSDP.Net means its `feature/osdp3` branch.

Then build in a directory of its own, so the SC2 settings never touch your
normal `sdkconfig`. `sdkconfig.sc2` turns SC2 on:

```powershell
$env:OSDP_EMBEDDED_DIR = "..\OSDP-Embedded-sc2"
idf.py -B build-sc2 -D SDKCONFIG=build-sc2/sdkconfig `
       -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.sc2" build flash
```

That build starts from the defaults, not from your `sdkconfig`, so anything
you set for your board is missing from it until you say so again. A fitted
buzzer is the one you notice: the reader stays silent and `osdp_CAP` reports
no audible output. Put what your board has in `sdkconfig.local`, which git
ignores, and add it to the end of the `SDKCONFIG_DEFAULTS` list:

```
CONFIG_OPENREADER_BUZZER=y
CONFIG_OPENREADER_TAMPER=y
```

`SDKCONFIG_DEFAULTS` only fills in a new `sdkconfig`. For a build directory
that already has one, delete `build-sc2/sdkconfig` first or use `menuconfig`.

A build without SC2 needs neither wolfSSL nor the credential, and
`components/wolfssl` compiles to nothing.

### Pairing and the paired key

- **The first ACU to pair keys the reader.** With
  `CONFIG_OPENREADER_SC2_DENY_REPAIR` on, the default, any later pairing is
  refused, so nothing else on the bus can replace the key. Holding the
  key-reset button clears it and opens pairing again.
- **Being keyed on one channel closes the other.** A paired reader stops
  answering SCBK-D, so nobody can open an SC1 session on the published key.
  A reader keyed over SC1 refuses pairing, unless
  `CONFIG_OPENREADER_SC2_DENY_REPAIR` is off. To move a reader from SC1 to
  SC2, hold the key-reset button first, then pair.
- **The paired key is stored like the SC1 key:** in NVS, wrapped under the
  eFuse HMAC key if one is burned. The reader saves it before telling the ACU
  that pairing succeeded, so a pairing the ACU believes in always survives a
  power cycle.
- **If the stored key won't load**, SC2 and pairing both stay off rather than
  pairing over a damaged key store, the same rule SC1 follows. The key reset
  is the way back.
- **`osdp_KEYSET` over an SC2 session** rotates the SC2 key: KeyType `0x02`,
  32 bytes. The new key takes effect at the next SC2 handshake.
- After each pairing, the console logs how much of the OSDP task's stack was
  never used and the lowest free heap, for trimming
  `CONFIG_OPENREADER_OSDP_TASK_STACK`.

### On the bench

Measured with [OSDP-SC2-Benchmark](../OSDP-SC2-Benchmark) against this board
at 38400 baud, with OSDP.Net as the ACU. This was before pairing moved to
X.509 certificates, which are about 175 bytes larger:

| | Result | Median |
| - | - | - |
| Pairing (ML-KEM-768 + ML-DSA-44) | 1/1 | 6.5 s |
| SC2 session setup | 5/5 | 638 ms |
| `osdp_KEYSET` over SC2 | 5/5 | 54 ms |

99% of the pairing time is the serial link: about 5 KB each way. The
reader's own crypto barely registers, even in software, so a faster baud rate
is what makes pairing quicker.

### Before this goes near a door

- **The credentials are demonstration material.** `osdp-pair-provision`
  issues them under the OSDP.Net demo CA, whose private key anyone can
  derive. Until there is a real CA, anyone can pair with an unpaired reader.
- **wolfCrypt runs in software.** PKOC and the SC1 key store already use the
  C6's AES and SHA hardware through mbedTLS, and nobody has checked that
  wolfSSL's hardware port shares it safely.
- **Stack and heap on the C6 are not yet measured.** The 32 KB stack is sized
  from x86-64 figures for wolfSSL 5.8.2. Read the log line after a pairing.

## Testing without a panel

The OSDP-Embedded repo ships two tools that make this much less painful:

- `osdp-acu-mock` — a live ACU on a PC serial port. Drives this reader over a
  USB-RS485 adapter.
- `osdp-mcp` — the same thing driven by an AI agent, which can script replies,
  inject NAKs, force session loss and dump the decoded wire history.

For a second, independent ACU, use [OSDP.Net](https://github.com/Z-bit-Systems-LLC/OSDP.Net)
from Z-bit Systems. It's a .NET control-panel library that also ships a
ready-built ACU Console for Windows, Linux and macOS. Because it shares no code
with OSDP-Embedded, it catches interop bugs that testing the reader against
its own library's ACU can't.

## Licence

The OSDP-Embedded library is GPL-3.0-or-later; see its `LICENSING` file for
how that applies to a device built on it.
