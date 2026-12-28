#include "shader_writer.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>

namespace vita::gx {
namespace {

std::string number(float value) {
    char text[32];
    std::snprintf(text, sizeof text, "%.7g", double(value));
    std::string result(text);
    if (result.find_first_of(".e") == std::string::npos) {
        result += ".0";
    }
    return result;
}

std::string digit(uint32_t value) {
    return std::to_string(value);
}

constexpr const char* Swizzle = "rgba";

struct Interpolator {
    std::string type, name, semantic;
};

struct VertexInput {
    std::string type, name, semantic;
};

/** Collects the uniforms in the order of their first use. */
struct UniformList {
    std::vector<UniformUse> uses;

    std::string add(Uniform uniform, uint8_t index, uint8_t count) {
        const UniformUse use{uniform, index, count};
        if (std::none_of(uses.begin(), uses.end(), [&](const UniformUse& u) { return u.uniform == uniform && u.index == index; })) {
            uses.push_back(use);
        }
        return uniform_name(use);
    }
    /** One row of an array. */
    std::string row(Uniform uniform, uint32_t row, uint32_t count) {
        return add(uniform, 0, uint8_t(count)) + "[" + digit(row) + "]";
    }
};

std::string declare(const UniformUse& use) {
    // Always an array: the console and OpenGL then pack all of them the same way.
    return "float4 " + uniform_name(use) + "[" + digit(use.count) + "]";
}

constexpr const char* GlslPrelude = R"(#version 330 core
#define half float
#define half2 vec2
#define half3 vec3
#define half4 vec4
#define float2 vec2
#define float3 vec3
#define float4 vec4
#define lerp mix
#define saturate(x) clamp((x), 0.0, 1.0)
#define tex2D texture
#define tex2Dproj textureProj
#define frac fract
#define rsqrt inversesqrt
)";

// ---------------------------------------------------------------------------------------------
// Fragment program

/** A colour or alpha expression with the range it can have. */
struct Value {
    std::string text;
    float low = 0, high = 1;
    bool constant = false;  // every component is `low`

    static Value scalar(float v, bool color) {
        const std::string n = number(v);
        return {color ? "half3(" + n + "," + n + "," + n + ")" : n, v, v, true};
    }
    bool is(float v) const { return constant && low == v; }
};

enum : uint8_t { ColorTexC = 8, ColorTexA, ColorRasC, ColorRasA, ColorOne, ColorHalf, ColorKonst, ColorZero };
enum : uint8_t { AlphaTexA = 4, AlphaRasA, AlphaKonst, AlphaZero };
enum : uint8_t { CompareR8 = 8, CompareGR16 = 10, CompareBGR24 = 12, CompareRGB8 = 14 };

struct FragmentWriter {
    const FragmentKey& key;
    UniformList uniforms;
    std::string body;
    std::array<Value, 4> color, alpha;
    std::map<std::string, std::string> samples;  // unit and coordinate -> variable
    std::array<std::string, MaxIndirect> indirect;
    uint32_t coords = 0, channels = 0, units = 0;
    bool wraps = false, usesPrevious = false;
    int variable = 0;

    explicit FragmentWriter(const FragmentKey& k) : key(k) {
        for (uint32_t i = 0; i < 4; i++) {
            const bool wide = key.wideRegs >> i & 1;
            color[i] = alpha[i] = {"", wide ? -4.0f : 0.0f, wide ? 4.0f : 1.0f, false};  // the text on first use
        }
        for (uint32_t s = 0; s < key.stages; s++) {
            usesPrevious |= key.stage[s].indPrevious != 0;
        }
    }

    std::string uniformValue(Uniform uniform, uint32_t index) { return uniforms.add(uniform, uint8_t(index), 1) + "[0]"; }

    /** In half precision, which the GPU handles four components at a time. */
    std::string shortValue(Uniform uniform, uint32_t index, const std::string& part, bool isColor) {
        return (isColor ? "half3(" : "half(") + uniformValue(uniform, index) + part + ")";
    }

    Value reg(uint32_t i, bool isColor) {
        Value v = isColor ? color[i] : alpha[i];
        if (v.text.empty()) {
            v.text = shortValue(Uniform::Register, i, isColor ? ".rgb" : ".a", isColor);
        }
        return v;
    }

    std::string assign(const char* type, const std::string& expression) {
        const std::string name = "v" + digit(uint32_t(variable++));
        body += std::string("    ") + type + " " + name + " = " + expression + ";\n";
        return name;
    }

    std::string coordinate(uint32_t coord) {
        coords |= 1u << coord;
        const std::string name = "i.t" + digit(coord);
        return key.projective >> coord & 1 ? "(" + name + ".xy / " + name + ".z)" : name + ".xy";
    }
    std::string texels(uint32_t coord) {
        return "(" + coordinate(coord) + " * " + uniforms.row(Uniform::CoordScale, coord, MaxCoords) + ".xy)";
    }
    std::string texelSize(uint32_t unit) { return uniforms.row(Uniform::TexelSize, unit, MaxUnits) + ".xy"; }

    std::string texture(uint32_t unit, const std::string& at) {
        units |= 1u << unit;
        return "tex2D(s" + digit(unit) + ", " + at + ")";
    }

    /** The texel of an indirect stage as three numbers from 0 to 255. */
    std::string indirectTexel(uint32_t stage) {
        std::string& name = indirect[stage];
        if (name.empty()) {
            const IndirectKey& ind = key.indirect[stage];
            const std::string at = texels(ind.coord) + " * " + texelSize(ind.unit) + " * float2(" +
                                   number(std::ldexp(1.0f, -ind.scaleS)) + "," + number(std::ldexp(1.0f, -ind.scaleT)) + ")";
            name = assign("float3", texture(ind.unit, at) + ".abg * 255.0");
        }
        return name;
    }

    static std::string wrapCoordinate(uint8_t wrap, const std::string& value) {
        // 1: 256 texels, 2: 128, ... 5: 16, 6: zero
        if (wrap == 0 || wrap >= 6) {
            return wrap == 0 ? value : "0.0";
        }
        const float size = float(512u >> wrap);
        return "(frac(" + value + " * " + number(1 / size) + ") * " + number(size) + ")";
    }

    /** Coordinate of a stage in texels, moved by its indirect stage. Empty when the stage has none. */
    std::string movedTexels(const StageKey& s) {
        std::string base, offset;
        if (s.coord != None && s.unit != None) {
            base = texels(s.coord);
            if (s.indWrapS != 0 || s.indWrapT != 0) {
                const std::string name = assign("float2", base);
                base = "float2(" + wrapCoordinate(s.indWrapS, name + ".x") + ", " + wrapCoordinate(s.indWrapT, name + ".y") + ")";
            }
        }
        if (s.indMatrix != 0 && s.indirect != None) {
            std::string texel = indirectTexel(s.indirect);
            if (s.indFormat != 0) {
                texel = assign("float3", "floor(" + texel + " * " + number(std::ldexp(1.0f, -2 - s.indFormat)) + ")");
            }
            if (s.indBias != 0) {
                const float bias = s.indFormat == 0 ? -128.0f : 1.0f;
                const auto part = [&](int bit) { return number(s.indBias >> bit & 1 ? bias : 0.0f); };
                texel = assign("float3", texel + " + float3(" + part(0) + "," + part(1) + "," + part(2) + ")");
            }
            const uint32_t matrix = (s.indMatrix - 1u) & 3;
            const std::string rowS = uniforms.row(Uniform::IndirectMatrix, 2 * matrix, 6),
                              rowT = uniforms.row(Uniform::IndirectMatrix, 2 * matrix + 1, 6);
            if (s.indMatrix < 4) {
                offset = "float2(dot(" + rowS + ".xyz, " + texel + "), dot(" + rowT + ".xyz, " + texel + "))";
            } else if (s.coord != None && s.unit != None) {
                offset = texels(s.coord) + " * (" + texel + (s.indMatrix < 8 ? ".x" : ".y") + " * " + rowS + ".w)";
            }
        }
        return base.empty() ? offset : offset.empty() ? base : base + " + " + offset;
    }

    /** Samples the texture of a stage and returns the variable with it. */
    std::string sample(const StageKey& s, const std::string& moved) {
        std::string at;
        if (!moved.empty()) {
            at = moved + " * " + texelSize(s.unit);
        }
        const std::string id = digit(s.unit) + "@" + (moved.empty() ? digit(s.coord) : at);
        const auto known = samples.find(id);
        if (known != samples.end()) {
            return known->second;
        }
        std::string call;
        if (!moved.empty()) {
            call = texture(s.unit, at);
        } else if (key.projective >> s.coord & 1) {
            coords |= 1u << s.coord;
            units |= 1u << s.unit;
            call = "tex2Dproj(s" + digit(s.unit) + ", i.t" + digit(s.coord) + ")";
        } else {
            call = texture(s.unit, coordinate(s.coord));
        }
        const std::string name = assign("half4", call);
        if (key.blackTexels >> s.unit & 1) {
            body += "    " + name + ".rgb /= max(" + name + ".a, 0.0625);\n";
        }
        samples[id] = name;
        return name;
    }

    static std::string swizzled(const std::string& name, uint8_t swap, bool rgb, bool isColor) {
        if (rgb) {
            return name + "." + Swizzle[swap & 3] + Swizzle[swap >> 2 & 3] + Swizzle[swap >> 4 & 3];
        }
        const char c = Swizzle[swap >> 6 & 3];
        return name + "." + (isColor ? std::string(3, c) : std::string(1, c));
    }

    Value textureValue(const StageKey& s, const std::string& texel, bool rgb, bool isColor) {
        return texel.empty() ? Value::scalar(1, isColor) : Value{swizzled(texel, s.textureSwap, rgb, isColor)};
    }

    Value rasterValue(const StageKey& s, bool rgb, bool isColor) {
        if (s.bump != 0) {
            if (s.indirect == None || s.indAlpha == 0) {
                return Value::scalar(0, isColor);
            }
            static constexpr float Steps[4] = {8, 32, 16, 8};  // the bits that the format leaves
            const float step = Steps[s.indFormat & 3];
            const std::string part = indirectTexel(s.indirect) + "." + "xyz"[(s.indAlpha - 1) % 3];
            const float scale = s.bump == 2 ? 1 / 248.0f : 1 / 255.0f;
            const std::string v = "(floor(" + part + " * " + number(1 / step) + ") * " + number(step * scale) + ")";
            return {isColor ? "half3(" + v + "," + v + "," + v + ")" : v};
        }
        if (s.channel == None) {
            return Value::scalar(0, isColor);
        }
        channels |= 1u << s.channel;
        return {swizzled("i.c" + digit(s.channel), s.rasterSwap, rgb, isColor)};
    }

    Value konst(uint8_t select, bool isColor) {
        if (select < 8) {
            return Value::scalar(float(8 - select) / 8, isColor);
        }
        if (select >= 0x0C && select < 0x10) {
            return {shortValue(Uniform::Konst, select & 3, ".rgb", true)};
        }
        const char c = Swizzle[select >> 2 & 3];
        return {shortValue(Uniform::Konst, select & 3, "." + (isColor ? std::string(3, c) : std::string(1, c)), isColor)};
    }

    static Value spread(const Value& a) {
        return a.constant ? Value::scalar(a.low, true) :
                            Value{"half3(" + a.text + "," + a.text + "," + a.text + ")", a.low, a.high, false};
    }

    Value colorArg(uint8_t arg, const StageKey& s, const std::string& texel) {
        if (arg < 8) {
            return arg % 2 == 0 ? reg(arg / 2u, true) : spread(reg(arg / 2u, false));
        }
        switch (arg) {
        case ColorTexC:
            return textureValue(s, texel, true, true);
        case ColorTexA:
            return textureValue(s, texel, false, true);
        case ColorRasC:
            return rasterValue(s, true, true);
        case ColorRasA:
            return rasterValue(s, false, true);
        case ColorOne:
            return Value::scalar(1, true);
        case ColorHalf:
            return Value::scalar(0.5f, true);
        case ColorKonst:
            return konst(s.konstColor, true);
        default:
            return Value::scalar(0, true);
        }
    }
    Value alphaArg(uint8_t arg, const StageKey& s, const std::string& texel) {
        if (arg < 4) {
            return reg(arg, false);
        }
        switch (arg) {
        case AlphaTexA:
            return textureValue(s, texel, false, false);
        case AlphaRasA:
            return rasterValue(s, false, false);
        case AlphaKonst:
            return konst(s.konstAlpha, false);
        default:
            return Value::scalar(0, false);
        }
    }

    /** a, b and c are read as 8 bits without a sign: larger values wrap around. */
    Value wrapped(Value v, bool isColor) {
        if (v.low >= 0 && v.high <= 1) {
            return v;
        }
        if (v.constant) {
            return Value::scalar(float(int(std::lround(v.low * 255)) & 255) / 255.0f, isColor);
        }
        wraps = true;
        return {(isColor ? "wrap3(" : "wrap1(") + v.text + ")", 0, 1, false};
    }

    static Value multiply(const Value& a, const Value& b, bool isColor) {
        if (a.is(0) || b.is(0)) {
            return Value::scalar(0, isColor);
        }
        if (a.is(1)) {
            return b;
        }
        if (b.is(1)) {
            return a;
        }
        return {"(" + a.text + " * " + b.text + ")", a.low * b.low, a.high * b.high, false};
    }

    static Value mix(const Value& a, const Value& b, const Value& c, bool isColor) {
        if (c.is(0) || a.text == b.text) {
            return a;
        }
        if (c.is(1)) {
            return b;
        }
        if (a.is(0)) {
            return multiply(b, c, isColor);
        }
        if (b.is(0)) {
            return multiply(a, {"(" + Value::scalar(1, isColor).text + " - " + c.text + ")", 0, 1, false}, isColor);
        }
        return {"lerp(" + a.text + ", " + b.text + ", " + c.text + ")", std::min(a.low, b.low), std::max(a.high, b.high), false};
    }

    struct Operation {
        uint8_t op, bias, scale, clamp;
    };

    Value combine(const Operation& op, const Value& a, const Value& b, const Value& c, const Value& d,
                  const Value& wideA, const Value& wideB, bool isColor) {
        Value v;
        if (op.op >= CompareR8) {
            v = compare(op.op, a, b, c, d, wideA, wideB, isColor);
        } else {
            v = mix(a, b, c, isColor);
            if (op.op == 1) {
                v = v.is(0) ? d : Value{"(" + d.text + " - " + v.text + ")", d.low - v.high, d.high - v.low, false};
            } else if (!d.is(0)) {
                v = v.is(0) ? d : Value{"(" + v.text + " + " + d.text + ")", v.low + d.low, v.high + d.high, false};
            }
            const float bias = op.bias == 1 ? 0.5f : op.bias == 2 ? -0.5f : 0.0f;
            if (bias != 0) {
                v = {"(" + v.text + " + " + Value::scalar(bias, isColor).text + ")", v.low + bias, v.high + bias, false};
            }
            const float scale = op.scale == 1 ? 2.0f : op.scale == 2 ? 4.0f : op.scale == 3 ? 0.5f : 1.0f;
            if (scale != 1 && !v.is(0)) {
                v = {"(" + v.text + " * " + number(scale) + ")", v.low * scale, v.high * scale, false};
            }
        }
        const float low = op.clamp ? 0.0f : -4.0f, high = op.clamp ? 1.0f : 4.0f;
        if (v.low < low || v.high > high) {
            v.text = op.clamp ? "saturate(" + v.text + ")" : "clamp(" + v.text + ", " + number(low) + ", " + number(high) + ")";
            v.low = std::max(v.low, low);
            v.high = std::min(v.high, high);
        }
        return v;
    }

    /** d + (a > b ? c : 0). R8, GR16 and BGR24 look at the colours, also for the alpha. */
    Value compare(uint8_t op, const Value& a, const Value& b, const Value& c, const Value& d, const Value& colorA,
                  const Value& colorB, bool isColor) {
        const bool equal = op % 2 != 0;
        const std::string half = number(0.5f / 255);
        const auto test = [&](const std::string& x, const std::string& y) {
            return equal ? "abs(" + x + " - " + y + ") < " + half : x + " > " + y + " + " + half;
        };
        const Value sum{"", d.low, d.high + c.high, false};
        const auto single = [&](const std::string& condition) {
            Value v = sum;
            v.text = "(" + d.text + " + ((" + condition + ") ? " + c.text + " : " + Value::scalar(0, isColor).text + "))";
            return v;
        };
        if (op < CompareGR16) {
            return single(test(colorA.text + ".r", colorB.text + ".r"));
        }
        if (op < CompareRGB8) {
            const auto whole = [&](const Value& v) {
                const std::string bytes = assign("float3", "floor(" + v.text + " * 255.0 + 0.5)");
                return op < CompareBGR24 ? "dot(" + bytes + ".xy, float2(1.0,256.0))" :
                                           "dot(" + bytes + ", float3(1.0,256.0,65536.0))";
            };
            return single(whole(colorA) + (equal ? " == " : " > ") + whole(colorB));
        }
        if (!isColor) {
            return single(test(a.text, b.text));
        }
        std::string mask = "half3(";
        for (const char* component : {".r", ".g", ".b"}) {
            mask += std::string(component[1] == 'r' ? "" : ", ") + "(" + test(a.text + component, b.text + component) + ") ? 1.0 : 0.0";
        }
        Value v = sum;
        v.text = "(" + d.text + " + " + c.text + " * " + mask + "))";
        return v;
    }

    static bool reads(const StageKey& s, uint8_t colorValue, uint8_t alphaValue) {
        return std::count(s.colorArg.begin(), s.colorArg.end(), colorValue) != 0 ||
               std::count(s.alphaArg.begin(), s.alphaArg.end(), alphaValue) != 0;
    }

    void stage(const StageKey& s) {
        const bool samples = s.unit != None && (reads(s, ColorTexC, AlphaTexA) || reads(s, ColorTexA, AlphaTexA));
        const bool moves = s.indMatrix != 0 || s.indWrapS != 0 || s.indWrapT != 0 || s.indPrevious != 0;
        std::string moved;
        if (moves) {
            moved = movedTexels(s);
            if (usesPrevious && !moved.empty()) {
                body += std::string("    moved ") + (s.indPrevious != 0 ? "+= " : "= ") + moved + ";\n";
                moved = "moved";
                this->samples.clear();  // "moved" means something else from here on
            } else if (!moved.empty()) {
                moved = "(" + moved + ")";
            }
        }
        const std::string texel = samples ? sample(s, moved) : "";

        const Value cd = colorArg(s.colorArg[3], s, texel), ad = alphaArg(s.alphaArg[3], s, texel);
        std::array<Value, 3> c, a;
        for (size_t i = 0; i < 3; i++) {
            c[i] = wrapped(colorArg(s.colorArg[i], s, texel), true);
            a[i] = wrapped(alphaArg(s.alphaArg[i], s, texel), false);
        }
        Value rgb = combine({s.colorOp, s.colorBias, s.colorScale, s.colorClamp}, c[0], c[1], c[2], cd, c[0], c[1], true);
        Value one = combine({s.alphaOp, s.alphaBias, s.alphaScale, s.alphaClamp}, a[0], a[1], a[2], ad, c[0], c[1], false);
        if (!rgb.constant) {
            rgb.text = assign("half3", rgb.text);
        }
        if (!one.constant) {
            one.text = assign("half", one.text);
        }
        color[s.colorReg & 3] = rgb;
        alpha[s.alphaReg & 3] = one;
    }

    /** The condition for the pixel to vanish, or nothing. */
    std::string alphaTest(const std::string& a) {
        enum { Never, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual, Always };
        const auto passes = [&](uint32_t i) -> std::string {
            const auto limit = [&](bool above) {
                return uniformValue(Uniform::AlphaReference, 0) + "." + "xyzw"[2 * i + (above ? 1 : 0)];
            };
            const bool zero = key.alphaClass[i] == 0, full = key.alphaClass[i] == 1;
            switch (key.alphaCompare[i]) {
            case Never:
                return "false";
            case Less:
                return zero ? "false" : "(" + a + " < " + limit(false) + ")";
            case Equal:
                return "(" + a + " >= " + limit(false) + " && " + a + " < " + limit(true) + ")";
            case LessEqual:
                return full ? "true" : "(" + a + " < " + limit(true) + ")";
            case Greater:
                return full ? "false" : "(" + a + " >= " + limit(true) + ")";
            case NotEqual:
                return "(" + a + " < " + limit(false) + " || " + a + " >= " + limit(true) + ")";
            case GreaterEqual:
                return zero ? "true" : "(" + a + " >= " + limit(false) + ")";
            default:
                return "true";
            }
        };
        const std::string x = passes(0), y = passes(1);
        const bool constantX = x == "true" || x == "false", constantY = y == "true" || y == "false";
        const auto negate = [](const std::string& v) { return v == "true" ? "" : v == "false" ? "true" : "!" + v; };
        switch (key.alphaOp) {
        case 0:  // and
            return x == "false" || y == "false" ? "true" : x == "true" ? negate(y) : y == "true" ? negate(x) :
                   "!(" + x + " && " + y + ")";
        case 1:  // or
            return x == "true" || y == "true" ? "" : x == "false" ? negate(y) : y == "false" ? negate(x) :
                   "!(" + x + " || " + y + ")";
        default: {  // exclusive or, and its opposite
            const bool opposite = key.alphaOp == 3;
            if (constantX && constantY) {
                return (x != y) != opposite ? "" : "true";
            }
            return "(" + x + (opposite ? " != " : " == ") + y + ")";
        }
        }
    }

    ShaderText write() {
        if (usesPrevious) {
            body += "    float2 moved = float2(0.0,0.0);\n";
        }
        for (uint32_t i = 0; i < key.stages; i++) {
            stage(key.stage[i]);
        }
        const StageKey& last = key.stage[key.stages - 1u];
        Value rgb = wrapped(reg(last.colorReg & 3, true), true), a = wrapped(reg(last.alphaReg & 3, false), false);
        if (!a.constant && a.text.find('(') != std::string::npos) {
            a.text = assign("half", a.text);
        }
        if (const std::string fails = alphaTest(a.text); !fails.empty()) {
            body += fails == "true" ? "    discard;\n" : "    if (" + fails + ") { discard; }\n";
        }
        if (key.fog != 0) {
            body += "    half f = saturate(i.f.x);\n";
            switch (key.fog) {
            case 4:
                body += "    f = 1.0 - exp2(-8.0 * f);\n";
                break;
            case 5:
                body += "    f = 1.0 - exp2(-8.0 * f * f);\n";
                break;
            case 6:
                body += "    f = exp2(-8.0 * (1.0 - f));\n";
                break;
            case 7:
                body += "    f = 1.0 - f;\n    f = exp2(-8.0 * f * f);\n";
                break;
            default:
                break;
            }
            rgb.text = "lerp(" + rgb.text + ", " + shortValue(Uniform::FogColor, 0, ".rgb", true) + ", f)";
        }
        const std::string out = key.constantAlpha != 0 ? uniformValue(Uniform::ConstantAlpha, 0) + ".x" : a.text;
        return text("half4(" + rgb.text + ", " + out + ")");
    }

    ShaderText text(const std::string& result) {
        std::vector<Interpolator> inputs;
        for (uint32_t i = 0; i < 2; i++) {
            if (channels >> i & 1) {
                inputs.push_back({"half4", "c" + digit(i), "COLOR" + digit(i)});
            }
        }
        for (uint32_t i = 0; i < MaxCoords; i++) {
            if (coords >> i & 1) {
                inputs.push_back({key.projective >> i & 1 ? "float3" : "float2", "t" + digit(i), "TEXCOORD" + digit(i)});
            }
        }
        if (key.fog != 0) {
            inputs.push_back({"float2", "f", "TEXCOORD" + digit(key.fogCoord)});
        }

        ShaderText out;
        std::string helpers;
        if (wraps) {
            helpers = "half wrap1(half v) { return frac(v * 0.99609375) * 1.0039216; }\n"
                      "half3 wrap3(half3 v) { return frac(v * 0.99609375) * 1.0039216; }\n";
        }
        std::string fields, plain, varyings, copies, arguments, globals;
        for (const Interpolator& i : inputs) {
            fields += "    " + i.type + " " + i.name + " : " + i.semantic + ";\n";
            plain += "    " + i.type + " " + i.name + ";\n";
            varyings += "in " + i.type + " x_" + i.name + ";\n";
            copies += "    i." + i.name + " = x_" + i.name + ";\n";
        }
        if (!inputs.empty()) {
            arguments = "In i";
        }
        const auto argument = [&](const std::string& a) { arguments += (arguments.empty() ? "" : ",\n    ") + a; };
        for (const UniformUse& u : uniforms.uses) {
            argument("uniform " + declare(u));
            globals += "uniform " + declare(u) + ";\n";
        }
        for (uint32_t s = 0; s < MaxUnits; s++) {
            if (units >> s & 1) {
                argument("uniform sampler2D s" + digit(s) + " : TEXUNIT" + digit(s));
                globals += "uniform sampler2D s" + digit(s) + ";\n";
            }
        }
        out.cg = helpers + (inputs.empty() ? "" : "struct In {\n" + fields + "};\n") + "half4 main(" + arguments +
                 ") : COLOR\n{\n" + body + "    return " + result + ";\n}\n";
        out.glsl = std::string(GlslPrelude) + helpers + globals + varyings + "out vec4 outColor;\n" +
                   (inputs.empty() ? "" : "struct In {\n" + plain + "};\n") + "void main()\n{\n" +
                   (inputs.empty() ? "" : "    In i;\n" + copies) + body + "    outColor = " + result + ";\n}\n";
        out.uniforms = uniforms.uses;
        return out;
    }
};

// ---------------------------------------------------------------------------------------------
// Vertex program

enum : uint8_t { SourcePosition, SourceNormal, SourceBinormal, SourceTangent, SourceUv0, SourceColor0 = 19, SourceColor1 };
enum : uint8_t { DiffuseNone, DiffuseSigned, DiffuseClamped };
enum : uint8_t { AttenuationSpecular, AttenuationSpot, AttenuationNone };

struct VertexWriter {
    const VertexKey& key;
    UniformList uniforms;
    std::vector<VertexInput> inputs;
    std::vector<Interpolator> outputs;
    std::string body;
    std::map<std::string, std::string> shared;  // expression -> variable
    bool hasView = false, hasNormal = false;

    explicit VertexWriter(const VertexKey& k) : key(k) {}

    std::string input(const char* type, const char* name, const char* semantic) {
        if (std::none_of(inputs.begin(), inputs.end(), [&](const VertexInput& i) { return i.name == name; })) {
            inputs.push_back({type, name, semantic});
        }
        return name;
    }

    std::string assign(const char* type, const std::string& expression) {
        std::string& name = shared[expression];
        if (name.empty()) {
            name = "v" + digit(uint32_t(shared.size()));
            body += std::string("    ") + type + " " + name + " = " + expression + ";\n";
        }
        return name;
    }

    /** Three rows of a matrix times a vector. */
    std::string rows(const std::string& matrix, const std::string& first, const std::string& vector, int count, const char* part = "") {
        std::string text = "float" + digit(uint32_t(count)) + "(";
        for (int r = 0; r < count; r++) {
            const std::string at = first.empty() ? digit(uint32_t(r)) : r == 0 ? first : first + " + " + digit(uint32_t(r));
            text += (r == 0 ? "" : ", ") + ("dot(" + matrix + "[" + at + "]" + part + ", " + vector + ")");
        }
        return text + ")";
    }

    std::string matrixRow() {
        input("float4", "matrices", "BLENDINDICES");
        return assign("int", "int(matrices.x)");
    }

    /** The position in view space, as a float4. */
    std::string view() {
        if (!hasView) {
            const std::string m = key.palette != 0 ? rows(uniforms.add(Uniform::Palette, 0, 30), matrixRow(), "p", 3) :
                                                     rows(uniforms.add(Uniform::Model, 0, 3), "", "p", 3);
            body += "    float4 q = float4(" + m + ", 1.0);\n";
            hasView = true;
        }
        return "q";
    }

    std::string normalInput() {
        return key.normal != 0 ? input("float3", "normal", "NORMAL") : "float3(1.0,0.0,0.0)";
    }

    std::string viewNormal() {
        if (!hasNormal) {
            const std::string m =
                key.palette != 0 ? rows(uniforms.add(Uniform::NormalPalette, 0, 30), matrixRow(), normalInput(), 3, ".xyz") :
                                   rows(uniforms.add(Uniform::Normal, 0, 3), "", normalInput(), 3, ".xyz");
            body += "    float3 n = " + m + ";\n    n = n * rsqrt(max(dot(n, n), 1e-20));\n";
            hasNormal = true;
        }
        return "n";
    }

    std::string vertexColor(uint32_t channel) {
        if ((channel == 0 ? key.color0 : key.color1) == 0) {
            return "float4(0.0,0.0,0.0,0.0)";
        }
        return channel == 0 ? input("float4", "color0", "COLOR0") : input("float4", "color1", "COLOR1");
    }

    std::string light(uint32_t group, uint32_t row) {
        return uniforms.row(Uniform::Light, LightRows * group + row, LightRows * key.lightGroups);
    }

    /** A dot product with a row for each of its three numbers, for four lights at once. */
    std::string dots(uint32_t group, uint32_t row, const std::string& x, const std::string& y, const std::string& z) {
        return "(" + light(group, row) + " * " + x + " + " + light(group, row + 1) + " * " + y + " + " + light(group, row + 2) + " * " + z + ")";
    }

    /** Factors for the powers 0 to 2 of `value`, for four lights at once. */
    std::string powers(uint32_t group, uint32_t row, const std::string& value) {
        return "(" + light(group, row) + " + " + value + " * (" + light(group, row + 1) + " + " + value + " * " + light(group, row + 2) + "))";
    }

    /** What the four lights of a group add before their colours. */
    std::string lightFactors(const ChannelKey& c, uint32_t group) {
        static const std::string Zero = "float4(0.0,0.0,0.0,0.0)", Tiny = "float4(1e-6,1e-6,1e-6,1e-6)";
        const auto towards = [&](uint32_t axis) {
            // Both can add a uniform. In one expression each compiler would choose which one comes first, and the texts
            // that a PC writes for the package would not be those of the console.
            const std::string place = light(group, LightPosition + axis);
            return assign("float4", place + " - " + view() + "." + "xyz"[axis]);
        };
        const std::string x = towards(0), y = towards(1), z = towards(2);
        const std::string square = assign("float4", "max(" + x + " * " + x + " + " + y + " * " + y + " + " + z + " * " + z +
                                                        ", float4(1e-20,1e-20,1e-20,1e-20))");
        const std::string inverse = assign("float4", "rsqrt(" + square + ")");  // of the distance
        const auto facing = [&] {
            const std::string n = viewNormal();
            return assign("float4", "(" + x + " * " + n + ".x + " + y + " * " + n + ".y + " + z + " * " + n + ".z) * " + inverse);
        };
        std::string attenuation;
        if (c.attenuation == AttenuationSpot) {
            const std::string cosine = assign("float4", "max(" + dots(group, LightDirection, x, y, z) + " * " + inverse + ", " + Zero + ")");
            const std::string distance = assign("float4", square + " * " + inverse);
            attenuation = assign("float4", "max(" + powers(group, LightAngle, cosine) + ", " + Zero + ") / max(" +
                                               powers(group, LightDistance, distance) + ", " + Tiny + ")");
        } else if (c.attenuation == AttenuationSpecular) {
            const std::string n = viewNormal();
            const std::string shine = assign("float4", "max(" + dots(group, LightDirection, n + ".x", n + ".y", n + ".z") + ", " + Zero +
                                                           ") * step(" + Zero + ", " + facing() + ")");
            std::string falloff = powers(group, LightDistance, shine);
            if (c.diffuse != DiffuseNone) {
                const std::string a = light(group, LightDistance), b = light(group, LightDistance + 1), d = light(group, LightDistance + 2);
                falloff += " * rsqrt(max(" + a + " * " + a + " + " + b + " * " + b + " + " + d + " * " + d + ", " + Tiny + "))";
            }
            // The divisor can be zero. The hardware then gives a large number, which the sum clamps.
            attenuation = assign("float4", "max(" + powers(group, LightAngle, shine) + ", " + Zero + ") / max(" + falloff + ", " + Tiny + ")");
        }
        std::string diffuse;
        if (c.diffuse != DiffuseNone) {
            diffuse = facing();
            if (c.diffuse == DiffuseClamped) {
                diffuse = assign("float4", "max(" + diffuse + ", " + Zero + ")");
            }
        }
        if (attenuation.empty() && diffuse.empty()) {
            return "float4(1.0,1.0,1.0,1.0)";
        }
        return attenuation.empty() ? diffuse : diffuse.empty() ? attenuation : assign("float4", attenuation + " * " + diffuse);
    }

    /** The colour or the alpha of a channel. */
    std::string channel(uint32_t index, bool alpha) {
        const ChannelKey& c = key.channel[index + (alpha ? 2 : 0)];
        const char* part = alpha ? ".a" : ".rgb";
        const std::string material =
            (c.vertexMaterial != 0 ? vertexColor(index) : uniforms.row(Uniform::Material, index, 2)) + part;
        if (c.lit == 0) {
            return material;
        }
        const std::string sum = (alpha ? "a" : "l") + digit(index);
        const std::string ambient = (c.vertexAmbient != 0 ? vertexColor(index) : uniforms.row(Uniform::Ambient, index, 2)) + part;
        std::string lines = std::string("    ") + (alpha ? "float " : "float3 ") + sum + " = " + ambient + ";\n";
        for (uint32_t group = 0; c.shines != 0 && group < key.lightGroups; group++) {
            const std::string factors = lightFactors(c, group);  // may add lines of its own to the body first
            const auto part = [&](uint32_t component) {
                return "dot(" + factors + ", " +
                       uniforms.row(Uniform::LightColor, LightColorRows * group + 4 * index + component, LightColorRows * key.lightGroups) + ")";
            };
            lines += "    " + sum + " += " + (alpha ? part(3) : "float3(" + part(0) + ", " + part(1) + ", " + part(2) + ")") + ";\n";
        }
        body += lines;
        return material + " * saturate(" + sum + ")";
    }

    void coordinate(uint32_t index, uint32_t& picked) {
        const CoordKey& c = key.coord[index];
        const std::string name = "t" + digit(index);
        const int parts = c.projective != 0 ? 3 : 2;
        outputs.push_back({parts == 3 ? "float3" : "float2", name, "TEXCOORD" + digit(index)});
        std::string source;
        if (c.source >= SourceUv0 && c.source < SourceUv0 + 8) {
            const uint32_t uv = c.source - SourceUv0;
            source = key.uvs >> uv & 1 ?
                         "float4(" + input("float2", AttributeNames[6 + uv], ("TEXCOORD" + digit(uv)).c_str()) + ", 1.0, 1.0)" :
                         "float4(0.0,0.0,1.0,1.0)";
        } else if (c.source == SourcePosition) {
            source = "p";
        } else if (c.source == SourceNormal) {
            source = "float4(" + normalInput() + ", 1.0)";
        } else if (c.source == SourceBinormal || c.source == SourceTangent) {
            const bool binormal = c.source == SourceBinormal;
            source = key.normal == 2 ? "float4(" + input("float3", binormal ? "binormal" : "tangent", binormal ? "BINORMAL" : "TANGENT") + ", 1.0)" :
                                       "float4(0.0,0.0,0.0,1.0)";
        } else {
            // Red and green of the lit channel
            const uint32_t channel = c.source == SourceColor1 ? 1 : 0;
            source = "float4(o.c" + digit(channel) + ".xy, 1.0, 1.0)";
            if ((key.channels >> channel & 1) == 0) {
                source = "float4(d" + digit(channel) + ".xy, 1.0, 1.0)";
            }
        }
        const std::string s = c.matrix != 0 ? assign("float4", source) : source;
        std::string value;
        const std::string first = digit(3 * index);
        if (c.matrix == 0) {
            value = s + (parts == 3 || c.normalize != 0 ? ".xyz" : ".xy");
        } else if (c.matrix == 1) {
            value = rows(uniforms.add(Uniform::TextureMatrix, 0, uint8_t(3 * key.coords)), first, s, c.normalize != 0 ? 3 : parts);
        } else {
            input("float4", "matrices", "BLENDINDICES");
            const std::string row = assign("int", std::string("int(matrices.") + "yzww"[picked++ & 3] + ")");
            value = rows(uniforms.add(Uniform::TexturePalette, 0, 30), row, s, c.normalize != 0 ? 3 : parts);
        }
        if (c.normalize != 0) {
            const std::string unit = assign("float4", "float4(normalize(" + value + "), 1.0)");
            value = rows(uniforms.add(Uniform::PostMatrix, 0, uint8_t(3 * key.coords)), first, unit, parts);
        }
        body += "    o." + name + " = " + value + ";\n";
    }

    ShaderText write() {
        input("float3", "position", "POSITION");
        body = "    float4 p = float4(position, 1.0);\n";
        if (key.palette != 0) {
            view();
            body += "    o.pos = " + rows(uniforms.add(Uniform::Projection, 0, 4), "", "q", 4) + ";\n";
        } else {
            body += "    o.pos = " + rows(uniforms.add(Uniform::Mvp, 0, 4), "", "p", 4) + ";\n";
        }
        for (uint32_t i = 0; i < 2; i++) {
            const bool inner = key.innerChannels >> i & 1;
            if ((key.channels >> i & 1) != 0 || inner) {
                const std::string rgb = channel(i, false), a = channel(i, true);
                const std::string value = "float4(" + rgb + ", " + a + ")";
                if (key.channels >> i & 1) {
                    outputs.push_back({"float4", "c" + digit(i), "COLOR" + digit(i)});
                    body += "    o.c" + digit(i) + " = " + value + ";\n";
                } else {
                    body += "    float4 d" + digit(i) + " = " + value + ";\n";
                }
            }
        }
        uint32_t picked = 0;
        for (uint32_t i = 0; i < key.coords; i++) {
            coordinate(i, picked);
        }
        if (key.fog != 0) {
            // a / (b - depth) is a function of w alone, and nearly a line. The limits come per pixel.
            outputs.push_back({"float2", "f", "TEXCOORD" + digit(key.fogCoord)});
            const std::string u = uniforms.add(Uniform::VertexFog, 0, 1) + "[0]";
            body += key.fog == 1 ? "    o.f = float2(" + u + ".x * o.pos.w / (" + u + ".y * o.pos.w + " + u + ".z) - " + u + ".w, 0.0);\n" :
                                   "    o.f = float2(" + u + ".x * (o.pos.z / o.pos.w) + " + u + ".y, 0.0);\n";
        }
        return text();
    }

    ShaderText text() {
        ShaderText out;
        std::string fields = "    float4 pos : POSITION;\n", plain = "    float4 pos;\n", varyings, copies;
        for (const Interpolator& o : outputs) {
            fields += "    " + o.type + " " + o.name + " : " + o.semantic + ";\n";
            plain += "    " + o.type + " " + o.name + ";\n";
            varyings += "out " + o.type + " x_" + o.name + ";\n";
            copies += "    x_" + o.name + " = o." + o.name + ";\n";
        }
        std::string arguments, attributes, globals;
        for (const VertexInput& v : inputs) {
            arguments += (arguments.empty() ? "\n    " : ",\n    ") + v.type + " " + v.name + " : " + v.semantic;
            attributes += "in " + v.type + " " + v.name + ";\n";
        }
        for (const UniformUse& u : uniforms.uses) {
            arguments += ",\n    uniform " + declare(u);
            globals += "uniform " + declare(u) + ";\n";
        }
        out.cg = "struct Out {\n" + fields + "};\nOut main(" + arguments + ")\n{\n    Out o;\n" + body + "    return o;\n}\n";
        out.glsl = std::string(GlslPrelude) + globals + attributes + varyings + "struct Out {\n" + plain +
                   "};\nvoid main()\n{\n    Out o;\n" + body + copies + "    gl_Position = o.pos;\n}\n";
        out.uniforms = uniforms.uses;
        return out;
    }
};

}  // namespace

std::string uniform_name(const UniformUse& use) {
    static constexpr const char* Names[] = {
        "uMvp", "uProjection", "uModel", "uNormal", "uPalette", "uNormalPalette", "uTexturePalette", "uTexMtx", "uPostMtx",
        "uMaterial", "uAmbient", "uLight", "uLightColor", "uFog", "uReg", "uKonst", "uAlphaRef", "uFogColor", "uIndMtx", "uCoordScale",
        "uTexelSize", "uAlpha",
    };
    std::string name = Names[size_t(use.uniform)];
    if (use.uniform == Uniform::Register || use.uniform == Uniform::Konst) {
        name += digit(use.index);
    }
    return name;
}

ShaderText write_fragment_shader(const FragmentKey& key) {
    return FragmentWriter(key).write();
}

ShaderText write_vertex_shader(const VertexKey& key) {
    return VertexWriter(key).write();
}

}  // namespace vita::gx
