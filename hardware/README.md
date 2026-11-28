# PIDP1 IOT-BACKPLANE

this is a hardware modification for the pidp1-simulator from oscar vermeulen (link)
with this modification you add the ability to connect external hardware to your pidp1. 
this modification works with the rack-kit, the console-kit and with the virtual panel.

on the backplane you get the data from the IO-Register (all 18 Bits), the data from the AC-Register (bits 0-11) and a ack-line to send a response to the device on the backplane (e.g. for tyi).
from the backplane you can send the 6 Programflags, if a Programflag change the level a interrupt sends the data of the flag to the pidp1 immediately.

the backplane is controlled by a wt32-eth01 module. the gpios are expanded by 7 mcp23s17 port expander on the spi-bus of the esp32. 

with this version you can control 16 devices from your pidp1. later a adapter will be availible to connect 16 devices more to the backplane.

the backplane communicate asynchron with the pidp1 over TCP Port 7200. The simulator side lives in [../backplane/](../backplane/) of this repository.

the esp32 uses both cores, core0 for the ethernet connection and core1 for the spi-handling. 

<img title="" src="./02_backplane/pictures/backplane_v1d.jpg" alt="">
*Backplane Hardware Revision v1d (the newest is v1da with minor changes to the layout)*

## BUILD THE BACKPLANE

For a full build of my Backplane you need

- 1 Backplane-Controller-PCB

- 1 Backplane-Left-PCB

- 1 Backplane-Right-PCB

solder from small to big components, but first solder the 2 pinsockets on the back of the controllerboard. these both sockets are the only components on the back of the controller-board.

then solder capacitors, resistors, jumper, leds. then ic-sockets, the usb-connector and at the end the wt32-eth01 module. its important that you solder the pinheader at the bottom of your wt32-module (see the pictures)

if all components are soldered, insert the 7 mcp23s17-ics to the sockets. be carefull of the pins of the ics !

now solder the backplane-connector-boards (Left & Right), take a closer look that you solder the pinsockets on the correct side of the pcb! you have a pcb for the left and one for the right side!
its labeled on the top corner . the first connector is a 90 degree pinheader to connect to the controller-board. solder first 2 pins of the connector on both pcbs, screw them together an look that they fits in the pinsockets of the controllerboard. if the pcbs fits to the controller-board you can solder the other components to the pcbs.

##### other Information

The J16 pin header connector (bottom left) on the controller board does not need to be soldered. This is only necessary if you are using the backplane with my ESP32 adapter. It is recommended to use an angled pin header connector when soldering J16. This ensures that the WT32-ETH01 module will fit into the pin header sockets even after J16 is soldered.

<img title="" src="./02_backplane/pictures/backplane_controller_v1da.png" alt="">

Please be sure that you buy a module without soldered pinheaders. you must solder the pinheaders upside-down and put the WT32-ETHO01-Module into the Pinsockets.

## Part-List

|     | Backplane-Controller                    |
| --- | --------------------------------------- |
| 7   | IC-Socket DIP28                         |
| 7   | MCP23S17 DIP28                          |
| 1   | Resistor-Network DIL8 10K               |
| 7   | CAP 100nF                               |
| 3   | Resistor 390R                           |
| 3   | LED 5mm                                 |
| 3   | LED-Spacer (optional)                   |
| 1   | 7Pin angled Pinheader                   |
| 1   | 6Pin Pinheader                          |
| 2   | 2x20Pin Pinsocket                       |
| 1   | USB-B Connector                         |
| 2   | 13Pin Pinsocket                         |
| 1   | 6Pin Pinsocket                          |
| 1   | 2Pin Pinheader                          |
| 8   | 8Pin Pinheader                          |
| 1   | WT32-ETH01 Module without soldered Pins |

 

|     | Backplane-Left & Backplane-Right |
| --- | -------------------------------- |
| 8   | 2x20Pin Pinsocket                |
| 1   | 2x20Pin angled Pinheader         |
| 4   | Plastic-PCB-Standoffs 10mm       |
| 8   | M3 Plastic-Screws                |

## Features

- PiDP1 can send the 18-Bits of the IO-Register to the Backplane-Device

- AC0-11 are displayed on the Backplane, you can use the AC-Bits for addressing or something (dpy does this for the x-coordinates)

- If a 1 is present at the Programflag-Pins on the Backplane, the Bits are immediately transferred to the PiDP1 (you can see the PF-Leds on the PiDP1)

- the PiDP1 can send a Acknowledge Signal to the Backplane

- 9 free Pins for free use (e.g. more ACK-Signals) (8 Pins directly on MCP#2, 1 Pin oh the 2x20 Pin Pinheader for every-Device)

- Status-Leds for Power, Ethernet-Connection, PDP1-Connection

## INSTALL on the PIDP1

The software for the backplane is part of this repository. It installs into
`/opt/pidp1-backplane-mods`, next to an original PiDP-1 in `/opt/pidp1`;
`install.sh` builds the simulator with the backplane support automatically,
no copying or recompiling by hand:

```
cd /opt
sudo git clone https://github.com/maklumatpemankanan/pidp1-backplane-mods.git
/opt/pidp1-backplane-mods/install/install.sh
```

Switch between the original and the mod with `pidp1-select`. Everything about
the software side - device configuration in INI files, handshake, IOT
instructions, printer/keyboard in parallel to the typewriter - is in
[../backplane/README.md](../backplane/README.md).

## Program for testing the Backplane

**testword_12.rim**

the Program sends the values of the testword-switches on every change to the IOT-Device 012 until you press the stop-switch.

```
TWRD

/ test word switch monitor - send to iot 12 on change
400/
main,    cla            / clear accumulator
    dac tw              / initialize tw to 0

loop,    lat            / load accumulator from test word switches
    dac temp            / save current switch value
    sad tw              / skip if different from stored value
    jmp loop            / same -> back to start

    / switches changed - send to iot 12
    lio temp            / load new value to IO register
    cla                 / clear accumulator
    iot 12              / send to IOT device 12

    / update stored value
    lac temp            / load new value
    dac tw              / save as new tw

    jmp loop            / back to start

/ data storage
tw,    0                / stored test word value
temp,    0              / temporary storage

start main
```

## Install the Firmware on the WT32-ETH01-Module

The current firmware is **v2**:
[../backplane/firmware/esp32_pdp1_backplane_v2.ino](../backplane/firmware/esp32_pdp1_backplane_v2.ino)
(handshake lines, ATTN, device table sent by the simulator). The original
firmware v1d is kept in `02_backplane/arduino_sketch/`; the simulator still
works with it.

How to flash, pin configuration and architecture:
[README_backplane_firmware.md](02_backplane/README_backplane_firmware.md)

## Cards / Devices for the Backplane

in the Folder 04_cards you can find a template to create new Devices for the Backplane and some Examplecards. (more to come)

## Usefull Links

- [GitHub - egnor/wt32-eth01: Bits and bobs related to Wireless-Tag&#39;s WT32-ETH01 board](https://github.com/egnor/wt32-eth01/tree/main)

- https://randomnerdtutorials.com/installing-the-esp32-board-in-arduino-ide-windows-instructions/

- [PiDP-1 Project](https://obsolescence.dev/pdp1.html)

- [Pidp1-googlegroup](https://groups.google.com/g/pidp-1)

**Use at your own risc!**

## License

© 2025 Matthias Barthel
