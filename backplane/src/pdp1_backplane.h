#ifndef PDP1_BACKPLANE_H
#define PDP1_BACKPLANE_H

typedef struct PDP1 PDP1;

// ESP32 Communication Protocol
// Packet format for output devices (PDP-1 -> ESP32):
//   Byte 0:    Device ID (6 bits) | Direction bit (1=output, 0=input) | Reserved
//   Byte 1-3:  IO value (18 bits, 3 bytes)
//   Byte 4-5:  AC value (12 bits, 2 bytes) - only bits 0-11 from 18-bit AC
//   Byte 6-7:  Reserved for future use
//
// Packet format for input devices (ESP32 -> PDP-1):
//   Byte 0:    Device ID (6 bits) | Direction bit (0=input) | Reserved  
//   Byte 1-3:  IO value (18 bits, 3 bytes)
//   Byte 4-7:  Reserved
//




#define ESP32_PACKET_SIZE 8
extern int esp32_ack;

// Initialize ESP32 connection (called when ESP32 connects to server)
void pdp1_esp32_init(PDP1 *pdp, int fd);

// Send data to ESP32 for output device
void pdp1_esp32_output(PDP1 *pdp, int device_id);

// Request data from ESP32 for input device (returns 1 if data received, 0 otherwise)
int pdp1_esp32_input(PDP1 *pdp, int device_id);

// Check for asynchronous data from ESP32 (non-blocking)
int pdp1_esp32_check_async(PDP1 *pdp);

// send ack signal to backplane - eg. for tyi
int pdp1_esp32_send_ack(PDP1 *pdp);

//send controlsignals to backplane
int pdp1_esp32_send_control(PDP1 *pdp, uint8_t control_bits);

// Cleanup (called on shutdown)
void pdp1_esp32_cleanup(PDP1 *pdp);

#endif // PDP1_ESP32_H
