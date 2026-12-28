#!/usr/bin/env python3
"""Shows where the time of the game went.

    profile.py <dusklight_vita (the ELF file of the build)> <profile.bin> [first second] [last second] [function]

With the name of a function (or a part of it) it shows only what runs below that function.

profile.bin is what a build with VITA_SAMPLER=ON leaves in ux0:data/dusklight_vita. The ELF file has to
be that of the same build. Needs arm-vita-eabi-nm and arm-vita-eabi-c++filt in the PATH.
"""
import bisect
import collections
import struct
import subprocess
import sys

SAMPLE = struct.Struct("<16I")
THREADS = ["game", "drawing", "2", "3"]
LINK_BASE = 0x81000000


def read_symbols(elf):
    text = subprocess.run(["arm-vita-eabi-nm", "-n", "--defined-only", elf], capture_output=True, text=True, check=True).stdout
    text = subprocess.run(["arm-vita-eabi-c++filt"], input=text, capture_output=True, text=True, check=True).stdout
    addresses, names = [], []
    for line in text.splitlines():
        address, kind, name = line.split(" ", 2)
        if kind in "tTwW" and not name.startswith("$"):
            addresses.append(int(address, 16) & ~1)
            names.append(name)
    return addresses, names


def main():
    addresses, names = read_symbols(sys.argv[1])
    with open(sys.argv[2], "rb") as file:
        data = file.read()
    first = float(sys.argv[3]) if len(sys.argv) > 3 else 0
    last = float(sys.argv[4]) if len(sys.argv) > 4 else 1e9
    below = sys.argv[5] if len(sys.argv) > 5 else None
    start, end = SAMPLE.unpack_from(data)[:2]

    def name(address):
        if not start <= address < end:
            return "(system)"
        return names[max(bisect.bisect_right(addresses, (address & ~1) - start + LINK_BASE) - 1, 0)]

    own = collections.defaultdict(collections.Counter)
    whole = collections.defaultdict(collections.Counter)
    pairs = collections.defaultdict(collections.Counter)
    counts = collections.Counter()
    for offset in range(SAMPLE.size, len(data) - SAMPLE.size + 1, SAMPLE.size):
        place, pc, *callers = SAMPLE.unpack_from(data, offset)
        if not first <= (place >> 2) / 1000 <= last:
            continue
        thread = place & 3
        counts[thread] += 1
        chain = [name(pc)] + [name(c - 4) for c in callers if c]
        if below:
            depth = next((i for i, function in enumerate(chain) if below in function), None)
            if depth is None:
                continue
            chain = chain[: depth + 1]
        own[thread][chain[0]] += 1
        for function in set(chain):
            whole[thread][function] += 1
        pairs[thread][" < ".join(c[:60] for c in chain[:3])] += 1
    for thread, count in sorted(counts.items()):
        print(f"\n== thread {THREADS[thread]}: {count} samples")
        for title, table, most in ("on its own", own, 45), ("with what it calls (as far as the samples reach)", whole, 45), ("callers", pairs, 30):
            print(f"-- {title}")
            for function, n in table[thread].most_common(most):
                print(f"{100 * n / count:6.2f} %  {function[:190]}")


main()
