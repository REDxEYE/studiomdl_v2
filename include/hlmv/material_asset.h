#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

namespace hlmv
{
// A snapshot is immutable after publication. Hosts can update assets without touching a viewer's GL context.
// Apple libc++ does not provide std::atomic<std::shared_ptr<T>>. Lock only to copy or swap the snapshot.
template<class T>
class AssetSnapshot
{
public:
    explicit AssetSnapshot(std::shared_ptr<const T> value = {}) : m_value(std::move(value)) {}

    std::shared_ptr<const T> load() const
    {
        const std::lock_guard lock(m_mutex);
        return m_value;
    }

    void store(std::shared_ptr<const T> value)
    {
        const std::lock_guard lock(m_mutex);
        m_value.swap(value);
    }

private:
    mutable std::mutex m_mutex;
    std::shared_ptr<const T> m_value;
};

struct LazyTextureFile
{
    std::mutex mutex;
    std::shared_ptr<const std::string> bytes;
};

struct TextureContent
{
    enum class Kind { File, Game, Vtf, Pixels };
    Kind kind;
    std::string source; // file path or game name
    std::shared_ptr<const std::string> bytes; // optional lazy file data; required for Vtf and Pixels
    bool srgb = false; // explicit sampling color space for Pixels
    int width = 0, height = 0;
    std::uint64_t revision = 0;
    // Game textures can resolve to different files. Track the most recent binding's dimensions.
    std::shared_ptr<std::atomic<std::uint32_t>> gameSize; // also fills size on first binding of a lazy file
    std::shared_ptr<LazyTextureFile> lazyFile;

    std::shared_ptr<const std::string> fileBytes() const; // for Kind::File only
};
using TextureAsset = AssetSnapshot<TextureContent>;

using TextureSnapshots = std::map<std::string, std::shared_ptr<const TextureContent>, std::less<>>;

struct MaterialContent
{
    std::string vmt;
    std::string path;
    std::map<std::string, std::shared_ptr<TextureAsset>, std::less<>> textures; // VMT texture tokens -> assets
};
// Null content selects the model's original VMT.
using MaterialAsset = AssetSnapshot<MaterialContent>;
}
