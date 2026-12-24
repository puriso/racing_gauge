#include "sensor.h"

#include <M5CoreS3.h>
#include <Wire.h>

#include <algorithm>
#include <cmath>
#include <numeric>

#include "adc_reader.h"

// ────────────────────── グローバル変数 ──────────────────────
float oilPressureSamples[PRESSURE_SAMPLE_SIZE] = {};
float waterTemperatureSamples[WATER_TEMP_SAMPLE_SIZE] = {};
float oilTemperatureSamples[OIL_TEMP_SAMPLE_SIZE] = {};
float transmissionTemperatureSamples[OIL_TEMP_SAMPLE_SIZE] = {};
bool oilPressureOverVoltage = false;
SensorStatus oilPressureStatus = SENSOR_OIL_PRESSURE_PRESENT ? SensorStatus::Pending : SensorStatus::Disabled;
SensorStatus waterTemperatureStatus = SENSOR_WATER_TEMP_PRESENT ? SensorStatus::Pending : SensorStatus::Disabled;
SensorStatus oilTemperatureStatus = SENSOR_OIL_TEMP_PRESENT ? SensorStatus::Pending : SensorStatus::Disabled;
SensorStatus transmissionTemperatureStatus =
    SENSOR_TRANSMISSION_TEMP_PRESENT ? SensorStatus::Pending : SensorStatus::Disabled;
float currentGForce = 0.0F;
const char* currentGDirection = "Right";
GDirection currentGCardinalDirection = GDirection::None;
static int oilPressureIndex = 0;
static int waterTempIndex = 0;
static int oilTempIndex = 0;
static int transmissionTempIndex = 0;

// 最初の温度取得かどうかのフラグ
static bool isFirstWaterTempSample = true;
static bool isFirstOilTempSample = true;
static bool isFirstTransmissionTempSample = true;

// 温度サンプリング間隔 [ms]
// 500msごとに取得し、2サンプルで約1秒平均となる
constexpr int TEMP_SAMPLE_INTERVAL_MS = 500;
constexpr float SUPPLY_VOLTAGE = 5.0f;
// 電圧降下は config で設定
constexpr float CORRECTION_FACTOR = SUPPLY_VOLTAGE / (SUPPLY_VOLTAGE - VOLTAGE_DROP);
constexpr float THERMISTOR_R25 = 10000.0f;
constexpr float THERMISTOR_B_CONSTANT = 3380.0f;
constexpr float ABSOLUTE_TEMPERATURE_25 = 298.16f;  // 273.16 + 25
constexpr float SERIES_REFERENCE_RES = 10000.0f;

void markAdcInitializationFailure()
{
  if (SENSOR_OIL_PRESSURE_PRESENT) oilPressureStatus = SensorStatus::CommunicationError;
  if (SENSOR_WATER_TEMP_PRESENT) waterTemperatureStatus = SensorStatus::CommunicationError;
  if (SENSOR_OIL_TEMP_PRESENT) oilTemperatureStatus = SensorStatus::CommunicationError;
  if (SENSOR_TRANSMISSION_TEMP_PRESENT) transmissionTemperatureStatus = SensorStatus::CommunicationError;
}

static void markAdcCommunicationFailure()
{
  markAdcInitializationFailure();
  // 別チャンネルの次回取得を待たず、古い測定値を異常として無効化する。
  if (SENSOR_OIL_PRESSURE_PRESENT) std::fill_n(oilPressureSamples, PRESSURE_SAMPLE_SIZE, 0.0F);
  if (SENSOR_WATER_TEMP_PRESENT) std::fill_n(waterTemperatureSamples, WATER_TEMP_SAMPLE_SIZE, 200.0F);
  if (SENSOR_OIL_TEMP_PRESENT) std::fill_n(oilTemperatureSamples, OIL_TEMP_SAMPLE_SIZE, 200.0F);
  if (SENSOR_TRANSMISSION_TEMP_PRESENT) std::fill_n(transmissionTemperatureSamples, OIL_TEMP_SAMPLE_SIZE, 200.0F);
  waterTempIndex = oilTempIndex = transmissionTempIndex = 0;
  isFirstWaterTempSample = isFirstOilTempSample = isFirstTransmissionTempSample = true;
}

// ────────────────────── ユーティリティ ──────────────────────
static auto convertAdcToVoltage(int16_t rawAdc) -> float { return (rawAdc * 6.144F) / 2047.0F; }

static auto convertVoltageToOilPressure(float voltage) -> float
{
  // 4.9V 以上はショートエラーとみなし 0 扱い
  if (voltage >= 4.9F)
  {
    return 0.0F;
  }

  voltage *= CORRECTION_FACTOR;
  // 電源電圧近くまで上昇してもそのまま変換し、
  // 12bar 以上かどうかは呼び出し側で判断する

  // センサー実測式に基づき圧力へ変換
  return (voltage > 0.5F) ? 2.5F * (voltage - 0.5F) : 0.0F;
}

static auto convertVoltageToTemp(float voltage) -> float
{
  voltage *= CORRECTION_FACTOR;
  // 電源電圧より高い/等しい電圧は異常値として捨てる
  if (voltage <= 0.0F || voltage >= SUPPLY_VOLTAGE)
  {
    return 200.0F;
  }

  // 分圧式よりサーミスタ抵抗値を算出
  // R = Rref * (V / (Vcc - V))  (サーミスタがGND側の場合)
  float resistance = SERIES_REFERENCE_RES * (voltage / (SUPPLY_VOLTAGE - voltage));

  // Steinhart–Hart の簡易形 (β式)
  float kelvin =
      THERMISTOR_B_CONSTANT / (log(resistance / THERMISTOR_R25) + THERMISTOR_B_CONSTANT / ABSOLUTE_TEMPERATURE_25);

  return std::isnan(kelvin) ? 200.0F : kelvin - 273.16F;
}

// ────────────────────── 温度読み取り ──────────────────────
// 指定チャンネルから温度を取得して摂氏に変換
static auto readTemperatureChannel(uint8_t ch, SensorStatus& status) -> float
{
  int16_t raw = 0;
  if (!readAdcChannel(ch, raw))
  {
    markAdcCommunicationFailure();
    return 200.0F;
  }
  float value = convertVoltageToTemp(convertAdcToVoltage(raw));
  status = std::isfinite(value) && value < 199.0F ? SensorStatus::Valid : SensorStatus::InvalidValue;
  return value;
}

// ────────────────────── サンプルバッファ更新 ──────────────────────
// 初回は全要素を同じ値で埋め、その後はリングバッファ更新
template <size_t N>
static void updateSampleBuffer(float value, float (&buffer)[N], int& index, bool& first)
{
  constexpr float ERROR_THRESHOLD = 199.0F;
  // 通信失敗を正常値と平均せず、復帰時も最初の正常値から再開する。
  if (!std::isfinite(value) || value >= ERROR_THRESHOLD)
  {
    std::fill_n(buffer, N, 200.0F);
    index = 0;
    first = true;
    return;
  }
  if (first)
  {
    for (float& v : buffer)
    {
      v = value;
    }
    // 初期化直後は最初の要素から更新を再開する
    index = 0;
    first = false;
  }
  else
  {
    buffer[index] = value;
    index = (index + 1) % N;
  }
}

// ────────────────────── 油圧取得 ──────────────────────
static void acquireOilPressure()
{
#if SENSOR_OIL_PRESSURE_PRESENT
  const bool recovering =
      oilPressureStatus == SensorStatus::CommunicationError || oilPressureStatus == SensorStatus::InvalidValue;
  int16_t rawAdc = 0;
  bool pressureReadSucceeded = readAdcChannel(ADC_CH_OIL_PRESSURE, rawAdc);
  float voltage = convertAdcToVoltage(rawAdc);
  oilPressureOverVoltage = pressureReadSucceeded && voltage >= 4.9F;
  if (!pressureReadSucceeded)
  {
    markAdcCommunicationFailure();
  }
  else
  {
    // 0Vの信号断線と、正常な0bar（約0.5V）を区別する。
    oilPressureStatus = oilPressureOverVoltage || rawAdc <= 0 || convertVoltageToOilPressure(voltage) >= 11.0F
                            ? SensorStatus::InvalidValue
                            : SensorStatus::Valid;
  }
  float pressureValue = oilPressureStatus == SensorStatus::Valid ? convertVoltageToOilPressure(voltage) : 0.0F;
  // 復帰時は故障前の値や異常時の0を混ぜず、最初の正常値から平均を再開する。
  if (recovering && oilPressureStatus == SensorStatus::Valid)
  {
    std::fill_n(oilPressureSamples, PRESSURE_SAMPLE_SIZE, pressureValue);
  }
  else
  {
    oilPressureSamples[oilPressureIndex] = pressureValue;
  }
#else
  oilPressureSamples[oilPressureIndex] = 0.0F;
  oilPressureOverVoltage = false;
#endif
  oilPressureIndex = (oilPressureIndex + 1) % PRESSURE_SAMPLE_SIZE;
}

// ────────────────────── センサ取得 ──────────────────────
void acquireSensorData()
{
  static unsigned long lastTempSampleTime = 0;
  static bool transmissionPending = false;

  // デモモード用の変数
  // デモ用電圧とシーケンス管理変数
  static float demoVoltage = 0.0F;    // 現在のデモ電圧
  static unsigned long demoTick = 0;  // 更新タイマ
  static bool inPattern = false;      // 0→5V上昇後のパターンフェーズか
  static size_t patternIndex = 0;     // パターンインデックス
  // デモモードでの電圧変化パターン
  // 5V到達後に 5,0,5,4,3,2,1,0,1,2,3,4,5,0,0,2.5 と0.5秒ごとに変化させる
  constexpr float patternSeq[] = {5.0F, 0.0F, 5.0F, 4.0F, 3.0F, 2.0F, 1.0F, 0.0F,
                                  1.0F, 2.0F, 3.0F, 4.0F, 5.0F, 0.0F, 0.0F, 2.5F};

  unsigned long now = millis();

  // IMU から加速度を取得
  float ax = 0.0F, ay = 0.0F, az = 0.0F;
  M5.Imu.getAccelData(&ax, &ay, &az);

  // ── 起動直後は複数サンプルからオフセットを平均化 ──
  static bool gForceOffsetInitialized = false;
  static float axOffset = 0.0F;
  static float ayOffset = 0.0F;
  static float azOffset = 0.0F;
  static int offsetSampleCount = 0;
  static unsigned long imuSettlingStart = 0;      // IMU 初期化時刻
  constexpr unsigned long IMU_SETTLING_MS = 200;  // IMU安定化待ち時間 [ms]
  constexpr int verticalAxis = 2;                 // 0:X, 1:Y, 2:Z（上下G検知は無効）
  if (!gForceOffsetInitialized)
  {
    // 初回呼び出し時に開始時刻を記録
    if (imuSettlingStart == 0)
    {
      imuSettlingStart = now;
    }

    // センサが安定するまで待機
    if (now - imuSettlingStart < IMU_SETTLING_MS)
    {
      currentGForce = 0.0F;
      currentGCardinalDirection = GDirection::None;
      currentGDirection = "Right";
      return;
    }

    axOffset += ax;
    ayOffset += ay;
    azOffset += az;
    offsetSampleCount++;
    if (offsetSampleCount >= 20)
    {
      axOffset /= offsetSampleCount;
      ayOffset /= offsetSampleCount;
      azOffset /= offsetSampleCount;
      // 縦軸判定は無効化のため処理なし
      gForceOffsetInitialized = true;
    }
    else
    {
      // オフセット確定までは 0G 扱い
      currentGForce = 0.0F;
      currentGCardinalDirection = GDirection::None;
      currentGDirection = "Right";
      return;
    }
  }

  float adjX = ax - axOffset;
  float adjY = ay - ayOffset;
  float adjZ = az - azOffset;

  // 縦軸を除いた 2 軸のみで判定
  int lateralAxis = 0;       // 左右成分を持つ軸
  int longitudinalAxis = 0;  // 前後成分を持つ軸
  if (verticalAxis == 0)
  {
    lateralAxis = 1;       // Y: 左右
    longitudinalAxis = 2;  // Z: 前後
  }
  else if (verticalAxis == 1)
  {
    lateralAxis = 0;       // X: 左右
    longitudinalAxis = 2;  // Z: 前後
  }
  else  // verticalAxis == 2
  {
    lateralAxis = 1;       // Y: 左右
    longitudinalAxis = 0;  // X: 前後
  }

  float lat = (lateralAxis == 0) ? adjX : (lateralAxis == 1) ? adjY : adjZ;
  float lon = (longitudinalAxis == 0) ? adjX : (longitudinalAxis == 1) ? adjY : adjZ;
  float absLat = fabsf(lat);
  float absLon = fabsf(lon);

  // 方向判定。許容角度 10 度以内で単独方向とする
  constexpr float PURE_TAN = 0.17632698F;  // tan(10度)
  currentGForce = sqrtf((lat * lat) + (lon * lon));
  currentGCardinalDirection = cardinalGDirection(lat, lon);
  if (absLat <= absLon * PURE_TAN)
  {
    // 前後方向として扱う
    currentGDirection = (lon >= 0.0F) ? "Front" : "Rear";
  }
  else if (absLon <= absLat * PURE_TAN)
  {
    // 左右方向として扱う
    currentGDirection = (lat >= 0.0F) ? "Right" : "Left";
  }
  else
  {
    // 斜め方向 (Front/Rear + Left/Right)
    if (lon >= 0.0F)
    {
      currentGDirection = (lat >= 0.0F) ? "FR" : "FL";
    }
    else
    {
      currentGDirection = (lat >= 0.0F) ? "RR" : "RL";
    }
  }

  // デモモード処理
#if DEMO_MODE_ENABLED
  // 上昇フェーズ
  if (!inPattern)
  {
    if (now - demoTick >= 1000)
    {
      demoVoltage += 0.25F;
      if (demoVoltage >= 5.0F)
      {
        demoVoltage = 5.0F;
        inPattern = true;
        patternIndex = 0;
      }
      demoTick = now;
    }
  }
  else
  {
    // パターンフェーズ
    if (now - demoTick >= 500)
    {
      demoVoltage = patternSeq[patternIndex];
      patternIndex++;
      if (patternIndex >= sizeof(patternSeq) / sizeof(patternSeq[0]))
      {
        patternIndex = 0;
        inPattern = false;
        demoVoltage = 0.0F;
      }
      demoTick = now;
    }
  }

  float demoPressure = convertVoltageToOilPressure(demoVoltage);
  // 温度センサは電圧変化と逆の振る舞いにする
  float demoTemp = convertVoltageToTemp(SUPPLY_VOLTAGE - demoVoltage);

  oilPressureStatus = demoVoltage >= 4.9F ? SensorStatus::InvalidValue : SensorStatus::Valid;
  waterTemperatureStatus = oilTemperatureStatus = demoTemp >= 199.0F ? SensorStatus::InvalidValue : SensorStatus::Valid;
  oilPressureSamples[oilPressureIndex] = demoPressure;
  updateSampleBuffer(demoTemp, waterTemperatureSamples, waterTempIndex, isFirstWaterTempSample);
  updateSampleBuffer(demoTemp, oilTemperatureSamples, oilTempIndex, isFirstOilTempSample);
#if SENSOR_TRANSMISSION_TEMP_PRESENT
  transmissionTemperatureStatus = oilTemperatureStatus;
  updateSampleBuffer(demoTemp, transmissionTemperatureSamples, transmissionTempIndex, isFirstTransmissionTempSample);
#endif

  Serial.printf("[DEMO] V:%.2f P:%.2f T:%.1f\n", demoVoltage, demoPressure, demoTemp);

  oilPressureIndex = (oilPressureIndex + 1) % PRESSURE_SAMPLE_SIZE;
  return;
#endif

  // ── 通常センサ読み取り ──
  acquireOilPressure();

  if (now - lastTempSampleTime >= TEMP_SAMPLE_INTERVAL_MS)
  {
    lastTempSampleTime = now;
#if SENSOR_WATER_TEMP_PRESENT
    updateSampleBuffer(readTemperatureChannel(ADC_CH_WATER_TEMP, waterTemperatureStatus), waterTemperatureSamples,
                       waterTempIndex, isFirstWaterTempSample);
#endif
#if SENSOR_OIL_TEMP_PRESENT
    updateSampleBuffer(readTemperatureChannel(ADC_CH_OIL_TEMP, oilTemperatureStatus), oilTemperatureSamples, oilTempIndex,
                       isFirstOilTempSample);
#endif
    transmissionPending = SENSOR_TRANSMISSION_TEMP_PRESENT;
  }
  else if (transmissionPending && now - lastTempSampleTime >= TEMP_SAMPLE_INTERVAL_MS / 2)
  {
    // A3の捨て読み・本読みを水温と油温の中間に置き、1フレームの変換回数を増やさない。
    transmissionPending = false;
    updateSampleBuffer(readTemperatureChannel(ADC_CH_TRANSMISSION_TEMP, transmissionTemperatureStatus),
                       transmissionTemperatureSamples, transmissionTempIndex, isFirstTransmissionTempSample);
  }
}
