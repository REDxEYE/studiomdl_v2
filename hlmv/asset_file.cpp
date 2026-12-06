#include "game_filesystem.h"
#include "material_asset.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <random>
#include <stdexcept>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#include "filesystem/stdfile.h"
#include "tier1_v2/path_utils.hpp"

namespace
{
namespace fs = std::filesystem;
using vstd::paths::to_fs;

struct FileCloser
{
    void operator()(std::FILE *file) const { std::fclose(file); }
};
using FilePtr = std::unique_ptr<std::FILE, FileCloser>;

const char *Errno() { return std::strerror(errno); }
}
// `path` as given, or its case-insensitive match (FS_ResolvePathCaseInsensitive), as the SDK's CStdFile opens it.
std::string ResolveAssetPath(std::string_view path)
{
    std::error_code ec;
    if (fs::exists(to_fs(path), ec))
        return std::string(path);
    std::string resolved;
    return FS_ResolvePathCaseInsensitive(std::string(path).c_str(), resolved) ? resolved : std::string(path);
}

void ThrowAssetError(std::string_view path, std::string_view reason)
{
    throw std::runtime_error(std::string(path) + ": " + std::string(reason));
}

std::string ReadAssetFile(std::string_view path, std::int64_t limit)
{
    const auto resolved = ResolveAssetPath(path);
    FilePtr file(vstd::paths::open_file(resolved, "rb"));
    if (!file)
        ThrowAssetError(path, Errno());
    std::error_code ec;
    const auto size = fs::file_size(to_fs(resolved), ec);
    if (ec)
        ThrowAssetError(path, ec.message());
    if (size > std::uintmax_t(limit))
        ThrowAssetError(path, "file exceeds preview size limit");
    std::string bytes(size, '\0');
    if (std::fread(bytes.data(), 1, size, file.get()) != size)
        ThrowAssetError(path, "incomplete read");
    return bytes;
}

std::shared_ptr<const std::string> hlmv::TextureContent::fileBytes() const
{
    if (bytes)
        return bytes;
    const auto read = [&] { return std::make_shared<const std::string>(ReadAssetFile(source, std::int64_t(1) << 30)); };
    if (!lazyFile)
        return read();
    const std::lock_guard lock(lazyFile->mutex);
    if (!lazyFile->bytes)
        lazyFile->bytes = read();
    return lazyFile->bytes;
}

void WriteAssetFile(std::string_view path, std::string_view bytes)
{
    std::error_code ec;
    auto target = to_fs(path);
    if (auto resolved = fs::weakly_canonical(target, ec); !ec)
        target = std::move(resolved);
    const auto status = fs::status(target, ec);
    const bool existed = !ec && fs::is_regular_file(status);

    // Exclusive create so a stale or foreign file is never overwritten.
    std::random_device random;
    fs::path temp;
    FilePtr file;
    for (int attempt = 0; attempt < 100 && !file; ++attempt)
    {
        const auto suffix = std::to_string(random());
        temp = target.parent_path() / (u8"." + target.filename().u8string() + u8".tmp" + std::u8string(suffix.begin(), suffix.end()));
        file.reset(vstd::paths::open_file(vstd::paths::to_utf8(temp), "wbx"));
        if (!file && errno != EEXIST)
            break;
    }
    if (!file)
        ThrowAssetError(path, Errno());

    const auto fail = [&](std::string_view reason) {
        file.reset();
        fs::remove(temp, ec);
        ThrowAssetError(path, reason);
    };
    if (std::fwrite(bytes.data(), 1, bytes.size(), file.get()) != bytes.size() || std::fflush(file.get()) != 0)
        fail(Errno());
#ifdef _WIN32
    if (_commit(_fileno(file.get())) != 0)
#else
    if (fsync(fileno(file.get())) != 0)
#endif
        fail(Errno());
    if (std::fclose(file.release()) != 0)
        fail(Errno());
    if (existed)
        fs::permissions(temp, status.permissions(), ec); // best effort, like QSaveFile
    fs::rename(temp, target, ec);
    if (ec)
        fail(ec.message());
}
