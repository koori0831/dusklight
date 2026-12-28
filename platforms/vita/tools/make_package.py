#!/usr/bin/env python3
"""Puts your own GameCube disc image, and mods if you like, into the package for the console.

    make_package.py dusklight_vita.vpk game.iso my_dusklight.vpk --mod korean.dusk

Without arguments it opens a window that asks for these files. The new package holds the game: keep it to yourself.

It compiles the shaders of the game, so that the console does not have to while you play. That takes libshacccg.suprx,
the shader compiler of your own console: copy it from ur0:data to the folder of this file, or name it with
--shader-compiler. It runs in an emulator, which Python gets with: pip install unicorn==2.1.1
"""
import argparse
import importlib.util
import locale
import struct
import subprocess
import sys
import threading
import zipfile
from pathlib import Path

import shader_baker
from console_compiler import EMULATOR, CompilerProblem

DISC_MAGIC = 0xC2339F3D
SYSTEM_SIZE = 0x440  # the header of the disc, with the places of the program and the list of files
GAMES = {b"GZ2E01": "America", b"GZ2P01": "Europe", b"GZ2J01": "Japan"}
FILE_ALIGNMENT = 32
PIECE = 4 * 1024 * 1024
# What the console may have put into its data folder, and is of use in a package.
COMPILED_SHADERS, SHADER_LIST = "gxp", "shaders.list"
SHADER_FILE = "shaders.gxp"  # all of them in the package, see game/gx/shader_cache.cpp
SHADER_TEXTS = "shaders.cg"  # in the package without the game only: the console does not need them
BAKED_SHADERS = "compiled_shaders"  # the folder next to the new package that keeps them for the next time
SHADER_COMPILER = Path(__file__).with_name("libshacccg.suprx")  # unless the user names another place


class Problem(Exception):
    """Something about the files that the user can put right."""


class Disc:
    """A disc image, and the same without the empty space between its files."""

    def __init__(self, path):
        self.file = open(path, "rb")
        header = bytearray(self.read(0, SYSTEM_SIZE))
        if len(header) < SYSTEM_SIZE or struct.unpack_from(">I", header, 0x1C)[0] != DISC_MAGIC:
            raise Problem(f"{path} is not a plain GameCube disc image (.iso). Compressed ones, like .rvz, have to be "
                     "converted first, for example with Dolphin.")
        self.game = bytes(header[:6])
        if self.game not in GAMES:
            raise Problem(f"{path} is not The Legend of Zelda: Twilight Princess for the GameCube")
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

    def write(self, out, progress):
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
                    raise Problem("The disc image ends too early. Is the copy complete?")
                out.write(data)
                start += len(data)
                left -= len(data)
                done += len(data)
            if done * 100 // self.size > shown:
                shown = done * 100 // self.size
                progress(shown)


def check_mod(path):
    try:
        with zipfile.ZipFile(path) as mod:
            names = mod.namelist()
    except (OSError, zipfile.BadZipFile) as error:
        raise Problem(f"{path} is not a mod: {error}")
    replaced = sum(name.startswith("overlay/") and not name.endswith("/") for name in names)
    print(f"{path.name}: {replaced} files in place of those of the disc")
    if replaced == 0:
        print("  Nothing in it works on the console: only files in its folder overlay do")


def find_shaders(package, compiler, console_data, baked_folder, progress):
    """The compiled shaders to put in, as one file."""
    with zipfile.ZipFile(package) as source:
        if SHADER_TEXTS not in source.namelist():
            raise Problem(f"{package} does not name its shaders: it is an old one, was built without "
                          "VITA_SHADER_LIST, or has a game in it already")
        texts = shader_baker.read_texts(source.read(SHADER_TEXTS))
    try:
        shaders, problems = shader_baker.bake(texts, compiler, baked_folder, progress)
    except CompilerProblem as problem:
        raise Problem(str(problem)) from None
    print(f"\n{len(shaders)} shaders")
    for name, problem in problems.items():
        print(f"  Left to the console: {name}, {problem}")
    if console_data:
        # Those that only the console has met so far. One that it could not finish may be empty.
        more = {path.stem: path for path in sorted((console_data / COMPILED_SHADERS).glob("*.gxp"))
                if path.stem not in shaders and path.stat().st_size > 0}
        print(f"{len(more)} more that the console compiled")
        shaders.update(more)
    return pack_shaders(shaders)


def pack_shaders(shaders):
    """One file for the shaders of all these files: the console needs long to open one."""
    names = sorted(shaders)
    start = 8 + 16 * len(names)
    entries, programs = [], bytearray()
    for name in names:
        program = Path(shaders[name]).read_bytes()
        entries.append(struct.pack("<QII", int(name.split(".")[0], 16), start + len(programs), len(program)))
        programs += program + bytes(-len(program) % 16)
    return b"DKSP" + struct.pack("<I", len(names)) + b"".join(entries) + programs


def make_package(package, disc_path, output, mods, console_data, compiler, progress):
    """progress: gets what is being done, and the percentage of it that is."""
    if output.exists() and output.samefile(package):
        raise Problem("The new package needs a name of its own")
    if not compiler.is_file():
        raise Problem(f"{compiler} is not there. The shaders need the shader compiler of your own console: copy "
                      f"{SHADER_COMPILER.name} from ur0:data, for example with VitaShell, and choose it here.")
    disc = Disc(disc_path)
    print(f"Twilight Princess, {GAMES[disc.game]}: {disc.size / 2**20:.0f} MiB without the empty space")
    for mod in mods:
        check_mod(mod)
    shaders = find_shaders(package, compiler, console_data, output.with_name(BAKED_SHADERS),
                           lambda percentage: progress("shaders", percentage))

    # The compiled files and the disc hardly get smaller, and the console has to unpack all of it.
    unfinished = output.with_name(output.name + ".part")
    with zipfile.ZipFile(package) as source, zipfile.ZipFile(unfinished, "w", zipfile.ZIP_STORED) as out:
        written = set()
        for entry in source.infolist():
            if entry.filename == SHADER_TEXTS:
                continue
            out.writestr(entry.filename, source.read(entry), zipfile.ZIP_DEFLATED)
            written.add(entry.filename)
        for number, mod in enumerate(mods):
            # The game goes through them by name.
            out.write(mod, f"mods/{number:02}_{mod.stem}.dusk")
        out.writestr(SHADER_FILE, shaders)
        if console_data and (console_data / SHADER_LIST).exists() and SHADER_LIST not in written:
            out.write(console_data / SHADER_LIST, SHADER_LIST)
        image = zipfile.ZipInfo("game.iso", (2006, 12, 2, 0, 0, 0))
        image.file_size = disc.size
        with out.open(image, "w") as target:
            disc.write(target, lambda percentage: progress("image", percentage))
    unfinished.replace(output)


ENGLISH = {
    "title": "Dusklight for PS Vita: make a package",
    "package": "Package without the game (dusklight_vita.vpk)",
    "disc": "Your GameCube disc image (.iso)",
    "mods": "Mods, if you like (.dusk)",
    "console": "Copy of ux0:data/dusklight_vita, if you have one",
    "compiler": "The shader compiler of your console (libshacccg.suprx from ur0:data)",
    "emulator": "Python needs the package {} to run the shader compiler. Install it now?",
    "install": "Installing the emulator...",
    "shaders": "Shaders: {} %",
    "image": "Disc image: {} %",
    "browse": "Browse...",
    "add": "Add...",
    "clear": "Clear",
    "make": "Make the package...",
    "missing": "Choose the package, the disc image and the shader compiler first.",
    "done": "Done: {}\n\nInstall it with VitaShell. It holds the game, so keep it to yourself.",
}
KOREAN = {
    "title": "PS Vita용 Dusklight 패키지 만들기",
    "package": "게임이 들어 있지 않은 패키지 (dusklight_vita.vpk)",
    "disc": "직접 가지고 있는 게임큐브 디스크 이미지 (.iso)",
    "mods": "함께 넣을 모드, 없어도 됨 (.dusk)",
    "console": "비타의 ux0:data/dusklight_vita 복사본, 없어도 됨",
    "compiler": "비타에서 복사한 셰이더 컴파일러 (ur0:data의 libshacccg.suprx)",
    "emulator": "셰이더 컴파일러를 돌리려면 파이썬 패키지 {}이 필요합니다. 지금 설치할까요?",
    "install": "에뮬레이터 설치 중...",
    "shaders": "셰이더: {} %",
    "image": "디스크 이미지: {} %",
    "browse": "찾아보기...",
    "add": "추가...",
    "clear": "비우기",
    "make": "패키지 만들기...",
    "missing": "패키지, 디스크 이미지, 셰이더 컴파일러를 먼저 골라 주세요.",
    "done": "완성: {}\n\nVitaShell로 설치하면 됩니다. 게임이 들어 있으니 다른 사람에게 주지 마세요.",
}


def ask_in_window():
    import tkinter as tk
    from tkinter import filedialog, messagebox, ttk

    window = tk.Tk()  # also sets the language of the system for locale
    text = KOREAN if (locale.getlocale()[0] or "").lower().startswith("ko") else ENGLISH
    window.title(text["title"])
    window.columnconfigure(0, weight=1)
    package, disc, console_data, compiler = tk.StringVar(), tk.StringVar(), tk.StringVar(), tk.StringVar()
    for variable, beside in (package, Path(__file__).with_name("dusklight_vita.vpk")), (compiler, SHADER_COMPILER):
        if beside.exists():
            variable.set(str(beside))
    buttons = []

    def add_row(row, name, content, *actions):
        ttk.Label(window, text=text[name]).grid(row=row * 2, column=0, columnspan=3, sticky="w", padx=12, pady=(10, 2))
        content.grid(row=row * 2 + 1, column=0, sticky="ew", padx=(12, 4))
        for column, (label, action) in enumerate(actions, 1):
            button = ttk.Button(window, text=text[label], command=action)
            button.grid(row=row * 2 + 1, column=column, sticky="n", padx=(0, 12 if column == len(actions) else 4))
            buttons.append(button)

    def browse(variable, kind, pattern):
        name = filedialog.askopenfilename(filetypes=[(kind, pattern)])
        if name:
            variable.set(name)

    mods = tk.Listbox(window, height=4, width=70)
    add_row(0, "package", ttk.Entry(window, textvariable=package),
            ("browse", lambda: browse(package, "VPK", "*.vpk")))
    add_row(1, "disc", ttk.Entry(window, textvariable=disc), ("browse", lambda: browse(disc, "ISO", "*.iso *.gcm")))
    add_row(2, "compiler", ttk.Entry(window, textvariable=compiler),
            ("browse", lambda: browse(compiler, "SUPRX", "*.suprx")))
    add_row(3, "mods", mods,
            ("add", lambda: mods.insert("end", *filedialog.askopenfilenames(filetypes=[("Dusklight", "*.dusk")]))),
            ("clear", lambda: mods.delete(0, "end")))
    add_row(4, "console", ttk.Entry(window, textvariable=console_data),
            ("browse", lambda: console_data.set(filedialog.askdirectory() or console_data.get())))
    bar = ttk.Progressbar(window)
    bar.grid(row=10, column=0, sticky="ew", padx=(12, 4), pady=(14, 0))
    step = ttk.Label(window)
    step.grid(row=11, column=0, sticky="w", padx=12, pady=(2, 10))

    # The window belongs to this thread: the other one only leaves its state here.
    state = {"step": None, "percentage": 0, "error": None}

    def work(output, install, *inputs):
        try:
            if install:
                state["step"] = "install"
                subprocess.run([sys.executable, "-m", "pip", "install", EMULATOR], check=True)
            make_package(inputs[0], inputs[1], output, *inputs[2:],
                         progress=lambda step, percentage: state.update(step=step, percentage=percentage))
        except Exception as error:  # nobody else would see it
            state["error"] = str(error) or repr(error)

    def watch(thread, output):
        bar["value"] = state["percentage"]
        if state["step"]:
            step["text"] = text[state["step"]].format(state["percentage"])
        if thread.is_alive():
            window.after(100, watch, thread, output)
            return
        for button in buttons:
            button["state"] = "normal"
        if state["error"]:
            messagebox.showerror(text["title"], state["error"])
        else:
            messagebox.showinfo(text["title"], text["done"].format(output))

    def make():
        if not package.get() or not disc.get() or not compiler.get():
            messagebox.showerror(text["title"], text["missing"])
            return
        install = importlib.util.find_spec("unicorn") is None
        if install and not messagebox.askyesno(text["title"], text["emulator"].format(EMULATOR)):
            return
        output = filedialog.asksaveasfilename(defaultextension=".vpk", initialfile="my_dusklight.vpk",
                                              filetypes=[("VPK", "*.vpk")])
        if not output:
            return
        state.update(step=None, percentage=0, error=None)
        for button in buttons:
            button["state"] = "disabled"
        thread = threading.Thread(target=work, daemon=True, args=(
            Path(output), install, Path(package.get()), Path(disc.get()), [Path(mod) for mod in mods.get(0, "end")],
            Path(console_data.get()) if console_data.get() else None, Path(compiler.get())))
        thread.start()
        watch(thread, output)

    make_button = ttk.Button(window, text=text["make"], command=make)
    make_button.grid(row=10, column=1, columnspan=2, padx=(0, 12), pady=(14, 0))
    buttons.append(make_button)
    window.mainloop()


def main():
    if len(sys.argv) == 1:
        ask_in_window()
        return
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("package", type=Path, help="the package without the game, dusklight_vita.vpk")
    parser.add_argument("disc", type=Path, help="your disc image (.iso)")
    parser.add_argument("output", type=Path, help="the package to write")
    parser.add_argument("--mod", type=Path, action="append", default=[], metavar="FILE.dusk",
                        help="a mod to put in. Later ones win over earlier ones")
    parser.add_argument("--shader-compiler", type=Path, default=SHADER_COMPILER, metavar="FILE",
                        help="libshacccg.suprx from ur0:data of your console, if it is not next to this file")
    parser.add_argument("--console-data", type=Path, metavar="FOLDER",
                        help="a copy of ux0:data/dusklight_vita: puts in what other shaders the console compiled")
    options = parser.parse_args()

    def show(step, percentage):
        print("\r" + ENGLISH[step].format(percentage), end="", flush=True)

    try:
        make_package(options.package, options.disc, options.output, options.mod, options.console_data,
                     options.shader_compiler, show)
    except Problem as problem:
        sys.exit(f"\n{problem}")
    print(f"\n{options.output}: {options.output.stat().st_size / 2**20:.0f} MiB. It holds the game, so keep it to yourself.")


if __name__ == "__main__":
    main()
