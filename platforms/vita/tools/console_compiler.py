"""The shader compiler of the console, on a PC.

libshacccg.suprx is a program for the ARM processor of the Vita that needs little of the system around it. Unicorn,
an emulator for processors, runs it from a copy of your own console, and the result is the same, byte for byte, as when
the console compiles. No part of the module is here.

The idea, and what the module expects of its surroundings, come from tools/oracle of open-shacccg (MIT license).
"""
import re
import struct

# Versions 2.1.2 to 2.1.4 work as well, but take about five times as long: writing to memory is slow in them.
EMULATOR = "unicorn==2.1.1"

PAGE = 0x1000
HEAP, HEAP_SIZE = 0x90000000, 0x08000000  # 43 MiB are the most that one of our shaders needed
STACK, STACK_SIZE = 0x9F000000, 0x00200000
THREAD, THREAD_SIZE = 0x8E000000, 0x00010000  # thread-local storage
STUBS = 0x8F000000
RETURN = STUBS + 0xF00  # where a call into the module comes back to
HEAP_END = STUBS + 0xF80  # the guest's own note of how much of the heap is in use

# struct SceShaccCgCompileOptions, with the values of game/gx/shader_cache.cpp
OPTIONS_SIZE = 0x68
OPTIONS = {0x30: 1,  # useFx
           0x38: 3,  # optimizationLevel
           0x3C: 1,  # useFastmath
           0x40: 0,  # useFastprecision
           0x44: 1,  # useFastint
           0x54: 1}  # warningLevel

# What we call in the module
INITIALIZE_OPTIONS, COMPILE, SET_ALLOCATOR = 0x3B58AFA0, 0x66814F35, 0x6F01D573
GET_VERSION, INITIALIZE_CALLBACKS = 0x7F430CCD, 0xA8C2C1C8

# What the module calls: ARM code where that is short, because leaving the emulator for a function here takes long.
RETURN_ZERO = (0xE3A00000, 0xE3A01000, 0xE12FFF1E)  # mov r0, #0; mov r1, #0; bx lr
MEMSET = (0xE1A03000, 0xE20110FF, 0xE1811401, 0xE1811801, 0xE2522010, 0x24831004, 0x24831004, 0x24831004, 0x24831004,
          0x8AFFFFF9, 0x012FFF1E, 0xE2822010, 0xE2522001, 0x24C31001, 0x8AFFFFFC, 0xE12FFF1E)
MEMMOVE = (0xE0403001, 0xE1530002, 0x3A000011, 0xE1A03000, 0xE2522010, 0x2491C004, 0x2483C004, 0x2491C004, 0x2483C004,
           0x2491C004, 0x2483C004, 0x2491C004, 0x2483C004, 0x8AFFFFF5, 0x012FFF1E, 0xE2822010, 0xE2522001, 0x24D1C001,
           0x24C3C001, 0x8AFFFFFB, 0xE12FFF1E, 0xE2522001, 0x27D1C002, 0x27C0C002, 0x8AFFFFFB, 0xE12FFF1E)
STRCMP = (0xE4D02001, 0xE4D13001, 0xE3520001, 0x21520003, 0x0AFFFFFA, 0xE0420003, 0xE12FFF1E)
MEMCMP = (0xE2522001, 0x43A00000, 0x412FFF1E, 0xE4D03001, 0xE4D1C001, 0xE053300C, 0x0AFFFFF8, 0xE1A00003, 0xE12FFF1E)
THREAD_ADDRESS = (0xE59FC004, 0xE08C0100, 0xE12FFF1E, THREAD + 0x8000)
# The heap only grows: after each shader it starts anew.
MALLOC = (0xE59FC018, 0xE59C1000, 0xE280001F, 0xE3C0000F, 0xE0810000, 0xE58C0000, 0xE1A00001, 0xE12FFF1E, HEAP_END)
FREE = (0xE12FFF1E,)
CODE = {
    0x632980D7: MEMSET, 0x14E9DBD7: MEMMOVE, 0x736753C8: MEMMOVE, 0x9CC2BFDF: MEMCMP, 0xA2FB4D9D: STRCMP,
    0xB295EB61: THREAD_ADDRESS,
    # Nothing else runs, so locks are always free, and the time does not matter.
    0xDA6EC8EF: RETURN_ZERO, 0x244E76D2: RETURN_ZERO, 0x46E7BE7B: RETURN_ZERO, 0x120AFC8C: RETURN_ZERO,
    0xB110C123: RETURN_ZERO, 0x1282C436: RETURN_ZERO, 0x23F79274: RETURN_ZERO, 0x3A332F81: RETURN_ZERO,
    0xCD89F464: RETURN_ZERO, 0xF2B238E2: RETURN_ZERO,
    0xFA26BC62: RETURN_ZERO, 0x5EA3B6CE: RETURN_ZERO,  # printf
}
NAMES = {
    0x660D1F6D: "strncmp", 0xB54C0BE4: "strncasecmp", 0xAC595E68: "strnlen",
    0x614076B7: "strchr", 0xC458D60A: "strncpy", 0x70CBC2D5: "strlcat", 0xFA6BE467: "vsnprintf",
    0x2F2C6046: "abort", 0x37691BF8: "stack_check_failed",
}


NOT_COMPRESSED, NOT_ENCRYPTED = 1, 2
NOT_THE_MODULE = "This is not libshacccg.suprx, the shader compiler of the console"


class CompilerProblem(Exception):
    """The module cannot be used."""


class ShaderProblem(Exception):
    """The module does not compile a shader."""


def words(*values):
    return struct.pack(f"<{len(values)}I", *(value & 0xFFFFFFFF for value in values))


class Module:
    """The program inside of the .suprx file, with the places of its functions."""

    def __init__(self, file):
        if file[:4] != b"SCE\0":
            raise CompilerProblem(NOT_THE_MODULE)
        header_size, = struct.unpack_from("<Q", file, 0x10)
        elf, = struct.unpack_from("<Q", file, 0x40)
        segments, = struct.unpack_from("<Q", file, 0x58)
        count, = struct.unpack_from("<H", file, elf + 44)
        data = file[header_size:]
        plain = all(struct.unpack_from("<2Q", file, segments + 32 * i + 16) == (NOT_COMPRESSED, NOT_ENCRYPTED)
                    for i in range(count))
        if not plain or data[:4] != b"\x7fELF":
            raise CompilerProblem("This copy of libshacccg.suprx is encrypted or compressed. "
                                  "The one in ur0:data of the console is not.")
        entry, headers = struct.unpack_from("<2I", data, 24)
        header_size, count = struct.unpack_from("<2H", data, 42)
        self.segments = []  # (address, content, size in memory)
        for i in range(count):
            kind, start, address, _, size, memory_size = struct.unpack_from("<6I", data, headers + i * header_size)
            if kind == 1:
                self.segments.append((address, data[start:start + size], memory_size))
        base, content, _ = self.segments[entry >> 30]
        info = entry & 0x3FFFFFFF
        name, = struct.unpack_from("<27s", content, info + 4)
        if name.rstrip(b"\0") != b"SceShaccCg":
            raise CompilerProblem(NOT_THE_MODULE)
        exports, exports_end, imports, imports_end = struct.unpack_from("<4I", content, info + 36)
        start, = struct.unpack_from("<I", content, info + 68)
        self.start = base + start

        def table(address, length):
            return struct.unpack_from(f"<{length}I", content, address - base)

        self.functions, self.stubs = {}, {}  # by number: the place
        while exports < exports_end:
            size, (functions, library_name) = content[exports], struct.unpack_from("<H12xI", content, exports + 6)
            numbers, places = struct.unpack_from("<2I", content, exports + 24)
            if library_name:
                self.functions.update(zip(table(numbers, functions), table(places, functions)))
            exports += size
        while imports < imports_end:
            size, functions = content[imports], struct.unpack_from("<H", content, imports + 6)[0]
            numbers, places = struct.unpack_from("<2I", content, imports + (28 if size == 0x34 else 20))
            self.stubs.update(zip(table(numbers, functions), table(places, functions)))
            imports += size


class ConsoleCompiler:
    def __init__(self, path):
        try:
            import unicorn
            from unicorn import arm_const as arm
        except ImportError:
            raise CompilerProblem("Python needs an emulator to run the shader compiler: "
                                  f"pip install {EMULATOR}") from None
        self.arm, self.error = arm, unicorn.UcError
        with open(path, "rb") as file:
            content = file.read()
        try:
            module = Module(content)
        except (struct.error, IndexError):  # it ends too early, or is something else
            raise CompilerProblem(NOT_THE_MODULE) from None
        self.functions = module.functions
        if not {INITIALIZE_OPTIONS, COMPILE, SET_ALLOCATOR, GET_VERSION, INITIALIZE_CALLBACKS} <= self.functions.keys():
            raise CompilerProblem(NOT_THE_MODULE)
        cpu = self.cpu = unicorn.Uc(unicorn.UC_ARCH_ARM, unicorn.UC_MODE_ARM)
        cpu.ctl_set_cpu_model(arm.UC_CPU_ARM_CORTEX_A9)
        cpu.reg_write(arm.UC_ARM_REG_FPEXC, 1 << 30)  # turns the floating point unit on
        cpu.reg_write(arm.UC_ARM_REG_C13_C0_3, THREAD)

        # The program runs where it was linked to, so nothing in it has to be moved.
        for address, content, size in module.segments:
            start = address & -PAGE
            cpu.mem_map(start, (address + size - start + PAGE - 1) & -PAGE)
            cpu.mem_write(address, content)
        if all(address for address, _, _ in module.segments):
            # The one variable that it takes from the system is the check value for its stack. We leave out to tell it
            # where that is, so it looks at address 0.
            cpu.mem_map(0, PAGE)
        for start, size in (HEAP, HEAP_SIZE), (STACK, STACK_SIZE), (THREAD, THREAD_SIZE), (STUBS, PAGE):
            cpu.mem_map(start, size)

        self.handlers, self.free_stub = [], STUBS
        for number, place in module.stubs.items():
            if number in CODE:
                code = CODE[number]
                # A stub has room for four words. Longer code is elsewhere: ldr pc, [pc, #-4]
                self.write(place, words(*code) if len(code) <= 4 else words(0xE51FF004, self.place(code)))
            else:
                self.write(place, self.call_out(getattr(self, NAMES.get(number, ""), None) or self.unknown(number)))
        self.write(HEAP_END, words(HEAP))
        self.source = 0
        malloc, free = self.place(MALLOC), self.place(FREE)
        self.open_file = self.place(struct.unpack("<2I", self.call_out(lambda *_: self.source)))
        self.release_file = self.place(RETURN_ZERO)
        cpu.hook_add(unicorn.UC_HOOK_INTR, self.handle_call_out)
        self.problem = None

        try:
            self.call(module.start, 0, 0)
            self.call(self.functions[SET_ALLOCATOR], malloc, free)
            self.version = self.text(self.call(self.functions[GET_VERSION])).decode()
        except ShaderProblem as problem:
            raise CompilerProblem(f"libshacccg.suprx does not start here: {problem}") from None
        # Every shader starts from here.
        self.heap_start = self.word(HEAP_END)
        self.state = [(start, bytes(cpu.mem_read(start, size))) for start, size in
                      [(HEAP, self.heap_start - HEAP), (THREAD, THREAD_SIZE)] +
                      [(address, size) for address, _, size in module.segments[1:]] if size]

    # Memory of the console

    def write(self, address, data):
        self.cpu.mem_write(address, bytes(data))

    def read(self, address, size):
        return bytes(self.cpu.mem_read(address, size)) if size else b""

    def word(self, address):
        return struct.unpack("<I", self.cpu.mem_read(address, 4))[0]

    def text(self, address, limit=1 << 20):
        result = b""
        while len(result) < limit:
            piece = self.read(address, min(256, PAGE - address % PAGE))
            result += piece
            address += len(piece)
            if b"\0" in piece:
                return result[:result.index(b"\0")][:limit]
        return result[:limit]

    def place(self, code):
        address = self.free_stub
        self.write(address, words(*code))
        self.free_stub += 4 * len(code)
        return address

    def allocate(self, data):
        address = self.word(HEAP_END)
        self.write(HEAP_END, words((address + len(data) + 15) & -16))
        self.write(address, data)
        return address

    # Calls into the module, and out of it

    def call(self, function, *arguments):
        arm, cpu = self.arm, self.cpu
        for register, value in zip((arm.UC_ARM_REG_R0, arm.UC_ARM_REG_R1, arm.UC_ARM_REG_R2), arguments):
            cpu.reg_write(register, value)
        cpu.reg_write(arm.UC_ARM_REG_SP, STACK + STACK_SIZE - 64)
        cpu.reg_write(arm.UC_ARM_REG_LR, RETURN)
        self.problem = None
        try:
            cpu.emu_start(function, RETURN)  # an odd address means Thumb code, here as on the console
        except self.error as error:
            raise ShaderProblem(self.problem or f"{error} at {cpu.reg_read(arm.UC_ARM_REG_PC):#x}") from None
        if self.problem:
            raise ShaderProblem(self.problem)
        return cpu.reg_read(arm.UC_ARM_REG_R0)

    def call_out(self, handler):
        """Code that calls a function here: svc, and then bx lr."""
        self.handlers.append(handler)
        return words(0xEF000000 | len(self.handlers) - 1, 0xE12FFF1E)

    def handle_call_out(self, cpu, _number, _data):
        arm = self.arm
        instruction = self.word(cpu.reg_read(arm.UC_ARM_REG_PC) - 4)
        arguments = [cpu.reg_read(register) for register in
                     (arm.UC_ARM_REG_R0, arm.UC_ARM_REG_R1, arm.UC_ARM_REG_R2, arm.UC_ARM_REG_R3)]
        try:
            result = self.handlers[instruction & 0xFFFFFF](*arguments)
        except Exception as error:  # would get lost in the emulator
            self.problem = str(error)
            cpu.emu_stop()
            return
        cpu.reg_write(arm.UC_ARM_REG_R0, result & 0xFFFFFFFF)

    def unknown(self, number):
        def handler(*_):
            raise ShaderProblem("This version of libshacccg.suprx needs a function that is not known here: "
                                f"{number:#010x}")
        return handler

    def abort(self, *_):
        raise ShaderProblem("The compiler gave up")

    def stack_check_failed(self, *_):
        raise ShaderProblem("The compiler broke its stack")

    def strncmp(self, a, b, size, _):
        a, b = self.text(a, size), self.text(b, size)
        return (a > b) - (a < b)

    def strncasecmp(self, a, b, size, _):
        a, b = self.text(a, size).lower(), self.text(b, size).lower()
        return (a > b) - (a < b)

    def strnlen(self, text, size, *_):
        return len(self.text(text, size))

    def strchr(self, text, character, *_):
        at = (self.text(text) + b"\0").find(character & 0xFF)
        return text + at if at >= 0 else 0

    def strncpy(self, to, start, size, _):
        self.write(to, self.text(start, size).ljust(size, b"\0"))
        return to

    def strlcat(self, to, start, size, _):
        first, second = self.text(to), self.text(start)
        if size > len(first):
            self.write(to, (first + second)[:size - 1] + b"\0")
        return len(first) + len(second)

    def vsnprintf(self, to, size, form, arguments):
        at = arguments

        def next_value(form, length):
            nonlocal at
            at = (at + length - 1) & -length  # eight bytes are aligned to eight
            at += length
            return struct.unpack(form, self.read(at - length, length))[0]

        def convert(match):
            flags, width, precision, length, kind = match.groups()
            if kind == "%":
                return "%"
            width = str(next_value("<i", 4)) if width == "*" else width or ""
            precision = f".{next_value('<i', 4)}" if precision == ".*" else precision or ""
            if kind == "s":
                value = self.text(next_value("<I", 4)).decode("latin-1")
            elif kind == "c":
                value = chr(next_value("<I", 4) & 0xFF)
            elif kind in "eEfFgG":
                value = next_value("<d", 8)
            else:
                signed, bytes_ = kind in "di", 8 if length == "ll" else 4
                letter = "q" if bytes_ == 8 else "i"
                value = next_value("<" + (letter if signed else letter.upper()), bytes_)
                if kind == "p":
                    flags, kind = flags + "#", "x"
            return f"%{flags}{width}{precision}{'d' if kind == 'u' else kind}" % value

        text = re.sub(r"%([-+ #0]*)(\d+|\*)?(\.\d+|\.\*)?(hh|h|ll|l|z|j|t)?([a-zA-Z%])", convert,
                      self.text(form).decode("latin-1")).encode("latin-1")
        if size:
            self.write(to, text[:size - 1] + b"\0")
        return len(text)

    def compile(self, text, fragment):
        """The program as in a .gxp file."""
        used = self.word(HEAP_END) - self.heap_start
        self.write(self.heap_start, bytes(used))
        for start, content in self.state:
            self.write(start, content)
        self.write(HEAP_END, words(self.heap_start))

        name = self.allocate(b"<built-in>\0")
        self.source = self.allocate(words(name, self.allocate(text + b"\0"), len(text)))
        options = self.allocate(bytes(OPTIONS_SIZE))
        self.call(self.functions[INITIALIZE_OPTIONS], options)
        self.write(options, words(name, fragment, self.allocate(b"main\0")))
        for place, value in OPTIONS.items():
            self.write(options + place, words(value))
        callbacks = self.allocate(bytes(0x18))
        self.call(self.functions[INITIALIZE_CALLBACKS], callbacks, 1)
        self.write(callbacks, words(self.open_file, self.release_file))

        output = self.call(self.functions[COMPILE], options, callbacks, 0)
        if not output:
            raise ShaderProblem("The compiler gave no output")
        program, size, message_count, messages = struct.unpack("<4I", self.read(output, 16))
        if not program or not size:
            found = [self.text(self.word(messages + 16 * i + 12)).decode("latin-1") for i in range(message_count)]
            raise ShaderProblem("; ".join(found) or "The compiler gave no program")
        return self.read(program, size)
