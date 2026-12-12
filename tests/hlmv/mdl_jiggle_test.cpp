#include "mdl_jiggle.h"
#include "mdl_mesh.h"
#include "studio_anim.h"
#include "studio.h"
#include "tier1_v2/math_utils.hpp"
#include "tier0/dbg.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <stdexcept>
#include <string>

// This standalone reader test does not link the viewer's material diagnostics.
[[noreturn]] void MdlErrorV(std::string_view fmt, std::format_args args) { ErrorV(fmt, args); }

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

void CheckRigidTip()
{
    const matrix3x4_t identity(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0);
    // Local Z points along world X, so gravity swings a stationary horizontal bone.
    const matrix3x4_t goal(0, 0, 1, 0, 1, 0, 0, 0, 0, 1, 0, 0);
    JiggleSimulation simulation;
    std::optional<matrix3x4_t> inverse;
    JiggleParams rule;
    rule.flags = JiggleParams::Rigid | JiggleParams::LengthConstraint;
    rule.tipMass = 100;
    auto step = [&](int frame) { return simulation.Solve(0, rule, frame / 60.f, goal, identity, inverse); };
    step(0);
    const auto falling = step(1);
    Check(falling[2][2] < -0.001f, "gravity did not move a rigid tip");
    rule.tipMass = 0;
    Check(step(2)[2][2] < falling[2][2], "rigid tip lost its momentum without gravity");

    simulation.Reset();
    rule.flags |= JiggleParams::PitchConstraint;
    rule.minPitch = -0.1f;
    rule.maxPitch = 0.1f;
    rule.tipMass = 100;
    rule.pitchBounce = 1;
    constexpr int impact = 8; // includes SFM's initial 1 ms gravity step
    for (int i = 0; i < impact; ++i)
        step(i);
    const float limit = -std::sin(0.1f);
    Check(std::abs(step(impact)[2][2] - limit) < 1e-4f, "rigid tip missed the pitch limit");
    rule.tipMass = 0;
    Check(step(impact + 1)[2][2] > limit + 0.01f, "SFM pitch bounce did not reverse the tip");
    Check(std::abs(step(60)[2][2]) < 1e-5f, "a long gap did not reset the tip");

    // Rotate the same pendulum about its length: gravity now drives yaw instead of pitch.
    const matrix3x4_t yawGoal(0, 0, 1, 0, 0, -1, 0, 0, 1, 0, 0, 0);
    simulation.Reset();
    rule.flags = JiggleParams::Rigid | JiggleParams::LengthConstraint | JiggleParams::YawConstraint;
    rule.minYaw = -0.1f;
    rule.maxYaw = 0.1f;
    rule.tipMass = 100;
    rule.yawBounce = 1;
    for (int i = 0; i <= impact; ++i)
        simulation.Solve(0, rule, i / 60.f, yawGoal, identity, inverse);
    rule.tipMass = 0;
    const auto stopped = simulation.Solve(0, rule, (impact + 1) / 60.f, yawGoal, identity, inverse);
    Check(std::abs(stopped[2][2] - limit) < 1e-4f, "SFM yaw limit should not bounce");
}

void CheckYForward(const char *model)
{
    StudioAnimation animation(model);
    constexpr int tip = 2, child = 3;
    auto rule = animation.GetJiggle(tip);
    Check(rule.has_value() && animation.GetJiggle(child).has_value(), "expected the fixture's jiggle chain");
    rule->flags = JiggleParams::Flexible | JiggleParams::LengthConstraint;
    rule->tipMass = 0;
    Check(animation.SetJiggle(tip, rule) && animation.SetJiggle(child, std::nullopt), "cannot set up the chain");

    std::vector<matrix3x4_t> rest, pose;
    animation.SetUpBones(rest);
    const auto column = [](const matrix3x4_t &m, int i) {
        Vector v;
        MatrixGetColumn(m, i, v);
        return v;
    };
    const auto left = column(rest[tip], 0);
    const auto childLocal = ConcatTransforms(InverseAffine(rest[tip]), rest[child]);
    const auto samePose = [&](const matrix3x4_t &a, const matrix3x4_t &b) {
        for (int i = 0; i < 4; ++i)
            if ((column(a, i) - column(b, i)).LengthSqr() > 1e-5f)
                return false;
        return true;
    };
    const auto swing = [&] {
        auto view = g_MatrixIdentity;
        for (int i = 1; i <= 12; ++i) {
            view.SetOrigin(left * (i * 0.2f));
            animation.Advance(1.f / 120, 0);
            animation.SetUpBones(pose, view);
        }
        Check(samePose(pose[child], ConcatTransforms(pose[tip], childLocal)), "child did not follow the corrected pose");
    };
    swing();
    Check(column(pose[tip], 2).Dot(left) < -0.05f && std::abs(column(pose[tip], 1).Dot(left)) < 0.01f,
          "stock tip did not bend along local Z");
    animation.SetJiggleYForward(tip, true);
    animation.SetUpBones(pose);
    Check(samePose(pose[tip], rest[tip]) && samePose(pose[child], rest[child]),
          "switching axes at the same timestamp changed the rest pose or retained stale velocity");
    swing();
    Check(column(pose[tip], 1).Dot(left) < -0.05f && std::abs(column(pose[tip], 2).Dot(left)) < 0.01f,
          "corrected tip did not bend along local Y without twisting");
    animation.SetJiggleYForward(tip, false);
    animation.SetUpBones(pose);
    Check(samePose(pose[tip], rest[tip]), "turning off correction did not reset the simulation");
    swing();
    Check(column(pose[tip], 2).Dot(left) < -0.05f, "turning off correction did not restore stock motion");

    // The standalone simulation (pylib's JiggleSimulation) on a supplied pose, with the model's rule
    const auto bytes = Read(model);
    std::vector<int> parents(Hdr(bytes)->numbones);
    for (size_t bone = 0; bone < parents.size(); ++bone)
        parents[bone] = Hdr(bytes)->pBone(int(bone))->parent;
    const auto tipRule = *animation.GetJiggle(tip);
    std::vector<const JiggleParams *> rules(parents.size());
    rules[tip] = &tipRule;
    JiggleSimulation simulation;
    float time = 0;
    auto input = rest;
    pose.resize(input.size());
    simulation.SolvePose(parents, rules, time, input, pose);
    for (int i = 1; i <= 12; ++i) {
        for (size_t bone = 0; bone < input.size(); ++bone)
            input[bone].SetOrigin(rest[bone].GetOrigin() + left * (i * 0.2f));
        time += 1.f / 120;
        simulation.SolvePose(parents, rules, time, input, pose);
    }
    Check(samePose(pose[0], input[0]), "a bone without a rule was moved");
    Check(column(pose[tip], 2).Dot(left) < -0.05f, "jiggle did not respond to the supplied pose");
    Check(samePose(pose[child], ConcatTransforms(pose[tip], childLocal)), "child did not follow the simulated parent");
    const auto last = pose;
    simulation.SolvePose(parents, rules, time, input, pose);
    Check(samePose(last[tip], pose[tip]) && samePose(last[child], pose[child]), "stepped again at the same time");
    simulation.Reset();
    simulation.SolvePose(parents, rules, time, input, pose);
    Check(samePose(pose[tip], input[tip]), "reset retained jiggle velocity");

    for (auto &bone : input)
        for (int row = 0; row < 3; ++row)
            for (int axis = 0; axis < 3; ++axis)
                bone[row][axis] *= 1.5f + axis;
    simulation.Reset();
    simulation.SolvePose(parents, rules, time, input, pose);
    Check(samePose(pose[tip], input[tip]) && samePose(pose[child], input[child]),
          "starting the simulation stripped bone scale");
}

void CheckBake(const fs::path &source)
{
    constexpr int tip = 2, child = 3;
    const TempDir temp;
    auto destination = temp.path / "baked.mdl";
    const auto original = Read(source);
    const auto *hdr = Hdr(original);
    Check(hdr->numlocalattachments && hdr->numhitboxsets && hdr->pHitboxSet(0)->numhitboxes,
          "fixture lacks an attachment or hitbox");
    Write(destination, original);
    for (const auto *ext : {".vvd", ".dx90.vtx"})
        fs::copy_file(fs::path(source).replace_extension(ext), fs::path(destination).replace_extension(ext));
    const auto path = destination.string();

    const auto phy = fs::path(destination).replace_extension(".phy");
    Write(phy, Companion(16, 12, hdr->checksum));
    bool rejected = false;
    try { SaveMdlJiggles(path, {}, std::array{tip}); }
    catch (const std::runtime_error &e) { rejected = std::string_view(e.what()).find(".phy") != std::string_view::npos; }
    Check(rejected && Read(destination) == original, "matching physics companion did not abort the bake");
    fs::remove(phy);
    const auto vvd = fs::path(destination).replace_extension(".vvd");
    const auto vtx = fs::path(destination).replace_extension(".dx90.vtx");
    auto unsupported = original;
    auto *anim = Hdr(unsupported)->pLocalAnimdesc(1);
    auto *first = reinterpret_cast<mstudio_rle_anim_t *>(reinterpret_cast<char *>(anim) + anim->animindex);
    Check(first->pNext() && HasFlag(first->pNext()->flags, StudioAnimFlags::AnimRot), "fixture lacks an Euler track");
    first->pNext()->bone = tip;
    Write(destination, unsupported);
    const auto vvdBefore = Read(vvd), vtxBefore = Read(vtx);
    rejected = false;
    try { SaveMdlJiggles(path, {}, std::array{tip}); }
    catch (const std::runtime_error &e) { rejected = std::string_view(e.what()).find("Euler") != std::string_view::npos; }
    Check(rejected && Read(destination) == unsupported && Read(vvd) == vvdBefore && Read(vtx) == vtxBefore,
          "unsupported animated rotation touched the model or companions");
    Write(destination, original);
    rejected = false;
    try { SaveMdlJiggles(path, {}, std::array{tip, 1}); }
    catch (const std::runtime_error &) { rejected = true; }
    Check(rejected && Read(destination) == original && Read(vvd) == vvdBefore && Read(vtx) == vtxBefore,
          "an invalid second bone partially saved the first axis conversion");
    SaveMdlJiggles(path, {}, std::array{tip});
    const auto baked = Read(destination);
    const auto checksum = Hdr(baked)->checksum;
    Check(checksum != hdr->checksum && checksum == Field(Read(vvd), 8) && checksum == Field(Read(vtx), 16),
          "baked checksum did not propagate");

    StudioAnimation before(source.string()), after(path);
    before.SetJiggleYForward(tip, true);
    before.SetSequence(1);
    after.SetSequence(1);
    const auto beforeMesh = LoadMdlMesh(source.string()), afterMesh = LoadMdlMesh(path);
    const auto *newHdr = Hdr(baked);
    std::vector<matrix3x4_t> a, b;
    std::vector<Vertex> va, vb;
    auto view = g_MatrixIdentity;
    const auto same = [](const matrix3x4_t &lhs, const matrix3x4_t &rhs) {
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 4; ++j)
                if (std::abs(lhs[i][j] - rhs[i][j]) > 0.002f)
                    return false;
        return true;
    };
    for (int i = 0; i < 15; ++i) {
        view.SetOrigin(Vector(i * .1f, 0, 0));
        before.Advance(1.f / 120, 1);
        after.Advance(1.f / 120, 1);
        before.SetUpBones(a, view);
        after.SetUpBones(b, view);
        Check(same(a[child], b[child]), "baked child's pose differs from preview");
        Check(same(ConcatTransforms(a[tip], hdr->pLocalAttachment(0)->local),
                   ConcatTransforms(b[tip], newHdr->pLocalAttachment(0)->local)), "attachment moved after baking");
        const auto &oldBox = *hdr->pHitboxSet(0)->pHitbox(0);
        const auto &newBox = *newHdr->pHitboxSet(0)->pHitbox(0);
        const Vector corner(newBox.bbmin.x, newBox.bbmax.y, newBox.bbmin.z);
        Check(VectorTransform(oldBox.bbmin, a[tip]).DistToSqr(VectorTransform(corner, b[tip])) < 0.0001f,
              "hitbox moved after baking");
        SkinVertices(beforeMesh, beforeMesh.vertices, a, va);
        SkinVertices(afterMesh, afterMesh.vertices, b, vb);
        Check(!va.empty() && va.size() == vb.size(), "baked model lost its skinned mesh");
        for (size_t j = 0; j < va.size(); ++j)
            for (int axis = 0; axis < 3; ++axis)
                Check(std::abs(va[j].position[axis] - vb[j].position[axis]) < 0.01f,
                      "baked skin differs from preview");
    }

    Write(destination, original);
    Write(vvd, vvdBefore);
    Write(vtx, vtxBefore);
    auto rule = *before.GetJiggle(tip);
    rule.yawDamping += 1.f;
    SaveMdlJiggles(path, {{tip, rule}}, std::array{tip, child});
    const auto both = Read(destination);
    const auto *bothHdr = Hdr(both);
    const auto childBefore = hdr->pBone(child)->poseToBone;
    matrix3x4_t childExpected;
    childExpected.Init(Vector(1, 0, 0), Vector(0, 0, 1), Vector(0, -1, 0), Vector(0, 0, 0));
    Check(same(bothHdr->pBone(tip)->poseToBone, newHdr->pBone(tip)->poseToBone) &&
          same(bothHdr->pBone(child)->poseToBone, ConcatTransforms(childExpected, childBefore)) &&
          ReadJiggleBones(both)[tip] == rule, "Save MDL did not combine both axes and the rule edit");
}
}

int main(int argc, char **argv)
{
    CheckRigidTip();
    if (argc > 1) {
        CheckYForward(argv[1]);
        CheckBake(argv[1]);
        return 0;
    }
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
