#include "j3d.hpp"

#include <cmath>
#include <functional>

namespace scenepack {

namespace {

constexpr uint16_t None16 = 0xFFFF;

std::vector<std::string> readNames(View table) {
    std::vector<std::string> names;
    for (uint16_t i = 0, count = table.u16(0); i < count; i++) {
        names.push_back(table.string(table.u16(4 + 4 * size_t(i) + 2)));
    }
    return names;
}

/** Vertex attribute numbers (GXAttr). */
enum : uint32_t {
    AttrPnMtxIdx = 0,
    AttrTex7MtxIdx = 8,
    AttrPos = 9,
    AttrNrm = 10,
    AttrClr0 = 11,
    AttrClr1 = 12,
    AttrTex0 = 13,
    AttrTex7 = 20,
    AttrNbt = 25,
    AttrNull = 0xFF,
};

struct AttrFormat {
    uint32_t count = 0, type = 0;
    uint8_t shift = 0;
    View data;
};

struct VertexArrays {
    std::array<AttrFormat, 26> attr;

    float component(const AttrFormat& a, size_t index) const {
        const float scale = std::ldexp(1.0f, -int(a.shift));
        switch (a.type) {
        case 0:
            return a.data.u8(index) * scale;
        case 1:
            return int8_t(a.data.u8(index)) * scale;
        case 2:
            return a.data.u16(index * 2) * scale;
        case 3:
            return a.data.s16(index * 2) * scale;
        case 4:
            return a.data.f32(index * 4);
        default:
            throw Error("unknown vertex component type " + std::to_string(a.type));
        }
    }

    void color(size_t index, uint8_t out[4]) const {
        const AttrFormat& a = attr[AttrClr0];
        out[3] = 255;
        switch (a.type) {
        case 0: {  // RGB565
            const uint16_t v = a.data.u16(index * 2);
            out[0] = uint8_t((v >> 11) * 255 / 31);
            out[1] = uint8_t((v >> 5 & 63) * 255 / 63);
            out[2] = uint8_t((v & 31) * 255 / 31);
            break;
        }
        case 1:  // RGB8
            for (int i = 0; i < 3; i++) {
                out[i] = a.data.u8(index * 3 + i);
            }
            break;
        case 2:  // RGBX8
        case 5:  // RGBA8
            for (int i = 0; i < (a.type == 5 ? 4 : 3); i++) {
                out[i] = a.data.u8(index * 4 + i);
            }
            break;
        case 3: {  // RGBA4
            const uint16_t v = a.data.u16(index * 2);
            for (int i = 0; i < 4; i++) {
                out[i] = uint8_t((v >> (12 - 4 * i) & 15) * 17);
            }
            break;
        }
        default:
            throw Error("unsupported vertex colour type " + std::to_string(a.type));
        }
    }
};

VertexArrays readVertexArrays(View block) {
    // The arrays in the order of their offsets in the header; the index is a GXAttr.
    static constexpr std::array<uint32_t, 13> Slots{AttrPos,      AttrNrm,      AttrNbt,      AttrClr0,
                                                    AttrClr1,     AttrTex0,     AttrTex0 + 1, AttrTex0 + 2,
                                                    AttrTex0 + 3, AttrTex0 + 4, AttrTex0 + 5, AttrTex0 + 6,
                                                    AttrTex0 + 7};
    VertexArrays arrays;
    for (size_t p = block.u32(8);; p += 16) {
        const uint32_t attribute = block.u32(p);
        if (attribute == AttrNull) {
            break;
        }
        if (attribute < arrays.attr.size()) {
            AttrFormat& a = arrays.attr[attribute];
            a.count = block.u32(p + 4);
            a.type = block.u32(p + 8);
            a.shift = a.type == 4 ? 0 : block.u8(p + 12);
        }
    }
    for (size_t i = 0; i < Slots.size(); i++) {
        if (const uint32_t offset = block.u32(0x0C + 4 * i)) {
            arrays.attr[Slots[i]].data = block.from(offset);
        }
    }
    return arrays;
}

Matrix jointMatrix(View joint) {
    constexpr float ToRadians = 3.14159265358979f / 32768.0f;
    const float sx = joint.f32(4), sy = joint.f32(8), sz = joint.f32(12);
    const float rx = joint.s16(16) * ToRadians, ry = joint.s16(18) * ToRadians, rz = joint.s16(20) * ToRadians;
    const float cx = std::cos(rx), cy = std::cos(ry), cz = std::cos(rz);
    const float nx = std::sin(rx), ny = std::sin(ry), nz = std::sin(rz);
    Matrix m;
    m[0] = {cz * cy * sx, (cz * ny * nx - nz * cx) * sy, (cz * ny * cx + nz * nx) * sz, joint.f32(24)};
    m[1] = {nz * cy * sx, (nz * ny * nx + cz * cx) * sy, (nz * ny * cx - cz * nx) * sz, joint.f32(28)};
    m[2] = {-ny * sx, cy * nx * sy, cy * cx * sz, joint.f32(32)};
    return m;
}

/** Offsets of the tables of a MAT3 block, in the order of J3DMaterialBlock. */
enum MaterialTable {
    TableInitData,
    TableMaterialId,
    TableNames,
    TableInd,
    TableCull,
    TableMatColor,
    TableColorChanNum,
    TableColorChan,
    TableAmbColor,
    TableLight,
    TableTexGenNum,
    TableTexCoord,
    TableTexCoord2,
    TableTexMtx,
    TablePostTexMtx,
    TableTexNo,
    TableTevOrder,
    TableTevColor,
    TableTevKonst,
    TableTevStageNum,
    TableTevStage,
    TableTevSwapMode,
    TableTevSwapTable,
    TableFog,
    TableAlphaComp,
    TableBlend,
    TableZMode,
    TableZCompLoc,
    TableDither,
    TableNbtScale,
};

template <size_t N>
std::array<uint8_t, N> readBytes(View view, size_t offset) {
    std::array<uint8_t, N> out;
    std::memcpy(out.data(), view.at(offset, N), N);
    return out;
}

TevOp readTevOp(View p) {
    return {p.u8(0), p.u8(1), p.u8(2), p.u8(3), p.u8(4), p.u8(5), p.u8(6), p.u8(7), p.u8(8)};
}

std::vector<Material> readMaterials(View block, std::vector<std::string>& notes) {
    const auto table = [&](MaterialTable t) { return block.from(block.u32(0x0C + 4 * size_t(t))); };
    const auto has = [&](MaterialTable t) { return block.u32(0x0C + 4 * size_t(t)) != 0; };
    const auto names = readNames(table(TableNames));
    // The same test as the constructor of J3DMaterialFactory.
    const bool hasInd = has(TableInd) &&
                        block.u32(0x0C + 4 * TableInd) - block.u32(0x0C + 4 * TableNames) > 4;

    std::vector<Material> materials;
    for (uint16_t i = 0, count = block.u16(8); i < count; i++) {
        const View d = table(TableInitData).sub(0x14C * size_t(table(TableMaterialId).u16(2 * size_t(i))), 0x14C);
        Material m;
        m.name = names.at(i);
        m.mode = d.u8(0);
        if (d.u8(1) != 0xFF) {
            m.cull = table(TableCull).u32(4 * size_t(d.u8(1)));
        }
        if (d.u8(2) != 0xFF) {
            m.channelCount = table(TableColorChanNum).u8(d.u8(2));
        }
        for (int k = 0; k < 4; k++) {
            if (const uint16_t id = d.u16(0x0C + 2 * k); id != None16) {
                const auto c = readBytes<6>(table(TableColorChan), 8 * size_t(id));
                m.channels[k] = {c[0], c[1], c[2], c[3], c[4], c[5]};
            } else {
                m.channels[k] = {0, 0, 0, 0, 2, 0};
            }
        }
        for (int k = 0; k < 2; k++) {
            const uint16_t mat = d.u16(0x08 + 2 * k), amb = d.u16(0x14 + 2 * k);
            m.matColor[k] = mat != None16 ? readBytes<4>(table(TableMatColor), 4 * size_t(mat)) :
                                            std::array<uint8_t, 4>{255, 255, 255, 255};
            m.ambColor[k] = amb != None16 ? readBytes<4>(table(TableAmbColor), 4 * size_t(amb)) :
                                            std::array<uint8_t, 4>{50, 50, 50, 50};
        }
        const int texGens = d.u8(3) != 0xFF ? table(TableTexGenNum).u8(d.u8(3)) : 0;
        for (int k = 0; k < texGens && k < 8; k++) {
            const uint16_t id = d.u16(0x28 + 2 * k);
            if (id == None16) {
                throw Error(m.name + ": texgen without data");
            }
            const auto t = readBytes<3>(table(TableTexCoord), 4 * size_t(id));
            m.texGens.push_back({t[0], t[1], t[2]});
        }
        for (int k = 0; k < 8; k++) {
            const uint16_t id = d.u16(0x48 + 2 * k);
            if (id == None16) {
                continue;
            }
            const View t = table(TableTexMtx).sub(0x64 * size_t(id), 0x64);
            TexMtx x;
            x.projection = t.u8(0);
            x.info = t.u8(1);
            x.center = {t.f32(4), t.f32(8), t.f32(12)};
            x.scaleX = t.f32(0x10);
            x.scaleY = t.f32(0x14);
            x.rotation = t.s16(0x18);
            x.translateX = t.f32(0x1C);
            x.translateY = t.f32(0x20);
            for (int r = 0; r < 4; r++) {
                for (int c = 0; c < 4; c++) {
                    x.effect[r][c] = t.f32(0x24 + 4 * (4 * r + c));
                }
            }
            m.texMtx[k] = x;
        }
        for (int k = 0; k < 8; k++) {
            const uint16_t id = d.u16(0x84 + 2 * k);
            const uint16_t texture = id != None16 ? table(TableTexNo).u16(2 * size_t(id)) : None16;
            m.textures[k] = texture != None16 ? int(texture) : -1;
        }
        for (int k = 0; k < 4; k++) {
            const uint16_t reg = d.u16(0xDC + 2 * k), konst = d.u16(0x94 + 2 * k);
            for (int c = 0; c < 4 && k < 3; c++) {  // the first one is C0, PREV has no initial value
                m.tevColor[k + 1][c] = reg != None16 ? table(TableTevColor).s16(8 * size_t(reg) + 2 * c) : 0;
            }
            m.konst[k] = konst != None16 ? readBytes<4>(table(TableTevKonst), 4 * size_t(konst)) :
                                           std::array<uint8_t, 4>{255, 255, 255, 255};
        }
        View ind;
        if (hasInd) {
            ind = table(TableInd).sub(0x138 * size_t(i), 0x138);
            const uint8_t indStages = ind.u8(0) == 1 ? ind.u8(1) : 0;
            for (int k = 0; k < indStages && k < 3; k++) {
                m.indStages.push_back(
                    {ind.u8(4 + 4 * k), ind.u8(5 + 4 * k), ind.u8(0x68 + 4 * k), ind.u8(0x69 + 4 * k)});
                const View x = ind.sub(0x14 + 0x1C * k, 0x1C);
                const float scale = std::ldexp(1.0f, int8_t(x.u8(0x18)));
                for (int c = 0; c < 6; c++) {
                    m.indMtx[k][c] = x.f32(4 * c) * scale;
                }
            }
        }
        const int stages = d.u8(4) != 0xFF ? table(TableTevStageNum).u8(d.u8(4)) : 0;
        for (int k = 0; k < stages && k < 16; k++) {
            TevStage s{};
            const uint16_t order = d.u16(0xBC + 2 * k), stage = d.u16(0xE4 + 2 * k);
            const uint16_t swap = d.u16(0x104 + 2 * k);
            if (stage == None16) {
                throw Error(m.name + ": TEV stage without data");
            }
            const auto o = order != None16 ? readBytes<3>(table(TableTevOrder), 4 * size_t(order)) :
                                             std::array<uint8_t, 3>{0xFF, 0xFF, 0xFF};
            s.texCoord = o[0];
            s.texMap = o[1];
            s.channel = o[2];
            const View t = table(TableTevStage).sub(20 * size_t(stage), 20);
            s.color = readTevOp(t.from(1));
            s.alpha = readTevOp(t.from(10));
            s.konstColor = d.u8(0x9C + k) != 0xFF ? d.u8(0x9C + k) : 0x0C;
            s.konstAlpha = d.u8(0xAC + k) != 0xFF ? d.u8(0xAC + k) : 0x1C;
            const auto swizzle = [&](uint8_t select) -> std::array<uint8_t, 4> {
                const uint16_t id = d.u16(0x124 + 2 * (select & 3));
                return id != None16 ? readBytes<4>(table(TableTevSwapTable), 4 * size_t(id)) :
                                      std::array<uint8_t, 4>{0, 1, 2, 3};
            };
            const View mode = swap != None16 ? table(TableTevSwapMode).from(4 * size_t(swap)) : View();
            s.rasSwap = swizzle(swap != None16 ? mode.u8(0) : 0);
            s.texSwap = swizzle(swap != None16 ? mode.u8(1) : 0);
            if (!m.indStages.empty()) {
                const auto x = readBytes<9>(ind, 0x78 + 12 * k);
                s.indStage = x[0];
                s.indFormat = x[1];
                s.indBias = x[2];
                s.indMatrix = x[3];
                s.indWrapS = x[4];
                s.indWrapT = x[5];
                s.indPrevious = x[6];
                s.indLod = x[7];
                s.indAlpha = x[8];
            }
            m.stages.push_back(s);
        }
        if (const uint16_t id = d.u16(0x144); id != None16) {
            m.fogType = table(TableFog).u8(0x2C * size_t(id));
        }
        if (const uint16_t id = d.u16(0x146); id != None16) {
            const auto a = readBytes<5>(table(TableAlphaComp), 8 * size_t(id));
            m.alphaComp0 = a[0];
            m.alphaRef0 = a[1];
            m.alphaOp = a[2];
            m.alphaComp1 = a[3];
            m.alphaRef1 = a[4];
        }
        if (const uint16_t id = d.u16(0x148); id != None16) {
            const auto b = readBytes<4>(table(TableBlend), 4 * size_t(id));
            m.blendType = b[0];
            m.blendSrc = b[1];
            m.blendDst = b[2];
            m.blendOp = b[3];
        }
        if (d.u8(6) != 0xFF) {
            const auto z = readBytes<3>(table(TableZMode), 4 * size_t(d.u8(6)));
            m.depthTest = z[0];
            m.depthFunc = z[1];
            m.depthWrite = z[2];
        }
        materials.push_back(std::move(m));
    }
    (void)notes;
    return materials;
}

}  // namespace

Matrix identity() {
    return {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}}};
}

Matrix concat(const Matrix& a, const Matrix& b) {
    Matrix m;
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 4; c++) {
            m[r][c] = a[r][0] * b[0][c] + a[r][1] * b[1][c] + a[r][2] * b[2][c] + (c == 3 ? a[r][3] : 0.0f);
        }
    }
    return m;
}

Timg readTimg(std::string name, View h) {
    Timg t;
    t.name = std::move(name);
    t.format = h.u8(0x00);
    t.width = h.u16(0x02);
    t.height = h.u16(0x04);
    t.wrapS = h.u8(0x06);
    t.wrapT = h.u8(0x07);
    t.paletteFormat = h.u8(0x09);
    t.paletteCount = h.u16(0x0A);
    t.minFilter = h.u8(0x14);
    t.magFilter = h.u8(0x15);
    t.mips = std::max<uint8_t>(1, h.u8(0x18));
    t.lodBias = h.s16(0x1A) / 100.0f;
    t.external = h.u32(0x1C) == 0;
    t.header = h;
    return t;
}

Model readModel(View file) {
    if (!file.tag(0, "J3D2bmd3") && !file.tag(0, "J3D2bdl4")) {
        throw Error("not a J3D model of version 3 or 4");
    }
    Model model;
    std::array<View, 6> blocks;  // INF1 VTX1 EVP1/DRW1 JNT1 SHP1 and so on, by tag
    enum { Inf, Vtx, Drw, Jnt, Shp, Mat };
    size_t p = 0x20;
    for (uint32_t i = 0, count = file.u32(0x0C); i < count; i++) {
        const uint32_t size = file.u32(p + 4);
        const View block = file.sub(p, size);
        static constexpr std::array<const char*, 6> Tags{"INF1", "VTX1", "DRW1", "JNT1", "SHP1", "MAT3"};
        for (size_t t = 0; t < Tags.size(); t++) {
            if (block.tag(0, Tags[t])) {
                blocks[t] = block;
            }
        }
        if (block.tag(0, "TEX1")) {
            const uint32_t headers = block.u32(0x0C);
            const auto names = readNames(block.from(block.u32(0x10)));
            for (uint16_t t = 0, n = block.u16(8); t < n; t++) {
                model.textures.push_back(readTimg(names.at(t), block.from(headers + 0x20 * size_t(t))));
            }
        }
        p += size;
    }
    model.materials = readMaterials(blocks[Mat], model.notes);
    const VertexArrays arrays = readVertexArrays(blocks[Vtx]);
    if (arrays.attr[AttrPos].type == 3) {
        model.positionShift = arrays.attr[AttrPos].shift;
    }

    // The tree gives each joint its parent and each shape its material.
    const View jnt = blocks[Jnt];
    std::vector<Matrix> joints(jnt.u16(8), identity());
    const View shp = blocks[Shp];
    std::vector<std::pair<int, int>> shapeOrder;  // shape, material
    {
        struct Level {
            int joint, material;
        };
        std::vector<Level> levels{{-1, -1}};
        Level current{-1, -1};
        for (size_t n = blocks[Inf].u32(0x14);; n += 4) {
            const uint16_t type = blocks[Inf].u16(n), index = blocks[Inf].u16(n + 2);
            if (type == 0) {
                break;
            }
            if (type == 1) {
                levels.push_back(current);
            } else if (type == 2) {
                current = levels.back();
                levels.pop_back();
                if (levels.empty()) {
                    throw Error("damaged model tree");
                }
            } else if (type == 0x10) {
                const size_t id = jnt.u16(jnt.u32(0x10) + 2 * size_t(index));
                const Matrix local = jointMatrix(jnt.sub(jnt.u32(0x0C) + 0x40 * id, 0x40));
                const int parent = levels.back().joint;
                joints.at(index) = parent >= 0 ? concat(joints[size_t(parent)], local) : local;
                current.joint = index;
            } else if (type == 0x11) {
                current.material = index;
            } else if (type == 0x12) {
                shapeOrder.emplace_back(index, current.material);
            }
        }
    }

    const View drw = blocks[Drw];
    const auto drawMatrix = [&](uint16_t id) -> const Matrix& {
        if (drw.u8(drw.u32(0x0C) + id) != 0) {
            throw Error("weighted (enveloped) matrices are not supported yet");
        }
        return joints.at(drw.u16(drw.u32(0x10) + 2 * size_t(id)));
    };

    const uint32_t shapeCount = shp.u16(8);
    for (const auto& [shapeIndex, materialIndex] : shapeOrder) {
        if (uint32_t(shapeIndex) >= shapeCount) {
            throw Error("damaged model tree");
        }
        const size_t id = shp.u16(shp.u32(0x10) + 2 * size_t(shapeIndex));
        const View info = shp.sub(shp.u32(0x0C) + 0x28 * id, 0x28);
        Shape shape;
        shape.material = model.materials.empty() ? -1 : materialIndex;
        const uint8_t matrixType = info.u8(0);
        if (matrixType == 1 || matrixType == 2) {
            model.notes.push_back("billboard shape drawn as it is stored");
        }

        struct Input {
            uint32_t attribute, type;
        };
        std::vector<Input> inputs;
        for (size_t a = shp.u32(0x18) + info.u16(4);; a += 8) {
            const uint32_t attribute = shp.u32(a);
            if (attribute == AttrNull) {
                break;
            }
            const uint32_t type = shp.u32(a + 4);
            if (type == 0) {
                continue;
            }
            inputs.push_back({attribute, type});
            shape.hasNormal |= attribute == AttrNrm || attribute == AttrNbt;
            shape.hasColor |= attribute == AttrClr0;
            if (attribute == AttrTex0 || attribute == AttrTex0 + 1) {
                shape.hasUv[attribute - AttrTex0] = true;
            }
        }

        const uint16_t groups = info.u16(2), firstMatrix = info.u16(6), firstDraw = info.u16(8);
        std::array<uint16_t, 10> matrices{};
        for (uint16_t g = 0; g < groups; g++) {
            const View mtx = shp.sub(shp.u32(0x24) + 8 * size_t(firstMatrix + g), 8);
            if (matrixType == 3) {
                const View table = shp.from(shp.u32(0x1C) + 2 * size_t(mtx.u32(4)));
                for (uint16_t k = 0; k < mtx.u16(2) && k < 10; k++) {
                    if (const uint16_t use = table.u16(2 * size_t(k)); use != None16) {
                        matrices[k] = use;
                    }
                }
            } else {
                matrices[0] = mtx.u16(0);
            }
            const View draw = shp.sub(shp.u32(0x28) + 8 * size_t(firstDraw + g), 8);
            const View list = shp.sub(shp.u32(0x20) + draw.u32(4), draw.u32(0));
            size_t at = 0;
            while (at + 3 <= list.size()) {
                const uint8_t command = list.u8(at) & 0xF8;
                if (command == 0) {
                    break;
                }
                const uint16_t count = list.u16(at + 1);
                at += 3;
                std::vector<Vertex> run(count);
                for (Vertex& v : run) {
                    v = Vertex{};
                    std::memset(v.color, 255, 4);
                    const Matrix* matrix = nullptr;
                    float position[3]{}, normal[3]{0, 0, 0};
                    for (const Input& input : inputs) {
                        const AttrFormat* a = input.attribute < 26 ? &arrays.attr[input.attribute] : nullptr;
                        uint32_t index = 0;
                        if (input.type == 1) {
                            if (input.attribute > AttrTex7MtxIdx) {
                                throw Error("direct vertex data is not supported");
                            }
                            index = list.u8(at++);
                        } else if (input.type == 2) {
                            index = list.u8(at++);
                        } else {
                            index = list.u16(at);
                            at += 2;
                        }
                        if (input.attribute == AttrPnMtxIdx) {
                            matrix = &drawMatrix(matrices.at(index / 3));
                        } else if (input.attribute == AttrPos) {
                            for (uint32_t c = 0; c < 2 + a->count; c++) {
                                position[c] = arrays.component(*a, index * (2 + a->count) + c);
                            }
                        } else if (input.attribute == AttrNrm || input.attribute == AttrNbt) {
                            const uint32_t stride = a->count == 0 ? 3 : 9;
                            for (uint32_t c = 0; c < 3; c++) {
                                normal[c] = arrays.component(*a, index * stride + c);
                            }
                        } else if (input.attribute == AttrClr0) {
                            arrays.color(index, v.color);
                        } else if (input.attribute == AttrTex0 || input.attribute == AttrTex0 + 1) {
                            for (uint32_t c = 0; c < 1 + a->count; c++) {
                                v.uv[input.attribute - AttrTex0][c] =
                                    arrays.component(*a, index * (1 + a->count) + c);
                            }
                        }
                    }
                    const Matrix& m = matrix != nullptr ? *matrix : drawMatrix(matrices[0]);
                    for (int r = 0; r < 3; r++) {
                        v.position[r] = m[r][0] * position[0] + m[r][1] * position[1] + m[r][2] * position[2] + m[r][3];
                        v.normal[r] = m[r][0] * normal[0] + m[r][1] * normal[1] + m[r][2] * normal[2];
                    }
                    const float length = std::sqrt(v.normal[0] * v.normal[0] + v.normal[1] * v.normal[1] +
                                                   v.normal[2] * v.normal[2]);
                    for (float& c : v.normal) {
                        c = length > 0 ? c / length : 0;
                    }
                }
                const auto triangle = [&](size_t a, size_t b, size_t c) {
                    if (run[a] == run[b] || run[b] == run[c] || run[a] == run[c]) {
                        return;  // the stitches of the strips
                    }
                    shape.triangles.insert(shape.triangles.end(), {run[a], run[b], run[c]});
                };
                switch (command) {
                case 0x80:  // quads
                    for (size_t k = 0; k + 4 <= run.size(); k += 4) {
                        triangle(k, k + 1, k + 2);
                        triangle(k, k + 2, k + 3);
                    }
                    break;
                case 0x90:  // triangles
                    for (size_t k = 0; k + 3 <= run.size(); k += 3) {
                        triangle(k, k + 1, k + 2);
                    }
                    break;
                case 0x98:  // strip
                    for (size_t k = 0; k + 3 <= run.size(); k++) {
                        k % 2 == 0 ? triangle(k, k + 1, k + 2) : triangle(k + 1, k, k + 2);
                    }
                    break;
                case 0xA0:  // fan
                    for (size_t k = 1; k + 2 <= run.size(); k++) {
                        triangle(0, k, k + 1);
                    }
                    break;
                default:
                    throw Error("unsupported drawing command in a display list");
                }
            }
        }
        model.shapes.push_back(std::move(shape));
    }
    return model;
}

}  // namespace scenepack
