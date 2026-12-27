// Reads the disc image. The counterpart on the desktop is the library nod, which also reads
// compressed images. This one takes plain .iso files, straight from the system: the C library would
// cut every read into pieces of one KiB.
#include "nod.hpp"

#include <nod.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <vita/profile.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace {

constexpr uint32_t GameCubeMagic = 0xC2339F3D, MagicOffset = 0x1C, HeaderSize = 0x440;
constexpr uint32_t DolOffsetField = 0x420, FstOffsetField = 0x424, FstSizeField = 0x428;
constexpr uint32_t FstEntrySize = 12;
constexpr uint32_t DolHeaderSize = 0x100, DolSections = 18, DolSizesOffset = 0x90;

uint32_t read32(const uint8_t* p) {
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

std::string s_path;

/**
 * Keeps what follows a small read. The game unpacks files from the disc in pieces of 16 KiB, and
 * reads tables a few bytes at a time, while the memory card is only fast with large pieces.
 */
class ReadAhead {
public:
    int64_t read(SceUID file, uint64_t offset, uint8_t* out, size_t length) {
        size_t done = 0;
        while (done < length) {
            const uint64_t at = offset + done;
            const Window* window = find(at);
            if (window == nullptr) {
                if (length - done >= WindowSize) {
                    const size_t whole = (length - done) & ~size_t(Alignment - 1);
                    const int64_t got = system_read(file, at, out + done, whole);
                    if (got <= 0) {
                        return got < 0 ? got : int64_t(done);
                    }
                    done += size_t(got);
                    continue;
                }
                window = fill(file, at);
                if (window == nullptr) {
                    return -1;
                }
            }
            const size_t inside = size_t(at - window->start);
            if (inside >= window->length) {
                return int64_t(done);  // the end of the image
            }
            const size_t part = std::min(length - done, window->length - inside);
            std::memcpy(out + done, window->data.get() + inside, part);
            done += part;
        }
        return int64_t(done);
    }

private:
    static constexpr size_t WindowSize = 128 * 1024, Alignment = 4096;
    /** Several files are read at the same time: the scene, music, and the sounds of the scene. */
    static constexpr int WindowCount = 6;

    struct Window {
        std::unique_ptr<uint8_t[]> data;
        uint64_t start = ~uint64_t(0);
        size_t length = 0;
        uint32_t used = 0;
    };

    static int64_t system_read(SceUID file, uint64_t offset, void* out, size_t length) {
        const uint64_t start = sceKernelGetProcessTimeWide();
        const int64_t got = sceIoPread(file, out, length, offset);
        vita::profile::count_disc_read(uint32_t(std::max<int64_t>(got, 0)), uint32_t(sceKernelGetProcessTimeWide() - start));
        return got;
    }

    const Window* find(uint64_t offset) {
        for (Window& window : m_windows) {
            if (offset >= window.start && offset - window.start < WindowSize) {
                window.used = ++m_clock;
                return &window;
            }
        }
        return nullptr;
    }

    const Window* fill(SceUID file, uint64_t offset) {
        Window& window = *std::min_element(m_windows.begin(), m_windows.end(), [](const Window& a, const Window& b) {
            return a.used < b.used;
        });
        if (window.data == nullptr) {
            window.data = std::make_unique<uint8_t[]>(WindowSize);
        }
        window.start = ~uint64_t(0);
        const uint64_t start = offset & ~uint64_t(Alignment - 1);
        const int64_t got = system_read(file, start, window.data.get(), WindowSize);
        if (got < 0) {
            return nullptr;
        }
        window.start = start;
        window.length = size_t(got);
        window.used = ++m_clock;
        return &window;
    }

    std::array<Window, WindowCount> m_windows;
    uint32_t m_clock = 0;
};

struct Disc {
    SceUID file = -1;
    std::mutex mutex;
    ReadAhead ahead;
    std::vector<uint8_t> header, fst, dol;

    ~Disc() {
        if (file >= 0) {
            sceIoClose(file);
        }
    }

    int64_t read(uint64_t offset, void* out, size_t length) {
        std::lock_guard lock(mutex);
        return ahead.read(file, offset, static_cast<uint8_t*>(out), length);
    }

    bool readAll(uint64_t offset, std::vector<uint8_t>& out, size_t length) {
        out.resize(length);
        return read(offset, out.data(), length) == int64_t(length);
    }

    uint32_t fstEntries() const { return read32(fst.data() + 8); }

    bool open() {
        if (!readAll(0, header, HeaderSize) || read32(header.data() + MagicOffset) != GameCubeMagic) {
            return false;
        }
        const uint32_t size = read32(header.data() + FstSizeField);
        return size >= FstEntrySize && readAll(read32(header.data() + FstOffsetField), fst, size) &&
               uint64_t(fstEntries()) * FstEntrySize < size;
    }

    bool loadDol() {
        if (!dol.empty()) {
            return true;
        }
        const uint32_t start = read32(header.data() + DolOffsetField);
        uint8_t dolHeader[DolHeaderSize];
        if (read(start, dolHeader, sizeof dolHeader) != int64_t(sizeof dolHeader)) {
            return false;
        }
        uint32_t size = DolHeaderSize;
        for (uint32_t i = 0; i < DolSections; i++) {
            size = std::max(size, read32(dolHeader + i * 4) + read32(dolHeader + DolSizesOffset + i * 4));
        }
        return readAll(start, dol, size);
    }
};

}  // namespace

void vita::set_disc_path(const std::string& path) {
    s_path = path;
}

struct NodHandle {
    std::shared_ptr<Disc> disc;
    uint64_t start = 0, length = 0, position = 0;
};

NodResult nod_disc_open_stream(const NodDiscStream* stream, const NodDiscOptions*, NodHandle** out) {
    auto disc = std::make_shared<Disc>();
    disc->file = sceIoOpen(s_path.c_str(), SCE_O_RDONLY, 0);
    if (disc->file < 0 || !disc->open()) {
        return NOD_RESULT_ERR;
    }
    const uint64_t length = stream->stream_len(stream->user_data);
    // The caller's own way to the file is not used further.
    if (stream->close != nullptr) {
        stream->close(stream->user_data);
    }
    *out = new NodHandle{std::move(disc), 0, length};
    return NOD_RESULT_OK;
}

NodResult nod_disc_open_partition_kind(NodHandle* disc, NodPartitionKind, const void*, NodHandle** out) {
    *out = new NodHandle{disc->disc, 0, disc->length};
    return NOD_RESULT_OK;
}

NodResult nod_disc_header(const NodHandle* disc, NodDiscHeader* out) {
    const uint8_t* header = disc->disc->header.data();
    std::memcpy(out->game_id, header, sizeof out->game_id);
    out->disc_num = header[6];
    out->disc_version = header[7];
    out->audio_streaming = header[8];
    out->audio_stream_buf_size = header[9];
    return NOD_RESULT_OK;
}

NodResult nod_partition_meta(NodHandle* partition, NodPartitionMeta* out) {
    if (!partition->disc->loadDol()) {
        return NOD_RESULT_ERR;
    }
    out->raw_dol = {partition->disc->dol.data(), partition->disc->dol.size()};
    return NOD_RESULT_OK;
}

NodResult nod_partition_open_file(NodHandle* partition, uint32_t index, NodHandle** out) {
    const Disc& disc = *partition->disc;
    if (index == 0 || index >= disc.fstEntries()) {
        return NOD_RESULT_ERR;
    }
    const uint8_t* entry = disc.fst.data() + index * FstEntrySize;
    if (entry[0] != 0) {
        return NOD_RESULT_ERR;
    }
    *out = new NodHandle{partition->disc, read32(entry + 4), read32(entry + 8)};
    return NOD_RESULT_OK;
}

void nod_partition_iterate_fst(NodHandle* partition, NodFstCallback callback, void* user_data) {
    const Disc& disc = *partition->disc;
    const uint32_t count = disc.fstEntries();
    const char* names = reinterpret_cast<const char*>(disc.fst.data() + count * FstEntrySize);
    uint32_t index = 1;
    while (index < count) {
        const uint8_t* entry = disc.fst.data() + index * FstEntrySize;
        index = callback(index, entry[0] != 0 ? NOD_NODE_KIND_DIRECTORY : NOD_NODE_KIND_FILE,
                         names + (read32(entry) & 0xFFFFFF), read32(entry + 8), user_data);
    }
}

int64_t nod_read(NodHandle* handle, void* out, size_t len) {
    if (handle->position >= handle->length) {
        return 0;
    }
    const size_t wanted = std::min<uint64_t>(len, handle->length - handle->position);
    const int64_t read = handle->disc->read(handle->start + handle->position, out, wanted);
    if (read > 0) {
        handle->position += read;
    }
    return read;
}

int64_t nod_seek(NodHandle* handle, int64_t offset, int32_t whence) {
    const int64_t base = whence == 0 ? 0 : whence == 1 ? int64_t(handle->position) : int64_t(handle->length);
    if (base + offset < 0) {
        return -1;
    }
    handle->position = base + offset;
    return int64_t(handle->position);
}

void nod_free(NodHandle* handle) {
    delete handle;
}
