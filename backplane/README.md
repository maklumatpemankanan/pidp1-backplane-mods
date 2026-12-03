# ESP32 IoT backplane mod

This fork of [obsolescence/pidp1](https://github.com/obsolescence/pidp1) adds the
ESP32 IoT backplane to the PDP-1 simulator. Hardware (Gerber and KiCad files,
part list, build instructions, device cards) and firmware v1d:
[../hardware/](../hardware/README.md).

## Install

The mod installs into `/opt/pidp1-backplane-mods`, **next to** an original
PiDP-1 in `/opt/pidp1` (any other directory works too, every script finds its
own installation):

```
cd /opt
sudo git clone https://github.com/maklumatpemankanan/pidp1-backplane-mods.git
/opt/pidp1-backplane-mods/install/install.sh
```

`install.sh` applies the mod automatically before it compiles the simulator.
For a quick rebuild after editing the backplane code:

```
/opt/pidp1-backplane-mods/install/install.sh --recompile
```

## Original and mod side by side

Both installations can stay on the Pi, but only one runs at a time (same
TCP ports, same front panel). The commands in `/usr/local/bin` (`pdp1`,
`pdp1control`, `monas`, ...) and the autostart belong to the **active**
installation; `install.sh` asks whether to make it active. Switch with:

```
pidp1-select                        # list installations, show the active one
pidp1-select pidp1-backplane-mods   # the mod
pidp1-select pidp1                  # the original
```

`pidp1-select` stops a running PiDP-1 before it switches. Desktop icons of
the mod are named `pidp1-backplane-mods-*.desktop` and titled
"... (pidp1-backplane-mods)", so they don't replace the original ones.
The original installation is not changed in any way.

## Configuring devices - no recompiling

Devices are described in `backplane/devices/*.ini` (see `devices/devices.ini`
for all keys):

```ini
[device 14]
name      = printer
type      = output        ; output | input
handshake = yes           ; yes: "iot i 14" waits for DONE, no: wait bit ignored
ready     = mcp 2 0 low   ; READY line on the backplane, or gpio 4 high, or none
attn      = none          ; ATTN line, same format
timeout   = 200           ; READY timeout, ms
setup     = 0             ; us the data is on the bus before CS (or e.g. 2ms)
strobe    = 0             ; minimum CS time in us (or e.g. 5ms) - for slow devices
acktime   = 0             ; ACK pulse length in us (or e.g. 5ms), 0 = 20 us
sbs       = none          ; sequence break channel 0-15
ack       = no            ; input only: ACK pulse after reading (yes = bus ACK
                          ;   line, or an own line: mcp 2 4 high / gpio 4 high)
mirror    = none          ; output only: tyo | punch, see below
feed      = none          ; input only: tyi, see below
format    = fiodec        ; fiodec | ascii, for mirror and feed
```

- Every `[device NN]` section makes IOT NN a backplane device; nothing has
  to be added to `pdp1.c`.
- The files are read at start and **reloaded within a second whenever one
  changes**. The READY/ATTN lines, timeouts and break channels are sent to the
  ESP32 (firmware v2) on connect and after every reload - no reflashing.
- Device codes the simulator uses itself (e.g. 03 tyo, 04 tyi) are only
  allowed with `mirror` or `feed`, the number is then just the CS line: e.g. a
  printer on CS 03 with `mirror = tyo`, a keyboard on CS 04 with
  `feed = tyi`. Otherwise they are refused with a message. A mirror on 03
  replaces the raw copy of `mirror_tyo`. Errors name file and line. The simulator prints the
  loaded table on its console: `screen -r pidp1` (leave with Ctrl-A D).
- No `*.ini` file at all: devices 12 (output) and 13 (input, ACK) are the
  defaults and the firmware uses its built-in table `device_config[]`.
- `PDP1_BACKPLANE_DIR` overrides the directory.

## Using devices in parallel: printer, keyboard

A backplane device can work **alongside** a built-in device; PDP-1 programs
keep using `tyo`/`tyi` and need no change:

```ini
[device 14]
name    = dot matrix printer
type    = output
mirror  = tyo          ; gets every character the typewriter prints
format  = ascii        ; converted from FIO-DEC, see below
newline = crlf         ; crlf | lf | cr
handshake = yes
ready   = mcp 2 0 high ; Centronics BUSY: high = took the data, low = done
timeout = 500

[device 15]
name    = FIO-DEC keyboard
type    = input
feed    = tyi          ; key codes go into the typewriter input
format  = fiodec       ; fiodec: the card sends FIO-DEC codes (also 072/074 shifts)
                       ; ascii:  the card sends ASCII, converted like telnet input
attn    = mcp 2 1 low  ; "key pressed" - required; or pf1..pf6, see below
ack     = yes          ; ACK pulse after the code was read: yes = bus ACK line,
                       ; or the device's own line, e.g. ack = mcp 2 4 high
```

- `mirror = tyo`: every character `tyo` accepts is also sent to the device.
  `format = fiodec` sends the 6-bit code (IO bits 12-17) as it is;
  `format = ascii` keeps track of upper/lower case, drops the shift and
  colour codes, turns carriage return into `newline` and sends one ASCII byte
  (IO bits 10-17) per character. PDP-1 characters ASCII doesn't have are
  replaced as on the telnet typewriter: `·`→`@`, `‾`→`` ` ``, `⊃`→`#`, `∨`→`!`,
  `∧`→`&`, `↑`→`^`, `→`→`\`, `×`→`*`.
- `mirror = punch`: every line `ppa`/`ppb` punches is also sent (8 bits).
- `bitorder = reversed` mirrors the 18-bit word for `mirror` and `feed`. By
  default the lowest data bit (ASCII D0) is on PDP-1 IO bit 17, the rightmost
  lamp. If a card has D0 on the line of IO bit 0 (the leftmost lamp, the
  PDP-1 numbers its bits from the left), use `reversed`.
- `feed = tyi`: when the device raises ATTN, the simulator reads it and
  types the key into the typewriter, exactly like a key on the telnet
  typewriter (port 1041): case shift codes are added for ASCII, the key is
  echoed to every telnet client, the program sees it with `tyi` and program
  flag 1 / the typewriter break as usual. The keyboard has to hold the code
  until it is read; `ack = yes` tells it when.
- `attn = pf1` (... `pf6`): the keyboard signals a key on a program flag
  line of the backplane, as the real typewriter did with flag 1. That flag is
  then not passed to the PDP-1 directly - it only starts the read. The PDP-1
  sees flag 1 when the simulator has put the key into the typewriter, so
  `tyi` never reads an old character. The other flags pass as before.
- `ackmode = level` (with `attn = pfN`): a 4-phase handshake with the
  keyboard - ACK goes on after the read and stays on until the keyboard takes
  its strobe back, then goes off. For controllers that poll the ACK line.
- A `feed = tyi` device is only read when the program has taken the last key
  (flag 1 cleared, at most one key per 26 ms - the typewriter takes one per 25 ms). Until then keys wait in the
  device's own buffer instead of getting lost in the typewriter.
- `readymode = busy` for outputs: wait until the READY line (BUSY) is off,
  then a short strobe; the device raises BUSY itself, like a printer port.
  The default 4-phase mode waits for READY after the strobe and misses a
  BUSY pulse that is over before it looks.
- The telnet typewriter, mirrors and feeds all work at the same time. Several
  mirrors (e.g. printer and a display) are fine.
- `mirror_tyo = yes` in `[backplane]` additionally sends raw IO/AC to device 03,
  as in the first version of the mod.

## IOT instructions

| instruction | octal | what happens |
| ----------- | ----- | ------------ |
| `iot NN` | 7200NN | output device: IO (18 bit) + AC (bits 6-17) to the backplane, returns at once |
| `iot i NN` | 7300NN | same, the CPU waits until the device is DONE (with `handshake = yes`) |
| `iot NN` | 7200NN | input device: value into IO (waits up to 50 ms) |
| `iot i NN` | 7300NN | input with handshake: the CPU waits until the device has valid data |
| `iot 3` (tyo) | | also sent to backplane device 03 (`mirror_tyo`) |
| `iot 77` | 720077 | status of device `AC & 77` into IO, clears its flags (see below) |

`i` is the PDP-1 wait bit (010000), the same as in DEC's `tyo` = 730003.
While the CPU waits, the emulator keeps running: lights, display and the
debugger stay alive. If the device never answers, the firmware reports
TIMEOUT; if the backplane is gone or runs firmware v1d, the simulator releases
the IOT after 2 s. With `handshake = no`, `iot i NN` finishes at once.

Status word from `iot 77`:

| IO bit | octal | meaning |
| ------ | ----- | ------- |
| 0 | 400000 | DONE - device finished since the last `iot 77` |
| 1 | 200000 | TIMEOUT - device did not answer in time |
| 2 | 100000 | ATTN - device asked for attention (ATTN line) |
| 3 | 040000 | backplane connected |

Bit 0 is the sign bit, so `spi i` skips if DONE is set:

```
	iot 14		/ start output, no waiting
	...		/ do something else
wt,	law 14
	iot 77		/ status of device 14
	spi i		/ skip if DONE
	jmp wt
```

A device with an ATTN line and an `sbs` channel causes a sequence break when
it raises ATTN (and when a non-waiting IOT to it is DONE). That is the way to
handle e.g. a keyboard without polling.

## Firmware table (fallback)

`device_config[]` at the top of `firmware/esp32_pdp1_backplane_v2.ino` is only
used until the simulator sends its table, i.e. when there are no INI files.
The firmware prints the active table on its serial console. MCP 7, the
optional extra MCP, needs `USE_MCP7 true` in the firmware.

## Handshake on the backplane (firmware v2)

4-phase handshake, for output and input:

```
CS     ____/‾‾‾‾‾‾‾‾‾‾‾‾‾‾‾‾\_____________
READY  __________/‾‾‾‾‾‾‾‾‾‾‾‾‾‾‾‾‾\______   (shown active high)
               device took      device
               the data /       released
               data valid       READY
```

1. data on the bus (output), CS on
2. wait until READY is active - for input the data is read now
3. CS off
4. wait until READY is inactive
5. report DONE (or TIMEOUT if step 2 took longer than `timeout_ms`)

Several devices may share one READY line, since only one CS is ever active.
A shared line must be driven open-drain by the devices with a pull-up on the
backplane, i.e. active low.

While the firmware waits for a READY line, it processes nothing else - keep
`timeout_ms` short (well below 1000 ms).

## Protocol

See `src/pdp1_backplane.h`. In short:

- PDP-1 -> ESP32: 8 byte packets. Byte 6 bit 0 = "IOT waits, report DONE",
  byte 7 = sequence number, echoed back. Config packets (`0xC0 | device`)
  carry the device table; firmware v1d ignores them.
- ESP32 -> PDP-1: `0xAA` ACK for every packet taken, and 8 byte packets: byte 4
  status (DONE, TIMEOUT, ATTN, DATA), byte 5 sequence break channel + 1.
  All packet bytes are <= 0x3F, so ACKs and packets are always told apart.
- Firmware v1d still works: its answers have status 0, which counts as a
  plain input response.
- No waiting for an ACK after each IOT: up to 8 packets may be in flight.
- The connection stays up while POWER is off; the program flags keep the
  backplane's last reported state.

## SBS16 interface (port 7201)

A second, separate device: a WT32-ETH01 with one MCP23S17 brings the 16
channels of the sequence break system (Type 120) out to 16 inputs. Every
input that goes active requests a break on its channel, exactly like `isb`.
It runs next to the backplane, on its own TCP port **7201**.

- Firmware: `firmware/esp32_pdp1_sbs16_v1.ino` (copy it into a folder of the
  same name before flashing). Same SPI wiring as the backplane (SCK 14,
  MISO 2, MOSI 15, CS 4, INTA -> IO5), MCP address 0, LEDs on 32/33.
- Inputs: 1-8 = GPA0-7 = channel 0-7, 9-16 = GPB0-7 = channel 10-17 (octal).
  Active high with a pull-down on every input (`ACTIVE_HIGH_MASK`), one
  request per rising edge, 5 ms debounce, short pulses are caught by INTCAP.
- When the interface connects, the simulator switches to the 16 channel
  system (as `sbs 16` on port 1040) and prints it on its console. A request
  on a channel that is off (`asc` missing) is dropped, as on the real
  machine; the console says so once per channel. With sequence break mode
  off the request waits for `esm`.
- One request flip-flop per channel, as on the Type 120: requests that come
  faster than the program takes the break count once.
- The simulator's own devices use channels 1 (reader), 6 (punch),
  7 (typewriter in) and 10 (typewriter out) as well.
- `tools/sbs16_monitor.py` stands in for the simulator on port 7201 and shows
  every packet - for checking the wiring (stop the simulator first).
- Test program `hardware/03_programs/sbs16test.mac` (`.rim`): turns all 16
  channels on; every break on channel n toggles IO bit n (channel 0 = leftmost
  IO lamp), AC counts all breaks. It uses no device itself.

Protocol, ESP32 -> PDP-1, 8 byte packets, all bytes <= 0x3F: `01 v` HELLO
(firmware version), `02 ch n` REQ (channel 0-15, counter), `03 a b c`
STATE (active inputs, 6/6/4 bits). PDP-1 -> ESP32: nothing yet.

## Files

- `src/pdp1_backplane.c`, `src/pdp1_backplane.h` - backplane driver, copied into
  `src/blincolnlights/pdp1/`. Edit them here, then `install.sh --recompile`.
- `blincolnlights-backplane.patch` - the hooks in `main.c`, `pdp1.c`,
  `pdp1.h` and `Makefile` of the simulator (ports 7200 and 7201).
- `apply_backplane.sh` - applies / reverts / checks the above (`--revert`, `--check`).
- `devices/*.ini` - device configuration, read at runtime.
- `firmware/esp32_pdp1_backplane_v2.ino` - ESP32 firmware v2.
- `firmware/esp32_pdp1_sbs16_v1.ino` - firmware of the SBS16 interface.
- `tools/sbs16_monitor.py` - shows what the SBS16 interface sends (port 7201).

The submodule `src/blincolnlights` itself stays the unmodified upstream
version; the mod is applied on top of it at install time.

## Updating from upstream

```
git remote add upstream https://github.com/obsolescence/pidp1.git   # once
git pull upstream main
git submodule update --init --recursive
backplane/apply_backplane.sh --check
```

If `git pull` reports a conflict in one of the scripts (e.g.
`bin/pdp1control.sh`), upstream changed a file the side-by-side install
touched: take upstream's change and replace `/opt/pidp1` with `${PIDP1_DIR}`
again.

If `--check` reports that the patch no longer fits, upstream changed the
simulator around the hooks: apply the changes by hand in
`src/blincolnlights/pdp1/` and regenerate the patch:

```
cd /opt/pidp1-backplane-mods/src/blincolnlights
git diff -- pdp1/main.c pdp1/pdp1.c pdp1/pdp1.h pdp1/Makefile pdp1/typtelnet.c > ../../backplane/blincolnlights-backplane.patch
```

Patch last verified against blincolnlights commit `412c142` (2026-08-18).
