#include "display.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>

#include "DrawFillArcMeter.h"
#include "backlight.h"
#include "fps_display.h"
#include "low_warning.h"
#include "racing_indicator.h"
#include "risk_history.h"
#include "sensor.h"

// ────────────────────── グローバル変数 ──────────────────────
M5GFX display;
M5Canvas mainCanvas(&display);
ReviewNavigation reviewNavigation;

namespace
{
constexpr int TEMP_X = 203;
constexpr int TEMP_WIDTH = 108;
constexpr int TEMP_HEIGHT = 10;
constexpr int ROW_HEIGHT = LCD_HEIGHT / 3;
constexpr int BAR_Y = 62;
constexpr int NO_MAXIMUM = INT16_MIN;
constexpr int MAX_Y = 6;
constexpr int MAX_HEIGHT = 9;
constexpr int NUMBER_Y = 18;
constexpr int NUMBER_HEIGHT = 43;
constexpr int UNIT_WIDTH = 20;

struct TemperatureScale
{
  int top;
  float alert;
};

constexpr TemperatureScale WATER_SCALE{0, WATER_TEMP_ALERT};
constexpr TemperatureScale OIL_SCALE{ROW_HEIGHT, OIL_TEMP_ALERT};
constexpr TemperatureScale TRANSMISSION_SCALE{2 * ROW_HEIGHT, TRANSMISSION_TEMP_ALERT};

struct TemperatureRow
{
  float value = std::numeric_limits<float>::quiet_NaN();
  int width = -1;
  int maximum = NO_MAXIMUM;
  SensorStatus status = SensorStatus::Pending;
  bool hot = false;
};

struct DisplayCache
{
  float pressureAvg = std::numeric_limits<float>::quiet_NaN();
  SensorStatus pressureStatus = SensorStatus::Pending;
  int pressureNumber = 0;
  TemperatureRow water;
  TemperatureRow oil;
  TemperatureRow transmission;
};

DisplayCache displayCache;
pressure::Arc pressureArc;
}  // namespace

RecordedMaximum<float> recordedMaxOilPressure;
RecordedMaximum<float> recordedMaxWaterTemp;
RecordedMaximum<int> recordedMaxOilTempTop;
RecordedMaximum<int> recordedMaxTransmissionTemp;

// 監視値は詳細画面の表示中も更新し、描画キャッシュとは分ける。
static float monitoredPressure = 0.0F;
static float monitoredWaterTemp = 0.0F;
static float monitoredOilTemp = 0.0F;
static float monitoredTransmissionTemp = 0.0F;

static auto sensorText(SensorStatus status) -> const char*
{
  if (status == SensorStatus::Valid) return nullptr;
  return status == SensorStatus::Pending || status == SensorStatus::Disabled ? "---" : "ERR";
}

static void transferRegion(const pressure::Region& area)
{
  if (area.width == 0) return;
  // 転送先をクリップすると、元スプライトの行幅を保ったまま部分転送できる。
  display.setClipRect(area.x, area.y, area.width, area.height);
  mainCanvas.pushSprite(0, 0);
}

static void drawScale()
{
  mainCanvas.fillScreen(COLOR_BLACK);
  mainCanvas.setTextSize(1);
  pressureArc.initialize(mainCanvas);
  constexpr int DIVIDER_X = 193;
  constexpr uint16_t LINE = rgb565(48, 50, 52);
  mainCanvas.drawFastVLine(DIVIDER_X, 0, LCD_HEIGHT, LINE);
  constexpr std::array<const char*, 3> LABELS{"WATER.T", "OIL.T", "T/M.T"};
  for (int i = 0; i < 3; ++i)
  {
    const int y = i * ROW_HEIGHT;
    if (i != 0) mainCanvas.drawFastHLine(TEMP_X, y, TEMP_WIDTH, LINE);
    mainCanvas.drawString(LABELS[i], TEMP_X, y + 2);
  }
  mainCanvas.setFont(&fonts::Font0);
}

static void drawTemperatureValue(int top, const TemperatureRow& row)
{
  const char* message = sensorText(row.status);
  constexpr int RIGHT = TEMP_X + TEMP_WIDTH;
  const int center = top + NUMBER_Y + NUMBER_HEIGHT / 2;
  mainCanvas.fillRect(TEMP_X, top + NUMBER_Y, TEMP_WIDTH, NUMBER_HEIGHT, COLOR_BLACK);
  mainCanvas.setTextDatum(m5gfx::textdatum_t::middle_right);
  mainCanvas.setTextColor(row.hot ? COLOR_RED : COLOR_WHITE);
  if (message != nullptr)
  {
    mainCanvas.setFont(&fonts::FreeSansBold18pt7b);
    if (row.status != SensorStatus::Pending && row.status != SensorStatus::Disabled)
    {
      mainCanvas.setTextColor(COLOR_ORANGE);
    }
    mainCanvas.drawString(message, RIGHT, center);
  }
  else
  {
    std::array<char, 8> text{};
    snprintf(text.data(), text.size(), "%d", static_cast<int>(row.value));
    mainCanvas.setFont(&fonts::FreeSansBold24pt7b);
    if (mainCanvas.textWidth(text.data()) > TEMP_WIDTH - UNIT_WIDTH)
    {
      mainCanvas.setFont(&fonts::FreeSansBold18pt7b);
    }
    mainCanvas.drawString(text.data(), RIGHT - UNIT_WIDTH, center);
    const auto color = row.hot ? COLOR_RED : COLOR_GRAY;
    mainCanvas.setTextColor(color);
    mainCanvas.setFont(&fonts::Font2);
    mainCanvas.drawCircle(RIGHT - 14, center + 5, 2, color);
    mainCanvas.drawString("C", RIGHT, center + 10);
  }
  mainCanvas.setTextDatum(m5gfx::textdatum_t::top_left);
}

static void drawBar(int top, const TemperatureRow& row)
{
  constexpr int RANGE = TEMP_BAR_MAX - TEMP_BAR_MIN;
  constexpr int TICK_STEP = 10;
  mainCanvas.fillRect(TEMP_X, top, TEMP_WIDTH, TEMP_HEIGHT, pressure::TRACK);
  if (row.width > 0)
  {
    mainCanvas.fillRect(TEMP_X, top, row.width, TEMP_HEIGHT, row.hot ? COLOR_RED : COLOR_WHITE);
  }
  for (int mark = TEMP_BAR_MIN + TICK_STEP; mark < TEMP_BAR_MAX; mark += TICK_STEP)
  {
    const int offset = ((TEMP_WIDTH * (mark - TEMP_BAR_MIN)) + (RANGE / 2)) / RANGE;
    mainCanvas.drawFastVLine(TEMP_X + offset, top, mark == 100 ? TEMP_HEIGHT : 4, COLOR_BLACK);
  }
}

static auto drawTemperature(TemperatureRow& row, const TemperatureScale& scale, float value, SensorStatus status,
                            int maximum) -> pressure::Region
{
  constexpr float RANGE = TEMP_BAR_MAX - TEMP_BAR_MIN;
  const bool initialize = row.width < 0;
  const bool hot = status == SensorStatus::Valid && value >= scale.alert;
  const float level = std::min(std::max(value - TEMP_BAR_MIN, 0.0F), RANGE);
  const int width = status == SensorStatus::Valid ? static_cast<int>(lroundf(TEMP_WIDTH * level / RANGE)) : 0;
  const int number = static_cast<int>(value);
  const bool numberChanged = initialize || row.status != status || hot != row.hot || number != static_cast<int>(row.value);
  const bool barChanged = width != row.width || hot != row.hot;
  const bool maxChanged = initialize || maximum != row.maximum;
  row = {value, width, maximum, status, hot};
  if (!numberChanged && !barChanged && !maxChanged)
  {
    return {};
  }

  // 同じ段の変更だけをまとめ、バーだけの移動なら10行だけ送る。
  int top = BAR_Y;
  int bottom = MAX_Y + MAX_HEIGHT;
  if (maxChanged)
  {
    mainCanvas.fillRect(TEMP_X + 62, scale.top + MAX_Y, 46, MAX_HEIGHT, COLOR_BLACK);
    mainCanvas.setFont(&fonts::Font0);
    mainCanvas.setTextColor(COLOR_GRAY);
    std::array<char, 12> text{};
    if (maximum != NO_MAXIMUM)
    {
      snprintf(text.data(), text.size(), "MAX %d", maximum);
    }
    mainCanvas.drawRightString(maximum == NO_MAXIMUM ? "MAX ---" : text.data(), TEMP_X + TEMP_WIDTH, scale.top + MAX_Y);
    top = MAX_Y;
  }
  if (numberChanged)
  {
    drawTemperatureValue(scale.top, row);
    top = std::min(top, NUMBER_Y);
    bottom = NUMBER_Y + NUMBER_HEIGHT;
  }
  if (barChanged)
  {
    drawBar(scale.top + BAR_Y, row);
    bottom = BAR_Y + TEMP_HEIGHT;
  }
  return {TEMP_X, scale.top + top, TEMP_WIDTH, bottom - top};
}

static void drawPressureValue(int number)
{
  const auto& area = pressure::VALUE_AREA;
  const char* message = sensorText(oilPressureStatus);
  std::array<char, 8> text{};
  if (message == nullptr)
  {
    if (number < 100)
      snprintf(text.data(), text.size(), "%d.%d", number / 10, number % 10);
    else
      snprintf(text.data(), text.size(), "%d", number / 10);
  }
  mainCanvas.fillRect(area.x, area.y, area.width, area.height, COLOR_BLACK);
  mainCanvas.setFont(&fonts::FreeSansBold24pt7b);
  mainCanvas.setTextSize(message != nullptr ? 0.8F : 1.2F);
  mainCanvas.setTextColor(COLOR_WHITE);
  mainCanvas.setTextDatum(m5gfx::textdatum_t::middle_right);
  mainCanvas.drawString(message != nullptr ? message : text.data(), area.x + area.width - 2, area.y + area.height / 2);
  mainCanvas.setTextDatum(m5gfx::textdatum_t::top_left);
  mainCanvas.setTextSize(1);
}

void updateGauges()
{
  const bool initialize = std::isnan(displayCache.pressureAvg);
  if (initialize) drawScale();
  const float last = displayCache.pressureAvg;
  const bool statusChanged = displayCache.pressureStatus != oilPressureStatus;
  pressure::Region arc;
  bool valueChanged = false;
  if (initialize || statusChanged || fabsf(monitoredPressure - last) >= 0.05F)
  {
    arc = pressureArc.update(mainCanvas, monitoredPressure);
    const int number = monitoredPressure < 9.95F ? static_cast<int>(lroundf(monitoredPressure * 10))
                                                 : static_cast<int>(lroundf(monitoredPressure)) * 10;
    valueChanged = initialize || statusChanged || displayCache.pressureNumber != number;
    if (valueChanged) drawPressureValue(number);
    displayCache.pressureNumber = number;
    displayCache.pressureAvg = monitoredPressure;
    displayCache.pressureStatus = oilPressureStatus;
  }

  const auto water = drawTemperature(
      displayCache.water, WATER_SCALE, monitoredWaterTemp, waterTemperatureStatus,
      recordedMaxWaterTemp.hasValue() ? static_cast<int>(lroundf(recordedMaxWaterTemp.value())) : NO_MAXIMUM);
  const auto oil = drawTemperature(displayCache.oil, OIL_SCALE, monitoredOilTemp, oilTemperatureStatus,
                                   recordedMaxOilTempTop.hasValue() ? recordedMaxOilTempTop.value() : NO_MAXIMUM);
  const auto transmission = drawTemperature(
      displayCache.transmission, TRANSMISSION_SCALE, monitoredTransmissionTemp, transmissionTemperatureStatus,
      recordedMaxTransmissionTemp.hasValue() ? recordedMaxTransmissionTemp.value() : NO_MAXIMUM);

  bool warnChanged = false;
  drawLowPressureWarning(mainCanvas, warnChanged);
  bool fpsChanged = false;
#if FPS_DISPLAY_ENABLED
  fpsChanged = drawFpsOverlay();
#endif
  const bool racingChanged = drawRacingIndicator(mainCanvas);
  const bool historyChanged = drawLowWarningHistory(mainCanvas);
  const bool indicators = fpsChanged || racingChanged || historyChanged;
  if (!initialize && arc.width == 0 && !valueChanged && water.width == 0 && oil.width == 0 && transmission.width == 0 &&
      !warnChanged && !indicators)
    return;

  // すべての描画を終えてから同じスプライトを転送し、DMA完了まで書き換えない。
  display.startWrite();
  if (initialize)
  {
    transferRegion({0, 0, LCD_WIDTH, LCD_HEIGHT});
  }
  else
  {
    transferRegion(arc);
    if (valueChanged) transferRegion(pressure::VALUE_AREA);
    if (warnChanged) transferRegion(pressure::LOW_AREA);
    if (indicators) transferRegion({0, LCD_HEIGHT - 16, 32, fpsChanged ? 16 : 8});
    transferRegion(water);
    transferRegion(oil);
    transferRegion(transmission);
  }
  display.waitDMA();
  display.clearClipRect();
  display.endWrite();
}

// ────────────────────── 描画から独立した監視 ──────────────────────
void updateGaugeMonitoring()
{
  static float smoothWaterTemp = std::numeric_limits<float>::quiet_NaN();
  static float smoothOilTemp = std::numeric_limits<float>::quiet_NaN();
  static float smoothTransmissionTemp = std::numeric_limits<float>::quiet_NaN();
  static float smoothOilPressure = std::numeric_limits<float>::quiet_NaN();
  float pressure = std::min(calculateAverage(oilPressureSamples), MAX_OIL_PRESSURE_DISPLAY);
  float water = calculateAverage(waterTemperatureSamples);
  float oil = calculateAverage(oilTemperatureSamples);
  const float transmission = calculateAverage(transmissionTemperatureSamples);
  bool pressureValid = oilPressureStatus == SensorStatus::Valid && std::isfinite(pressure) && pressure < 11.0F;
  bool waterValid = waterTemperatureStatus == SensorStatus::Valid && std::isfinite(water) && water < 199.0F;
  bool oilValid = oilTemperatureStatus == SensorStatus::Valid && std::isfinite(oil) && oil < 199.0F;
  const bool transmissionValid =
      transmissionTemperatureStatus == SensorStatus::Valid && std::isfinite(transmission) && transmission < 199.0F;
  if (transmissionValid) recordedMaxTransmissionTemp.observe(static_cast<int>(transmission), true);
  recordedMaxOilPressure.observe(pressure, pressureValid);
  recordedMaxWaterTemp.observe(water, waterValid);
  if (oilValid) recordedMaxOilTempTop.observe(static_cast<int>(oil), true);

  // 異常値を平滑化に混ぜず、復帰後の最初の値から再開する。最高値は保持する。
  auto smooth = [](float target, bool valid, float alpha, float& previous) -> float
  {
    if (!valid)
    {
      previous = std::numeric_limits<float>::quiet_NaN();
      return 0.0F;
    }
    if (std::isnan(previous)) previous = target;
    previous += alpha * (target - previous);
    return previous;
  };
  monitoredPressure = smooth(pressure, pressureValid, OIL_PRESSURE_SMOOTHING_ALPHA, smoothOilPressure);
  monitoredWaterTemp = smooth(water, waterValid, 0.1F, smoothWaterTemp);
  monitoredOilTemp = smooth(oil, oilValid, 0.1F, smoothOilTemp);
  monitoredTransmissionTemp = smooth(transmission, transmissionValid, 0.1F, smoothTransmissionTemp);
  updateLowPressureWarning(currentGForce, monitoredPressure, pressureValid);
  risk::history.update(static_cast<uint32_t>(millis()), {monitoredPressure, currentGForce, monitoredOilTemp, pressureValid,
                                                         oilValid, isLowPressureQualified(), currentGCardinalDirection});
}

// ────────────────────── メニュー画面描画 ──────────────────────
void drawMenuScreen()
{
  mainCanvas.fillScreen(COLOR_BLACK);
  mainCanvas.setFont(&fonts::FreeSansBold12pt7b);
  mainCanvas.setTextSize(1);
  mainCanvas.setTextColor(COLOR_WHITE);

  // フラットデザインの枠を描く
  constexpr uint16_t BORDER_COLOR = rgb565(80, 80, 80);
  // センサー無効時に表示する文字列
  [[maybe_unused]] constexpr char DISABLED_STR[] = "Disabled";
  mainCanvas.drawRect(0, 0, LCD_WIDTH, LCD_HEIGHT, BORDER_COLOR);

  // 温度3行・油圧・警告2行・照度2行の下に状態と操作案内を置く。
  constexpr int lineHeight = 24;
  int y = 3;
  char valStr[8];  // 数値表示用バッファ

  // 最高水温を表示
  mainCanvas.setCursor(10, y);
  mainCanvas.print("WATER.T MAX:");
#if SENSOR_WATER_TEMP_PRESENT
  // 小数点を表示しない
  if (recordedMaxWaterTemp.hasValue())
    snprintf(valStr, sizeof(valStr), "%6.0f", recordedMaxWaterTemp.value());
  else
    snprintf(valStr, sizeof(valStr), "---");
  mainCanvas.drawRightString(valStr, LCD_WIDTH - 10, y);
#else
  // センサー無効時は Disabled と表示
  mainCanvas.drawRightString(DISABLED_STR, LCD_WIDTH - 10, y);
#endif

  y += lineHeight;
  // 最高油温を表示
  mainCanvas.setCursor(10, y);
  mainCanvas.print("OIL.T MAX:");
#if SENSOR_OIL_TEMP_PRESENT
  if (recordedMaxOilTempTop.hasValue())
    snprintf(valStr, sizeof(valStr), "%6d", recordedMaxOilTempTop.value());
  else
    snprintf(valStr, sizeof(valStr), "---");
  mainCanvas.drawRightString(valStr, LCD_WIDTH - 10, y);
#else
  // センサー無効時は Disabled と表示
  mainCanvas.drawRightString(DISABLED_STR, LCD_WIDTH - 10, y);
#endif

  y += lineHeight;
  mainCanvas.setCursor(10, y);
  mainCanvas.print("T/M.T MAX:");
#if SENSOR_TRANSMISSION_TEMP_PRESENT
  if (recordedMaxTransmissionTemp.hasValue())
    snprintf(valStr, sizeof(valStr), "%6d", recordedMaxTransmissionTemp.value());
  else
    snprintf(valStr, sizeof(valStr), "---");
  mainCanvas.drawRightString(valStr, LCD_WIDTH - 10, y);
#else
  mainCanvas.drawRightString(DISABLED_STR, LCD_WIDTH - 10, y);
#endif

  y += lineHeight;
  // 最高油圧を表示
  mainCanvas.setCursor(10, y);
  mainCanvas.print("OIL.P MAX:");
#if SENSOR_OIL_PRESSURE_PRESENT
  if (recordedMaxOilPressure.hasValue())
    snprintf(valStr, sizeof(valStr), "%6.1f", recordedMaxOilPressure.value());
  else
    snprintf(valStr, sizeof(valStr), "---");
  mainCanvas.drawRightString(valStr, LCD_WIDTH - 10, y);
#else
  // センサー無効時は Disabled と表示
  mainCanvas.drawRightString(DISABLED_STR, LCD_WIDTH - 10, y);
#endif

  y += lineHeight;
  // 直近の低油圧イベント情報を2行で表示
  mainCanvas.setCursor(10, y);
  mainCanvas.print("OIL.P WARN:");
  y += lineHeight;
  if (lastLowEventDuration > 0.0F)
  {
    // 方向, G値, 継続秒数, 油圧をカンマ区切りで作成（カンマ後にスペースを入れる）
    char detailStr[40];
    snprintf(detailStr, sizeof(detailStr), "%s, %.1fG, %.1fs, %.1f", lastLowEventDir, lastLowEventG, lastLowEventDuration,
             lastLowEventPressure);

    const int right = LCD_WIDTH - 10;  // 右端位置
    // 詳細文字列の幅と高さを測定（通常フォント）
    mainCanvas.setFont(&fonts::FreeSansBold12pt7b);
    int textWidth = mainCanvas.textWidth(detailStr);
    int textHeight = mainCanvas.fontHeight();

    // 単位 "x100kPa" の幅と高さを小さいフォントで測定
    mainCanvas.setFont(&fonts::Font0);
    int unitWidth = mainCanvas.textWidth("x100kPa");
    int unitHeight = mainCanvas.fontHeight();

    int startX = right - unitWidth - textWidth;

    // 詳細文字列を描画
    mainCanvas.setFont(&fonts::FreeSansBold12pt7b);
    mainCanvas.setCursor(startX, y);
    mainCanvas.print(detailStr);

    // 単位部分を小さいフォントで描画（数値の下端に揃える）
    mainCanvas.setFont(&fonts::Font0);
    mainCanvas.setCursor(startX + textWidth + 5, y + textHeight - unitHeight - 4);
    mainCanvas.print("x100kPa");
    // フォントを元に戻す
    mainCanvas.setFont(&fonts::FreeSansBold12pt7b);
  }
  else
  {
    mainCanvas.drawRightString("None", LCD_WIDTH - 10, y);
  }

  y += lineHeight;
  mainCanvas.setCursor(10, y);
#if SENSOR_AMBIENT_LIGHT_PRESENT
  // 現在のLUX値を表示
  mainCanvas.print("LUX LATEST:");
  snprintf(valStr, sizeof(valStr), "%6d", latestLux);
  mainCanvas.drawRightString(valStr, LCD_WIDTH - 10, y);

  y += lineHeight;
  mainCanvas.setCursor(10, y);
  // 照度の中央値を表示
  mainCanvas.print("LUX MEDIAN:");
  char medStr[8];
  snprintf(medStr, sizeof(medStr), "%6d", medianLuxValue);
  mainCanvas.drawRightString(medStr, LCD_WIDTH - 10, y);
#else
  // LUX センサーが無い場合は両方 Disabled を表示
  mainCanvas.print("LUX LATEST:");
  mainCanvas.drawRightString(DISABLED_STR, LCD_WIDTH - 10, y);

  y += lineHeight;
  mainCanvas.setCursor(10, y);
  mainCanvas.print("LUX MEDIAN:");
  mainCanvas.drawRightString(DISABLED_STR, LCD_WIDTH - 10, y);
#endif

  // 戻る案内を左下へ配置
  mainCanvas.setCursor(10, LCD_HEIGHT - 20);
  mainCanvas.setFont(&fonts::Font0);
  mainCanvas.printf("Tap screen to return");

  mainCanvas.setFont(&fonts::Font0);
  mainCanvas.setTextColor(COLOR_WHITE, COLOR_BLACK);
  mainCanvas.setCursor(10, 199);
  mainCanvas.printf("OIL.P:%s  OIL.T:%s  WATER.T:%s  T/M.T:%s",
                    sensorText(oilPressureStatus) ? sensorText(oilPressureStatus) : "OK",
                    sensorText(oilTemperatureStatus) ? sensorText(oilTemperatureStatus) : "OK",
                    sensorText(waterTemperatureStatus) ? sensorText(waterTemperatureStatus) : "OK",
                    sensorText(transmissionTemperatureStatus) ? sensorText(transmissionTemperatureStatus) : "OK");
  mainCanvas.pushSprite(0, 0);
  display.waitDMA();
}

void refreshMenuScreen(bool force)
{
  static uint32_t previousDrawMs = 0;
  uint32_t now = millis();
  if (force || now - previousDrawMs >= 250)
  {
    drawMenuScreen();
    previousDrawMs = now;
  }
}

// ────────────────────── ゲージ状態リセット ──────────────────────
void resetGaugeState()
{
  invalidateLowWarningHistoryIndicator();
  invalidateLowPressureWarning();
  invalidateRacingIndicator();
  // 次のゲージ更新で完成した画面を一度だけ転送する。
  displayCache = {};
}
