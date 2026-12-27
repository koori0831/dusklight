#!/usr/bin/env python3
"""Makes the files for VITA_TRAINING_DATA of what a build with VITA_TRAINING wrote on the console:

    unpack_training.py <its build folder> <new folder> <training.gcfn>...

Several files of the same build are added up. Needs VITASDK. The build folder has to be at the path where
the build was made.
"""
import os
import struct
import subprocess
import sys
from pathlib import Path

MAGIC, HEADER = b"adcg", 16
SUMMARY, ARCS = 0xA1000000, 0x01A10000


def records(data):
    """The tag, the length and the place of the content of all records."""
    position = HEADER
    while position + 8 <= len(data):
        tag, length = struct.unpack_from("<Ii", data, position)
        if tag == 0:
            break
        position += 8
        yield tag, length, position
        position += max(length, 0)  # a negative one stands for zeros that are left out


def highest_count(data):
    highest = 0
    for tag, length, position in records(data):
        if tag == ARCS and length > 0:
            highest = max(highest, *struct.unpack_from(f"<{length // 8}q", data, position))
    return highest


def main():
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    build, target = Path(sys.argv[1]).resolve(), Path(sys.argv[2])
    if target.exists():
        sys.exit(f"{target} exists already")
    for old in build.rglob("*.gcda"):
        old.unlink()
    tool = Path(os.environ["VITASDK"]) / "bin/arm-vita-eabi-gcov-tool"
    for stream in sys.argv[3:]:
        subprocess.run([tool, "merge-stream", stream], check=True)

    # The console leaves out the summary: the highest count of the whole program, which decides what the
    # compiler takes for hot code.
    files = {path: bytearray(path.read_bytes()) for path in build.rglob("*.gcda")}
    highest = max(map(highest_count, files.values()))
    for path, data in files.items():
        if data[:4] != MAGIC:
            sys.exit(f"{path} has an unknown format")
        for tag, length, position in records(data):
            if tag == SUMMARY and length == 8:
                struct.pack_into("<II", data, position, len(sys.argv) - 3, min(highest, 0xFFFFFFFF))
        new = target / path.relative_to(build)
        new.parent.mkdir(parents=True, exist_ok=True)
        new.write_bytes(data)
        path.unlink()
    print(f"{len(files)} files in {target}, with counts up to {highest}")


if __name__ == "__main__":
    main()
