// Keychain Buddy face -- Seeed XIAO ESP32-S3 + 0.96" 128x64 SSD1306 OLED (e.g. ELEGOO), I2C.
//
// Wiring (read the labels printed on YOUR OLED; ELEGOO's order is GND VCC SCL SDA,
// other brands swap GND and VCC, and reversing them can kill the module):
//   OLED GND -> XIAO GND
//   OLED VCC -> XIAO 3V3
//   OLED SCL -> XIAO D5 (GPIO6)
//   OLED SDA -> XIAO D4 (GPIO5)
//
// On boot it plays the wake-up stretch, then cycles through every mood and info
// state with a reaction now and then. Open the Serial Monitor (115200 baud) to
// drive it yourself; the commands use the message-protocol names from the plan:
//   set_mood happy        any mood or info state (type `list` to see them all)
//   play_clip pet         wake, pet, land, flip, unflip, yawn
//   look_at -1 0          glance; x and y from -1 to 1
//   list                  print every pose and clip name
//   demo                  go back to the automatic tour
//
// Arduino IDE instead of PlatformIO: copy firmware/lib/BuddyFace into
// Documents/Arduino/libraries, install "Adafruit SSD1306" from the Library
// Manager, select board "XIAO_ESP32S3", and paste this file into a new sketch.

#include <Arduino.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

#include "buddy_face.h"

static const uint8_t OLED_ADDR = 0x3C;   // ELEGOO and most 0.96" modules
static const uint32_t FRAME_MS = 33;     // ~30 fps
static const uint32_t TOUR_STEP_MS = 3000;

// The last two numbers are the I2C clock while sending a frame (800 kHz) and after.
// A full frame is 1 KB: ~12 ms at 800 kHz, ~25 ms at 400 kHz. If you see glitches
// or a blank screen, drop 800000UL to 400000UL (the SSD1306's official maximum).
Adafruit_SSD1306 display(128, 64, &Wire, -1, 800000UL, 100000UL);

bf::Player player;
bf::MonoBuffer* fb = nullptr;
uint8_t lastContrast = 0;

bool touring = true;
uint8_t tourIndex = 0;
uint32_t tourNext = 0;

char line[64];
uint8_t lineLen = 0;

// Print every pose and clip name to the Serial Monitor.
void listNames() {
  Serial.println("moods:");
  for (uint8_t i = bf::MOOD_FIRST; i < bf::MOOD_FIRST + bf::MOOD_COUNT; i++) Serial.printf("  %s\n", bf::poseName(i));
  Serial.println("info states:");
  for (uint8_t i = bf::STATE_FIRST; i < bf::STATE_FIRST + bf::STATE_COUNT; i++) Serial.printf("  %s\n", bf::poseName(i));
  Serial.println("clips:");
  for (uint8_t i = 0; i < bf::clipCount(); i++) Serial.printf("  %s\n", bf::clipName(i));
}

// Parse one Serial line like "set_mood happy" and act on it.
void handleCommand(char* cmd, uint32_t now) {
  char* verb = strtok(cmd, " \t");
  if (!verb) return;
  char* a = strtok(nullptr, " \t");
  char* b = strtok(nullptr, " \t");
  if (!strcmp(verb, "set_mood") && a) {
    touring = false;
    Serial.println(player.setMood(a, now) ? "ok" : "unknown mood (try: list)");
  } else if (!strcmp(verb, "play_clip") && a) {
    touring = false;
    Serial.println(player.play(a, now) ? "ok" : "unknown clip (try: list)");
  } else if (!strcmp(verb, "look_at") && a && b) {
    player.lookAt(atof(a), atof(b), now);
    Serial.println("ok");
  } else if (!strcmp(verb, "list")) {
    listNames();
  } else if (!strcmp(verb, "demo")) {
    touring = true;
    tourNext = now;
    Serial.println("ok");
  } else {
    Serial.println("commands: set_mood <name> | play_clip <name> | look_at <x> <y> | list | demo");
  }
}

// Collect Serial characters into a line; run it on Enter.
void pollSerial(uint32_t now) {
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c == '\n') {
      line[lineLen] = '\0';
      handleCommand(line, now);
      lineLen = 0;
    } else if (lineLen < sizeof(line) - 1) {
      line[lineLen++] = c;
    }
  }
}

// Reactions the tour plays. (flip is left out: it holds until unflip is played.)
static const uint8_t TOUR_CLIPS[] = {bf::CLIP_PET, bf::CLIP_LAND, bf::CLIP_YAWN, bf::CLIP_WAKE};

// Automatic tour: next mood/state every 3 s, a glance or a reaction in between.
void tour(uint32_t now) {
  if (!touring || (int32_t)(now - tourNext) < 0) return;
  tourNext = now + TOUR_STEP_MS;
  uint8_t total = bf::MOOD_COUNT + bf::STATE_COUNT;
  uint8_t id = tourIndex % total;
  player.setMood(id, now);
  Serial.printf("mood: %s\n", bf::poseName(id));
  switch (tourIndex % 4) {
    case 1: player.lookAt(-0.8f, 0, now); break;
    case 2: player.lookAt(0, 0, now); break;
    case 3: player.play(TOUR_CLIPS[(tourIndex / 4) % sizeof(TOUR_CLIPS)], now); break;
    default: break;
  }
  tourIndex++;
}

void setup() {
  Serial.begin(115200);
  Wire.begin(D4, D5);   // SDA, SCL
  if (!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR, true, false)) {
    for (;;) {
      Serial.println("SSD1306 not found at 0x3C: check wiring (GND/VCC order!) and the address.");
      delay(2000);
    }
  }
  static bf::MonoBuffer buffer(display.getBuffer(), 128, 64);
  fb = &buffer;
  uint32_t now = millis();
  player.play(bf::CLIP_WAKE, now);
  tourNext = now + 1500;
  Serial.println("Keychain Buddy face ready. Type `list` for names.");
}

void loop() {
  static uint32_t lastFrame = 0;
  uint32_t now = millis();
  pollSerial(now);
  if (now - lastFrame < FRAME_MS) return;
  lastFrame = now;

  tour(now);
  bf::Pose pose = player.update(now);

  fb->clear();
  bf::drawPose(fb->canvas(), bf::KEYCHAIN, pose, now);

  uint8_t contrast = bf::contrastFor(pose);   // dims for late night / battery low
  if (contrast != lastContrast) {
    display.ssd1306_command(SSD1306_SETCONTRAST);
    display.ssd1306_command(contrast);
    lastContrast = contrast;
  }
  display.display();
}
