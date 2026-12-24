#ifndef SENSOR_H
#define SENSOR_H

#include <Adafruit_ADS1X15.h>

#include <cstddef>
#include <cstdint>

#include "config.h"
#include "g_direction.h"

extern float oilPressureSamples[PRESSURE_SAMPLE_SIZE];
extern float waterTemperatureSamples[WATER_TEMP_SAMPLE_SIZE];
extern float oilTemperatureSamples[OIL_TEMP_SAMPLE_SIZE];
extern float transmissionTemperatureSamples[OIL_TEMP_SAMPLE_SIZE];
extern bool oilPressureOverVoltage;
extern float currentGForce;                   // 起動時からの水平加速度変化 [G]
extern const char* currentGDirection;         // 現在の加速度の向き (FR/RR/FL/RL, Front, Rear など)
extern GDirection currentGCardinalDirection;  // グラフ用の主方向 (F/R/L/B)

enum class SensorStatus : uint8_t
{
  Pending,
  Valid,
  CommunicationError,
  InvalidValue,
  Disabled
};

extern SensorStatus oilPressureStatus;
extern SensorStatus waterTemperatureStatus;
extern SensorStatus oilTemperatureStatus;
extern SensorStatus transmissionTemperatureStatus;
void markAdcInitializationFailure();

void acquireSensorData();

// 平均計算テンプレート
template <size_t N>
inline auto calculateAverage(const float (&values)[N]) -> float
{
  // 配列サイズが0の場合は0を返す
  if (N == 0)
  {
    return 0.0F;
  }

  float sum = 0.0F;
  for (size_t i = 0; i < N; ++i)
  {
    sum += values[i];
  }
  return sum / static_cast<float>(N);
}

#endif  // SENSOR_H
