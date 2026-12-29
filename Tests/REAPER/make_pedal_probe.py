from pathlib import Path
import struct

def vlq(n):
    out = [n & 127]
    while n > 127:
        n >>= 7
        out.insert(0, (n & 127) | 128)
    return bytes(out)

# 136 BPM: one long pedal-held Note 0 overlaps Note 60; release then Note 72.
events = [(0, bytes([0xB0,64,127])), (120,bytes([0x90,0,100])),
          (480,bytes([0x90,60,100])), (960,bytes([0x80,60,0])),
          (1440,bytes([0x90,0,0])), (4320,bytes([0xB0,64,0])),
          (4800,bytes([0x90,72,100])), (5760,bytes([0x80,72,0])),
          (7680,bytes([0xff,0x2f,0]))]
track=bytearray(); last=0
for tick,data in events:
    track += vlq(tick-last)+data
    last=tick
Path(__file__).with_name('mono-pedal-probe.mid').write_bytes(
    b'MThd'+struct.pack('>IHHH',6,0,1,480)+b'MTrk'+struct.pack('>I',len(track))+track)
