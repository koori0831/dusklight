#!/usr/bin/env python3
"""Draws on a PC a frame that a build with -DVITA_CAPTURE=ON wrote to ux0:data/dusklight_vita/frames.

    framereplay.py <file.frame> <out.png> [--until N] [--list] [--show N] [--targets folder]

Everything in the file is what the console's GPU would get: vertices, textures in their format for
the Vita, uniforms and state. Only the programs are the GLSL text with the same statements in place
of the Cg text. A frame holds game data: never publish one.

Needs numpy, Pillow, PyOpenGL and glfw.
"""
import argparse
import ctypes
import os
import struct
import sys

import glfw
import numpy as np
from OpenGL.GL import *  # noqa: F403
from PIL import Image

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "packview"))
import packview  # noqa: E402  its texture decoder

KINDS = {0x85: 0, 0x94: 1, 0x95: 2, 0x00: 3, 0x07: 4, 0x05: 5, 0x04: 6, 0x0C: 7}
FACTORS = (GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_COLOR,
           GL_ONE_MINUS_DST_COLOR, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA, GL_SRC_ALPHA_SATURATE)
EQUATIONS = (GL_FUNC_ADD, GL_FUNC_ADD, GL_FUNC_SUBTRACT, GL_FUNC_REVERSE_SUBTRACT, GL_MIN, GL_MAX)
WRAPS = (GL_REPEAT, GL_MIRRORED_REPEAT, GL_CLAMP_TO_EDGE)
ATTRIBUTES = ("position", "normal", "binormal", "tangent", "color0", "color1", "uv0", "uv1", "uv2", "uv3", "uv4", "uv5",
              "uv6", "uv7", "matrices")
COPY_VERTEX = """#version 330 core
uniform vec4 rect;
out vec2 t0;
void main() { vec2 p = vec2(gl_VertexID & 1, gl_VertexID >> 1); t0 = mix(rect.xy, rect.zw, p); gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }
"""
COPY_FRAGMENT = """#version 330 core
#define half4 vec4
#define half3 vec3
#define frac fract
uniform sampler2D s0;
in vec2 t0;
out vec4 color;
void main() { %s color = %s; }
"""

EFFECT_FRAGMENT = """#version 330 core
#define half4 vec4
#define half3 vec3
#define float2 vec2
#define tex2D texture
#define saturate(x) clamp(x, 0.0, 1.0)
uniform sampler2D s0, s1, s2, s3, s4, s5, s6, s7;
uniform vec4 p[%d];
in vec2 t0;
out vec4 color;
vec4 effect() {
%s}
void main() { color = effect(); }
"""


class Record:
    """The bytes of a record, read from front to back."""

    def __init__(self, raw):
        self.raw, self.at = raw, 0

    def numbers(self, form):
        form = "<" + form
        values = struct.unpack_from(form, self.raw, self.at)
        self.at += struct.calcsize(form)
        return values

    def bytes(self, count):
        self.at += count
        return self.raw[self.at - count:self.at]

    def text(self):
        return self.bytes(self.numbers("I")[0]).decode()


def records(path):
    data, at = open(path, "rb").read(), 0
    while at < len(data):
        tag, size = data[at:at + 4].decode(), struct.unpack_from("<I", data, at + 4)[0]
        yield tag, Record(data[at + 8:at + 8 + size])
        at += 8 + size


def compiled(vertex, fragment):
    program = glCreateProgram()
    for kind, text in ((GL_VERTEX_SHADER, vertex), (GL_FRAGMENT_SHADER, fragment)):
        shader = glCreateShader(kind)
        glShaderSource(shader, text)
        glCompileShader(shader)
        if not glGetShaderiv(shader, GL_COMPILE_STATUS):
            sys.exit("%s\n%s" % (text, glGetShaderInfoLog(shader).decode()))
        glAttachShader(program, shader)
    for i, name in enumerate(ATTRIBUTES):
        glBindAttribLocation(program, i, name)
    glLinkProgram(program)
    if not glGetProgramiv(program, GL_LINK_STATUS):
        sys.exit("%s\n%s\n%s" % (vertex, fragment, glGetProgramInfoLog(program).decode()))
    return program


class Surface:
    """A picture that the GPU writes. Its first row is the upper one, as on the console."""

    def __init__(self, width, height):
        self.size = width, height
        self.color, self.depth = glGenTextures(2)
        self.frame = glGenFramebuffers(1)
        glBindFramebuffer(GL_FRAMEBUFFER, self.frame)
        for texture, inside, form, kind, place in ((self.color, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, GL_COLOR_ATTACHMENT0),
                                                   (self.depth, GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT, GL_DEPTH_ATTACHMENT)):
            glBindTexture(GL_TEXTURE_2D, texture)
            glTexImage2D(GL_TEXTURE_2D, 0, inside, width, height, 0, form, kind, None)
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST)
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST)
            glFramebufferTexture2D(GL_FRAMEBUFFER, place, GL_TEXTURE_2D, texture, 0)
        self.fill((0, 0, 0, 0), 1)

    def fill(self, color, depth):
        glBindFramebuffer(GL_FRAMEBUFFER, self.frame)
        glDisable(GL_SCISSOR_TEST)
        glColorMask(True, True, True, True)
        glDepthMask(True)
        glClearColor(*color)
        glClearDepth(depth)
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT)

    def picture(self, alpha=False):
        glBindFramebuffer(GL_FRAMEBUFFER, self.frame)
        glPixelStorei(GL_PACK_ALIGNMENT, 1)
        data = glReadPixels(0, 0, *self.size, GL_RGBA, GL_UNSIGNED_BYTE)
        image = Image.frombytes("RGBA", self.size, data)
        return image if alpha else image.convert("RGB")


class Replay:
    def __init__(self, args):
        self.args = args
        self.surfaces, self.memory, self.textures, self.texts, self.programs = {}, {}, {}, {}, {}
        self.target, self.view = None, None
        self.attributes, self.uniforms, self.units = [], [], []
        self.draws = 0
        glBindVertexArray(glGenVertexArrays(1))
        self.buffers = glGenBuffers(2)
        self.samplers = glGenSamplers(8)

    def start_frame(self):
        """Every frame brings its own data and shaders, but not what an earlier one has drawn."""
        for texture in self.textures.values():
            glDeleteTextures(1, [texture])
        self.memory, self.textures, self.texts, self.programs = {}, {}, {}, {}
        self.draws = 0

    def surface(self, address, width, height):
        found = self.surfaces.get(address)
        if found is None or found.size != (width, height):
            found = self.surfaces[address] = Surface(width, height)
        return found

    def TARG(self, r):
        address, width, height = r.numbers("3I")
        self.target = self.surface(address, width, height)

    def BACK(self, r):
        glBindFramebuffer(GL_FRAMEBUFFER, self.target.frame)
        glDisable(GL_SCISSOR_TEST)
        glDepthMask(True)
        glClearDepth(r.numbers("f")[0])
        glClear(GL_DEPTH_BUFFER_BIT)

    def VIEW(self, r):
        self.view = r.numbers("6f4i")

    def CLER(self, r):
        x, y, w, h, mask, depth, *color, value = r.numbers("4i2I5f")
        if self.args.list:
            print("      clear %s of %s: colour %s mask %x depth %s" % ((x, y, w, h), self.target.size, np.round(color, 2), mask, value if depth else "-"))
        glBindFramebuffer(GL_FRAMEBUFFER, self.target.frame)
        glEnable(GL_SCISSOR_TEST)
        glScissor(x, y, w, h)
        glColorMask(mask & 2, mask & 4, mask & 8, mask & 1)
        glDepthMask(bool(depth))
        glClearColor(*color)
        glClearDepth(value)
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT)

    def COPY(self, r):
        source, target, width, height, *rect, from_depth, smooth = r.numbers("4I4f2I")
        expression = r.text()
        if self.args.list:
            print("      copy %x to %x, %dx%d, from %s: %s" % (source, target, width, height, np.round(rect, 3), expression))
        if source not in self.surfaces:
            return
        source, target = self.surfaces[source], self.surface(target, width, height)
        key = expression, from_depth
        if key not in self.programs:
            read = "float z = min(texture(s0, t0).r, 1.0);" if from_depth else "half4 c = texture(s0, t0);"
            self.programs[key] = compiled(COPY_VERTEX, COPY_FRAGMENT % (read, expression))
        glUseProgram(self.programs[key])
        glUniform4f(glGetUniformLocation(self.programs[key], "rect"), *rect)
        glBindFramebuffer(GL_FRAMEBUFFER, target.frame)
        glViewport(0, 0, width, height)
        for state in (GL_SCISSOR_TEST, GL_DEPTH_TEST, GL_BLEND, GL_CULL_FACE):
            glDisable(state)
        glColorMask(True, True, True, True)
        glActiveTexture(GL_TEXTURE0)
        glBindTexture(GL_TEXTURE_2D, source.depth if from_depth else source.color)
        self.sampler(0, GL_LINEAR if smooth else GL_NEAREST, GL_LINEAR if smooth else GL_NEAREST, GL_CLAMP_TO_EDGE, GL_CLAMP_TO_EDGE)
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4)

    def EFCT(self, r):
        address, width, height, source, factor, mask, count = r.numbers("7I")
        textures = r.numbers("%dI" % count)
        numbers = np.reshape(r.numbers("%df" % r.numbers("I")[0]), (-1, 4))
        body = r.text()
        if self.args.list:
            print("      effect on %x, %dx%d, from %s, blend %d %d:" % (address, width, height, ["%x" % t for t in textures], source, factor),
                  *np.round(numbers, 4), sep="\n        ")
        target = self.surface(address, width, height)
        if body not in self.programs:
            self.programs[body] = compiled(COPY_VERTEX, EFFECT_FRAGMENT % (len(numbers), body))
        program = self.programs[body]
        glUseProgram(program)
        glUniform4f(glGetUniformLocation(program, "rect"), 0, 0, 1, 1)
        glUniform4fv(glGetUniformLocation(program, "p"), len(numbers), np.asarray(numbers, np.float32))
        glBindFramebuffer(GL_FRAMEBUFFER, target.frame)
        glViewport(0, 0, width, height)
        for state in (GL_SCISSOR_TEST, GL_DEPTH_TEST, GL_CULL_FACE):
            glDisable(state)
        glColorMask(mask & 2, mask & 4, mask & 8, mask & 1)
        glEnable(GL_BLEND)
        glBlendEquation(GL_FUNC_ADD)
        glBlendFunc(FACTORS[source], FACTORS[factor])
        for i, texture in enumerate(textures):
            glActiveTexture(GL_TEXTURE0 + i)
            glBindTexture(GL_TEXTURE_2D, self.surfaces[texture].color)
            self.sampler(i, GL_LINEAR, GL_LINEAR, GL_CLAMP_TO_EDGE, GL_CLAMP_TO_EDGE)
            glUniform1i(glGetUniformLocation(program, "s%d" % i), i)
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4)

    def sampler(self, unit, small, large, wrap_s, wrap_t, bias=0.0):
        name = self.samplers[unit]
        for p, value in ((GL_TEXTURE_MIN_FILTER, small), (GL_TEXTURE_MAG_FILTER, large), (GL_TEXTURE_WRAP_S, wrap_s), (GL_TEXTURE_WRAP_T, wrap_t)):
            glSamplerParameteri(name, p, value)
        glSamplerParameterf(name, GL_TEXTURE_LOD_BIAS, bias)
        glBindSampler(unit, name)

    def DATA(self, r):
        address = r.numbers("I")[0]
        self.memory[address] = r.raw[4:]

    def SHAD(self, r):
        number = r.numbers("I")[0]
        self.texts[number] = r.text()

    def STAT(self, r):
        self.attributes, self.uniforms, self.units = [], [], []

    def ATTR(self, r):
        self.attributes.append((*r.numbers("3I"), r.text()))

    def UNIF(self, r):
        count = r.numbers("I")[0]
        values = np.reshape(r.numbers("%df" % (4 * count)), (-1, 4))
        self.uniforms.append((r.text(), values))

    def TEXU(self, r):
        self.units.append(r.numbers("14I"))

    def texture(self, unit):
        _, data, palette, form, width, height, linear, _, _, _, _, _, levels, _ = unit
        if data in self.surfaces:
            return self.surfaces[data].color
        key = data, palette, form, width, height
        if key not in self.textures:
            kind = KINDS[form >> 24]
            count = {1: 16, 2: 256}.get(kind, 0)
            colors = np.frombuffer(self.memory[palette], np.uint8, count * 4).reshape(-1, 4) if count else None
            name = self.textures[key] = glGenTextures(1)
            glBindTexture(GL_TEXTURE_2D, name)
            raw, i = self.memory[data], 0
            while True:
                picture, used = packview.level(kind, raw, colors, max(1, width >> i), max(1, height >> i), bool(linear))
                h, w = picture.shape[:2]
                glTexImage2D(GL_TEXTURE_2D, i, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, np.ascontiguousarray(picture))
                raw, i = raw[used:], i + 1
                if linear or width >> i == 0 or height >> i == 0:
                    break
        return self.textures[key]

    def DRAW(self, r):
        number = self.draws
        self.draws += 1
        if self.args.until is not None and number > self.args.until:
            return
        (vertex, fragment, cull, function, writes, mask, equation, source, target, factor, units, stride, size,
         count) = r.numbers("14I")
        vertices, indices = r.bytes(size), r.bytes(count * 2)
        if self.args.list or self.args.show == number:
            print("%4d: %5d indices, %4d vertices, cull %d, depth %d%s, mask %x, blend %d %d %d, textures %s, shaders %x %x" % (
                number, count, size // stride, cull, function >> 22, "w" if writes else "", mask, equation, source, target,
                ["%x:%dx%d:%02x" % (u[1], u[4], u[5], u[3] >> 24) for u in self.units], vertex, fragment))
        if self.args.show == number:
            print("view", self.view)
            for name, values in self.uniforms:
                print(name, *np.round(values, 4), sep="\n    ")
            for offset, components, kind, name in self.attributes:
                step = np.frombuffer(vertices, np.uint8).reshape(-1, stride)[:, offset:offset + components * (4 if kind == 0 else 1)]
                print(name, *(np.round(step.copy().view("<f4") if kind == 0 else step, 3))[:8], sep="\n    ")
            print("indices", np.frombuffer(indices, "<u2")[:24])
            print(self.texts[vertex], self.texts[fragment], sep="\n//--------\n")

        key = vertex, fragment
        if key not in self.programs:
            # Rows count from the top here, so what points up has to point down.
            text = self.texts[vertex].replace("gl_Position = o.pos;", "gl_Position = o.pos * vec4(1.0, -1.0, 1.0, 1.0);")
            self.programs[key] = compiled(text, self.texts[fragment])
        program = self.programs[key]
        glBindFramebuffer(GL_FRAMEBUFFER, self.target.frame)
        glUseProgram(program)
        left, top, width, height, near, far, *scissor = self.view
        glViewportIndexedf(0, left, top, width, height)
        glDepthRange(near, far)
        glEnable(GL_SCISSOR_TEST)
        glScissor(scissor[0], scissor[1], max(scissor[2], 0), max(scissor[3], 0))
        (glEnable if cull else glDisable)(GL_CULL_FACE)
        glFrontFace(GL_CCW)  # clockwise as one sees it
        glCullFace(GL_FRONT if cull == 1 else GL_BACK)
        glEnable(GL_DEPTH_TEST)
        glDepthFunc(GL_NEVER + (function >> 22))
        glDepthMask(bool(writes))
        glColorMask(mask & 2, mask & 4, mask & 8, mask & 1)
        glEnable(GL_BLEND)
        glBlendEquation(EQUATIONS[equation])
        glBlendFunc(FACTORS[source], FACTORS[target])
        signed = [v - (1 << 32) if v >> 31 else v for v in (factor, units)]
        glEnable(GL_POLYGON_OFFSET_FILL)
        glPolygonOffset(*signed)
        for name, values in self.uniforms:
            location = glGetUniformLocation(program, name)
            if location >= 0:
                glUniform4fv(location, len(values), np.asarray(values, np.float32))
        for unit in self.units:
            i, *_, wrap_s, wrap_t, small, large, blends, levels, bias = unit
            glActiveTexture(GL_TEXTURE0 + i)
            name = self.texture(unit)
            glBindTexture(GL_TEXTURE_2D, name)
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, levels - 1 if unit[1] not in self.surfaces else 0)
            minify = (GL_LINEAR if small else GL_NEAREST) if levels <= 1 else \
                (GL_LINEAR_MIPMAP_LINEAR if small else GL_NEAREST_MIPMAP_LINEAR) if blends else \
                (GL_LINEAR_MIPMAP_NEAREST if small else GL_NEAREST_MIPMAP_NEAREST)
            self.sampler(i, minify, GL_LINEAR if large else GL_NEAREST, WRAPS[wrap_s], WRAPS[wrap_t], (bias - 31) / 8)
            glUniform1i(glGetUniformLocation(program, "s%d" % i), i)
        glBindBuffer(GL_ARRAY_BUFFER, self.buffers[0])
        glBufferData(GL_ARRAY_BUFFER, vertices, GL_STREAM_DRAW)
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, self.buffers[1])
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, indices, GL_STREAM_DRAW)
        for i in range(len(ATTRIBUTES)):
            glDisableVertexAttribArray(i)
        for offset, components, kind, name in self.attributes:
            index = ATTRIBUTES.index(name)
            glEnableVertexAttribArray(index)
            glVertexAttribPointer(index, components, GL_FLOAT if kind == 0 else GL_UNSIGNED_BYTE, kind == 1, stride, ctypes.c_void_p(offset))
        glDrawElements(GL_TRIANGLES, count, GL_UNSIGNED_SHORT, None)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("frame")
    parser.add_argument("output")
    parser.add_argument("--until", type=int, help="the last draw")
    parser.add_argument("--list", action="store_true")
    parser.add_argument("--show", type=int, help="prints everything about a draw")
    parser.add_argument("--before", nargs="+", default=[], help="frames to draw first: what they leave in their targets stays, like the mini map")
    parser.add_argument("--targets", help="folder for the pictures of all targets and copies")
    args = parser.parse_args()

    glfw.init()
    for hint, value in ((glfw.VISIBLE, False), (glfw.CONTEXT_VERSION_MAJOR, 4), (glfw.CONTEXT_VERSION_MINOR, 1),
                        (glfw.OPENGL_PROFILE, glfw.OPENGL_CORE_PROFILE)):
        glfw.window_hint(hint, value)
    window = glfw.create_window(64, 64, "framereplay", None, None)
    assert window, "no OpenGL 4.1"
    glfw.make_context_current(window)
    replay = Replay(args)
    for frame in (*args.before, args.frame):
        replay.start_frame()
        for tag, record in records(frame):
            getattr(replay, tag)(record)
    assert glGetError() == 0
    # A frame ends with the picture for the screen.
    print("%d draws, %d targets, %d textures, %d pairs of programs" % (replay.draws, len(replay.surfaces), len(replay.textures), len(replay.programs)))
    replay.target.picture().save(args.output)
    if args.targets:
        os.makedirs(args.targets, exist_ok=True)
        for address, surface in replay.surfaces.items():
            surface.picture(True).save(os.path.join(args.targets, "%08x_%dx%d.png" % (address, *surface.size)))


if __name__ == "__main__":
    main()
