// Offscreen HLMV: a plain mesh drawn through the orbit and host cameras, lighting, async readback with depth, and, when
// HLMV_HEADLESS_MDL and HLMV_HEADLESS_SHADERS name a compiled model and an SFM install, MDL rendering and runtime
// material edits. Exits 77 (skipped) without a usable OpenGL driver.

#include "headless_viewer.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <vector>
#include <array>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <random>

namespace
{
int failures = 0;

void Check(bool condition, const char *what)
{
    if (!condition)
    {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

// A cube of half size 10 around (0, 0, 5), flat normals, counter-clockwise outside (Source front faces are clockwise
// in GL terms after HLMV's Y flip, the renderer culls nothing for plain meshes either way).
struct Cube
{
    std::vector<float> positions, normals;
    std::vector<std::uint32_t> indices;
    Cube()
    {
        const float n[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
        for (const auto &face : n)
        {
            const Vector normal(face[0], face[1], face[2]);
            Vector u = std::abs(normal.z) > 0.5f ? Vector(1, 0, 0) : Vector(0, 0, 1);
            const Vector v = CrossProduct(normal, u);
            u = CrossProduct(v, normal);
            const auto base = std::uint32_t(positions.size() / 3);
            static constexpr int corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
            for (const auto &[a, b] : corners)
            {
                const Vector p = (normal + u * float(a) + v * float(b)) * 10 + Vector(0, 0, 5);
                positions.insert(positions.end(), {p.x, p.y, p.z});
                normals.insert(normals.end(), {normal.x, normal.y, normal.z});
            }
            indices.insert(indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
        }
    }
};

const std::uint8_t *Pixel(const HeadlessViewer::Frame &frame, int x, int y) { return &frame.rgba[4 * (size_t(y) * frame.width + x)]; }

int Coverage(const HeadlessViewer::Frame &frame)
{
    int covered = 0;
    for (const float depth : frame.depth)
        covered += depth < 1.f;
    return covered;
}

VMatrix LookAt(const Vector &eye, const Vector &target, const Vector &up)
{
    const Vector f = (target - eye).Normalized(), s = CrossProduct(f, up).Normalized(), u = CrossProduct(s, f);
    return VMatrix(s.x, s.y, s.z, -DotProduct(s, eye), u.x, u.y, u.z, -DotProduct(u, eye), -f.x, -f.y, -f.z,
                   DotProduct(f, eye), 0, 0, 0, 1);
}

VMatrix Perspective(float fovY, float aspect, float zNear, float zFar)
{
    const float f = 1 / std::tan(fovY / 2);
    return VMatrix(f / aspect, 0, 0, 0, 0, f, 0, 0, 0, 0, (zFar + zNear) / (zNear - zFar), 2 * zFar * zNear / (zNear - zFar),
                   0, 0, -1, 0);
}
}

int main()
{
    std::unique_ptr<HeadlessViewer> viewer;
    try
    {
        viewer = std::make_unique<HeadlessViewer>(96, 64);
    }
    catch (const std::runtime_error &error)
    {
        std::fprintf(stderr, "SKIP: %s\n", error.what());
        return 77;
    }
    std::fprintf(stderr, "GL renderer: %s\n", viewer->rendererName().c_str());

    bool threw = false;
    try
    {
        viewer->requestFrame().get();
    }
    catch (const std::runtime_error &)
    {
        threw = true;
    }
    Check(threw, "a frame without a model fails");

    const Cube cube;
    viewer->loadMesh({.positions = cube.positions, .normals = cube.normals, .indices = cube.indices});
    viewer->setBackground({0, 0, 1});
    auto orbit = viewer->requestFrame(true);
    const auto frame = orbit.get();
    Check(frame.width == 96 && frame.height == 64 && frame.rgba.size() == 96 * 64 * 4 && frame.depth.size() == 96 * 64,
          "frame and depth sizes");
    const auto *center = Pixel(frame, 48, 32), *corner = Pixel(frame, 0, 0);
    Check(corner[2] == 255 && corner[0] == 0, "background in the corner");
    Check(center[0] == center[1] && center[1] == center[2] && center[0] > 20, "gray lit cube in the center");
    Check(frame.depth[32 * 96 + 48] < 1.f && frame.depth[0] == 1.f, "depth marks the cube");
    const int orbitCoverage = Coverage(frame);
    Check(orbitCoverage > 96 * 64 / 20 && orbitCoverage < 96 * 64 * 3 / 4, "orbit camera frames the cube");

    viewer->setOrbitCamera(0.3f, 0.45f, 1.4f, {2, -3, 1});
    const auto moved = viewer->requestFrame(true).get();
    viewer->loadMesh({.positions = cube.positions, .normals = cube.normals, .indices = cube.indices});
    const auto reloaded = viewer->requestFrame(true).get();
    Check(moved.rgba != frame.rgba && reloaded.rgba == moved.rgba && reloaded.depth == moved.depth,
          "reloading a mesh preserves the moved orbit camera");

    // Host camera looking down -Y at the cube from 60 units: the front face (normal -Y) fills the center
    viewer->setViewProjection(LookAt({0, -60, 5}, {0, 0, 5}, {0, 0, 1}), Perspective(0.8f, 96.f / 64.f, 1, 200));
    viewer->setLight({0, 1, 0}, {1, 1, 1}, {0, 0, 0}); // travelling +Y: hits the -Y face head on
    const auto lit = viewer->requestFrame(true).get();
    viewer->setLight({0, -1, 0}, {1, 1, 1}, {0, 0, 0}); // from behind: only ambient (black)
    const auto unlit = viewer->requestFrame(true).get();
    Check(Pixel(lit, 48, 32)[0] > 200, "host light lights the facing side");
    Check(Pixel(unlit, 48, 32)[0] == 0, "light from behind leaves it unlit");
    // 20 unit face at 50 units with a 0.8 rad vertical FOV covers 20 / (2 * 50 * tan 0.4) = 0.47 of the height
    int rows = 0;
    for (int y = 0; y < 64; ++y)
        rows += lit.depth[size_t(y) * 96 + 48] < 1.f;
    Check(std::abs(rows - 0.47f * 64) <= 2, "host projection scales like OpenGL");

    const std::array lights = {
        ViewerLight{{0, 1, 0}, {0.2f, 0, 0}, 0, true},
        ViewerLight{{0, -22, 5}, {0, 0.5f, 0}, 0.01f},
        ViewerLight{{0, 1, 0}, {0, 0, 0}, 0, true},
        ViewerLight{{0, 1, 0}, {0, 0, 0.2f}, 0, true}
    };
    viewer->setLights(lights, {0, 0, 0});
    const auto mixed = viewer->requestFrame().get();
    const auto *rgb = Pixel(mixed, 48, 32);
    Check(rgb[0] > 70 && rgb[1] > 30 && rgb[2] > 70, "plain mesh receives first, point and fourth lights");
    viewer->setLights({}, {0, 0, 0});
    const auto dark = viewer->requestFrame().get();
    Check(Pixel(dark, 48, 32)[0] == 0 && Pixel(dark, 48, 32)[2] == 0, "zero lights clears the prior lighting");
    threw = false;
    try { viewer->setLights(std::array<ViewerLight, 5>{}, {0, 0, 0}); }
    catch (const std::invalid_argument &) { threw = true; }
    Check(threw, "rejects five lights");

    // Async: several requests in flight complete in order
    std::vector<std::future<HeadlessViewer::Frame>> pending;
    for (int i = 0; i < 4; ++i)
    {
        viewer->setBackground({i / 4.f, 0, 0});
        pending.push_back(viewer->requestFrame());
    }
    for (int i = 0; i < 4; ++i)
        Check(Pixel(pending[i].get(), 0, 0)[0] == std::lround(i / 4.f * 255), "queued frames keep their state");

    viewer->resize(32, 16);
    Check(viewer->requestFrame().get().rgba.size() == 32 * 16 * 4, "resize changes the frame size");

    threw = false;
    try
    {
        const std::uint32_t bad[] = {0, 1, 99};
        viewer->loadMesh({.positions = cube.positions, .normals = cube.normals, .indices = bad});
    }
    catch (const std::invalid_argument &)
    {
        threw = true;
    }
    Check(threw, "out of range indices are rejected");

    const char *mdl = std::getenv("HLMV_HEADLESS_MDL"), *shaders = std::getenv("HLMV_HEADLESS_SHADERS");
    if (shaders)
    {
        // A host mesh with two materials, resolved like an MDL's in a scratch mod: one from a VMT file, one missing
        // (checker) until an inline VMT defines it; edits and saving work like an MDL's materials.
        namespace fs = std::filesystem;
        const auto mod = fs::temp_directory_path() / std::format("hlmv_headless_mod_{}", std::random_device{}());
        fs::create_directories(mod / "materials/test");
        std::ofstream(mod / "gameinfo.txt") << "\"GameInfo\"\n{\n game \"headless\"\n FileSystem\n {\n  SteamAppId 0\n"
                                               "  SearchPaths\n  {\n   Game |gameinfo_path|.\n  }\n }\n}\n";
        std::ofstream(mod / "materials/test/red.vmt") << "\"UnlitGeneric\"\n{\n \"$color\" \"[1 0 0]\"\n \"$nocull\" \"1\"\n}\n";
        std::vector<float> positions, normals;
        std::vector<std::uint32_t> indices;
        for (const float x : {-11.f, 11.f})
        {
            const auto base = std::uint32_t(positions.size() / 3);
            static constexpr float corners[4][2] = {{-9, -9}, {9, -9}, {9, 9}, {-9, 9}};
            for (const auto &[dx, dz] : corners)
            {
                positions.insert(positions.end(), {x + dx, 0.f, dz});
                normals.insert(normals.end(), {0.f, -1.f, 0.f});
            }
            indices.insert(indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
        }
        HeadlessViewer host(96, 64, shaders);
        host.loadMesh({.positions = positions, .normals = normals, .indices = indices, .materials = {"red", "missing"},
                       .materialPaths = {"test"}, .parts = {{0, 2, 0}, {2, 2, 1}}, .gameDirectory = mod.string(), .name = "box"});
        host.setViewProjection(LookAt({0, -60, 0}, {0, 0, 0}, {0, 0, 1}), Perspective(0.8f, 96.f / 64.f, 1, 200));
        const auto colors = [&] {
            const auto frame = host.requestFrame().get();
            const auto *l = Pixel(frame, 34, 32), *r = Pixel(frame, 62, 32);
            return std::array{std::array{l[0], l[1], l[2]}, std::array{r[0], r[1], r[2]}};
        };
        auto c = colors();
        Check(c[0][0] > 200 && c[0][1] < 40 && c[0][2] < 40, "mesh material from the mod's VMT");
        auto materials = host.materials();
        Check(materials.size() == 2 && materials[0].shader == "UnlitGeneric" && materials[0].vmt.ends_with("red.vmt"),
              "mesh materials resolve like an MDL's");
        Check(!materials[1].error.empty(), "a missing mesh material reports its error");
        const auto green = host.setMaterialVmt(1, "\"UnlitGeneric\"\n{\n \"$color\" \"[0 1 0]\"\n \"$nocull\" \"1\"\n}\n");
        Check(green.error.empty() && green.shader == "UnlitGeneric" && !green.vmtText.empty(), "inline VMT defines the material");
        host.setMaterialParams(0, {{"$color", "[0 0 1]"}});
        c = colors();
        Check(c[0][2] > 200 && c[0][0] < 40 && c[1][1] > 200 && c[1][0] < 40, "edits and inline VMTs show in the frame");
        host.saveMaterial(1);
        host.saveMaterial(0);
        std::ifstream saved(mod / "materials/test/missing.vmt"), edited(mod / "materials/test/red.vmt");
        const std::string savedText{std::istreambuf_iterator<char>(saved), {}}, editedText{std::istreambuf_iterator<char>(edited), {}};
        Check(savedText.find("[0 1 0]") != std::string::npos, "saving an inline material creates its VMT");
        Check(editedText.find("[0 0 1]") != std::string::npos, "saving edits patches the VMT file");
        for (const auto *phong : {"0", "1"})
        {
            const auto white = std::string("\"VertexLitGeneric\" { \"$nocull\" \"1\" \"$phong\" \"") + phong + "\" }";
            host.setMaterialParams(0, {});
            Check(host.setMaterialVmt(0, white).error.empty(), "lit VMT builds");
            auto front = lights;
            front[1].vector = {-11, -10, 0};
            host.setLights(std::span(front).first(3), {0, 0, 0});
            const auto three = colors()[0];
            host.setLights(front, {0, 0, 0});
            const auto four = colors()[0];
            Check(four[0] > 50 && four[1] > 25 && int(four[2]) > int(three[2]) + 40,
                  "lit VMT receives positional fill and the fourth light");
            host.setLights({}, {0, 0, 0});
            const auto none = colors()[0];
            Check(none[0] < 4 && none[1] < 4 && none[2] < 4, "lit VMT switches from four lights to zero");
            if (*phong == '1')
            {
                const auto view = LookAt({0, -60, 0}, {0, 0, 0}, {0, 0, 1});
                const auto projection = Perspective(0.8f, 96.f / 64.f, 1, 200);
                host.setMaterialParams(0, {{"$phongfresnelranges", "[1 1 1]"}, {"$phongboost", "2"},
                                           {"$phongexponent", "16"}});
                host.setLight({0, 1, 0}, {0.2f, 0.2f, 0.2f}, {0, 0, 0});
                host.setViewProjection(view, projection);
                const auto original = host.requestFrame(true).get();
                auto scaledView = view, scaledProjection = projection;
                for (int row = 0; row < 4; ++row)
                    for (int col = 0; col < 4; ++col)
                    {
                        if (row < 3)
                            scaledView[row][col] /= 32;
                        if (col < 3)
                            scaledProjection[row][col] *= 32;
                    }
                host.setViewProjection(scaledView, scaledProjection);
                const auto scaled = host.requestFrame(true).get();
                Check(original.rgba == scaled.rgba && original.depth == scaled.depth,
                      "changing camera units does not move Phong highlights");
                // Orthographic view rays are parallel: moving the camera along its axis must not move highlights
                const auto ortho = VMatrix(2.f / 48, 0, 0, 0, 0, 2.f / 32, 0, 0, 0, 0, -2.f / 399, -401.f / 399, 0, 0, 0, 1);
                host.setViewProjection(LookAt({0, -30, 0}, {0, 0, 0}, {0, 0, 1}), ortho);
                const auto near = host.requestFrame().get();
                host.setViewProjection(LookAt({0, -150, 0}, {0, 0, 0}, {0, 0, 1}), ortho);
                const auto far = host.requestFrame().get();
                int worst = 0;
                for (size_t i = 0; i < near.rgba.size(); ++i)
                    worst = std::max(worst, std::abs(int(near.rgba[i]) - int(far.rgba[i])));
                Check(worst <= 2, "orthographic camera distance does not move Phong highlights");
            }
        }
        auto asset = std::make_shared<hlmv::MaterialAsset>();
        auto publish = [&](std::string text) {
            asset->store(std::make_shared<const hlmv::MaterialContent>(std::move(text)));
        };
        publish(R"(UnlitGeneric { "$nocull" "1" "$color" "[0 1 0]" })");
        host.loadMesh({.positions = positions, .normals = normals, .indices = indices, .materials = {"memory"},
                       .materialAssets = {asset}});
        Check(colors()[0][1] > 200, "in-memory material works without a game mount");
        publish(R"(UnlitGeneric { "$nocull" "1" "$color" "[1 0 0]" })");
        const auto red = colors();
        Check(red[0][0] > 200 && red[0][1] < 40, "new material snapshot shows without model reload");
        publish(R"(UnlitGeneric { "$nocull" "1" "$basetexture" "absent" })");
        Check(colors() == red && !host.materials()[0].error.empty(), "a failed live asset rebuild retains the previous draw");
        saved.close();
        edited.close();
        std::error_code ignore;
        fs::remove_all(mod, ignore);
    }
    else
        std::fputs("Mesh material checks skipped: set HLMV_HEADLESS_SHADERS\n", stderr);

    if (mdl && shaders)
    {
        HeadlessViewer model(256, 256, shaders);
        const auto info = model.loadModel(mdl);
        Check(!info.materials.empty(), "MDL lists materials");
        const auto base = model.requestFrame(true).get();
        const int covered = Coverage(base);
        Check(covered > 256 * 256 / 50, "MDL renders");
        auto materials = model.materials();
        Check(materials.size() == info.materials.size() && !materials[0].vmt.empty(), "materials report their VMTs");
        // Some material of the default skin and bodygroups is visible: tint it, then clearing the edit restores the frame
        int visible = -1;
        for (int i = 0; i < int(materials.size()) && visible < 0; ++i)
        {
            const auto edited = model.setMaterialParams(i, {{"$color2", "[4 0 0]"}});
            Check(edited.edits.count("$color2") == 1, "material edit is recorded");
            if (model.requestFrame().get().rgba != base.rgba)
                visible = i;
            model.setMaterialParams(i, {});
        }
        Check(visible >= 0, "a material edit changes the frame");
        Check(model.requestFrame().get().rgba == base.rgba, "clearing edits restores the frame");
        model.setOrbitCamera(0.4f, 0.25f, 1.3f, {2, -3, 1});
        const auto movedMdl = model.requestFrame(true).get();
        model.loadModel(mdl);
        const auto reloadedMdl = model.requestFrame(true).get();
        Check(movedMdl.rgba != base.rgba && reloadedMdl.rgba == movedMdl.rgba && reloadedMdl.depth == movedMdl.depth,
              "reloading an MDL preserves the orbit camera after fitting its initial pose");
        if (!info.controllers.empty())
        {
            std::vector<float> values;
            for (const auto &controller : info.controllers)
                values.push_back(controller.max);
            model.setFlexControllers(values);
            Check(model.requestFrame().get().rgba != movedMdl.rgba, "flex controllers change the frame");
        }
        std::fprintf(stderr, "MDL: %d covered pixels, %zu materials, %zu controllers\n", covered, materials.size(),
                     info.controllers.size());
    }
    else
        std::fputs("MDL checks skipped: set HLMV_HEADLESS_MDL and HLMV_HEADLESS_SHADERS\n", stderr);

    if (failures)
        return 1;
    std::fputs("PASS\n", stderr);
    return 0;
}
