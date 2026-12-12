// render_test.cpp -- renders with the C++ library on your computer so
// tests/compare.py can check it against the Python reference.
//
// Build + run (from the repo root):
//   g++ -std=c++17 -O2 -Wall -Wextra -I firmware/lib/BuddyFace/src
//       tests/render_test.cpp firmware/lib/BuddyFace/src/buddy_face.cpp -o out/render_test
//   ./out/render_test out
//
// Writes:
//   out/cpp_poses.bin  every pose on the keychain target, 1024 bytes each (SSD1306 layout)
//   out/cpp_demo.bin   the 30 fps demo (same script as tools/preview.py), 1024 bytes per frame
//   out/cpp_desk.bin   every pose on the Desk Buddy target, 320*170*3 bytes each (RGB)

#include <stdio.h>
#include <string.h>

#include <string>
#include <vector>

#include "buddy_face.h"

using namespace bf;

// A 24-bit RGB canvas for the color (Desk Buddy) target.
struct RgbBuffer {
  int w, h;
  uint32_t bg;
  std::vector<uint8_t> px;
  RgbBuffer(int w_, int h_, uint32_t bg_) : w(w_), h(h_), bg(bg_), px((size_t)w_ * h_ * 3) { clear(); }
  void clear() {
    for (int i = 0; i < w * h; i++) {
      px[i * 3] = (bg >> 16) & 255;
      px[i * 3 + 1] = (bg >> 8) & 255;
      px[i * 3 + 2] = bg & 255;
    }
  }
  static void span(void* ctx, int y, int x0, int x1, uint32_t color) {
    RgbBuffer* self = static_cast<RgbBuffer*>(ctx);
    uint32_t c = color == COLOR_BG ? self->bg : color;
    for (int x = x0; x <= x1; x++) {
      uint8_t* p = &self->px[((size_t)y * self->w + x) * 3];
      p[0] = (c >> 16) & 255;
      p[1] = (c >> 8) & 255;
      p[2] = c & 255;
    }
  }
  Canvas canvas() { return Canvas{w, h, &RgbBuffer::span, this}; }
};

struct Event {
  uint32_t t;
  char kind;          // 'm' = set mood, 'p' = play clip, 'l' = look at
  const char* name;
  float x, y;
};

// Must match DEMO_SCRIPT in tools/preview.py.
static const Event SCRIPT[] = {
    {0, 'm', "neutral", 0, 0},   {900, 'l', "", -1, 0},       {1500, 'l', "", 1, -0.4f},  {2100, 'l', "", 0, 0},
    {2700, 'p', "pet", 0, 0},    {4400, 'm', "happy", 0, 0},  {5600, 'm', "curious", 0, 0}, {6300, 'l', "", 0.8f, 0},
    {7000, 'l', "", 0, 0},       {7300, 'm', "startled", 0, 0}, {8200, 'p', "land", 0, 0}, {9700, 'm', "neutral", 0, 0},
    {10300, 'p', "flip", 0, 0},  {11700, 'p', "unflip", 0, 0}, {12400, 'm', "dizzy", 0, 0}, {13700, 'm', "love", 0, 0},
    {15000, 'm', "sleepy", 0, 0}, {15400, 'p', "yawn", 0, 0},  {17700, 'p', "wake", 0, 0}, {18400, 'm', "laughing", 0, 0},
    {19600, 'm', "thinking", 0, 0}, {21000, 'm', "neutral", 0, 0},
};

int main(int argc, char** argv) {
  std::string dir = argc > 1 ? argv[1] : "out";
  uint8_t buf[128 * 64 / 8];
  MonoBuffer fb(buf, 128, 64);

  FILE* f = fopen((dir + "/cpp_poses.bin").c_str(), "wb");
  if (!f) { perror("cpp_poses.bin"); return 1; }
  for (int i = 0; i < poseCount(); i++) {
    fb.clear();
    drawPose(fb.canvas(), KEYCHAIN, poseAt((uint8_t)i), 0);
    fwrite(buf, 1, sizeof(buf), f);
  }
  fclose(f);

  f = fopen((dir + "/cpp_demo.bin").c_str(), "wb");
  Player player;
  size_t next = 0, frames = 0;
  for (uint32_t now = 0; now < 22000; now += 33) {
    while (next < sizeof(SCRIPT) / sizeof(SCRIPT[0]) && SCRIPT[next].t <= now) {
      const Event& e = SCRIPT[next++];
      if (e.kind == 'm') player.setMood(e.name, now);
      else if (e.kind == 'p') player.play(e.name, now);
      else player.lookAt(e.x, e.y, now);
    }
    Pose pose = player.update(now);
    fb.clear();
    drawPose(fb.canvas(), KEYCHAIN, pose, now);
    fwrite(buf, 1, sizeof(buf), f);
    frames++;
  }
  fclose(f);

  f = fopen((dir + "/cpp_desk.bin").c_str(), "wb");
  RgbBuffer rgb(DESK.width, DESK.height, DESK.bg);
  for (int i = 0; i < poseCount(); i++) {
    rgb.clear();
    drawPose(rgb.canvas(), DESK, poseAt((uint8_t)i), 0);
    fwrite(rgb.px.data(), 1, rgb.px.size(), f);
  }
  fclose(f);

  printf("rendered %d poses, %zu demo frames, sizeof(Pose)=%zu bytes, pose table=%zu bytes\n", poseCount(), frames,
         sizeof(Pose), sizeof(Pose) * poseCount());
  return 0;
}
