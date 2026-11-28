#include "common.h"
#include "pdp1.h"
#include "pdp1_backplane.h"
#include <unistd.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/select.h>


// Device direction bits
#define ESP32_DIR_INPUT  0x00	//00dd dddd
#define ESP32_DIR_OUTPUT 0x80	//10dd dddd
#define ESP32_CTRL		 0x40	//0cdd dddd if bit 6=1 then deviceaddress are ignored

// Control-Bits for packet[1]
#define ESP32_CTRL_ACK       0x01  // Bit 0 = ACK Signal



void
pdp1_esp32_init(PDP1 *pdp, int fd)
{
    if(pdp->esp32_fd >= 0) {
        // Already connected, close old connection
        close(pdp->esp32_fd);
    }
    
    pdp->esp32_fd = fd;
    nodelay(fd);  // Non-blocking
    
    printf("ESP32 connected on fd %d\n", fd);
}

void
pdp1_esp32_output(PDP1 *pdp, int device_id)
{
    if(pdp->esp32_fd < 0)
        return;  // Not connected
    
    if(device_id < 0 || device_id >= 64)
        return;  // Invalid device ID (6 bits = 0-63)
    
    uint8_t packet[ESP32_PACKET_SIZE];
    memset(packet, 0, ESP32_PACKET_SIZE);
    
    // Byte 0: Device ID (6 bits) | Direction (1 bit) | Reserved (1 bit)
    packet[0] = (device_id & 0x3F) | ESP32_DIR_OUTPUT;
    
    // Bytes 1-3: IO value (18 bits)
    // IO is 18 bits, store as 3 bytes (6 bits each in octal thinking)
    packet[1] = (IO >> 12) & 0x3F;  // Bits 12-17
    packet[2] = (IO >> 6) & 0x3F;   // Bits 6-11
    packet[3] = IO & 0x3F;          // Bits 0-5
    
    // Bytes 4-5: AC value (12 bits only, masked from 18-bit AC)
    Word ac_masked = AC & 07777;  // Mask to 12 bits (octal 07777 = 0xFFF)
    packet[4] = (ac_masked >> 6) & 0x3F;  // Bits 6-11
    packet[5] = ac_masked & 0x3F;         // Bits 0-5
    
    // Bytes 6-7: Reserved for future use
    packet[6] = 0;
    packet[7] = 0;
    
    // Send packet
    int n = write(pdp->esp32_fd, packet, ESP32_PACKET_SIZE);
    if(n < ESP32_PACKET_SIZE) {
        // Write failed, close connection
        fprintf(stderr, "ESP32 write failed: %s\n", strerror(errno));
        close(pdp->esp32_fd);
        pdp->esp32_fd = -1;
        return;
    }
    
    // *** Wait for ACK ***
    uint8_t ack;
    fd_set readfds;
    struct timeval tv;
    
    FD_ZERO(&readfds);
    FD_SET(pdp->esp32_fd, &readfds);
    tv.tv_sec = 0;
    tv.tv_usec = 100000;  // 100ms timeout (generous for full buffer)
    
    int ret = select(pdp->esp32_fd + 1, &readfds, NULL, NULL, &tv);
    if(ret <= 0) {
        // Timeout - buffer might be full
        fprintf(stderr, "ESP32 ACK timeout - buffer might be full\n");
        return;
    }
    
    n = read(pdp->esp32_fd, &ack, 1);
    if(n != 1) {
        if(n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
            fprintf(stderr, "ESP32 ACK read failed: %s\n", strerror(errno));
            close(pdp->esp32_fd);
            pdp->esp32_fd = -1;
        }
        return;
    }
    
    if(ack != 0xAA) {
        fprintf(stderr, "ESP32 invalid ACK: 0x%02X\n", ack);
    }
}

int
pdp1_esp32_input(PDP1 *pdp, int device_id)
{
    if(pdp->esp32_fd < 0)
        return 0;  // Not connected
    
    if(device_id < 0 || device_id >= 64)
        return 0;  // Invalid device ID
    
    // Send request packet
    uint8_t request[ESP32_PACKET_SIZE];
    memset(request, 0, ESP32_PACKET_SIZE);
    
    // Byte 0: Device ID | Direction (0 = input request)
    request[0] = (device_id & 0x3F) | ESP32_DIR_INPUT;
    
    int n = write(pdp->esp32_fd, request, ESP32_PACKET_SIZE);
    if(n < ESP32_PACKET_SIZE) {
        fprintf(stderr, "ESP32 write request failed: %s\n", strerror(errno));
        close(pdp->esp32_fd);
        pdp->esp32_fd = -1;
        return 0;
    }
    
    // Read response packet
    uint8_t response[ESP32_PACKET_SIZE];
    
    // Try to read with a short timeout
    // Since socket is non-blocking, we need to poll for data
    fd_set readfds;
    struct timeval tv;
    FD_ZERO(&readfds);
    FD_SET(pdp->esp32_fd, &readfds);
    tv.tv_sec = 0;
    tv.tv_usec = 10000;  // 10ms timeout
    
    int ret = select(pdp->esp32_fd + 1, &readfds, NULL, NULL, &tv);
    if(ret <= 0) {
        // Timeout or error
        return 0;
    }
    
    n = read(pdp->esp32_fd, response, ESP32_PACKET_SIZE);
    if(n < ESP32_PACKET_SIZE) {
        if(n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
            fprintf(stderr, "ESP32 read failed: %s\n", strerror(errno));
            close(pdp->esp32_fd);
            pdp->esp32_fd = -1;
        }
        return 0;
    }
    
    // Verify device ID matches
    if((response[0] & 0x3F) != device_id) {
        fprintf(stderr, "ESP32 device ID mismatch: expected %d, got %d\n", 
                device_id, response[0] & 0x3F);
        return 0;
    }
    
    // Extract IO value (18 bits from bytes 1-3)
    Word io_value = 0;
    io_value |= ((Word)response[1] & 0x3F) << 12;  // Bits 12-17
    io_value |= ((Word)response[2] & 0x3F) << 6;   // Bits 6-11
    io_value |= ((Word)response[3] & 0x3F);        // Bits 0-5
    
    // Write to IO register
    IO = io_value & WORDMASK;  // Ensure it's 18 bits
    
    return 1;  // Success
}

//pdp1_esp32_poll_backplane(PDP1 *pdp, int device_id, int ack)


int
pdp1_esp32_poll_backplane(PDP1 *pdp, int device_id)
{
	//int ack as global variable
	
    if(pdp->esp32_fd < 0)
        return 0;  // Not connected
    
    if(device_id != 63)		//pseudo device for handling in backplane-processor 
        return 0;  // Invalid device ID
    
    // Send request packet
    uint8_t request[ESP32_PACKET_SIZE];
    memset(request, 0, ESP32_PACKET_SIZE);
    uint8_t controlio = 0;
    
    // Byte 0: Device ID | Direction (0 = input request)
    request[0] = (device_id & 0x3F) | ESP32_DIR_INPUT;
    if(esp32_ack == 1){
		controlio |= (1 << 0);	//Bit0 = ACK Singal for Backplane
		esp32_ack = 0;
	}
	request[1] = controlio;		
			
    int n = write(pdp->esp32_fd, request, ESP32_PACKET_SIZE);
    if(n < ESP32_PACKET_SIZE) {
        fprintf(stderr, "ESP32 write request failed: %s\n", strerror(errno));
        close(pdp->esp32_fd);
        pdp->esp32_fd = -1;
        return 0;
    }
    
    // Read response packet
    uint8_t response[ESP32_PACKET_SIZE];
    
    // Try to read with a short timeout
    // Since socket is non-blocking, we need to poll for data
    fd_set readfds;
    struct timeval tv;
    FD_ZERO(&readfds);
    FD_SET(pdp->esp32_fd, &readfds);
    tv.tv_sec = 0;
    tv.tv_usec = 10000;  // 10ms timeout
    
    int ret = select(pdp->esp32_fd + 1, &readfds, NULL, NULL, &tv);
    if(ret <= 0) {
        // Timeout or error
        return 0;
    }
    
    n = read(pdp->esp32_fd, response, ESP32_PACKET_SIZE);
    if(n < ESP32_PACKET_SIZE) {
        if(n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
            fprintf(stderr, "ESP32 read failed: %s\n", strerror(errno));
            close(pdp->esp32_fd);
            pdp->esp32_fd = -1;
        }
        return 0;
    }
    
    // Verify device ID matches
    if((response[0] & 0x3F) != device_id) {
        fprintf(stderr, "ESP32 device ID mismatch: expected %d, got %d\n", 
                device_id, response[0] & 0x3F);
        return 0;
    }
    
    Word pf_value = 0;
    //program flags in response[1]
    pf_value |= ((Word)response[1] & 0x3F);  // only 6 bits of data
    
    /*
    FILE *log = fopen("/opt/pidp1-backplane-mods/pdp1_poll.log", "a");
	if(log) {
    fprintf(log, "response[0]=0x%02X device=%d\n", response[0], response[0] & 0x3F);
    fprintf(log, "response[1]=0x%02X\n", response[1]);
    fprintf(log, "pf_value=0x%02X (%d)\n", pf_value, pf_value);
    fprintf(log, "Before: pdp->pf=0x%04X\n", pdp->pf);
    
    // Write to programflags
    pdp->pf = pf_value;
    
    fprintf(log, "After: pdp->pf=0x%04X\n\n", pdp->pf);
    fflush(log);
    fclose(log);
	}
    */
    // Write to programflags
    pdp->pf = pf_value;  
   
    return 1;  // Success
}

/* //ohne logging
int
pdp1_esp32_check_async(PDP1 *pdp)
{
    if(pdp->esp32_fd < 0)
        return 0;
    
    // Non-blocking check if data available
    fd_set readfds;
    struct timeval tv;
    FD_ZERO(&readfds);
    FD_SET(pdp->esp32_fd, &readfds);
    tv.tv_sec = 0;
    tv.tv_usec = 0;  // Immediate return, no blocking
    
    int ret = select(pdp->esp32_fd + 1, &readfds, NULL, NULL, &tv);
    if(ret <= 0)
        return 0;  // No data available
    
    // Data available, read packet
    uint8_t packet[ESP32_PACKET_SIZE];
    int n = read(pdp->esp32_fd, packet, ESP32_PACKET_SIZE);
    if(n < ESP32_PACKET_SIZE) {
        if(n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
            fprintf(stderr, "ESP32 async read failed: %s\n", strerror(errno));
            close(pdp->esp32_fd);
            pdp->esp32_fd = -1;
        }
        return 0;
    }
    
    // Check packet type
    int device_id = packet[0] & 0x3F;
    
    if(device_id == 63) {  // Programmflags update
        Word pf_value = packet[1] & 0x3F;
        
        // Only update if actually changed
        if(pdp->pf != pf_value) {
            pdp->pf = pf_value;
            
            // Optional: Log the async update
            FILE *log = fopen("/opt/pidp1-backplane-mods/pdp1_async.log", "a");
            if(log) {
                time_t now = time(NULL);
                fprintf(log, "%sASYNC PF UPDATE: 0x%02X\n", ctime(&now), pf_value);
                fflush(log);
                fclose(log);
            }
        }
        
        return 1;  // Data processed
    }
    
    // Could handle other async device updates here in the future
    fprintf(stderr, "ESP32 async: unknown device %d\n", device_id);
    return 0;
}*/

//mit logging

int
pdp1_esp32_check_async(PDP1 *pdp)
{
    if(pdp->esp32_fd < 0)
        return 0;
    
    fd_set readfds;
    struct timeval tv;
    FD_ZERO(&readfds);
    FD_SET(pdp->esp32_fd, &readfds);
    tv.tv_sec = 0;
    tv.tv_usec = 0;
    
    int ret = select(pdp->esp32_fd + 1, &readfds, NULL, NULL, &tv);
    if(ret <= 0)
        return 0;
    
    uint8_t packet[ESP32_PACKET_SIZE];
    int n = read(pdp->esp32_fd, packet, ESP32_PACKET_SIZE);
    
    if(n < ESP32_PACKET_SIZE) {
        if(n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
            fprintf(stderr, "ESP32 async read failed: %s\n", strerror(errno));
            close(pdp->esp32_fd);
            pdp->esp32_fd = -1;
        }
        return 0;
    }
    
    int device_id = packet[0] & 0x3F;
    
    if(device_id == 63) {
        Word pf_value = packet[1] & 0x3F;
        pdp->pf = pf_value;
        
        // Debug auf stderr
        static Word last_pf = 0xFF;
        if(pf_value != last_pf) {
            last_pf = pf_value;
            fprintf(stderr, "ASYNC: PF=0x%02X\n", pf_value);
        }
        
        return 1;
    }
    
    return 0;
}

/*
int
pdp1_esp32_send_ack(PDP1 *pdp)
{
    if(pdp->esp32_fd < 0)
        return 0;  // Nicht verbunden
    
    if(esp32_ack == 0)
        return 0;  // Kein ACK zu senden
    
    // ACK-Paket erstellen
    uint8_t request[ESP32_PACKET_SIZE];
    memset(request, 0, ESP32_PACKET_SIZE);
    
    request[0] = 63 | ESP32_DIR_INPUT;  // Device 63 (Backplane Control)
    request[1] = 0x01;  // Bit 0 = ACK Signal
    
    // Paket senden
    int n = write(pdp->esp32_fd, request, ESP32_PACKET_SIZE);
    if(n < ESP32_PACKET_SIZE) {
        if(n < 0) {
            fprintf(stderr, "ESP32 ACK send failed: %s\n", strerror(errno));
            close(pdp->esp32_fd);
            pdp->esp32_fd = -1;
        }
        return 0;
    }
    
    // ACK wurde gesendet, Flag zurücksetzen
    esp32_ack = 0;
    
    return 1;  // Erfolg
}*/

int
pdp1_esp32_send_control(PDP1 *pdp, uint8_t control_bits)
{
    if(pdp->esp32_fd < 0)
        return 0;
    
    uint8_t packet[ESP32_PACKET_SIZE];
    memset(packet, 0, ESP32_PACKET_SIZE);
    
    packet[0] = ESP32_CTRL;      // Control-Flag gesetzt, Device-Bits ignoriert
    packet[1] = control_bits;    // Control-Kommandos
    
    int n = write(pdp->esp32_fd, packet, ESP32_PACKET_SIZE);
    if(n < ESP32_PACKET_SIZE) {
        if(n < 0) {
            fprintf(stderr, "ESP32 control send failed: %s\n", strerror(errno));
            close(pdp->esp32_fd);
            pdp->esp32_fd = -1;
        }
        return 0;
    }
    
    return 1;
}

// Convenience-Wrapper für ACK
int
pdp1_esp32_send_ack(PDP1 *pdp)
{
    return pdp1_esp32_send_control(pdp, ESP32_CTRL_ACK);
}

void
pdp1_esp32_cleanup(PDP1 *pdp)
{
    if(pdp->esp32_fd >= 0) {
        printf("Closing ESP32 connection\n");
        close(pdp->esp32_fd);
        pdp->esp32_fd = -1;
    }
}
