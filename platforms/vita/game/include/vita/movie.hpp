#pragma once
/** Pictures of THP movies, decoded by the JPEG hardware of the console. */
#include <cstdint>

namespace vita {

/**
 * Decodes one picture to three textures of the format GX_TF_I8, as THPVideoDecode does.
 * `size` is that of the picture in the file. Gives 0, or an error of THPVideoDecode.
 */
int32_t decode_movie_picture(const uint8_t* picture, uint32_t size, uint8_t* y, uint8_t* u, uint8_t* v) noexcept;

}  // namespace vita
