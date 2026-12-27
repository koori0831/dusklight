#pragma once
/** Bounds-checked big-endian reads. The input is a user's disc image, so every offset is checked. */
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace scenepack {

struct Error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

using Bytes = std::vector<uint8_t>;

class View {
public:
    View() = default;
    View(const uint8_t* data, size_t size) : mData(data), mSize(size) {}
    View(const Bytes& bytes) : View(bytes.data(), bytes.size()) {}

    size_t size() const { return mSize; }
    const uint8_t* data() const { return mData; }

    const uint8_t* at(size_t offset, size_t count) const {
        if (offset > mSize || count > mSize - offset) {
            throw Error("read outside of the data: " + std::to_string(offset) + "+" +
                        std::to_string(count) + " of " + std::to_string(mSize));
        }
        return mData + offset;
    }

    View sub(size_t offset, size_t count) const { return View(at(offset, count), count); }
    View from(size_t offset) const { return View(at(offset, 0), mSize - offset); }

    uint8_t u8(size_t offset) const { return *at(offset, 1); }
    uint16_t u16(size_t offset) const {
        const uint8_t* p = at(offset, 2);
        return uint16_t(p[0] << 8 | p[1]);
    }
    int16_t s16(size_t offset) const { return int16_t(u16(offset)); }
    uint32_t u32(size_t offset) const {
        const uint8_t* p = at(offset, 4);
        return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
    }
    float f32(size_t offset) const {
        const uint32_t bits = u32(offset);
        float value;
        std::memcpy(&value, &bits, sizeof value);
        return value;
    }
    bool tag(size_t offset, std::string_view text) const {
        return offset <= mSize && text.size() <= mSize - offset &&
               std::memcmp(mData + offset, text.data(), text.size()) == 0;
    }
    std::string string(size_t offset) const {
        std::string text;
        while (const uint8_t c = u8(offset++)) {
            text += char(c);
        }
        return text;
    }

private:
    const uint8_t* mData = nullptr;
    size_t mSize = 0;
};

}  // namespace scenepack
