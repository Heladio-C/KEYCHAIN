// BuddyFace on the LilyGO T-Display-S3 (1.9" 320 x 170 color LCD).
//
// Draws the BuddyFace expressions in color with the renderer's DESK target
// (1:1 with the design sheets, mood colors and glow). No wiring: plug in USB-C.
//
// Buttons: BOOT (GPIO0) = next face        KEY (GPIO14) = next reaction clip
// Serial (115200): set_mood <name> | play_clip <name> | look_at <x> <y> | list | demo | stats
//                  bench (time drawing on this chip)
//
// How one frame gets to the screen:
//   player.update()   works out the face for this moment (mood, blink, gaze...)
//   bf::drawPose()    turns it into horizontal spans ("paint row y from x0 to x1")
//   spanToFrame()     writes those spans as pixels into `frame` (320 x 170 x 2 bytes)
//   pushFrame()       esp_lcd sends `frame` over the 8-bit parallel bus using DMA
//   onFrameSent()     DMA is done, so `frame` may be drawn into again

#include <Arduino.h>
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

// ---------------------------------------------------------------------------
// Settings. The boot test pattern tells you whether to change the first three.
// ---------------------------------------------------------------------------
static const bool FLIP_180 = false;        // true if the face is upside down the way you hold it
static const bool SWAP_RED_BLUE = false;   // true if the band next to the white square is blue, not red
static const bool INVERT_COLORS = true;    // IPS panels need this; false if the test colors look like a negative
static const uint32_t PIXEL_CLOCK_HZ = 6528000;  // LilyGO's own value. 10000000 also works on most boards.
static const uint32_t FRAME_MS = 33;             // ~30 frames per second
static const uint32_t TOUR_STEP_MS = 3000;       // auto tour: next face every 3 s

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
static const uint8_t PIN_BUTTON_FACE = 0;    // BOOT button
static const uint8_t PIN_BUTTON_CLIP = 14;   // KEY button

// Screen size in landscape. Matches bf::DESK (checked in setup()).
static const int W = 320;
static const int H = 170;

// ---------------------------------------------------------------------------
// Display state
// ---------------------------------------------------------------------------
static esp_lcd_panel_io_handle_t lcdIo = nullptr;   // the bus + chip-select "device"
static esp_lcd_panel_handle_t panel = nullptr;      // the ST7789 controller on that device
static SemaphoreHandle_t panelFree = nullptr;       // "given" when no frame is being sent
static uint16_t* frame = nullptr;                   // W * H pixels, RGB565, byte-swapped for the wire

// ---------------------------------------------------------------------------
// Face state
// ---------------------------------------------------------------------------
static bf::Player player;
static const uint8_t FACE_COUNT = bf::MOOD_COUNT + bf::STATE_COUNT;   // moods first, then info states
static uint8_t nextClip = 0;

static bool touring = true;
static uint8_t tourIndex = 0;
static uint32_t tourNext = 0;

// Frame timing, printed by the `stats` command.
static uint32_t statFrames = 0;
static uint32_t statDrawUs = 0;
static uint32_t statSince = 0;

// ---------------------------------------------------------------------------
// Colors and drawing into the frame buffer
// ---------------------------------------------------------------------------

// 0xRRGGBB (what the renderer uses) -> the 16-bit value the ST7789 expects.
// RGB565 keeps the top 5 bits of red, 6 of green and 5 of blue. The panel wants
// the high byte first, but the ESP32 stores a uint16_t low byte first, so the
// two bytes are swapped here once instead of on every transfer.
static inline uint16_t toPanelColor(uint32_t rgb) {
  uint8_t r = (rgb >> 16) & 0xFF;
  uint8_t g = (rgb >> 8) & 0xFF;
  uint8_t b = rgb & 0xFF;
  if (SWAP_RED_BLUE) {
    uint8_t t = r;
    r = b;
    b = t;
  }
  uint16_t c = (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
  return (uint16_t)((c << 8) | (c >> 8));
}

// Fill the whole frame with one color. Writes two pixels at a time.
static void fillFrame(uint32_t rgb) {
  uint16_t c = toPanelColor(rgb);
  uint32_t two = ((uint32_t)c << 16) | c;
  uint32_t* p = reinterpret_cast<uint32_t*>(frame);
  for (int i = 0; i < W * H / 2; i++) p[i] = two;
}

// Fill a rectangle (used by the boot test pattern).
static void fillRect(int x, int y, int w, int h, uint32_t rgb) {
  uint16_t c = toPanelColor(rgb);
  for (int row = y; row < y + h && row < H; row++)
    for (int col = x; col < x + w && col < W; col++) frame[row * W + col] = c;
}

// The renderer calls this for every horizontal run of pixels it wants painted.
//   y      : row (0 = top)
//   x0, x1 : first and last column, both included
//   color  : 0xRRGGBB, or bf::COLOR_BG for "paint the background here"
//   ctx    : the Canvas's ctx pointer (unused: there is only one frame buffer)
static void spanToFrame(void* ctx, int y, int x0, int x1, uint32_t color) {
  (void)ctx;
  if (y < 0 || y >= H) return;   // the renderer already clips; this is a cheap safety net
  if (x0 < 0) x0 = 0;
  if (x1 >= W) x1 = W - 1;
  if (x0 > x1) return;
  uint16_t c = toPanelColor(color == bf::COLOR_BG ? bf::DESK.bg : color);
  uint16_t* p = frame + y * W + x0;
  for (int n = x1 - x0 + 1; n > 0; n--) *p++ = c;
}

// A Canvas bundles the screen size with the span function (see buddy_face.h).
static const bf::Canvas canvas = {W, H, spanToFrame, nullptr};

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
  pinMode(PIN_LCD_BL, OUTPUT);
  digitalWrite(PIN_LCD_BL, LOW);   // dark until the first picture is in place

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
  return true;
}

// Boot test: three bands (red, green, blue from the top) and a white square
// in the top-left corner. It checks orientation and color order in one look.
static void showTestPattern() {
  waitForPanel();
  fillRect(0, 0, W, H / 3, 0xFF0000);
  fillRect(0, H / 3, W, H / 3, 0x00FF00);
  fillRect(0, 2 * (H / 3), W, H - 2 * (H / 3), 0x0000FF);
  fillRect(0, 0, 40, 40, 0xFFFFFF);
  pushFrame();
  waitForPanel();              // wait until it is really on the panel...
  xSemaphoreGive(panelFree);   // ...then hand the token straight back
  esp_lcd_panel_disp_on_off(panel, true);
  digitalWrite(PIN_LCD_BL, HIGH);
  Serial.println("Test pattern: white square top-left, red band next to it, then green, then blue.");
}

// ---------------------------------------------------------------------------
// Buttons
// ---------------------------------------------------------------------------
struct Button {
  uint8_t pin;
  bool down;           // last accepted state
  uint32_t changedAt;  // millis() of the last accepted change
};
static Button faceButton = {PIN_BUTTON_FACE, false, 0};
static Button clipButton = {PIN_BUTTON_CLIP, false, 0};

// True once per press. The buttons pull the pin LOW when pressed. A change
// within 30 ms of the last one is contact bounce and gets ignored.
static bool justPressed(Button& b, uint32_t now) {
  bool isDown = digitalRead(b.pin) == LOW;
  if (isDown == b.down || now - b.changedAt < 30) return false;
  b.down = isDown;
  b.changedAt = now;
  return isDown;
}

static void pollButtons(uint32_t now) {
  if (justPressed(faceButton, now)) {
    touring = false;
    uint8_t next = (uint8_t)((player.mood() + 1) % FACE_COUNT);
    player.setMood(next, now);
    Serial.printf("face: %s\n", bf::poseName(next));
  }
  if (justPressed(clipButton, now)) {
    touring = false;
    player.play(nextClip, now);
    Serial.printf("clip: %s\n", bf::clipName(nextClip));
    nextClip = (uint8_t)((nextClip + 1) % bf::CLIP_COUNT);
  }
}

// ---------------------------------------------------------------------------
// Serial commands (same names as the XIAO face firmware)
// ---------------------------------------------------------------------------
static char line[64];
static uint8_t lineLen = 0;

static void listNames() {
  Serial.println("moods:");
  for (uint8_t i = bf::MOOD_FIRST; i < bf::MOOD_FIRST + bf::MOOD_COUNT; i++) Serial.printf("  %s\n", bf::poseName(i));
  Serial.println("info states:");
  for (uint8_t i = bf::STATE_FIRST; i < bf::STATE_FIRST + bf::STATE_COUNT; i++) Serial.printf("  %s\n", bf::poseName(i));
  Serial.println("clips:");
  for (uint8_t i = 0; i < bf::clipCount(); i++) Serial.printf("  %s\n", bf::clipName(i));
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
// `bench`: measure on the real chip instead of guessing
// ---------------------------------------------------------------------------

// Draw one face `reps` times into the frame buffer (not sent to the screen).
// Returns the average milliseconds per drawing.
static float msPerDraw(uint8_t face, int reps) {
  uint32_t start = micros();
  for (int i = 0; i < reps; i++) {
    fillFrame(bf::DESK.bg);
    bf::drawPose(canvas, bf::DESK, bf::poseAt(face), (uint32_t)i * 33);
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

static void handleCommand(char* cmd, uint32_t now) {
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
  } else if (!strcmp(verb, "stats")) {
    printStats(now);
  } else if (!strcmp(verb, "bench")) {
    runBench();
    statFrames = 0;   // the bench paused drawing; start the stats over
    statDrawUs = 0;
    statSince = millis();
  } else {
    Serial.println("commands: set_mood <name> | play_clip <name> | look_at <x> <y> | list | demo | stats | bench");
  }
}

// Collect characters into a line; run it on Enter.
static void pollSerial(uint32_t now) {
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

// ---------------------------------------------------------------------------
// Auto tour: next face every 3 s, with a glance or a reaction in between.
// (flip is left out: it stays upside down until unflip plays.)
// ---------------------------------------------------------------------------
static const uint8_t TOUR_CLIPS[] = {bf::CLIP_PET, bf::CLIP_LAND, bf::CLIP_YAWN, bf::CLIP_WAKE};

static void tour(uint32_t now) {
  if (!touring || (int32_t)(now - tourNext) < 0) return;
  tourNext = now + TOUR_STEP_MS;
  uint8_t id = tourIndex % FACE_COUNT;
  player.setMood(id, now);
  Serial.printf("face: %s\n", bf::poseName(id));
  switch (tourIndex % 4) {
    case 1: player.lookAt(-0.8f, 0, now); break;
    case 2: player.lookAt(0, 0, now); break;
    case 3: player.play(TOUR_CLIPS[(tourIndex / 4) % sizeof(TOUR_CLIPS)], now); break;
    default: break;
  }
  tourIndex++;
}

// ---------------------------------------------------------------------------
// Arduino entry points
// ---------------------------------------------------------------------------
void setup() {
  Serial.begin(115200);
  uint32_t t0 = millis();
  while (!Serial && millis() - t0 < 1500) delay(10);   // give the USB serial port a moment

  pinMode(PIN_BUTTON_FACE, INPUT_PULLUP);
  pinMode(PIN_BUTTON_CLIP, INPUT_PULLUP);

  if (bf::DESK.width != W || bf::DESK.height != H) {
    Serial.println("bf::DESK is not 320 x 170; update W and H.");
  }
  if (!startDisplay()) {
    for (;;) {
      Serial.println("Display setup failed (see the message above).");
      delay(2000);
    }
  }
  showTestPattern();
  delay(2500);

  uint32_t now = millis();
  player.play(bf::CLIP_WAKE, now);
  tourNext = now + 1500;
  statSince = now;
  Serial.println("BuddyFace on T-Display-S3 ready. BOOT = next face, KEY = next reaction. Type `list` for names.");
}

void loop() {
  static uint32_t lastFrame = 0;
  uint32_t now = millis();
  pollSerial(now);
  pollButtons(now);
  if (now - lastFrame < FRAME_MS) return;
  lastFrame = now;

  tour(now);
  bf::Pose pose = player.update(now);

  waitForPanel();
  uint32_t drawStart = micros();
  fillFrame(bf::DESK.bg);
  bf::drawPose(canvas, bf::DESK, pose, now);
  statDrawUs += micros() - drawStart;
  statFrames++;
  pushFrame();
}
