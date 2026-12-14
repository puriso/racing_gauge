#include "backlight.h"

#include <M5CoreS3.h>

#include <algorithm>
#include <array>

#include "display.h"

// ────────────────────── グローバル変数 ──────────────────────
// 現在の輝度モード
BrightnessMode currentBrightnessMode = BrightnessMode::Day;
// 直近取得した照度値
int latestLux = 0;
// 中央値フィルタ適用後の照度値
int medianLuxValue = 0;

// ────────────────────── 中央値計算 ──────────────────────
// 起動直後は取得済みの照度だけを使う。実測の0luxも1件として数える。
static auto updateMedianLux(int lux) -> int
{
  static std::array<int, MEDIAN_BUFFER_SIZE> samples{};
  static int nextIndex = 0;
  static int sampleCount = 0;
  samples[nextIndex] = lux;
  nextIndex = (nextIndex + 1) % MEDIAN_BUFFER_SIZE;
  sampleCount = std::min(sampleCount + 1, MEDIAN_BUFFER_SIZE);

  // リングの順序を保ったまま、偶数個では上側の中央値を選ぶ。
  auto sorted = samples;
  const int middle = sampleCount / 2;
  std::nth_element(sorted.begin(), sorted.begin() + middle, sorted.begin() + sampleCount);
  return sorted[middle];
}

// 指定された輝度モードを適用
void applyBrightnessMode(BrightnessMode mode)
{
  currentBrightnessMode = mode;
  int targetBrightness = (mode == BrightnessMode::Day)    ? BACKLIGHT_DAY
                         : (mode == BrightnessMode::Dusk) ? BACKLIGHT_DUSK
                                                          : BACKLIGHT_NIGHT;
  display.setBrightness(targetBrightness);
}

// ────────────────────── 輝度更新 ──────────────────────
void updateBacklightLevel()
{
#if !SENSOR_AMBIENT_LIGHT_PRESENT
  if (currentBrightnessMode != BrightnessMode::Day)
  {
    applyBrightnessMode(BrightnessMode::Day);
  }
  return;
#endif

  int currentLux = CoreS3.Ltr553.getAlsValue();
  latestLux = currentLux;
  int medianLux = updateMedianLux(currentLux);
  medianLuxValue = medianLux;

  // デバッグモードでは照度を出力
#if DEBUG_MODE_ENABLED
  Serial.printf("[ALS] lux:%u, median:%u\n", currentLux, medianLux);
#endif

  BrightnessMode newMode = (medianLux >= LUX_THRESHOLD_DAY)    ? BrightnessMode::Day
                           : (medianLux >= LUX_THRESHOLD_DUSK) ? BrightnessMode::Dusk
                                                               : BrightnessMode::Night;

  if (newMode != currentBrightnessMode)
  {
    applyBrightnessMode(newMode);
  }
}
