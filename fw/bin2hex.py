#!/usr/bin/env python3
"""bin -> $readmemh word file (little-endian 32-bit words), padded."""
import sys
data = open(sys.argv[1], "rb").read()
words = int(sys.argv[3]) // 4
if len(data) > words * 4:
    sys.exit(f"firmware too large: {len(data)} > {words*4} bytes")
data += b"\0" * (words * 4 - len(data))
with open(sys.argv[2], "w") as f:
    for i in range(words):
        f.write("%08x\n" % int.from_bytes(data[4*i:4*i+4], "little"))
