// Keychain Buddy on the LilyGO T-Display-S3 (1.9" 320 x 170 color LCD).
//
// This file is the hardware side: the screen driver, the two buttons, the
// backlight, the CPU speed, saving settings to flash, and Serial commands.
// What the keychain *does* (screens, moods, going idle) lives in keychain.cpp,
// and what each screen looks like in screens.cpp.
//
// Buttons: KEY (GPIO14)  press = next screen (Face -> Clock -> Weather -> Now Playing)
//                        hold  = Settings (KEY = next row, BOOT = change, hold KEY = save)
//          BOOT (GPIO0)  press = pet / refresh / play-pause, depending on the screen
//                        double-tap on the Face = next retro theme (themes.cpp)
// After 30 s without a button press it shows the still BUDDY-OS screen; any
// button wakes it. Type `help` in the serial monitor (115200) for the commands.
//
// How one frame gets to the screen:
//   app.draw()        paints the current screen into `frame` (320 x 170 x 2 bytes)
//   pushFrame()       esp_lcd sends `frame` over the 8-bit parallel bus using DMA
//   onFrameSent()     DMA is done, so `frame` may be drawn into again

#include <Arduino.h>
#include <Preferences.h>
#include <math.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"     // uxTaskGetStackHighWaterMark
#include "esp_cpu.h"           // esp_cpu_get_cycle_count
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#if __has_include("esp_lcd_io_i80.h")
#include "esp_lcd_io_i80.h"   // the i80 (parallel bus) part of esp_lcd has its own header in newer ESP-IDF
#endif
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"

#include "buddy_face.h"
#include "buttons.h"
#include "gfx.h"
#include "keychain.h"
#include "themes.h"
#include "timeutil.h"
#include "vibes.h"

// ---------------------------------------------------------------------------
// Settings. The boot test pattern tells you whether to change the first three.
// ---------------------------------------------------------------------------
static const bool FLIP_180 = false;        // true if the face is upside down the way you hold it
static const bool SWAP_RED_BLUE = false;   // true if the band next to the white square is blue, not red
static const bool INVERT_COLORS = true;    // IPS panels need this; false if the test colors look like a negative
static const bool SHOW_TEST_PATTERN = false;     // true = show the color test at boot again
static const uint32_t PIXEL_CLOCK_HZ = 6528000;  // LilyGO's own value. 10000000 also works on most boards.
static const uint32_t BACKLIGHT_PWM_HZ = 2000;   // backlight dimming: on/off 2000 times a second
static const uint32_t TOUR_STEP_MS = 3000;       // `demo`: next face every 3 s

// ---------------------------------------------------------------------------
// Pins (LilyGO's T-Display-S3 pin map). All of these are wired on the board.
// ---------------------------------------------------------------------------
static const gpio_num_t PIN_POWER_ON = GPIO_NUM_15;  // powers the LCD; must be HIGH (needed on battery)
static const gpio_num_t PIN_LCD_BL = GPIO_NUM_38;    // backlight
static const gpio_num_t PIN_LCD_RD = GPIO_NUM_9;     // "read" strobe: we never read, so hold it HIGH
static const gpio_num_t PIN_LCD_WR = GPIO_NUM_8;     // "write" strobe: one pulse per byte sent
static const gpio_num_t PIN_LCD_DC = GPIO_NUM_7;     // LOW = command byte, HIGH = data byte
static const gpio_num_t PIN_LCD_CS = GPIO_NUM_6;     // chip select
static const gpio_num_t PIN_LCD_RST = GPIO_NUM_5;    // hardware reset
static const gpio_num_t PIN_LCD_DATA[8] = {GPIO_NUM_39, GPIO_NUM_40, GPIO_NUM_41, GPIO_NUM_42,
                                           GPIO_NUM_45, GPIO_NUM_46, GPIO_NUM_47, GPIO_NUM_48};
static const uint8_t PIN_BUTTON_BOOT = 0;    // BOOT button (also used to enter download mode at reset)
static const uint8_t PIN_BUTTON_KEY = 14;    // KEY button

// Screen size in landscape. Matches bf::DESK (checked in setup()).
static const int W = 320;
static const int H = 170;

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------
static esp_lcd_panel_io_handle_t lcdIo = nullptr;   // the bus + chip-select "device"
static esp_lcd_panel_handle_t panel = nullptr;      // the ST7789 controller on that device
static SemaphoreHandle_t panelFree = nullptr;       // "given" when no frame is being sent
static uint16_t* frame = nullptr;                   // W * H pixels, RGB565, byte-swapped for the wire

static Keychain app;                                // everything the keychain does
static ButtonGestures bootButton, keyButton;        // press / double / hold detection
static Preferences prefs;                           // settings in flash (NVS)

static Power appliedPower = POWER_AWAKE;            // what the hardware is set to right now
static uint8_t appliedBacklight = 0;

static const uint8_t FACE_COUNT = bf::MOOD_COUNT + bf::STATE_COUNT;   // moods first, then info states
static bool touring = false;                        // `demo` command: tour all faces
static uint8_t tourIndex = 0;
static uint32_t tourNext = 0;

// Frame timing, printed by the `stats` command.
static uint32_t statFrames = 0;
static uint32_t statDrawUs = 0;
static uint32_t statSince = 0;

// ---------------------------------------------------------------------------
// Sending frames
// ---------------------------------------------------------------------------

// esp_lcd calls this from an interrupt when a frame has been fully sent.
// It must be quick: it only hands the "panel is free" token back.
// The return value tells FreeRTOS whether a waiting task should run right away.
static bool IRAM_ATTR onFrameSent(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t* edata,
                                  void* userCtx) {
  (void)io;
  (void)edata;
  (void)userCtx;
  BaseType_t wokeHigherPriorityTask = pdFALSE;
  xSemaphoreGiveFromISR(panelFree, &wokeHigherPriorityTask);
  return wokeHigherPriorityTask == pdTRUE;
}

// Block until the previous frame has left the buffer. Drawing into `frame`
// while DMA is still reading it would show half-old, half-new pictures (tearing).
// A frame takes ~17 ms to send, so waiting 500 ms means the "done" signal got lost:
// say so and carry on instead of freezing.
static void waitForPanel() {
  if (xSemaphoreTake(panelFree, pdMS_TO_TICKS(500)) != pdTRUE) {
    Serial.println("warning: no frame-done signal from the LCD after 500 ms");
  }
}

// Start sending `frame` to the screen. Returns right away; DMA does the work.
// Arguments of draw_bitmap: x_start, y_start, x_end, y_end (the ends are exclusive).
static void pushFrame() {
  esp_err_t err = esp_lcd_panel_draw_bitmap(panel, 0, 0, W, H, frame);
  if (err != ESP_OK) {
    Serial.printf("draw_bitmap failed: %s\n", esp_err_to_name(err));
    xSemaphoreGive(panelFree);   // nothing was started, so no callback will come
  }
}

// Print a failed esp_lcd step. Returns true when the step worked.
static bool check(esp_err_t err, const char* step) {
  if (err == ESP_OK) return true;
  Serial.printf("%s failed: %s\n", step, esp_err_to_name(err));
  return false;
}

// ---------------------------------------------------------------------------
// Display setup: bus -> panel IO -> ST7789 -> orientation -> frame buffer
// ---------------------------------------------------------------------------
static bool startDisplay() {
  // 1. Pins esp_lcd doesn't manage.
  pinMode(PIN_POWER_ON, OUTPUT);
  digitalWrite(PIN_POWER_ON, HIGH);
  pinMode(PIN_LCD_RD, OUTPUT);
  digitalWrite(PIN_LCD_RD, HIGH);
  // The backlight is driven by PWM (the LEDC peripheral): it switches the light on
  // and off 2000 times a second, and the share of "on" time sets the brightness.
  // ledcAttach(pin, frequency, resolution in bits): 8 bits = duty 0..255.
  ledcAttach(PIN_LCD_BL, BACKLIGHT_PWM_HZ, 8);
  ledcWrite(PIN_LCD_BL, 0);   // dark until the first picture is in place

  // A binary semaphore is a single token. Start with it available (no frame in flight).
  panelFree = xSemaphoreCreateBinary();
  xSemaphoreGive(panelFree);

  // 2. The 8-bit parallel ("Intel 8080" / i80) bus: 8 data pins plus WR and DC.
  //    `= {}` zeroes every field first, so any field not set here gets its default.
  esp_lcd_i80_bus_handle_t bus = nullptr;
  esp_lcd_i80_bus_config_t busCfg = {};
  busCfg.clk_src = LCD_CLK_SRC_DEFAULT;
  busCfg.dc_gpio_num = PIN_LCD_DC;
  busCfg.wr_gpio_num = PIN_LCD_WR;
  for (int i = 0; i < 8; i++) busCfg.data_gpio_nums[i] = PIN_LCD_DATA[i];
  busCfg.bus_width = 8;
  busCfg.max_transfer_bytes = W * H * sizeof(uint16_t);   // a whole frame in one transfer
  busCfg.dma_burst_size = 64;
  if (!check(esp_lcd_new_i80_bus(&busCfg, &bus), "esp_lcd_new_i80_bus")) return false;

  // 3. The screen as a device on that bus: its chip-select pin, clock speed,
  //    and how the DC pin marks commands vs data.
  esp_lcd_panel_io_i80_config_t ioCfg = {};
  ioCfg.cs_gpio_num = PIN_LCD_CS;
  ioCfg.pclk_hz = PIXEL_CLOCK_HZ;
  ioCfg.trans_queue_depth = 10;
  ioCfg.on_color_trans_done = onFrameSent;
  ioCfg.user_ctx = nullptr;
  ioCfg.lcd_cmd_bits = 8;    // ST7789 commands are 1 byte
  ioCfg.lcd_param_bits = 8;  // and so are their parameters
  ioCfg.dc_levels.dc_idle_level = 0;
  ioCfg.dc_levels.dc_cmd_level = 0;
  ioCfg.dc_levels.dc_dummy_level = 0;
  ioCfg.dc_levels.dc_data_level = 1;
  if (!check(esp_lcd_new_panel_io_i80(bus, &ioCfg, &lcdIo), "esp_lcd_new_panel_io_i80")) return false;

  // 4. The ST7789 controller: reset pin, color order, 16 bits per pixel (RGB565).
  esp_lcd_panel_dev_config_t panelCfg = {};
  panelCfg.reset_gpio_num = PIN_LCD_RST;
  panelCfg.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
  panelCfg.bits_per_pixel = 16;
  if (!check(esp_lcd_new_panel_st7789(lcdIo, &panelCfg, &panel), "esp_lcd_new_panel_st7789")) return false;

  esp_lcd_panel_reset(panel);
  esp_lcd_panel_init(panel);
  esp_lcd_panel_invert_color(panel, INVERT_COLORS);
  // The glass is 170 x 320 in portrait. swap_xy turns it to landscape, mirror picks
  // which way is up, and set_gap skips the 35 unused rows of the controller's
  // 240-row memory (the 170 visible ones sit in the middle).
  esp_lcd_panel_swap_xy(panel, true);
  if (FLIP_180) {
    esp_lcd_panel_mirror(panel, true, false);
  } else {
    esp_lcd_panel_mirror(panel, false, true);
  }
  esp_lcd_panel_set_gap(panel, 0, 35);

  // 5. The frame buffer: 320 * 170 * 2 = 108,800 bytes. Fast internal RAM first,
  //    PSRAM as a fallback. This helper also gets the DMA alignment right.
  size_t bytes = (size_t)W * H * sizeof(uint16_t);
  const char* where = "internal RAM";
  frame = static_cast<uint16_t*>(esp_lcd_i80_alloc_draw_buffer(lcdIo, bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
  if (!frame) {
    frame = static_cast<uint16_t*>(esp_lcd_i80_alloc_draw_buffer(lcdIo, bytes, MALLOC_CAP_SPIRAM));
    where = "PSRAM";
  }
  if (!frame) {
    Serial.println("Could not allocate the frame buffer.");
    return false;
  }
  Serial.printf("Frame buffer: %u bytes in %s\n", (unsigned)bytes, where);
  gfx::begin(frame, W, H, SWAP_RED_BLUE);   // the drawing code paints into this buffer

  // 6. A second frame-sized buffer where the retro themes keep the parts of
  //    their picture that never change (themes.cpp). It's only copied once per
  //    frame, so the slower PSRAM (8 MB on this board) is fine for it.
  uint16_t* cache = static_cast<uint16_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM));
  if (cache) {
    gfx::setCache(cache);
  } else {
    Serial.println("No PSRAM for the theme cache: retro themes will redraw everything (slower).");
  }
  return true;
}

// Send what's in `frame`, wait until it has arrived, then light the screen.
static void showFirstFrame() {
  pushFrame();
  waitForPanel();              // wait until it is really on the panel...
  xSemaphoreGive(panelFree);   // ...then hand the token straight back
  esp_lcd_panel_disp_on_off(panel, true);
  ledcWrite(PIN_LCD_BL, 255);
  appliedBacklight = 255;
}

// Boot test: three bands (red, green, blue from the top) and a white square
// in the top-left corner. It checks orientation and color order in one look.
static void showTestPattern() {
  waitForPanel();
  gfx::fillRect(0, 0, W, H / 3, 0xFF0000);
  gfx::fillRect(0, H / 3, W, H / 3, 0x00FF00);
  gfx::fillRect(0, 2 * (H / 3), W, H - 2 * (H / 3), 0x0000FF);
  gfx::fillRect(0, 0, 40, 40, 0xFFFFFF);
  showFirstFrame();
  Serial.println("Test pattern: white square top-left, red band next to it, then green, then blue.");
}

// ---------------------------------------------------------------------------
// Power: apply what the app asks for (backlight, screen on/off, CPU speed)
// ---------------------------------------------------------------------------
static const char* powerName(Power p) {
  return p == POWER_AWAKE ? "awake" : (p == POWER_IDLE_SCREEN ? "BUDDY-OS screen" : "screen off");
}

static void applyPower() {
  Power p = app.power();
  if (p != appliedPower) {
    // The ST7789 keeps showing its last picture by itself, so while idle the
    // chip has nothing to do: 80 MHz instead of 240 saves power. (Wi-Fi and
    // Bluetooth still work at 80 MHz.)
    setCpuFrequencyMhz(p == POWER_AWAKE ? 240 : 80);
    if (p == POWER_SCREEN_OFF) esp_lcd_panel_disp_on_off(panel, false);
    if (appliedPower == POWER_SCREEN_OFF) esp_lcd_panel_disp_on_off(panel, true);
    Serial.printf("power: %s\n", powerName(p));
    appliedPower = p;
  }
  uint8_t level = app.backlight();
  if (level != appliedBacklight) {
    ledcWrite(PIN_LCD_BL, level);
    appliedBacklight = level;
  }
}

// ---------------------------------------------------------------------------
// Settings in flash. Preferences stores small values by name in the NVS
// partition, so they survive restarts, new uploads and a flat battery.
// ---------------------------------------------------------------------------
static Settings loadSettings() {
  Settings s;   // the defaults from keychain.h
  prefs.begin("keychain", false);   // "keychain" = our folder of values; false = read/write
  s.theme = prefs.getUChar("theme", s.theme);
  s.alwaysOn = prefs.getUChar("aon", s.alwaysOn);
  s.sleepAfter = prefs.getUChar("sleep", s.sleepAfter);
  s.brightness = prefs.getUChar("bright", s.brightness);
  s.clock24 = prefs.getBool("h24", s.clock24);
  s.celsius = prefs.getBool("degC", s.celsius);
  prefs.end();
  Settings defaults;   // guard against values from an older firmware that are out of range
  if (s.theme >= THEME_COUNT) s.theme = defaults.theme;
  if (s.alwaysOn >= AON_COUNT) s.alwaysOn = defaults.alwaysOn;
  if (s.sleepAfter >= SLEEP_COUNT) s.sleepAfter = defaults.sleepAfter;
  if (s.brightness >= BRIGHTNESS_COUNT) s.brightness = defaults.brightness;
  return s;
}

static void saveSettings(const Settings& s) {
  prefs.begin("keychain", false);
  prefs.putUChar("theme", s.theme);
  prefs.putUChar("aon", s.alwaysOn);
  prefs.putUChar("sleep", s.sleepAfter);
  prefs.putUChar("bright", s.brightness);
  prefs.putBool("h24", s.clock24);
  prefs.putBool("degC", s.celsius);
  prefs.end();
  Serial.println("settings saved");
}

static void printSettings() {
  const Settings& s = app.settings();
  static const char* const AON[] = {"off", "on (BUDDY-OS)", "smart"};
  Serial.printf("settings: theme %s, always-on %s, sleep after %u s, brightness %u/255, %s clock, %s\n",
                themeName(s.theme), AON[s.alwaysOn],
                SLEEP_SECONDS[s.sleepAfter], BRIGHTNESS_LEVELS[s.brightness], s.clock24 ? "24-hour" : "12-hour",
                s.celsius ? "Celsius" : "Fahrenheit");
}

// ---------------------------------------------------------------------------
// Buttons
// ---------------------------------------------------------------------------
static void handleButton(ButtonId id, ButtonEvent e, uint32_t now) {
  if (e == ButtonEvent::NONE) return;
  if (touring) {   // any button ends the `demo` tour
    touring = false;
    app.setManualMood(-1, now);
  }
  if (e != ButtonEvent::DOWN) Serial.printf("%s %s\n", id == BUTTON_ACTION ? "BOOT" : "KEY", buttonEventName(e));
  Screen before = app.screen();
  app.onButton(id, e, now);
  if (app.screen() != before) Serial.printf("screen: %s\n", screenName(app.screen()));
}

static void pollButtons(uint32_t now) {
  // The buttons pull their pin LOW when pressed (INPUT_PULLUP keeps it HIGH otherwise).
  bootButton.allowDouble(app.wantsDoublePress(BUTTON_ACTION));
  handleButton(BUTTON_ACTION, bootButton.update(digitalRead(PIN_BUTTON_BOOT) == LOW, now), now);
  handleButton(BUTTON_NEXT, keyButton.update(digitalRead(PIN_BUTTON_KEY) == LOW, now), now);
}

// ---------------------------------------------------------------------------
// `demo`: tour every face, 3 s each, with a glance or a reaction in between.
// (flip is left out: it stays upside down until unflip plays.)
// ---------------------------------------------------------------------------
static const uint8_t TOUR_CLIPS[] = {bf::CLIP_PET, bf::CLIP_LAND, bf::CLIP_YAWN, bf::CLIP_WAKE};

static void tour(uint32_t now) {
  if (!touring || (int32_t)(now - tourNext) < 0) return;
  tourNext = now + TOUR_STEP_MS;
  uint8_t id = tourIndex % FACE_COUNT;
  app.setManualMood(id, now);   // also counts as activity, so it doesn't go idle
  Serial.printf("face: %s\n", bf::poseName(id));
  switch (tourIndex % 4) {
    case 1: app.lookAt(-0.8f, 0, now); break;
    case 2: app.lookAt(0, 0, now); break;
    case 3: app.playClip(TOUR_CLIPS[(tourIndex / 4) % sizeof(TOUR_CLIPS)], now); break;
    default: break;
  }
  tourIndex++;
}

// ---------------------------------------------------------------------------
// `bench`: measure drawing on the real chip instead of guessing
// ---------------------------------------------------------------------------

// Draw one face `reps` times into the frame buffer (not sent to the screen).
// Returns the average milliseconds per drawing.
static float msPerDraw(uint8_t face, int reps) {
  uint32_t start = micros();
  for (int i = 0; i < reps; i++) {
    gfx::clear(bf::DESK.bg);
    bf::drawPose(gfx::faceCanvas(bf::DESK.bg), bf::DESK, bf::poseAt(face), (uint32_t)i * 33);
  }
  return (micros() - start) / 1000.0f / reps;
}

// `volatile` tells the compiler these can change at any moment, so it can't
// work the answers out ahead of time or skip the operations being timed.
static volatile int32_t benchA = 1234567, benchB = 123;
static volatile int64_t benchA64 = 1234567890123LL, benchB64 = 12345678;
static volatile float benchF = 12345.678f;
static volatile int32_t benchSink;

// CPU clock cycles (240 per microsecond) for one run of `op`, minus `base`,
// the cost of the loop and of reading/writing the volatile variables.
template <typename Op>
static uint32_t cyclesPer(Op op, uint32_t base) {
  const uint32_t n = 2000;
  uint32_t c0 = esp_cpu_get_cycle_count();
  for (uint32_t i = 0; i < n; i++) op();
  uint32_t per = (esp_cpu_get_cycle_count() - c0) / n;
  return per > base ? per - base : 0;
}

static void runBench() {
  waitForPanel();   // DMA must be done with the frame buffer before we draw into it
  Serial.println("bench: ms to draw one face");
  const char* names[] = {"dizzy", "happy", "laughing", "sleepy", "neutral"};
  for (const char* name : names) {
    int id = bf::findPose(name);
    if (id < 0) continue;
    Serial.printf("  %-9s %6.2f\n", name, msPerDraw((uint8_t)id, 10));
    delay(1);   // let the other tasks run between measurements
  }
  float avg = 0;
  for (uint8_t id = 0; id < FACE_COUNT; id++) {
    avg += msPerDraw(id, 3);
    delay(1);
  }
  Serial.printf("  all %u faces, average %6.2f\n", FACE_COUNT, avg / FACE_COUNT);

  uint32_t base = cyclesPer([] { benchSink = benchA; }, 0);
  uint32_t div32 = cyclesPer([] { benchSink = benchA / benchB; }, base);
  uint32_t div64 = cyclesPer([] { benchSink = (int32_t)(benchA64 / benchB64); }, base);
  uint32_t sqrtc = cyclesPer([] { benchSink = (int32_t)sqrtf(benchF); }, base);
  Serial.printf("cycles per operation: 32-bit divide %lu, 64-bit divide %lu, sqrtf %lu (loop itself: %lu)\n",
                (unsigned long)div32, (unsigned long)div64, (unsigned long)sqrtc, (unsigned long)base);
  Serial.printf("loop() stack never used so far: %u bytes (of 8192)\n", (unsigned)uxTaskGetStackHighWaterMark(nullptr));
  xSemaphoreGive(panelFree);   // hand the frame buffer back to the drawing loop
}

static void printStats(uint32_t now) {
  uint32_t ms = now - statSince;
  if (statFrames == 0 || ms == 0) {
    Serial.println("no frames yet");
    return;
  }
  Serial.printf("%lu frames in %.1f s = %.1f fps; drawing takes %.2f ms per frame\n", (unsigned long)statFrames,
                ms / 1000.0f, statFrames * 1000.0f / ms, statDrawUs / 1000.0f / statFrames);
  statFrames = 0;
  statDrawUs = 0;
  statSince = now;
}

// ---------------------------------------------------------------------------
// Serial commands. Until Bluetooth (step 2-3) and Wi-Fi (step 4) are in, these
// stand in for the iPhone: they feed the same functions those will call.
// ---------------------------------------------------------------------------
static char line[200];
static uint8_t lineLen = 0;

static const char* HELP =
    "screens:   screen face|clock|weather|music|settings, sleep, wake, status\n"
    "themes:    theme modern|buddyos|gameboy|nixie|vfd|flip|led|lcd|synthwave|next\n"
    "buttons:   press boot|key [double|hold]\n"
    "time:      set_time 21:41 [2026-12-15]\n"
    "weather:   set_weather 72 clear [75 58]   (temps in F, or 22c; kinds: clear partly cloudy fog\n"
    "                                           drizzle rain snow storm)\n"
    "music:     set_song Title | Artist | App, set_play 1|0, set_progress 83 213, clear_song\n"
    "vibes:     vibe chill|electronic|hiphop|classic|rock|pop|retro|anime|none|next, vibes\n"
    "phone:     phone 1|0   (Bluetooth icon)\n"
    "face:      set_mood <name>|auto, play_clip <name>, look_at <x> <y>, list, demo\n"
    "chip:      stats, bench";

static void listNames() {
  Serial.println("moods:");
  for (uint8_t i = bf::MOOD_FIRST; i < bf::MOOD_FIRST + bf::MOOD_COUNT; i++) Serial.printf("  %s\n", bf::poseName(i));
  Serial.println("info states:");
  for (uint8_t i = bf::STATE_FIRST; i < bf::STATE_FIRST + bf::STATE_COUNT; i++) Serial.printf("  %s\n", bf::poseName(i));
  Serial.println("clips:");
  for (uint8_t i = 0; i < bf::clipCount(); i++) Serial.printf("  %s\n", bf::clipName(i));
}

static void printStatus(uint32_t now) {
  Serial.printf("screen: %s, power: %s, mood: %s\n", screenName(app.screen()), powerName(app.power()),
                bf::poseName(app.faceMood()));
  int64_t t = app.localNow(now);
  if (t >= 0) {
    LocalTime lt = breakDown(t);
    Serial.printf("time: %04d-%02d-%02d %02d:%02d:%02d%s\n", lt.year, lt.month, lt.day, lt.hour, lt.minute, lt.second,
                  app.clock().dateKnown ? "" : " (date not set)");
  } else {
    Serial.println("time: not set");
  }
  const WeatherData& w = app.weather();
  if (w.valid) Serial.printf("weather: %.1f C, %s\n", w.tempC, weatherName(w.kind));
  const MusicData& m = app.music();
  if (m.valid) {
    Serial.printf("music: %s \"%s\" by %s (%s), vibe %s\n", m.playing ? "playing" : "paused", m.title, m.artist, m.app,
                  vibeInfo(m.vibe).id);
  }
  printSettings();
}

// Remove spaces at both ends (for the parts of "Title | Artist | App").
static char* trim(char* s) {
  while (*s == ' ') s++;
  char* end = s + strlen(s);
  while (end > s && end[-1] == ' ') *--end = '\0';
  return s;
}

// "72" or "72f" -> 22.2 (°C);  "22c" -> 22.0. Returns false if it isn't a number.
static bool parseTemp(const char* s, float& celsius) {
  char* end;
  float v = strtof(s, &end);
  if (end == s) return false;
  celsius = (*end == 'c' || *end == 'C') ? v : (v - 32) * 5 / 9;
  return true;
}

static void cmdSetTime(char* a, char* b, uint32_t now) {
  int h = -1, m = -1, s = 0, y = 0, mo = 0, d = 0;
  bool haveDate = false;
  char* parts[] = {a, b};   // the time and the date may come in either order
  for (char* part : parts) {
    if (!part) continue;
    if (strchr(part, ':')) sscanf(part, "%d:%d:%d", &h, &m, &s);
    else if (sscanf(part, "%d-%d-%d", &y, &mo, &d) == 3) haveDate = true;
  }
  if (h < 0 || h > 23 || m < 0 || m > 59 || (haveDate && (mo < 1 || mo > 12 || d < 1 || d > 31))) {
    Serial.println("usage: set_time 21:41 [2026-12-15]");
    return;
  }
  int64_t local = haveDate ? makeLocal(y, mo, d, h, m, s) : (int64_t)h * 3600 + m * 60 + s;
  app.setTime(local, haveDate, now);
  Serial.println("ok");
}

static void cmdSetWeather(char* a, char* b, char* c, char* d, uint32_t now) {
  WeatherData w;
  int kind = b ? findWeather(b) : -1;
  if (!a || !parseTemp(a, w.tempC) || kind < 0) {
    Serial.println("usage: set_weather 72 clear [75 58]   kinds: clear partly cloudy fog drizzle rain snow storm");
    return;
  }
  w.kind = (uint8_t)kind;
  if (c && d && parseTemp(c, w.highC) && parseTemp(d, w.lowC)) w.hasHighLow = true;
  app.setWeather(w, now);
  Serial.println("ok");
}

// set_song Title | Artist | App   (the raw line, so titles can contain spaces)
static void cmdSetSong(char* rest, uint32_t now) {
  char* parts[3] = {rest, nullptr, nullptr};
  for (int i = 1; i < 3; i++) {
    char* bar = parts[i - 1] ? strchr(parts[i - 1], '|') : nullptr;
    if (!bar) break;
    *bar = '\0';
    parts[i] = bar + 1;
  }
  app.setSong(trim(parts[0]), parts[1] ? trim(parts[1]) : "", parts[2] ? trim(parts[2]) : "", now);
  Serial.println("ok");
}

static void cmdPress(char* which, char* kind, uint32_t now) {
  ButtonId id;
  if (which && !strcmp(which, "boot")) id = BUTTON_ACTION;
  else if (which && !strcmp(which, "key")) id = BUTTON_NEXT;
  else {
    Serial.println("usage: press boot|key [double|hold]");
    return;
  }
  ButtonEvent e = ButtonEvent::PRESS;
  if (kind && !strcmp(kind, "double")) e = ButtonEvent::DOUBLE;
  if (kind && !strcmp(kind, "hold")) e = ButtonEvent::HOLD;
  handleButton(id, ButtonEvent::DOWN, now);
  handleButton(id, e, now);
}

static void handleCommand(char* cmd, uint32_t now) {
  if (!strncmp(cmd, "set_song ", 9)) {
    cmdSetSong(cmd + 9, now);
    return;
  }
  char* verb = strtok(cmd, " \t");
  if (!verb) return;
  char* a = strtok(nullptr, " \t");
  char* b = strtok(nullptr, " \t");
  char* c = strtok(nullptr, " \t");
  char* d = strtok(nullptr, " \t");

  if (!strcmp(verb, "help")) {
    Serial.println(HELP);
  } else if (!strcmp(verb, "screen") && a) {
    int s = findScreen(a);
    if (s < 0) {
      Serial.println("screens: face clock weather music settings");
      return;
    }
    app.showScreen((Screen)s, now);
    Serial.println("ok");
  } else if (!strcmp(verb, "theme") && a) {
    int t = !strcmp(a, "next") ? (app.settings().theme + 1) % THEME_COUNT : findTheme(a);
    if (t < 0) {
      Serial.println("themes: modern buddyos gameboy nixie vfd flip led lcd synthwave next");
      return;
    }
    app.showScreen(SCREEN_FACE, now);
    app.setTheme((uint8_t)t, now);
    Serial.printf("theme: %s\n", themeName((uint8_t)t));
  } else if (!strcmp(verb, "vibe") && a) {
    int vb = !strcmp(a, "next") ? (app.music().vibe + 1) % VIBE_COUNT : findVibe(a);
    if (vb < 0) {
      Serial.println("vibes: chill electronic hiphop classic rock pop retro anime none next");
      return;
    }
    app.showScreen(SCREEN_MUSIC, now);
    app.setVibe((uint8_t)vb, now);
    Serial.printf("vibe: %s (%s)\n", vibeInfo((uint8_t)vb).id, vibeInfo((uint8_t)vb).label);
  } else if (!strcmp(verb, "vibes")) {
    for (int i = 0; i < VIBE_COUNT; i++)
      Serial.printf("  %-10s %-12s skin: %-10s %3u bpm\n", vibeInfo(i).id, vibeInfo(i).label,
                    themeName(vibeInfo(i).theme), vibeInfo(i).bpm);
  } else if (!strcmp(verb, "sleep")) {
    app.sleepNow(now);
  } else if (!strcmp(verb, "wake")) {
    app.wakeUp(now);
  } else if (!strcmp(verb, "status")) {
    printStatus(now);
  } else if (!strcmp(verb, "press")) {
    cmdPress(a, b, now);
  } else if (!strcmp(verb, "set_time")) {
    cmdSetTime(a, b, now);
  } else if (!strcmp(verb, "set_weather")) {
    cmdSetWeather(a, b, c, d, now);
  } else if (!strcmp(verb, "set_play") && a) {
    app.setPlaying(atoi(a) != 0, now);
    Serial.println("ok");
  } else if (!strcmp(verb, "set_progress") && a && b) {
    app.setProgress(atof(a), atof(b), now);
    Serial.println("ok");
  } else if (!strcmp(verb, "clear_song")) {
    app.clearSong(now);
    Serial.println("ok");
  } else if (!strcmp(verb, "phone") && a) {
    app.setPhoneConnected(atoi(a) != 0, now);
    Serial.println("ok");
  } else if (!strcmp(verb, "set_mood") && a) {
    if (!strcmp(a, "auto")) {
      app.setManualMood(-1, now);
      Serial.println("ok");
    } else {
      int id = bf::findPose(a);
      if (id >= 0) app.setManualMood(id, now);
      Serial.println(id >= 0 ? "ok" : "unknown mood (try: list)");
    }
  } else if (!strcmp(verb, "play_clip") && a) {
    int id = bf::findClip(a);
    if (id >= 0) app.playClip((uint8_t)id, now);
    Serial.println(id >= 0 ? "ok" : "unknown clip (try: list)");
  } else if (!strcmp(verb, "look_at") && a && b) {
    app.lookAt(atof(a), atof(b), now);
    Serial.println("ok");
  } else if (!strcmp(verb, "list")) {
    listNames();
  } else if (!strcmp(verb, "demo")) {
    app.showScreen(SCREEN_FACE, now);
    touring = true;
    tourNext = now;
    Serial.println("ok (any button stops it)");
  } else if (!strcmp(verb, "stats")) {
    printStats(now);
  } else if (!strcmp(verb, "bench")) {
    runBench();
    statFrames = 0;   // the bench paused drawing; start the stats over
    statDrawUs = 0;
    statSince = millis();
  } else {
    Serial.println(HELP);
  }
}

// Collect characters into a line; run it on Enter.
static void pollSerial(uint32_t now) {
  while (Serial.available()) {
    char ch = (char)Serial.read();
    if (ch == '\r') continue;
    if (ch == '\n') {
      line[lineLen] = '\0';
      handleCommand(line, now);
      lineLen = 0;
    } else if (lineLen < sizeof(line) - 1) {
      line[lineLen++] = ch;
    }
  }
}

// ---------------------------------------------------------------------------
// Arduino entry points
// ---------------------------------------------------------------------------
void setup() {
  Serial.begin(115200);
  uint32_t t0 = millis();
  while (!Serial && millis() - t0 < 1500) delay(10);   // give the USB serial port a moment

  pinMode(PIN_BUTTON_BOOT, INPUT_PULLUP);
  pinMode(PIN_BUTTON_KEY, INPUT_PULLUP);

  if (bf::DESK.width != W || bf::DESK.height != H) {
    Serial.println("bf::DESK is not 320 x 170; update W and H.");
  }
  if (!startDisplay()) {
    for (;;) {
      Serial.println("Display setup failed (see the message above).");
      delay(2000);
    }
  }
  if (SHOW_TEST_PATTERN) {
    showTestPattern();
    delay(2500);
  }

  uint32_t now = millis();
  app.begin(loadSettings(), now);
  printSettings();
  if (!SHOW_TEST_PATTERN) {   // first picture: the buddy waking up
    waitForPanel();
    app.draw(now);
    showFirstFrame();
  }
  statSince = now;
  Serial.println("Keychain Buddy ready. KEY = next screen, hold KEY = settings, BOOT = pet. Type `help`.");
}

void loop() {
  uint32_t now = millis();
  pollSerial(now);
  pollButtons(now);
  tour(now);
  app.tick(now);

  if (app.frameDue(now)) {
    waitForPanel();
    uint32_t drawStart = micros();
    app.draw(now);
    if (app.power() == POWER_AWAKE) {
      statDrawUs += micros() - drawStart;
      statFrames++;
    }
    pushFrame();
  }
  applyPower();

  if (app.takeSettingsToSave()) saveSettings(app.settings());
  while (PhoneCommand c = app.takeCommand()) {
    Serial.printf("phone command: %s (from step 2 on, this goes to the iPhone)\n", commandName(c));
  }
  if (app.power() != POWER_AWAKE) delay(20);   // nothing is animating: let the chip rest
}
