#include "game_filesystem.h"

#include <algorithm>
#include <filesystem>

#include "filesystem.h"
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

} // namespace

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
// so its usermod/gameinfo.txt wins over the model's own mod. Remounts when the mod changes or the shared filesystem no
// longer has it (an in-process compile resets the search paths).
// shortcut: a gameinfo.txt without FileSystem/SearchPaths ends the process (filesystem_init's Error); make its
// errors recoverable if broken mods turn up.
GameFileSystem::GameFileSystem(std::string_view modDir)
    : m_hasGame(true)
{
    static std::string mounted;
    const auto mod = AbsolutePath(modDir);
    if (mod == mounted && std::ranges::any_of(dirs(), [&](const std::string &dir) { return AbsolutePath(dir) == mod; }))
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
    if (!m_hasGame)
        return {};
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
    if (!m_hasGame)
        return {};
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
    return ResolveAssetPath(path);
}

std::string GameFileSystem::FindMaterial(std::string_view relative) const { return Find(std::string("materials/").append(relative)); }
