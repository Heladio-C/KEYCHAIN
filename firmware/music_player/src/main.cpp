//lesson 1.1 prove that the toolchain works 


#include <Arduino.h>
#include <NimBLEDevice.h>


//pins and timing

static const uint8_t PIN_BUTTON_BOOT = 0; // boot held during reset = download mode
static const uint8_t PIN_BUTTON_KEY = 14; //key

static const uint32_t DEBOUNCE_MS = 25;

//how long setup() shoud wait for serial monitor before carrying on w/o it 
static const uint32_t SERIAL_WAIT_MS = 3000;

static const char* DEVICE_NAME = "Keychain Buddy 2";


//ams (apple media servcie)
static NimBLEUUID AMS_SERVICE_UUID("89D3502B-0F36-433A-8EF4-C502AD55F8DC");

//advertisement each fied in the packet is length type data 
static const uint8_t ADV_FLAGS = 0x06;            // 0x02 discoverable + 0x04 BLE only (no classic Bluetooth)
static const uint8_t AD_TYPE_SOLICIT_128 = 0x15;


enum class ButtonEvent : uint8_t {
    None, 
    Pressed,
    Released,
};

struct Button {
    const char* name;
    uint8_t pin;
    bool isDown;
    uint32_t lastChangeMs;
    uint32_t pressedAtMs;
};

static Button bootButton = {"BOOT", PIN_BUTTON_BOOT, false, 0, 0};
static Button keyButton = {"KEY", PIN_BUTTON_KEY, false, 0, 0};

//setup button 

void setupButton(Button& button){
    pinMode(button.pin, INPUT_PULLUP);
}


//reads button once and says whether it was pressed or released
ButtonEvent updateButton(Button& button, uint32_t nowMs){
    bool rawDown = (digitalRead(button.pin) == LOW);

    if(rawDown == button.isDown){
        return ButtonEvent::None;
    }

    if(nowMs - button.lastChangeMs < DEBOUNCE_MS){
        return ButtonEvent::None;
    }

    //real change 
    button.isDown = rawDown;
    button.lastChangeMs = nowMs;

    if(button.isDown){
        button.pressedAtMs = nowMs;
        return ButtonEvent::Pressed;
    }

    return ButtonEvent::Released;

}

//prints a line for a button event, prints nothing for none event 


void printButtonEvent(const Button& button, ButtonEvent event, uint32_t nowMs){

    if(event == ButtonEvent::Pressed){
        Serial.printf("%-4s down\n", button.name);
    } else if (event == ButtonEvent::Released){
        unsigned long heldMs = nowMs - button.pressedAtMs;
        Serial.printf("%-4s up (held %lu ms)\n", button.name, heldMs);
    }
}

//board info printed

void printBoardInfo() {
  uint16_t rev = ESP.getChipRevision();  // major * 100 + minor, so 2 means v0.2
  Serial.printf("Chip:   %s rev v%d.%d, %d cores at %lu MHz\n",
                ESP.getChipModel(), rev / 100, rev % 100,
                ESP.getChipCores(), (unsigned long)ESP.getCpuFreqMHz());
  Serial.printf("Flash:  %lu MB\n", (unsigned long)(ESP.getFlashChipSize() / (1024 * 1024)));
  Serial.printf("PSRAM:  %lu KB\n", (unsigned long)(ESP.getPsramSize() / 1024));
  Serial.printf("Free internal RAM: %lu KB\n", (unsigned long)(ESP.getFreeHeap() / 1024));
}



//bluetooth 
// NimBLE calls these methods when something happens on the Bluetooth link.
// They run on NimBLE's own task (on CPU core 0), not on loop()'s task (core 1),
// so they stay short: print a line and return.
class PhoneCallbacks : public NimBLEServerCallbacks {
public:
    // A phone just connected to us.
    //   server:   our NimBLE server (not needed here)
    //   connInfo: facts about this connection (the phone's address, ...)
    void onConnect(NimBLEServer* server, NimBLEConnInfo& connInfo) override {
        Serial.printf("Connected to %s\n", connInfo.getAddress().toString().c_str());
        NimBLEDevice::startSecurity(connInfo.getConnHandle());
    }
        // Runs after every encryption attempt: the first pairing, and every time a
    // bonded phone comes back and the link is encrypted with the saved keys.
    //   connInfo: this connection; now it also says whether it's encrypted and bonded
    void onAuthenticationComplete(NimBLEConnInfo& connInfo) override {
        if (connInfo.isEncrypted()) {
            Serial.printf("Paired! encrypted=yes bonded=%s, phone's identity address %s\n",
                          connInfo.isBonded() ? "yes" : "no",
                          connInfo.getIdAddress().toString().c_str());
        } else {
            Serial.println("Pairing failed.");
        }
    }


    // The connection ended.
    //   reason: why. NimBLE adds 0x200 to the Bluetooth error code:
    //           0x213 = the phone hung up on purpose, 0x208 = signal lost.
    void onDisconnect(NimBLEServer* server, NimBLEConnInfo& connInfo, int reason) override {
        Serial.printf("Disconnected (reason 0x%03X). Advertising again.\n", reason);
    }
};

// The one PhoneCallbacks object. It lives for the whole program, so NimBLE
// can safely keep a pointer to it.
static PhoneCallbacks phoneCallbacks;


//builds advertisement and starts sending it 

bool startAdvertising(NimBLEServer* server){
    NimBLEAdvertising* advertising = server -> getAdvertising();

    //main packet 
    NimBLEAdvertisementData advData;
    advData.setFlags(ADV_FLAGS);

    uint8_t solicitField[18];
    solicitField[0] = 17;
    solicitField[1] = AD_TYPE_SOLICIT_128;
    memcpy(&solicitField[2], AMS_SERVICE_UUID.getValue(), 16);
    advData.addData(solicitField, sizeof(solicitField));

    //scan response: sent only when a scanning phone asks for more. 
    NimBLEAdvertisementData scanData;
    scanData.setName(DEVICE_NAME);


    //print the main packet's bytes 
    std::vector<uint8_t> payload = advData.getPayload();
    Serial.printf("Advertisement, %u of 31 bytes:", (unsigned)payload.size());

    for(uint8_t b : payload){
        Serial.printf(" %02X", b);
    }
    Serial.println();
    advertising->enableScanResponse(true);
    advertising->setAdvertisementData(advData);
    advertising->setScanResponseData(scanData);
    return advertising->start();
}

//start bluetooth and begin advertising 

void setupBluetooth() { 
    if(!NimBLEDevice::init(DEVICE_NAME)){
        Serial.println("Bluetooth did not connect!");
        return;
    }

    // How we pair: bonding on (save the keys), no MITM protection (that needs a
    // passkey, so a screen or keypad), LE Secure Connections on.
    NimBLEDevice::setSecurityAuth(true, false, true);
    // We can't show or type a passkey (yet), so iOS will use "Just Works" pairing.
    NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);


    NimBLEServer* server = NimBLEDevice::createServer();
    server -> setCallbacks(&phoneCallbacks, false);
    server -> advertiseOnDisconnect(true);

    if(startAdvertising(server)){
        Serial.printf("Advertising as \"%s\", address %s\n", DEVICE_NAME, NimBLEDevice::getAddress().toString().c_str());
    } else {
        Serial.println("Could not start adversiting for some werid reason");
    }
    Serial.printf("Saved pairings: %d\n", NimBLEDevice::getNumBonds());
    Serial.println("Type C (capital) in the monitor to clear saved pairings.");


}

// Checks for a command typed in the serial monitor. Call it from loop().
//   C (capital): delete every saved pairing
void handleSerialCommand() {
    if (Serial.available() == 0) {
        return;                 // nothing typed
    }
    int c = Serial.read();      // the next typed byte
    if (c == 'C') {
        if (NimBLEDevice::deleteAllBonds()) {
            Serial.println("Cleared all saved pairings.");
        } else {
            Serial.println("Couldn't clear the saved pairings.");
        }
        Serial.printf("Saved pairings: %d\n", NimBLEDevice::getNumBonds());
        Serial.println("Now forget it on the iPhone too: Settings > Bluetooth > (i) > Forget This Device.");
    }
}









//setup and loop 

void setup() {
    //start the serial port, the usb port
    Serial.begin(115200);

    //wait for serial monitor to connnect
    uint32_t startMs = millis();
    while (!Serial && millis() - startMs < SERIAL_WAIT_MS){
        delay(10);
    }

    Serial.println();
    Serial.println("Keychain buddy: music player== ");
    Serial.println("Lesson 1.2 pairing and bonding");
    printBoardInfo();

    setupButton(bootButton);
    setupButton(keyButton);

    //new bluetooth
    setupBluetooth();
    Serial.printf("Free internal RAM with Bluetooth on: %lu KB\n", (unsigned long)(ESP.getFreeHeap() / 1024));
    Serial.println("Press BOOT or KEY");
}

//runs over and over

void loop() {
    uint32_t nowMs = millis();

    ButtonEvent bootEvent = updateButton(bootButton, nowMs);
    printButtonEvent(bootButton, bootEvent, nowMs);

    ButtonEvent keyEvent = updateButton(keyButton, nowMs);
    printButtonEvent(keyButton, keyEvent, nowMs);

    delay(1);
}