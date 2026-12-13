#include <Arduino.h>
#include <NimBLEDevice.h>


//settings
static const char* DEVICE_NAME = "Keychain Buddy";

//apple media service (AMS) on the iphone. 
static NimBLEUUID AMS_SERVICE_UUID("89D3502B-0F36-433A-8EF4-C502AD55F8DC");

const int LED_PIN = LED_BUILTIN;

//shared state
volatile bool phoneConnected = false;
volatile bool phonePaired = false;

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
      } else {
        Serial.println("Pairing failed.");
        }
    }
    void onDisconnect(NimBLEServer* server, NimBLEConnInfo& connInfo, int reason) override {
    phoneConnected = false;
    phonePaired = false;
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
  updateLed();

  if (Serial.available() > 0) {
    char c = Serial.read();
    if (c == 'c') {
      NimBLEDevice::deleteAllBonds();
      Serial.println("Cleared all saved pairings.");
    }
  }
}