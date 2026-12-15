#include <Arduino.h>
#include <NimBLEDevice.h>


//settings
static const char* DEVICE_NAME = "Keychain Buddy";

//apple media service (AMS) on the iphone. 
static NimBLEUUID AMS_SERVICE_UUID("89D3502B-0F36-433A-8EF4-C502AD55F8DC");
static NimBLEUUID AMS_ENTITY_UPDATE_UUID("2F7CABCE-808D-411F-9A0C-BB92BA96C102");

//entity ids which thing the update is about 
const uint8_t ENTITY_PLAYER = 0;
const uint8_t ENTITY_TRACK = 2;

//attribute ids for the player entity
const uint8_t PLAYER_NAME = 0; // app name 
const uint8_t PLAYER_PLAYBACK_INFO = 1; // state


//attribute ids for the track entity
const uint8_t TRACK_ARTIST = 0;
const uint8_t TRACK_TITLE = 2;

const uint8_t FLAG_TRUNCATED = 0x01;

const int LED_PIN = LED_BUILTIN;

//shared state
volatile bool phoneConnected = false;
volatile bool phonePaired = false;

volatile bool amsSetupNeeded = false;
volatile uint16_t phoneConnHandle = 0;

// Runs on the Bluetooth task each time the iPhone sends an AMS update.
// Packet layout: [entity ID][attribute ID][flags][value text...]
void onEntityUpdate(NimBLERemoteCharacteristic* characteristic, uint8_t* data, size_t length, bool isNotify) {
  if (length < 3) {
    return;   // too short to hold the 3-byte header
  }

  uint8_t entity    = data[0];
  uint8_t attribute = data[1];
  uint8_t flags     = data[2];

  std::string value(reinterpret_cast<const char*>(data + 3), length - 3);
  if (flags & FLAG_TRUNCATED) {
    value += "...";
  }
  if (value.empty()) {
    value = "(none)";
  }

  if (entity == ENTITY_TRACK && attribute == TRACK_TITLE) {
    Serial.printf("Title:  %s\n", value.c_str());
  } else if (entity == ENTITY_TRACK && attribute == TRACK_ARTIST) {
    Serial.printf("Artist: %s\n", value.c_str());
  } else if (entity == ENTITY_PLAYER && attribute == PLAYER_NAME) {
    Serial.printf("App:    %s\n", value.c_str());
  } else if (entity == ENTITY_PLAYER && attribute == PLAYER_PLAYBACK_INFO) {
    // The first character is the playback state
    const char* state = "unknown";
    switch (value[0]) {
      case '0': state = "paused"; break;
      case '1': state = "playing"; break;
      case '2': state = "rewinding"; break;
      case '3': state = "fast-forwarding"; break;
    }
    Serial.printf("State:  %s\n", state);
  }
}


//reacting to bluetooth events

class ServerCallbacks : public NimBLEServerCallbacks {
  public:
    void onConnect(NimBLEServer* server, NimBLEConnInfo& connInfo) override{
      phoneConnected = true;
      Serial.printf("Connected to %s\n", connInfo.getAddress().toString().c_str());

      // Ask the iPhone to pair (encrypt the link). The result arrives in onAuthenticationComplete.
      NimBLEDevice::startSecurity(connInfo.getConnHandle());
    }

    void onAuthenticationComplete(NimBLEConnInfo& connInfo) override {
      phonePaired = connInfo.isEncrypted();
      if (phonePaired) {
        Serial.printf("Paired! bonded=%s\n", connInfo.isBonded() ? "yes" : "no");
        phoneConnHandle = connInfo.getConnHandle();
        amsSetupNeeded = true;   // loop() will look for the music service
      } else {
        Serial.println("Pairing failed.");
        }
    }
    void onDisconnect(NimBLEServer* server, NimBLEConnInfo& connInfo, int reason) override {
      phoneConnected = false;
      phonePaired = false;
      amsSetupNeeded = false;

      Serial.printf("Disconnected (reason 0x%03X). Advertising again.\n", reason);
  }
};

static ServerCallbacks serverCallbacks;

const uint8_t ADV_FLAGS = 0x06;            // 0x02 "discoverable" + 0x04 "BLE only, no classic Bluetooth"
const uint8_t AD_TYPE_SOLICIT_128 = 0x15;  // field type: "I'm looking for these 128-bit services"

void startAdvertising(NimBLEServer* server) {
  NimBLEAdvertising* adv = server->getAdvertising();

  // Main packet: flags + "I'm looking for Apple's music service"
  NimBLEAdvertisementData advData;
  advData.setFlags(ADV_FLAGS);

  uint8_t field[18];
  field[0] = 17;                                       // length of the rest: 1 type byte + 16 UUID bytes
  field[1] = AD_TYPE_SOLICIT_128;
  memcpy(&field[2], AMS_SERVICE_UUID.getValue(), 16);  // the UUID's 16 raw bytes
  advData.addData(field, sizeof(field));

  // Scan response: the name, sent when the phone asks for more info
  NimBLEAdvertisementData scanData;
  scanData.setName(DEVICE_NAME);

  adv->enableScanResponse(true);
  adv->setAdvertisementData(advData);
  adv->setScanResponseData(scanData);
  adv->start();
}

// Runs from loop(), never from a callback: these calls wait for the iPhone's replies.
bool setupAms() {
  NimBLEServer* server = NimBLEDevice::getServer();
  NimBLEClient* client = server->getClient(phoneConnHandle);
  if (client == nullptr) {
    Serial.println("Couldn't get a client for this connection.");
    return false;
  }
  Serial.printf("Looking for Apple Media Service (MTU %u)...\n", client->getMTU());

  NimBLERemoteService* ams = client->getService(AMS_SERVICE_UUID);
  if (ams == nullptr) {
    Serial.println("Apple Media Service not found.");
    return false;
  }

  NimBLERemoteCharacteristic* entityUpdate = ams->getCharacteristic(AMS_ENTITY_UPDATE_UUID);
  if (entityUpdate == nullptr) {
    Serial.println("Entity Update characteristic not found.");
    return false;
  }

  // Step 1: turn on notifications, and name the function that handles them
  if (!entityUpdate->subscribe(true, onEntityUpdate)) {
    Serial.println("Couldn't subscribe.");
    return false;
  }

  // Step 2: tell the iPhone what we want, one entity per write
  const uint8_t trackRequest[]  = {ENTITY_TRACK, TRACK_ARTIST, TRACK_TITLE};
  const uint8_t playerRequest[] = {ENTITY_PLAYER, PLAYER_NAME, PLAYER_PLAYBACK_INFO};
  if (!entityUpdate->writeValue(trackRequest, sizeof(trackRequest), true) ||
      !entityUpdate->writeValue(playerRequest, sizeof(playerRequest), true)) {
    Serial.println("Couldn't register for updates.");
    return false;
  }

  Serial.println("Subscribed to music updates. Play something on your iPhone!");
  return true;
}



//setup 
void setup() {
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, HIGH);

  Serial.begin(115200);
  unsigned long start = millis();
  while (!Serial && millis() - start < 3000) {
    delay(10);
  }
  Serial.println("Keychain Buddy: lesson 2 (advertise + pair)");

  NimBLEDevice::init(DEVICE_NAME);
  NimBLEDevice::setSecurityAuth(true, false, true);          // bonding, no MITM, secure connections
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);  // no screen or buttons (yet)

  NimBLEServer* server = NimBLEDevice::createServer();
  server->setCallbacks(&serverCallbacks, false);
  server->advertiseOnDisconnect(true);

  startAdvertising(server);
  Serial.printf("Advertising as \"%s\". Saved pairings: %d\n", DEVICE_NAME, NimBLEDevice::getNumBonds());
  Serial.println("Press c in the monitor to clear saved pairings.");
}




//loop with status light
unsigned long lastToggleMs = 0;
bool ledOn = false;

void updateLed() {
  if (phonePaired) {                 // paired: solid on
    digitalWrite(LED_PIN, LOW);
    ledOn = true;
    return;
  }
  // waiting: slow blink. Connected but not paired yet: fast blink.
  unsigned long interval = phoneConnected ? 100 : 500;
  unsigned long now = millis();
  if (now - lastToggleMs >= interval) {
    lastToggleMs = now;
    ledOn = !ledOn;
    digitalWrite(LED_PIN, ledOn ? LOW : HIGH);
  }
}

void loop() {

  if (amsSetupNeeded) {
    amsSetupNeeded = false;
    setupAms();
  }
  updateLed();

  if (Serial.available() > 0) {
    char c = Serial.read();
    if (c == 'c') {
      NimBLEDevice::deleteAllBonds();
      Serial.println("Cleared all saved pairings.");
    }
  }
}