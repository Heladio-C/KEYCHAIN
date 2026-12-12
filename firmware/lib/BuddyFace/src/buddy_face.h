// buddy_face.h -- face renderer + animation player for Desk Buddy and Keychain Buddy.
//
// This is the C++ twin of buddy_face/face.py. Same algorithm, same numbers, so
// the desktop preview matches the screen pixel for pixel (tests/compare.py
// checks this). The faces themselves live in expressions_data.h, which is
// GENERATED from buddy_face/expressions.py -- edit the Python, then run
// `python tools/gen_header.py`.
//
// Quick start (Keychain, Adafruit_SSD1306):
//
//   bf::MonoBuffer fb(display.getBuffer(), 128, 64);   // draw straight into the driver's buffer
//   bf::Player player;
//   player.setMood(bf::POSE_HAPPY, millis());
//   ...every frame:
//   bf::Pose pose = player.update(millis());
//   fb.clear();
//   bf::drawPose(fb.canvas(), bf::KEYCHAIN, pose, millis());
//   display.display();
//
// No Arduino dependencies: the renderer only emits horizontal "spans", and a
// Canvas decides what a span means (set bits in a 1-bit buffer, or call a TFT's
// drawFastHLine). That is how one renderer serves both screens.

#pragma once

#include <stdint.h>

#include "expressions_ids.h"   // PoseId, ClipId, GlyphId enums (generated)

#define BF_MAX_ACC 4    // accessories per pose (gen_header.py checks the data fits)
#define BF_MAX_PTS 64   // points per polygon (round rect + lid clip + wave fits easily)

namespace bf {

// ---------------------------------------------------------------------------
// Enumerations -- same order as the lists at the top of expressions.py
// ---------------------------------------------------------------------------

enum Shape : uint8_t { SHAPE_RECT, SHAPE_ARC, SHAPE_STAR, SHAPE_HEART, SHAPE_SPIRAL, SHAPE_CROSS };
enum Motion : uint8_t {
  MOTION_DRIFT, MOTION_STILL, MOTION_SHAKE, MOTION_JITTER, MOTION_BOB,
  MOTION_BOUNCE, MOTION_SPIN, MOTION_WAVE, MOTION_DART
};
enum AccKind : uint8_t { ACC_GLYPH, ACC_BAR, ACC_DOTS, ACC_SPINNER, ACC_NUMBER };
enum Ease : uint8_t { EASE_INOUT, EASE_OUT, EASE_BACK, EASE_LINEAR };
enum PartKind : uint8_t { PART_FILL, PART_STROKE };
enum PartFlags : uint8_t { PART_ERASE = 1, PART_MONO_ONLY = 2, PART_COLOR_ONLY = 4 };

static const uint32_t COLOR_BG = 0xFF000000u;    // span color meaning "paint the background"
static const uint32_t COLOR_NONE = 0xFE000000u;  // "no color set: inherit from the pose"
static const uint8_t GLYPH_NONE = 0xFF;

// ---------------------------------------------------------------------------
// Data types (see the matching Python dataclasses for field-by-field docs)
// ---------------------------------------------------------------------------

// One eye, in design units (the 320 x 170 face from the design sheets).
struct Eye {
  uint8_t shape;   // Shape
  float x, y;      // offset from the eye's home center
  float w, h;      // size (rect: negative h = upside down; arc: negative h = U shape)
  float r;         // corner radius (rect)
  float stroke;    // line thickness (arc, spiral, cross)
  float lidOut;    // top edge drop on the outer side
  float lidIn;     // top edge drop on the inner (nose) side
  float tilt;      // degrees, + = clockwise
  float wave;      // wobble amplitude on the top edge (rect)
};

// One accessory drawn after the eyes.
struct Acc {
  uint8_t kind;    // AccKind
  uint8_t glyph;   // GlyphId for ACC_GLYPH, else GLYPH_NONE
  float x, y;      // anchor (design units)
  float size;      // scale / bar length / spinner radius
  float value;     // bar fill 0..1, or the number to print
  uint32_t color;  // 0xRRGGBB or COLOR_NONE
};

// A whole face.
struct Pose {
  Eye left, right;
  uint32_t color;     // 0xRRGGBB mood color
  float level;        // brightness 0..1
  float faceTilt;     // degrees around the face center
  float dx, dy;       // whole-face shift
  uint8_t motion;     // Motion
  uint16_t blinkMin;  // ms between random blinks; both 0 = never blink
  uint16_t blinkMax;
  uint8_t accCount;
  Acc acc[BF_MAX_ACC];
};

struct Key { uint16_t t; uint8_t pose; uint8_t ease; };          // clip keyframe
struct Clip { uint16_t firstKey; uint8_t keyCount; bool hold; };  // reaction clip
struct GlyphPart { uint8_t kind; uint8_t flags; float width; uint32_t color; uint16_t firstPt; uint16_t ptCount; };
struct Glyph { uint16_t firstPart; uint8_t partCount; };

// ---------------------------------------------------------------------------
// Screens and canvases
// ---------------------------------------------------------------------------

// Describes one physical screen.
struct Target {
  int16_t width, height;  // pixels
  float scale;            // pixels per design unit
  float ox, oy;           // pixel offset after scaling
  bool mono;              // 1-bit screen: colors collapse to on/off
  uint32_t bg;            // background color (color screens)
  bool glow;              // draw the halo behind the eyes (color screens)
};

extern const Target KEYCHAIN;  // 128 x 64 SSD1306, scale 0.4, face lifted 6 px into the yellow band
extern const Target DESK;      // 320 x 170 T-Display-S3, 1:1 with the design, with glow

// A Canvas receives horizontal spans: "paint pixels x0..x1 on row y".
// color is 0xRRGGBB or COLOR_BG. ctx is whatever the span function needs.
typedef void (*SpanFn)(void* ctx, int y, int x0, int x1, uint32_t color);
struct Canvas {
  int width, height;
  SpanFn span;
  void* ctx;
};

// A 1-bit framebuffer in the SSD1306 page layout:
// pixel (x, y) is bit (y % 8) of byte  x + (y / 8) * width.
// Adafruit_SSD1306::getBuffer() uses this exact layout, so you can wrap it.
class MonoBuffer {
 public:
  // buf: width * height / 8 bytes (1024 for 128x64). Not copied; you keep ownership.
  MonoBuffer(uint8_t* buf, int width, int height);
  void clear();                    // all pixels off
  bool get(int x, int y) const;    // true if pixel (x, y) is on
  Canvas canvas();                 // a Canvas that draws into this buffer
  uint8_t* data() { return buf_; }

 private:
  static void spanFn(void* ctx, int y, int x0, int x1, uint32_t color);
  uint8_t* buf_;
  int width_, height_;
};

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------

// Draw a whole face onto canvas (does NOT clear it first).
//   target : KEYCHAIN, DESK or your own Target
//   pose   : usually Player::update()'s result
//   animMs : clock for looping details (thinking dots, spinner, wobble) -- pass millis()
void drawPose(const Canvas& canvas, const Target& target, const Pose& pose, uint32_t animMs);

// SSD1306 contrast register value (0..255) for a pose's brightness. 1.0 -> 0xCF.
uint8_t contrastFor(const Pose& pose);

// ---------------------------------------------------------------------------
// Interpolation
// ---------------------------------------------------------------------------

float ease(uint8_t kind, float t);                       // easing curve, t clamped to 0..1
uint32_t mixColor(uint32_t a, uint32_t b, float t);      // per-channel blend, clamped
Eye lerpEye(const Eye& a, const Eye& b, float t);        // squash-swap when shapes differ
Pose lerpPose(const Pose& a, const Pose& b, float t);    // whole-face blend

// ---------------------------------------------------------------------------
// The expression tables (generated)
// ---------------------------------------------------------------------------

uint8_t poseCount();
const Pose& poseAt(uint8_t id);
const char* poseName(uint8_t id);
int findPose(const char* name);   // -1 if unknown
uint8_t clipCount();
const char* clipName(uint8_t id);
int findClip(const char* name);   // -1 if unknown

// ---------------------------------------------------------------------------
// The player
// ---------------------------------------------------------------------------

// Runs the face: mood transitions, reaction clips, blinking, gaze and motion.
// All times are milliseconds from millis() (wrap-around safe).
class Player {
 public:
  explicit Player(uint32_t seed = 0x2545F491u);

  // Ease to a mood or info state over 250 ms. During a clip, the new mood is
  // waiting for it when the clip ends.
  void setMood(uint8_t poseId, uint32_t now);
  bool setMood(const char* name, uint32_t now);   // false if the name is unknown

  // Start a reaction clip, interrupting any clip already playing.
  void play(uint8_t clipId, uint32_t now);
  bool play(const char* name, uint32_t now);      // false if the name is unknown

  // Glance toward (x, y), each -1..1 (left/up negative). Takes 160 ms.
  void lookAt(float x, float y, uint32_t now);

  // Compute the face for this frame. Call once per frame, then drawPose().
  Pose update(uint32_t now);

  uint8_t mood() const { return mood_; }
  int clip() const { return clip_; }   // -1 when no clip is playing

 private:
  uint32_t rand();
  void gaze(uint32_t now, float& gx, float& gy) const;
  Pose base(uint32_t now);

  uint32_t rng_;
  uint8_t mood_;
  bool hasFrom_;
  Pose from_;
  uint32_t transT0_;
  int clip_;
  uint32_t clipT0_;
  Pose clipFrom_;
  float gazeFrom_[2], gazeTo_[2];
  uint32_t gazeT0_;
  bool blinked_;
  uint32_t blinkT0_;
  uint32_t nextBlink_;
  bool secondPending_;
  uint32_t secondBlink_;
  Pose last_;
};

}  // namespace bf
