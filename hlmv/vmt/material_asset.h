#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <string>

namespace hlmv
{
// A snapshot is immutable after publication. Hosts can update assets without touching a viewer's GL context.
struct TextureContent
{
    enum class Kind { File, Game, Vtf, Pixels };
    Kind kind;
    std::string source; // file path or game name
    std::shared_ptr<const std::string> bytes; // optional lazy file data; required for Vtf and Pixels
    bool srgb = false; // explicit sampling color space for Pixels
    int width = 0, height = 0;
    std::uint64_t revision = 0;
    // Game textures can resolve to different files. These dimensions describe the most recent binding.
    std::shared_ptr<std::atomic<std::uint32_t>> gameSize; // upper 16 bits: width; lower 16 bits: height
};
using TextureAsset = std::atomic<std::shared_ptr<const TextureContent>>;

using TextureSnapshots = std::map<std::string, std::shared_ptr<const TextureContent>, std::less<>>;

struct MaterialContent
{
    std::string vmt;
    std::string path;
    std::map<std::string, std::shared_ptr<TextureAsset>, std::less<>> textures; // VMT texture tokens -> assets
};
// Null content selects the model's original VMT.
using MaterialAsset = std::atomic<std::shared_ptr<const MaterialContent>>;
}
