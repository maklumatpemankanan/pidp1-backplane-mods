#include <ETH.h>
#include <WiFi.h>      
#include <Arduino.h>
#include <SPI.h>
#include <MCP23S17.h> //my own library

/*
***************************************************************
*                   IOT BACKPLANE FOR PIDP1   v1e             *
***************************************************************

This is the firmware v1e for the IOT-Backplane for the pidp1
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
  //portB 2-7 programflags,1 io_select, 0 ack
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
      
      if(is_control){
        //process control bits  
        uint8_t control_bits = packet.data[1];
    
        if(control_bits & 0x01) {  
            // ACK-signal 
            mcp2.digitalWrite(8, HIGH);
            delayMicroseconds(20);
            mcp2.digitalWrite(8, LOW);
        }
  
        
      }
      else{ 
        if(is_output){  //read_io-select-pin
          //output device 
          handleOutputDevice_Core1(device_id, packet.data);  
          set_address(device_id, 1);  //activate device cs-pin
          delayMicroseconds(20);  // short wait for device to catch the data
          set_address(device_id, 0);  //after all operation, deactivate cs-pin
        }
        else
        {
          //input device 
          set_address(device_id, 1);  //activate device cs-pin
          handleInputDevice_Core1(device_id, packet.data);
          set_address(device_id, 0);  //after all operation, deactivate cs-pin
        }
      }
    }
    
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

void handleInputDevice_Core1(uint8_t device_id, uint8_t* packet_data) {
  // Read device value
  uint32_t io_value = read_io_value();  // Jetzt tatsächlich von Pins lesen!

  // Response-Paket erstellen
  PacketData response;
  memset(response.data, 0, PACKET_SIZE);
  
  // Byte 0: Device ID | Direction (input)
  response.data[0] = device_id & 0x3F;
  
  // Bytes 1-3: IO value (18 bits)
  response.data[1] = (io_value >> 12) & 0x3F;
  response.data[2] = (io_value >> 6) & 0x3F;
  response.data[3] = io_value & 0x3F;
  
  // Bytes 4-7: Reserved
  response.data[4] = 0;
  response.data[5] = 0;
  response.data[6] = 0;
  response.data[7] = 0;
  
  response.needsResponse = true;
  
  // An Ethernet-Task senden
  xQueueSend(responseQueue, &response, portMAX_DELAY);
  
}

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
