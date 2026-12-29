from pathlib import Path
import struct

def vlq(n):
    out = [n & 127]
    while n > 127:
        n >>= 7
        out.insert(0, (n & 127) | 128)
    return bytes(out)

# Project tempo 136 BPM. Keep item alive well beyond ordinary Note Off,
# so REAPER's item-end CC123 cannot mask the natural-release observation.
events = [(0, [0xb0,64,127]), (120,[0x90,0,100]),
          (960,[0x90,60,100]), (1920,[0x80,60,0]),
          (2880,[0x90,0,0]), (8640,[0xb0,64,0]),
          (9600,[0x90,72,100]), (11520,[0x80,72,0]),
          (15360,[0xb0,0,0]), (15360,[0xff,0x2f,0])]
track = bytearray(); last = 0
for tick,data in events:
    track += vlq(tick-last)+bytes(data)
    last = tick
Path(__file__).with_name('mono-host-boundary.mid').write_bytes(
    b'MThd'+struct.pack('>IHHH',6,0,1,480)+b'MTrk'+struct.pack('>I',len(track))+track)
