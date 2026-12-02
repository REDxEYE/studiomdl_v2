#include "mdl_jiggle.h"
#include "studio.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <stdexcept>
#include <string>

namespace
{
namespace fs = std::filesystem;

void Check(bool ok, const char *message)
{
    if (!ok)
        throw std::runtime_error(message);
}

studiohdr_t *Hdr(std::string &mdl) { return reinterpret_cast<studiohdr_t *>(mdl.data()); }
const studiohdr_t *Hdr(const std::string &mdl) { return reinterpret_cast<const studiohdr_t *>(mdl.data()); }
mstudiobone_t *Bone(std::string &mdl, int i) { return const_cast<mstudiobone_t *>(Hdr(mdl)->pBone(i)); }

// Three bones: 0 jiggles (length 5), 1 is plain, 2 has another procedural rule.
std::string Fixture()
{
    const size_t bones = sizeof(studiohdr_t), rule = bones + 3 * sizeof(mstudiobone_t);
    std::string mdl(rule + sizeof(JiggleParams), '\0');
    auto *hdr = Hdr(mdl);
    hdr->id = IDSTUDIOHEADER;
    hdr->version = STUDIO_VERSION;
    hdr->length = int(mdl.size());
    hdr->numbones = 3;
    hdr->boneindex = int(bones);
    JiggleParams jiggle;
    jiggle.length = 5;
    std::memcpy(mdl.data() + rule, &jiggle, sizeof(jiggle));
    Bone(mdl, 0)->proctype = ProcBoneType::Jiggle;
    Bone(mdl, 0)->procindex = int(rule - bones);
    Bone(mdl, 0)->flags = BoneFlags::AlwaysProcedural;
    Bone(mdl, 2)->proctype = ProcBoneType::AxisInterp;
    Bone(mdl, 2)->procindex = -int(bones);
    hdr->checksum = MdlChecksum(mdl);
    return mdl;
}

void Write(const fs::path &path, const std::string &bytes)
{
    std::ofstream file(path, std::ios::binary);
    Check(file.write(bytes.data(), std::streamsize(bytes.size())).good(), "could not write fixture");
}

std::string Read(const fs::path &path)
{
    std::ifstream file(path, std::ios::binary);
    Check(file.is_open(), "could not read fixture");
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

int32_t Field(const std::string &bytes, int offset)
{
    int32_t value;
    std::memcpy(&value, bytes.data() + offset, 4);
    return value;
}

std::string Companion(int size, int offset, int32_t checksum)
{
    std::string bytes(size, '\0');
    std::memcpy(bytes.data() + offset, &checksum, 4);
    return bytes;
}

// A fresh directory under the system temp folder, removed on scope exit.
struct TempDir
{
    fs::path path = fs::temp_directory_path() / ("hlmv_jiggle_test_" + std::to_string(std::random_device{}()));
    TempDir() { Check(fs::create_directory(path), "temp dir"); }
    ~TempDir() { std::error_code ec; fs::remove_all(path, ec); }
};
}

int main()
{
    const auto mdl = Fixture();
    const auto rules = ReadJiggleBones(mdl);
    Check(rules[0] && rules[0]->length == 5 && !rules[1] && !rules[2], "existing rule not read");

    // Moving the rule from bone 0 to bone 1 reuses its slot: same size, new checksum.
    JiggleParams moved;
    moved.length = 7;
    moved.flags = JiggleParams::Rigid | JiggleParams::LengthConstraint;
    auto rebuilt = RebuildMdlJiggles(mdl, {{0, std::nullopt}, {1, moved}});
    Check(rebuilt.size() == mdl.size(), "freed slot was not reused");
    const auto after = ReadJiggleBones(rebuilt);
    Check(!after[0] && after[1] == moved, "rules not moved");
    Check(!HasFlag(Bone(rebuilt, 0)->flags, BoneFlags::AlwaysProcedural) && HasFlag(Bone(rebuilt, 1)->flags, BoneFlags::AlwaysProcedural),
          "always-procedural flags not moved");
    Check(Hdr(rebuilt)->checksum == MdlChecksum(rebuilt) && Hdr(rebuilt)->checksum != Hdr(mdl)->checksum,
          "checksum not recomputed");

    // A new rule beside the existing one is appended.
    auto grown = RebuildMdlJiggles(mdl, {{1, moved}});
    Check(grown.size() == mdl.size() + sizeof(JiggleParams) && size_t(Hdr(grown)->length) == grown.size(), "rule not appended");
    Check(ReadJiggleBones(grown)[0]->length == 5 && ReadJiggleBones(grown)[1] == moved, "appended rule wrong");

    bool rejected = false;
    try
    {
        RebuildMdlJiggles(mdl, {{2, moved}});
    }
    catch (const std::runtime_error &)
    {
        rejected = true;
    }
    Check(rejected, "replaced another procedural rule");

    // Saving moves the checksum into the companions that matched, skips stale ones, and needs the .vvd.
    const TempDir temp;
    const auto &dir = temp.path;
    const auto old = Hdr(mdl)->checksum;
    Write(dir / "test.mdl", mdl);
    Write(dir / "test.vvd", Companion(64, 8, old));
    Write(dir / "Test.DX90.vtx", Companion(36, 16, old));
    Write(dir / "test.sw.vtx", Companion(36, 16, old + 1));
    Write(dir / "test.phy", Companion(16, 12, old));
    const auto mdlPath = (dir / "test.mdl").string();
    const auto notes = SaveMdlJiggles(mdlPath, {{1, moved}});
    const auto saved = Read(dir / "test.mdl");
    const auto checksum = Field(saved, 8);
    Check(saved == grown && checksum == MdlChecksum(saved), "MDL not rebuilt");
    Check(Field(Read(dir / "test.vvd"), 8) == checksum && Field(Read(dir / "Test.DX90.vtx"), 16) == checksum &&
          Field(Read(dir / "test.phy"), 12) == checksum, "companion checksums not updated");
    Check(Field(Read(dir / "test.sw.vtx"), 16) == old + 1 &&
              std::ranges::find(notes, "skipped stale test.sw.vtx") != notes.end(),
          "stale companion touched");

    fs::remove(dir / "test.vvd");
    rejected = false;
    try
    {
        SaveMdlJiggles(mdlPath, {{0, std::nullopt}});
    }
    catch (const std::runtime_error &)
    {
        rejected = true;
    }
    Check(rejected && Read(dir / "test.mdl") == saved, "saved without a .vvd");
}
