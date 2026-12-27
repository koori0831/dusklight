#!/usr/bin/env python3
"""Puts your own GameCube disc image, and mods if you like, into the package for the console.

    make_package.py dusklight_vita.vpk game.iso my_dusklight.vpk --mod korean.dusk

The new package holds the game: keep it to yourself.
"""
import argparse
import struct
import sys
import zipfile
from pathlib import Path

DISC_MAGIC = 0xC2339F3D
SYSTEM_SIZE = 0x440  # the header of the disc, with the places of the program and the list of files
GAMES = {b"GZ2E01": "America", b"GZ2P01": "Europe", b"GZ2J01": "Japan"}
FILE_ALIGNMENT = 32
PIECE = 4 * 1024 * 1024
# What the console may have put into its data folder, and is of use in a package.
COMPILED_SHADERS, SHADER_LIST = "gxp", "shaders.list"


class Disc:
    """A disc image, and the same without the empty space between its files."""

    def __init__(self, path):
        self.file = open(path, "rb")
        header = bytearray(self.read(0, SYSTEM_SIZE))
        if len(header) < SYSTEM_SIZE or struct.unpack_from(">I", header, 0x1C)[0] != DISC_MAGIC:
            sys.exit(f"{path} is not a plain GameCube disc image (.iso). Compressed ones, like .rvz, have to be "
                     "converted first, for example with Dolphin.")
        self.game = bytes(header[:6])
        if self.game not in GAMES:
            sys.exit(f"{path} is not The Legend of Zelda: Twilight Princess for the GameCube")
        program, table, table_size = struct.unpack_from(">3I", header, 0x420)
        entries = bytearray(self.read(table, table_size))

        # Pieces of the new image, in their order: (where they were, how long they are) or bytes.
        self.pieces = [header]
        self.size = SYSTEM_SIZE
        program_size = self.program_size(program)
        new_program = self.append((program, program_size))
        new_table = self.append(entries)
        struct.pack_into(">3I", header, 0x420, new_program, new_table, table_size)

        files = []
        for i in range(1, struct.unpack_from(">I", entries, 8)[0]):
            kind, start, length = struct.unpack_from(">3I", entries, i * 12)
            if kind >> 24 == 0:
                files.append((start, length, i))
        for start, length, i in sorted(files):
            struct.pack_into(">I", entries, i * 12 + 4, self.append((start, length)))

    def read(self, start, length):
        self.file.seek(start)
        return self.file.read(length)

    def program_size(self, start):
        fields = struct.unpack(">54I", self.read(start, 0xD8))
        return max(fields[i] + fields[36 + i] for i in range(18))

    def append(self, piece):
        padding = -self.size % FILE_ALIGNMENT
        self.pieces.append(bytes(padding))
        start = self.size + padding
        self.pieces.append(piece)
        self.size = start + (piece[1] if isinstance(piece, tuple) else len(piece))
        return start

    def write(self, out):
        done = shown = 0
        for piece in self.pieces:
            if not isinstance(piece, tuple):
                out.write(piece)
                done += len(piece)
                continue
            start, left = piece
            while left > 0:
                data = self.read(start, min(left, PIECE))
                if not data:
                    sys.exit("The disc image ends too early. Is the copy complete?")
                out.write(data)
                start += len(data)
                left -= len(data)
                done += len(data)
            if done * 100 // self.size > shown:
                shown = done * 100 // self.size
                print(f"\rDisc image: {shown} %", end="", flush=True)
        print()


def check_mod(path):
    try:
        with zipfile.ZipFile(path) as mod:
            names = mod.namelist()
    except (OSError, zipfile.BadZipFile) as error:
        sys.exit(f"{path} is not a mod: {error}")
    replaced = sum(name.startswith("overlay/") and not name.endswith("/") for name in names)
    print(f"{path.name}: {replaced} files in place of those of the disc")
    if replaced == 0:
        print("  Nothing in it works on the console: only files in its folder overlay do")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("package", type=Path, help="the package without the game, dusklight_vita.vpk")
    parser.add_argument("disc", type=Path, help="your disc image (.iso)")
    parser.add_argument("output", type=Path, help="the package to write")
    parser.add_argument("--mod", type=Path, action="append", default=[], metavar="FILE.dusk",
                        help="a mod to put in. Later ones win over earlier ones")
    parser.add_argument("--console-data", type=Path, metavar="FOLDER",
                        help="a copy of ux0:data/dusklight_vita: puts in the shaders that the console compiled")
    options = parser.parse_args()
    if options.output.exists() and options.output.samefile(options.package):
        sys.exit("The new package needs a name of its own")

    disc = Disc(options.disc)
    print(f"Twilight Princess, {GAMES[disc.game]}: {disc.size / 2**20:.0f} MiB without the empty space")
    for mod in options.mod:
        check_mod(mod)

    # The compiled files and the disc hardly get smaller, and the console has to unpack all of it.
    with zipfile.ZipFile(options.package) as source, zipfile.ZipFile(options.output, "w", zipfile.ZIP_STORED) as out:
        written = set()
        for entry in source.infolist():
            out.writestr(entry.filename, source.read(entry), zipfile.ZIP_DEFLATED)
            written.add(entry.filename)
        for number, mod in enumerate(options.mod):
            # The game goes through them by name.
            out.write(mod, f"mods/{number:02}_{mod.stem}.dusk")
        if options.console_data:
            shaders = sorted((options.console_data / COMPILED_SHADERS).glob("*.gxp"))
            for shader in shaders:
                if f"{COMPILED_SHADERS}/{shader.name}" not in written:
                    out.write(shader, f"{COMPILED_SHADERS}/{shader.name}")
            print(f"{len(shaders)} compiled shaders")
            if (options.console_data / SHADER_LIST).exists() and SHADER_LIST not in written:
                out.write(options.console_data / SHADER_LIST, SHADER_LIST)
        image = zipfile.ZipInfo("game.iso", (2006, 12, 2, 0, 0, 0))
        image.file_size = disc.size
        with out.open(image, "w") as target:
            disc.write(target)
    print(f"{options.output}: {options.output.stat().st_size / 2**20:.0f} MiB. It holds the game, so keep it to yourself.")


if __name__ == "__main__":
    main()
