"""生ADCの全域往復と、中間カウントの欠損を検証する。"""

import copy
import unittest

from adc_steps import validate_adc_steps


def fixture():
    frames = [{'raw': {'adc': [151, 168, 551, 181]}} for _ in range(48)]
    values = list(range(2048)) + list(range(2046, -1, -1)) + list(range(1, 11))
    frames.extend({'raw': {'adc': [value, value, value, value]}} for value in values)
    return frames


class AdcStepsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.frames = fixture()

    def test_accepts_every_count_on_both_legs_without_holds(self):
        validate_adc_steps(self.frames)
        self.assertEqual(self.frames[48]['raw']['adc'], [0, 0, 0, 0])
        self.assertEqual(self.frames[49]['raw']['adc'], [1, 1, 1, 1])
        self.assertEqual(self.frames[2095]['raw']['adc'], [2047, 2047, 2047, 2047])
        self.assertEqual(self.frames[2096]['raw']['adc'], [2046, 2046, 2046, 2046])
        self.assertEqual(self.frames[4142]['raw']['adc'], [0, 0, 0, 0])

    def test_rejects_skipped_intermediate_count(self):
        frames = copy.deepcopy(self.frames)
        frames[49]['raw']['adc'][0] = 2
        with self.assertRaisesRegex(ValueError, '1カウント'):
            validate_adc_steps(frames)

    def test_rejects_a_held_count(self):
        frames = copy.deepcopy(self.frames)
        frames[49]['raw']['adc'] = [0, 0, 0, 0]
        with self.assertRaisesRegex(ValueError, '1カウント'):
            validate_adc_steps(frames)

    def test_rejects_truncated_recording(self):
        with self.assertRaisesRegex(ValueError, '173秒'):
            validate_adc_steps(self.frames[:-1])

    def test_rejects_corruption_in_a_sample_between_draws(self):
        frames = copy.deepcopy(self.frames)
        for index, frame in enumerate(frames):
            frame['sample_index'] = index * 60 // 24
        samples = []
        for index in range(173 * 60 + 1):
            stimulus = (index * 48 + 60) // 120
            adc = self.frames[stimulus]['raw']['adc']
            samples.append({f'adc{channel}': value for channel, value in enumerate(adc)})
        for frame in frames:
            latest = samples[frame['sample_index']]
            frame['raw']['adc'] = [latest[f'adc{channel}'] for channel in range(4)]
        validate_adc_steps(frames, samples)
        self.assertEqual(frames[49]['raw']['adc'], [1, 1, 1, 1])
        self.assertEqual(frames[50]['raw']['adc'], [2, 2, 2, 2])
        # 2秒直後、24FPSでは直接描画されない取得値だけを壊す。
        self.assertNotIn(121, [frame['sample_index'] for frame in frames])
        samples[121]['adc0'] = 2
        with self.assertRaisesRegex(ValueError, '描画の間の60Hz取得'):
            validate_adc_steps(frames, samples)


if __name__ == '__main__':
    unittest.main()
