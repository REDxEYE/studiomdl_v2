#include "mdl_jiggle.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <memory>
#include <stdexcept>

#include "game_filesystem.h"
#include "studio.h"
#include "tier1_v2/path_utils.hpp"
#include "tier1_v2/string_utils.hpp"

static_assert(sizeof(JiggleParams) == sizeof(mstudiojigglebone_t));

void ReorientMdlJiggle(std::string &mdl, int selected);

namespace
{
namespace fs = std::filesystem;

[[noreturn]] void Fail(const std::string_view message) { throw std::runtime_error(std::string(message)); }

const studiohdr_t *Header(const std::string_view mdl)
{
    if (mdl.size() < sizeof(studiohdr_t))
        Fail("truncated MDL header");
    const auto *hdr = reinterpret_cast<const studiohdr_t *>(mdl.data());
    if (hdr->id != IDSTUDIOHEADER || hdr->version != STUDIO_VERSION || hdr->length < 0 ||
        size_t(hdr->length) != mdl.size() || mdl.size() % 4)
        Fail("expected an intact IDST MDL v49");
    if (hdr->numbones < 0 || hdr->numbones > MAXSTUDIOBONES || hdr->boneindex < 0 ||
        hdr->boneindex + std::int64_t(hdr->numbones) * std::int64_t(sizeof(mstudiobone_t)) > std::int64_t(mdl.size()))
        Fail("bone table outside the MDL");
    return hdr;
}

size_t BoneOffset(const studiohdr_t *hdr, int bone) { return size_t(hdr->boneindex) + size_t(bone) * sizeof(mstudiobone_t); }

bool IsJiggle(const mstudiobone_t &bone) { return bone.procindex != 0 && bone.proctype == ProcBoneType::Jiggle; }

// Strict read of exactly `path` (no case-insensitive lookup, unlike ReadAssetFile), so a write back goes to the file read.
std::string ReadFile(const std::string &path)
{
    const std::unique_ptr<std::FILE, decltype(&std::fclose)> file(vstd::paths::open_file(path, "rb"), &std::fclose);
    if (!file)
        Fail(path + ": " + std::strerror(errno));
    std::string bytes;
    char buffer[1 << 16];
    for (size_t read; (read = std::fread(buffer, 1, sizeof(buffer), file.get())) > 0;)
        bytes.append(buffer, read);
    if (std::ferror(file.get()))
        Fail(path + ": read error");
    return bytes;
}
} // namespace

std::vector<JiggleState> ReadJiggleStates(const std::string_view mdl)
{
    const auto *hdr = Header(mdl);
    std::vector<JiggleState> states(hdr->numbones);
    for (int i = 0; i < hdr->numbones; ++i)
        if (const auto *bone = hdr->pBone(i); bone->procindex)
            states[i] = IsJiggle(*bone) ? JiggleState::Jiggle : JiggleState::OtherProcedural;
    return states;
}

std::vector<std::optional<JiggleParams>> ReadJiggleBones(const std::string_view mdl)
{
    const auto *hdr = Header(mdl);
    std::vector<std::optional<JiggleParams>> rules(hdr->numbones);
    for (int i = 0; i < hdr->numbones; ++i)
        if (const auto *bone = hdr->pBone(i); IsJiggle(*bone))
        {
            const auto offset = std::int64_t(BoneOffset(hdr, i)) + bone->procindex;
            if (offset < 0 || offset + std::int64_t(sizeof(JiggleParams)) > std::int64_t(mdl.size()))
                Fail(std::format("jiggle rule of bone {} outside the MDL", i));
            std::memcpy(&rules[i].emplace(), mdl.data() + offset, sizeof(JiggleParams));
        }
    return rules;
}

bool ApplyJiggle(std::byte *mdl, JiggleStorage &storage, int bone, const std::optional<JiggleParams> &params)
{
    auto *hdr = reinterpret_cast<studiohdr_t *>(mdl);
    if (bone < 0 || bone >= hdr->numbones)
        Fail(std::format("bone {} out of range", bone));
    auto &target = const_cast<mstudiobone_t &>(*hdr->pBone(bone));
    const auto boneOffset = BoneOffset(hdr, bone);
    const bool jiggle = IsJiggle(target);
    if (target.procindex && !jiggle)
        return false;
    // studiomdl marks every procedural bone so bone setup always computes it.
    const auto procedural = [&](bool on) {
        const auto set = [&](BoneFlags &flags) { flags = on ? flags | BoneFlags::AlwaysProcedural : flags & ~BoneFlags::AlwaysProcedural; };
        set(target.flags);
        if (auto *linear = hdr->pLinearBones())
            set(*linear->pflags(bone));
    };
    if (!params)
    {
        if (jiggle)
        {
            const size_t slot = boneOffset + target.procindex;
            std::memset(mdl + slot, 0, sizeof(JiggleParams));
            storage.freed.push_back(slot);
            target.proctype = {};
            target.procindex = 0;
            procedural(false);
        }
        return true;
    }
    size_t slot;
    if (jiggle)
        slot = boneOffset + target.procindex;
    else if (!storage.freed.empty())
    {
        slot = storage.freed.back();
        storage.freed.pop_back();
    }
    else
    {
        if (storage.end + sizeof(JiggleParams) > storage.capacity)
            Fail("no room for another jiggle bone");
        slot = storage.end;
        storage.end += sizeof(JiggleParams);
    }
    std::memcpy(mdl + slot, &*params, sizeof(JiggleParams));
    target.proctype = ProcBoneType::Jiggle;
    target.procindex = int(std::int64_t(slot) - std::int64_t(boneOffset));
    procedural(true);
    return true;
}

int32_t MdlChecksum(const std::string_view mdl)
{
    constexpr size_t field = 8; // studiohdr_t::checksum, after id and version
    uint32_t sum = 0;
    for (size_t offset = 0; offset + 4 <= mdl.size(); offset += 4)
    {
        uint32_t word = sum; // studiomdl updates the field every step, so its own word reads the running sum
        if (offset != field)
            std::memcpy(&word, mdl.data() + offset, sizeof(word));
        sum = (sum << 1) + ((sum & 0x8000000) ? 1 : 0) + word;
    }
    return int32_t(sum);
}

std::string RebuildMdlJiggles(std::string mdl, const JiggleEdits &edits)
{
    const auto states = ReadJiggleStates(mdl);
    std::int64_t added = 0;
    for (const auto &[bone, params] : edits)
    {
        if (bone < 0 || size_t(bone) >= states.size())
            Fail(std::format("bone {} out of range", bone));
        if (states[bone] == JiggleState::OtherProcedural)
            Fail(std::format("bone {} already has another procedural rule", bone));
        added += params && states[bone] == JiggleState::None ? 1 : !params && states[bone] == JiggleState::Jiggle ? -1 : 0;
    }
    const auto length = mdl.size();
    if (added > 0)
        mdl.resize(length + size_t(added) * sizeof(JiggleParams), '\0');
    JiggleStorage storage{length, mdl.size(), {}};
    auto *data = reinterpret_cast<std::byte *>(mdl.data());
    for (bool removing : {true, false}) // removals first, so their slots take the new rules
        for (const auto &[bone, params] : edits)
            if (params.has_value() != removing)
                ApplyJiggle(data, storage, bone, params);
    auto *hdr = reinterpret_cast<studiohdr_t *>(data);
    hdr->length = int(mdl.size());
    hdr->checksum = MdlChecksum(mdl);
    return mdl;
}

std::vector<std::string> SaveMdlJiggles(const std::string_view mdlPath, const JiggleEdits &edits,
                                       std::span<const int> bakeBones)
{
    struct Output
    {
        std::string path, bytes, original;
    };
    const auto original = ReadFile(std::string(mdlPath));
    const auto oldChecksum = Header(original)->checksum;
    std::vector<Output> outputs{{std::string(mdlPath), RebuildMdlJiggles(original, edits), original}};
    for (const int bone : bakeBones)
        ReorientMdlJiggle(outputs.front().bytes, bone);
    const auto newChecksum = reinterpret_cast<const studiohdr_t *>(outputs.front().bytes.data())->checksum;

    // Companion files beside the model, matched case-insensitively like the SDK filesystem.
    auto absolute = vstd::paths::make_absolute_path(mdlPath);
    vstd::paths::fix_slashes(absolute, '/');
    const std::string dir = vstd::paths::parent(absolute).empty() ? "/" : std::string(vstd::paths::parent(absolute));
    const std::string stem(vstd::paths::file_base(absolute));
    std::vector<std::string> notes;
    struct Companion
    {
        const char *suffix;
        size_t offset; // of the checksum field
        bool required;
    };
    const Companion companions[] = {
        {".vvd", 8, true}, {".dx90.vtx", 16, true}, {".dx80.vtx", 16, false}, // vertexFileHeader_t / FileHeader_t
        {".sw.vtx", 16, false}, {".vtx", 16, false}, {".xbox.vtx", 16, false}, {".phy", 12, false}};
    std::vector<std::string> entries;
    std::error_code ec;
    for (fs::directory_iterator it(vstd::paths::to_fs(dir), ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file(ec))
            entries.push_back(vstd::paths::to_utf8(it->path().filename()));
    std::ranges::sort(entries);
    for (const auto &companion : companions)
    {
        const auto wanted = stem + companion.suffix;
        const auto match = std::ranges::find_if(entries, [&](const std::string &name) { return vstd::iequals(name, wanted); });
        if (match == entries.end())
        {
            if (companion.required)
                Fail(wanted + " is missing");
            continue;
        }
        const auto path = vstd::paths::join(dir, *match);
        auto bytes = ReadFile(path);
        int32_t checksum = 0;
        if (bytes.size() >= companion.offset + 4)
            std::memcpy(&checksum, bytes.data() + companion.offset, 4);
        if (bytes.size() < companion.offset + 4 || checksum != oldChecksum)
        {
            if (companion.required)
                Fail(*match + " does not match the MDL checksum; not written");
            notes.push_back("skipped stale " + *match);
            continue;
        }
        if (!bakeBones.empty() && std::string_view(companion.suffix) == ".phy")
            Fail("Cannot bake jiggle axis: matching .phy collision data requires recompiling the model");
        auto original = bytes;
        std::memcpy(bytes.data() + companion.offset, &newChecksum, 4);
        outputs.push_back({path, std::move(bytes), std::move(original)});
    }

    // Everything is prepared before the first write, so a failure while preparing leaves every file as it was. Each file
    // is replaced atomically by WriteAssetFile; one failing after others succeeded puts their old bytes back.
    for (size_t i = 0; i < outputs.size(); ++i)
    {
        try
        {
            WriteAssetFile(outputs[i].path, outputs[i].bytes);
        }
        catch (const std::exception &error)
        {
            std::string failed;
            for (size_t j = 0; j < i; ++j)
                try
                {
                    WriteAssetFile(outputs[j].path, outputs[j].original);
                }
                catch (const std::exception &)
                {
                    failed += (failed.empty() ? "" : ", ") + std::string(vstd::paths::file_name(outputs[j].path));
                }
            Fail(failed.empty() ? error.what() : std::string(error.what()) + "; could not restore " + failed);
        }
        notes.insert(notes.begin(), "wrote " + std::string(vstd::paths::file_name(outputs[i].path)));
    }
    return notes;
}
