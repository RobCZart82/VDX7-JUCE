from pathlib import Path
import struct

def vlq(n):
    out = [n & 127]
    while n >> 7:
        n >>= 7
        out.insert(0, (n & 127) | 128)
    return bytes(out)

events = [(0, b'\xff\x51\x03\x07\xa1\x20')]
# Low, middle and high notes, then a chord and a sustain-release sequence.
for tick, note in [(0, 36), (960, 60), (1920, 84)]:
    events += [(tick, bytes([0x90, note, 90])), (tick + 720, bytes([0x80, note, 0]))]
for note in [60, 64, 67]:
    events += [(2880, bytes([0x90, note, 80])), (3600, bytes([0x80, note, 0]))]
events += [(3840, bytes([0xB0, 64, 127])), (3840, bytes([0x90, 60, 90])),
           (4320, bytes([0x80, 60, 0])), (4800, bytes([0xB0, 64, 0])),
           (5760, b'\xff\x2f\x00')]
track = bytearray()
previous = 0
for tick, event in sorted(events, key=lambda x: x[0]):
    track.extend(vlq(tick - previous) + event)
    previous = tick
Path(__file__).with_name('notes-chord-sustain.mid').write_bytes(
    b'MThd' + struct.pack('>IHHH', 6, 0, 1, 480)
    + b'MTrk' + struct.pack('>I', len(track)) + track)
