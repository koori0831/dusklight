/**
 * Writes the Cg text of every shader in a shaders.list, for make_package.py to compile on a PC.
 *
 *     shadertext shaders.list shaders.cg
 *
 * For each shader the file has a line with its name and the length of the text, and then the text. The
 * name is the one that the game looks for: the hash of the text, and frag or vert.
 */
#include <cstdio>
#include <fstream>
#include <iterator>
#include <unordered_set>
#include <vector>

#include <xxhash.h>

#include "../../game/gx/shader_list_format.hpp"

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "shadertext shaders.list shaders.cg\n");
        return 2;
    }
    std::ifstream in(argv[1], std::ios::binary);
    const std::vector<uint8_t> list((std::istreambuf_iterator<char>(in)), {});
    std::ofstream out(argv[2], std::ios::binary);
    std::unordered_set<uint64_t> known;
    const bool usable = vita::gx::read_keys(list, [&](vita::gx::ListedKind kind, const uint8_t* key, uint32_t size) {
        const std::string text = vita::gx::write_shader(kind, key, size);
        const uint64_t hash = XXH3_64bits(text.data(), text.size());
        if (known.insert(hash).second) {
            char name[64];
            std::snprintf(name, sizeof name, "%016llx.%s %zu\n", static_cast<unsigned long long>(hash),
                          vita::gx::is_fragment(kind) ? "frag" : "vert", text.size());
            out << name << text;
        }
    });
    if (!usable) {
        std::fprintf(stderr, "%s is no list of shaders, or one of another version\n", argv[1]);
        return 1;
    }
    out.close();
    if (!out) {
        std::fprintf(stderr, "cannot write %s\n", argv[2]);
        return 1;
    }
    std::printf("%zu shaders\n", known.size());
}
