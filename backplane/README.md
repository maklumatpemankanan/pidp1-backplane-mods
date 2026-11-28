# ESP32 IoT backplane mod

This fork of [obsolescence/pidp1](https://github.com/obsolescence/pidp1) adds the
ESP32 IoT backplane to the PDP-1 simulator. Hardware, firmware history and KiCad
files: [maklumatpemankanan/pidp1-backplane-mods](https://github.com/maklumatpemankanan/pidp1-backplane-mods).

## Install

Exactly like the original, the repo must live in `/opt/pidp1`:

```
cd /opt
sudo git clone https://github.com/maklumatpemankanan/pidp1.git
/opt/pidp1/install/install.sh
```

`install.sh` applies the mod automatically before it compiles the simulator.
For a quick rebuild after editing the backplane code:

```
/opt/pidp1/install/install.sh --recompile
```

## IOT instructions

| instruction | octal | what happens |
| ----------- | ----- | ------------ |
| `iot 12` | 720012 | output: IO (18 bit) + AC (bits 6-17) to backplane device 12, returns at once |
| `iot i 12` | 730012 | same, but the CPU waits until the device has finished its READY handshake |
| `iot 13` | 720013 | input: 18 bit value from backplane device 13 into IO (waits up to 50 ms), then ACK pulse |
| `iot i 13` | 730013 | input with handshake: the CPU waits until the device has valid data, value goes into IO |
| `iot 3` (tyo) | | IO + AC are also sent to backplane device 03 |
| `iot 77` | 720077 | status of device `AC & 77` into IO, clears its flags (see below) |

`i` is the PDP-1 wait bit (010000), the same as in DEC's `tyo` = 730003.
While the CPU waits, the emulator keeps running: lights, display and the
debugger stay alive. If the device never answers, the firmware reports
TIMEOUT; if the backplane is gone or runs firmware v1d, the simulator releases
the IOT after 2 s.

Status word from `iot 77`:

| IO bit | octal | meaning |
| ------ | ----- | ------- |
| 0 | 400000 | DONE - device finished since the last `iot 77` |
| 1 | 200000 | TIMEOUT - device did not answer in time |
| 2 | 100000 | ATTN - device asked for attention (ATTN line) |
| 3 | 040000 | backplane connected |

Bit 0 is the sign bit, so `spi i` skips if DONE is set:

```
	iot 12		/ start output, no waiting
	...		/ do something else
wt,	law 12
	iot 77		/ status of device 12
	spi i		/ skip if DONE
	jmp wt
```

A device with an ATTN line and an `sbs` channel in the firmware table causes a
sequence break when it raises ATTN (and when a non-waiting IOT to it is DONE).
That is the way to handle e.g. a keyboard without polling.

## Adding a device

1. **Simulator** - add a `case` to `iot_pulse()` in
   `src/blincolnlights/pdp1/pdp1.c`. Free device codes: 010, 014-025, 031,
   032, 034-047, 057-073, 075, 076 (077 is the status IOT, 63 is reserved
   on the backplane for the program flags).

   ```c
	case 014:	// my output device
		if(pulse)
			pdp1_esp32_output(pdp, dev, nac);
		break;

	case 015:	// my input device
		if(pulse) {
			pdp1_esp32_input(pdp, dev, nac);
			pdp1_esp32_send_ack(pdp);	// optional ACK pulse
		}
		break;
   ```

   `nac` is set by the IOT's wait bit; passing it on is all it takes to get
   the handshake. Then regenerate the patch:

   ```
   cd /opt/pidp1/src/blincolnlights
   git diff -- pdp1/main.c pdp1/pdp1.c pdp1/pdp1.h pdp1/Makefile > ../../backplane/blincolnlights-backplane.patch
   ```

2. **Firmware** - only if the device needs a handshake: add a line to
   `device_config[]` in `firmware/esp32_pdp1_backplane_v2.ino` (configuration
   section at the top):

   ```c
   //  device  READY line                 ATTN line                  timeout_ms  sbs
       { 014,  MCP_PIN(2, 0, ACTIVE_LOW), NO_PIN,                    100,        NO_SBS },
       { 015,  MCP_PIN(2, 1, ACTIVE_LOW), MCP_PIN(2, 2, ACTIVE_LOW), 100,        3      },
   ```

   - `MCP_PIN(chip, pin, level)`: chip 0-7 (7 = optional extra MCP, set
     `USE_MCP7 true`), pin 0-15 = GPA0-7, GPB0-7. Free: MCP 2 pins 0-7 (GPA)
     and the extra MCP. Don't use MCP 2 pins 8 (ACK), 9 (old io_select,
     shares the port with the program flag interrupt) and 10-15 (program flags).
   - `GPIO_PIN(gpio, level)`: a free GPIO of the WT32-ETH01 (GPIO 34-39 have
     no pull-ups).
   - Device numbers in octal with a leading `0`, as in the PDP-1 program.
   - Devices without an entry behave exactly like firmware v1d.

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
  byte 7 = sequence number, echoed back.
- ESP32 -> PDP-1: `0xAA` ACK for every packet taken, and 8 byte packets: byte 4
  status (DONE, TIMEOUT, ATTN, DATA), byte 5 sequence break channel + 1.
  All packet bytes are <= 0x3F, so ACKs and packets are always told apart.
- Firmware v1d still works: its answers have status 0, which counts as a
  plain input response.
- No waiting for an ACK after each IOT: up to 8 packets may be in flight.
- The connection stays up while POWER is off; the program flags keep the
  backplane's last reported state.

## Files

- `src/pdp1_backplane.c`, `src/pdp1_backplane.h` - backplane driver, copied into
  `src/blincolnlights/pdp1/`. Edit them here, then `install.sh --recompile`.
- `blincolnlights-backplane.patch` - the hooks in `main.c`, `pdp1.c`,
  `pdp1.h` and `Makefile` of the simulator.
- `apply_backplane.sh` - applies / reverts / checks the above (`--revert`, `--check`).
- `firmware/esp32_pdp1_backplane_v2.ino` - ESP32 firmware with handshake table.

The submodule `src/blincolnlights` itself stays the unmodified upstream
version; the mod is applied on top of it at install time.

## Updating from upstream

```
git remote add upstream https://github.com/obsolescence/pidp1.git   # once
git pull upstream main
git submodule update --init --recursive
backplane/apply_backplane.sh --check
```

If `--check` reports that the patch no longer fits, upstream changed the
simulator around the hooks: apply the changes by hand in
`src/blincolnlights/pdp1/` and regenerate the patch (command above).

Patch last verified against blincolnlights commit `412c142` (2026-08-18).
