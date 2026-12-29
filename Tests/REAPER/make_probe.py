from pathlib import Path
import struct

def vlq(n):
    out = [n & 127]
    while n > 127:
        n >>= 7
        out.insert(0, (n & 127) | 128)
    return bytes(out)

events = []
def event(t, *data):
    events.append((t, bytes(data)))

# PPQ 480: repeated Note 0 on/off, then audible Note72; two legato orders.
for i in range(16):
    event(480 + i * 240, 0x90, 0, 100)
    event(600 + i * 240, 0x80, 0, 0)
event(4800, 0x90, 72, 100)
event(5760, 0x80, 72, 0)
event(7200, 0x90, 0, 100)
event(7440, 0x90, 60, 100)
event(7920, 0x80, 60, 0)
event(8400, 0x80, 0, 0)
event(9600, 0x90, 60, 100)
event(9840, 0x90, 0, 100)
event(10320, 0x80, 0, 0)
event(10800, 0x80, 60, 0)
event(12000, 0x90, 72, 100)
event(12960, 0x80, 72, 0)
event(15360, 0xff, 0x2f, 0)
track = bytearray()
last = 0
for t, data in sorted(events, key=lambda x: x[0]):
    track += vlq(t-last) + data
    last = t
Path(__file__).with_name('mono-note0-probe.mid').write_bytes(
    b'MThd' + struct.pack('>IHHH', 6, 0, 1, 480)
    + b'MTrk' + struct.pack('>I', len(track)) + track)
