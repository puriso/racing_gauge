"""ADC自体が毎フレーム1カウントずつ増減していることを検証する。"""

from timing import FRAME_RATE, SAMPLE_RATE


def validate_adc_steps(frames, samples=None):
    if len(frames) != 173 * FRAME_RATE + 1:
        raise ValueError('ADCステップの録画が173秒分そろっていません')
    warmup = 2 * FRAME_RATE
    for frame in frames[:warmup]:
        if frame['raw']['adc'] != [151, 168, 551, 181]:
            raise ValueError('IMU補正中のADC入力が一定ではありません')
    for index, frame in enumerate(frames[warmup:], start=warmup):
        phase = (index - warmup) % 4094
        value = phase if phase <= 2047 else 4094 - phase
        if frame['raw']['adc'] != [value, value, value, value]:
            raise ValueError(f'生ADCが毎フレーム1カウントずつ増減していません: {index}')
    if samples is not None:
        for index, row in enumerate(samples):
            stimulus = (2 * index * FRAME_RATE + SAMPLE_RATE) // (2 * SAMPLE_RATE)
            if stimulus < warmup:
                expected = [151, 168, 551, 181]
            else:
                phase = (stimulus - warmup) % 4094
                value = phase if phase <= 2047 else 4094 - phase
                expected = [value, value, value, value]
            if [row[f'adc{channel}'] for channel in range(4)] != expected:
                raise ValueError(f'描画の間の60Hz取得でも1カウント刻みが必要です: {index}')
