#include "vita/movie.hpp"

#include <algorithm>
#include <arm_neon.h>
#include <cstring>

#include <dolphin/thp.h>
#include <psp2/jpeg.h>
#include <psp2/kernel/sysmem.h>

#include "internal.hpp"

namespace {

constexpr aurora::Module Log{"movie"};

// The hardware needs memory in one piece, and nothing here may be in the caches.
constexpr uint32_t MemorySize = 1024 * 1024, InputSize = 256 * 1024;
constexpr int NoConversion = -1, WithHuffmanTables = 0, MainMemory = 1;
constexpr uint8_t Marker = 0xFF, EndOfImage = 0xD9, StartOfScan = 0xDA;

// The header of the SDK has the parameters in another order.
using Decode = int (*)(const uint8_t* jpeg, SceSize size, uint8_t* planes, SceSize planesSize, int mode,
                       void* coefficients, SceSize coefficientsSize);

/** Null if the hardware cannot be used. */
uint8_t* start_hardware() {
    void* memory = nullptr;
    const SceUID block = sceKernelAllocMemBlock("movie", SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW, MemorySize, nullptr);
    if (block < 0 || sceKernelGetMemBlockBase(block, &memory) < 0) {
        Log.error("No memory for the JPEG hardware: 0x{:08X}", uint32_t(block));
        return nullptr;
    }
    const SceJpegMJpegInitParam parameters{.size = sizeof(parameters), .decoderCount = 1, .options = MainMemory};
    if (const int result = sceJpegInitMJpegWithParam(&parameters); result < 0) {
        Log.error("The JPEG hardware does not start: 0x{:08X}", uint32_t(result));
        sceKernelFreeMemBlock(block);
        return nullptr;
    }
    Log.info("The JPEG hardware decodes the pictures of movies");
    return static_cast<uint8_t*>(memory);
}

/** THP leaves out the zero that follows each 0xFF in the data of a JPEG picture. Gives the new size, or 0. */
uint32_t write_jpeg(const uint8_t* picture, uint32_t size, uint8_t* out) {
    uint32_t end = size;
    while (end >= 2 && (picture[end - 2] != Marker || picture[end - 1] != EndOfImage)) {
        end--;
    }
    uint32_t start = 2;
    for (bool scan = false; !scan;) {
        if (start + 4 > end || picture[start] != Marker) {
            return 0;
        }
        scan = picture[start + 1] == StartOfScan;
        start += 2 + (picture[start + 2] << 8 | picture[start + 3]);
    }
    if (start + 2 > end) {
        return 0;
    }
    end -= 2;
    const uint8_t* const limit = out + InputSize - 4;
    uint8_t* const first = out;
    std::memcpy(out, picture, start);
    out += start;
    for (const uint8_t* from = picture + start; from != picture + end;) {
        const void* const found = std::memchr(from, Marker, picture + end - from);
        const uint8_t* const next = found != nullptr ? static_cast<const uint8_t*>(found) + 1 : picture + end;
        if (out + (next - from) > limit) {
            return 0;
        }
        std::memcpy(out, from, next - from);
        out += next - from;
        from = next;
        if (found != nullptr) {
            *out++ = 0;
        }
    }
    *out++ = Marker;
    *out++ = EndOfImage;
    return out - first;
}

/** To the tiles of 8 x 4 texels of GX_TF_I8. The width is a multiple of 8. */
void write_tiles(const uint8_t* plane, uint32_t pitch, uint32_t width, uint32_t height, uint8_t* out) {
    constexpr uint32_t TileWidth = 8, TileHeight = 4, TileSize = TileWidth * TileHeight;
    for (uint32_t y = 0; y < height; y++) {
        uint8_t* tile = out + y / TileHeight * TileHeight * width + y % TileHeight * TileWidth;
        const uint8_t* const row = plane + y * pitch;
        uint32_t x = 0;
        // Memory without a cache is best read in large pieces.
        for (; x + 32 <= width; x += 32, tile += 4 * TileSize) {
            const uint8x8x4_t texels = vld1_u8_x4(row + x);
            vst1_u8(tile, texels.val[0]);
            vst1_u8(tile + TileSize, texels.val[1]);
            vst1_u8(tile + 2 * TileSize, texels.val[2]);
            vst1_u8(tile + 3 * TileSize, texels.val[3]);
        }
        for (; x < width; x += TileWidth, tile += TileSize) {
            vst1_u8(tile, vld1_u8(row + x));
        }
    }
}

bool decode_with_hardware(const uint8_t* picture, uint32_t size, uint8_t* const (&out)[3]) {
    static uint8_t* const s_memory = start_hardware();
    if (s_memory == nullptr) {
        return false;
    }
    const uint32_t jpegSize = write_jpeg(picture, size, s_memory);
    if (jpegSize == 0) {
        return false;
    }
    SceJpegOutputInfo info{};
    int result = sceJpegGetOutputInfo(s_memory, jpegSize, NoConversion, WithHuffmanTables, &info);
    uint8_t* const planes = s_memory + InputSize;
    const uint32_t planesSize = (info.outputSize + 255) & ~255u, coefficientsSize = info.unk_0x10;
    if (result >= 0 && (info.width % 16 != 0 || InputSize + planesSize + coefficientsSize > MemorySize)) {
        result = -1;
    }
    if (result >= 0) {
        result = reinterpret_cast<Decode>(&sceJpegDecodeMJpegYCbCr)(s_memory, jpegSize, planes, planesSize,
            WithHuffmanTables, coefficientsSize != 0 ? planes + planesSize : nullptr, coefficientsSize);
    }
    static int s_reported = 0;
    if (result < 0) {
        if (s_reported != result) {
            s_reported = result;
            Log.error("The JPEG hardware cannot decode a picture of {} x {}: 0x{:08X}", info.width, info.height, uint32_t(result));
        }
        return false;
    }
    const uint8_t* plane = planes;
    for (int i = 0; i < 3; i++) {
        const int half = i == 0 ? 1 : 2;
        write_tiles(plane, info.pitch[i].x, info.width / half, info.height / half, out[i]);
        plane += info.pitch[i].x * info.pitch[i].y;
    }
    return true;
}

}  // namespace

int32_t vita::decode_movie_picture(const uint8_t* picture, uint32_t size, uint8_t* y, uint8_t* u, uint8_t* v) noexcept {
    return decode_with_hardware(picture, size, {y, u, v}) ? 0 : THPVideoDecode(picture, y, u, v, nullptr);
}
