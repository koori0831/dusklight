// The part of the mod loader that the console can do. A mod is a zip archive, and what is in its
// folder "overlay" takes the place of the files of the disc with the same path. The code in a mod
// is for the processors of PCs, and stays out.
#include "mods.hpp"

#include "dusk/logging.h"
#include "log.hpp"

#include <aurora/dvd.h>

#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <zlib.h>

#include <algorithm>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr std::string_view OverlayFolder = "overlay/", TextureFolder = "textures/";

/** A file inside of an archive. */
struct PackedFile {
    SceUID archive;
    std::string name;
    uint64_t header;  // where the archive describes the file a second time, right before its bytes
    uint32_t packedSize, size;
    bool isDeflated;
};

/** Never moves nor goes away: Aurora keeps pointers to the files. */
std::deque<PackedFile> s_files;

// ---------------------------------------------------------------------------------------------
// Zip archives. All numbers have their low byte first.

constexpr uint32_t EndMagic = 0x06054B50, EndSize = 22, LongestComment = 0xFFFF;
constexpr uint32_t EntryMagic = 0x02014B50, EntrySize = 46;
constexpr uint32_t HeaderMagic = 0x04034B50, HeaderSize = 30;
constexpr uint16_t Stored = 0, Deflated = 8;

template <typename T>
T number(const uint8_t* bytes) {
    T value;
    std::memcpy(&value, bytes, sizeof value);
    return value;
}

bool read_at(SceUID file, uint64_t offset, void* out, size_t length) {
    return sceIoPread(file, out, length, offset) == SceSSize(length);
}

/** The list of all files is at the end of an archive. */
bool list_files(SceUID archive, std::vector<PackedFile>& files) {
    const SceOff length = sceIoLseek(archive, 0, SCE_SEEK_END);
    if (length < SceOff(EndSize)) {
        return false;
    }
    std::vector<uint8_t> tail(size_t(std::min<SceOff>(length, EndSize + LongestComment)));
    if (!read_at(archive, length - tail.size(), tail.data(), tail.size())) {
        return false;
    }
    size_t end = tail.size() - EndSize;
    while (number<uint32_t>(&tail[end]) != EndMagic) {
        if (end-- == 0) {
            return false;
        }
    }
    const uint32_t count = number<uint16_t>(&tail[end + 10]), listSize = number<uint32_t>(&tail[end + 12]);
    const uint32_t listStart = number<uint32_t>(&tail[end + 16]);
    if (uint64_t(listStart) + listSize > uint64_t(length)) {
        return false;
    }
    std::vector<uint8_t> list(listSize);
    if (!read_at(archive, listStart, list.data(), list.size())) {
        return false;
    }
    size_t at = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (at + EntrySize > list.size() || number<uint32_t>(&list[at]) != EntryMagic) {
            return false;
        }
        const uint8_t* entry = &list[at];
        const uint16_t method = number<uint16_t>(entry + 10), nameLength = number<uint16_t>(entry + 28);
        at += EntrySize + nameLength + number<uint16_t>(entry + 30) + number<uint16_t>(entry + 32);
        if (at > list.size()) {
            return false;
        }
        std::string name(reinterpret_cast<const char*>(entry + EntrySize), nameLength);
        if (name.empty() || name.back() == '/') {
            continue;
        }
        if (method != Stored && method != Deflated) {
            DuskLog.warn("{} is packed in a way that this version does not know", name);
            continue;
        }
        files.push_back({archive, std::move(name), number<uint32_t>(entry + 42), number<uint32_t>(entry + 20), number<uint32_t>(entry + 24), method == Deflated});
    }
    return true;
}

// ---------------------------------------------------------------------------------------------
// Files that the game has open

/**
 * A deflated file is unpacked as a whole. Of others, a piece is in memory: the game asks for a few
 * KiB at a time, and the memory card is only fast with more.
 */
class OpenFile {
public:
    static std::unique_ptr<OpenFile> open(const PackedFile& file) {
        uint8_t header[HeaderSize];
        if (!read_at(file.archive, file.header, header, sizeof header) || number<uint32_t>(header) != HeaderMagic) {
            return nullptr;
        }
        std::unique_ptr<OpenFile> result(new OpenFile(file));
        result->m_start = file.header + HeaderSize + number<uint16_t>(header + 26) + number<uint16_t>(header + 28);
        if (file.isDeflated && !result->unpack()) {
            return nullptr;
        }
        return result;
    }

    int64_t read(uint8_t* out, size_t length) {
        length = std::min<size_t>(length, m_file.size - m_position);
        size_t done = 0;
        while (done < length) {
            if (m_position < m_pieceStart || m_position >= m_pieceStart + m_piece.size()) {
                if (!load_piece()) {
                    return -1;
                }
            }
            const size_t inside = m_position - m_pieceStart, part = std::min(length - done, m_piece.size() - inside);
            std::memcpy(out + done, &m_piece[inside], part);
            done += part;
            m_position += uint32_t(part);
        }
        return int64_t(done);
    }

    int64_t seek(int64_t offset, int32_t whence) {
        const int64_t base = whence == 0 ? 0 : whence == 1 ? m_position : m_file.size;
        m_position = uint32_t(std::clamp<int64_t>(base + offset, 0, m_file.size));
        return m_position;
    }

private:
    static constexpr uint32_t PieceSize = 128 * 1024;

    explicit OpenFile(const PackedFile& file) : m_file(file) {}

    bool load_piece() {
        m_pieceStart = m_position;
        m_piece.resize(std::min(PieceSize, m_file.size - m_position));
        if (!read_at(m_file.archive, m_start + m_position, m_piece.data(), m_piece.size())) {
            m_piece.clear();
            return false;
        }
        return true;
    }

    bool unpack() {
        std::vector<uint8_t> packed(m_file.packedSize);
        m_piece.resize(m_file.size);
        if (!read_at(m_file.archive, m_start, packed.data(), packed.size())) {
            return false;
        }
        z_stream stream{};
        stream.next_in = packed.data();
        stream.avail_in = packed.size();
        stream.next_out = m_piece.data();
        stream.avail_out = m_piece.size();
        if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) {
            return false;
        }
        const int result = inflate(&stream, Z_FINISH);
        inflateEnd(&stream);
        return result == Z_STREAM_END && stream.total_out == m_file.size;
    }

    const PackedFile& m_file;
    uint64_t m_start = 0;
    uint32_t m_position = 0, m_pieceStart = 0;
    std::vector<uint8_t> m_piece;
};

constexpr AuroraOverlayCallbacks Callbacks = {
    .open = [](void* file) -> void* {
        const PackedFile& packed = *static_cast<const PackedFile*>(file);
        auto opened = OpenFile::open(packed);
        if (opened == nullptr) {
            DuskLog.error("Could not read {} of a mod", packed.name);
        }
        return opened.release();
    },
    .close = [](void* file) { delete static_cast<OpenFile*>(file); },
    .read = [](void* file, uint8_t* out, size_t length) { return static_cast<OpenFile*>(file)->read(out, length); },
    .seek = [](void* file, int64_t offset, int32_t whence) { return static_cast<OpenFile*>(file)->seek(offset, whence); },
};

// ---------------------------------------------------------------------------------------------

/** The paths of the mods in a folder, by name. */
std::vector<std::string> find_mods(const std::string& folder) {
    std::vector<std::string> found;
    const SceUID directory = sceIoDopen(folder.c_str());
    if (directory < 0) {
        return found;
    }
    SceIoDirent entry{};
    while (sceIoDread(directory, &entry) > 0) {
        if (std::string_view(entry.d_name).ends_with(".dusk")) {
            found.push_back(folder + "/" + entry.d_name);
        }
    }
    sceIoDclose(directory);
    std::sort(found.begin(), found.end());
    return found;
}

void add_mod(const std::string& path) {
    const SceUID archive = sceIoOpen(path.c_str(), SCE_O_RDONLY, 0);
    std::vector<PackedFile> files;
    if (archive < 0 || !list_files(archive, files)) {
        DuskLog.error("Not a mod: {}", path);
        if (archive >= 0) {
            sceIoClose(archive);
        }
        return;
    }
    size_t replaced = 0, textures = 0;
    bool hasCode = false;
    for (PackedFile& file : files) {
        const std::string_view name = file.name;
        if (name.starts_with(OverlayFolder)) {
            s_files.push_back(std::move(file));
            replaced++;
        } else if (name.starts_with(TextureFolder)) {
            textures++;
        } else if (name.ends_with(".so") || name.ends_with(".dll") || name.ends_with(".dylib") || name.ends_with(".luau")) {
            hasCode = true;
        }
    }
    DuskLog.info("Mod {}: {} files in place of those of the disc", path, replaced);
    if (hasCode || textures > 0) {
        DuskLog.warn("Mod {}: its {}does not work on this console yet", path, hasCode ? "code " : "textures ");
    }
}

}  // namespace

void vita::load_mods() {
    // With two mods for the same file, the later one counts.
    for (const std::string folder : {std::string("app0:mods"), std::string(DataFolder) + "/mods"}) {
        for (const std::string& path : find_mods(folder)) {
            add_mod(path);
        }
    }
    if (s_files.empty()) {
        return;
    }
    std::vector<AuroraOverlayFile> files;
    for (PackedFile& file : s_files) {
        // The path starts with the slash behind the name of the folder.
        files.push_back({file.name.c_str() + OverlayFolder.size() - 1, &file, file.size});
    }
    aurora_dvd_overlay_callbacks(&Callbacks);
    aurora_dvd_overlay_files(files.data(), files.size(), nullptr);
}
