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
//     Byte 6-7:  Reserved
//   input request (bits 6,7 = 0): bytes 1-7 zero
//   control (bit 6 = 1, device bits ignored):
//     Byte 1:    control bits, bit 0 = ACK pulse on the backplane
//
// ESP32 -> PDP-1, a byte stream of:
//   0xAA              ACK, one for every packet the ESP32 has taken
//   8 byte packets:   Byte 0 = device ID (bits 6,7 zero)
//                     device 0-62: input response, bytes 1-3 = IO value
//                     device 63:   program flags, byte 1 = 6 flag bits
//   All packet bytes must be <= 0x3F, so 0xAA is never part of a packet.

#define ESP32_PACKET_SIZE 8

// Initialize ESP32 connection (called when ESP32 connects to port 7200)
void pdp1_esp32_init(PDP1 *pdp, int fd);

// Send IO and AC to backplane output device
void pdp1_esp32_output(PDP1 *pdp, int device_id);

// Read 18 bit value from backplane input device into IO
// (returns 1 if data received, 0 otherwise)
int pdp1_esp32_input(PDP1 *pdp, int device_id);

// Process data from the ESP32 (ACKs, program flags), never blocks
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

#endif // PDP1_BACKPLANE_H
