//lesson 1.1 prove that the toolchain works 


#include <Arduino.h>
#include <phone_link.h>


//pins and timing

static const uint8_t PIN_BUTTON_BOOT = 0; // boot held during reset = download mode
static const uint8_t PIN_BUTTON_KEY = 14; //key

static const uint32_t DEBOUNCE_MS = 25;

//how long setup() shoud wait for serial monitor before carrying on w/o it 
static const uint32_t SERIAL_WAIT_MS = 3000;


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


// Checks for a command typed in the serial monitor. Call it from loop().
//   C (capital): delete every saved pairing
void handleSerialCommand() {
    if (Serial.available() == 0) {
        return;                 // nothing typed
    }
    int c = Serial.read();      // the next typed byte
    if(c == 'C'){
        clearPhonePairings();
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
    Serial.println("Lesson 1.3 phone link in it's own file (modularization)");
    printBoardInfo();

    setupButton(bootButton);
    setupButton(keyButton);

    //new bluetooth
    setupPhoneLink();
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

    handleSerialCommand();
    delay(1);
}