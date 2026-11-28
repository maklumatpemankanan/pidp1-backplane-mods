# ESP32 PDP-1 IOT Backplane

> This describes firmware **v1d** (`arduino_sketch/`). The current firmware
> **v2** with handshake lines, ATTN and the device table sent by the
> simulator is [../../backplane/firmware/esp32_pdp1_backplane_v2.ino](../../backplane/firmware/esp32_pdp1_backplane_v2.ino);
> flashing and pins are the same.

A dual-core ESP32-based I/O expansion backplane for the [PiDP-1](https://obsolescence.dev/pdp1.html) replica computer by Oscar Vermeulen. This firmware enables network-connected peripheral devices to communicate with the PDP-1 simulator over Ethernet.

## Overview

The IOT Backplane extends the PiDP-1 with a flexible I/O system that allows external devices to interact with the simulated PDP-1 computer. It uses the WT32-ETH01 module (ESP32 with integrated Ethernet) and multiple MCP23S17 GPIO expanders to provide:

- 64 addressable device slots (matching PDP-1's IOT instruction device addressing)
- 18-bit I/O register for bidirectional data transfer
- 12-bit AC (Accumulator) output for display or control
- 6 Program Flag inputs with hardware interrupt support
- Flow-controlled TCP communication with the PDP-1 simulator

## Features

- **Dual-Core Architecture**: Ethernet handling on Core 0, SPI/GPIO operations on Core 1
- **Ring Buffer with Flow Control**: Prevents data loss during high-speed transfers
- **Hardware Interrupts**: Program flag changes trigger immediate notifications
- **DHCP or Static IP**: Flexible network configuration
- **Status LEDs**: Visual feedback for Ethernet and PDP-1 connection status

## Requirements

### Software

- Arduino IDE with ESP32 board support
- Custom [MCP23S17]([GitHub - maklumatpemankanan/MCP23S17: Library for arduino IDE](https://github.com/maklumatpemankanan/MCP23S17)) library 

### Hardware

- WT32-ETH01 Ethernet Module
- 7× MCP23S17 I/O Expanders (addresses 0-6)
- IOT Backplane PCB (Gerber files available in repository)
- PiDP-1 with backplane modification running compatible software

## Pin Configuration

| Function            | GPIO |
| ------------------- | ---- |
| SPI CLK             | 14   |
| SPI MISO            | 2    |
| SPI MOSI            | 15   |
| MCP CS              | 4    |
| MCP INT             | 5    |
| LED (PDP Connected) | 33   |
| LED (IP Acquired)   | 32   |

## Architecture

```
┌─────────────────────────────────────────────────────────────────┐
│                        ESP32 (WT32-ETH01)                       │
├────────────────────────────┬────────────────────────────────────┤
│         Core 0             │            Core 1                  │
│    (Ethernet Task)         │          (SPI Task)                │
│                            │                                    │
│  ┌──────────────────┐      │      ┌──────────────────┐          │
│  │  TCP Client      │      │      │   MCP23S17 ×7    │          │
│  │  to PDP-1        │◄─────┼─────►│   SPI Interface  │          │
│  └──────────────────┘      │      └──────────────────┘          │
│          │                 │              │                     │
│          ▼                 │              ▼                     │
│  ┌──────────────────┐      │      ┌──────────────────┐          │
│  │   Ring Buffer    │──────┼─────►│  Packet Queue    │          │
│  │   (10 packets)   │      │      │  (FreeRTOS)      │          │
│  └──────────────────┘      │      └──────────────────┘          │
│                            │                                    │
│  Response Queue ◄──────────┼──────────────────────────          │
│  PFlags Queue   ◄──────────┼──────────────────────────          │
└────────────────────────────┴────────────────────────────────────┘
```

## MCP23S17 Allocation

| Chip | Address | Function                                   |
| ---- | ------- | ------------------------------------------ |
| MCP0 | 0       | IO Register bits 0-15                      |
| MCP1 | 1       | IO bits 16-17, AC bits 0-11                |
| MCP2 | 2       | Program Flags (input), ACK signal (output) |
| MCP3 | 3       | Device Address Decoder 0-15                |
| MCP4 | 4       | Device Address Decoder 16-31               |
| MCP5 | 5       | Device Address Decoder 32-47               |
| MCP6 | 6       | Device Address Decoder 48-63               |

## Protocol

### Packet Format (8 bytes)

Communication uses fixed 8-byte packets:

**Request Packet (PDP-1 → Backplane):**

| Byte | Bits | Description                  |
| ---- | ---- | ---------------------------- |
| 0    | 7    | Direction: 1=Output, 0=Input |
| 0    | 6    | Control bit                  |
| 0    | 5-0  | Device ID (0-63)             |
| 1    | 5-0  | IO[17:12]                    |
| 2    | 5-0  | IO[11:6]                     |
| 3    | 5-0  | IO[5:0]                      |
| 4    | 5-0  | AC[11:6]                     |
| 5    | 5-0  | AC[5:0]                      |
| 6-7  | -    | Reserved                     |

**Response Packet (Backplane → PDP-1):**

Same format, with IO register containing input device data.

**Async Program Flags Packet:**

| Byte | Description            |
| ---- | ---------------------- |
| 0    | 63 (special device ID) |
| 1    | Program Flags (6 bits) |
| 2-7  | Reserved (0)           |

### Flow Control

The backplane implements ACK-based flow control:

1. PDP-1 sends an 8-byte packet
2. Backplane buffers the packet and responds with `0xAA` (ACK)
3. If the buffer is full, no ACK is sent, causing PDP-1 to wait
4. This prevents buffer overflow during rapid I/O operations

## Configuration

Edit these values at the top of the firmware file:
Normally, DHCP can remain activated.
Change the IP of your PiDP1-Host

```cpp
// Network Mode
#define USE_DHCP true  // true = DHCP, false = static IP

// Static IP (only used when USE_DHCP = false)
IPAddress local_IP(192, 168, 1, 10);
IPAddress gateway(192, 168, 1, 1);
IPAddress subnet(255, 255, 255, 0);

// PDP-1 Host Address
const char* pdp1_host = "192.168.178.187";
const uint16_t pdp1_port = 7200;
```

## Flashing Instructions

1. Power off the backplane
2. Disconnect the FTDI module
3. Close the Flash jumper on the backplane
4. Connect the FTDI module
5. Power on the backplane via USB
6. In Arduino IDE, select board: **WT32-ETH01 Ethernet Module**
7. Upload the firmware
8. Power off, remove the flash jumper
9. Power on and verify status LEDs

## INSTALL the Firmware on the BACKPLANE

<u>first install my MCP23S17-Library to your Arduino-IDE <a href="https://github.com/maklumatpemankanan/MCP23S17">GitHub - maklumatpemankanan/MCP23S17: Library for arduino IDE</a></u>

open the ino-file (in folder 02_backplane/arduino_sketch)

**set the board to WT32-ETH01 Ethernet Module**

**set your ip-address of the pidp1-host in the code.**

power off the backplane and set the flash-jumper on the backplane-controller-board. 
connect the fdti-adapter to the backplane-controller-board. insert the usb to your computer than connect the power to the backplane and upload the code.

after this you can start your pidp1 and turn the power switch on.
power off the backplane, remove the flash-jumper and power the backplane on, if the backplane become a ip-address the ip-led is on, if the connection to the pidp1 is etablished, the pdp-led is on.

if you have the led-board insert into the backplane, you can load the **testword_12.rim*** file from the programs folder and test the backplane. connect the cs-pin to the cs-pin from device 12 on the addressdecoder pins on the controller-board.

## Status LEDs

| LED           | State | Meaning                |
| ------------- | ----- | ---------------------- |
| IP (GPIO 32)  | OFF   | No network connection  |
| IP (GPIO 32)  | ON    | IP address acquired    |
| PDP (GPIO 33) | OFF   | Not connected to PDP-1 |
| PDP (GPIO 33) | ON    | Connected to PDP-1     |

## Serial Debug Output

Connect at 115200 baud to see:

- Ethernet connection status
- IP configuration details
- Packet processing information
- Program flag interrupt notifications
- Buffer utilization warnings

## Adding Peripheral Devices

To connect a device to the backplane:

1. Choose an unused device ID (0-63)
2. Connect to the corresponding address decoder output
3. Wire IO lines (directly or active-low) and AC lines as needed
4. For input devices: present data when your CS line goes high
5. For output devices: latch data on rising edge of your CS line

## Troubleshooting

| Issue                  | Solution                                                                 |
| ---------------------- | ------------------------------------------------------------------------ |
| No IP LED              | Check Ethernet cable, verify DHCP server                                 |
| No PDP LED             | Verify `pdp1_host` IP, check firewall, confirm PDP-1 software is running |
| "Buffer full" warnings | Reduce I/O rate or increase `PACKET_BUFFER_SIZE`                         |
| MCP init errors        | Check SPI wiring, verify chip addresses                                  |
| Interrupt not working  | Verify GPIO 5 connection to MCP2 INT pin                                 |

## Add a new Device to the PiDP1-Software on your Raspberry

**ATTENTION: make a backup of any Files you change !**

```
open  /opt/pidp1-backplane-mods/src/blincolnlights/pdp1/pdp1.c
```

search the iot_pulse() fuction and insert a new case for your device:

### Output Example:

    case 012:
        if(pulse){
            //send dev-id and IO to the esp32 backplane
            pdp1_esp32_output(pdp, dev);
        }
        break;

### Input Example:

    case 013:
        if(pulse){
            //receive data from esp32
            //esp32 18 bit data -> pidp1 IO
            pdp1_esp32_input(pdp, dev);
            //ack for backplane
            pdp1_esp32_send_ack(pdp);
        }
        break;

save your file and recompile the code 

```
cd /opt/pidp1-backplane-mods/src/blincolnlights/pdp1/
make pdp1
```

then you can start the pdp1 with the new Device 

```
/opt/pidp1-backplane-mods/bin/pdp1control.sh start
```

## License

© 2025 Matthias Barthel

## Links

- [PiDP-1 Project](https://obsolescence.dev/pdp1.html)
- [Project Repository](https://github.com/maklumatpemankanan)

## Version History

| Version | Changes                                                                 |
| ------- | ----------------------------------------------------------------------- |
| v1d     | Current version with ring buffer, flow control, and async program flags |
