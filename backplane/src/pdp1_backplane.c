#include "common.h"
#include "pdp1.h"
#include "pdp1_backplane.h"
#include <unistd.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <dirent.h>
#include <ctype.h>
#include <stdlib.h>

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

static void config_send(PDP1 *pdp);
static void config_check(PDP1 *pdp);
static int feed_frame(PDP1 *pdp, int dev, int st, Word value, int seq);
static Word pf_attn(Word pf);
static Word pf_attn_mask(void);
static void device_ack(PDP1 *pdp, int dev);
static void feed_service(PDP1 *pdp);
static void sbs16_pump(PDP1 *pdp, int on);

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
		// flags used as an ATTN line (attn = pfN) only start the read of
		// their device; the PDP-1 sees such a flag when the simulator sets
		// it, i.e. when the key really is there (like the typewriter)
		Word mask = pf_attn(pf);
		pdp->pf = (pdp->pf & mask) | (pf & ~mask);
		bp.pf = pf & ~mask;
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

	// keyboard & co: ATTN -> read the device, its answer -> typewriter
	if(feed_frame(pdp, dev, st, value, seq))
		return;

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
	config_send(pdp);		// device table from the INI files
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

	sbs16_pump(pdp, 1);	// SBS16 interface, port 7201
	config_check(pdp);
	feed_service(pdp);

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
	sbs16_pump(pdp, 0);	// stay connected, requests are dropped
	config_check(pdp);
	bp.wait_active = 0;
	if(pdp->esp32_fd >= 0 && bp.have_pf)
		pdp->pf = (pdp->pf & pf_attn_mask()) | bp.pf;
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

/*
 * ===========================================================================
 * Device configuration from INI files, see backplane/README.md
 *
 * Every *.ini in <installation>/backplane/devices (env PDP1_BACKPLANE_DIR
 * overrides) is read at
 * start and again whenever a file changes (checked once a second).  Each
 * [device NN] section makes IOT NN a backplane device.  The READY/ATTN
 * lines, timeout and break channel are sent to the ESP32 (firmware v2),
 * so neither the simulator nor the firmware has to be rebuilt.
 * ===========================================================================
 */

/* <installation>/backplane/devices; the simulator is
 * <installation>/src/blincolnlights/pdp1/pdp1, so go up four levels */
static const char*
default_dir(void)
{
	static char dir[1100];
	char exe[1024];
	ssize_t n;
	int i;

	if(dir[0])
		return dir;
	n = readlink("/proc/self/exe", exe, sizeof(exe)-1);
	if(n > 0) {
		exe[n] = '\0';
		for(i = 0; i < 4; i++) {
			char *p = strrchr(exe, '/');
			if(p == NULL) break;
			*p = '\0';
		}
		if(i == 4 && exe[0]) {
			snprintf(dir, sizeof(dir), "%s/backplane/devices", exe);
			return dir;
		}
	}
	snprintf(dir, sizeof(dir), "/opt/pidp1-backplane-mods/backplane/devices");
	return dir;
}

enum { DEV_OUTPUT = 1, DEV_INPUT };
enum { PIN_NONE = 0, PIN_MCP, PIN_GPIO, PIN_PF };	// PIN_PF: program flag line

typedef struct {
	int src, chip, pin, high;
} PinCfg;

typedef struct {
	int used;
	char name[40];
	int type;
	int handshake;
	int ack;
	PinCfg ready, attn;
	PinCfg ackpin;		// own ACK line, PIN_NONE = the bus ACK line
	int setup_us;		// data on the bus this long before CS
	int strobe_us;		// CS at least this long
	int ack_us;		// length of the ACK pulse, 0 = 20 us
	int timeout_ms;
	int sbs;		// -1 = none
	int mirror;		// MIRROR_*: also gets the output of a built-in device
	int feed;		// FEED_*: input goes into a built-in device
	int format;		// FMT_FIODEC or FMT_ASCII
	int newline;		// NL_*, ASCII only
	int reversed;		// bitorder = reversed: mirror the 18 bit word
	int builtin;		// number of a simulator device: only as a mirror
	int ucase;		// ASCII conversion: FIO-DEC case shift state
	int feed_seq;		// feed: sequence number of the pending read, 0 = none
	int feed_ask;		// feed: FA_* - what feed_service() has to do
	int ackmode;		// ACK_PULSE or ACK_LEVEL
	int readymode;		// READY_4PHASE or READY_BUSY
	int ack_held;		// ACK_LEVEL: ACK is on, waiting for ATTN to drop
	u64 ack_deadline;	// ... at most until then
	u64 feed_last;		// when the last key went into the typewriter
	u64 feed_since;		// when the current key started waiting for tyi
} DevCfg;

enum { MIRROR_NONE = 0, MIRROR_TYO, MIRROR_PUNCH };
enum { ACK_PULSE = 0, ACK_LEVEL };
enum { READY_4PHASE = 0, READY_BUSY };
enum { FA_NONE = 0, FA_READ, FA_PULSE, FA_ACKON, FA_ACKOFF };
#define ACK_HOLD_US 1000000	/* ACK_LEVEL: give up waiting for ATTN to drop */
#define FEED_GAP_US 26000	/* feed = tyi: keys at most this fast (typewriter paces 25 ms) */
#define FEED_WAIT_US 1000000	/* ... and fetch anyway if flag 1 is not cleared */
enum { FEED_NONE = 0, FEED_TYI };
enum { FMT_FIODEC = 0, FMT_ASCII };
enum { NL_CRLF = 0, NL_LF, NL_CR };

static DevCfg devcfg[64];
static int mirror_tyo = 1;
static int from_files;		// table came from INI files: send it to the ESP32
static unsigned long cfg_sig;	// signature of the INI files, for reloading
static u64 cfg_next_check;

// device codes the simulator handles itself; 077 is the status IOT
static const int builtin_dev[] = {
	000, 001, 002, 003, 004, 005, 006, 007, 011, 026, 027,
	030, 033, 050, 051, 052, 053, 054, 055, 056, 074, 077,
};

static int
is_builtin(int dev)
{
	unsigned i;
	for(i = 0; i < nelem(builtin_dev); i++)
		if(builtin_dev[i] == dev)
			return 1;
	return 0;
}

static const char*
cfgdir(void)
{
	const char *d = getenv("PDP1_BACKPLANE_DIR");
	return d && *d ? d : default_dir();
}

static void
defaults(void)
{
	memset(devcfg, 0, sizeof(devcfg));
	mirror_tyo = 1;
	// the test devices of the original mod
	devcfg[012] = (DevCfg){ .used = 1, .name = "test output", .type = DEV_OUTPUT,
		.handshake = 1, .timeout_ms = 100, .sbs = -1 };
	devcfg[013] = (DevCfg){ .used = 1, .name = "test input", .type = DEV_INPUT,
		.handshake = 1, .ack = 1, .timeout_ms = 100, .sbs = -1 };
}

static char*
trim(char *p)
{
	char *e;
	while(isspace((unsigned char)*p)) p++;
	e = p + strlen(p);
	while(e > p && isspace((unsigned char)e[-1])) *--e = '\0';
	return p;
}

static int
yesno(const char *v, int *out)
{
	if(!strcasecmp(v, "yes") || !strcasecmp(v, "on") ||
	   !strcasecmp(v, "true") || !strcmp(v, "1"))
		return *out = 1, 1;
	if(!strcasecmp(v, "no") || !strcasecmp(v, "off") ||
	   !strcasecmp(v, "false") || !strcmp(v, "0"))
		return *out = 0, 1;
	return 0;
}

/* "none" | "mcp <chip> <pin> [high|low]" | "gpio <n> [high|low]" */
static int
parsepin(char *v, PinCfg *pc)
{
	char kind[8] = "", lvl[8] = "high";
	int a = -1, b = -1, n;

	memset(pc, 0, sizeof(*pc));
	if(!strcasecmp(v, "none") || !*v)
		return 1;
	// "pf1" or "pf 1": a program flag line of the backplane (attn only)
	if(!strncasecmp(v, "pf", 2)) {
		char *e;
		a = strtol(trim(v+2), &e, 10);
		if(*e || a < 1 || a > 6)
			return 0;
		pc->src = PIN_PF;
		pc->pin = a;
		pc->high = 1;
		return 1;
	}
	n = sscanf(v, "%7s", kind);
	if(!strcasecmp(kind, "gpio"))
		n = sscanf(v, "%7s %d %7s", kind, &a, lvl);	// gpio <n> [level]
	else
		n = sscanf(v, "%7s %d %d %7s", kind, &a, &b, lvl);
	if(!strcasecmp(kind, "mcp") && n >= 3) {
		if(a < 0 || a > 7 || b < 0 || b > 15)
			return 0;
		pc->src = PIN_MCP;
		pc->chip = a;
		pc->pin = b;
		if(n < 4) strcpy(lvl, "high");
	} else if(!strcasecmp(kind, "gpio") && n >= 2) {
		if(a < 0 || a > 39)
			return 0;
		pc->src = PIN_GPIO;
		pc->pin = a;
		if(n < 3) strcpy(lvl, "high");
	} else
		return 0;
	if(!strcasecmp(lvl, "high")) pc->high = 1;
	else if(!strcasecmp(lvl, "low")) pc->high = 0;
	else return 0;
	return 1;
}

static void
loadfile(const char *path)
{
	FILE *f = fopen(path, "r");
	char line[256], *p, *k, *v;
	int lineno = 0, dev = -1, global = 0, b;
	DevCfg *d = NULL;

	if(f == NULL) {
		fprintf(stderr, "backplane: can't read %s\n", path);
		return;
	}
	while(fgets(line, sizeof(line), f)) {
		lineno++;
		if((p = strpbrk(line, ";#")) != NULL) *p = '\0';
		p = trim(line);
		if(!*p) continue;

		if(*p == '[') {
			char *e = strchr(p, ']');
			if(e) *e = '\0';
			p = trim(p+1);
			global = 0;
			d = NULL;
			if(!strcasecmp(p, "backplane")) {
				global = 1;
				continue;
			}
			if(!strncasecmp(p, "device", 6)) p = trim(p+6);
			dev = strtol(p, &e, 8);
			if(e == p || *e || dev < 0 || dev > 076) {
				fprintf(stderr, "%s:%d: bad section [%s], use [device 14] (octal 0-76)\n",
				        path, lineno, p);
				continue;
			}
			if(dev == 077) {
				fprintf(stderr, "%s:%d: device 77 is the status IOT, ignored\n",
				        path, lineno);
				continue;
			}
			d = &devcfg[dev];
			if(d->used && from_files)
				fprintf(stderr, "%s:%d: device %02o defined twice\n", path, lineno, dev);
			memset(d, 0, sizeof(*d));
			d->used = 1;
			d->type = DEV_OUTPUT;
			d->handshake = 1;
			d->timeout_ms = 100;
			d->sbs = -1;
			// the simulator handles this IOT itself; the backplane device
			// with this number (its CS line) can only get a copy (mirror)
			// or feed a built-in device (feed), e.g. a keyboard on CS 04
			d->builtin = is_builtin(dev);
			from_files = 1;
			continue;
		}

		if((v = strchr(p, '=')) == NULL) {
			fprintf(stderr, "%s:%d: expected key = value\n", path, lineno);
			continue;
		}
		*v++ = '\0';
		k = trim(p);
		v = trim(v);

		if(global) {
			if(!strcasecmp(k, "mirror_tyo") && yesno(v, &b))
				mirror_tyo = b;
			else
				fprintf(stderr, "%s:%d: unknown [backplane] key %s\n", path, lineno, k);
			continue;
		}
		if(d == NULL)
			continue;	// inside an ignored section

		if(!strcasecmp(k, "name"))
			snprintf(d->name, sizeof(d->name), "%s", v);
		else if(!strcasecmp(k, "type")) {
			if(!strcasecmp(v, "output") || !strcasecmp(v, "out")) d->type = DEV_OUTPUT;
			else if(!strcasecmp(v, "input") || !strcasecmp(v, "in")) d->type = DEV_INPUT;
			else fprintf(stderr, "%s:%d: type must be output or input\n", path, lineno);
		} else if(!strcasecmp(k, "handshake")) {
			if(!yesno(v, &d->handshake))
				fprintf(stderr, "%s:%d: handshake must be yes or no\n", path, lineno);
		} else if(!strcasecmp(k, "ack")) {
			// yes: pulse on the bus ACK line; a pin: pulse on that line
			memset(&d->ackpin, 0, sizeof(d->ackpin));
			if(!yesno(v, &d->ack)) {
				if(parsepin(v, &d->ackpin) &&
				   (d->ackpin.src == PIN_MCP || d->ackpin.src == PIN_GPIO))
					d->ack = 1;
				else {
					memset(&d->ackpin, 0, sizeof(d->ackpin));
					fprintf(stderr, "%s:%d: ack must be yes, no or a pin, "
					        "e.g. mcp 2 4 high\n", path, lineno);
				}
			}
		} else if(!strcasecmp(k, "ready")) {
			if(!parsepin(v, &d->ready))
				fprintf(stderr, "%s:%d: bad pin '%s', e.g. mcp 2 0 low, gpio 4 high, none\n",
				        path, lineno, v);
		} else if(!strcasecmp(k, "attn")) {
			if(!parsepin(v, &d->attn))
				fprintf(stderr, "%s:%d: bad pin '%s', e.g. mcp 2 1 low, gpio 4 high, none\n",
				        path, lineno, v);
		} else if(!strcasecmp(k, "setup") || !strcasecmp(k, "strobe") ||
		          !strcasecmp(k, "acktime")) {
			// microseconds; "2ms" is fine too
			char *e;
			long t = strtol(v, &e, 10);
			if(!strcasecmp(trim(e), "ms")) t *= 1000;
			else if(*trim(e) && strcasecmp(trim(e), "us"))
				t = -1;
			if(t < 0 || t > 60000)
				fprintf(stderr, "%s:%d: %s must be 0-60000 us (or e.g. 5ms)\n",
				        path, lineno, k);
			else if(!strcasecmp(k, "setup"))
				d->setup_us = t;
			else if(!strcasecmp(k, "strobe"))
				d->strobe_us = t;
			else
				d->ack_us = t;
		} else if(!strcasecmp(k, "timeout")) {
			int t = atoi(v);
			if(t < 1 || t > 2000)
				fprintf(stderr, "%s:%d: timeout must be 1-2000 ms\n", path, lineno);
			else
				d->timeout_ms = t;
		} else if(!strcasecmp(k, "mirror")) {
			if(!strcasecmp(v, "tyo")) d->mirror = MIRROR_TYO;
			else if(!strcasecmp(v, "punch")) d->mirror = MIRROR_PUNCH;
			else if(!strcasecmp(v, "none")) d->mirror = MIRROR_NONE;
			else fprintf(stderr, "%s:%d: mirror must be tyo, punch or none\n", path, lineno);
		} else if(!strcasecmp(k, "feed")) {
			if(!strcasecmp(v, "tyi")) d->feed = FEED_TYI;
			else if(!strcasecmp(v, "none")) d->feed = FEED_NONE;
			else fprintf(stderr, "%s:%d: feed must be tyi or none\n", path, lineno);
		} else if(!strcasecmp(k, "format")) {
			if(!strcasecmp(v, "fiodec")) d->format = FMT_FIODEC;
			else if(!strcasecmp(v, "ascii")) d->format = FMT_ASCII;
			else fprintf(stderr, "%s:%d: format must be fiodec or ascii\n", path, lineno);
		} else if(!strcasecmp(k, "newline")) {
			if(!strcasecmp(v, "crlf")) d->newline = NL_CRLF;
			else if(!strcasecmp(v, "lf")) d->newline = NL_LF;
			else if(!strcasecmp(v, "cr")) d->newline = NL_CR;
			else fprintf(stderr, "%s:%d: newline must be crlf, lf or cr\n", path, lineno);
		} else if(!strcasecmp(k, "ackmode")) {
			if(!strcasecmp(v, "pulse")) d->ackmode = ACK_PULSE;
			else if(!strcasecmp(v, "level")) d->ackmode = ACK_LEVEL;
			else fprintf(stderr, "%s:%d: ackmode must be pulse or level\n", path, lineno);
		} else if(!strcasecmp(k, "readymode")) {
			if(!strcasecmp(v, "4phase") || !strcasecmp(v, "handshake")) d->readymode = READY_4PHASE;
			else if(!strcasecmp(v, "busy")) d->readymode = READY_BUSY;
			else fprintf(stderr, "%s:%d: readymode must be 4phase or busy\n", path, lineno);
		} else if(!strcasecmp(k, "bitorder")) {
			if(!strcasecmp(v, "normal")) d->reversed = 0;
			else if(!strcasecmp(v, "reversed")) d->reversed = 1;
			else fprintf(stderr, "%s:%d: bitorder must be normal or reversed\n", path, lineno);
		} else if(!strcasecmp(k, "sbs")) {
			if(!strcasecmp(v, "none"))
				d->sbs = -1;
			else if(atoi(v) >= 0 && atoi(v) <= 15 && isdigit((unsigned char)*v))
				d->sbs = atoi(v);
			else
				fprintf(stderr, "%s:%d: sbs must be 0-15 or none\n", path, lineno);
		} else
			fprintf(stderr, "%s:%d: unknown key %s\n", path, lineno, k);
	}
	fclose(f);

	for(dev = 0; dev < 64; dev++) {
		d = &devcfg[dev];
		if(!d->used) continue;
		if(d->mirror && d->type != DEV_OUTPUT) {
			fprintf(stderr, "%s: device %02o: mirror needs type = output\n", path, dev);
			d->mirror = MIRROR_NONE;
		}
		if(d->feed && d->type != DEV_INPUT) {
			fprintf(stderr, "%s: device %02o: feed needs type = input\n", path, dev);
			d->feed = FEED_NONE;
		}
		if(d->builtin && !d->mirror && !d->feed) {
			fprintf(stderr, "%s: device %02o is used by the simulator; on the backplane "
			        "it can only be a mirror (mirror = tyo|punch) or a feed (feed = tyi), "
			        "ignored\n", path, dev);
			memset(d, 0, sizeof(*d));
			continue;
		}
		if(d->ready.src == PIN_PF) {
			fprintf(stderr, "%s: device %02o: ready can't be a program flag\n", path, dev);
			d->ready.src = PIN_NONE;
		}
		if(d->attn.src == PIN_PF && !d->feed) {
			fprintf(stderr, "%s: device %02o: attn = pf%d only works with feed, "
			        "a program can read the flag itself\n", path, dev, d->attn.pin);
			d->attn.src = PIN_NONE;
		}
		if(d->ackmode == ACK_LEVEL && !(d->feed && d->attn.src == PIN_PF)) {
			fprintf(stderr, "%s: device %02o: ackmode = level needs feed and "
			        "attn = pfN, using pulse\n", path, dev);
			d->ackmode = ACK_PULSE;
		}
		if(d->feed && !d->attn.src)
			fprintf(stderr, "%s: device %02o: feed needs an attn line, "
			        "else it can't say a key was pressed\n", path, dev);
	}
}

static int
isini(const char *n)
{
	size_t l = strlen(n);
	return n[0] != '.' && l > 4 && !strcasecmp(n + l - 4, ".ini");
}

static int
namecmp(const void *a, const void *b)
{
	return strcmp(*(char**)a, *(char**)b);
}

/* changes whenever a file is added, removed or modified */
static unsigned long
signature(void)
{
	DIR *dp = opendir(cfgdir());
	struct dirent *de;
	struct stat st;
	char path[512];
	unsigned long sig = 1;
	const char *c;

	if(dp == NULL)
		return 0;
	while((de = readdir(dp)) != NULL) {
		if(!isini(de->d_name))
			continue;
		snprintf(path, sizeof(path), "%s/%s", cfgdir(), de->d_name);
		if(stat(path, &st) != 0)
			continue;
		for(c = de->d_name; *c; c++)
			sig = sig*31 + (unsigned char)*c;
		sig += (unsigned long)st.st_mtime*7 + (unsigned long)st.st_size*13;
	}
	closedir(dp);
	return sig;
}

static void
config_print(void)
{
	int i;
	fprintf(stderr, "backplane: %s devices (%s):\n",
	        from_files ? "configured" : "default", from_files ? cfgdir() : "no INI files");
	for(i = 0; i < 64; i++) {
		DevCfg *d = &devcfg[i];
		if(!d->used) continue;
		fprintf(stderr, "  %02o %-6s handshake=%s%s%s%s%s ready=%s attn=%s timeout=%d sbs=%d setup=%d strobe=%d acktime=%d%s%s  %s\n",
		        i, d->type == DEV_INPUT ? "input" : "output",
		        d->handshake ? "yes" : "no",
		        !d->ack ? "" : d->ackpin.src == PIN_MCP ? " ack=mcp" :
		        d->ackpin.src == PIN_GPIO ? " ack=gpio" : " ack",
		        d->mirror == MIRROR_TYO ? " mirror=tyo" : d->mirror == MIRROR_PUNCH ? " mirror=punch" : "",
		        d->feed == FEED_TYI ? " feed=tyi" : "",
		        d->format == FMT_ASCII ? (d->reversed ? " ascii reversed" : " ascii")
		                               : (d->reversed ? " reversed" : ""),
		        d->ready.src == PIN_MCP ? "mcp" : d->ready.src == PIN_GPIO ? "gpio" : "none",
		        d->attn.src == PIN_MCP ? "mcp" : d->attn.src == PIN_GPIO ? "gpio" :
		        d->attn.src == PIN_PF ? "pf" : "none",
		        d->timeout_ms, d->sbs, d->setup_us, d->strobe_us, d->ack_us,
		        d->ackmode == ACK_LEVEL ? " ackmode=level" : "",
		        d->readymode == READY_BUSY ? " readymode=busy" : "", d->name);
	}
}

void
pdp1_backplane_load(void)
{
	DIR *dp;
	struct dirent *de;
	char *names[256], path[512];
	int n = 0, i;

	defaults();
	from_files = 0;
	cfg_sig = signature();

	if((dp = opendir(cfgdir())) != NULL) {
		while((de = readdir(dp)) != NULL && n < (int)nelem(names))
			if(isini(de->d_name))
				names[n++] = strdup(de->d_name);
		closedir(dp);
	}
	if(n > 0) {
		// any INI file replaces the defaults, even one without devices
		memset(devcfg, 0, sizeof(devcfg));
		from_files = 1;
		qsort(names, n, sizeof(names[0]), namecmp);
		for(i = 0; i < n; i++) {
			snprintf(path, sizeof(path), "%s/%s", cfgdir(), names[i]);
			loadfile(path);
			free(names[i]);
		}
	}
	config_print();
}

/* config packet: byte 0 = 0xC0 | device, byte 1 = command (bit 0 always 0,
 * so firmware v1d sees a control packet without ACK and ignores it) */
static void
cfgpacket8(PDP1 *pdp, int dev, int cmd, int b2, int b3, int b4, int b5, int b6, int b7)
{
	uint8_t p[ESP32_PACKET_SIZE];
	memset(p, 0, sizeof(p));
	p[0] = 0xC0 | (dev & 0x3F);
	p[1] = cmd;
	p[2] = b2; p[3] = b3; p[4] = b4; p[5] = b5; p[6] = b6; p[7] = b7;
	esp32_send(pdp, p);
}

static void
cfgpacket(PDP1 *pdp, int dev, int cmd, int b2, int b3, int b4, int b5)
{
	cfgpacket8(pdp, dev, cmd, b2, b3, b4, b5, 0, 0);
}

static void
config_send(PDP1 *pdp)
{
	int i;

	if(pdp->esp32_fd < 0 || !from_files)
		return;		// no INI files: the firmware keeps its own table
	cfgpacket(pdp, 0, ESP32_CFG_CLEAR, 0, 0, 0, 0);
	for(i = 0; i < 64; i++) {
		DevCfg *d = &devcfg[i];
		if(!d->used)
			continue;
		if(d->handshake && d->ready.src)
			cfgpacket(pdp, i, ESP32_CFG_READY, d->ready.src, d->ready.chip,
			          d->ready.pin, d->ready.high);
		if(d->attn.src == PIN_MCP || d->attn.src == PIN_GPIO)	// pfN: simulator only
			cfgpacket(pdp, i, ESP32_CFG_ATTN, d->attn.src, d->attn.chip,
			          d->attn.pin, d->attn.high);
		if(d->setup_us || d->strobe_us || d->ack_us)
			cfgpacket8(pdp, i, ESP32_CFG_TIMING, d->setup_us & 0xFF, d->setup_us >> 8,
			          d->strobe_us & 0xFF, d->strobe_us >> 8,
			          d->ack_us & 0xFF, d->ack_us >> 8);
		if(d->ack && d->ackpin.src)
			cfgpacket(pdp, i, ESP32_CFG_ACK, d->ackpin.src, d->ackpin.chip,
			          d->ackpin.pin, d->ackpin.high);
		cfgpacket(pdp, i, ESP32_CFG_PARAM, d->timeout_ms & 0xFF, d->timeout_ms >> 8,
		          d->sbs < 0 ? 0xFF : d->sbs,
		          d->readymode == READY_BUSY ? ESP32_PARAM_BUSY : 0);
	}
	cfgpacket(pdp, 0, ESP32_CFG_COMMIT, 0, 0, 0, 0);
	fprintf(stderr, "backplane: device table sent to ESP32\n");
}

/* once a second: reload the INI files if they changed */
static void
config_check(PDP1 *pdp)
{
	u64 t = now_us();
	unsigned long sig;

	if(t < cfg_next_check)
		return;
	cfg_next_check = t + 1000000;
	sig = signature();
	if(sig == cfg_sig)
		return;
	fprintf(stderr, "backplane: INI files changed, reloading\n");
	pdp1_backplane_load();
	config_send(pdp);
}

/* called from iot_pulse() for every IOT the simulator doesn't know */
int
pdp1_backplane_iot(PDP1 *pdp, int pulse, int dev, int nac)
{
	DevCfg *d;

	if(dev == 077) {		// status of device AC&77
		if(pulse)
			IO = pdp1_esp32_status(pdp, AC & 077);
		return 1;
	}
	if(dev < 0 || dev > 076 || !devcfg[dev].used || devcfg[dev].builtin)
		return 0;
	if(!pulse)
		return 1;

	d = &devcfg[dev];
	if(d->type == DEV_OUTPUT)
		pdp1_esp32_output(pdp, dev, d->handshake && nac);
	else {
		pdp1_esp32_input(pdp, dev, d->handshake && nac);
		if(d->ack)
			device_ack(pdp, dev);
	}
	// no handshake: a waiting IOT is done at once
	if(nac && !d->handshake)
		pdp->ios = 1;
	return 1;
}

/* bit i <-> bit 17-i: for devices whose D0 is wired to IO bit 0 */
static Word
reverse18(Word w)
{
	Word r = 0;
	int i;
	for(i = 0; i < 18; i++)
		if(w & (1u << i))
			r |= 1u << (17 - i);
	return r;
}

/* send a value (instead of IO/AC) to an output device, no waiting */
static void
send_value(PDP1 *pdp, int dev, Word value)
{
	if(devcfg[dev].reversed)
		value = reverse18(value);
	uint8_t packet[ESP32_PACKET_SIZE];

	memset(packet, 0, sizeof(packet));
	packet[0] = (dev & 0x3F) | ESP32_DIR_OUTPUT;
	packet[1] = (value >> 12) & 0x3F;
	packet[2] = (value >> 6) & 0x3F;
	packet[3] = value & 0x3F;
	packet[7] = nextseq();
	esp32_send(pdp, packet);
}

/* FIO-DEC (with case) -> ASCII; the PDP-1 characters ASCII doesn't have
 * get the replacements the telnet typewriter uses for input */
static const char fio2asc[2][64] = {
	// lower case
	{ ' ','1','2','3','4','5','6','7','8','9', 0,  0,  0,  0,  0,  0,
	  '0','/','s','t','u','v','w','x','y','z', 0, ',', 0,  0, '\t',0,
	  '@','j','k','l','m','n','o','p','q','r', 0,  0, '-',')','`','(',
	   0, 'a','b','c','d','e','f','g','h','i', 0, '.', 0,'\b', 0,  0 },
	// upper case
	{ ' ','"','\'','~','#','!','&','<','>','^', 0,  0,  0,  0,  0,  0,
	  '\\','?','S','T','U','V','W','X','Y','Z', 0, '=', 0,  0, '\t',0,
	  '_','J','K','L','M','N','O','P','Q','R', 0,  0, '+',']','|','[',
	   0, 'A','B','C','D','E','F','G','H','I', 0, '*', 0,'\b', 0,  0 },
};

static void
mirror_char(PDP1 *pdp, int dev, DevCfg *d, int c)
{
	int a;

	if(d->format == FMT_FIODEC) {
		send_value(pdp, dev, c & 077);
		return;
	}
	c &= 077;
	if(c == 072) { d->ucase = 0; return; }	// lower case
	if(c == 074) { d->ucase = 1; return; }	// upper case
	if(c == 077) {				// carriage return
		if(d->newline != NL_LF) send_value(pdp, dev, '\r');
		if(d->newline != NL_CR) send_value(pdp, dev, '\n');
		return;
	}
	a = fio2asc[d->ucase][c];
	if(a)					// 034/035 (colour) etc. print nothing
		send_value(pdp, dev, a);
}

/* tyo accepted a character */
void
pdp1_backplane_tyo(PDP1 *pdp, int c)
{
	int i;

	// raw IO + AC to device 03, as in the first version - unless device 03
	// is configured as a mirror itself, then it gets that instead
	if(mirror_tyo && !(devcfg[003].used && devcfg[003].mirror))
		pdp1_esp32_output(pdp, 003, 0);
	for(i = 0; i < 64; i++)
		if(devcfg[i].used && devcfg[i].mirror == MIRROR_TYO)
			mirror_char(pdp, i, &devcfg[i], c);
}

/* ppa/ppb: the line that gets punched */
void
pdp1_backplane_punch(PDP1 *pdp, int line)
{
	int i;

	for(i = 0; i < 64; i++)
		if(devcfg[i].used && devcfg[i].mirror == MIRROR_PUNCH)
			send_value(pdp, i, line & 0377);
}

/* ACK pulse for a device: its own ACK line, or the bus ACK line */
static void
device_ack_ctl(PDP1 *pdp, int dev, int bits)
{
	uint8_t packet[ESP32_PACKET_SIZE];

	memset(packet, 0, sizeof(packet));
	packet[0] = ESP32_CTRL;
	packet[1] = bits;
	packet[2] = dev & 0x3F;
	esp32_send(pdp, packet);
}

static void
device_ack(PDP1 *pdp, int dev)
{
	uint8_t packet[ESP32_PACKET_SIZE];

	if(!devcfg[dev].ackpin.src && !devcfg[dev].ack_us) {
		pdp1_esp32_send_ack(pdp);	// bus ACK line, works with v1d too
		return;
	}
	// own line or own pulse length: the firmware looks up the device
	memset(packet, 0, sizeof(packet));
	packet[0] = ESP32_CTRL;
	packet[1] = ESP32_CTRL_DEVACK;
	packet[2] = dev & 0x3F;
	esp32_send(pdp, packet);
}

/* program flag N as an octal mask, as the PDP-1 numbers them */
static Word
pfbit(int n)
{
	return 040 >> (n - 1);
}

/* the flags used as ATTN lines */
static Word
pf_attn_mask(void)
{
	Word m = 0;
	int i;
	for(i = 0; i < 64; i++)
		if(devcfg[i].used && devcfg[i].feed && devcfg[i].attn.src == PIN_PF)
			m |= pfbit(devcfg[i].attn.pin);
	return m;
}

/* new flags from the backplane: an ATTN flag that became active starts the
 * read of its device; returns the mask of ATTN flags */
static Word
pf_attn(Word pf)
{
	static Word last;
	Word mask = pf_attn_mask(), rising = pf & ~last & mask;
	int i;

	last = pf;
	for(i = 0; i < 64; i++) {
		DevCfg *d = &devcfg[i];
		if(!d->used || !d->feed || d->attn.src != PIN_PF)
			continue;
		if(d->ack_held) {
			// 4-phase: the device took its strobe back -> release ACK
			if(!(pf & pfbit(d->attn.pin)))
				d->feed_ask = FA_ACKOFF;
		} else if(rising & pfbit(d->attn.pin))
			d->feed_ask = FA_READ;
	}
	return mask;
}

/* called for every packet from a device; 1 = it was for a feed */
static int
feed_frame(PDP1 *pdp, int dev, int st, Word value, int seq)
{
	DevCfg *d = &devcfg[dev];

	if(!d->used || !d->feed)
		return 0;
	if(st & ESP32_ST_ATTN) {
		d->feed_ask = FA_READ;	// read it from feed_service(), not from here
		return 0;		// iot 77 still sees ATTN
	}
	if(!(st & ESP32_ST_DATA) || seq == 0 || seq != d->feed_seq)
		return 0;		// someone else's answer
	d->feed_seq = 0;
	if(d->reversed)
		value = reverse18(value);
	if(d->format == FMT_ASCII)
		typtelnet_inject('a', value & 0177);
	else
		typtelnet_inject('f', value & 077);
	d->feed_last = now_us();
	if(d->ack)		// ACK, also from feed_service()
		d->feed_ask = d->ackmode == ACK_LEVEL ? FA_ACKON : FA_PULSE;
	return 1;
}

/* outside the packet parser, so sending is safe here */
static void
feed_service(PDP1 *pdp)
{
	uint8_t request[ESP32_PACKET_SIZE];
	int i;

	for(i = 0; i < 64; i++) {
		DevCfg *d = &devcfg[i];
		if(!d->used || !d->feed)
			continue;
		if(d->ack_held && d->feed_ask == FA_NONE && now_us() > d->ack_deadline) {
			fprintf(stderr, "backplane: device %02o did not take its strobe "
			        "back, ACK released\n", i);
			d->feed_ask = FA_ACKOFF;
		}
		switch(d->feed_ask) {
		case FA_NONE:
			continue;
		case FA_PULSE:
			d->feed_ask = FA_NONE;
			device_ack(pdp, i);
			continue;
		case FA_ACKON:		// ACK stays on until the strobe drops
			d->feed_ask = FA_NONE;
			d->ack_held = 1;
			d->ack_deadline = now_us() + ACK_HOLD_US;
			device_ack_ctl(pdp, i, ESP32_CTRL_ACKON);
			continue;
		case FA_ACKOFF:
			d->feed_ask = FA_NONE;
			d->ack_held = 0;
			device_ack_ctl(pdp, i, ESP32_CTRL_ACKOFF);
			continue;
		}
		// FA_READ: fetch the next key only when the program has taken the
		// last one (flag 1 cleared). Until then it waits in the device's own
		// buffer instead of getting lost in the typewriter.
		if(d->feed == FEED_TYI) {
			u64 t = now_us();
			if(!d->feed_since)
				d->feed_since = t;
			if(t < d->feed_last + FEED_GAP_US)
				continue;
			if((pdp->pf & 040) && t < d->feed_since + FEED_WAIT_US)
				continue;
			d->feed_since = 0;
		}
		d->feed_ask = FA_NONE;
		memset(request, 0, sizeof(request));
		request[0] = (i & 0x3F) | ESP32_DIR_INPUT;
		request[7] = d->feed_seq = nextseq();
		esp32_send(pdp, request);
	}
}

/*
 * SBS16 interface, TCP port 7201 (ESP32 is the client), firmware
 * esp32_pdp1_sbs16_v1.  It brings the 16 channels of the sequence break
 * system out to 16 inputs: every REQ packet requests a break on its
 * channel, exactly like isb.  The program decides as on the real
 * machine: the break comes only with esm and the channel on (asc).
 *
 * ESP32 -> PDP-1, 8 byte packets, every byte <= 0x3F:
 *   HELLO  byte 0 = 0x01, byte 1 = firmware version
 *   REQ    byte 0 = 0x02, byte 1 = channel 0-15, byte 2 = counter 0-63
 *   STATE  byte 0 = 0x03, byte 1-3 = active inputs (6, 6, 4 bits)
 * PDP-1 -> ESP32: nothing (reserved).
 */
static struct {
	int fd;			// -1 = not connected
	uint8_t pkt[ESP32_PACKET_SIZE];
	int n;			// bytes in pkt
	uint16_t state;		// active inputs from the last STATE
	uint16_t warned;	// channels told "ignored" once
	unsigned long reqs;	// requests taken since connect
} sbs = { .fd = -1 };

static void
sbs16_drop(const char *why)
{
	if(sbs.fd < 0)
		return;
	close(sbs.fd);
	sbs.fd = -1;
	printf("sbs16: interface disconnected (%s), %lu requests\n", why, sbs.reqs);
}

void
pdp1_sbs16_init(PDP1 *pdp, int fd)
{
	if(sbs.fd >= 0)
		sbs16_drop("new connection");
	sbs.fd = fd;
	sbs.n = 0;
	sbs.state = 0;
	sbs.warned = 0;
	sbs.reqs = 0;
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
	printf("sbs16: interface connected (port 7201)\n");
	// the interface is a Type 120 with 16 channels: switch the machine
	// over, as "sbs 16" on port 1040 does
	if(pdp1_backplane_sbs16(pdp))
		printf("sbs16: sequence break system switched to 16 channels\n");
}

static void
sbs16_packet(PDP1 *pdp, uint8_t *p, int on)
{
	const char *why;
	int ch;

	switch(p[0]) {
	case 0x01:
		printf("sbs16: firmware v%d\n", p[1]);
		break;
	case 0x03:
		sbs.state = (p[1] & 077) | (p[2] & 077) << 6 | (p[3] & 017) << 12;
		break;
	case 0x02:
		ch = p[1] & 017;
		if(!on)
			break;		// POWER off: nothing to break into
		sbs.reqs++;
		// a channel that is off drops the request (as on the Type 120):
		// say so once per channel. With sequence break mode off (lsm)
		// the request is kept until esm, that needs no message.
		why = !pdp->sbs16 ? "ignored, machine has 1 channel (sbs 16)" :
			!(pdp->b1 & 1<<ch) ? "ignored, channel is off (asc)" : NULL;
		if(why && !(sbs.warned & 1<<ch))
			printf("sbs16: request channel %o %s\n", ch, why);
		if(why)
			sbs.warned |= 1<<ch;
		else
			sbs.warned &= ~(1<<ch);
		pdp1_backplane_break(pdp, ch);	// as isb
		break;
	default:
		break;
	}
}

// read everything the interface sent; never blocks
static void
sbs16_pump(PDP1 *pdp, int on)
{
	uint8_t buf[256];
	int i, n;

	while(sbs.fd >= 0) {
		n = read(sbs.fd, buf, sizeof(buf));
		if(n == 0) {
			sbs16_drop("closed");
			return;
		}
		if(n < 0) {
			if(errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
				sbs16_drop(strerror(errno));
			return;
		}
		for(i = 0; i < n; i++) {
			if(buf[i] > 0x3F)
				continue;	// not part of a packet
			sbs.pkt[sbs.n++] = buf[i];
			if(sbs.n == ESP32_PACKET_SIZE) {
				sbs16_packet(pdp, sbs.pkt, on);
				sbs.n = 0;
			}
		}
	}
}
