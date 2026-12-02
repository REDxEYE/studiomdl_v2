#include "game_filesystem.h"
#include "mdl_mesh.h"
#include "studio.h"
#include "tier1_v2/path_utils.hpp"

#include <cstring>
#include <filesystem>
#include <random>
#include <stdexcept>

namespace
{
namespace fs = std::filesystem;

void Check(bool ok, const char *error)
{
    if (!ok)
        throw std::runtime_error(error);
}

struct TempDir
{
    fs::path path = fs::temp_directory_path() / ("hlmv-eyes-" + std::to_string(std::random_device{}()));
    TempDir() { Check(fs::create_directory(path), "could not create isolated test directory"); }
    ~TempDir() { std::error_code ec; fs::remove_all(path, ec); }
};
}

int main()
{
    struct Fixture
    {
        studiohdr_t hdr;
        studiohdr2_t extra;
        mstudiobodyparts_t part;
        mstudiomodel_t models[2];
        mstudioeyeball_t eyes[2];
        mstudioflexcontroller_t controllers[3];
        char lookNames[2][16];
    };
    static_assert(alignof(Fixture) <= alignof(std::max_align_t));
    std::string bytes(sizeof(Fixture), '\0');
    auto &file = *reinterpret_cast<Fixture *>(bytes.data());
    const auto offset = [](const auto &base, const auto &field) {
        return int(reinterpret_cast<const char *>(&field) - reinterpret_cast<const char *>(&base));
    };
    file.hdr.id = IDSTUDIOHEADER;
    file.hdr.version = STUDIO_VERSION;
    file.hdr.length = sizeof(Fixture);
    file.hdr.checksum = 6789;
    file.hdr.numbones = 2;
    file.hdr.numbodyparts = 1;
    file.hdr.bodypartindex = offset(file.hdr, file.part);
    file.hdr.studiohdr2index = offset(file.hdr, file.extra);
    file.hdr.numflexcontrollers = 3;
    file.hdr.flexcontrollerindex = offset(file.hdr, file.controllers);
    file.part.nummodels = 2;
    file.part.modelindex = offset(file.part, file.models);
    MdlEyeSettings original;
    original.maxDeflection = 0.f;
    for (int axis = 0; axis < 2; ++axis) {
        auto &look = file.controllers[axis];
        std::strcpy(file.lookNames[axis], EyeLookControllerNames[axis]);
        look.sznameindex = offset(look, file.lookNames[axis]);
        look.min = -25.f;
        look.max = 25.f;
        original.look[axis] = {axis, {look.min, look.max}};
    }
    for (int i = 0; i < 2; ++i) {
        auto &model = file.models[i];
        auto &eye = file.eyes[i];
        model.numeyeballs = 1;
        model.eyeballindex = offset(model, eye);
        eye.org.Init(1, 2 + i, 3);
        eye.up.Init(0, 0, 1);
        eye.forward.Init(1, 0, 0);
        eye.radius = .5f;
        eye.iris_scale = 1.f;
        eye.texture = 42;
        eye.uppertarget[1] = .4f;
        original.eyeballs.push_back({eye.bone, eye.org, eye.up, eye.forward, eye.zoffset, eye.radius, eye.iris_scale, {}});
    }
    const TempDir temp;
    const auto path = vstd::paths::to_utf8(temp.path / "eyes.mdl");
    WriteAssetFile(path, bytes);
    const auto read = [&] { return ReadAssetFile(path, 4096); };
    auto edited = original;
    edited.maxDeflection = .72f;
    edited.look[0].range = {-10.f, 32.f};
    edited.look[1].range = {0.f, 0.f};
    auto &eye = edited.eyeballs[1];
    eye.bone = 1;
    eye.org.Init(-2, 3, 8);
    InitHlmvMath();
    Check(RotateEyeball(eye, 0, 90.f) && eye.up.DistToSqr(Vector(0, -1, 0)) < 1e-5f &&
          eye.forward.DistToSqr(Vector(1, 0, 0)) < 1e-5f, "local X did not roll the eye");
    Check(RotateEyeball(eye, 1, 90.f) && eye.forward.DistToSqr(Vector(0, 1, 0)) < 1e-5f &&
          eye.up.DistToSqr(Vector(1, 0, 0)) < 1e-5f &&
          eye.org == Vector(-2, 3, 8), "local Y did not rotate the eye's basis at its origin");
    eye.zoffset = -.25f;
    eye.radius = 1.1f;
    eye.irisScale = 1.4f;

    auto invalid = edited;
    invalid.look[1].range = {25.f, 12.f};
    bool rejected = false;
    try { SaveMdlEyes(path, original, invalid); }
    catch (const std::runtime_error &) { rejected = true; }
    Check(rejected && read() == bytes, "inverted range allowed a partial save");
    invalid = edited;
    invalid.eyeballs[0].radius = 2.f;
    invalid.eyeballs[1].up = invalid.eyeballs[1].forward;
    rejected = false;
    try { SaveMdlEyes(path, original, invalid); }
    catch (const std::runtime_error &) { rejected = true; }
    Check(rejected && read() == bytes, "invalid direction allowed a partial save");

    SaveMdlEyes(path, original, edited);
    const auto written = read();
    const auto &saved = *reinterpret_cast<const Fixture *>(written.data());
    Check(saved.hdr.checksum == file.hdr.checksum && saved.extra.flMaxEyeDeflection == *edited.maxDeflection,
          "companion checksum or model eye limit is wrong");
    Check(saved.controllers[0].min == -10.f && saved.controllers[0].max == 32.f &&
          saved.controllers[1].min == 0.f && saved.controllers[1].max == 0.f &&
          std::memcmp(&saved.controllers[2], &file.controllers[2], sizeof(file.controllers[2])) == 0,
          "incorrect eye range or unrelated controller overwritten");
    const auto &stored = saved.eyes[1];
    Check(stored.bone == eye.bone && stored.org == eye.org && stored.up == eye.up && stored.forward == eye.forward &&
          stored.zoffset == eye.zoffset && stored.radius == eye.radius && stored.iris_scale == eye.irisScale &&
          stored.texture == 42 && stored.uppertarget[1] == .4f &&
          std::memcmp(&saved.eyes[0], &file.eyes[0], sizeof(stored)) == 0,
          "wrong eye changed or unrelated fields were overwritten");

    rejected = false;
    try { SaveMdlEyes(path, original, edited); }
    catch (const std::runtime_error &) { rejected = true; }
    Check(rejected && read() == written, "stale editor overwrote changes on disk");
}
