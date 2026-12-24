#ifndef DRAW_FILL_ARC_METER_H
#define DRAW_FILL_ARC_METER_H

#include <M5GFX.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

#include "config.h"

namespace pressure
{
constexpr int RADIUS = 89;
constexpr int INNER_RADIUS = 76;
constexpr int STEPS = 20;
constexpr float START_DEGREES = -270.0F;
constexpr float RED_ZONE = 8.0F;
constexpr uint16_t TRACK = rgb565(37, 39, 41);

struct Point
{
  int x;
  int y;
};

struct Region
{
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
};

constexpr Region VALUE_AREA{104, 133, 84, 70};
constexpr Region LOW_AREA{PRESSURE_CENTER_X - 42, PRESSURE_CENTER_Y - 22, 84, 44};

inline auto angle(float bar) -> float
{
  // M5GFXは終点の傾きに 1/sin を使うため、上限を負のゼロにしない。
  return START_DEGREES + (-START_DEGREES * bar / MAX_OIL_PRESSURE_METER);
}

class Arc
{
 public:
  void initialize(M5Canvas& canvas)
  {
    previous = 0.0F;
    fill(canvas, 0, MAX_OIL_PRESSURE_METER, TRACK);
    canvas.fillArc(PRESSURE_CENTER_X, PRESSURE_CENTER_Y, INNER_RADIUS - 9, INNER_RADIUS - 4, angle(RED_ZONE), 0, COLOR_RED);
    canvas.setTextColor(COLOR_WHITE);
    canvas.setTextDatum(m5gfx::textdatum_t::middle_center);
    canvas.setFont(&fonts::Font2);
    for (int i = 0; i <= STEPS; ++i)
    {
      const float degrees = angle(static_cast<float>(i) * MAX_OIL_PRESSURE_METER / STEPS);
      const float cosine = cosf(radians(degrees));
      const float sine = sinf(radians(degrees));
      const auto point = [cosine, sine](float radius)
      {
        return Point{PRESSURE_CENTER_X + static_cast<int>(lroundf(cosine * radius)),
                     PRESSURE_CENTER_Y + static_cast<int>(lroundf(sine * radius))};
      };
      // 目盛を描くときに弧の中心線も保存し、走行中の転送範囲計算では三角関数を使わない。
      centers[i] = point((RADIUS + INNER_RADIUS) / 2);
      const bool major = i % 2 == 0;
      const Point inner = point(major ? 66 : 69);
      const Point outer = point(72);
      canvas.drawLine(inner.x, inner.y, outer.x, outer.y, COLOR_WHITE);
      if (major)
      {
        const Point label = point(56);
        std::array<char, 4> text{};
        snprintf(text.data(), text.size(), "%d", i / 2);
        canvas.drawString(text.data(), label.x, label.y);
      }
    }
    canvas.drawString("OIL.P / x100kPa", PRESSURE_CENTER_X, 218);
    canvas.setTextDatum(m5gfx::textdatum_t::top_left);
  }

  auto update(M5Canvas& canvas, float value) -> Region
  {
    const float current = std::max(0.0F, std::min(value, MAX_OIL_PRESSURE_METER));
    if (current == previous) return {};
    const bool recolor = (previous >= RED_ZONE) != (current >= RED_ZONE);
    const float start = recolor ? 0.0F : std::min(previous, current);
    const float end = std::max(previous, current);
    const auto area = bounds(start, end);
    // 弧の走査とLCD転送を同じ矩形に限定する。
    canvas.setClipRect(area.x, area.y, area.width, area.height);
    if (current < previous) fill(canvas, current, previous, TRACK);
    if (current > start) fill(canvas, start, current, current >= RED_ZONE ? COLOR_RED : COLOR_WHITE);
    canvas.clearClipRect();
    previous = current;
    return area;
  }

 private:
  float previous = 0.0F;
  std::array<Point, STEPS + 1> centers{};

  static void fill(M5Canvas& canvas, float from, float to, uint16_t color)
  {
    canvas.fillArc(PRESSURE_CENTER_X, PRESSURE_CENTER_Y, INNER_RADIUS, RADIUS, angle(from), angle(to), color);
  }

  auto bounds(float from, float to) const -> Region
  {
    // 最寄りの目盛から最大6.75度（外周で約11px）と弧の半幅、丸め分を含める。
    constexpr int MARGIN = 19;
    const int first = static_cast<int>(lroundf(from * STEPS / MAX_OIL_PRESSURE_METER));
    const int last = static_cast<int>(lroundf(to * STEPS / MAX_OIL_PRESSURE_METER));
    Point low = centers[first];
    Point high = low;
    for (int i = first + 1; i <= last; ++i)
    {
      low.x = std::min(low.x, centers[i].x);
      low.y = std::min(low.y, centers[i].y);
      high.x = std::max(high.x, centers[i].x);
      high.y = std::max(high.y, centers[i].y);
    }
    const int left = std::max(PRESSURE_CENTER_X - RADIUS, low.x - MARGIN);
    const int top = std::max(PRESSURE_CENTER_Y - RADIUS, low.y - MARGIN);
    const int right = std::min(PRESSURE_CENTER_X + RADIUS, high.x + MARGIN);
    const int bottom = std::min(PRESSURE_CENTER_Y + RADIUS, high.y + MARGIN);
    return {left, top, right - left + 1, bottom - top + 1};
  }
};
}  // namespace pressure

#endif  // DRAW_FILL_ARC_METER_H
