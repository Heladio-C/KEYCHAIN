#include <Arduino.h>

const int LED_PIN = LED_BUILTIN;              // GPIO21 on the XIAO ESP32-S3
const unsigned long BLINK_INTERVAL_MS = 500;  // time between LED flips

unsigned long lastToggleMs = 0;  // when we last flipped the LED
bool ledOn = false;              // whether the LED is on right now
unsigned long blinkCount = 0;    // how many times it has turned on

void setup() {
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, HIGH);   // HIGH = off on this board

  Serial.begin(115200);
  unsigned long start = millis();
  while (!Serial && millis() - start < 3000) {
    delay(10);
  }
  Serial.println("Keychain Buddy: hello from the XIAO ESP32-S3!");
}

void loop() {
  unsigned long now = millis();

  if (now - lastToggleMs >= BLINK_INTERVAL_MS) {
    lastToggleMs = now;
    ledOn = !ledOn;
    digitalWrite(LED_PIN, ledOn ? LOW : HIGH);   // LOW turns it on

    if (ledOn) {
      blinkCount++;
      Serial.printf("blink %lu\n", blinkCount);
    }
  }
}