#pragma once
/** GameCube disc images (plain ISO), Yaz0 streams and RARC archives. */
#include <fstream>
#include <map>
#include <optional>

#include "bytes.hpp"

namespace scenepack {

Bytes decompressYaz0(View stream);

class Archive {
public:
    /** Takes a RARC archive, or one in a Yaz0 stream. */
    explicit Archive(Bytes data);

    /** The file with this name in any folder of the archive. The game looks files up without case. */
    std::optional<View> find(std::string_view name) const;

private:
    Bytes mData;
    std::map<std::string, std::pair<size_t, size_t>> mFiles;
};

class Disc {
public:
    explicit Disc(const std::string& path);

    const std::string& id() const { return mId; }
    bool has(const std::string& path) const { return mFiles.count(path) != 0; }
    Bytes read(const std::string& path);

private:
    Bytes read(uint64_t offset, uint32_t size);

    std::ifstream mStream;
    uint64_t mSize = 0;
    std::string mId;
    std::map<std::string, std::pair<uint32_t, uint32_t>> mFiles;
};

std::string lower(std::string_view text);

}  // namespace scenepack
