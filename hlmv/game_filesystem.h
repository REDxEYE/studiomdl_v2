#pragma once

// Glue over the SDK filesystem (libs/filesystem, g_pFullFileSystem) mounted from gameinfo.txt by
// filesystem_init: SFM's usermod/gameinfo.txt when present (SFM runs -game usermod, which mounts every mod), else the
// model's own mod. Lookups and reads match case-insensitively, like the SDK's CStdFile. All paths are UTF-8.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

class GameFileSystem
{
public:
    // Mounts the mod owning `modelPath` (the directory above its models/ folder). Throws std::runtime_error when
    // the model is not under a models/ folder.
    static GameFileSystem ForModel(std::string_view modelPath);
    explicit GameFileSystem(std::string_view modDir);
    GameFileSystem() = default; // host-only material, without game search paths

    std::vector<std::string> dirs() const; // GAME search paths, in order
    // `relative` (e.g. "materials/x.vmt") through the GAME search paths; empty when absent.
    std::string Find(std::string_view relative) const;
    std::string FindMaterial(std::string_view relative) const; // Find("materials/" + relative)

private:
    bool m_hasGame = false;
};

std::string ResolveAssetPath(std::string_view path);
[[noreturn]] void ThrowAssetError(std::string_view path, std::string_view reason);
// The whole file, matching `path` case-insensitively; throws std::runtime_error when unreadable or larger than
// `limit` bytes.
std::string ReadAssetFile(std::string_view path, std::int64_t limit);
// Replaces `path` (or the file a symlink there points to) with `bytes`: written to a temporary file beside it, flushed to
// disk and renamed over it, so a failed write leaves the old file intact. Keeps an existing file's permissions. Throws
// std::runtime_error with the path on failure.
void WriteAssetFile(std::string_view path, std::string_view bytes);
