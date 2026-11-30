#include <iot_board.h>
#include <BLEDevice.h>

#define SERVICE_UUID "70cb215d-b1a7-4963-90c4-5ad3a70caf0c"

// One characteristic for each configuration parameter
#define MASTER_UUID       "41cf179f-f164-494b-9225-55daf6f574a4"
#define ColorOffset_UUID    "98ac8717-565f-4356-bb76-82fbc390f509"

#define MAX_NODES 4
#define HEARTBEAT_INTERVAL 500  //the boards will send Hello_packet every 500ms
#define NODE_TIMEOUT       5000  //timeout used to eventually remove a board (if dead) 

/**
 * Configuration variables:
 * channel   : 802.15.4 channel, possible values 15-20-25-26
 * PAN_ID    : id of the private ZigBee network, necessary for communication
 * MY_ID     : id of the device inside the ZigBee PAN
 * connected : whether or not the device is connected to the BLE PAN
 * master    : whether or not the device is the master
 * ColorOffset : start color of the specific board
 */

uint16_t channel = 15;
uint16_t PAN_ID = 0x6769;
uint16_t MY_ID = 0x1719;  //16,17,18,19
volatile bool connected = false;
volatile bool master = false;
volatile bool ColorOffset = false;  //decides with what colour a node have to start
volatile bool isIdle = true;

volatile bool isStart = false;  //when is true the trafficLights will start to work

                                    //0                     1
volatile bool received = false, isHelloPacket = false;
uint8_t pktType = 0;
volatile unsigned long receivedTimeToStart = 0;

volatile bool waitingToStart = false; //is the master ready to start?
unsigned long startSyncTimestamp = 0;
unsigned long startWaitDuration = 0;

volatile bool tlInitialized = false;

struct PeerNode {
  uint16_t addr;
  unsigned long lastSeen; // Timestamp millis() from last HELLO
  bool active;
};

PeerNode nodes[MAX_NODES];  //by default all is set at 0 by the compiler

struct StartMessage{

  bool start;
  unsigned long timeToStart;

};

static enum{
  HELLO_PKT = 0,
  START_PKT = 1
}PacketType;

static enum{
  TL_GREEN = 0,
  TL_YELLOW = 1,
  TL_RED = 2
}TrafficLed;


static void applyZigbeeConfig() {            //ZigBee setup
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

void trafficLights() {
  static uint8_t phase = 0;
  static unsigned long lastSwitch = 0;

  // Durata delle 4 fasi: 3s Verde, 1s Giallo, 3s Rosso, 1s Rosso (mentre l'altro ha il giallo)
  const unsigned long phaseDurations[4] = {3000, 1000, 3000, 1000};

  // All'avvio sincronizzato imposta la fase iniziale in base a ColorOffset:
  // true  -> parte dalla Fase 0 (Verde)
  // false -> parte dalla Fase 2 (Rosso)
  if (!tlInitialized) {
    phase = ColorOffset ? 0 : 2;
    lastSwitch = millis();
    tlInitialized = true;
  } else if (millis() - lastSwitch >= phaseDurations[phase]) {
    lastSwitch = millis();
    phase = (phase + 1) % 4;
  }

  // Aggiorna i LED in base alla fase corrente[cite: 15]
  switch (phase) {
    case 0: // VERDE (3 secondi)
      digitalWrite(LED_GREEN, HIGH);
      digitalWrite(LED_YELLOW, LOW);
      digitalWrite(LED_RED, LOW);
      break;

    case 1: // GIALLO (1 secondo)
      digitalWrite(LED_GREEN, LOW);   // Metti HIGH se vuoi Verde+Giallo insieme[cite: 2]
      digitalWrite(LED_YELLOW, HIGH);
      digitalWrite(LED_RED, LOW);
      break;

    case 2: // ROSSO - prima parte (3 secondi)
    case 3: // ROSSO - seconda parte (1 secondo, mentre l'altra coppia ha il giallo)
      digitalWrite(LED_GREEN, LOW);
      digitalWrite(LED_YELLOW, LOW);
      digitalWrite(LED_RED, HIGH);
      break;
  }
}


static void drawDisplay() {
  if(connected){
    display->clearDisplay();
    display->setCursor(0,0);
    display->printf("Connected with BLE!\n");
    display->printf("CH: %d\n", channel);
    display->printf("PAN: 0x%04X\n", PAN_ID);
    display->printf("MY_ID: 0x%04X\n", MY_ID);
    display->printf("Master: %s\n", master ? "true" : "false");
    display->printf("ColorOffset: %s\n", ColorOffset ? "true" : "false");
    display->display();

  }else{
    display->clearDisplay();
    display->setCursor(0,0);
    display->printf("NotConnected with BLE\n");
    display->printf("CH: %d\n", channel);
    display->printf("PAN: 0x%04X\n", PAN_ID);
    display->printf("MY_ID: 0x%04X\n", MY_ID);
    display->printf("Master: %s\n", master ? "true" : "false");
    display->display();    
  }
}

volatile bool isSendingCountdown = false;
uint8_t countdownSentCount = 0; //how many start packet have to send (5)
unsigned long lastCountdownStep = 0;

void triggerStartCountdown() {
  if(!master){ 
    return;
  }
  isSendingCountdown = true;
  countdownSentCount = 0;

  unsigned long now = millis();
  waitingToStart = true;
  startSyncTimestamp = now;
  startWaitDuration = 500;
  lastCountdownStep = now - 50; // Forza l'invio immediato del primo pacchetto (500) al primo giro di loop!

}

void sendStartPacket() {   //enters only when isIdle is false
  if(!isSendingCountdown){
    return;
  }

  unsigned long now = millis();
  if(now - lastCountdownStep >= 50) { //send the packet every 50 ms
    lastCountdownStep = now;


    StartMessage str;
    str.start = true;
    str.timeToStart = 500 - (countdownSentCount * 50); // 500, 450, 400, 350, 300

    zigbee->startPacket();
    zigbee->write((uint8_t)START_PKT);
    zigbee->writeBytes((uint8_t*)&str, sizeof(StartMessage));
    zigbee->sendPacket(0xFFFF, false);

    countdownSentCount++;
    if(countdownSentCount >= 5) {
      isSendingCountdown = false;
    }
  }
}


void updateNodeHeartbeat(uint16_t addr) {
  if (addr == 0 || addr == 0xFFFF || addr == MY_ID) return;
  
  unsigned long now = millis();
  int freeSlot = -1;
  
  for (int i = 0; i < MAX_NODES; i++) {
    if (nodes[i].active) {
      if (nodes[i].addr == addr) {
        nodes[i].lastSeen = now; //already known node: reset the timer
        return;
      }
    } else if (freeSlot == -1) {
      freeSlot = i; //stores the first free slot
    }
  }
  
  //if not in the list, new node added
  if (freeSlot != -1) {
    nodes[freeSlot].addr = addr;
    nodes[freeSlot].lastSeen = now;
    nodes[freeSlot].active = true;
  }
  
  uint8_t activeCounter = 0;          //counter for active nodes
  for (int i = 0; i < MAX_NODES; i++) {
    if (nodes[i].active) {
      activeCounter++;
    }
  }

    // Entra qui SOLO nell'istante in cui il 4° peer completa l'array!
  if (activeCounter == MAX_NODES && isIdle) {
    isIdle = false;
    digitalWrite(LED_YELLOW, LOW);

    if (master) {
      triggerStartCountdown(); // Avvia la raffica dei 5 pacchetti (500..300)
    }
  }
  
}

void pruneDeadNodes() {       //remove dead nodes from the array
  unsigned long now = millis();
  //start at i = 1 because nodes[0] is this board
  for (int i = 1; i < MAX_NODES; i++) {
    if (nodes[i].active && (now - nodes[i].lastSeen > NODE_TIMEOUT)) {  //the node is not active
      nodes[i].active = false;
      nodes[i].addr = 0;
      isIdle = true;
    } 
  }
}

void onZigbeeReceive(rx_info_t *packet) {
  uint16_t senderAddr = packet->src_addr;
  uint8_t pktType = zigbee->read();

  if (pktType == HELLO_PKT) {
    updateNodeHeartbeat(senderAddr);
  } 
  else if (pktType == START_PKT) {

    StartMessage msg;
    zigbee->readBytes((uint8_t*)&msg, sizeof(StartMessage));  //read the payload (remaining time before start)

    if (!waitingToStart && !isStart) {
      waitingToStart = true;
      startSyncTimestamp = millis();
      startWaitDuration = msg.timeToStart;
    }  
  }else{
    return;
  }
}

void sendHelloPacket(){

  zigbee->startPacket();
  zigbee->write((uint8_t)HELLO_PKT);  //writes uint8_t 0
  zigbee->sendPacket(0xFFFF, false);  //false means that we do not want ACK 

}

class MasterCallbacks : public BLECharacteristicCallbacks { 

  void onWrite(BLECharacteristic *c) {  //function to deciding who is the master and who is the slave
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
    applyZigbeeConfig();  //appling master to the ZigBee setup
    
    if (master && !isIdle) {
      triggerStartCountdown();
    }
  }
};

class ColorOffsetCallbacks : public BLECharacteristicCallbacks {

  void onWrite(BLECharacteristic *c) {  //function to deciding who have to start green or red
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

class ServerCallbacks : public BLEServerCallbacks{

  void onConnect(BLEServer *s){
    connected = true;
  }

  void onDisconnect(BLEServer *s){
    connected = false;
    BLEDevice::startAdvertising();
  }


};

void setup(){

  IoTBoard::init_serial();
  IoTBoard::init_buttons();
  IoTBoard::init_display();
  IoTBoard::init_leds();

  IoTBoard::init_spi();
  if(IoTBoard::init_zigbee()){
    display->clearDisplay();
    display->setCursor(0,0);
    display->println("ZIGBEE OK");
    display->display();
    Serial.printf("ZigBee OK\n");
  }

  applyZigbeeConfig();

  BLEDevice::init("TF-orange");  //blue, black, white, orange
  BLEServer *server = BLEDevice::createServer();
  server->setCallbacks(new ServerCallbacks());
  BLEService *svc = server->createService(SERVICE_UUID);

  BLECharacteristic *masterCharacteristic = svc->createCharacteristic(MASTER_UUID,
    BLECharacteristic::PROPERTY_READ |
    BLECharacteristic::PROPERTY_WRITE);
  masterCharacteristic->setValue(master ? "master" : "slave");
  masterCharacteristic->setCallbacks(new MasterCallbacks());

  BLECharacteristic *ColorOffsetCharacteristic = svc->createCharacteristic(ColorOffset_UUID,
    BLECharacteristic::PROPERTY_READ |
    BLECharacteristic::PROPERTY_WRITE);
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


void loop(){

  sendStartPacket();

  if(isStart){
    trafficLights();
  }

  if (waitingToStart && (millis() - startSyncTimestamp >= startWaitDuration)) {
    waitingToStart = false;
    isStart = true; // Ora master e tutti e 3 gli slave partono nello stesso millisecondo!
  }

  if(IoTBoard::runEvery(1000,1)){ //de-active dead nodes check every second
    pruneDeadNodes();
  }

  if(isIdle){
    if(IoTBoard::runEvery(500,2)){
      digitalWrite(LED_YELLOW, !digitalRead(LED_YELLOW));  
    }
    isStart = false;
    waitingToStart = false;
    tlInitialized = false;
    digitalWrite(LED_GREEN, LOW);
    digitalWrite(LED_RED, LOW);
  }

  if(IoTBoard::runEvery(500 + random(0, 150),3)){ //random jitter to avoid collisions
    sendHelloPacket();  
  }

  if(IoTBoard::runEvery(500,4)){
    drawDisplay();
  }  
    



}
