#include "game_filesystem.h"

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

#include "filesystem.h"
#include "filesystem/stdfile.h"
#include "filesystem_init.h"
#include "interfaces/interfaces.h"
#include "tier1_v2/path_utils.hpp"
#include "tier1_v2/string_utils.hpp"

namespace
{
namespace fs = std::filesystem;
using vstd::paths::to_fs;

bool Exists(std::string_view path)
{
    std::error_code ec;
    return fs::exists(to_fs(path), ec);
}

// `path` as given, or its case-insensitive match (FS_ResolvePathCaseInsensitive), as the SDK's CStdFile opens it.
std::string ResolveCase(std::string_view path)
{
    if (Exists(path))
        return std::string(path);
    std::string resolved;
    return FS_ResolvePathCaseInsensitive(std::string(path).c_str(), resolved) ? resolved : std::string(path);
}

// Absolute, normalised, '/'-separated, no trailing separator (QDir::absolutePath).
std::string AbsolutePath(std::string_view path)
{
    auto out = vstd::paths::make_absolute_path(path);
    vstd::paths::fix_slashes(out, '/');
    if (out.size() > 1 && out.back() == '/')
        out.pop_back();
    return out;
}

// Directory above `path`: "/" for a top-level entry.
std::string Parent(std::string_view path)
{
    const auto up = vstd::paths::parent(path);
    return up.empty() ? "/" : std::string(up);
}

struct FileCloser
{
    void operator()(std::FILE *file) const { std::fclose(file); }
};
using FilePtr = std::unique_ptr<std::FILE, FileCloser>;

const char *Errno() { return std::strerror(errno); }
} // namespace

void ThrowAssetError(std::string_view path, std::string_view reason)
{
    throw std::runtime_error(std::string(path) + ": " + std::string(reason));
}

std::string ReadAssetFile(std::string_view path, std::int64_t limit)
{
    const auto resolved = ResolveCase(path);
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

GameFileSystem GameFileSystem::ForModel(std::string_view modelPath)
{
    auto root = Parent(AbsolutePath(modelPath));
    while (!vstd::iequals(vstd::paths::file_name(root), "models"))
    {
        if (root == "/" || root.empty() || (root.size() == 2 && root[1] == ':'))
            ThrowAssetError(modelPath, "expected the model under a game directory's models/ folder");
        root = Parent(root);
    }
    return GameFileSystem(Parent(root));
}

// Mounts the SDK filesystem's GAME paths like the engine: SFM runs -game usermod, whose gameinfo.txt mounts every mod,
// so its usermod/gameinfo.txt wins over the model's own mod. Remounts only when the mod changes.
// shortcut: a gameinfo.txt without FileSystem/SearchPaths ends the process (filesystem_init's Error); make its
// errors recoverable if broken mods turn up.
GameFileSystem::GameFileSystem(std::string_view modDir)
{
    static std::string mounted;
    const auto mod = AbsolutePath(modDir);
    if (mod == mounted)
        return;
    const auto root = Parent(mod);
    const auto usermod = vstd::paths::join(root, "usermod");
    const auto gameInfoDir = Exists(usermod + "/gameinfo.txt") ? usermod : mod;
    g_pFullFileSystem->RemoveAllSearchPaths();
    if (Exists(gameInfoDir + "/gameinfo.txt"))
        FileSystem_LoadSearchPaths(g_pFullFileSystem, gameInfoDir, root);
    // The model's own mod even when the gameinfo does not list it.
    g_pFullFileSystem->AddSearchPath(mod, IBaseFileSystem::PathID::Game, PATH_ADD_TO_TAIL);
    mounted = mod;
}

std::vector<std::string> GameFileSystem::dirs() const
{
    const int length = g_pFullFileSystem->GetSearchPath(IBaseFileSystem::PathID::Game, false, nullptr, 0);
    std::string paths(length, '\0');
    g_pFullFileSystem->GetSearchPath(IBaseFileSystem::PathID::Game, false, paths.data(), length);
    std::erase(paths, '\0');
    std::vector<std::string> out;
    for (const auto part : vstd::split(paths, ";"))
        if (!part.empty())
            out.emplace_back(part);
    return out;
}

std::string GameFileSystem::Find(std::string_view relative) const
{
    // The engine filesystem collapses "dir//../name" (MDL texture names may climb out of $cdmaterials).
    std::string slashed(relative);
    vstd::paths::fix_slashes(slashed, '/');
    if (vstd::paths::is_absolute(slashed))
        return {};
    std::vector<std::string_view> parts;
    for (const auto part : vstd::split(slashed, "/"))
    {
        if (part.empty() || part == ".")
            continue;
        if (part != ".." || parts.empty() || parts.back() == "..")
            parts.push_back(part);
        else
            parts.pop_back();
    }
    if (parts.empty() || parts.front() == "..")
        return {};
    std::string clean(parts.front());
    for (size_t i = 1; i < parts.size(); ++i)
        clean.append("/").append(parts[i]);
    char path[MAX_PATH];
    if (!g_pFullFileSystem->RelativePathToFullPath(clean.c_str(), IBaseFileSystem::PathID::Game, path, sizeof(path)))
        return {};
    return ResolveCase(path);
}

std::string GameFileSystem::FindMaterial(std::string_view relative) const { return Find(std::string("materials/").append(relative)); }
