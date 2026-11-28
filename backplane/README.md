# ESP32 IoT backplane mod

This fork of [obsolescence/pidp1](https://github.com/obsolescence/pidp1) adds the
ESP32 IoT backplane to the PDP-1 simulator. Hardware, firmware and KiCad files:
[maklumatpemankanan/pidp1-backplane-mods](https://github.com/maklumatpemankanan/pidp1-backplane-mods).

## Install

Exactly like the original, the repo must live in `/opt/pidp1`:

```
cd /opt
sudo git clone https://github.com/<your-account>/pidp1.git
/opt/pidp1/install/install.sh
```

`install.sh` applies the mod automatically before it compiles the simulator.
For a quick rebuild after editing the backplane code:

```
/opt/pidp1/install/install.sh --recompile
```

## What the mod does

| PDP-1 side | backplane |
| ---------- | --------- |
| TCP port 7200 | ESP32 connects here (one connection, a new one replaces the old) |
| `iot 3` (tyo) | IO + AC are also sent to backplane device 03 |
| `iot 12` | output: device id, IO (18 bit) and AC (bits 0-11) to the backplane, waits for ACK `0xAA` |
| `iot 13` | input: 18 bit word from the backplane into IO, then ACK control packet |
| device 63 packet from ESP32 | sets the 6 program flags asynchronously |

Packet format: see `src/pdp1_backplane.h`.

## Files

- `src/pdp1_backplane.c`, `src/pdp1_backplane.h` – backplane driver, copied into
  `src/blincolnlights/pdp1/`. Edit them here, then `install.sh --recompile`.
- `blincolnlights-backplane.patch` – the small hooks in `main.c`, `pdp1.c`,
  `pdp1.h` and `Makefile` of the simulator.
- `apply_backplane.sh` – applies / reverts / checks the above (`--revert`, `--check`).

The submodule `src/blincolnlights` itself stays the unmodified upstream
version; the mod is applied on top of it at install time.

## Updating from upstream

```
git remote add upstream https://github.com/obsolescence/pidp1.git   # once
git fetch upstream && git merge upstream/main
git submodule update --init --recursive
backplane/apply_backplane.sh --check
```

If `--check` reports that the patch no longer fits, upstream changed the
simulator around the hooks: apply the changes by hand in
`src/blincolnlights/pdp1/`, then regenerate the patch with

```
cd src/blincolnlights
git diff -- pdp1/main.c pdp1/pdp1.c pdp1/pdp1.h pdp1/Makefile > ../../backplane/blincolnlights-backplane.patch
```

Patch last verified against blincolnlights commit `412c142` (2026-08-18).
