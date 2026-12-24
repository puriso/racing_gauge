"""境界時刻と既知のステップ入力で、録画用期待値の意味を検証する。"""

import unittest

from reference import Reference


class ReferenceTest(unittest.TestCase):
    def setUp(self):
        self.reference = Reference(
            dict(median_size=6, als_interval_ms=8000, lux_day=15, lux_dusk=10, brightness=[255, 200, 60],
                 pressure_alpha=0.3, racing_g=1.0, racing_hold_ms=100, racing_duration_ms=180000),
            dict(oil_temp=1, water_temp=1, pressure=1, transmission_temp=1, ambient=1))

    def sample(self, time, **values):
        return self.reference.step(dict(time_ms=time, oil_c=100, water_c=95, pressure_bar=5, transmission_c=88,
                                        g=0, menu=False, lux=100) | values)

    def test_known_step_response(self):
        self.sample(0, pressure_bar=0, oil_c=0)
        first = self.sample(16, pressure_bar=10, oil_c=100)
        second = self.sample(33, pressure_bar=10, oil_c=100)
        self.assertEqual((first['pressure_bar'], second['pressure_bar']), (3.0, 5.1))
        self.assertEqual((first['oil_c'], second['oil_c']), (10.0, 19.0))

    def test_sensor_faults_do_not_erase_peaks_or_mix_into_smoothing(self):
        self.sample(0)
        result = self.sample(16, oil_c=200, water_c=200, pressure_fault=True)
        self.assertEqual(result['oil_c'], 0)
        self.assertEqual(result['water_c'], 0)
        self.assertEqual(result['pressure_bar'], 0)
        self.assertEqual(result['maxima'], [100, 95, 5, 88])
        recovered = self.sample(33)
        self.assertEqual(recovered['monitor'], [100, 95, 5, 88])

    def test_initial_invalid_values_leave_maxima_unmeasured(self):
        pending = self.sample(0, status=[0] * 4)
        self.assertEqual(pending['maxima'], [None] * 4)
        invalid = self.sample(1000, oil_c=200, water_c=200, status=[3, 3, 2, 3])
        self.assertEqual(invalid['maxima'], [None] * 4)
        first = self.sample(1500, oil_c=-15, water_c=-18, status=[1, 1, 1, 1])
        self.assertEqual(first['maxima'], [-15, -18, 5, 88])

    def test_negative_maxima_survive_faults_and_cross_zero(self):
        self.sample(0, oil_c=-15, water_c=-18)
        warmer = self.sample(1000, oil_c=-8, water_c=-12)
        self.assertEqual(warmer['maxima'][:2], [-8, -12])
        colder = self.sample(1500, oil_c=-19, water_c=-20)
        self.assertEqual(colder['maxima'][:2], [-8, -12])
        failed = self.sample(2000, oil_c=200, water_c=200, status=[3, 3, 1, 3])
        self.assertEqual(failed['maxima'][:2], [-8, -12])
        zero = self.sample(2500, oil_c=0, water_c=0)
        self.assertEqual(zero['maxima'][:2], [0, 0])
        positive = self.sample(3000, oil_c=5, water_c=10)
        self.assertEqual(positive['maxima'][:2], [5, 10])

    def test_racing_hold_and_expiry_boundaries(self):
        self.assertFalse(self.sample(0, g=1)['racing'])
        self.assertFalse(self.sample(99, g=1)['racing'])
        self.assertTrue(self.sample(100, g=1)['racing'])
        self.assertTrue(self.sample(180099)['racing'])
        self.assertFalse(self.sample(180100)['racing'])

    def test_short_g_does_not_enter_racing(self):
        self.sample(0, g=2)
        self.assertFalse(self.sample(50)['racing'])

    def test_low_delay_and_hold_boundaries(self):
        self.assertFalse(self.sample(1000, g=2, pressure_bar=2)['low'])
        self.assertFalse(self.sample(1499, g=2, pressure_bar=2)['low'])
        self.assertTrue(self.sample(1500, g=2, pressure_bar=2)['low'])
        self.assertTrue(self.sample(4499)['low'])
        self.assertFalse(self.sample(4500)['low'])

    def test_upper_median_startup_and_light_changes(self):
        self.assertEqual(self.sample(0)['brightness_pwm'], 255)
        self.assertEqual(self.sample(8000)['brightness_pwm'], 255)
        self.assertEqual(self.sample(16000)['brightness_pwm'], 255)
        for time in (24000, 32000, 40000):
            self.assertEqual(self.sample(time, lux=12)['brightness_pwm'], 255)
        self.assertEqual(self.sample(48000, lux=12)['brightness_pwm'], 200)

    def test_startup_uses_only_measured_lux_including_zero(self):
        # 0luxは有効な測定値。偶数点なら上側の中央値を使い、7回目は最古の値を除く。
        for index, (lux, median, pwm) in enumerate([
                (12, 12, 200), (0, 12, 200), (0, 0, 60), (15, 12, 200),
                (10, 10, 200), (100, 12, 200), (0, 10, 200)]):
            result = self.sample(index * 8000, lux=lux)
            self.assertEqual((result['lux_median'], result['brightness_pwm']), (median, pwm))

    def test_night_menu_and_racing_restore_brightness(self):
        self.sample(0, lux=2)
        self.assertEqual(self.sample(1000, lux=2, menu=True)['brightness_pwm'], 255)
        self.assertEqual(self.sample(2000, lux=2)['brightness_pwm'], 60)
        self.sample(3000, lux=2, g=1)
        self.assertEqual(self.sample(3100, lux=2, g=1)['brightness_pwm'], 255)
        self.assertEqual(self.sample(183100, lux=2)['brightness_pwm'], 60)

    def test_monitoring_continues_in_menu_without_racing(self):
        self.sample(1000, menu=True, g=2, pressure_bar=1)
        pending = self.sample(1499, menu=True, g=2, pressure_bar=1)
        qualified = self.sample(1500, menu=True, g=2, pressure_bar=1, oil_c=140, water_c=120)
        self.assertFalse(pending['racing'])
        self.assertFalse(qualified['low'])
        self.assertTrue(qualified['warning_history'])
        self.assertEqual(qualified['maxima'], [140, 120, 1, 88])
        ended = self.sample(2000, menu=True)
        self.assertEqual(ended['low_event']['duration_s'], 1)
        self.assertEqual(ended['maxima'], [140, 120, 5, 88])

    def test_communication_failure_does_not_qualify_low(self):
        self.sample(1000, g=2, pressure_bar=0, status=[2, 2, 2, 2])
        failed = self.sample(2000, g=2, pressure_bar=0, status=[2, 2, 2, 2])
        self.assertFalse(failed['low'])
        self.assertFalse(failed['warning_history'])
        self.sample(3000, g=2, pressure_bar=0, status=[1, 1, 1, 1])
        self.assertTrue(self.sample(3500, g=2, pressure_bar=0, status=[1, 1, 1, 1])['low'])

    def test_setup_error_does_not_render_or_start_warning_timers(self):
        initial = self.sample(0, setup_error=True, g=2, pressure_bar=1, oil_c=200)
        self.assertIsNone(initial['oil_c'])
        self.assertIsNone(initial['water_c'])
        self.assertIsNone(initial['pressure_bar'])
        self.assertIsNone(self.reference.warning.start)
        self.assertIsNone(self.reference.g_since)
        self.assertEqual(len(self.reference.samples), 1)

    def test_first_loop_after_setup_starts_from_first_acquired_values(self):
        self.sample(0, setup_error=True, pressure_bar=0)
        first = self.sample(41)
        self.assertEqual(first['pressure_bar'], 5)
        self.assertEqual(first['oil_c'], 100)
        self.assertEqual(len(self.reference.samples), 1)


if __name__ == '__main__':
    unittest.main()
