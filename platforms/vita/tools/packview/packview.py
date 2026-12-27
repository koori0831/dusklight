#!/usr/bin/env python3
"""Draws a scene pack on a PC, to check it without a console.

    packview.py <scene.dvpk> <shader folder> <out.png> [--camera N] [--compat] [--eye x,y,z --yaw d --pitch d]

The shader folder is the one that scenepack wrote with --shaders: its .glsl files have the same
statements as the Cg programs in the pack. Textures are decoded here from the bytes for the Vita,
with code of its own, so a mistake in their layout shows in the picture.

Needs numpy, Pillow, PyOpenGL and glfw.
"""
import argparse
import math
import struct
import sys

import glfw
import numpy as np
from OpenGL.GL import *  # noqa: F403
from PIL import Image

WIDTH, HEIGHT = 960, 544
SECTIONS = ["textures", "shaders", "materials", "layouts", "meshes", "clusters", "cameras", "environment", "text",
            "texture_data", "geometry", "compat_data"]
NONE = 0xFFFFFFFF


class Pack:
    def __init__(self, path):
        self.file = open(path, "rb").read()
        magic, version, size, _ = struct.unpack_from("<4I", self.file)
        assert magic == 0x4B505644 and version == 2 and size == len(self.file), "not a scene pack"
        for i, name in enumerate(SECTIONS):
            offset, length = struct.unpack_from("<2I", self.file, 48 + 8 * i)
            setattr(self, name + "_raw", self.file[offset:offset + length])
        self.textures = [struct.unpack("<5I2H4B", r) for r in self.records("textures", 28)]
        self.shaders = [struct.unpack("<5I", r) for r in self.records("shaders", 20)]
        self.layouts = [struct.unpack("<2I24B", r) for r in self.records("layouts", 32)]
        self.meshes = [struct.unpack("<8If6f", r) for r in self.records("meshes", 60)]
        self.clusters = [struct.unpack("<2I6f", r) for r in self.records("clusters", 32)]
        self.cameras = [struct.unpack("<i4fI", r) for r in self.records("cameras", 24)]
        self.materials = [self.material(r) for r in self.records("materials", self.MATERIAL.size)]
        e = struct.unpack("<%df" % (len(self.environment_raw) // 4), self.environment_raw)
        self.ambient = np.reshape(e[0:16], (4, 4))
        self.light_dir, self.light_col = np.reshape(e[16:24], (2, 4)), np.reshape(e[24:32], (2, 4))
        self.near, self.far = e[39], e[40]
        self.clear = e[41:45]

    MATERIAL = struct.Struct("<I4H12B4f16f16f4f96f8f4f2f" + "I4Bf" * 8)

    def records(self, name, size):
        raw = getattr(self, name + "_raw")
        assert len(raw) % size == 0, name
        return [raw[i:i + size] for i in range(0, len(raw), size)]

    def material(self, raw):
        v = self.MATERIAL.unpack(raw)
        m = dict(zip(("name", "vs", "fs", "cvs", "cfs", "pass", "cull", "ztest", "zfunc", "zwrite", "blend", "src",
                      "dst", "samplers", "matrices", "layer"), v))
        f = v[17:]
        m["matColor"], m["reg"], m["konst"], m["uvScale"] = f[0:4], f[4:20], f[20:36], f[36:40]
        m["texMtx"], m["indMtx"], m["fogColor"], m["fog"] = f[40:136], f[136:144], f[144:148], f[148:150]
        m["units"] = [f[150 + 6 * i:156 + 6 * i] for i in range(8)]
        m["name"] = self.text(m["name"])
        return m

    def text(self, offset):
        return self.text_raw[offset:self.text_raw.index(b"\0", offset)].decode("latin-1")


def morton(width, height):
    """Index of each texel: y in the even bits, x in the odd ones, squares of the shorter side."""
    side = min(width, height)
    x, y = np.meshgrid(np.arange(width), np.arange(height))
    index = np.zeros_like(x)
    for bit in range(side.bit_length() - 1):
        index |= (y >> bit & 1) << (2 * bit) | (x >> bit & 1) << (2 * bit + 1)
    return index + (x // side + y // side) * side * side


def expand(v, bits):
    v = v.astype(np.uint32)
    return ((v * 255 + (1 << bits - 1) - 1) // ((1 << bits) - 1)).astype(np.uint8)


def rgb565(v):
    return np.stack([expand(v >> 11, 5), expand(v >> 5 & 63, 6), expand(v & 31, 5)], -1).astype(np.int32)


def rows(width, height):
    """Index of each texel of a texture that is not swizzled: a row takes a multiple of eight texels."""
    return np.arange(width) + np.arange(height)[:, None] * ((width + 7) // 8 * 8)


def level(kind, raw, palette, width, height, linear=False):
    """One mip level as RGBA8. Returns the picture and the bytes that it takes."""
    if linear:
        return level_at(kind, raw, palette, width, height, rows(width, height), (width + 7) // 8 * 8 * height)
    return level_at(kind, raw, palette, width, height, None if kind == 0 else morton(width, height), width * height)


def level_at(kind, raw, palette, width, height, index, texels):
    if kind == 0:
        w, h = max(1, width // 4), max(1, height // 4)
        blocks = np.frombuffer(raw, "<u2,<u2,<u4", w * h)[morton(w, h)]
        c0, c1 = blocks["f0"], blocks["f1"]
        p, q = rgb565(c0), rgb565(c1)
        four = (c0 > c1)[..., None]
        colors = np.stack([p, q, np.where(four, (2 * p + q) // 3, (p + q) // 2), np.where(four, (p + 2 * q) // 3, 0)], 2)
        alpha = np.stack([np.full_like(c0, 255)] * 3 + [np.where(c0 > c1, 255, 0)], 2)
        colors = np.concatenate([colors, alpha[..., None]], -1).astype(np.uint8)
        out = np.zeros((h * 4, w * 4, 4), np.uint8)
        for y in range(4):
            for x in range(4):
                index = (blocks["f2"] >> 2 * (4 * y + x) & 3)[..., None, None].astype(np.int64)
                out[y::4, x::4] = np.take_along_axis(colors, np.broadcast_to(index, (h, w, 1, 4)), 2)[:, :, 0]
        return out[:height, :width], w * h * 8
    if kind == 1:
        packed = np.frombuffer(raw, np.uint8, (texels + 1) // 2)
        return palette[packed[index >> 1] >> (index & 1) * 4 & 15], (texels + 1) // 2
    if kind == 2:
        return palette[np.frombuffer(raw, np.uint8, texels)[index]], texels
    if kind == 3:
        return np.repeat(np.frombuffer(raw, np.uint8, texels)[index][..., None], 4, -1), texels
    if kind == 4:
        v = np.frombuffer(raw, np.uint8, texels * 2).reshape(-1, 2)[index]
        return v[..., [0, 0, 0, 1]], texels * 2
    if kind == 5:
        v = rgb565(np.frombuffer(raw, "<u2", texels)[index])
        return np.concatenate([v, np.full_like(v[..., :1], 255)], -1).astype(np.uint8), texels * 2
    if kind == 6:
        v = np.frombuffer(raw, "<u2", texels)[index]
        parts = [expand(v >> 10 & 31, 5), expand(v >> 5 & 31, 5), expand(v & 31, 5), expand(v >> 15, 1)]
        return np.stack(parts, -1), texels * 2
    return np.frombuffer(raw, np.uint8, texels * 4).reshape(-1, 4)[index], texels * 4


def native_levels(pack, t):
    _, data, size, pal, _, width, height, kind, mips, _, _ = t
    count = {1: 16, 2: 256}.get(kind, 0)
    palette = np.frombuffer(pack.texture_data_raw, np.uint8, count * 4, pal).reshape(-1, 4) if count else None
    raw, levels = pack.texture_data_raw[data:data + size], []
    for i in range(mips):
        picture, used = level(kind, raw, palette, max(1, width >> i), max(1, height >> i))
        raw = raw[used:]
        levels.append(picture)
    assert not raw, "bytes left over in a texture"
    return levels


def compat_levels(pack, t):
    _, _, _, _, at, width, height, _, mips, _, _ = t
    levels = []
    for i in range(mips):
        w, h = max(1, width >> i), max(1, height >> i)
        stride = (w + 7) // 8 * 8
        levels.append(np.frombuffer(pack.compat_data_raw, np.uint8, stride * h * 4, at).reshape(h, stride, 4)[:, :w])
        at += stride * h * 4
    return levels


def compile_program(folder, pack, vertex, fragment, cache={}):
    key = (vertex, fragment)
    if key not in cache:
        program = glCreateProgram()
        for index, kind, extension in ((vertex, GL_VERTEX_SHADER, "vert"), (fragment, GL_FRAGMENT_SHADER, "frag")):
            s = pack.shaders[index]
            shader = glCreateShader(kind)
            glShaderSource(shader, open("%s/%08x%08x.%s.glsl" % (folder, s[4], s[3], extension)).read())
            glCompileShader(shader)
            if not glGetShaderiv(shader, GL_COMPILE_STATUS):
                sys.exit("%s:\n%s" % (extension, glGetShaderInfoLog(shader).decode()))
            glAttachShader(program, shader)
        for i, name in enumerate(("position", "normal", "color", "uv0", "uv1")):
            glBindAttribLocation(program, i, name)
        glLinkProgram(program)
        if not glGetProgramiv(program, GL_LINK_STATUS):
            sys.exit(glGetProgramInfoLog(program).decode())
        cache[key] = program
    return cache[key]


def view_matrix(eye, yaw, pitch):
    forward = np.array([math.sin(yaw) * math.cos(pitch), math.sin(pitch), math.cos(yaw) * math.cos(pitch)])
    right = np.cross(forward, (0, 1, 0))
    right /= np.linalg.norm(right)
    up = np.cross(right, forward)
    m = np.eye(4)
    m[0, :3], m[1, :3], m[2, :3] = right, up, -forward
    m[:3, 3] = -m[:3, :3] @ eye
    return m


def projection(fov, aspect, near, far):
    f = 1 / math.tan(math.radians(fov) / 2)
    return np.array([[f / aspect, 0, 0, 0], [0, f, 0, 0],
                     [0, 0, (near + far) / (near - far), 2 * near * far / (near - far)], [0, 0, -1, 0]])


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("pack")
    parser.add_argument("shaders")
    parser.add_argument("output")
    parser.add_argument("--camera", type=int, default=-1)
    parser.add_argument("--eye")
    parser.add_argument("--yaw", type=float)
    parser.add_argument("--pitch", type=float, default=-5)
    parser.add_argument("--compat", action="store_true")
    args = parser.parse_args()
    pack = Pack(args.pack)

    glfw.init()
    for hint, value in ((glfw.VISIBLE, False), (glfw.CONTEXT_VERSION_MAJOR, 3), (glfw.CONTEXT_VERSION_MINOR, 3),
                        (glfw.OPENGL_PROFILE, glfw.OPENGL_CORE_PROFILE)):
        glfw.window_hint(hint, value)
    window = glfw.create_window(64, 64, "packview", None, None)
    assert window, "no OpenGL 3.3"
    glfw.make_context_current(window)
    frame, targets = glGenFramebuffers(1), glGenRenderbuffers(2)
    glBindFramebuffer(GL_FRAMEBUFFER, frame)
    for target, kind, attachment in zip(targets, (GL_RGBA8, GL_DEPTH_COMPONENT32F), (GL_COLOR_ATTACHMENT0, GL_DEPTH_ATTACHMENT)):
        glBindRenderbuffer(GL_RENDERBUFFER, target)
        glRenderbufferStorage(GL_RENDERBUFFER, kind, WIDTH, HEIGHT)
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, attachment, GL_RENDERBUFFER, target)
    glViewport(0, 0, WIDTH, HEIGHT)
    glClearColor(*pack.clear)
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT)
    glBindVertexArray(glGenVertexArrays(1))
    geometry = glGenBuffers(1)
    for target in (GL_ARRAY_BUFFER, GL_ELEMENT_ARRAY_BUFFER):
        glBindBuffer(target, geometry)
    glBufferData(GL_ARRAY_BUFFER, pack.geometry_raw, GL_STATIC_DRAW)

    names = []
    for t in pack.textures:
        name = glGenTextures(1)
        names.append(name)
        glBindTexture(GL_TEXTURE_2D, name)
        for i, picture in enumerate((compat_levels if args.compat else native_levels)(pack, t)):
            h, w = picture.shape[:2]
            glTexImage2D(GL_TEXTURE_2D, i, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, np.ascontiguousarray(picture))
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, t[8] - 1)

    start = next((c for c in pack.cameras if c[0] == args.camera), pack.cameras[0])
    yaw = start[4] if args.yaw is None else math.radians(args.yaw)
    pitch = math.radians(args.pitch)
    if args.eye:
        eye = np.array([float(v) for v in args.eye.split(",")])
    else:
        eye = np.array(start[1:4]) + (0, 200, 0)
    view, project = view_matrix(eye, yaw, pitch), projection(60, WIDTH / HEIGHT, pack.near, pack.far)
    sky = np.eye(4)
    sky[:3, 3] = eye - (0, eye[1] * 0.09, 0)

    factors = {0: GL_ZERO, 1: GL_ONE, 2: GL_SRC_COLOR, 3: GL_ONE_MINUS_SRC_COLOR, 4: GL_SRC_ALPHA,
               5: GL_ONE_MINUS_SRC_ALPHA, 6: GL_DST_ALPHA, 7: GL_ONE_MINUS_DST_ALPHA}
    wraps = (GL_CLAMP_TO_EDGE, GL_REPEAT, GL_MIRRORED_REPEAT)
    filters = (GL_NEAREST, GL_LINEAR, GL_NEAREST_MIPMAP_NEAREST, GL_LINEAR_MIPMAP_NEAREST, GL_NEAREST_MIPMAP_LINEAR,
               GL_LINEAR_MIPMAP_LINEAR)
    glFrontFace(GL_CW)
    for mesh in pack.meshes:
        material, layout, vertices, indices, _, count, _, _, scale = mesh[:9]
        m = pack.materials[material]
        if args.compat and m["cvs"] == 0xFFFF:
            continue
        program = compile_program(args.shaders, pack, *((m["cvs"], m["cfs"]) if args.compat else (m["vs"], m["fs"])))
        glUseProgram(program)
        model_view = view @ sky if m["pass"] == 0 else view
        stored = np.diag([scale, scale, scale, 1.0])
        begin, end = m["fog"]
        a, b = pack.near * pack.far / (pack.far - pack.near) / (end - begin), pack.far / (pack.far - pack.near)
        values = {
            "uMvp": project @ model_view @ stored,
            "uFogRow": (-(model_view @ stored)[2] - (0, 0, 0, begin)) / (end - begin),
            "uLightDir": pack.light_dir, "uLightCol": pack.light_col, "uAmbient": pack.ambient[m["layer"]],
            "uMatColor": m["matColor"], "uUvScale": m["uvScale"], "uReg": m["reg"], "uKonst": m["konst"],
            "uFogColor": m["fogColor"], "uIndMtx": m["indMtx"], "uFogZ": (a, b, begin / (end - begin), 0),
            "uTexMtx": m["texMtx"][:12 * m["matrices"]],
        }
        for name, value in values.items():
            location = glGetUniformLocation(program, name)
            if location >= 0:
                flat = np.asarray(value, np.float32).reshape(-1, 4)
                glUniform4fv(location, len(flat), flat)
        for i in range(m["samplers"]):
            texture, wrap_s, wrap_t, small, large, bias = m["units"][i]
            glActiveTexture(GL_TEXTURE0 + i)
            glBindTexture(GL_TEXTURE_2D, names[texture])
            small = small if pack.textures[texture][8] > 1 else small & 1
            for p, value in ((GL_TEXTURE_WRAP_S, wraps[wrap_s]), (GL_TEXTURE_WRAP_T, wraps[wrap_t]),
                             (GL_TEXTURE_MIN_FILTER, filters[small]), (GL_TEXTURE_MAG_FILTER, filters[large])):
                glTexParameteri(GL_TEXTURE_2D, p, value)
            glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_LOD_BIAS, bias)
            glUniform1i(glGetUniformLocation(program, "s%d" % i), i)
        for enabled, state in ((m["cull"], GL_CULL_FACE), (m["blend"], GL_BLEND), (m["ztest"], GL_DEPTH_TEST)):
            (glEnable if enabled else glDisable)(state)
        glCullFace(GL_BACK if m["cull"] == 2 else GL_FRONT)
        glDepthFunc(GL_NEVER + m["zfunc"])
        glDepthMask(bool(m["zwrite"]))
        glBlendFunc(factors[m["src"]], factors[m["dst"]])
        for i in range(5):
            glDisableVertexAttribArray(i)
        stride, attributes = pack.layouts[layout][:2]
        for i in range(attributes):
            index, kind, components, offset = pack.layouts[layout][2 + 4 * i:6 + 4 * i]
            gl_type = (GL_FLOAT, GL_SHORT, GL_BYTE, GL_UNSIGNED_BYTE)[kind]
            glEnableVertexAttribArray(index)
            glVertexAttribPointer(index, components, gl_type, kind >= 2, stride, ctypes.c_void_p(vertices + offset))
        glDrawElements(GL_TRIANGLES, count, GL_UNSIGNED_SHORT, ctypes.c_void_p(indices))
    error = glGetError()
    assert error == 0, "OpenGL error 0x%x" % error
    data = glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGB, GL_UNSIGNED_BYTE)
    Image.frombytes("RGB", (WIDTH, HEIGHT), data).transpose(Image.Transpose.FLIP_TOP_BOTTOM).save(args.output)


if __name__ == "__main__":
    import ctypes
    main()
