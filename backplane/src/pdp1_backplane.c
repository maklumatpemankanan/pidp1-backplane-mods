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
 * ESP32 IoT backplane, TCP port 7200.  Protocol: see pdp1_backplane.h.
 *
 * Everything the ESP32 sends goes through esp32_pump(), the only place
 * that reads the socket.  ACK bytes (0xAA) and 8 byte packets are told
 * apart by value: every byte inside an ESP32 packet is <= 0x3F.
 *
 * Flow control: up to ESP32_WINDOW packets may be unacknowledged; only
 * when the window is full do we wait for ACKs.
 *
 * Handshake: an IOT that wants a completion pulse (nac, e.g. iot 1012)
 * asks the ESP32 to report DONE.  The IOT returns at once and the CPU waits
 * in the usual PDP-1 way (IO halt) until the DONE/TIMEOUT packet arrives
 * and we set IOS -- the emulator itself never blocks for it.
 */

// Device direction bits
#define ESP32_DIR_INPUT  0x00	//00dd dddd
#define ESP32_DIR_OUTPUT 0x80	//10dd dddd
#define ESP32_CTRL       0x40	//01dd dddd if bit 6=1 then deviceaddress are ignored

#define ESP32_ACK_BYTE   0xAA
#define ESP32_PF_DEVICE  63

// packets the ESP32 may have unacknowledged; its ring buffer holds 10
#define ESP32_WINDOW     8
// how long to wait for a free window slot before sending anyway
#define ESP32_WINDOW_TIMEOUT_US  100000
// how long a non-waiting input IOT (iot 13) waits for its value
#define ESP32_INPUT_TIMEOUT_US   50000
// last resort if a waiting IOT never gets DONE/TIMEOUT from the ESP32
// (old firmware, lost connection); the firmware's own timeout is shorter
#define ESP32_WAIT_TIMEOUT_US    2000000

static struct {
	uint8_t frame[ESP32_PACKET_SIZE];	// packet being assembled
	int nframe;
	int unacked;			// packets sent, ACK not yet seen
	int seq;			// last request sequence number, 1..63

	// synchronous input (iot 13): the response we wait for
	int sync_dev, sync_seq, sync_valid;
	Word sync_value;

	// waiting IOT (iot 1012, iot 1013): at most one, the CPU is held
	int wait_active, wait_dev, wait_seq, wait_input;
	u64 wait_deadline;

	uint8_t status[64];		// ESP32_ST_* per device, read by iot 77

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

static int
nextseq(void)
{
	bp.seq = bp.seq % 63 + 1;	// 1..63, 0 = "no sequence number"
	return bp.seq;
}

/* the waiting IOT is over: release the CPU */
static void
wait_finish(PDP1 *pdp, int timeout)
{
	if(!bp.wait_active)
		return;
	bp.wait_active = 0;
	if(timeout) {
		bp.status[bp.wait_dev] |= ESP32_ST_TIMEOUT;
		fprintf(stderr, "ESP32: device %o did not answer, IOT released\n",
		        bp.wait_dev);
	}
	pdp->ios = 1;			// IOT completion pulse
}

static void
esp32_disconnect(PDP1 *pdp, const char *why)
{
	if(pdp->esp32_fd < 0)
		return;
	fprintf(stderr, "ESP32 disconnected: %s\n", why);
	close(pdp->esp32_fd);
	pdp->esp32_fd = -1;
	wait_finish(pdp, 1);		// don't leave the CPU hanging
	bp.nframe = 0;
	bp.unacked = 0;
	bp.sync_valid = 0;
	bp.have_pf = 0;
}

static void
esp32_frame(PDP1 *pdp, uint8_t *p)
{
	int dev = p[0] & 0x3F;
	int st = p[4] & 0x3F;
	int brk = p[5] & 0x3F;		// sequence break channel + 1, 0 = none
	int seq = p[7] & 0x3F;
	Word value;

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

	value = ((Word)(p[1] & 0x3F) << 12) |
	        ((Word)(p[2] & 0x3F) << 6) |
	         (Word)(p[3] & 0x3F);

	if(st == 0)			// firmware v1d: plain input response
		st = ESP32_ST_DATA | ESP32_ST_DONE;

	// device flags for iot 77
	bp.status[dev] |= st & (ESP32_ST_DONE|ESP32_ST_TIMEOUT|ESP32_ST_ATTN);

	// synchronous input waiting for exactly this answer?
	if((st & ESP32_ST_DATA) && dev == bp.sync_dev &&
	   (seq == 0 || seq == bp.sync_seq)) {
		bp.sync_value = value;
		bp.sync_valid = 1;
	}

	// waiting IOT finished?
	if(bp.wait_active && dev == bp.wait_dev &&
	   (st & (ESP32_ST_DONE|ESP32_ST_TIMEOUT)) &&
	   (seq == 0 || seq == bp.wait_seq)) {
		if(bp.wait_input && (st & ESP32_ST_DATA))
			IO = value & WORDMASK;
		wait_finish(pdp, 0);
		if(st & ESP32_ST_TIMEOUT)
			fprintf(stderr, "ESP32: device %o timed out\n", dev);
	}

	if(brk)
		pdp1_backplane_break(pdp, brk - 1);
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

/* start a waiting IOT; if it can't be sent, release the CPU at once */
static void
wait_start(PDP1 *pdp, int dev, int seq, int input, int sent)
{
	if(bp.wait_active)		// can't happen, the CPU waits for one
		wait_finish(pdp, 1);
	bp.wait_active = 1;
	bp.wait_dev = dev;
	bp.wait_seq = seq;
	bp.wait_input = input;
	bp.wait_deadline = now_us() + ESP32_WAIT_TIMEOUT_US;
	if(!sent)
		wait_finish(pdp, 1);
}

void
pdp1_esp32_init(PDP1 *pdp, int fd)
{
	if(pdp->esp32_fd >= 0)
		esp32_disconnect(pdp, "replaced by new connection");

	memset(&bp, 0, sizeof(bp));
	bp.last_pf = 0xFF;
	bp.sync_dev = -1;
	pdp->esp32_fd = fd;
	nodelay(fd);

	fprintf(stderr, "ESP32 connected on fd %d\n", fd);
}

void
pdp1_esp32_output(PDP1 *pdp, int device_id, int wait)
{
	uint8_t packet[ESP32_PACKET_SIZE];
	Word ac = AC & 07777;		// only AC bits 6-17 go to the backplane
	int seq, sent;

	if(device_id < 0 || device_id >= ESP32_PF_DEVICE)
		return;

	seq = nextseq();
	memset(packet, 0, sizeof(packet));
	packet[0] = (device_id & 0x3F) | ESP32_DIR_OUTPUT;
	packet[1] = (IO >> 12) & 0x3F;
	packet[2] = (IO >> 6) & 0x3F;
	packet[3] = IO & 0x3F;
	packet[4] = (ac >> 6) & 0x3F;
	packet[5] = ac & 0x3F;
	packet[6] = wait ? ESP32_REQ_DONE : 0;
	packet[7] = seq;

	bp.status[device_id] &= ~(ESP32_ST_DONE|ESP32_ST_TIMEOUT);
	sent = esp32_send(pdp, packet);
	if(wait)
		wait_start(pdp, device_id, seq, 0, sent);
}

int
pdp1_esp32_input(PDP1 *pdp, int device_id, int wait)
{
	uint8_t request[ESP32_PACKET_SIZE];
	u64 deadline;
	int seq, sent;

	if(device_id < 0 || device_id >= ESP32_PF_DEVICE)
		return 0;

	seq = nextseq();
	memset(request, 0, sizeof(request));
	request[0] = (device_id & 0x3F) | ESP32_DIR_INPUT;
	request[6] = wait ? ESP32_REQ_DONE : 0;
	request[7] = seq;

	bp.status[device_id] &= ~(ESP32_ST_DONE|ESP32_ST_TIMEOUT);

	if(wait) {
		// value arrives with DONE; the CPU waits for it in IO halt
		sent = esp32_send(pdp, request);
		wait_start(pdp, device_id, seq, 1, sent);
		return sent;
	}

	// no wait bit: old behaviour, the value must be in IO right now
	bp.sync_dev = device_id;
	bp.sync_seq = seq;
	bp.sync_valid = 0;
	if(!esp32_send(pdp, request)) {
		bp.sync_dev = -1;
		return 0;
	}

	deadline = now_us() + ESP32_INPUT_TIMEOUT_US;
	while(!bp.sync_valid) {
		u64 t = now_us();
		if(t >= deadline)
			break;
		if(esp32_pump(pdp, deadline - t) < 0)
			break;
	}
	bp.sync_dev = -1;
	if(!bp.sync_valid) {
		fprintf(stderr, "ESP32: no answer from input device %o\n", device_id);
		return 0;
	}
	bp.sync_valid = 0;
	IO = bp.sync_value & WORDMASK;
	return 1;
}

Word
pdp1_esp32_status(PDP1 *pdp, int device_id)
{
	Word io = 0;
	uint8_t *st;

	if(device_id < 0 || device_id >= 64)
		return 0;
	st = &bp.status[device_id];
	if(*st & ESP32_ST_DONE)    io |= 0400000;	// bit 0
	if(*st & ESP32_ST_TIMEOUT) io |= 0200000;	// bit 1
	if(*st & ESP32_ST_ATTN)    io |= 0100000;	// bit 2
	if(pdp->esp32_fd >= 0)     io |= 0040000;	// bit 3: backplane connected
	*st = 0;			// reading clears the flags
	return io;
}

int
pdp1_esp32_check_async(PDP1 *pdp)
{
	int r = esp32_pump(pdp, 0) > 0;

	if(bp.wait_active && now_us() >= bp.wait_deadline)
		wait_finish(pdp, 1);
	return r;
}

void
pdp1_esp32_poweroff(PDP1 *pdp)
{
	// stay connected while the machine is off, keep reading, and keep
	// the program flags at the backplane's state instead of the random
	// power-clear value, so they are right when power comes back
	esp32_pump(pdp, 0);
	bp.wait_active = 0;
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
