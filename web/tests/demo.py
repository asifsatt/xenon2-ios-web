#!/usr/bin/env python3
"""Make a stand-in install and music for testing the page without the game:

  python web/tests/demo.py <folder>

<folder>/data/ (X2 from demo.s, and the overlays as stubs), a two-track
disc (demo.cue, demo.bin), and expected.bin: X2 as tools/extract.py
relocates it, to compare web/js/files.js's with. Needs an m68k binutils.
"""
import math
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1] / "tools"))
import extract  # noqa: E402

PREFIX = "m68k-linux-gnu-"


def main() -> int:
    out = Path(sys.argv[1])
    (out / "data").mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        o, elf, raw = (str(Path(tmp) / n) for n in ("d.o", "d.elf", "d.bin"))
        subprocess.run([PREFIX + "as", "-m68000", "-o", o, str(HERE / "demo.s")], check=True)
        subprocess.run([PREFIX + "ld", "-Ttext=0x400", "-e", "0x400", "-o", elf, o], check=True)
        subprocess.run([PREFIX + "objcopy", "-O", "binary", elf, raw], check=True)
        code = bytearray(Path(raw).read_bytes())
        names = subprocess.run([PREFIX + "nm", elf], check=True, capture_output=True, text=True).stdout
    code += bytes(-len(code) % 4)
    symbols = {line.split()[2]: int(line.split()[0], 16) for line in names.splitlines()}
    # Hunk 0 the code, hunk 1 data the code points at, hunk 2 bss: the pointer
    # is an offset into hunk 1, relocated.
    pointer = symbols["table"] - 0x400
    struct.pack_into(">I", code, pointer, 4)
    data = b"SKIPRELO"
    longs = lambda *v: struct.pack(f">{len(v)}I", *v)
    exe = longs(0x3F3, 0, 3, 0, 2, len(code) // 4, len(data) // 4, 16)
    exe += longs(0x3E9, len(code) // 4) + code + longs(0x3EC, 1, 1, pointer, 0, 0x3F2)
    exe += longs(0x3EA, len(data) // 4) + data + longs(0x3F2) + longs(0x3EB, 16, 0x3F2)
    (out / "data/X2").write_bytes(exe)
    for name in ("Intro", "Piccode", "Level1", "Level2", "Level3", "Level4", "Level5"):
        (out / "data" / name).write_bytes(b"OVLY" + bytes(60))
    (out / "expected.bin").write_bytes(extract.load_hunks(exe)[0])

    # A disc: 100 sectors of data, a 2-second pregap, 4 s of a 441 Hz tone.
    tone = b"".join(struct.pack("<hh", int(12000 * math.sin(i * math.tau / 100)), 0) for i in range(100)) * 1764
    (out / "demo.bin").write_bytes(b"\x55" * 2352 * 100 + bytes(2352 * 150) + tone)
    (out / "demo.cue").write_text('FILE "demo.bin" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n'
                                  "  TRACK 02 AUDIO\n    INDEX 00 00:01:25\n    INDEX 01 00:03:25\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
