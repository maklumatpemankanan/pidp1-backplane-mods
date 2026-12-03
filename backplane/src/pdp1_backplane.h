#ifndef PDP1_BACKPLANE_H
#define PDP1_BACKPLANE_H

#include <stdint.h>

typedef struct PDP1 PDP1;

// ESP32 Communication Protocol, TCP port 7200 (ESP32 is the client)
//
// PDP-1 -> ESP32, always 8 byte packets:
//   Byte 0:    Device ID (bits 0-5) | bit 6 = control | bit 7 = output
//   output (bit 7 = 1):
//     Byte 1-3:  IO value (18 bits, 6 bits per byte)
//     Byte 4-5:  AC value (12 bits, only bits 6-17 of the 18-bit AC)
//   input request (bits 6,7 = 0):
//     Byte 1-5:  zero
//   output and input request:
//     Byte 6:    request flags, bit 0 = ESP32_REQ_DONE: report DONE/TIMEOUT
//     Byte 7:    sequence number 1-63, echoed in the answer
//   control (bit 6 = 1, device bits ignored):
//     Byte 1:    control bits, bit 0 = ACK pulse on the backplane
//
// ESP32 -> PDP-1, a byte stream of:
//   0xAA              ACK, one for every packet the ESP32 has taken
//   8 byte packets:   Byte 0 = device ID (bits 6,7 zero)
//     device 63:      program flags, byte 1 = 6 flag bits
//     device 0-62:    Byte 1-3 = IO value (with ESP32_ST_DATA)
//                     Byte 4   = status, ESP32_ST_* (0 = v1d input response)
//                     Byte 5   = sequence break channel + 1 (0 = no break)
//                     Byte 7   = sequence number of the request (0 = none)
//   All packet bytes must be <= 0x3F, so 0xAA is never part of a packet.

#define ESP32_PACKET_SIZE 8

// request flags, PDP-1 -> ESP32 byte 6
#define ESP32_REQ_DONE    0x01	// IOT waits: always answer with DONE/TIMEOUT

// status, ESP32 -> PDP-1 byte 4
#define ESP32_ST_DONE     0x01	// device finished (READY handshake complete)
#define ESP32_ST_TIMEOUT  0x02	// device did not answer within its timeout
#define ESP32_ST_ATTN     0x04	// device asks for attention (ATTN line)
#define ESP32_ST_DATA     0x08	// bytes 1-3 hold an input value

// config packets, PDP-1 -> ESP32: byte 0 = 0xC0 | device, byte 1 = command
// (bit 0 of the command is always 0: firmware v1d ignores these packets)
//   CLEAR   forget the whole device table
//   READY   byte 2 = source (1 MCP, 2 GPIO), 3 = MCP chip, 4 = pin, 5 = 1 active high
//   ATTN    same layout
//   PARAM   byte 2-3 = timeout ms (low, high), byte 4 = sbs channel or 0xFF,
//           byte 5 = flags, ESP32_PARAM_BUSY: wait for BUSY off, then strobe
//   ACK     own ACK line of the device, same layout as READY
//   TIMING  byte 2-3 = setup us (data before CS), 4-5 = strobe us (CS minimum),
//           6-7 = ACK pulse us (0 = 20 us)
//   COMMIT  table complete
#define ESP32_CFG_CLEAR   0x08
#define ESP32_CFG_READY   0x02
#define ESP32_CFG_ATTN    0x04
#define ESP32_CFG_PARAM   0x06
#define ESP32_CFG_COMMIT  0x0A
#define ESP32_PARAM_BUSY  0x01	// PARAM byte 5: READY is a BUSY line (printer style)
#define ESP32_CFG_ACK     0x0C	// own ACK line, same layout as READY
#define ESP32_CFG_TIMING  0x0E	// byte 2-3 setup us, 4-5 strobe us, 6-7 ACK us

// control bits, PDP-1 -> ESP32 control packet byte 1
#define ESP32_CTRL_ACK    0x01	// ACK pulse on the backplane
#define ESP32_CTRL_DEVACK 0x02	// ACK pulse for device in byte 2: its own
				// ACK line, else the bus line (firmware v2)
#define ESP32_CTRL_ACKON  0x04	// ACK of device in byte 2 on (level), v2
#define ESP32_CTRL_ACKOFF 0x08	// ACK of device in byte 2 off (level), v2

// Initialize ESP32 connection (called when ESP32 connects to port 7200)
void pdp1_esp32_init(PDP1 *pdp, int fd);

// Send IO and AC to backplane output device.  wait != 0: the IOT wants a
// completion pulse; IOS is set when the device reports DONE.
void pdp1_esp32_output(PDP1 *pdp, int device_id, int wait);

// Read 18 bit value from backplane input device into IO.
// wait == 0: synchronous, returns 1 if data received
// wait != 0: value and IOS arrive when the device reports DONE
int pdp1_esp32_input(PDP1 *pdp, int device_id, int wait);

// iot 77: status of a device (DONE, TIMEOUT, ATTN, connected), clears it
uint32_t pdp1_esp32_status(PDP1 *pdp, int device_id);

// Process data from the ESP32 (ACKs, flags, DONE), never blocks
int pdp1_esp32_check_async(PDP1 *pdp);

// Called every pass while POWER is off: stay connected, keep the
// program flags at the backplane's state
void pdp1_esp32_poweroff(PDP1 *pdp);

// send ack signal to backplane - eg. for tyi
int pdp1_esp32_send_ack(PDP1 *pdp);

// send control signals to backplane
int pdp1_esp32_send_control(PDP1 *pdp, uint8_t control_bits);

// Close the ESP32 connection
void pdp1_esp32_cleanup(PDP1 *pdp);

// read backplane/devices/*.ini (called at start, reloaded on change)
void pdp1_backplane_load(void);

// iot_pulse() hook for IOTs the simulator doesn't know; 1 = handled
int pdp1_backplane_iot(PDP1 *pdp, int pulse, int dev, int nac);

// tyo accepted character c: mirror it to the backplane devices
void pdp1_backplane_tyo(PDP1 *pdp, int c);

// ppa/ppb: mirror the punched line to the backplane devices
void pdp1_backplane_punch(PDP1 *pdp, int line);

// in typtelnet.c: a key from a backplane keyboard ('a' ASCII, 'f' FIO-DEC)
void typtelnet_inject(int kind, int c);

// in pdp1.c: request a sequence break on a channel
void pdp1_backplane_break(PDP1 *pdp, int chan);

// in pdp1.c: switch to the 16 channel sequence break system (as "sbs 16"),
// returns 1 if it was a 1 channel system before
int pdp1_backplane_sbs16(PDP1 *pdp);

// SBS16 interface, TCP port 7201: a REQ packet requests a break on its
// channel (firmware esp32_pdp1_sbs16_v1). Called when it connects.
void pdp1_sbs16_init(PDP1 *pdp, int fd);

#endif // PDP1_BACKPLANE_H
