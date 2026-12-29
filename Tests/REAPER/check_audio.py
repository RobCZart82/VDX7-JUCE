"""Measure interleaved 24-bit PCM renders with bounded memory."""
import argparse
import math
import wave


def measure(path):
    with wave.open(path, 'rb') as audio:
        if audio.getsampwidth() != 3:
            raise ValueError('expected 24-bit PCM')
        rate, channels, frames = audio.getframerate(), audio.getnchannels(), audio.getnframes()
        if not frames:
            raise ValueError('empty render')
        tail_start = max(0, frames - max(1, rate // 2))
        peak = energy = tail = 0
        for start in range(0, frames, 8192):
            count = min(8192, frames - start)
            data = audio.readframes(count)
            if len(data) != count * channels * 3:
                raise ValueError('truncated render')
            boundary = (tail_start - start) * channels * 3
            for offset in range(0, len(data), 3):
                value = int.from_bytes(data[offset:offset + 3], 'little', signed=True)
                peak = max(peak, abs(value))
                energy += value * value
                if offset >= boundary:
                    tail += value * value
        scale = 2 ** 23
        print(path, 'rate', rate, 'channels', channels, 'seconds', frames / rate,
              'peak', peak / scale, 'rms', math.sqrt(energy / (frames * channels)) / scale,
              'last_0.5s_rms', math.sqrt(tail / ((frames - tail_start) * channels)) / scale)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('renders', nargs='+')
    for filename in parser.parse_args().renders:
        try:
            measure(filename)
        except (OSError, EOFError, wave.Error, ValueError) as error:
            parser.error(f'{filename}: {error}')
