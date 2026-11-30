#include <iot_board.h>
#include <BLEDevice.h>

#define SERVICE_UUID "70cb215d-b1a7-4963-90c4-5ad3a70caf0c"

// One characteristic for each configuration parameter
#define MASTER_UUID      "41cf179f-f164-494b-9225-55daf6f574a4"
#define ColorOffset_UUID "98ac8717-565f-4356-bb76-82fbc390f509"

#define MAX_NODES          4
#define HEARTBEAT_INTERVAL 500   // Interval between HELLO packets in milliseconds
#define NODE_TIMEOUT       5000  // Remove peers after this many milliseconds without a HELLO

/**
 * Configuration variables:
 * channel     : 802.15.4 channel (15, 20, 25, or 26)
 * PAN_ID      : ID of the private ZigBee network
 * MY_ID       : ID of the device inside the ZigBee PAN
 * connected   : whether a BLE client is connected
 * master      : whether this device is the master
 * ColorOffset : initial light color of this board
 */

uint16_t channel = 15;
uint16_t PAN_ID = 0x6769;
uint16_t MY_ID = 0x1716;  // 16, 17, 18, 19
volatile bool connected = false;
volatile bool master = false;
volatile bool ColorOffset = false;  // Selects the node's initial light color

volatile bool isIdle = true;    // Enables the state of error
volatile bool isStart = false;  // Enables the traffic light cycle

volatile bool waitingToStart = false;  // A synchronized start is pending
unsigned long startSyncTimestamp = 0;
unsigned long startWaitDuration = 0;

volatile bool isSendingCountdown = false;
uint8_t countdownSentCount = 0;  // Number of START packets sent in the current burst (we send 9 packets)
unsigned long lastCountdownStep = 0;

volatile bool tlInitialized = false;

struct PeerNode { // Struct that represents a single node and its state
  uint16_t addr;
  unsigned long lastSeen;  // millis() timestamp of the last HELLO
  bool active;
};

PeerNode nodes[MAX_NODES];  // Zero-initialized at startup

// The START payload is sent using this struct's byte layout.
struct StartMessage {
  unsigned long timeToStart;
};

static enum {
  HELLO_PKT = 0,
  START_PKT = 1
} PacketType;

static void applyZigbeeConfig() {  // Apply the ZigBee network settings
  if (!zigbee) {
    return;
  }

  zigbee->setAddress(MY_ID);
  zigbee->setPanId(PAN_ID);
  zigbee->setChannel(channel);
  zigbee->setCoordinator(master);

  Serial.printf("ZigBee: CH=%d PAN_ID=0x%04X MY_ID=0x%04X coordinator=%s\n",
                channel, PAN_ID, MY_ID, master ? "true" : "false");
}

void triggerStartCountdown() {  // Runned only by the master
  if (!master) {
    return;
  }
  isSendingCountdown = true;
  countdownSentCount = 0;

  unsigned long now = millis();
  waitingToStart = true;
  startSyncTimestamp = now;
  startWaitDuration = 500;
  lastCountdownStep = now - 50;  // Send the first START packet on the next loop iteration.
}

void sendStartPacket() {      // Runned only by the master
  if (!isSendingCountdown) {
    return;
  }

  unsigned long now = millis();
  if (now - lastCountdownStep >= 50) {  // Space START packets 50 ms apart.
    lastCountdownStep = now;

    StartMessage str;
    str.timeToStart = 500 - (countdownSentCount * 50);  // Remaining delay: 500, 450, 400, 350, 300 ms

    zigbee->startPacket();
    zigbee->write((uint8_t)START_PKT);
    zigbee->writeBytes((uint8_t *)&str, sizeof(StartMessage));
    zigbee->sendPacket(0xFFFF, false);

    countdownSentCount++;
    if (countdownSentCount >= 9) {    //we send 9 start packets
      isSendingCountdown = false;
    }
  }
}

void sendHelloPacket() {  // Function runned by all the nodes
  zigbee->startPacket();
  zigbee->write((uint8_t)HELLO_PKT);  // Write uint8_t message (hello packet)
  zigbee->sendPacket(0xFFFF, false);  // Broadcast, false means that we do not want an ACK.
}

void updateNodeHeartbeat(uint16_t addr) {   // Function runned by all the nodes
  if (addr == 0 || addr == 0xFFFF || addr == MY_ID) {
    return;
  }

  unsigned long now = millis();
  int freeSlot = -1;

  for (int i = 0; i < MAX_NODES; i++) {
    if (nodes[i].active) {
      if (nodes[i].addr == addr) {
        nodes[i].lastSeen = now;  // Refresh the known peer's timeout.
        return;
      }
    } else if (freeSlot == -1) {
      freeSlot = i;  // Remember the first free slot.
    }
  }

  // Add the new peer if there is space.
  if (freeSlot != -1) {
    nodes[freeSlot].addr = addr;
    nodes[freeSlot].lastSeen = now;
    nodes[freeSlot].active = true;
  }

  // Count active nodes, including this board in slot 0.
  uint8_t activeCounter = 0;
  for (int i = 0; i < MAX_NODES; i++) {
    if (nodes[i].active) {
      activeCounter++;
    }
  }

  // Leave idle mode when the last available node slot is filled.
  if (activeCounter == MAX_NODES && isIdle) {
    isIdle = false;
    digitalWrite(LED_YELLOW, LOW);

    if (master) {
      triggerStartCountdown();  //only the master will start the sequence to send start packets
    }
  }
}

void pruneDeadNodes() {  // Expire peers that stopped sending hello packets. Function runned by all the nodes
  unsigned long now = millis();
  // Slot 0 is reserved for this board.
  for (int i = 1; i < MAX_NODES; i++) {
    if (nodes[i].active && (now - nodes[i].lastSeen > NODE_TIMEOUT)) {
      nodes[i].active = false;
      nodes[i].addr = 0;
      isIdle = true;    // Enable error state if a node is dead
    }
  }
}

void onZigbeeReceive(rx_info_t *packet) {
  uint16_t senderAddr = packet->src_addr;
  uint8_t pktType = zigbee->read(); // Read consume the first byte to understand the type of the message

  if (pktType == HELLO_PKT) {
    updateNodeHeartbeat(senderAddr);
  } else if (pktType == START_PKT) {
    StartMessage msg;
    zigbee->readBytes((uint8_t *)&msg, sizeof(StartMessage));  // Read the remaining time before start.

    // Schedule the start from the first accepted START packet in the burst.
    if (!waitingToStart && !isStart) {
      waitingToStart = true;
      startSyncTimestamp = millis();
      startWaitDuration = msg.timeToStart;
    }
  } else {
    return;
  }
}

void trafficLights() {
  static uint8_t phase = 0;
  static unsigned long lastSwitch = 0;

  const unsigned long phaseDurations[4] = {3000, 1000, 3000, 1000}; // Green,yellow,red,red

  // ColorOffset selects green or red at the start.
  if (!tlInitialized) {
    phase = ColorOffset ? 0 : 2;
    lastSwitch = millis();
    tlInitialized = true;
  } else if (millis() - lastSwitch >= phaseDurations[phase]) {
    lastSwitch = millis();
    phase = (phase + 1) % 4;
  }

  switch (phase) {
    case 0:  // Green
      digitalWrite(LED_GREEN, HIGH);
      digitalWrite(LED_YELLOW, LOW);
      digitalWrite(LED_RED, LOW);
      break;

    case 1:  // Yellow
      digitalWrite(LED_GREEN, LOW);
      digitalWrite(LED_YELLOW, HIGH);
      digitalWrite(LED_RED, LOW);
      break;

    case 2:  // Red while the other pair is green
    case 3:  // Stay red while the other pair is yellow
      digitalWrite(LED_GREEN, LOW);
      digitalWrite(LED_YELLOW, LOW);
      digitalWrite(LED_RED, HIGH);
      break;
  }
}

static void drawDisplay() {
  if (connected) {
    display->clearDisplay();
    display->setCursor(0, 0);
    display->printf("Connected with BLE!\n");
    display->printf("CH: %d\n", channel);
    display->printf("PAN: 0x%04X\n", PAN_ID);
    display->printf("MY_ID: 0x%04X\n", MY_ID);
    display->printf("Master: %s\n", master ? "true" : "false");
    display->printf("ColorOffset: %s\n", ColorOffset ? "true" : "false");
    display->display();
  } else {
    display->clearDisplay();
    display->setCursor(0, 0);
    display->printf("NotConnected with BLE\n");
    display->printf("CH: %d\n", channel);
    display->printf("PAN: 0x%04X\n", PAN_ID);
    display->printf("MY_ID: 0x%04X\n", MY_ID);
    display->printf("Master: %s\n", master ? "true" : "false");
    display->display();
  }
}

class MasterCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic *c) {  // Set the node's role.
    String v = c->getValue();
    v.trim();
    v.toLowerCase();

    if (v == "master" || v == "true" || v == "1" || v == "on") {
      master = true;
    } else if (v == "slave" || v == "false" || v == "0" || v == "off") {
      master = false;
    } else {
      return;
    }

    c->setValue(master ? "master" : "slave");
    applyZigbeeConfig();  // Apply the new role to the ZigBee configuration.

    if (master && !isIdle) {
      triggerStartCountdown();
    }
  }
};

class ColorOffsetCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic *c) {  // Select green or red for the first phase.
    String v = c->getValue();
    v.trim();
    v.toLowerCase();

    if (v == "true" || v == "1" || v == "on" || v == "green") {
      ColorOffset = true;
    } else if (v == "false" || v == "0" || v == "off" || v == "red") {
      ColorOffset = false;
    } else {
      return;
    }

    c->setValue(ColorOffset ? "true" : "false");
  }
};

class ServerCallbacks : public BLEServerCallbacks {
  void onConnect(BLEServer *s) {
    connected = true;
  }

  void onDisconnect(BLEServer *s) {
    connected = false;
    BLEDevice::startAdvertising();
  }
};

void setup() {
  IoTBoard::init_serial();
  IoTBoard::init_buttons();
  IoTBoard::init_display();
  IoTBoard::init_leds();

  IoTBoard::init_spi();
  if (IoTBoard::init_zigbee()) {
    display->clearDisplay();
    display->setCursor(0, 0);
    display->println("ZIGBEE OK");
    display->display();
    Serial.printf("ZigBee OK\n");
  }

  applyZigbeeConfig();

  BLEDevice::init("TF-white");  // blue, black, white, orange
  BLEServer *server = BLEDevice::createServer();
  server->setCallbacks(new ServerCallbacks());
  BLEService *svc = server->createService(SERVICE_UUID);

  BLECharacteristic *masterCharacteristic = svc->createCharacteristic(
      MASTER_UUID, BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_WRITE);
  masterCharacteristic->setValue(master ? "master" : "slave");
  masterCharacteristic->setCallbacks(new MasterCallbacks());

  BLECharacteristic *ColorOffsetCharacteristic = svc->createCharacteristic(
      ColorOffset_UUID, BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_WRITE);
  ColorOffsetCharacteristic->setValue(ColorOffset ? "true" : "false");
  ColorOffsetCharacteristic->setCallbacks(new ColorOffsetCallbacks());

  svc->start();
  server->start();

  BLEAdvertising *adv = BLEDevice::getAdvertising();
  adv->addServiceUUID(SERVICE_UUID);
  adv->setScanResponse(true);
  BLEDevice::startAdvertising();

  zigbee->onReceiveCallback(onZigbeeReceive);

  nodes[0].addr = MY_ID;
  nodes[0].lastSeen = millis();
  nodes[0].active = true;
}

void loop() {
  sendStartPacket();

  if (isStart) {
    trafficLights();
  }

  if (waitingToStart && millis() - startSyncTimestamp >= startWaitDuration) {
    waitingToStart = false;

    if (!isIdle) {
      tlInitialized = false;
      isStart = true;
    }
  }

  if (IoTBoard::runEvery(1000, 1)) {  // Check for expired peers once a second.
    pruneDeadNodes();
  }

  // Blink yellow every 500 ms and reset the traffic light cycle while waiting for peers.
  if (isIdle) {
    if (IoTBoard::runEvery(500, 2)) {
      digitalWrite(LED_YELLOW, !digitalRead(LED_YELLOW));
    }
    isStart = false;
    //waitingToStart = false;
    tlInitialized = false;
    digitalWrite(LED_GREEN, LOW);
    digitalWrite(LED_RED, LOW);
  }

  if (IoTBoard::runEvery(HEARTBEAT_INTERVAL + random(0, 150), 3)) {  // Add jitter to reduce collisions.
    sendHelloPacket();
  }

  if (IoTBoard::runEvery(500, 4)) {
    drawDisplay();
  }
}
