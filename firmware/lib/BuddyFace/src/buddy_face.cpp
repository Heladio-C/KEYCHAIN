// buddy_face.cpp -- see buddy_face.h. Mirrors buddy_face/face.py step for step;
// if you change an algorithm here, change it there too (tests/compare.py will
// tell you if they drift apart).

#include "buddy_face.h"

#include <math.h>
#include <string.h>

#include "expressions_data.h"

namespace bf {

// ---------------------------------------------------------------------------
// Constants (identical to face.py)
// ---------------------------------------------------------------------------

namespace {

const int SEG_CORNER = 8;    // segments per rounded corner
const int SEG_DISC = 16;     // points on a small filled circle (dots, spinner)
const int SEG_ARC = 16;      // segments along a happy arc
const int SEG_SPIRAL = 64;   // segments along a spiral
const int SEG_STAR = 6;      // points per star edge
const int SEG_HEART = 40;    // points around a heart
const int SEG_WAVE = 10;     // segments along a wavy top edge
const float SPIRAL_TURNS = 2.75f;
const float HEART_YMIN = -11.92f, HEART_YMAX = 17.0f;
const float PI_F = 3.14159265358979f;
const float DEG = PI_F / 180.0f;
const float HOME_LX = 105.0f, HOME_LY = 85.0f, HOME_RX = 215.0f, HOME_RY = 85.0f;
const float FACE_CX = 160.0f, FACE_CY = 85.0f;
const uint32_t TRANSITION_MS = 250;

struct Pt { float x, y; };

inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }

// sin() of a repeating clock; taking the modulo first keeps floats exact for days of uptime.
inline float waveAt(uint32_t now, uint32_t periodMs, float offset = 0.0f) {
  return sinf(2.0f * PI_F * (float)(now % periodMs) / (float)periodMs + offset);
}

// Everything needed to map design units to pixels for one frame.
struct Ctx {
  const Canvas* canvas;
  const Target* target;
  const Pose* pose;
  bool tilted;
  float cosT, sinT;
};

// Rotate points around (cx, cy) by deg degrees, + = clockwise on screen.
void rotatePts(Pt* pts, int n, float cx, float cy, float deg) {
  if (deg == 0.0f) return;
  float a = deg * DEG, c = cosf(a), s = sinf(a);
  for (int i = 0; i < n; i++) {
    float x = pts[i].x - cx, y = pts[i].y - cy;
    pts[i].x = cx + x * c - y * s;
    pts[i].y = cy + x * s + y * c;
  }
}

// Design units -> pixels: face tilt, face shift, then the target's scale + offset.
void toPx(const Ctx& k, Pt* pts, int n) {
  const Pose& p = *k.pose;
  const Target& t = *k.target;
  for (int i = 0; i < n; i++) {
    float x = pts[i].x, y = pts[i].y;
    if (k.tilted) {
      float rx = x - FACE_CX, ry = y - FACE_CY;
      x = FACE_CX + rx * k.cosT - ry * k.sinT;
      y = FACE_CY + rx * k.sinT + ry * k.cosT;
    }
    pts[i].x = (x + p.dx) * t.scale + t.ox;
    pts[i].y = (y + p.dy) * t.scale + t.oy;
  }
}

// ---------------------------------------------------------------------------
// Rasterizing
// ---------------------------------------------------------------------------

const int SUB = 16;  // sub-pixel grid: polygon points are snapped to 1/16 px before filling

// Floor / ceil division for a positive divisor (C++ '/' truncates toward zero).
inline int64_t floorDiv(int64_t a, int64_t b) {
  int64_t q = a / b;
  if ((a % b) != 0 && a < 0) q--;
  return q;
}
inline int64_t ceilDiv(int64_t a, int64_t b) { return -floorDiv(-a, b); }
// The same in 32 bits (the ESP32-S3 has a hardware divider for these).
inline int32_t floorDiv32(int32_t a, int32_t b) {
  int32_t q = a / b;
  if ((a % b) != 0 && a < 0) q--;
  return q;
}
inline int32_t ceilDiv32(int32_t a, int32_t b) { return -floorDiv32(-a, b); }

// Even-odd scanline fill: for each row, intersect the row's center line with every
// edge, sort the crossings, paint between pairs. Pixel centers inside are painted.
// Points are snapped to a 1/16 px grid and crossings use integer math only, so the
// result is exact and matches face.py even when an edge hits a pixel center.
void fillPolygon(const Canvas& c, const Pt* pts, int n, uint32_t color) {
  if (n < 3) return;
  int32_t qx[BF_MAX_PTS + 1], qy[BF_MAX_PTS + 1];
  if (n > BF_MAX_PTS + 1) n = BF_MAX_PTS + 1;
  int32_t miny = 0, maxy = 0;
  for (int i = 0; i < n; i++) {
    qx[i] = (int32_t)floorf(clampf(pts[i].x, -100000.0f, 100000.0f) * SUB + 0.5f);
    qy[i] = (int32_t)floorf(clampf(pts[i].y, -100000.0f, 100000.0f) * SUB + 0.5f);
    if (i == 0 || qy[i] < miny) miny = qy[i];
    if (i == 0 || qy[i] > maxy) maxy = qy[i];
  }
  const int32_t half = SUB / 2;
  int y0 = (int)ceilDiv(miny - half, SUB);
  int y1 = (int)floorDiv(maxy - half, SUB);
  if (y0 < 0) y0 = 0;
  if (y1 > c.height - 1) y1 = c.height - 1;
  // Within +-512 px (and canvases up to 1024 px) every product below fits in 32 bits,
  // and the ESP32-S3 divides 32-bit numbers in hardware. 64-bit division is a slow
  // software routine there, so it is only the fallback. Both give the same answer.
  int32_t maxAbs = 0;
  for (int i = 0; i < n; i++) {
    int32_t ax = qx[i] < 0 ? -qx[i] : qx[i], ay = qy[i] < 0 ? -qy[i] : qy[i];
    if (ax > maxAbs) maxAbs = ax;
    if (ay > maxAbs) maxAbs = ay;
  }
  const bool fits32 = maxAbs <= 512 * SUB && c.height <= 1024;
  int32_t xs[BF_MAX_PTS];
  for (int y = y0; y <= y1; y++) {
    int32_t sy = y * SUB + half;
    int m = 0;
    for (int i = 0, j = n - 1; i < n; j = i++) {
      int32_t xi = qx[i], yi = qy[i], xj = qx[j], yj = qy[j];
      if ((yi <= sy && sy < yj) || (yj <= sy && sy < yi)) {
        if (m >= BF_MAX_PTS) continue;
        if (fits32) {
          int32_t d = yj - yi;
          int32_t num = xi * d + (sy - yi) * (xj - xi) - half * d;
          int32_t den = SUB * d;
          if (den < 0) { num = -num; den = -den; }
          xs[m++] = ceilDiv32(num, den);
        } else {
          int64_t d = (int64_t)yj - yi;
          int64_t num = (int64_t)xi * d + (int64_t)(sy - yi) * (xj - xi) - (int64_t)half * d;
          int64_t den = (int64_t)SUB * d;
          if (den < 0) { num = -num; den = -den; }
          xs[m++] = (int32_t)ceilDiv(num, den);
        }
      }
    }
    for (int i = 1; i < m; i++) {  // insertion sort: m is tiny
      int32_t v = xs[i];
      int j = i - 1;
      while (j >= 0 && xs[j] > v) { xs[j + 1] = xs[j]; j--; }
      xs[j + 1] = v;
    }
    for (int q = 0; q + 1 < m; q += 2) {
      int a = xs[q], b = xs[q + 1] - 1;
      if (a < 0) a = 0;
      if (b > c.width - 1) b = c.width - 1;
      if (b >= a) c.span(c.ctx, y, a, b, color);
    }
  }
}

void discPts(Pt* out, float cx, float cy, float r) {
  for (int k = 0; k < SEG_DISC; k++) {
    float a = 2.0f * PI_F * k / SEG_DISC;
    out[k].x = cx + r * cosf(a);
    out[k].y = cy + r * sinf(a);
  }
}

// ---------------------------------------------------------------------------
// Thick lines ("strokes")
//
// A stroke segment widened by h on every side, with round ends, is a "capsule".
// A whole stroke is the union of its segments' capsules, which also gives round
// joins and caps. For each pixel row we work out exactly which pixel centers each
// capsule covers. A capsule is convex, so that is always one run of pixels. Then
// the runs are merged and each merged run is painted once.
//
// Everything is whole numbers on the 1/16 px grid (no rounding), so face.py makes
// exactly the same choices. All products stay below 2^31 for canvases up to
// 1024 px, so the ESP32-S3 can use its fast 32-bit divide.
// ---------------------------------------------------------------------------

const int STROKE_MAX_PTS = 96;        // longest polyline (the spiral uses 65 points)
const float STROKE_LIMIT = 512.0f;    // points and half widths are clamped to +-512 px

// Largest m with m * m <= v. sqrtf gets close; the loops make it exact.
inline int64_t isqrt64(int64_t v) {
  if (v <= 0) return 0;
  int64_t m = (int64_t)sqrtf((float)v);
  while (m * m > v) m--;
  while ((m + 1) * (m + 1) <= v) m++;
  return m;
}
// The same for v < 2^30 with 32-bit math (used once per row per round end).
inline int32_t isqrt32(int32_t v) {
  if (v <= 0) return 0;
  int32_t m = (int32_t)sqrtf((float)v);
  while (m * m > v) m--;
  while ((m + 1) * (m + 1) <= v) m++;
  return m;
}

struct Capsule {
  int32_t ax, ay, bx, by;  // segment end points (1/16 px)
  int32_t dx, dy, l2;      // B - A and its squared length
  int32_t m;               // isqrt(h^2 * l2): how far `cross` may go for the straight part
  int32_t ylo, yhi;        // the capsule only touches row centers in [ylo, yhi]
};

// Narrow [ulo, uhi] to the whole numbers u with lo <= a * u <= hi.
// Returns false when nothing is left.
inline bool narrowLinear(int32_t a, int32_t lo, int32_t hi, int32_t& ulo, int32_t& uhi) {
  if (a == 0) return lo <= 0 && 0 <= hi && ulo <= uhi;   // holds for every u, or for none
  if (a < 0) {                                           // a*u in [lo, hi]  <=>  (-a)*u in [-hi, -lo]
    a = -a;
    int32_t t = lo;
    lo = -hi;
    hi = -t;
  }
  int32_t l = ceilDiv32(lo, a), h = floorDiv32(hi, a);
  if (l > ulo) ulo = l;
  if (h < uhi) uhi = h;
  return ulo <= uhi;
}

// The x range (1/16 px, inclusive) of points on the row line y = sy that capsule
// c covers, considering whole-number x only. Returns false if it covers none.
// A point is covered when its distance to the segment is <= h. That is the union of:
//   * the two round ends: (x - ax)^2 + (sy - ay)^2 <= h^2  (same for B)
//   * the straight part: 0 <= dot <= l2 and |cross| <= h * length, where for
//     u = x - ax:  dot = u*dx + ry*dy  and  cross = u*dy - ry*dx  (ry = sy - ay)
bool capsuleRow(const Capsule& c, int32_t h, int32_t sy, int32_t& xlo, int32_t& xhi) {
  bool any = false;
  for (int e = 0; e < 2; e++) {
    int32_t ex = e ? c.bx : c.ax;
    int32_t ry = sy - (e ? c.by : c.ay);
    if (ry < -h || ry > h) continue;
    int32_t r = isqrt32(h * h - ry * ry);   // h <= 512 px, so this stays below 2^26
    if (!any || ex - r < xlo) xlo = ex - r;
    if (!any || ex + r > xhi) xhi = ex + r;
    any = true;
  }
  if (c.l2 > 0) {
    int32_t ry = sy - c.ay;
    int32_t ulo = INT32_MIN, uhi = INT32_MAX;
    if (narrowLinear(c.dx, -ry * c.dy, c.l2 - ry * c.dy, ulo, uhi) &&
        narrowLinear(c.dy, ry * c.dx - c.m, ry * c.dx + c.m, ulo, uhi)) {
      if (!any || c.ax + ulo < xlo) xlo = c.ax + ulo;
      if (!any || c.ax + uhi > xhi) xhi = c.ax + uhi;
      any = true;
    }
  }
  return any;
}

// Thick polyline with round joins and caps (pixel coordinates).
void strokePolyline(const Canvas& c, const Pt* pts, int n, float width, uint32_t color) {
  if (n < 1) return;
  if (n > STROKE_MAX_PTS) n = STROKE_MAX_PTS;
  const int32_t half = SUB / 2;
  int32_t h = (int32_t)floorf(clampf(width / 2.0f, 0.0f, STROKE_LIMIT) * SUB + 0.5f);
  if (h <= 0) return;

  // Snap the points to the 1/16 px grid and build one capsule per segment
  // (a single point becomes one round dot).
  int32_t qx[STROKE_MAX_PTS], qy[STROKE_MAX_PTS];
  for (int i = 0; i < n; i++) {
    qx[i] = (int32_t)floorf(clampf(pts[i].x, -STROKE_LIMIT, STROKE_LIMIT) * SUB + 0.5f);
    qy[i] = (int32_t)floorf(clampf(pts[i].y, -STROKE_LIMIT, STROKE_LIMIT) * SUB + 0.5f);
  }
  Capsule caps[STROKE_MAX_PTS];
  int nc = n > 1 ? n - 1 : 1;
  int32_t ymin = 0, ymax = 0;
  for (int i = 0; i < nc; i++) {
    int j = n > 1 ? i + 1 : i;
    Capsule& k = caps[i];
    k.ax = qx[i];
    k.ay = qy[i];
    k.bx = qx[j];
    k.by = qy[j];
    k.dx = k.bx - k.ax;
    k.dy = k.by - k.ay;
    k.l2 = k.dx * k.dx + k.dy * k.dy;
    k.m = (int32_t)isqrt64((int64_t)h * h * k.l2);
    k.ylo = (k.ay < k.by ? k.ay : k.by) - h;
    k.yhi = (k.ay > k.by ? k.ay : k.by) + h;
    if (i == 0 || k.ylo < ymin) ymin = k.ylo;
    if (i == 0 || k.yhi > ymax) ymax = k.yhi;
  }

  int y0 = ceilDiv32(ymin - half, SUB);
  int y1 = floorDiv32(ymax - half, SUB);
  if (y0 < 0) y0 = 0;
  if (y1 > c.height - 1) y1 = c.height - 1;

  int16_t runA[STROKE_MAX_PTS], runB[STROKE_MAX_PTS];
  for (int y = y0; y <= y1; y++) {
    int32_t sy = y * SUB + half;   // row center
    int nr = 0;
    for (int i = 0; i < nc; i++) {
      const Capsule& k = caps[i];
      if (sy < k.ylo || sy > k.yhi) continue;
      int32_t xlo, xhi;
      if (!capsuleRow(k, h, sy, xlo, xhi)) continue;
      int32_t a = ceilDiv32(xlo - half, SUB);   // first pixel whose center is inside
      int32_t b = floorDiv32(xhi - half, SUB);  // last one
      if (a < 0) a = 0;
      if (b > c.width - 1) b = c.width - 1;
      if (a > b) continue;
      int p = nr++;                             // insertion sort by start
      while (p > 0 && runA[p - 1] > a) {
        runA[p] = runA[p - 1];
        runB[p] = runB[p - 1];
        p--;
      }
      runA[p] = (int16_t)a;
      runB[p] = (int16_t)b;
    }
    // Merge runs that overlap or touch, paint each merged run once.
    int i = 0;
    while (i < nr) {
      int a = runA[i], b = runB[i];
      for (i++; i < nr && runA[i] <= b + 1; i++)
        if (runB[i] > b) b = runB[i];
      c.span(c.ctx, y, a, b, color);
    }
  }
}

// Draw a design-space fill / stroke (pts is modified in place).
void fillDesign(const Ctx& k, Pt* pts, int n, uint32_t color) {
  toPx(k, pts, n);
  fillPolygon(*k.canvas, pts, n, color);
}
void strokeDesign(const Ctx& k, Pt* pts, int n, float width, uint32_t color) {
  toPx(k, pts, n);
  strokePolyline(*k.canvas, pts, n, width * k.target->scale, color);
}

// ---------------------------------------------------------------------------
// Shape builders (design units) -- each returns the point count
// ---------------------------------------------------------------------------

int roundRect(Pt* out, float cx, float cy, float w, float h, float r, float wave, float phase) {
  if (w < 0) w = 0;
  if (h < 0) h = 0;
  r = fmaxf(0.0f, fminf(r, fminf(w / 2, h / 2)));
  float x0 = cx - w / 2, x1 = cx + w / 2, y0 = cy - h / 2, y1 = cy + h / 2;
  const float corners[4][3] = {{x0 + r, y0 + r, 180.0f}, {x1 - r, y0 + r, 270.0f},
                               {x1 - r, y1 - r, 0.0f}, {x0 + r, y1 - r, 90.0f}};
  int n = 0;
  for (int i = 0; i < 4; i++) {
    for (int k = 0; k <= SEG_CORNER; k++) {
      float a = (corners[i][2] + 90.0f * k / SEG_CORNER) * DEG;
      out[n].x = corners[i][0] + r * cosf(a);
      out[n].y = corners[i][1] + r * sinf(a);
      n++;
    }
    if (i == 0 && wave != 0.0f) {
      for (int k = 1; k < SEG_WAVE; k++) {
        float u = (float)k / SEG_WAVE;
        out[n].x = x0 + r + u * (w - 2 * r);
        out[n].y = y0 + wave * sinf(2 * PI_F * u + phase) * sinf(PI_F * u);
        n++;
      }
    }
  }
  return n;
}

// Keep only the part of the polygon below the line through (ax, ay)-(bx, by): eyelids.
int clipBelow(Pt* pts, int n, float ax, float ay, float bx, float by) {
  if (ax == bx) return n;
  float slope = (by - ay) / (bx - ax);
  Pt out[BF_MAX_PTS];
  int m = 0;
  for (int i = 0; i < n; i++) {
    Pt p = pts[i], q = pts[(i + 1) % n];
    float sp = (p.y - ay) - slope * (p.x - ax);
    float sq = (q.y - ay) - slope * (q.x - ax);
    if (sp >= 0 && m < BF_MAX_PTS) out[m++] = p;
    if ((sp >= 0) != (sq >= 0) && m < BF_MAX_PTS) {
      float t = sp / (sp - sq);
      out[m].x = p.x + (q.x - p.x) * t;
      out[m].y = p.y + (q.y - p.y) * t;
      m++;
    }
  }
  memcpy(pts, out, sizeof(Pt) * m);
  return m;
}

int arcPts(Pt* out, float cx, float cy, float w, float h) {
  float p0x = cx - w / 2, p0y = cy + h / 2, p1x = cx, p1y = cy - h / 2, p2x = cx + w / 2, p2y = cy + h / 2;
  for (int k = 0; k <= SEG_ARC; k++) {
    float t = (float)k / SEG_ARC, u = 1 - t;
    out[k].x = u * u * p0x + 2 * u * t * p1x + t * t * p2x;
    out[k].y = u * u * p0y + 2 * u * t * p1y + t * t * p2y;
  }
  return SEG_ARC + 1;
}

int starPts(Pt* out, float cx, float cy, float w, float h) {
  float a = w / 2, b = h / 2;
  const float tips[4][2] = {{a, 0.0f}, {0.0f, b}, {-a, 0.0f}, {0.0f, -b}};
  const float kk = 0.14f;
  int n = 0;
  for (int i = 0; i < 4; i++) {
    const float* p0 = tips[i];
    const float* p2 = tips[(i + 1) % 4];
    float sx = (p0[0] + p2[0]) > 0 ? 1.0f : -1.0f;
    float sy = (p0[1] + p2[1]) > 0 ? 1.0f : -1.0f;
    float p1x = kk * sx * a, p1y = kk * sy * b;
    for (int j = 0; j < SEG_STAR; j++) {
      float t = (float)j / SEG_STAR, u = 1 - t;
      out[n].x = cx + u * u * p0[0] + 2 * u * t * p1x + t * t * p2[0];
      out[n].y = cy + u * u * p0[1] + 2 * u * t * p1y + t * t * p2[1];
      n++;
    }
  }
  return n;
}

int heartPts(Pt* out, float cx, float cy, float w, float h) {
  float mid = (HEART_YMIN + HEART_YMAX) / 2, span = HEART_YMAX - HEART_YMIN;
  for (int k = 0; k < SEG_HEART; k++) {
    float t = 2 * PI_F * k / SEG_HEART;
    float s = sinf(t);
    float x = 16 * (s * s * s);
    float y = -(13 * cosf(t) - 5 * cosf(2 * t) - 2 * cosf(3 * t) - cosf(4 * t));
    out[k].x = cx + x / 32 * w;
    out[k].y = cy + (y - mid) / span * h;
  }
  return SEG_HEART;
}

int spiralPts(Pt* out, float cx, float cy, float w, float h, float stroke) {
  float rx = fmaxf(w / 2 - stroke / 2, 0.0f), ry = fmaxf(h / 2 - stroke / 2, 0.0f);
  for (int k = 0; k <= SEG_SPIRAL; k++) {
    float u = (float)k / SEG_SPIRAL;
    float a = u * SPIRAL_TURNS * 2 * PI_F;
    out[k].x = cx + rx * u * cosf(a);
    out[k].y = cy + ry * u * sinf(a);
  }
  return SEG_SPIRAL + 1;
}

// ---------------------------------------------------------------------------
// Eyes, glyphs, accessories
// ---------------------------------------------------------------------------

uint32_t shade(const Ctx& k, uint32_t color) {
  if (k.target->mono || color == COLOR_BG) return color;
  return mixColor(k.target->bg, color, clampf(k.pose->level, 0.0f, 1.0f));
}

void drawEye(const Ctx& k, const Eye& e, float hx, float hy, int side, float phase, uint32_t color) {
  float cx = hx + e.x, cy = hy + e.y;
  Pt pts[SEG_SPIRAL + 1 > BF_MAX_PTS ? SEG_SPIRAL + 1 : BF_MAX_PTS];
  int n;
  switch (e.shape) {
    case SHAPE_RECT: {
      float h = fabsf(e.h);
      n = roundRect(pts, cx, cy, e.w, h, e.r, e.wave, phase);
      if (e.lidOut > 0 || e.lidIn > 0) {
        float top = cy - h / 2;
        float ax = cx + side * e.w / 2, bx = cx - side * e.w / 2;
        n = clipBelow(pts, n, ax, top + e.lidOut, bx, top + e.lidIn);
      }
      if (e.h < 0) for (int i = 0; i < n; i++) pts[i].y = 2 * cy - pts[i].y;
      rotatePts(pts, n, cx, cy, e.tilt);
      fillDesign(k, pts, n, color);
      break;
    }
    case SHAPE_ARC:
      n = arcPts(pts, cx, cy, e.w, e.h);
      rotatePts(pts, n, cx, cy, e.tilt);
      strokeDesign(k, pts, n, e.stroke, color);
      break;
    case SHAPE_STAR:
      n = starPts(pts, cx, cy, e.w, e.h);
      rotatePts(pts, n, cx, cy, e.tilt);
      fillDesign(k, pts, n, color);
      break;
    case SHAPE_HEART:
      n = heartPts(pts, cx, cy, e.w, e.h);
      rotatePts(pts, n, cx, cy, e.tilt);
      fillDesign(k, pts, n, color);
      break;
    case SHAPE_SPIRAL:
      n = spiralPts(pts, cx, cy, e.w, e.h, e.stroke);
      rotatePts(pts, n, cx, cy, e.tilt);
      strokeDesign(k, pts, n, e.stroke, color);
      break;
    case SHAPE_CROSS: {
      Pt a[2] = {{cx - e.w / 2, cy - e.h / 2}, {cx + e.w / 2, cy + e.h / 2}};
      Pt b[2] = {{cx + e.w / 2, cy - e.h / 2}, {cx - e.w / 2, cy + e.h / 2}};
      rotatePts(a, 2, cx, cy, e.tilt);
      rotatePts(b, 2, cx, cy, e.tilt);
      strokeDesign(k, a, 2, e.stroke, color);
      strokeDesign(k, b, 2, e.stroke, color);
      break;
    }
    default:
      break;
  }
}

void drawEyes(const Ctx& k, float phase) {
  const Pose& p = *k.pose;
  if (k.target->glow && !k.target->mono) {
    const float strength[3] = {0.10f, 0.18f, 0.28f};
    for (int layer = 0; layer < 3; layer++) {
      int g = 3 - layer;
      uint32_t col = shade(k, mixColor(k.target->bg, p.color, strength[layer]));
      for (int s = 0; s < 2; s++) {
        Eye big = s == 0 ? p.left : p.right;
        big.w += 8 * g; big.h += 8 * g; big.r += 4 * g; big.stroke += 6 * g;
        drawEye(k, big, s == 0 ? HOME_LX : HOME_RX, s == 0 ? HOME_LY : HOME_RY, s == 0 ? -1 : 1, phase, col);
      }
    }
  }
  uint32_t col = shade(k, p.color);
  drawEye(k, p.left, HOME_LX, HOME_LY, -1, phase, col);
  drawEye(k, p.right, HOME_RX, HOME_RY, 1, phase, col);
}

void drawGlyph(const Ctx& k, uint8_t id, float ax, float ay, float size, uint32_t color) {
  if (id >= GLYPH_COUNT) return;
  const Glyph& g = data::GLYPHS[id];
  Pt pts[BF_MAX_PTS];
  for (int i = 0; i < g.partCount; i++) {
    const GlyphPart& part = data::GLYPH_PARTS[g.firstPart + i];
    if ((part.flags & PART_MONO_ONLY) && !k.target->mono) continue;
    if ((part.flags & PART_COLOR_ONLY) && k.target->mono) continue;
    uint32_t col;
    if (part.flags & PART_ERASE) col = (k.target->mono || part.color == COLOR_NONE) ? COLOR_BG : part.color;
    else col = part.color != COLOR_NONE ? part.color : color;
    col = shade(k, col);
    int n = part.ptCount;
    for (int j = 0; j < n; j++) {
      pts[j].x = ax + data::GLYPH_PTS[part.firstPt + j][0] * size;
      pts[j].y = ay + data::GLYPH_PTS[part.firstPt + j][1] * size;
    }
    if (part.kind == PART_FILL) fillDesign(k, pts, n, col);
    else strokeDesign(k, pts, n, part.width * size, col);
  }
}

void drawAcc(const Ctx& k, const Acc& a, uint32_t animMs) {
  const Target& t = *k.target;
  uint32_t color = a.color != COLOR_NONE ? a.color : k.pose->color;
  uint32_t dim = mixColor(t.bg, color, 0.25f);
  Pt pts[BF_MAX_PTS];
  switch (a.kind) {
    case ACC_GLYPH:
      drawGlyph(k, a.glyph, a.x, a.y, a.size, color);
      break;
    case ACC_BAR: {
      float length = a.size, hh = 10.0f;
      int n = roundRect(pts, a.x + length / 2, a.y + hh / 2, length, hh, hh / 2, 0.0f, 0.0f);
      if (t.mono) {
        pts[n] = pts[0];
        strokeDesign(k, pts, n + 1, 2.5f, color);
      } else {
        fillDesign(k, pts, n, shade(k, dim));
      }
      float fw = length * clampf(a.value, 0.0f, 1.0f);
      if (fw > 0) {
        n = roundRect(pts, a.x + fw / 2, a.y + hh / 2, fw, hh, hh / 2, 0.0f, 0.0f);
        fillDesign(k, pts, n, shade(k, color));
      }
      break;
    }
    case ACC_DOTS: {
      uint32_t lit = (animMs / 300) % 3;
      for (uint32_t i = 0; i < 3; i++) {
        float r = (i == lit ? 5.0f : 3.5f) * a.size;
        uint32_t col = (i == lit || t.mono) ? color : mixColor(t.bg, color, 0.45f);
        discPts(pts, a.x + ((int)i - 1) * 26 * a.size, a.y, r);
        fillDesign(k, pts, SEG_DISC, shade(k, col));
      }
      break;
    }
    case ACC_SPINNER: {
      float rad = a.size;
      if (!t.mono) {
        discPts(pts, a.x, a.y, rad);
        pts[SEG_DISC] = pts[0];
        strokeDesign(k, pts, SEG_DISC + 1, 5.0f, shade(k, dim));
      }
      float a0 = ((animMs % 1000) * 0.36f) * DEG;
      for (int i = 0; i <= 24; i++) {
        float ang = a0 + (float)i / 24 * 1.5f * PI_F;
        pts[i].x = a.x + rad * cosf(ang);
        pts[i].y = a.y + rad * sinf(ang);
      }
      strokeDesign(k, pts, 25, 5.0f, shade(k, color));
      break;
    }
    case ACC_NUMBER: {
      char buf[12];
      int v = (int)a.value;
      if (v < 0) v = 0;
      int len = 0;
      do { buf[len++] = (char)('0' + v % 10); v /= 10; } while (v > 0 && len < 11);
      for (int i = 0; i < len; i++) {   // buf holds the digits reversed
        drawGlyph(k, (uint8_t)(GLYPH_D0 + (buf[len - 1 - i] - '0')), a.x + i * 14 * a.size, a.y, a.size, color);
      }
      break;
    }
    default:
      break;
  }
}

// Height multiplier during a blink (see face.blink_factor).
float blinkFactor(int32_t e) {
  if (e < 0 || e >= 200) return 1.0f;
  if (e < 90) { float u = e / 90.0f; return 1 - 0.92f * u * u; }
  if (e < 150) { float u = (e - 90) / 60.0f; return 0.08f + 0.98f * (1 - (1 - u) * (1 - u)); }
  return 1.06f - 0.06f * (e - 150) / 50.0f;
}

Eye lerpEyeFields(const Eye& a, const Eye& b, float t, uint8_t shape) {
  Eye e;
  e.shape = shape;
  e.x = lerpf(a.x, b.x, t); e.y = lerpf(a.y, b.y, t);
  e.w = lerpf(a.w, b.w, t); e.h = lerpf(a.h, b.h, t);
  e.r = lerpf(a.r, b.r, t); e.stroke = lerpf(a.stroke, b.stroke, t);
  e.lidOut = lerpf(a.lidOut, b.lidOut, t); e.lidIn = lerpf(a.lidIn, b.lidIn, t);
  e.tilt = lerpf(a.tilt, b.tilt, t); e.wave = lerpf(a.wave, b.wave, t);
  return e;
}

Eye squash(const Eye& e) {
  Eye s = e;
  s.h *= 0.08f; s.lidOut *= 0.08f; s.lidIn *= 0.08f;
  return s;
}

void scaleEye(Eye& e, float sw, float sh) {
  e.w *= sw; e.h *= sh; e.lidOut *= sh; e.lidIn *= sh;
}

}  // namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

const Target KEYCHAIN = {128, 64, 0.4f, 0.0f, -6.0f, true, 0x000000u, false};
const Target DESK = {320, 170, 1.0f, 0.0f, 0.0f, false, 0x121215u, true};

MonoBuffer::MonoBuffer(uint8_t* buf, int width, int height) : buf_(buf), width_(width), height_(height) {}

void MonoBuffer::clear() { memset(buf_, 0, (size_t)width_ * height_ / 8); }

bool MonoBuffer::get(int x, int y) const { return buf_[x + (y >> 3) * width_] & (1 << (y & 7)); }

Canvas MonoBuffer::canvas() { return Canvas{width_, height_, &MonoBuffer::spanFn, this}; }

void MonoBuffer::spanFn(void* ctx, int y, int x0, int x1, uint32_t color) {
  MonoBuffer* self = static_cast<MonoBuffer*>(ctx);
  uint8_t* row = self->buf_ + (y >> 3) * self->width_;
  uint8_t bit = (uint8_t)(1 << (y & 7));
  if (color == COLOR_BG) {
    for (int x = x0; x <= x1; x++) row[x] &= (uint8_t)~bit;
  } else {
    for (int x = x0; x <= x1; x++) row[x] |= bit;
  }
}

void drawPose(const Canvas& canvas, const Target& target, const Pose& pose, uint32_t animMs) {
  Ctx k;
  k.canvas = &canvas;
  k.target = &target;
  k.pose = &pose;
  k.tilted = pose.faceTilt != 0.0f;
  k.cosT = cosf(pose.faceTilt * DEG);
  k.sinT = sinf(pose.faceTilt * DEG);
  float phase = 2 * PI_F * (float)(animMs % 900) / 900;
  drawEyes(k, phase);
  for (int i = 0; i < pose.accCount && i < BF_MAX_ACC; i++) drawAcc(k, pose.acc[i], animMs);
}

uint8_t contrastFor(const Pose& pose) {
  return (uint8_t)floorf(clampf(pose.level, 0.0f, 1.0f) * 0xCF + 0.5f);
}

float ease(uint8_t kind, float t) {
  t = clampf(t, 0.0f, 1.0f);
  switch (kind) {
    case EASE_LINEAR: return t;
    case EASE_OUT: { float u = 1 - t; return 1 - u * u * u; }
    case EASE_BACK: {
      const float c1 = 1.0f, c3 = c1 + 1;
      float u = t - 1;
      return 1 + c3 * u * u * u + c1 * u * u;
    }
    default: {  // EASE_INOUT
      if (t < 0.5f) return 4 * t * t * t;
      float u = -2 * t + 2;
      return 1 - (u * u * u) / 2;
    }
  }
}

uint32_t mixColor(uint32_t a, uint32_t b, float t) {
  uint32_t out = 0;
  for (int sh = 16; sh >= 0; sh -= 8) {
    float ca = (float)((a >> sh) & 255), cb = (float)((b >> sh) & 255);
    int v = (int)floorf(ca + (cb - ca) * t + 0.5f);
    if (v < 0) v = 0;
    if (v > 255) v = 255;
    out |= (uint32_t)v << sh;
  }
  return out;
}

Eye lerpEye(const Eye& a, const Eye& b, float t) {
  if (a.shape == b.shape) return lerpEyeFields(a, b, t, a.shape);
  if (t < 0.5f) return lerpEyeFields(a, squash(a), t * 2, a.shape);
  return lerpEyeFields(squash(b), b, (t - 0.5f) * 2, b.shape);
}

Pose lerpPose(const Pose& a, const Pose& b, float t) {
  Pose p;
  bool late = t >= 0.5f;
  p.left = lerpEye(a.left, b.left, t);
  p.right = lerpEye(a.right, b.right, t);
  p.color = mixColor(a.color, b.color, t);
  p.level = lerpf(a.level, b.level, t);
  p.faceTilt = lerpf(a.faceTilt, b.faceTilt, t);
  p.dx = lerpf(a.dx, b.dx, t);
  p.dy = lerpf(a.dy, b.dy, t);
  p.motion = late ? b.motion : a.motion;
  p.blinkMin = late ? b.blinkMin : a.blinkMin;
  p.blinkMax = late ? b.blinkMax : a.blinkMax;
  bool same = a.accCount == b.accCount;
  for (int i = 0; same && i < a.accCount; i++) {
    same = a.acc[i].kind == b.acc[i].kind && a.acc[i].glyph == b.acc[i].glyph;
  }
  if (same) {
    p.accCount = a.accCount;
    for (int i = 0; i < a.accCount; i++) {
      const Acc &x = a.acc[i], &y = b.acc[i];
      p.acc[i] = Acc{x.kind, x.glyph, lerpf(x.x, y.x, t), lerpf(x.y, y.y, t), lerpf(x.size, y.size, t),
                     lerpf(x.value, y.value, t), late ? y.color : x.color};
    }
  } else {
    const Pose& src = late ? b : a;
    p.accCount = src.accCount;
    for (int i = 0; i < src.accCount; i++) p.acc[i] = src.acc[i];
  }
  return p;
}

uint8_t poseCount() { return POSE_COUNT; }
const Pose& poseAt(uint8_t id) { return data::POSES[id < POSE_COUNT ? id : 0]; }
const char* poseName(uint8_t id) { return id < POSE_COUNT ? data::POSE_NAMES[id] : ""; }
int findPose(const char* name) {
  for (int i = 0; i < POSE_COUNT; i++) if (strcmp(name, data::POSE_NAMES[i]) == 0) return i;
  return -1;
}
uint8_t clipCount() { return CLIP_COUNT; }
const char* clipName(uint8_t id) { return id < CLIP_COUNT ? data::CLIP_NAMES[id] : ""; }
int findClip(const char* name) {
  for (int i = 0; i < CLIP_COUNT; i++) if (strcmp(name, data::CLIP_NAMES[i]) == 0) return i;
  return -1;
}

// ---------------------------------------------------------------------------
// Player
// ---------------------------------------------------------------------------

Player::Player(uint32_t seed)
    : rng_(seed ? seed : 1), mood_(POSE_NEUTRAL), hasFrom_(false), transT0_(0), clip_(-1), clipT0_(0),
      gazeT0_(0), blinked_(false), blinkT0_(0), nextBlink_(2000), secondPending_(false), secondBlink_(0) {
  from_ = clipFrom_ = last_ = data::POSES[POSE_NEUTRAL];
  gazeFrom_[0] = gazeFrom_[1] = gazeTo_[0] = gazeTo_[1] = 0.0f;
}

uint32_t Player::rand() {  // xorshift32, identical to face.py
  uint32_t x = rng_;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  rng_ = x;
  return x;
}

void Player::setMood(uint8_t poseId, uint32_t now) {
  if (poseId >= POSE_COUNT || poseId == mood_) return;
  from_ = last_;
  hasFrom_ = true;
  transT0_ = now;
  mood_ = poseId;
}

bool Player::setMood(const char* name, uint32_t now) {
  int id = findPose(name);
  if (id < 0) return false;
  setMood((uint8_t)id, now);
  return true;
}

void Player::play(uint8_t clipId, uint32_t now) {
  if (clipId >= CLIP_COUNT) return;
  clipFrom_ = last_;
  clip_ = clipId;
  clipT0_ = now;
}

bool Player::play(const char* name, uint32_t now) {
  int id = findClip(name);
  if (id < 0) return false;
  play((uint8_t)id, now);
  return true;
}

void Player::gaze(uint32_t now, float& gx, float& gy) const {
  float u = ease(EASE_INOUT, (float)(int32_t)(now - gazeT0_) / 160.0f);
  gx = lerpf(gazeFrom_[0], gazeTo_[0], u);
  gy = lerpf(gazeFrom_[1], gazeTo_[1], u);
}

void Player::lookAt(float x, float y, uint32_t now) {
  gaze(now, gazeFrom_[0], gazeFrom_[1]);
  gazeTo_[0] = clampf(x, -1.0f, 1.0f);
  gazeTo_[1] = clampf(y, -1.0f, 1.0f);
  gazeT0_ = now;
}

Pose Player::base(uint32_t now) {
  if (clip_ >= 0) {
    const Clip& c = data::CLIPS[clip_];
    int32_t e = (int32_t)(now - clipT0_);
    uint32_t prevT = 0;
    const Pose* prev = &clipFrom_;
    for (int i = 0; i < c.keyCount; i++) {
      const Key& key = data::CLIP_KEYS[c.firstKey + i];
      if (e < (int32_t)key.t) {
        uint32_t span = key.t - prevT;
        float u = span > 0 ? (float)(e - (int32_t)prevT) / (float)span : 1.0f;
        return lerpPose(*prev, data::POSES[key.pose], ease(key.ease, u));
      }
      prevT = key.t;
      prev = &data::POSES[key.pose];
    }
    if (c.hold) return *prev;
    from_ = *prev;  // clip finished: ease back to the mood
    hasFrom_ = true;
    transT0_ = clipT0_ + prevT;
    clip_ = -1;
  }
  if (hasFrom_) {
    float u = (float)(int32_t)(now - transT0_) / (float)TRANSITION_MS;
    if (u < 1) return lerpPose(from_, data::POSES[mood_], ease(EASE_INOUT, u));
    hasFrom_ = false;
  }
  return data::POSES[mood_];
}

Pose Player::update(uint32_t now) {
  Pose p = base(now);
  last_ = p;

  // motion
  switch (p.motion) {
    case MOTION_DRIFT: p.dx += 2.0f * waveAt(now, 3700); p.dy += 1.5f * waveAt(now, 5300, 1.0f); break;
    case MOTION_SHAKE: p.dx += 3.0f * waveAt(now, 47); p.dy += 2.0f * waveAt(now, 61, 0.5f); break;
    case MOTION_JITTER: p.dx += ((now / 45) % 2) ? 2.5f : -2.5f; break;
    case MOTION_BOB: p.dy += 5.0f * waveAt(now, 500); break;
    case MOTION_BOUNCE: p.dy -= 8.0f * fabsf(waveAt(now, 250)); break;
    case MOTION_SPIN: {
      float a = (now % 1200) * 0.3f;
      p.left.tilt += a;
      p.right.tilt += a;
      break;
    }
    default: break;  // still; wave is animated by the renderer; dart is handled as gaze
  }

  // gaze
  float gx, gy;
  gaze(now, gx, gy);
  if (p.motion == MOTION_DART) gx = clampf(gx + clampf(3 * waveAt(now, 1400), -1.0f, 1.0f), -1.0f, 1.0f);
  if (gx != 0.0f || gy != 0.0f) {
    float a = fabsf(gx);
    bool leftNear = gx < 0, rightNear = gx > 0;
    Eye* eyes[2] = {&p.left, &p.right};
    bool near[2] = {leftNear, rightNear};
    for (int i = 0; i < 2; i++) {
      eyes[i]->x += gx * 32;
      eyes[i]->y += gy * 25;
      if (near[i]) scaleEye(*eyes[i], 1 + 0.05f * a, 1 + 0.10f * a);
      else scaleEye(*eyes[i], 1 - 0.10f * a, 1 - 0.16f * a);
    }
  }

  // blink
  bool canBlink = p.blinkMin != 0 || p.blinkMax != 0;
  if (clip_ < 0 && canBlink) {
    if ((int32_t)(now - nextBlink_) >= 0) {
      blinkT0_ = now;
      blinked_ = true;
      nextBlink_ = now + p.blinkMin + rand() % (uint32_t)(p.blinkMax - p.blinkMin + 1);
      secondPending_ = rand() % 5 == 0;
      secondBlink_ = now + 260;
    } else if (secondPending_ && (int32_t)(now - secondBlink_) >= 0) {
      blinkT0_ = now;
      secondPending_ = false;
    }
    float f = blinked_ ? blinkFactor((int32_t)(now - blinkT0_)) : 1.0f;
    if (f != 1.0f) {
      scaleEye(p.left, 1.0f, f);
      scaleEye(p.right, 1.0f, f);
    }
  }
  return p;
}

}  // namespace bf
