#include <ETH.h>
#include <WiFi.h>      
#include <Arduino.h>
#include <SPI.h>
#include <MCP23S17.h> //my own library

// types for the handshake table in the configuration below (v2)
enum PinSrc : uint8_t { PIN_NONE = 0, PIN_MCP, PIN_GPIO };
#define ACTIVE_HIGH true
#define ACTIVE_LOW  false
#define NO_SBS      0xFF

struct PinRef {
  PinSrc src;
  uint8_t chip;        // MCP 0-7
  uint8_t pin;         // MCP pin 0-15 or GPIO number
  bool active_high;
};
#define NO_PIN                   { PIN_NONE, 0, 0, true }
#define MCP_PIN(chip, pin, lvl)  { PIN_MCP, (chip), (pin), (lvl) }
#define GPIO_PIN(gpio, lvl)      { PIN_GPIO, 0, (gpio), (lvl) }

struct DeviceConfig {
  uint8_t  dev;
  PinRef   ready;
  PinRef   attn;
  uint16_t timeout_ms;
  uint8_t  sbs;
  PinRef   ack;          // own ACK line (output), NO_PIN = the bus ACK line
  uint16_t setup_us;     // data on the bus this long before CS (0 = at once)
  uint16_t strobe_us;    // CS stays on at least this long (0 = default)
  uint16_t ack_us;       // ACK pulse length (0 = 20 us)
  uint8_t  flags;        // PARAM_BUSY: READY is a BUSY line (printer style)
};
#define PARAM_BUSY 0x01


/*
***************************************************************
*                   IOT BACKPLANE FOR PIDP1   v2              *
***************************************************************

This is the firmware v2 for the IOT-Backplane for the pidp1
https://obsolescence.dev/pdp1.html from Oscar Vermeulen.

with this Backplane you can connect various Devices to the pidp1-computer

this software is from https://github.com/maklumatpemankanan 
in my Git you can find also the gerber-files to build your own Backplane 

(c) 2025 Matthias Barthel

!! Use the Bord : WT32-ETH01 Ethernet Module in the Arduino-IDE config

1.Power off the Backplane disconnect the FDTI Module
2.Close the Flash-Jumper on the Backplane
3.Connect the FDTI-Module
4.Power On the Backplane with a USB Cable

When Firmware is flashed, power off the backplane, remove the flash-jumper
and see if the backplane connects to the pidp1 - the status-leds indicate 
if the ethernet is connected and if the pipd1 is connected.

*/

/***************************************************************
/**         CONFIGURATION FOR THE PIDP1 CONNECTION           **/
/***************************************************************
/*  its recommended to use dhcp
    if you use a fix IP-Address you can connect direct to the pidp1 to
    avoid network collisions 
*/
#define USE_DHCP        true  // true = DHCP, false = statische IP

// must be configured only when DCHP = false
IPAddress local_IP(192, 168, 1, 10);
IPAddress gateway(192, 168, 1, 1);
IPAddress subnet(255, 255, 255, 0);
IPAddress primaryDNS(8, 8, 8, 8);
IPAddress secondaryDNS(8, 8, 4, 4);

//  Host configuration
//  insert here the IP-Address of your pidp1 where the backplane-mods runs
//const char* pdp1_host = "192.168.178.109";  // pidp1 console LAN (white)
const char* pdp1_host = "192.168.178.187";  // pidp1 virtual console (laptop)

/***************************************************************
/**              HANDSHAKE CONFIGURATION (v2)                **/
/***************************************************************
/*  NOTE: normally you configure the devices in the INI files of the
    simulator (/opt/pidp1-backplane-mods/backplane/devices/*.ini). The simulator sends
    its table when it connects and replaces this one. This table is only
    the fallback when there are no INI files.

    Devices without an entry work exactly like firmware v1d:
    data on the bus, CS pulse of 20us, no answer from the device.

    READY  (optional) 4-phase handshake with the device:
             CS on -> wait until READY is active  (device took the data /
                                                   input data is valid)
                   -> read input data
           CS off -> wait until READY is inactive again
           If READY does not come within timeout_ms: TIMEOUT.
           Several devices may share one READY line (only one CS is ever
           active). A shared line must be open-drain on the devices, with
           a pull-up on the backplane -> use active low.
    ATTN   (optional) the device asks for attention by itself, e.g. a key
           was pressed. Polled every ~1 ms, the active edge is reported.
    sbs    sequence break channel 0-15 requested on ATTN and on DONE of an
           IOT without wait bit; NO_SBS = no break.

    Pins:  MCP_PIN(chip, pin, level)  chip 0-7 (7 = optional extra MCP),
                                      pin 0-15: 0-7 = GPA0-7, 8-15 = GPB0-7
                                      (same numbering as pinMode/digitalWrite
                                      of the MCP23S17 library)
           GPIO_PIN(gpio, level)      a free GPIO of the WT32-ETH01
           NO_PIN
           level: ACTIVE_HIGH or ACTIVE_LOW
           free: MCP 2 pins 0-7 (GPA0-7) and the extra MCP 7.
           Don't use MCP 2 pins 8-15 (ACK, old io_select, program flags).

    Device numbers are the PDP-1 IOT device codes, write them in octal
    with a leading 0 (014 = iot 14). Device 077 is reserved.
*/

// extra MCP23S17 with hardware address 7 on the same CS line
#define USE_MCP7        false

const DeviceConfig device_config[] = {
//  device  READY line                 ATTN line                  timeout_ms  sbs
//  { 012,  MCP_PIN(2, 0, ACTIVE_LOW), NO_PIN,                    100,        NO_SBS },
//  { 015,  MCP_PIN(2, 1, ACTIVE_LOW), MCP_PIN(2, 2, ACTIVE_LOW), 100,        3      },

    { 0xFF, NO_PIN, NO_PIN, 0, NO_SBS }   // end marker - keep as last line
};


/***************************************************************
/***************************************************************
/***************************************************************
*         !! MAKE NO CHANGES BELOW THIS COMMENT !!             * 
/***************************************************************
/***************************************************************
/***************************************************************
/***************************************************************
/***************************************************************
/***************************************************************/



// Ethernet-Konfiguration für WT32-ETH01
#define ETH_PHY_ADDR    1
#define ETH_PHY_POWER   16
#define ETH_PHY_MDC     23
#define ETH_PHY_MDIO    18
#define ETH_PHY_TYPE    ETH_PHY_LAN8720
#define ETH_CLK_MODE    ETH_CLOCK_GPIO0_IN

// status leds for the ethernet connection
#define LED_PDP 33
#define LED_IP  32         

#define MCP_CS_PIN 4     // MCPs auf VSPI
#define MCP_INT_PIN 5    // GPIO 5 für Interrupt vom MCP23S17

SemaphoreHandle_t pflagsSemaphore = NULL;  // Binary Semaphore für Interrupt

// Ringpuffer Configuration
#define PACKET_BUFFER_SIZE 10  // Anzahl zu puffernder Pakete

// FreeRTOS Queue handles für Inter-Core Communication
QueueHandle_t packetQueue;        // Ethernet -> SPI: Empfangene Pakete
QueueHandle_t responseQueue;      // SPI -> Ethernet: Response-Pakete zum Senden
QueueHandle_t pflagsQueue;        // SPI -> Ethernet: Async Programmflags Updates

// Task handles
TaskHandle_t ethernetTaskHandle = NULL;
TaskHandle_t spiTaskHandle = NULL;

// Packet structure
#define PACKET_SIZE 8
#define DIR_INPUT  0x00
#define DIR_OUTPUT 0x80

// Queue-Struktur für Pakete
struct PacketData {
  uint8_t data[PACKET_SIZE];
  bool needsResponse;
};

// Queue-Struktur für Programmflags
struct PFlagsUpdate {
  uint8_t flags;
  uint32_t timestamp;
};

// *** RINGPUFFER für empfangene Pakete ***
// Wird in Core 0 (Ethernet Task) verwendet
uint8_t packet_ringbuffer[PACKET_BUFFER_SIZE][PACKET_SIZE];
volatile int buffer_write_index = 0;
volatile int buffer_read_index = 0;

uint32_t io   = 0;
uint16_t ac   = 0;
uint16_t dev  = 0;

MCP23S17 mcp0(MCP_CS_PIN, 0); 
MCP23S17 mcp1(MCP_CS_PIN, 1); 
MCP23S17 mcp2(MCP_CS_PIN, 2); 
MCP23S17 mcp3(MCP_CS_PIN, 3); 
MCP23S17 mcp4(MCP_CS_PIN, 4); 
MCP23S17 mcp5(MCP_CS_PIN, 5); 
MCP23S17 mcp6(MCP_CS_PIN, 6); 
MCP23S17 mcp7(MCP_CS_PIN, 7);   // optional extra MCP (USE_MCP7)

//==============================================================================
// HANDSHAKE (v2)
//==============================================================================
// defined further down
void set_address(int device, int status);
uint32_t read_io_value();

// status bits, byte 4 of the answer packet (see pdp1_backplane.h)
#define ST_DONE     0x01
#define ST_TIMEOUT  0x02
#define ST_ATTN     0x04
#define ST_DATA     0x08
#define REQ_DONE    0x01   // byte 6 of a PDP-1 packet: IOT waits for DONE

MCP23S17* mcp_chip(uint8_t chip) {
  switch(chip) {
    case 0: return &mcp0; case 1: return &mcp1; case 2: return &mcp2;
    case 3: return &mcp3; case 4: return &mcp4; case 5: return &mcp5;
    case 6: return &mcp6;
    case 7: return USE_MCP7 ? &mcp7 : NULL;
  }
  return NULL;
}

// working table, indexed by device; .dev == 0xFF = no entry.
// Filled from device_config[] at start; the simulator replaces it with the
// table from its INI files (backplane/devices/*.ini) when it connects.
DeviceConfig dev_table[64];

const DeviceConfig* device_cfg(uint8_t dev) {
  dev &= 0x3F;
  return dev_table[dev].dev != 0xFF ? &dev_table[dev] : NULL;
}

void table_clear() {
  for(int i = 0; i < 64; i++) {
    dev_table[i].dev = 0xFF;
    dev_table[i].ready = NO_PIN;
    dev_table[i].attn = NO_PIN;
    dev_table[i].timeout_ms = 100;
    dev_table[i].sbs = NO_SBS;
    dev_table[i].ack = NO_PIN;
    dev_table[i].setup_us = 0;
    dev_table[i].strobe_us = 0;
    dev_table[i].ack_us = 0;
    dev_table[i].flags = 0;
  }
}

DeviceConfig* table_entry(uint8_t dev) {
  DeviceConfig* c = &dev_table[dev & 0x3F];
  if(c->dev == 0xFF) {
    c->dev = dev & 0x3F;
    c->ready = NO_PIN;
    c->attn = NO_PIN;
    c->timeout_ms = 100;
    c->sbs = NO_SBS;
    c->ack = NO_PIN;
    c->setup_us = 0;
    c->strobe_us = 0;
    c->ack_us = 0;
    c->flags = 0;
  }
  return c;
}

void table_print(const char* from) {
  Serial.printf("handshake table (%s):\n", from);
  for(int i = 0; i < 64; i++) {
    const DeviceConfig* c = &dev_table[i];
    if(c->dev == 0xFF) continue;
    Serial.printf("  device %02o ready=%s attn=%s ack=%s timeout=%dms sbs=%d setup=%dus strobe=%dus ack=%dus%s\n", c->dev,
                  c->ready.src == PIN_MCP ? "mcp" : c->ready.src == PIN_GPIO ? "gpio" : "none",
                  c->attn.src == PIN_MCP ? "mcp" : c->attn.src == PIN_GPIO ? "gpio" : "none",
                  c->ack.src == PIN_MCP ? "mcp" : c->ack.src == PIN_GPIO ? "gpio" : "bus",
                  c->timeout_ms, c->sbs == NO_SBS ? -1 : c->sbs, c->setup_us, c->strobe_us, c->ack_us ? c->ack_us : 20,
                  (c->flags & PARAM_BUSY) ? " busy" : "");
  }
}

void pin_init(const PinRef& p) {
  if(p.src == PIN_MCP) {
    MCP23S17* m = mcp_chip(p.chip);
    // active low: internal pull-up, so an empty slot reads inactive;
    // active high lines need a pull-down resistor on the board
    if(m) m->pinMode(p.pin, p.active_high ? MCP23S17_INPUT : MCP23S17_INPUT_PULLUP);
    else Serial.printf("config error: MCP %d not available\n", p.chip);
  } else if(p.src == PIN_GPIO) {
    // GPIO 34-39 have no internal pull-ups: use external resistors there
    pinMode(p.pin, p.active_high ? INPUT : INPUT_PULLUP);
  }
}

// true = line is in its active state
bool pin_active(const PinRef& p) {
  bool level = false;
  if(p.src == PIN_MCP) {
    MCP23S17* m = mcp_chip(p.chip);
    if(!m) return false;
    uint8_t port = m->readPort(p.pin < 8 ? MCP23S17_PORTA : MCP23S17_PORTB);
    level = (port >> (p.pin & 7)) & 1;
  } else if(p.src == PIN_GPIO) {
    level = digitalRead(p.pin);
  } else {
    return false;
  }
  return level == p.active_high;
}

// drive an output line (own ACK lines)
void pin_set(const PinRef& p, bool active) {
  bool level = active ? p.active_high : !p.active_high;
  if(p.src == PIN_MCP) {
    MCP23S17* m = mcp_chip(p.chip);
    if(m) m->digitalWrite(p.pin, level ? HIGH : LOW);
  } else if(p.src == PIN_GPIO) {
    digitalWrite(p.pin, level ? HIGH : LOW);
  }
}

void pin_init_output(const PinRef& p) {
  if(p.src == PIN_MCP) {
    MCP23S17* m = mcp_chip(p.chip);
    if(m) m->pinMode(p.pin, MCP23S17_OUTPUT);
  } else if(p.src == PIN_GPIO) {
    pinMode(p.pin, OUTPUT);
  }
  pin_set(p, false);
}

// wait us microseconds; long waits let the other tasks run
void wait_us(uint32_t us) {
  if(us >= 2000) {
    vTaskDelay((us / 1000) / portTICK_PERIOD_MS);
    us %= 1000;
  }
  if(us) delayMicroseconds(us);
}

// ACK pulse on an own line, us long (0 = 20 us like the bus ACK line)
void ack_pulse(const PinRef& p, uint16_t us) {
  pin_set(p, true);
  wait_us(us ? us : 20);
  pin_set(p, false);
}

// wait until the line is active (want = true) or inactive (want = false);
// fast polling for the first 2 ms, then 1 ms steps so other tasks can run
bool wait_pin(const PinRef& p, bool want, uint16_t timeout_ms) {
  uint32_t t0 = micros();
  uint32_t timeout_us = (uint32_t)timeout_ms * 1000;
  while(pin_active(p) != want) {
    uint32_t dt = micros() - t0;
    if(dt >= timeout_us) return false;
    if(dt > 2000) vTaskDelay(1);
  }
  return true;
}

void handshake_init() {
  table_clear();
  for(const DeviceConfig* c = device_config; c->dev != 0xFF; c++) {
    dev_table[c->dev & 0x3F] = *c;
    dev_table[c->dev & 0x3F].dev = c->dev & 0x3F;
    pin_init(c->ready);
    pin_init(c->attn);
    if(c->ack.src) pin_init_output(c->ack);
  }
  table_print("firmware");
}

// config packet from the simulator: byte 0 = 0xC0 | device, byte 1 = command
#define CFG_READY   0x02
#define CFG_ATTN    0x04
#define CFG_PARAM   0x06
#define CFG_CLEAR   0x08
#define CFG_COMMIT  0x0A
#define CFG_ACK     0x0C   // own ACK line of a device
#define CFG_TIMING  0x0E   // setup and strobe time of a device

bool pinref_from(uint8_t* p, PinRef& out) {
  out = NO_PIN;
  if(p[2] == PIN_MCP) {
    if(p[3] > 7 || p[4] > 15 || !mcp_chip(p[3])) {
      Serial.printf("config: MCP %d pin %d not available\n", p[3], p[4]);
      return false;
    }
  } else if(p[2] == PIN_GPIO) {
    if(p[4] > 39) return false;
  } else {
    return true;             // NONE
  }
  out.src = (PinSrc)p[2];
  out.chip = p[3];
  out.pin = p[4];
  out.active_high = p[5] != 0;
  return true;
}

void config_packet(uint8_t* p) {
  uint8_t dev = p[0] & 0x3F;
  DeviceConfig* c;
  PinRef pin;

  switch(p[1]) {
    case CFG_CLEAR:
      table_clear();
      break;
    case CFG_READY:
    case CFG_ATTN:
      if(!pinref_from(p, pin)) break;
      c = table_entry(dev);
      if(p[1] == CFG_READY) c->ready = pin; else c->attn = pin;
      pin_init(pin);
      break;
    case CFG_ACK:
      if(!pinref_from(p, pin)) break;
      c = table_entry(dev);
      c->ack = pin;
      if(pin.src) pin_init_output(pin);
      break;
    case CFG_TIMING:
      c = table_entry(dev);
      c->setup_us = p[2] | (p[3] << 8);
      c->strobe_us = p[4] | (p[5] << 8);
      c->ack_us = p[6] | (p[7] << 8);
      break;
    case CFG_PARAM:
      c = table_entry(dev);
      c->timeout_ms = p[2] | (p[3] << 8);
      if(c->timeout_ms == 0) c->timeout_ms = 100;
      c->sbs = p[4];
      c->flags = p[5];
      break;
    case CFG_COMMIT:
      table_print("from pidp1");
      break;
  }
}

// answer packet to the PDP-1
void send_device_status(uint8_t dev, uint32_t value, uint8_t status,
                        uint8_t sbs, uint8_t seq) {
  PacketData response;
  memset(response.data, 0, PACKET_SIZE);
  response.data[0] = dev & 0x3F;
  response.data[1] = (value >> 12) & 0x3F;
  response.data[2] = (value >> 6) & 0x3F;
  response.data[3] = value & 0x3F;
  response.data[4] = status & 0x3F;
  response.data[5] = (sbs == NO_SBS) ? 0 : ((sbs & 0x0F) + 1);
  response.data[7] = seq & 0x3F;
  response.needsResponse = true;
  xQueueSend(responseQueue, &response, portMAX_DELAY);
}

// CS has been on since t0: keep it on until the strobe time is reached
void hold_strobe(const DeviceConfig* c, uint32_t t0) {
  if(!c || !c->strobe_us) return;
  uint32_t dt = micros() - t0;
  if(dt < c->strobe_us) wait_us(c->strobe_us - dt);
}

// output device: data is already on the bus
void device_output(uint8_t dev, uint8_t* pkt) {
  const DeviceConfig* c = device_cfg(dev);
  bool want_done = pkt[6] & REQ_DONE;
  uint8_t status = ST_DONE;
  uint32_t t0;

  if(c && c->ready.src && (c->flags & PARAM_BUSY)) {
    // printer style: wait until the device is not BUSY, then a short
    // strobe; the device raises BUSY itself while it works
    if(!wait_pin(c->ready, false, c->timeout_ms)) {
      status = ST_TIMEOUT;
      Serial.printf("device %02o: still BUSY after %d ms\n", dev, c->timeout_ms);
    }
    if(c->setup_us) wait_us(c->setup_us);
    set_address(dev, 1);                     // strobe
    wait_us(c->strobe_us ? c->strobe_us : 20);
    set_address(dev, 0);
    if(want_done || c->ready.src)
      send_device_status(dev, 0, status, !want_done ? c->sbs : NO_SBS, pkt[7]);
    return;
  }

  if(c && c->setup_us) wait_us(c->setup_us); // let the data settle first
  set_address(dev, 1);                       // CS on
  t0 = micros();
  if(c && c->ready.src) {
    if(!wait_pin(c->ready, true, c->timeout_ms))  // device took the data?
      status = ST_TIMEOUT;
  } else {
    delayMicroseconds(20);                   // v1d timing
  }
  hold_strobe(c, t0);                        // CS at least strobe_us long
  set_address(dev, 0);                       // CS off
  if(status == ST_TIMEOUT)
    Serial.printf("device %02o: no READY after %d ms\n", dev, c->timeout_ms);
  if(c && c->ready.src && status == ST_DONE &&
     !wait_pin(c->ready, false, c->timeout_ms))   // device released READY
    Serial.printf("device %02o: READY not released after %d ms\n", dev, c->timeout_ms);

  if(want_done || (c && c->ready.src))
    send_device_status(dev, 0, status,
                       (c && !want_done) ? c->sbs : NO_SBS, pkt[7]);
}

// input device
void device_input(uint8_t dev, uint8_t* pkt) {
  const DeviceConfig* c = device_cfg(dev);
  uint8_t status = ST_DATA | ST_DONE;
  uint32_t value, t0;

  if(c && c->setup_us) wait_us(c->setup_us);
  set_address(dev, 1);                       // CS on
  t0 = micros();
  if(c && c->ready.src && !wait_pin(c->ready, true, c->timeout_ms))
    status = ST_DATA | ST_TIMEOUT;           // send what is on the bus anyway
  hold_strobe(c, t0);                        // give the device its time
  value = read_io_value();
  set_address(dev, 0);                       // CS off
  if(c && c->ready.src && (status & ST_DONE))
    wait_pin(c->ready, false, c->timeout_ms);

  send_device_status(dev, value, status,
                     (c && !(pkt[6] & REQ_DONE)) ? c->sbs : NO_SBS, pkt[7]);
}

// bus ACK line: MCP 2 pin 8 (GPB0), us long (0 = 20 us)
void bus_ack_pulse(uint16_t us) {
  mcp2.digitalWrite(8, HIGH);
  wait_us(us ? us : 20);
  mcp2.digitalWrite(8, LOW);
}

// control packet from the simulator: byte 1 = control bits
void control_packet(uint8_t* p) {
  uint8_t control_bits = p[1];
  if(control_bits & 0x01)        // ACK pulse on the bus ACK line
    bus_ack_pulse(0);
  if(control_bits & 0x02) {      // v2: ACK for one device (byte 2): its own
    const DeviceConfig* c = device_cfg(p[2] & 0x3F);   // ACK line, else the bus
    if(c && c->ack.src) ack_pulse(c->ack, c->ack_us);
    else bus_ack_pulse(c ? c->ack_us : 0);
  }
  if(control_bits & (0x04 | 0x08)) {   // v2: ACK of a device as a level
    bool on = control_bits & 0x04;     // (4-phase handshake), 0x04 on, 0x08 off
    const DeviceConfig* c = device_cfg(p[2] & 0x3F);
    if(c && c->ack.src) pin_set(c->ack, on);
    else mcp2.digitalWrite(8, on ? HIGH : LOW);
  }
}

// ATTN lines: report the active edge
void poll_attn() {
  static bool last[64];
  for(int i = 0; i < 64; i++) {
    const DeviceConfig* c = &dev_table[i];
    if(c->dev == 0xFF || !c->attn.src) { last[i] = false; continue; }
    bool a = pin_active(c->attn);
    if(a && !last[c->dev & 0x3F]) {
      PacketData response;
      memset(response.data, 0, PACKET_SIZE);
      response.data[0] = c->dev & 0x3F;
      response.data[4] = ST_ATTN;
      response.data[5] = (c->sbs == NO_SBS) ? 0 : ((c->sbs & 0x0F) + 1);
      response.needsResponse = true;
      if(xQueueSend(responseQueue, &response, 0) != pdTRUE)
        a = false;                           // queue full: try again next time
    }
    last[c->dev & 0x3F] = a;
  }
}

const uint16_t pdp1_port = 7200;

WiFiClient client;


// ========== Interrupt Handler ==========
void IRAM_ATTR mcp_interrupt_handler() {
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;
    
    // Semaphore "geben" von ISR
    xSemaphoreGiveFromISR(pflagsSemaphore, &xHigherPriorityTaskWoken);
    
    // Task-Switch wenn nötig
    if(xHigherPriorityTaskWoken) {
        portYIELD_FROM_ISR();
    }
}

//==============================================================================
// RINGPUFFER HELPER FUNKTIONEN
//==============================================================================
bool buffer_has_space() {
  int next_write = (buffer_write_index + 1) % PACKET_BUFFER_SIZE;
  return (next_write != buffer_read_index);
}

bool buffer_has_data() {
  return (buffer_read_index != buffer_write_index);
}

void buffer_write_packet(uint8_t* packet) {
  memcpy(packet_ringbuffer[buffer_write_index], packet, PACKET_SIZE);
  buffer_write_index = (buffer_write_index + 1) % PACKET_BUFFER_SIZE;
}

void buffer_read_packet(uint8_t* packet) {
  memcpy(packet, packet_ringbuffer[buffer_read_index], PACKET_SIZE);
  buffer_read_index = (buffer_read_index + 1) % PACKET_BUFFER_SIZE;
}

int buffer_count() {
  if (buffer_write_index >= buffer_read_index) {
    return buffer_write_index - buffer_read_index;
  } else {
    return PACKET_BUFFER_SIZE - buffer_read_index + buffer_write_index;
  }
}

//==============================================================================
// MCP FUNCTIONS
//==============================================================================
void mcp_init(){

  Serial.print("init mcp0");
  if (mcp0.begin()) {
    Serial.println("ok");
  } else {
    Serial.println("error");
  }
  Serial.print("init mcp1");
  if (mcp1.begin()) {
    Serial.println("ok");
  } else {
    Serial.println("error");
  }
  Serial.print("init mcp2");
  if (mcp2.begin()) {
    Serial.println("ok");
  } else {
    Serial.println("error");
  }
  Serial.print("init mcp3");
  if (mcp3.begin()) {
    Serial.println("ok");
  } else {
    Serial.println("error");
  }
  Serial.print("init mcp4");
  if (mcp4.begin()) {
    Serial.println("ok");
  } else {
    Serial.println("error");
  }
  Serial.print("init mcp5");
  if (mcp5.begin()) {
    Serial.println("ok");
  } else {
    Serial.println("error");
  }
  Serial.print("init mcp6");
  if (mcp6.begin()) {
    Serial.println("ok");
  } else {
    Serial.println("error");
  }
  //set all mcp'S to output
  mcp0.portMode(MCP23S17_PORTA, 0xFF); 
  mcp0.portMode(MCP23S17_PORTB, 0xFF);
  mcp1.portMode(MCP23S17_PORTA, 0xFF);
  mcp1.portMode(MCP23S17_PORTB, 0xFF);
  //unused yet - for future use 
  mcp2.portMode(MCP23S17_PORTA, 0xFF);
  //portB 2-7 programflags,1 io_select (unused leftover), 0 ack
  //pf+io_select always input, ack always output
  //1 = output 0 = input
  //mask = 00000001 = HEX 0x01

  mcp2.portMode(MCP23S17_PORTB, 0x01);
  // Interrupt Port B only for Pins 2-7 
  // Mask: 0xFC = 0b11111100 (activate Pins 2-7)
  mcp2.setPortInterrupts(MCP23S17_PORTB, 0xFC, MCP23S17_INT_CHANGE);
  // Interrupt-Mirror aktivieren (INTA und INTB zusammenschalten)
  mcp2.setInterruptMirror(false);
  // Interrupt-Polarität auf Active-Low setzen
  mcp2.setInterruptPolarity(false);

  mcp3.portMode(MCP23S17_PORTA, 0xFF);
  mcp3.portMode(MCP23S17_PORTB, 0xFF);
  mcp4.portMode(MCP23S17_PORTA, 0xFF);
  mcp4.portMode(MCP23S17_PORTB, 0xFF);
  mcp5.portMode(MCP23S17_PORTA, 0xFF);
  mcp5.portMode(MCP23S17_PORTB, 0xFF);
  mcp6.portMode(MCP23S17_PORTA, 0xFF);
  mcp6.portMode(MCP23S17_PORTB, 0xFF);

  // v2: optional extra MCP, all pins as input until configured
  if(USE_MCP7) {
    Serial.print("init mcp7");
    Serial.println(mcp7.begin() ? "ok" : "error");
    mcp7.portMode(MCP23S17_PORTA, 0x00);
    mcp7.portMode(MCP23S17_PORTB, 0x00);
  }
  // v2: READY/ATTN lines of the handshake table as inputs
  handshake_init();

  //set all pins to LOW for the decoder mcp'S
  mcp3.writePort(MCP23S17_PORTA, 0x00);
  mcp3.writePort(MCP23S17_PORTB, 0x00);
  mcp4.writePort(MCP23S17_PORTA, 0x00);
  mcp4.writePort(MCP23S17_PORTB, 0x00);
  mcp5.writePort(MCP23S17_PORTA, 0x00);
  mcp5.writePort(MCP23S17_PORTB, 0x00);
  mcp6.writePort(MCP23S17_PORTA, 0x00);
  mcp6.writePort(MCP23S17_PORTB, 0x00);

  set_ac_value(0);
  set_io_value(0);

}

void set_io_output(){
  mcp0.portMode(MCP23S17_PORTA, 0xFF); //all as output 
  mcp0.portMode(MCP23S17_PORTB, 0xFF); //all as output
  mcp1.pinMode(8, MCP23S17_OUTPUT);
  mcp1.pinMode(9, MCP23S17_OUTPUT);
}

void set_io_input(){
  mcp0.portMode(MCP23S17_PORTA, 0x00); //all as input 
  mcp0.portMode(MCP23S17_PORTB, 0x00); //all as input
  mcp1.pinMode(8, MCP23S17_INPUT);
  mcp1.pinMode(9, MCP23S17_INPUT);
}

void set_io_value(uint32_t value){
  set_io_output();
  
  // Reverse bits 0-7 für Port B (nicht Port A!)
  uint8_t portB = value & 0xFF;
  portB = ((portB & 0xF0) >> 4) | ((portB & 0x0F) << 4);
  portB = ((portB & 0xCC) >> 2) | ((portB & 0x33) << 2);
  portB = ((portB & 0xAA) >> 1) | ((portB & 0x55) << 1);
  
  // Reverse bits 8-15 für Port A (nicht Port B!)
  uint8_t portA = (value >> 8) & 0xFF;
  portA = ((portA & 0xF0) >> 4) | ((portA & 0x0F) << 4);
  portA = ((portA & 0xCC) >> 2) | ((portA & 0x33) << 2);
  portA = ((portA & 0xAA) >> 1) | ((portA & 0x55) << 1);
  
  mcp0.writePort(MCP23S17_PORTA, portA);
  mcp0.writePort(MCP23S17_PORTB, portB);
  
  // mcp1: bits 16-17 an pins 8-9
  uint8_t mcp1_portb = (value >> 16) & 0x03;
  uint8_t current = mcp1.readPort(MCP23S17_PORTB);
  mcp1.writePort(MCP23S17_PORTB, (current & 0xFC) | mcp1_portb);
}

uint32_t read_io_value(){
  set_io_input();

  uint32_t value = 0;
  
  // Port B lesen: bits 0-7 von Pins 15-8 (gespiegelt)
  uint8_t portB = mcp0.readPort(MCP23S17_PORTB);
  // Reverse der 8 bits
  portB = ((portB & 0xF0) >> 4) | ((portB & 0x0F) << 4);
  portB = ((portB & 0xCC) >> 2) | ((portB & 0x33) << 2);
  portB = ((portB & 0xAA) >> 1) | ((portB & 0x55) << 1);
  value |= portB;  // Bits 0-7
  
  // Port A lesen: bits 8-15 von Pins 7-0 (gespiegelt)
  uint8_t portA = mcp0.readPort(MCP23S17_PORTA);
  // Reverse der 8 bits
  portA = ((portA & 0xF0) >> 4) | ((portA & 0x0F) << 4);
  portA = ((portA & 0xCC) >> 2) | ((portA & 0x33) << 2);
  portA = ((portA & 0xAA) >> 1) | ((portA & 0x55) << 1);
  value |= ((uint32_t)portA << 8);  // Bits 8-15
  
  // mcp1 Port B: bits 16-17 von pins 8-9
  uint8_t mcp1_portB = mcp1.readPort(MCP23S17_PORTB);
  uint8_t io_bits = mcp1_portB & 0x03;  // Nur pins 8-9 (bits 0-1)
  value |= ((uint32_t)io_bits << 16);   // Bits 16-17
  
  return value;
}

void set_ac_value(uint16_t value){
  // Port A: ac06-ac11 (bits 6-11 von value) nach pins 2-7
  uint8_t portA_ac = (value >> 6) & 0x3F;
  portA_ac = portA_ac << 2;
  
  // Port B: ac00-ac05 (bits 0-5 von value) nach pins 7-2 (gespiegelt)
  uint8_t portB_ac = value & 0x3F;
  // 6-Bit Reversal
  portB_ac = ((portB_ac & 0x20) >> 5) | ((portB_ac & 0x10) >> 3) | 
             ((portB_ac & 0x08) >> 1) | ((portB_ac & 0x04) << 1) | 
             ((portB_ac & 0x02) << 3) | ((portB_ac & 0x01) << 5);
  portB_ac = portB_ac << 2;  // Schiebe nach pins 7-2
  
  uint8_t current_portA = mcp1.readPort(MCP23S17_PORTA);
  uint8_t current_portB = mcp1.readPort(MCP23S17_PORTB);
  
  portA_ac = (current_portA & 0x03) | portA_ac;
  portB_ac = (current_portB & 0x03) | portB_ac;
  
  mcp1.writePort(MCP23S17_PORTA, portA_ac);
  mcp1.writePort(MCP23S17_PORTB, portB_ac);
}

// uint8_t read_programflags(){
//   mcp2.portMode(MCP23S17_PORTA, 0x00); //all as input
//   uint8_t pf_value = mcp2.readPort(MCP23S17_PORTA);
//   pf_value &= 0x3F;  // Nur die unteren 6 Bits (pf1-6)
//   return pf_value;
// }

// void set_ack(){
//   mcp2.digitalWrite(8, HIGH);
//   delayMicroseconds(50);  //100
//   mcp2.digitalWrite(8, LOW);
// }

void set_address(int device, int status){
  // Berechne welcher MCP und welcher Pin
  int mcp_index = device / 16;       // 0-3 für mcp3-mcp6
  int local_addr = device % 16;      // 0-15 innerhalb des MCPs
  
  uint8_t pin_value = 0;
  uint8_t port;
  
  if(local_addr < 8){
    // Port B, pins 0-7 (normal)
    pin_value = status ? (1 << local_addr) : 0x00;
    port = MCP23S17_PORTB;
  } else {
    // Port A, pins 8-15 (gespiegelt: Pin 15 -> Bit 0, Pin 8 -> Bit 7)
    int reversed_bit = 15 - local_addr;
    pin_value = status ? (1 << reversed_bit) : 0x00;
    port = MCP23S17_PORTA;
  }

  // Schreibe zu korrektem MCP
  switch(mcp_index){
    case 0: mcp3.writePort(port, pin_value); break;
    case 1: mcp4.writePort(port, pin_value); break;
    case 2: mcp5.writePort(port, pin_value); break;
    case 3: mcp6.writePort(port, pin_value); break;
  }
}

uint8_t read_programflags(){
  uint8_t portB_value = mcp2.readPort(MCP23S17_PORTB);
  //portB_value = portB_value & 0xFC;  // Bits 2-7 maskieren (nicht 0-5!)
  portB_value = (portB_value >> 2) & 0x3F;  // 2 Stellen rechts, dann 6 Bits maskieren
  // 6-Bit Reversal: Bit 7→0, Bit 6→1, Bit 5→2, Bit 4→3, Bit 3→4, Bit 2→5

  return portB_value & 0x3F;  // Sicherheitshalber nochmal 6 Bits maskieren
}

void spiTask(void *parameter) {
  Serial.println("SPI Task started on Core 1");
  
  SPI.begin(14, 2, 15);  //spi pins for the wt32-eth01 module
  delay(50);
  mcp_init();
  
  delay(100);
  
  int gpio5_state = digitalRead(MCP_INT_PIN);
  //Serial.printf("GPIO5 initial state: %s\n", gpio5_state ? "HIGH" : "LOW");
  
  uint8_t intfb = mcp2.readRegister(0x0F);
  //Serial.printf("Initial INTFB: 0x%02X\n", intfb);
  
  // *** INTERRUPT HIER REGISTRIEREN (auf Core 1!) ***
  attachInterrupt(digitalPinToInterrupt(MCP_INT_PIN), mcp_interrupt_handler, FALLING);
  //Serial.println("*** Interrupt attached on Core 1 ***");
  
  // Alte Interrupts löschen
  mcp2.clearInterrupts();
  
  PacketData packet;
  
  while(true) {

    // *** Semaphore vom Interrupt pruefen (v1e: ohne Warten, sonst
    //     verzoegert das jedes Paket von der PDP-1 um bis zu 10 ms) ***
    if(xSemaphoreTake(pflagsSemaphore, 0) == pdTRUE) {
        // Interrupt wurde ausgelöst!
        
        Serial.println("\n*** INTERRUPT via SEMAPHORE! ***");
        
        // Interrupt Flags für Debug
        uint8_t intfb = mcp2.getInterruptFlags(MCP23S17_PORTB);
        
        // Port B lesen
        uint8_t portB_value = mcp2.readPort(MCP23S17_PORTB);
        uint8_t flags = (portB_value >> 2) & 0x3F;
        
        // Explizit Interrupt löschen
        mcp2.clearInterrupts();
        
        Serial.printf("Core 1: INTFB=0x%02X PortB=0x%02X Flags=0x%02X\n", 
                     intfb, portB_value, flags);
        
        // In Queue schreiben
        PFlagsUpdate update;
        update.flags = flags;
        update.timestamp = millis();
        
        if(xQueueSend(pflagsQueue, &update, 0) != pdTRUE) {
            Serial.println("Warning: PFlags queue full!");
        }
    }
   
    // Warten auf Pakete von WiFi-Task (v1e: kurzer Timeout, damit auch
    // Interrupts der Programmflags schnell bearbeitet werden)
    if(xQueueReceive(packetQueue, &packet, 1) == pdTRUE) {
    
      // Paket verarbeiten
      uint8_t device_id = packet.data[0] & 0x3F;      //Bits 0-5 for device 0-63
      bool is_output = (packet.data[0] & 0x80) != 0;  //Bit 7 for select output or input
      bool is_control = (packet.data[0] & 0x40) != 0; // Bit 6 controlbit
      
      if((packet.data[0] & 0xC0) == 0xC0){
        // v2: device table from the simulator's INI files
        config_packet(packet.data);
      }
      else if(is_control){
        //process control bits (v2: see control_packet)
        control_packet(packet.data);
  
        
      }
      else{ 
        if(is_output){
          //output device: data to the bus, then CS + handshake (v2)
          handleOutputDevice_Core1(device_id, packet.data);  
          device_output(device_id, packet.data);
        }
        else
        {
          //input device: CS + handshake, read, answer (v2)
          device_input(device_id, packet.data);
        }
      }
    }
    
    // v2: ATTN lines of the devices
    poll_attn();

    // Kurze Yield-Zeit für andere Tasks
    vTaskDelay(1);  // 1ms
  }
}

// Handler-Funktionen für Core 1 (SPI-Operationen)
void handleOutputDevice_Core1(uint8_t device_id, uint8_t* packet_data) {
  // Extract IO value (18 bits from bytes 1-3)
  uint32_t io_value = 0;
  io_value |= ((uint32_t)(packet_data[1] & 0x3F)) << 12;
  io_value |= ((uint32_t)(packet_data[2] & 0x3F)) << 6;
  io_value |= ((uint32_t)(packet_data[3] & 0x3F));
  
  // Extract AC value (12 bits from bytes 4-5)
  uint16_t ac_value = 0;
  ac_value |= ((uint16_t)(packet_data[4] & 0x3F)) << 6;
  ac_value |= ((uint16_t)(packet_data[5] & 0x3F));
  
  //Serial.println(io_value, OCT);
  
  set_io_value(io_value);
  set_ac_value(ac_value);
}

void handlePfDevice_Core1(uint8_t device_id, uint8_t* packet_data) {
  //Serial.print("Pseudodevice for Programflags");

  uint8_t pf_value = read_programflags();

  // Response-Paket erstellen
  PacketData response;
  memset(response.data, 0, PACKET_SIZE);
  
  // Byte 0: Device ID | Direction (input)
  response.data[0] = device_id & 0x3F;
  
  // Bytes 1-3: IO value (18 bits)
  response.data[1] = pf_value & 0x3F;  //sends only 6 bits of data 
  response.data[2] = 0;
  response.data[3] = 0;
  
  // Bytes 4-7: Reserved
  response.data[4] = 0;
  response.data[5] = 0;
  response.data[6] = 0;
  response.data[7] = 0;
  
  response.needsResponse = true;
  
  // An Ethernet-Task senden
  xQueueSend(responseQueue, &response, portMAX_DELAY);

}

// v2: input devices are handled by device_input()

//==============================================================================
// CORE 0 TASK: Ethernet/TCP Handling WITH RINGBUFFER
// Läuft auf Core 0 (wo auch der Ethernet-Stack läuft)
//==============================================================================
void ethernetTask(void *parameter) {
  Serial.println("Ethernet Task started on Core 0");
  
  // Ethernet verbinden
  connectToEthernet();
  connectToPDP1();
  
  PacketData response;
  uint8_t temp_packet[PACKET_SIZE];
  
  while(true) {
    // Verbindung prüfen
    if(!client.connected()) {
      Serial.println("Disconnected from PDP-1, reconnecting...");
      connectToPDP1();
      vTaskDelay(1000 / portTICK_PERIOD_MS);
      continue;
    }
    
    // *** EMPFANGEN MIT RINGPUFFER UND ACK FLOW CONTROL ***
    if(client.available() >= PACKET_SIZE) {
      if(buffer_has_space()) {
        // Platz im Puffer - empfangen
        int bytesRead = client.readBytes(temp_packet, PACKET_SIZE);
        
        if(bytesRead == PACKET_SIZE) {
          // In Ringpuffer schreiben
          buffer_write_packet(temp_packet);
          
          // ACK senden - wir hatten Platz!
          uint8_t ack = 0xAA;
          client.write(&ack, 1);
          
          // Debug: Pufferstatus
          if(buffer_count() > (PACKET_BUFFER_SIZE / 2)) {
            Serial.printf("Buffer >50%%: %d/%d\n", buffer_count(), PACKET_BUFFER_SIZE);
          }
        } else {
          Serial.println("Incomplete packet received");
        }
      } else {
        // KEIN Platz im Puffer - KEIN ACK senden!
        // PDP-1 wird beim Warten auf ACK gebremst
        Serial.println("WARNING: Buffer full! No ACK sent.");
        vTaskDelay(5);  // Kurz warten, damit SPI-Task aufholen kann
      }
    }
    
    // *** AUS RINGPUFFER ZU PACKETQUEUE ÜBERTRAGEN ***
    if(buffer_has_data()) {
      // Nur weiterleiten wenn PacketQueue Platz hat (non-blocking)
      if(uxQueueSpacesAvailable(packetQueue) > 0) {
        PacketData packet;
        packet.needsResponse = false;
        buffer_read_packet(packet.data);
        
        // An SPI-Task weiterleiten
        xQueueSend(packetQueue, &packet, 0);
      }
    }
    
    // Response-Pakete senden (non-blocking check)
    if(xQueueReceive(responseQueue, &response, 0) == pdTRUE) {
      if(response.needsResponse) {
        client.write(response.data, PACKET_SIZE);
      }
    }
    
    // *** NEU: Async Programmflags senden ***

    PFlagsUpdate pflagsUpdate;
    if(xQueueReceive(pflagsQueue, &pflagsUpdate, 0) == pdTRUE) {
    uint8_t asyncPacket[PACKET_SIZE] = {0};
    asyncPacket[0] = 63;
    asyncPacket[1] = pflagsUpdate.flags;
    
    if(client.connected()) {
        client.write(asyncPacket, PACKET_SIZE);
        Serial.printf("Core 0: Sent async PFlags 0x%02X\n", pflagsUpdate.flags);
    }
}


    // Kurze Pause um CPU nicht zu blockieren
    vTaskDelay(1);  // 1ms
  }
}

void connectToEthernet() {
  Serial.println("Starting Ethernet...");
  ETH.begin(ETH_PHY_TYPE, ETH_PHY_ADDR, ETH_PHY_MDC, ETH_PHY_MDIO, ETH_PHY_POWER, ETH_CLK_MODE);
  
  if (!USE_DHCP) {
    Serial.println("Configuring static IP...");
    if (!ETH.config(local_IP, gateway, subnet, primaryDNS, secondaryDNS)) {
      Serial.println("Static IP configuration failed!");
    }
  }
  
  Serial.print("Waiting for Ethernet connection");
  while (!ETH.linkUp()) {
    vTaskDelay(500 / portTICK_PERIOD_MS);
    Serial.print(".");
    
  }
  Serial.println("\nEthernet connected!");
  

  if (USE_DHCP) {
    Serial.print("Waiting for DHCP IP");
    while (ETH.localIP() == IPAddress(0, 0, 0, 0)) {
      vTaskDelay(500 / portTICK_PERIOD_MS);
      Serial.print(".");
      digitalWrite(LED_IP, LOW);
    }
    Serial.println();
  }
  
  Serial.println("--- Ethernet Configuration ---");
  Serial.print("Mode: ");
  Serial.println(USE_DHCP ? "DHCP" : "Static");
  Serial.print("IP address: ");
  Serial.println(ETH.localIP());
  Serial.print("Gateway: ");
  Serial.println(ETH.gatewayIP());
  Serial.print("Subnet: ");
  Serial.println(ETH.subnetMask());
  Serial.print("MAC: ");
  Serial.println(ETH.macAddress());
  Serial.println("-----------------------------");
  digitalWrite(LED_IP, HIGH);
}

void connectToPDP1() {
  Serial.print("Connecting to PDP-1 at ");
  Serial.print(pdp1_host);
  Serial.print(":");
  Serial.println(pdp1_port);
  
  while(!client.connect(pdp1_host, pdp1_port)) {
    Serial.println("Connection failed, retrying...");
    vTaskDelay(1000 / portTICK_PERIOD_MS);
    digitalWrite(LED_PDP, LOW);
  }

  digitalWrite(LED_PDP, HIGH);
  Serial.println("Connected to PDP-1!");

  // v2: send small packets at once. With Nagle's algorithm on, an answer
  // right after an ACK byte waited for the PC's delayed TCP ACK, up to
  // 40 ms per packet - a keyboard got slow when typing fast.
  client.setNoDelay(true);

  // v1e: nach dem Verbinden einmal die aktuellen Programmflags melden,
  // sonst kennt die PDP-1 sie erst bei der naechsten Aenderung.
  // Die SPI-Task liest Port B und schickt das PF-Paket (Device 63).
  if(pflagsSemaphore != NULL)
    xSemaphoreGive(pflagsSemaphore);
}

//==============================================================================
// Setup & Loop
//==============================================================================
void setup() {
  Serial.begin(115200);
  delay(1000);
  
  Serial.println("\nESP32 PDP-1 Backplane with Ringbuffer - Ethernet Version");
  Serial.printf("Ringbuffer size: %d packets\n", PACKET_BUFFER_SIZE);
  
  //init status leds
  pinMode(LED_PDP, OUTPUT);
  pinMode(LED_IP, OUTPUT);
  //set leds to off
  digitalWrite(LED_PDP, LOW);
  digitalWrite(LED_IP, LOW);
  
  // GPIO 5 as interrupt input 
  pinMode(MCP_INT_PIN, INPUT_PULLUP);
  

  // Queues erstellen
  // 10 Pakete Puffer für eingehende Daten (von Ringbuffer zu SPI)
  packetQueue = xQueueCreate(10, sizeof(PacketData));
  // 5 Pakete Puffer für Responses
  responseQueue = xQueueCreate(5, sizeof(PacketData));
  pflagsQueue = xQueueCreate(5, sizeof(PFlagsUpdate));
  // NEU: Binary Semaphore für Interrupt erstellen
  pflagsSemaphore = xSemaphoreCreateBinary();


  if(packetQueue == NULL || responseQueue == NULL || pflagsQueue == NULL) {
    Serial.println("ERROR: Failed to create queues!");
    while(1) {
      vTaskDelay(1000 / portTICK_PERIOD_MS);
    }
  }
  
  // SPI-Task auf Core 1 starten (Priorität 2)
  xTaskCreatePinnedToCore(
    spiTask,           // Task-Funktion
    "SPI_Task",        // Name
    10000,             // Stack size
    NULL,              // Parameter
    2,                 // Priorität (2 = höher als Ethernet)
    &spiTaskHandle,    // Task handle
    1                  // Core 1
  );
  
  // Ethernet-Task auf Core 0 starten (Priorität 1)
  xTaskCreatePinnedToCore(
    ethernetTask,      // Task-Funktion
    "Ethernet_Task",   // Name
    10000,             // Stack size
    NULL,              // Parameter
    1,                 // Priorität
    &ethernetTaskHandle, // Task handle
    0                  // Core 0 (wo Ethernet-Stack läuft)
  );
  
  Serial.println("Tasks created successfully");
}

void loop() {
  // Loop bleibt leer - alles läuft in Tasks
  vTaskDelay(1000 / portTICK_PERIOD_MS);
}
