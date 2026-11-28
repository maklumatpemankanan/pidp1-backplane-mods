#include "common.h"
#include "pdp1.h"
#include "pdp1_backplane.h"
#include <unistd.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/select.h>
#include <sys/time.h>

/*
 * ESP32 IoT backplane, TCP port 7200.
 *
 * PDP-1 -> ESP32: 8 byte packets (see pdp1_backplane.h).
 * ESP32 -> PDP-1: a byte stream of
 *   - 0xAA            ACK, one for EVERY packet the ESP32 took off the wire
 *                     (output, input request and control packets alike)
 *   - 8 byte packets  input responses (device 0-62) and async program
 *                     flags (device 63)
 *
 * Every byte the ESP32 sends inside a packet is <= 0x3F, so 0xAA can never
 * be part of a packet and the stream can always be split correctly, no
 * matter when ACKs and packets arrive.  Everything the ESP32 sends goes
 * through esp32_pump(), which is the only place that reads the socket.
 *
 * Flow control: the ESP32 only ACKs a packet when it has room in its ring
 * buffer.  Instead of waiting for the ACK after every packet (which stalled
 * the emulator on every IOT), up to ESP32_WINDOW packets may be in flight;
 * only when the window is full do we wait for ACKs.
 */

// Device direction bits
#define ESP32_DIR_INPUT  0x00	//00dd dddd
#define ESP32_DIR_OUTPUT 0x80	//10dd dddd
#define ESP32_CTRL       0x40	//01dd dddd if bit 6=1 then deviceaddress are ignored

#define ESP32_ACK_BYTE   0xAA
#define ESP32_PF_DEVICE  63

// Control-Bits for packet[1]
#define ESP32_CTRL_ACK   0x01	// Bit 0 = ACK Signal

// packets the ESP32 may have unacknowledged; its ring buffer holds 10
#define ESP32_WINDOW     8
// how long to wait for a free window slot before sending anyway
#define ESP32_WINDOW_TIMEOUT_US  100000
// how long iot 13 waits for the input value
#define ESP32_INPUT_TIMEOUT_US   50000

static struct {
	uint8_t frame[ESP32_PACKET_SIZE];	// packet being assembled
	int nframe;
	int unacked;			// packets sent, ACK not yet seen
	int resp_valid;			// an input response is waiting
	int resp_dev;
	Word resp_value;
	Word last_pf;			// last flags reported on stderr
	int have_pf;			// backplane has reported its flags
	Word pf;			// ... and these are they
} bp;

static u64
now_us(void)
{
	struct timeval tv;
	gettimeofday(&tv, NULL);
	return (u64)tv.tv_sec*1000000 + tv.tv_usec;
}

static void
esp32_disconnect(PDP1 *pdp, const char *why)
{
	if(pdp->esp32_fd < 0)
		return;
	fprintf(stderr, "ESP32 disconnected: %s\n", why);
	close(pdp->esp32_fd);
	pdp->esp32_fd = -1;
	memset(&bp, 0, sizeof(bp));
}

static void
esp32_frame(PDP1 *pdp, uint8_t *p)
{
	int dev = p[0] & 0x3F;

	if(dev == ESP32_PF_DEVICE) {
		// async program flags from the backplane
		Word pf = p[1] & 0x3F;
		pdp->pf = pf;
		bp.pf = pf;
		bp.have_pf = 1;
		if(pf != bp.last_pf) {
			bp.last_pf = pf;
			fprintf(stderr, "ESP32: PF=%02o\n", pf);
		}
		return;
	}
	// input response; a late one from a timed out request just gets
	// overwritten by the next one
	bp.resp_dev = dev;
	bp.resp_value = ((Word)(p[1] & 0x3F) << 12) |
	                ((Word)(p[2] & 0x3F) << 6) |
	                 (Word)(p[3] & 0x3F);
	bp.resp_valid = 1;
}

/* Read whatever the ESP32 sent, waiting at most timeout_us for the first
 * byte (0 = don't wait).  Returns -1 if the connection is gone. */
static int
esp32_pump(PDP1 *pdp, long timeout_us)
{
	uint8_t buf[256];
	fd_set rfds;
	struct timeval tv;
	int i, n;

	if(pdp->esp32_fd < 0)
		return -1;

	FD_ZERO(&rfds);
	FD_SET(pdp->esp32_fd, &rfds);
	tv.tv_sec = timeout_us / 1000000;
	tv.tv_usec = timeout_us % 1000000;
	if(select(pdp->esp32_fd + 1, &rfds, NULL, NULL, &tv) <= 0)
		return 0;

	n = read(pdp->esp32_fd, buf, sizeof(buf));
	if(n == 0) {
		esp32_disconnect(pdp, "connection closed");
		return -1;
	}
	if(n < 0) {
		if(errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
			return 0;
		esp32_disconnect(pdp, strerror(errno));
		return -1;
	}

	for(i = 0; i < n; i++) {
		uint8_t c = buf[i];
		if(c == ESP32_ACK_BYTE) {
			if(bp.unacked > 0)
				bp.unacked--;
			continue;
		}
		if(bp.nframe == 0 && (c & 0xC0)) {
			// not a valid packet start: resynchronize
			fprintf(stderr, "ESP32: dropped stray byte 0x%02X\n", c);
			continue;
		}
		bp.frame[bp.nframe++] = c;
		if(bp.nframe == ESP32_PACKET_SIZE) {
			esp32_frame(pdp, bp.frame);
			bp.nframe = 0;
		}
	}
	return 1;
}

static int
esp32_send(PDP1 *pdp, uint8_t *packet)
{
	int n;

	if(pdp->esp32_fd < 0)
		return 0;

	// wait for room in the ESP32 buffer only when the window is full
	if(bp.unacked >= ESP32_WINDOW) {
		u64 deadline = now_us() + ESP32_WINDOW_TIMEOUT_US;
		while(bp.unacked >= ESP32_WINDOW) {
			u64 t = now_us();
			if(t >= deadline) {
				fprintf(stderr, "ESP32: no ACK, buffer full? sending anyway\n");
				bp.unacked = ESP32_WINDOW - 1;
				break;
			}
			if(esp32_pump(pdp, deadline - t) < 0)
				return 0;
		}
	}

	n = write(pdp->esp32_fd, packet, ESP32_PACKET_SIZE);
	if(n != ESP32_PACKET_SIZE) {
		esp32_disconnect(pdp, n < 0 ? strerror(errno) : "short write");
		return 0;
	}
	bp.unacked++;
	return 1;
}

void
pdp1_esp32_init(PDP1 *pdp, int fd)
{
	if(pdp->esp32_fd >= 0)
		esp32_disconnect(pdp, "replaced by new connection");

	memset(&bp, 0, sizeof(bp));
	bp.last_pf = 0xFF;
	pdp->esp32_fd = fd;
	nodelay(fd);

	fprintf(stderr, "ESP32 connected on fd %d\n", fd);
}

void
pdp1_esp32_output(PDP1 *pdp, int device_id)
{
	uint8_t packet[ESP32_PACKET_SIZE];
	Word ac = AC & 07777;		// only AC bits 6-17 go to the backplane

	if(device_id < 0 || device_id >= 64)
		return;

	memset(packet, 0, sizeof(packet));
	packet[0] = (device_id & 0x3F) | ESP32_DIR_OUTPUT;
	packet[1] = (IO >> 12) & 0x3F;
	packet[2] = (IO >> 6) & 0x3F;
	packet[3] = IO & 0x3F;
	packet[4] = (ac >> 6) & 0x3F;
	packet[5] = ac & 0x3F;
	esp32_send(pdp, packet);
}

int
pdp1_esp32_input(PDP1 *pdp, int device_id)
{
	uint8_t request[ESP32_PACKET_SIZE];
	u64 deadline;

	if(device_id < 0 || device_id >= 64)
		return 0;

	memset(request, 0, sizeof(request));
	request[0] = (device_id & 0x3F) | ESP32_DIR_INPUT;

	bp.resp_valid = 0;	// forget stale responses
	if(!esp32_send(pdp, request))
		return 0;

	deadline = now_us() + ESP32_INPUT_TIMEOUT_US;
	for(;;) {
		if(bp.resp_valid) {
			bp.resp_valid = 0;
			if(bp.resp_dev == device_id) {
				IO = bp.resp_value & WORDMASK;
				return 1;
			}
			fprintf(stderr, "ESP32 device ID mismatch: expected %d, got %d\n",
			        device_id, bp.resp_dev);
		}
		u64 t = now_us();
		if(t >= deadline)
			break;
		if(esp32_pump(pdp, deadline - t) < 0)
			return 0;
	}
	fprintf(stderr, "ESP32: no answer from input device %o\n", device_id);
	return 0;
}

int
pdp1_esp32_check_async(PDP1 *pdp)
{
	return esp32_pump(pdp, 0) > 0;
}

void
pdp1_esp32_poweroff(PDP1 *pdp)
{
	// stay connected while the machine is off, keep reading, and keep
	// the program flags at the backplane's state instead of the random
	// power-clear value, so they are right when power comes back
	esp32_pump(pdp, 0);
	if(pdp->esp32_fd >= 0 && bp.have_pf)
		pdp->pf = bp.pf;
}

int
pdp1_esp32_send_control(PDP1 *pdp, uint8_t control_bits)
{
	uint8_t packet[ESP32_PACKET_SIZE];

	memset(packet, 0, sizeof(packet));
	packet[0] = ESP32_CTRL;		// device bits ignored
	packet[1] = control_bits;
	return esp32_send(pdp, packet);
}

int
pdp1_esp32_send_ack(PDP1 *pdp)
{
	return pdp1_esp32_send_control(pdp, ESP32_CTRL_ACK);
}

void
pdp1_esp32_cleanup(PDP1 *pdp)
{
	esp32_disconnect(pdp, "shutdown");
}
