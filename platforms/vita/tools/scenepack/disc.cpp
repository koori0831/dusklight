#include "disc.hpp"

namespace scenepack {

std::string lower(std::string_view text) {
    std::string result(text);
    for (char& c : result) {
        if (c >= 'A' && c <= 'Z') {
            c += 'a' - 'A';
        }
    }
    return result;
}

Bytes decompressYaz0(View stream) {
    if (!stream.tag(0, "Yaz0")) {
        throw Error("not a Yaz0 stream");
    }
    const size_t size = stream.u32(4);
    if (size > 64u << 20) {
        throw Error("Yaz0 stream is too large");
    }
    Bytes out;
    out.reserve(size);
    size_t in = 16;
    while (out.size() < size) {
        const uint8_t code = stream.u8(in++);
        for (int bit = 7; bit >= 0 && out.size() < size; bit--) {
            if (code >> bit & 1) {
                out.push_back(stream.u8(in++));
                continue;
            }
            const uint16_t pair = stream.u16(in);
            in += 2;
            const size_t distance = (pair & 0xFFF) + 1;
            size_t length = pair >> 12;
            length = length == 0 ? size_t(stream.u8(in++)) + 18 : length + 2;
            if (distance > out.size()) {
                throw Error("damaged Yaz0 stream");
            }
            while (length-- != 0 && out.size() < size) {
                out.push_back(out[out.size() - distance]);
            }
        }
    }
    return out;
}

Archive::Archive(Bytes data) : mData(std::move(data)) {
    if (View(mData).tag(0, "Yaz0")) {
        mData = decompressYaz0(mData);
    }
    const View view(mData);
    if (!view.tag(0, "RARC")) {
        throw Error("not a RARC archive");
    }
    const size_t files = view.u32(0x0C) + 0x20;
    const uint32_t entryCount = view.u32(0x28);
    const size_t entries = view.u32(0x2C) + 0x20;
    const size_t names = view.u32(0x34) + 0x20;
    for (uint32_t i = 0; i < entryCount; i++) {
        const View entry = view.sub(entries + 0x14 * size_t(i), 0x14);
        const uint32_t type = entry.u32(4);
        if (type >> 24 & 2) {  // directory
            continue;
        }
        const size_t offset = files + entry.u32(8), size = entry.u32(12);
        view.at(offset, size);
        mFiles.emplace(lower(view.string(names + (type & 0xFFFFFF))), std::pair(offset, size));
    }
}

std::optional<View> Archive::find(std::string_view name) const {
    const auto it = mFiles.find(lower(name));
    if (it == mFiles.end()) {
        return std::nullopt;
    }
    return View(mData).sub(it->second.first, it->second.second);
}

Disc::Disc(const std::string& path) : mStream(path, std::ios::binary) {
    if (!mStream) {
        throw Error("cannot open " + path);
    }
    mStream.seekg(0, std::ios::end);
    mSize = uint64_t(mStream.tellg());
    const Bytes header = read(0, 0x440);
    const View view(header);
    if (view.u32(0x1C) != 0xC2339F3D) {
        throw Error(path + " is not a plain GameCube disc image (.iso)");
    }
    mId.assign(reinterpret_cast<const char*>(view.at(0, 6)), 6);

    const Bytes table = read(view.u32(0x424), view.u32(0x428));
    const View fst(table);
    const uint32_t count = fst.u32(8);
    const size_t names = size_t(count) * 12;
    std::vector<std::pair<uint32_t, std::string>> folders{{count, ""}};
    for (uint32_t i = 1; i < count; i++) {
        while (folders.back().first <= i && folders.size() > 1) {
            folders.pop_back();
        }
        const View entry = fst.sub(size_t(i) * 12, 12);
        const std::string name =
            folders.back().second + "/" + fst.string(names + (entry.u32(0) & 0xFFFFFF));
        if (entry.u8(0) != 0) {
            folders.emplace_back(entry.u32(8), name);
        } else {
            mFiles.emplace(name, std::pair(entry.u32(4), entry.u32(8)));
        }
    }
}

Bytes Disc::read(uint64_t offset, uint32_t size) {
    if (offset > mSize || size > mSize - offset) {
        throw Error("the disc image is cut short");
    }
    Bytes data(size);
    mStream.seekg(std::streamoff(offset));
    mStream.read(reinterpret_cast<char*>(data.data()), std::streamsize(size));
    if (!mStream) {
        throw Error("cannot read the disc image");
    }
    return data;
}

Bytes Disc::read(const std::string& path) {
    const auto it = mFiles.find(path);
    if (it == mFiles.end()) {
        throw Error(path + " is not on the disc");
    }
    return read(it->second.first, it->second.second);
}

}  // namespace scenepack
