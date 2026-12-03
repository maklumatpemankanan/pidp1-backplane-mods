#include <ETH.h>
#include <WiFi.h>
#include <Arduino.h>
#include <SPI.h>
#include <MCP23S17.h> //my own library

/*
***************************************************************
*            SBS16 INTERFACE FOR PIDP1   v1                   *
***************************************************************

Brings the 16 channels of the Type 120 sequence break system (SBS16)
of the PiDP-1 out to 16 input pins of one MCP23S17.

Same hardware base as the IOT backplane (firmware v2):
WT32-ETH01, MCP23S17 on VSPI (SCK 14, MISO 2, MOSI 15, CS 4, INT 5),
status LEDs on GPIO 32 (IP) and 33 (PDP-1).
It connects to the simulator on its own TCP port 7201, so it runs
next to the backplane (port 7200).

  input  1- 8  =  GPA0-GPA7  (MCP pins 21-28)  =  SBS channel  0- 7
  input  9-16  =  GPB0-GPB7  (MCP pins  1- 8)  =  SBS channel  8-15
                                                  (octal 00-17)

Inputs are active high (ACTIVE_HIGH_MASK), with a pull-down each.
An input going active asks for a sequence break on its channel
(edge triggered, once per edge). The simulator switches to 16 channels
when the interface connects; the program turns the channels on (asc)
and enters sequence break mode (esm). Test program:
hardware/03_programs/sbs16test.mac, see backplane/README.md.

(c) 2025 Matthias Barthel

!! Use the Board : WT32-ETH01 Ethernet Module in the Arduino-IDE config
Flash it like the backplane (flash jumper, FTDI module).

Serial monitor (115200 baud) for testing without wiring:
  r N   send a request on channel N (0-15) as if input N+1 went active
  s     show the inputs
*/

/***************************************************************
/**         CONFIGURATION FOR THE PIDP1 CONNECTION           **/
/***************************************************************/
#define USE_DHCP        true  // true = DHCP, false = static IP

// must be configured only when DHCP = false
IPAddress local_IP(192, 168, 1, 11);
IPAddress gateway(192, 168, 1, 1);
IPAddress subnet(255, 255, 255, 0);
IPAddress primaryDNS(8, 8, 8, 8);
IPAddress secondaryDNS(8, 8, 4, 4);

// IP address of the pidp1 where the backplane-mods run
const char* pdp1_host = "192.168.178.187";  // pidp1 virtual console (laptop)
const uint16_t pdp1_port = 7201;            // SBS16 port (backplane: 7200)

/***************************************************************
/**                 SBS16 INPUT CONFIGURATION                **/
/***************************************************************/
// hardware address of the MCP23S17 (A0-A2), 0 = all to GND
#define SBS_MCP_ADDR     0

// bit n = channel n (input n+1). 1 = active high (default): a high
// level requests the break, every input needs a pull-down resistor
// (e.g. 10k to GND), the MCP has none - an open input floats.
// 0 = active low: internal pull-up, a switch to GND requests the break.
#define ACTIVE_HIGH_MASK 0xFFFF

// an input must be quiet this long before a new edge counts (contact
// bounce). 0 for clean electronic signals.
#define DEBOUNCE_MS      5

// the MCP is read at least this often, the INT line wakes it at once
#define POLL_MS          1


/***************************************************************
*         !! MAKE NO CHANGES BELOW THIS COMMENT !!             *
***************************************************************/

#define FW_VERSION 1

// Ethernet configuration for the WT32-ETH01 (as the backplane)
#define ETH_PHY_ADDR    1
#define ETH_PHY_POWER   16
#define ETH_PHY_MDC     23
#define ETH_PHY_MDIO    18
#define ETH_PHY_TYPE    ETH_PHY_LAN8720
#define ETH_CLK_MODE    ETH_CLOCK_GPIO0_IN

#define LED_PDP 33
#define LED_IP  32

#define MCP_CS_PIN  4     // MCP on VSPI
#define MCP_INT_PIN 5     // INTA of the MCP (mirrored: both ports)

// -------------------------------------------------------------
// Protocol, TCP port 7201, the ESP32 is the client.
// Always 8 byte packets, every byte <= 0x3F (as on port 7200).
//
// ESP32 -> PDP-1
//   HELLO  byte 0 = 0x01, byte 1 = firmware version
//   REQ    byte 0 = 0x02, byte 1 = channel 0-15, byte 2 = counter 0-63
//   STATE  byte 0 = 0x03, byte 1-3 = active inputs, 6 bits each:
//          byte 1 = channels 0-5, byte 2 = 6-11, byte 3 = 12-15
// PDP-1 -> ESP32
//   nothing yet, every byte is read and ignored (reserved, e.g. for
//   b1/b4 status LEDs later)
// -------------------------------------------------------------
#define PKT_SIZE   8
#define PKT_HELLO  0x01
#define PKT_REQ    0x02
#define PKT_STATE  0x03

struct SbsEvent {
  uint8_t  type;     // PKT_REQ or PKT_STATE
  uint8_t  chan;
  uint16_t state;
};

QueueHandle_t eventQueue;
TaskHandle_t  mcpTaskHandle = NULL;
TaskHandle_t  netTaskHandle = NULL;

MCP23S17 mcp(MCP_CS_PIN, SBS_MCP_ADDR);
WiFiClient client;

volatile bool     pdp_connected = false;
volatile uint16_t cur_active = 0;      // last read state, for "s"

//==============================================================================
// EDGE DETECTION (no hardware access, testable on the PC)
//==============================================================================
struct EdgeState {
  uint16_t last_active;                // active inputs at the last read
  uint32_t last_change[16];            // ms of the last change per input
};

// raw: GPIO bits (bit 0 = GPA0 ... bit 15 = GPB7) -> 1 = input active
static inline uint16_t to_active(uint16_t raw) {
  return (uint16_t)(~(raw ^ ACTIVE_HIGH_MASK));
}

// One read of the MCP. intf/intcap: interrupt flags and the GPIO
// state captured at the interrupt (0/0 when there was none), now: GPIO
// now. Returns the channels that went active (edges to report).
uint16_t edge_update(EdgeState& s, uint16_t intf, uint16_t intcap,
                     uint16_t now, uint32_t ms) {
  uint16_t act_now = to_active(now);
  uint16_t act_cap = to_active(intcap);

  // went active: seen active now, or a short pulse caught by INTCAP
  // (flagged, active at the interrupt, maybe inactive again by now)
  uint16_t rising = (act_now | (intf & act_cap)) & ~s.last_active;
  // every pin that moved in between, for the debounce time
  uint16_t moved = (act_now ^ s.last_active) | intf;

  uint16_t edges = 0;
  for(int ch = 0; ch < 16; ch++) {
    uint16_t bit = 1u << ch;
    if(rising & bit) {
      if(DEBOUNCE_MS == 0 || (uint32_t)(ms - s.last_change[ch]) >= DEBOUNCE_MS)
        edges |= bit;
    }
    if(moved & bit)
      s.last_change[ch] = ms;
  }
  s.last_active = act_now;
  return edges;
}

//==============================================================================
// MCP TASK (core 1)
//==============================================================================
void IRAM_ATTR mcp_interrupt_handler() {
  BaseType_t woken = pdFALSE;
  if(mcpTaskHandle != NULL)
    vTaskNotifyGiveFromISR(mcpTaskHandle, &woken);
  if(woken)
    portYIELD_FROM_ISR();
}

bool mcp_init() {
  Serial.printf("init mcp (address %d) ", SBS_MCP_ADDR);
  if(!mcp.begin()) {
    Serial.println("error");
    return false;
  }
  Serial.println("ok");

  // all 16 pins inputs, pull-ups on the active low ones
  mcp.portMode(MCP23S17_PORTA, 0x00);
  mcp.portMode(MCP23S17_PORTB, 0x00);
  uint16_t pullups = (uint16_t)~ACTIVE_HIGH_MASK;
  mcp.setPortPullups(MCP23S17_PORTA, pullups & 0xFF);
  mcp.setPortPullups(MCP23S17_PORTB, pullups >> 8);

  // interrupt on every change, INTA = INTA | INTB, active low
  mcp.setPortInterrupts(MCP23S17_PORTA, 0xFF, MCP23S17_INT_CHANGE);
  mcp.setPortInterrupts(MCP23S17_PORTB, 0xFF, MCP23S17_INT_CHANGE);
  mcp.setInterruptMirror(true);
  mcp.setInterruptPolarity(false);
  mcp.clearInterrupts();
  return true;
}

void queue_event(uint8_t type, uint8_t chan, uint16_t state) {
  SbsEvent e = { type, chan, state };
  if(xQueueSend(eventQueue, &e, 0) != pdTRUE)
    Serial.println("Warning: event queue full!");
}

void mcpTask(void *parameter) {
  Serial.println("MCP task started on core 1");

  SPI.begin(14, 2, 15);   // spi pins of the wt32-eth01 module
  delay(50);
  while(!mcp_init())
    delay(1000);

  EdgeState es;
  memset(&es, 0, sizeof(es));
  uint32_t t0 = millis();
  es.last_active = to_active(mcp.readGPIO());
  for(int i = 0; i < 16; i++)
    es.last_change[i] = t0;
  cur_active = es.last_active;
  queue_event(PKT_STATE, 0, es.last_active);

  attachInterrupt(digitalPinToInterrupt(MCP_INT_PIN), mcp_interrupt_handler, FALLING);
  mcp.clearInterrupts();

  while(true) {
    // wait for the INT line, at most POLL_MS
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(POLL_MS) ? pdMS_TO_TICKS(POLL_MS) : 1);

    uint16_t intf = 0, intcap = 0;
    if(digitalRead(MCP_INT_PIN) == LOW) {
      intf = mcp.readRegister(MCP23S17_INTFA) |
             ((uint16_t)mcp.readRegister(MCP23S17_INTFB) << 8);
      intcap = mcp.readRegister(MCP23S17_INTCAPA) |
               ((uint16_t)mcp.readRegister(MCP23S17_INTCAPB) << 8);
    }
    uint16_t now = mcp.readGPIO();   // also clears the interrupt
    uint16_t before = es.last_active;
    uint16_t edges = edge_update(es, intf, intcap, now, millis());

    for(int ch = 0; ch < 16; ch++)
      if(edges & (1u << ch)) {
        Serial.printf("input %2d active -> request channel %d\n", ch + 1, ch);
        queue_event(PKT_REQ, ch, es.last_active);
      }
    if(es.last_active != before) {
      cur_active = es.last_active;
      queue_event(PKT_STATE, 0, es.last_active);
    }
  }
}

//==============================================================================
// NETWORK TASK (core 0)
//==============================================================================
void send_packet(uint8_t b0, uint8_t b1, uint8_t b2, uint8_t b3) {
  uint8_t p[PKT_SIZE] = { b0, b1, b2, b3, 0, 0, 0, 0 };
  for(int i = 0; i < PKT_SIZE; i++)
    p[i] &= 0x3F;                      // never 0xAA, as on port 7200
  client.write(p, PKT_SIZE);
}

void send_state(uint16_t st) {
  send_packet(PKT_STATE, st & 0x3F, (st >> 6) & 0x3F, (st >> 12) & 0x0F);
}

void connectToEthernet() {
  Serial.println("Starting Ethernet...");
  ETH.begin(ETH_PHY_TYPE, ETH_PHY_ADDR, ETH_PHY_MDC, ETH_PHY_MDIO, ETH_PHY_POWER, ETH_CLK_MODE);

  if(!USE_DHCP) {
    Serial.println("Configuring static IP...");
    if(!ETH.config(local_IP, gateway, subnet, primaryDNS, secondaryDNS))
      Serial.println("Static IP configuration failed!");
  }

  Serial.print("Waiting for Ethernet connection");
  while(!ETH.linkUp()) {
    vTaskDelay(500 / portTICK_PERIOD_MS);
    Serial.print(".");
  }
  Serial.println("\nEthernet connected!");

  if(USE_DHCP) {
    Serial.print("Waiting for DHCP IP");
    while(ETH.localIP() == IPAddress(0, 0, 0, 0)) {
      vTaskDelay(500 / portTICK_PERIOD_MS);
      Serial.print(".");
      digitalWrite(LED_IP, LOW);
    }
    Serial.println();
  }
  Serial.print("IP address: ");
  Serial.println(ETH.localIP());
  digitalWrite(LED_IP, HIGH);
}

void connectToPDP1() {
  Serial.printf("Connecting to PDP-1 at %s:%u\n", pdp1_host, pdp1_port);
  while(!client.connect(pdp1_host, pdp1_port)) {
    Serial.println("Connection failed, retrying...");
    digitalWrite(LED_PDP, LOW);
    vTaskDelay(1000 / portTICK_PERIOD_MS);
  }
  client.setNoDelay(true);             // send every packet at once
  digitalWrite(LED_PDP, HIGH);
  Serial.println("Connected to PDP-1!");

  send_packet(PKT_HELLO, FW_VERSION, 0, 0);
  send_state(cur_active);
  pdp_connected = true;
}

void netTask(void *parameter) {
  Serial.println("Network task started on core 0");
  connectToEthernet();
  connectToPDP1();

  uint8_t counter = 0;
  SbsEvent e;

  while(true) {
    if(!client.connected()) {
      pdp_connected = false;
      digitalWrite(LED_PDP, LOW);
      Serial.println("Disconnected from PDP-1, reconnecting...");
      client.stop();
      // requests while nobody listens are dropped
      xQueueReset(eventQueue);
      connectToPDP1();
      continue;
    }

    // reserved direction PDP-1 -> ESP32: read and ignore
    while(client.available() > 0)
      client.read();

    if(xQueueReceive(eventQueue, &e, 1) == pdTRUE) {
      if(e.type == PKT_REQ) {
        send_packet(PKT_REQ, e.chan & 0x0F, counter, 0);
        counter = (counter + 1) & 0x3F;
      } else {
        send_state(e.state);
      }
    }
  }
}

//==============================================================================
// Setup & Loop
//==============================================================================
void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.printf("\nESP32 PDP-1 SBS16 interface v%d - port %u\n", FW_VERSION, pdp1_port);

  pinMode(LED_PDP, OUTPUT);
  pinMode(LED_IP, OUTPUT);
  digitalWrite(LED_PDP, LOW);
  digitalWrite(LED_IP, LOW);
  pinMode(MCP_INT_PIN, INPUT_PULLUP);

  eventQueue = xQueueCreate(64, sizeof(SbsEvent));
  if(eventQueue == NULL) {
    Serial.println("ERROR: Failed to create queue!");
    while(1) vTaskDelay(1000 / portTICK_PERIOD_MS);
  }

  xTaskCreatePinnedToCore(mcpTask, "MCP_Task", 6000, NULL, 2, &mcpTaskHandle, 1);
  xTaskCreatePinnedToCore(netTask, "Net_Task", 6000, NULL, 1, &netTaskHandle, 0);
}

// serial test commands: "r N" request channel N, "s" show the inputs
void loop() {
  static char line[16];
  static int len = 0;
  while(Serial.available() > 0) {
    char c = Serial.read();
    if(c != '\n' && c != '\r') {
      if(len < (int)sizeof(line) - 1)
        line[len++] = c;
      continue;
    }
    line[len] = 0;
    len = 0;
    if(line[0] == 'r') {
      int ch = atoi(line + 1);
      if(ch >= 0 && ch < 16) {
        Serial.printf("test: request channel %d%s\n", ch,
                      pdp_connected ? "" : " (not connected, dropped)");
        queue_event(PKT_REQ, ch, cur_active);
      }
    } else if(line[0] == 's') {
      uint16_t a = cur_active;
      Serial.print("active inputs:");
      for(int ch = 0; ch < 16; ch++)
        if(a & (1u << ch))
          Serial.printf(" %d(ch %d)", ch + 1, ch);
      Serial.println(a ? "" : " none");
      Serial.printf("PDP-1 %sconnected\n", pdp_connected ? "" : "not ");
    }
  }
  vTaskDelay(20 / portTICK_PERIOD_MS);
}
