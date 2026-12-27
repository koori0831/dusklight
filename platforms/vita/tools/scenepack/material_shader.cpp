#include "material_shader.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>

namespace scenepack {

using namespace dusk::vita;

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

constexpr const char* Swizzle = "rgba";

/** GXTevColorArg: 0-7 are PREV, C0, C1, C2 with colour and alpha in turn. */
enum : uint8_t { ColorTexC = 8, ColorTexA, ColorRasC, ColorRasA, ColorOne, ColorHalf, ColorKonst, ColorZero };
enum : uint8_t { AlphaTexA = 4, AlphaRasA, AlphaKonst, AlphaZero };

struct Builder {
    const ShaderRequest& request;
    const Material& material;
    MaterialShader out;
    std::string body;
    std::array<Value, 4> color, alpha;
    MaterialSlots slots;
    std::map<std::string, std::string> samples;  // unit and coordinate -> variable
    std::map<std::string, int> sampledMap;       // variable -> texture map
    std::set<int> coords;             // used texture coordinates
    bool usesColor = false, usesFog = false;
    int variable = 0;

    explicit Builder(const ShaderRequest& r) : request(r), material(r.material), slots(materialSlots(r.material)) {
        for (size_t i = 0; i < 4; i++) {
            const auto& reg = material.tevColor[i];
            color[i] = initial(reg[0], reg[1], reg[2], request.dynamic.reg[i], "uReg[" + std::to_string(i) + "].rgb");
            alpha[i] = initialScalar(reg[3], request.dynamic.reg[i], "uReg[" + std::to_string(i) + "].a");
        }
    }

    static Value initial(int r, int g, int b, bool dynamic, const std::string& name) {
        if (!dynamic && r == g && g == b && (r == 0 || r == 255)) {
            return Value::scalar(r / 255.0f, true);
        }
        const auto [low, high] = std::minmax({r, g, b});
        return {name, dynamic ? 0 : std::min(0.0f, low / 255.0f), dynamic ? 1 : std::max(1.0f, high / 255.0f), false};
    }
    static Value initialScalar(int a, bool dynamic, const std::string& name) {
        if (!dynamic && (a == 0 || a == 255)) {
            return Value::scalar(a / 255.0f, false);
        }
        return {name, dynamic ? 0 : std::min(0.0f, a / 255.0f), dynamic ? 1 : std::max(1.0f, a / 255.0f), false};
    }

    Value konst(uint8_t select, bool isColor) {
        static constexpr float Steps[8] = {1, 7 / 8.f, 3 / 4.f, 5 / 8.f, 1 / 2.f, 3 / 8.f, 1 / 4.f, 1 / 8.f};
        if (select < 8) {
            return Value::scalar(Steps[select], isColor);
        }
        if (isColor && select >= 0x0C && select <= 0x0F) {
            const size_t k = select - 0x0Cu;
            const auto& c = material.konst[k];
            return initial(c[0], c[1], c[2], request.dynamic.konst[k], "uKonst[" + std::to_string(k) + "].rgb");
        }
        if (select < 0x10 || select > 0x1F) {
            throw Error("unknown konst selection");
        }
        const size_t k = select & 3, channel = (select >> 2) & 3;
        const std::string name = "uKonst[" + std::to_string(k) + "]." + Swizzle[channel];
        Value v = initialScalar(material.konst[k][channel], request.dynamic.konst[k], name);
        if (isColor) {
            v = v.constant ? Value::scalar(v.low, true) : Value{name + name.substr(name.size() - 1) + name.substr(name.size() - 1), v.low, v.high, false};
        }
        return v;
    }

    std::string assign(const char* type, const std::string& expression) {
        const std::string name = "v" + std::to_string(variable++);
        body += std::string("    ") + type + " " + name + " = " + expression + ";\n";
        return name;
    }

    std::string coordinate(uint8_t coord) {
        if (coord >= material.texGens.size()) {
            throw Error("texture coordinate without a texgen");
        }
        coords.insert(coord);
        return "i.t" + std::to_string(coord);
    }

    bool projective(uint8_t coord) const {
        const TexGen& gen = material.texGens[coord];
        if (gen.type != 0 || gen.matrix == 60) {
            return false;
        }
        const auto& info = material.texMtx.at((gen.matrix - 30u) / 3);
        if (!info) {
            return false;
        }
        const auto m = textureMatrix(*info);
        return !(m[2][0] == 0 && m[2][1] == 0 && m[2][2] == 0 && m[2][3] == 1);
    }

    int sampler(uint8_t map) {
        if (map >= 8 || material.textures[map] < 0) {
            throw Error("TEV stage samples a missing texture");
        }
        const auto it = std::find(slots.textureMaps.begin(), slots.textureMaps.end(), int(map));
        return int(it - slots.textureMaps.begin());
    }

    std::string uvOf(uint8_t coord) {
        const std::string uv = coordinate(coord);
        return projective(coord) ? "(" + uv + ".xy / " + uv + ".z)" : uv + ".xy";
    }

    /** Samples the texture of a stage and returns the variable with it. */
    std::string sample(const TevStage& stage) {
        std::string uv = uvOf(stage.texCoord);
        if (!material.indStages.empty() && stage.indMatrix != 0) {
            uv = indirect(stage, uv);
        }
        const int unit = sampler(stage.texMap);
        const std::string key = std::to_string(unit) + "@" + uv;
        const auto it = samples.find(key);
        if (it != samples.end()) {
            return it->second;
        }
        std::string name = assign("half4", "tex2D(s" + std::to_string(unit) + ", " + uv + ")");
        if (request.textures[stage.texMap].punchThrough) {
            body += "    " + name + ".rgb /= max(" + name + ".a, 0.0625);\n";
        }
        samples[key] = name;
        sampledMap[name] = stage.texMap;
        return name;
    }

    std::string indirect(const TevStage& stage, const std::string& uv) {
        if (stage.indStage >= material.indStages.size() || stage.indMatrix > 3 || stage.indFormat != 0 ||
            stage.indWrapS != 0 || stage.indWrapT != 0 || stage.indPrevious != 0) {
            throw Error("this kind of indirect texture is not written yet");
        }
        const IndTexStage& ind = material.indStages[stage.indStage];
        const int unit = sampler(ind.map);
        std::string at = uvOf(ind.coord);
        if (ind.scaleS != 0 || ind.scaleT != 0) {
            at = "(" + at + " * float2(" + number(std::ldexp(1.0f, -ind.scaleS)) + "," +
                 number(std::ldexp(1.0f, -ind.scaleT)) + "))";
        }
        out.alphaRead[ind.map] = true;
        const std::string texel = assign("float4", "float4(tex2D(s" + std::to_string(unit) + ", " + at + ").abg, 1.0)");
        return assign("float2", uv + " + float2(dot(uIndMtx[0], " + texel + "), dot(uIndMtx[1], " + texel + "))");
    }

    Value textureColor(const TevStage& s) {
        if (s.texMap == 0xFF) {
            return Value::scalar(1, true);
        }
        std::string swizzle = ".";
        for (int i = 0; i < 3; i++) {
            swizzle += Swizzle[s.texSwap[size_t(i)] & 3];
        }
        return {sample(s) + swizzle};
    }
    Value textureAlpha(const TevStage& s, bool isColor) {
        if (s.texMap == 0xFF) {
            return Value::scalar(1, isColor);
        }
        const char c = Swizzle[s.texSwap[3] & 3];
        if (c == 'a' && request.textures[s.texMap].opaque) {
            return Value::scalar(1, isColor);
        }
        return {sample(s) + "." + (isColor ? std::string(3, c) : std::string(1, c))};
    }
    Value rasterColor(const TevStage& s) {
        if (s.channel == 6 || s.channel == 0xFF) {
            return Value::scalar(0, true);
        }
        if (s.channel != 4 && s.channel != 0 && s.channel != 2) {
            throw Error("the second colour channel is not written yet");
        }
        usesColor = true;
        std::string swizzle = "i.color.";
        for (int i = 0; i < 3; i++) {
            swizzle += Swizzle[s.rasSwap[size_t(i)] & 3];
        }
        return {swizzle};
    }
    Value rasterAlpha(const TevStage& s, bool isColor) {
        if (s.channel == 6 || s.channel == 0xFF) {
            return Value::scalar(0, isColor);
        }
        const char c = Swizzle[s.rasSwap[3] & 3];
        if (c == 'a' && request.vertexAlphaIsOne) {
            return Value::scalar(1, isColor);
        }
        usesColor = true;
        return {std::string("i.color.") + (isColor ? std::string(3, c) : std::string(1, c))};
    }

    static Value spread(const Value& a) {
        if (a.constant) {
            return Value::scalar(a.low, true);
        }
        return {"half3(" + a.text + "," + a.text + "," + a.text + ")", a.low, a.high, false};
    }

    Value colorArg(uint8_t arg, const TevStage& s) {
        if (arg < 8) {
            return arg % 2 == 0 ? color[arg / 2] : spread(alpha[arg / 2]);
        }
        switch (arg) {
        case ColorTexC:
            return textureColor(s);
        case ColorTexA:
            return textureAlpha(s, true);
        case ColorRasC:
            return rasterColor(s);
        case ColorRasA:
            return rasterAlpha(s, true);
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
    Value alphaArg(uint8_t arg, const TevStage& s) {
        if (arg < 4) {
            return alpha[arg];
        }
        switch (arg) {
        case AlphaTexA:
            return textureAlpha(s, false);
        case AlphaRasA:
            return rasterAlpha(s, false);
        case AlphaKonst:
            return konst(s.konstAlpha, false);
        default:
            return Value::scalar(0, false);
        }
    }

    /** a, b and c are read as 8 bits without a sign: larger values wrap around. */
    static Value wrapped(Value v, bool isColor) {
        if (v.low >= 0 && v.high <= 1) {
            return v;
        }
        if (v.constant) {
            const int byte = int(std::lround(v.low * 255)) & 255;
            return Value::scalar(byte / 255.0f, isColor);
        }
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
        const Value one = Value::scalar(1, isColor);
        if (b.is(0)) {
            return multiply(a, {"(" + one.text + " - " + c.text + ")", 0, 1, false}, isColor);
        }
        return {"lerp(" + a.text + ", " + b.text + ", " + c.text + ")", std::min(a.low, b.low),
                std::max(a.high, b.high), false};
    }

    Value combine(const TevOp& op, const Value& a, const Value& b, const Value& c, const Value& d, bool isColor) {
        Value v;
        if (op.op >= 8) {
            v = compare(op, a, b, c, d, isColor);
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
            if (v.constant) {
                v = Value::scalar(std::clamp(v.low, low, high), isColor);
            } else {
                v.text = op.clamp ? "saturate(" + v.text + ")" :
                                    "clamp(" + v.text + ", " + number(low) + ", " + number(high) + ")";
                v.low = std::max(v.low, low);
                v.high = std::min(v.high, high);
            }
        }
        return v;
    }

    Value compare(const TevOp& op, const Value& a, const Value& b, const Value& c, const Value& d, bool isColor) {
        const bool equal = op.op % 2 != 0;
        const std::string half = number(0.5f / 255);
        const auto test = [&](const std::string& x, const std::string& y) {
            return equal ? "abs(" + x + " - " + y + ") < " + half : x + " > " + y + " + " + half;
        };
        if (op.op == 8 || op.op == 9) {
            if (!isColor) {
                throw Error("this TEV comparison is not written yet");
            }
            return {"(" + d.text + " + ((" + test(a.text + ".r", b.text + ".r") + ") ? " + c.text +
                        " : half3(0.0,0.0,0.0)))",
                    d.low, d.high + c.high, false};
        }
        if (op.op < 14) {
            throw Error("this TEV comparison is not written yet");
        }
        if (!isColor) {
            return {"(" + d.text + " + ((" + test(a.text, b.text) + ") ? " + c.text + " : 0.0))", d.low, d.high + c.high, false};
        }
        std::string mask = "half3(";
        for (const char* component : {".r", ".g", ".b"}) {
            mask += std::string(component[1] == 'r' ? "" : ", ") + "(" + test(a.text + component, b.text + component) + ") ? 1.0 : 0.0";
        }
        return {"(" + d.text + " + " + c.text + " * " + mask + "))", d.low, d.high + c.high, false};
    }

    void stage(const TevStage& s) {
        const Value ca = wrapped(colorArg(s.color.a, s), true), cb = wrapped(colorArg(s.color.b, s), true),
                    cc = wrapped(colorArg(s.color.c, s), true), cd = colorArg(s.color.d, s);
        const Value aa = wrapped(alphaArg(s.alpha.a, s), false), ab = wrapped(alphaArg(s.alpha.b, s), false),
                    ac = wrapped(alphaArg(s.alpha.c, s), false), ad = alphaArg(s.alpha.d, s);
        Value c = combine(s.color, ca, cb, cc, cd, true);
        Value a = combine(s.alpha, aa, ab, ac, ad, false);
        if (!c.constant && c.text.find_first_of("(") != std::string::npos) {
            c.text = assign("half3", c.text);
        }
        if (!a.constant && a.text.find_first_of("(") != std::string::npos) {
            a.text = assign("half", a.text);
        }
        color[s.color.reg & 3] = c;
        alpha[s.alpha.reg & 3] = a;
    }
};

/** "a" when the alpha test can fail, as a condition for discard. */
std::string alphaTestFails(const Material& m, const std::string& a) {
    enum { Never, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual, Always };
    // The hardware compares bytes, so the limits lie half a step away from the reference.
    const auto passes = [&](uint8_t compare, uint8_t reference) -> std::string {
        const std::string below = number((reference - 0.5f) / 255), above = number((reference + 0.5f) / 255);
        switch (compare) {
        case Never:
            return "false";
        case Less:
            return reference == 0 ? "false" : "(" + a + " < " + below + ")";
        case Equal:
            return "(" + a + " >= " + below + " && " + a + " < " + above + ")";
        case LessEqual:
            return reference == 255 ? "true" : "(" + a + " < " + above + ")";
        case Greater:
            return reference == 255 ? "false" : "(" + a + " >= " + above + ")";
        case NotEqual:
            return "(" + a + " < " + below + " || " + a + " >= " + above + ")";
        case GreaterEqual:
            return reference == 0 ? "true" : "(" + a + " >= " + below + ")";
        default:
            return "true";
        }
    };
    const std::string x = passes(m.alphaComp0, m.alphaRef0), y = passes(m.alphaComp1, m.alphaRef1);
    switch (m.alphaOp) {
    case 0:  // and
        return x == "false" || y == "false" ? "true" : x == "true" && y == "true" ? "" :
               x == "true" ? "!" + y : y == "true" ? "!" + x : "!(" + x + " && " + y + ")";
    case 1:  // or
        return x == "true" || y == "true" ? "" : x == "false" && y == "false" ? "true" :
               x == "false" ? "!" + y : y == "false" ? "!" + x : "!(" + x + " || " + y + ")";
    default:
        throw Error("this alpha test is not written yet");
    }
}

std::string fogCurve(uint8_t type) {
    switch (type & 7) {
    case 2:
        return "";
    case 4:
        return "f = 1.0 - exp2(-8.0 * f);";
    case 5:
        return "f = 1.0 - exp2(-8.0 * f * f);";
    case 6:
        return "f = exp2(-8.0 * (1.0 - f));";
    case 7:
        return "f = 1.0 - f; f = exp2(-8.0 * f * f);";
    default:
        throw Error("unknown fog type");
    }
}

struct Interpolator {
    std::string type, name, semantic;
};

struct Declaration {
    std::string type, name;
    int size;  // 0: not an array
};

std::string declare(const Declaration& d) {
    return d.type + " " + d.name + (d.size != 0 ? "[" + std::to_string(d.size) + "]" : "");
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
#define frac fract
)";

constexpr const char* WrapFunctions = R"(half wrap1(half v) { return frac(v * 0.99609375) * 1.0039216; }
half3 wrap3(half3 v) { return frac(v * 0.99609375) * 1.0039216; }
)";

ShaderText fragmentText(const std::vector<Interpolator>& inputs, const std::vector<Declaration>& uniforms,
                        int samplerCount, const std::string& body, const std::string& returned, bool pixelDepth) {
    const std::string helpers = body.find("wrap") != std::string::npos ? WrapFunctions : "";
    ShaderText text;
    std::string fields, varyings, copies;
    for (const Interpolator& i : inputs) {
        fields += "    " + i.type + " " + i.name + " : " + i.semantic + ";\n";
        varyings += "in " + i.type + " x_" + i.name + ";\n";
        copies += "    i." + i.name + " = x_" + i.name + ";\n";
    }
    std::string arguments, globals;
    for (const Declaration& u : uniforms) {
        arguments += ",\n    uniform " + declare(u);
        globals += "uniform " + declare(u) + ";\n";
    }
    for (int s = 0; s < samplerCount; s++) {
        if (body.find("tex2D(s" + std::to_string(s) + ",") == std::string::npos) {
            continue;
        }
        arguments += ",\n    uniform sampler2D s" + std::to_string(s) + " : TEXUNIT" + std::to_string(s);
        globals += "uniform sampler2D s" + std::to_string(s) + ";\n";
    }
    if (pixelDepth) {
        arguments += ",\n    float4 pixel : WPOS";
    }
    const std::string structure = inputs.empty() ? "" : "struct In {\n" + fields + "};\n";
    text.cg = helpers + structure + "half4 main(" +
              (inputs.empty() ? arguments.substr(std::min<size_t>(arguments.size(), 1)) : "In i" + arguments) +
              ") : COLOR\n{\n" + body + "    return " + returned + ";\n}\n";
    std::string plain;
    for (const Interpolator& i : inputs) {
        plain += "    " + i.type + " " + i.name + ";\n";
    }
    text.glsl = std::string(GlslPrelude) + helpers + globals + varyings + "out vec4 outColor;\n" +
                (inputs.empty() ? "" : "struct In {\n" + plain + "};\n") + "void main()\n{\n" +
                (inputs.empty() ? "" : "    In i;\n" + copies) +
                (pixelDepth ? "    vec4 pixel = gl_FragCoord;\n" : "") + body + "    outColor = " + returned + ";\n}\n";
    return text;
}

struct VertexInput {
    std::string type, name, semantic;
};

ShaderText vertexText(const std::vector<VertexInput>& inputs, const std::vector<Interpolator>& outputs,
                      const std::vector<Declaration>& uniforms, const std::string& body) {
    ShaderText text;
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
    for (const Declaration& u : uniforms) {
        arguments += ",\n    uniform " + declare(u);
        globals += "uniform " + declare(u) + ";\n";
    }
    text.cg = "struct Out {\n" + fields + "};\nOut main(" + arguments + ")\n{\n    Out o;\n" + body + "    return o;\n}\n";
    text.glsl = std::string(GlslPrelude) + globals + attributes + varyings + "struct Out {\n" + plain +
                "};\nvoid main()\n{\n    Out o;\n" + body + copies +
                // The clip volume of GXM is 0..w in depth, the one of GL is -w..w.
                "    gl_Position = float4(o.pos.xy, o.pos.z * 2.0 - o.pos.w, o.pos.w);\n}\n";
    return text;
}

/** The vertex program is the same for both kinds of fragment program, apart from its outputs. */
void writeVertexProgram(MaterialShader& out, const ShaderRequest& request, const std::set<int>& coords,
                        const std::function<bool(uint8_t)>& projective, bool usesColor, bool usesFog, bool compat) {
    const Material& m = request.material;
    std::vector<VertexInput> inputs{{"float3", "position", "POSITION"}};
    std::vector<Interpolator> outputs;
    std::vector<Declaration> uniforms{{"float4", "uMvp", 4}};
    std::string body = "    float4 p = float4(position, 1.0);\n"
                       "    o.pos = float4(dot(uMvp[0], p), dot(uMvp[1], p), dot(uMvp[2], p), dot(uMvp[3], p));\n";
    const auto uniform = [&](Declaration d) {
        if (std::none_of(uniforms.begin(), uniforms.end(), [&](const auto& u) { return u.name == d.name; })) {
            uniforms.push_back(std::move(d));
        }
    };

    if (usesColor || compat) {
        const char* type = compat ? "float4" : "half4";
        outputs.push_back({type, "color", "COLOR0"});
        const ColorChannel rgb = m.channels[0], a = m.channels[1];
        const bool vertexColor = request.shape.hasColor;
        const bool colorIn = vertexColor && (rgb.matSource == 1 || a.matSource == 1 || (rgb.enable && rgb.ambSource == 1));
        const auto material = [&](uint8_t source) -> std::string {
            if (source == 1 && vertexColor) {
                return "color";
            }
            if (source == 1) {
                return "float4(1.0,1.0,1.0,1.0)";
            }
            uniform({"float4", "uMatColor", 0});
            return "uMatColor";
        };
        std::string lit = material(rgb.matSource) + ".rgb";
        if (rgb.enable) {
            std::string light;
            if (rgb.ambSource == 1 && vertexColor) {
                light = "color.rgb";
            } else {
                uniform({"float4", "uAmbient", 0});
                light = "uAmbient.rgb";
            }
            body += "    float3 light = " + light + ";\n";
            const bool sun = (rgb.lightMask & 0x0C) != 0 && request.shape.hasNormal;
            if (sun) {
                inputs.push_back({"float3", "normal", "NORMAL"});
                uniform({"float4", "uLightDir", 2});
                uniform({"float4", "uLightCol", 2});
                for (int i = 0; i < 2; i++) {
                    if (!(rgb.lightMask >> (2 + i) & 1)) {
                        continue;
                    }
                    const std::string n = std::to_string(i), d = "dot(normal, uLightDir[" + n + "].xyz)";
                    body += "    light += uLightCol[" + n + "].rgb * " +
                            (rgb.diffuse == 0 ? "1.0" : rgb.diffuse == 1 ? d : "max(0.0, " + d + ")") + ";\n";
                }
            }
            lit += " * saturate(light)";
        }
        if (colorIn) {
            inputs.push_back({"float4", "color", "COLOR0"});
        }
        // Alpha lighting: only the plain case, the game leaves it off for the background.
        if (a.enable) {
            throw Error("lit alpha is not written yet");
        }
        body += "    o.color = " + std::string(type) + "(" + lit + ", " + material(a.matSource) + ".a);\n";
        if (compat) {
            outputs.push_back({type, "color1", "COLOR1"});
            body += "    o.color1 = float4(0.0,0.0,0.0,0.0);\n";
        }
    }

    const MaterialSlots slots = materialSlots(m);
    bool usesTexMtx = false;
    std::array<bool, 2> uvIn{};
    for (const int coord : coords) {
        const TexGen& gen = m.texGens[size_t(coord)];
        const std::string name = "t" + std::to_string(coord);
        std::string source;
        if (gen.type > 1) {
            throw Error("this texgen type is not written yet");
        }
        if (gen.source == 0) {
            source = "p";
        } else if (gen.source == 1) {
            source = "float4(normal, 1.0)";
            if (std::none_of(inputs.begin(), inputs.end(), [](const auto& i) { return i.name == "normal"; })) {
                inputs.push_back({"float3", "normal", "NORMAL"});
            }
        } else if (gen.source == 4 || gen.source == 5) {
            const size_t uv = gen.source - 4u;
            if (!request.shape.hasUv[uv]) {
                throw Error("the mesh has no texture coordinate " + std::to_string(uv));
            }
            uvIn[uv] = true;
            uniform({"float4", "uUvScale", 0});
            source = "(uv" + std::to_string(uv) + " * uUvScale." + (uv == 0 ? "xy" : "zw") + ")";
        } else {
            throw Error("this texgen source is not written yet");
        }
        const bool divide = projective(uint8_t(coord)) || compat;
        outputs.push_back({divide ? "float3" : "float2", name, "TEXCOORD" + std::to_string(coord)});
        if (gen.matrix == 60) {
            body += gen.source < 4 ? "    o." + name + " = " + source + (divide ? ".xyz;\n" : ".xy;\n") :
                    divide         ? "    o." + name + " = float3(" + source + ", 1.0);\n" :
                                     "    o." + name + " = " + source + ";\n";
            continue;
        }
        const auto slot = std::find(slots.texMtxGens.begin(), slots.texMtxGens.end(), coord);
        const int k = int(slot - slots.texMtxGens.begin());
        usesTexMtx = true;
        const std::string v = "s" + std::to_string(coord);
        body += "    float4 " + v + " = " + (gen.source < 4 ? source : "float4(" + source + ", 1.0, 1.0)") + ";\n";
        const auto row = [&](int r) { return "dot(uTexMtx[" + std::to_string(3 * k + r) + "], " + v + ")"; };
        body += "    o." + name + " = " + (divide ? "float3(" : "float2(") + row(0) + ", " + row(1) +
                (divide ? (gen.type == 0 ? ", " + row(2) + ")" : ", 1.0)") : ")") + ";\n";
    }
    for (size_t uv = 0; uv < 2; uv++) {
        if (uvIn[uv]) {
            const std::string n = std::to_string(uv);
            inputs.push_back({"float2", "uv" + n, "TEXCOORD" + n});
        }
    }
    if (usesTexMtx) {
        uniform({"float4", "uTexMtx", int(3 * slots.texMtxGens.size())});
    }
    if (usesFog && !compat) {
        uniform({"float4", "uFogRow", 0});
        outputs.push_back({"half", "fog", "TEXCOORD7"});
        body += "    o.fog = dot(uFogRow, p);\n";
    }
    out.vertex = vertexText(inputs, outputs, uniforms, body);
}

bool blends(const Material& m) {
    return m.blendType == 1 && !(m.blendSrc == 1 && m.blendDst == 0);
}

bool isWordAt(const std::string& text, size_t at, size_t length) {
    const auto part = [&](size_t i) { return i < text.size() && (std::isalnum(uint8_t(text[i])) || text[i] == '_'); };
    return !(at > 0 && part(at - 1)) && !part(at + length);
}

size_t findWord(const std::string& text, const std::string& word) {
    size_t at = text.find(word);
    while (at != std::string::npos && !isWordAt(text, at, word.size())) {
        at = text.find(word, at + 1);
    }
    return at;
}

/** Drops the assignments to variables that nothing reads any more. */
std::string withoutDeadStatements(const std::string& body, const std::string& returned, int& count) {
    std::vector<std::string> lines;
    for (size_t at = 0; at < body.size();) {
        const size_t end = body.find('\n', at);
        lines.push_back(body.substr(at, end + 1 - at));
        at = end + 1;
    }
    std::string kept, read = returned;
    for (size_t i = lines.size(); i-- > 0;) {
        const std::string& line = lines[i];
        const size_t equals = line.find('=');
        std::string target = equals == std::string::npos ? "" : line.substr(0, equals);
        const size_t v = target.find_last_of('v');
        if (v != std::string::npos && line.find("discard") == std::string::npos) {
            size_t length = 1;
            while (v + length < target.size() && std::isdigit(uint8_t(target[v + length]))) {
                length++;
            }
            if (length > 1 && isWordAt(target, v, length) && findWord(read, target.substr(v, length)) == std::string::npos) {
                continue;
            }
        }
        kept = line + kept;
        read += line;
        count++;
    }
    return kept;
}

}  // namespace

MaterialSlots materialSlots(const Material& m) {
    MaterialSlots slots;
    const auto add = [&](int map) {
        if (std::find(slots.textureMaps.begin(), slots.textureMaps.end(), map) == slots.textureMaps.end()) {
            slots.textureMaps.push_back(map);
        }
    };
    for (const TevStage& s : m.stages) {
        if (s.texMap == 0xFF || s.texCoord == 0xFF) {
            continue;
        }
        add(s.texMap);
        if (s.indMatrix != 0 && s.indStage < m.indStages.size()) {
            add(m.indStages[s.indStage].map);
            const int matrix = s.indMatrix - 1;
            if (matrix > 2 || (slots.indMatrix >= 0 && (slots.indMatrix != matrix || slots.indTarget != s.texMap ||
                                                         slots.indBias != s.indBias))) {
                throw Error("more than one kind of indirect offset");
            }
            slots.indMatrix = matrix;
            slots.indTarget = s.texMap;
            slots.indBias = s.indBias;
        }
    }
    for (size_t i = 0; i < m.texGens.size(); i++) {
        if (m.texGens[i].matrix != 60) {
            slots.texMtxGens.push_back(int(i));
        }
    }
    return slots;
}

std::array<std::array<float, 4>, 3> textureMatrix(const TexMtx& info) {
    const float angle = info.rotation * 3.14159265358979f / 32768.0f;
    const float s = std::sin(angle), c = std::cos(angle);
    const bool maya = (info.info & 0x80) != 0;
    const int mode = info.info & 0x3F;
    const bool newLayout = mode == 7 || mode == 8 || mode == 9 || mode == 11;  // translation in column 2
    Matrix m{};
    float tx, ty;
    if (!maya) {
        const float cx = info.scaleX * c, sx = info.scaleX * s, sy = info.scaleY * s, cy = info.scaleY * c;
        m[0][0] = cx;
        m[0][1] = -sx;
        m[1][0] = sy;
        m[1][1] = cy;
        tx = (-cx * info.center[0] + sx * info.center[1]) + info.center[0] + info.translateX;
        ty = (-sy * info.center[0] - cy * info.center[1]) + info.center[1] + info.translateY;
    } else {
        const float x = info.translateX - 0.5f, y = info.translateY - 0.5f;
        m[0][0] = info.scaleX * c;
        m[0][1] = info.scaleY * s;
        m[1][0] = -info.scaleX * s;
        m[1][1] = info.scaleY * c;
        tx = x * c - s * (y + info.scaleY) + 0.5f;
        ty = -x * s - c * (y + info.scaleY) + 0.5f;
    }
    m[0][newLayout ? 2 : 3] = tx;
    m[1][newLayout ? 2 : 3] = ty;
    m[2][2] = 1;

    const auto withEffect = [&](const Matrix& a) {
        Matrix r;
        for (size_t i = 0; i < 3; i++) {
            for (size_t j = 0; j < 4; j++) {
                r[i][j] = a[i][0] * info.effect[0][j] + a[i][1] * info.effect[1][j] + a[i][2] * info.effect[2][j] +
                          a[i][3] * info.effect[3][j];
            }
        }
        return r;
    };
    const Matrix half{{{0.5f, 0, 0.5f, 0}, {0, -0.5f, 0.5f, 0}, {0, 0, 1, 0}}};
    const Matrix halfOld{{{0.5f, 0, 0, 0.5f}, {0, -0.5f, 0, 0.5f}, {0, 0, 1, 0}}};
    switch (mode) {
    case 8:
    case 9:
    case 11:
        return withEffect(concat(m, half));
    case 7:
        return concat(m, half);
    case 10:
        return withEffect(concat(m, halfOld));
    case 6:
        return concat(m, halfOld);
    case 2:
    case 3:
    case 4:
    case 5:
        return withEffect(m);
    default:
        return m;
    }
}

MaterialShader buildNativeShader(const ShaderRequest& request) {
    const Material& m = request.material;
    Builder b(request);
    for (const TevStage& s : m.stages) {
        b.stage(s);
    }
    const TevStage last = m.stages.empty() ? TevStage{} : m.stages.back();
    Value color = b.color[last.color.reg & 3], alpha = b.alpha[last.alpha.reg & 3];
    color = Builder::wrapped(color, true);
    alpha = Builder::wrapped(alpha, false);

    const std::string fails = alphaTestFails(m, alpha.text);
    if (!fails.empty()) {
        b.body += "    if (" + fails + ") discard;\n";
    }
    if (m.fogType != 0) {
        b.usesFog = true;
        b.body += "    half f = saturate(i.fog);\n";
        if (const std::string curve = fogCurve(m.fogType); !curve.empty()) {
            b.body += "    " + curve + "\n";
        }
        color.text = "lerp(" + color.text + ", uFogColor.rgb, f)";
    }
    // Without blending, the alpha in the frame buffer is not used.
    const std::string returned = "half4(" + color.text + ", " + (blends(m) ? alpha.text : "1.0") + ")";

    const std::string body = withoutDeadStatements(b.body, returned, b.out.instructions);
    const std::string all = body + returned;
    for (const auto& [variable, map] : b.sampledMap) {
        // The division for punch-through texels reads the alpha as well, but only to repair the colour.
        std::string text = all;
        if (const size_t at = text.find("    " + variable + ".rgb /="); at != std::string::npos) {
            text.erase(at, text.find('\n', at) - at);
        }
        for (const char* swizzle : {".a", ".aaa"}) {
            b.out.alphaRead[size_t(map)] |= findWord(text, variable + swizzle) != std::string::npos;
        }
    }

    // Only what the text still names becomes an interpolator, a uniform or a sampler.
    std::vector<Interpolator> inputs;
    const bool usesColor = all.find("i.color") != std::string::npos;
    if (usesColor) {
        inputs.push_back({"half4", "color", "COLOR0"});
    }
    std::set<int> coords;
    for (const int coord : b.coords) {
        const std::string name = "t" + std::to_string(coord);
        if (all.find("i." + name) != std::string::npos) {
            coords.insert(coord);
            inputs.push_back({b.projective(uint8_t(coord)) ? "float3" : "float2", name, "TEXCOORD" + std::to_string(coord)});
        }
    }
    if (b.usesFog) {
        inputs.push_back({"half", "fog", "TEXCOORD7"});
    }
    std::vector<Declaration> uniforms;
    for (const Declaration& d : {Declaration{"half4", "uReg", 4}, Declaration{"half4", "uKonst", 4},
                                 Declaration{"half4", "uFogColor", 0}, Declaration{"float4", "uIndMtx", 2}}) {
        if (all.find(d.name) != std::string::npos) {
            uniforms.push_back(d);
        }
    }
    b.out.fragment = fragmentText(inputs, uniforms, int(b.slots.textureMaps.size()), body, returned, false);
    writeVertexProgram(b.out, request, coords, [&](uint8_t c) { return b.projective(c); }, usesColor, b.usesFog, false);
    return b.out;
}

MaterialShader buildCompatShader(const ShaderRequest& request) {
    const Material& m = request.material;
    if (!m.indStages.empty()) {
        for (const TevStage& s : m.stages) {
            if (s.indMatrix != 0) {
                throw Error("no comparison program for indirect textures");
            }
        }
    }
    Builder b(request);  // for the samplers and the coordinates
    std::string body = "    float4 r0 = uReg[0], r1 = uReg[1], r2 = uReg[2], r3 = uReg[3];\n";
    const auto konst = [](uint8_t select, bool isColor) -> std::string {
        if (select < 8) {
            const std::string n = number((8 - select) / 8.0f);
            return isColor ? "float3(" + n + "," + n + "," + n + ")" : n;
        }
        if (select < 0x10) {
            return "uKonst[" + std::to_string(select & 3) + "].rgb";
        }
        const std::string c(isColor ? 3 : 1, Swizzle[select >> 2 & 3]);
        return "uKonst[" + std::to_string(select & 3) + "]." + c;
    };
    const auto operation = [](const TevOp& op, const std::string& a, const std::string& b_, const std::string& c,
                              const std::string& d, bool isColor) {
        const std::string one = isColor ? "float3(1.0,1.0,1.0)" : "1.0";
        std::string e;
        if (op.op >= 8) {
            if (!isColor || op.op != 8) {
                throw Error("no comparison program for this TEV comparison");
            }
            e = "(" + d + " + ((floor(" + a + ".r*255.0+0.5) > floor(" + b_ + ".r*255.0+0.5)) ? " + c +
                " : float3(0.0,0.0,0.0)))";
        } else {
            e = "(" + d + (op.op == 1 ? " - " : " + ") + "((" + one + " - " + c + ") * " + a + " + " + c + " * " + b_ + "))";
            const float bias = op.bias == 1 ? 0.5f : op.bias == 2 ? -0.5f : 0.0f;
            const float scale = op.scale == 1 ? 2.0f : op.scale == 2 ? 4.0f : op.scale == 3 ? 0.5f : 1.0f;
            e = "((" + e + " + " + number(bias) + ") * " + number(scale) + ")";
        }
        return "clamp(" + e + ", " + number(op.clamp ? 0.0f : -4.0f) + ", " + number(op.clamp ? 1.0f : 4.0f) + ")";
    };
    for (const TevStage& s : m.stages) {
        body += "    {\n    float4 texval = float4(1.0,1.0,1.0,1.0), rasval = float4(0.0,0.0,0.0,0.0);\n";
        if (s.texMap != 0xFF && s.texCoord != 0xFF) {
            const std::string uv = b.coordinate(s.texCoord);
            const bool divide = m.texGens[s.texCoord].type == 0;
            body += "    texval = tex2D(s" + std::to_string(b.sampler(s.texMap)) + ", " + uv + ".xy" +
                    (divide ? " / " + uv + ".z" : "") + ");\n";
        }
        if (s.channel == 4 || s.channel == 0 || s.channel == 2) {
            body += "    rasval = i.color;\n";
        }
        const auto colorArg = [&](uint8_t arg, bool wrap) -> std::string {
            std::string v;
            if (arg < 8) {
                v = "r" + std::to_string(arg / 2) + (arg % 2 == 0 ? ".rgb" : ".aaa");
                return wrap ? "wrap3(" + v + ")" : v;
            }
            switch (arg) {
            case ColorTexC: return "texval.rgb";
            case ColorTexA: return "texval.aaa";
            case ColorRasC: return "rasval.rgb";
            case ColorRasA: return "rasval.aaa";
            case ColorOne: return "float3(1.0,1.0,1.0)";
            case ColorHalf: return "float3(0.5,0.5,0.5)";
            case ColorKonst: return konst(s.konstColor, true);
            default: return "float3(0.0,0.0,0.0)";
            }
        };
        const auto alphaArg = [&](uint8_t arg, bool wrap) -> std::string {
            if (arg < 4) {
                const std::string v = "r" + std::to_string(arg) + ".a";
                return wrap ? "wrap1(" + v + ")" : v;
            }
            return arg == AlphaTexA ? "texval.a" : arg == AlphaRasA ? "rasval.a" :
                   arg == AlphaKonst ? konst(s.konstAlpha, false) : "0.0";
        };
        body += "    float3 c = " + operation(s.color, colorArg(s.color.a, true), colorArg(s.color.b, true),
                                              colorArg(s.color.c, true), colorArg(s.color.d, false), true) + ";\n";
        body += "    float a = " + operation(s.alpha, alphaArg(s.alpha.a, true), alphaArg(s.alpha.b, true),
                                             alphaArg(s.alpha.c, true), alphaArg(s.alpha.d, false), false) + ";\n";
        body += "    r" + std::to_string(s.color.reg & 3) + ".rgb = c; r" + std::to_string(s.alpha.reg & 3) + ".a = a;\n    }\n";
    }
    const TevStage last = m.stages.empty() ? TevStage{} : m.stages.back();
    body += "    float4 result = float4(r" + std::to_string(last.color.reg & 3) + ".rgb, r" +
            std::to_string(last.alpha.reg & 3) + ".a);\n";
    if (!m.stages.empty() && !last.color.clamp) {
        body += "    result.rgb = wrap3(result.rgb);\n";
    }
    if (!m.stages.empty() && !last.alpha.clamp) {
        body += "    result.a = wrap1(result.a);\n";
    }
    if (const std::string fails = alphaTestFails(m, "result.a"); !fails.empty()) {
        body += "    if (" + fails + ") discard;\n";
    }
    if (m.fogType != 0) {
        body += "    float f = saturate(uFogZ.x / (uFogZ.y - pixel.z) - uFogZ.z);\n";
        if (const std::string curve = fogCurve(m.fogType); !curve.empty()) {
            body += "    " + curve + "\n";
        }
        body += "    result.rgb = lerp(result.rgb, uFogColor.rgb, f);\n";
    }
    std::vector<Interpolator> inputs{{"float4", "color", "COLOR0"}, {"float4", "color1", "COLOR1"}};
    for (const int coord : b.coords) {
        inputs.push_back({"float3", "t" + std::to_string(coord), "TEXCOORD" + std::to_string(coord)});
    }
    std::vector<Declaration> uniforms{{"float4", "uReg", 4}, {"float4", "uKonst", 4}};
    if (m.fogType != 0) {
        uniforms.push_back({"float4", "uFogColor", 0});
        uniforms.push_back({"float4", "uFogZ", 0});
    }
    b.out.fragment = fragmentText(inputs, uniforms, int(b.slots.textureMaps.size()), body, "result", m.fogType != 0);
    // half in the helpers would lower the precision of the comparison program
    std::string& cg = b.out.fragment.cg;
    for (size_t at; (at = cg.find("half")) != std::string::npos;) {
        cg.replace(at, 4, "float");
    }
    writeVertexProgram(b.out, request, b.coords, [&](uint8_t c) { return m.texGens[c].type == 0; }, true, true, true);
    return b.out;
}

}  // namespace scenepack
