"""ADCカウントとIMU各軸から、本番センサー取得処理の期待値を独立計算する。"""

import math

from numeric import float32 as f32
from adc_bus_reference import AdcBusReference


class SensorReference:
    def __init__(self, settings, enabled):
        self.settings = settings
        self.enabled = enabled
        self.correction = f32(f32(settings['supply_v']) /
                              f32(f32(settings['supply_v']) - f32(settings['voltage_drop_v'])))
        self.buffers = {key: [0.0] * settings[size] for key, size in
                        [('oil_c', 'oil_samples'), ('water_c', 'water_samples'), ('pressure_bar', 'pressure_samples'),
                         ('transmission_c', 'oil_samples')]}
        self.indices = dict.fromkeys(self.buffers, 0)
        self.first = {'oil_c': True, 'water_c': True, 'transmission_c': True}
        self.last_temp = 0
        self.transmission_due = False
        self.adc_reads = [0] * 4
        self.adc_last = [-1] * 4
        self.bus = AdcBusReference(self.adc_reads, self.adc_last)
        self.imu_start = 0
        self.offset_count = 0
        self.offset = [0.0] * 3
        self.imu_ready = False
        self.g = 0.0
        self.direction = 'Right'
        self.cardinal = 0
        self.pressure_fault = False
        self.status = {key: 0 if enabled[sensor] else 4 for key, sensor in
                       [('oil_c', 'oil_temp'), ('water_c', 'water_temp'), ('pressure_bar', 'pressure'), ('transmission_c', 'transmission_temp')]}

    def voltage(self, raw):
        return f32(f32(raw * f32(self.settings['adc_full_scale_v'])) / self.settings['adc_max'])

    def pressure(self, voltage):
        if voltage >= f32(4.9):
            return 0.0
        corrected = f32(voltage * self.correction)
        return f32(f32(2.5) * f32(corrected - f32(0.5))) if corrected > f32(0.5) else 0.0

    def temperature(self, voltage):
        corrected = f32(voltage * self.correction)
        supply = f32(self.settings['supply_v'])
        if corrected <= 0 or corrected >= supply:
            return 200.0
        resistance = f32(f32(self.settings['series_resistance']) * f32(corrected / f32(supply - corrected)))
        denominator = math.log(f32(resistance / f32(self.settings['thermistor_r25']))) + f32(
            f32(self.settings['thermistor_beta']) / f32(self.settings['reference_k']))
        kelvin = f32(f32(self.settings['thermistor_beta']) / denominator)
        return f32(kelvin - f32(273.16))

    def read(self, adc, channel):
        value = self.bus.read(adc, channel)
        if value is None:
            for key, sensor in [('oil_c', 'oil_temp'), ('water_c', 'water_temp'), ('pressure_bar', 'pressure'), ('transmission_c', 'transmission_temp')]:
                if self.enabled[sensor]:
                    self.status[key] = 2
                    self.buffers[key] = [0.0 if key == 'pressure_bar' else 200.0] * len(self.buffers[key])
            self.indices['oil_c'] = self.indices['water_c'] = self.indices['transmission_c'] = 0
            self.first = {'oil_c': True, 'water_c': True, 'transmission_c': True}
            return None
        voltage = self.voltage(value)
        if channel == self.settings['pressure_channel'] and self.status['pressure_bar'] in (2, 3):
            # 異常から正常に戻った最初の油圧で、故障前の履歴を置き換える。
            pressure = self.pressure(voltage)
            if 0 < voltage < f32(4.9) and pressure < 11:
                self.buffers['pressure_bar'] = [pressure] * self.settings['pressure_samples']
        return voltage

    def update_imu(self, now, axes):
        if not self.imu_ready:
            if self.imu_start == 0:
                self.imu_start = now
            if now - self.imu_start < 200:
                return False
            self.offset = [f32(before + value) for before, value in zip(self.offset, axes)]
            self.offset_count += 1
            if self.offset_count < 20:
                return False
            self.offset = [f32(value / self.offset_count) for value in self.offset]
            self.imu_ready = True
        longitudinal = f32(axes[0] - self.offset[0])
        lateral = f32(axes[1] - self.offset[1])
        self.g = f32(math.sqrt(f32(f32(lateral * lateral) + f32(longitudinal * longitudinal))))
        self.cardinal = (0 if lateral == longitudinal == 0 else
                         (1 if longitudinal >= 0 else 4) if abs(longitudinal) >= abs(lateral) else
                         (2 if lateral >= 0 else 3))
        if abs(lateral) <= f32(abs(longitudinal) * f32(0.17632698)):
            self.direction = 'Front' if longitudinal >= 0 else 'Rear'
        elif abs(longitudinal) <= f32(abs(lateral) * f32(0.17632698)):
            self.direction = 'Right' if lateral >= 0 else 'Left'
        else:
            self.direction = ('F' if longitudinal >= 0 else 'R') + ('R' if lateral >= 0 else 'L')
        return True

    def step(self, now, raw):
        adc, axes = raw['adc'], [f32(value) for value in raw['imu']]
        self.bus.frame(now, raw.get('adc_fault', 0))
        if self.update_imu(now, axes):
            voltage = self.read(adc, self.settings['pressure_channel']) if self.enabled['pressure'] else 0.0
            if self.enabled['pressure'] and voltage is not None:
                self.status['pressure_bar'] = 3 if voltage <= 0 or voltage >= f32(4.9) or self.pressure(voltage) >= 11 else 1
            self.pressure_fault = voltage is not None and voltage >= f32(4.9) if self.enabled['pressure'] else False
            if voltage is None:
                self.buffers['pressure_bar'] = [0.0] * len(self.buffers['pressure_bar'])
            pressure = self.pressure(voltage) if self.status['pressure_bar'] == 1 and voltage is not None else 0.0
            self.buffers['pressure_bar'][self.indices['pressure_bar']] = pressure
            self.indices['pressure_bar'] = (self.indices['pressure_bar'] + 1) % len(self.buffers['pressure_bar'])
            elapsed = now - self.last_temp
            channels = []
            if elapsed >= self.settings['temp_interval_ms']:
                self.last_temp = now
                channels = [('water_c', 'water_temp', 'water_channel'), ('oil_c', 'oil_temp', 'oil_channel')]
                self.transmission_due = self.enabled['transmission_temp']
            elif self.transmission_due and elapsed >= self.settings['temp_interval_ms'] // 2:
                channels = [('transmission_c', 'transmission_temp', 'transmission_channel')]
                self.transmission_due = False
            for key, sensor, channel in channels:
                voltage = self.read(adc, self.settings[channel]) if self.enabled[sensor] else 0.0
                value = 200.0 if voltage is None else self.temperature(voltage) if self.enabled[sensor] else 0.0
                if self.enabled[sensor] and voltage is not None:
                    self.status[key] = 3 if not math.isfinite(value) or value >= 199 else 1
                if not math.isfinite(value) or value >= 199:
                    self.buffers[key] = [200.0] * len(self.buffers[key])
                    self.indices[key] = 0
                    self.first[key] = True
                elif self.first[key]:
                    self.buffers[key] = [value] * len(self.buffers[key])
                    self.indices[key] = 0
                    self.first[key] = False
                else:
                    self.buffers[key][self.indices[key]] = value
                    self.indices[key] = (self.indices[key] + 1) % len(self.buffers[key])
        return self.snapshot()

    def snapshot(self):
        averages = {}
        for key, values in self.buffers.items():
            total = 0.0
            for value in values:
                total = f32(total + value)
            averages[key] = f32(total / len(values))
        status = [self.status[key] for key in ('oil_c', 'water_c', 'pressure_bar', 'transmission_c')]
        if not self.bus.connected:
            status = [2 if value != 4 else 4 for value in status]
        return {**averages, 'status': status, 'g': self.g, 'g_direction': self.direction, 'g_cardinal': self.cardinal, 'pressure_fault': self.pressure_fault,
                'adc_reads': self.adc_reads.copy(), 'adc_last': self.adc_last.copy(),
                'adc_connected': self.bus.connected, 'adc_begin_calls': self.bus.attempts, 'adc_wait_ms': self.bus.wait}
