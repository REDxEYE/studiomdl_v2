#pragma once

// Embeddable HLMV without a window: an offscreen OpenGL context on a private render thread (EGL on Linux, a hidden
// WGL window on Windows) drives ModelRenderer into a framebuffer and reads frames back asynchronously. Host agnostic:
// any application can push a camera, lights, pose and flexes, edit materials, and receive RGBA (+ depth) frames.
// Every method is thread safe; calls run in order on the render thread.

#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "render_math.h"
#include "vmt_patch.h"
#include "mdl_jiggle.h"
#include "material_asset.h"

class HeadlessViewer
{
public:
    // Rows bottom first (OpenGL order). rgba is display (sRGB) encoded; depth is window depth 0..1 (1 = background),
    // empty unless requested.
    struct Frame
    {
        int width = 0, height = 0;
        std::vector<std::uint8_t> rgba;
        std::vector<float> depth;
    };

    struct Controller
    {
        std::string name;
        float min, max;
    };

    struct ModelInfo
    {
        std::vector<std::string> bones, sequences, materials, bodyParts;
        std::vector<Controller> controllers;
        bool skinned = false;
    };

    // One model material: its VMT, shader and root parameters as the material system reads them, and the result of
    // the last build (error empty on success; ignored lists parameters the shader does not use). vmtText is the
    // inline VMT replacing the file (empty: the game's file); vmt is then where saving writes it.
    struct Material
    {
        std::string name, vmt, shader, vmtText;
        std::vector<std::pair<std::string, std::string>> params;
        MaterialEdits edits;
        std::string error;
        std::vector<std::string> ignored;
    };

    // A host mesh shown as if loaded from an MDL: triangles grouped into parts, each drawn with a material resolved
    // like an MDL's (material name under the cdmaterials `materialPaths`, in `gameDirectory`'s mod and its mounted
    // search paths) and editable like an MDL's. Without materials the mesh draws lit gray and needs no SFM shaders.
    struct MeshPart
    {
        std::uint32_t firstTriangle = 0, triangleCount = 0;
        int material = 0; // index into materials
    };
    struct Mesh
    {
        std::span<const float> positions, normals; // 3 floats per vertex
        std::span<const std::uint32_t> indices;    // 3 per triangle
        std::span<const float> uvs;                // optional, 2 per vertex
        std::span<const float> tangents;           // optional, 4 per vertex (w: bitangent sign); derived from uvs if empty
        std::vector<std::string> materials;        // like MDL texture names, e.g. "models/props/crate"
        std::vector<std::string> materialPaths;    // like $cdmaterials; empty: {""}
        std::vector<MeshPart> parts;               // empty: every triangle with material 0
        std::string gameDirectory;                 // mod directory for game-relative materials and textures
        std::string name = "mesh";                 // the virtual model's file name, models/<name>.mdl
        std::vector<std::shared_ptr<hlmv::MaterialAsset>> materialAssets; // optional parallel array; null selects the named game VMT
    };

    // `shaderDirectory`: SFM install, game or platform/shaders/fxc directory; needed for MDLs, not for plain meshes.
    // Throws std::runtime_error when no OpenGL context can be created.
    HeadlessViewer(int width, int height, std::string_view shaderDirectory = {});
    ~HeadlessViewer();
    HeadlessViewer(const HeadlessViewer &) = delete;
    HeadlessViewer &operator=(const HeadlessViewer &) = delete;

    std::string rendererName() const; // GL_RENDERER

    // Throws std::invalid_argument for mismatched sizes, out of range indices, parts or materials, and when materials
    // need a gameDirectory or the SFM shader directory.
    void loadMesh(const Mesh &mesh);
    // A compiled MDL with its VVD/VTX, materials from the game the model sits in. Throws std::runtime_error.
    ModelInfo loadModel(std::string_view path);

    void resize(int width, int height);
    void setBackground(const Vector &color); // display RGB 0..1
    // HLMV's orbit camera (radians, pan in model units), the default after loading.
    void setOrbitCamera(float yaw, float pitch, float zoom, const Vector &pan = {0, 0, 0});
    // OpenGL-convention view (model to eye) and projection matrices in model units.
    void setViewProjection(const VMatrix &view, const VMatrix &projection);
    void setLight(const Vector &direction, const Vector &color, const Vector &ambient);
    // Replace direct lights (0..4) and ambient. All vectors are model-space, colours linear RGB.
    void setLights(std::span<const ViewerLight> lights, const Vector &ambient);
    // Empty returns to the sequence pose. Jiggle layers model-space simulation on top of a non-empty pose.
    void setPose(std::span<const matrix3x4_t> boneToModel, bool jiggle = false);
    void setFlexControllers(std::span<const float> values); // controller units, one per controller
    void setSequence(int sequence);
    void advance(float seconds); // animation clock, jiggle bones and material proxies follow it
    void setSkin(int skin);
    void setBodygroup(int bodyPart, int model);
    void setEyeLook(bool enabled); // eyes aim at the camera
    // SFM's screen-space ambient occlusion with DmeCamera's SSAORadius, SSAOStrength and SSAOBias.
    void setAmbientOcclusion(bool enabled, float radius = 15.f, float strength = 1.f, float bias = 0.0005f);
    // In-memory eye edits of the loaded MDL like CompiledPreview's: eyeball `eyeball` (model order) recompiled from QC
    // values (CompileEyeball), and the max eye deflection cosine (0: the engine default).
    void setEyeball(size_t eyeball, int bone, const Vector &position, float diameter, float zAngleDegrees,
                    float pupilScale);
    void setMaxEyeDeflection(float cosine);

    // Existing MDL jiggle rules by bone index, including runtime edits. Nullopt restores the loaded rule.
    // Edits are in memory only and take effect on the next simulation step.
    std::map<int, JiggleParams> jiggles() const;
    void setJiggle(int bone, const std::optional<JiggleParams> &params);

    // Runtime material editor (the Materials tab), for MDLs and meshes alike: current state of every material,
    // replacing the VMT parameter edits of material `index` (nullopt removes a parameter), or giving it an inline VMT.
    // The material rebuilds immediately; the returned entry carries the build result. saveMaterial writes the edits
    // into the VMT file keeping its layout (an inline VMT replaces or creates the file).
    std::vector<Material> materials() const;
    Material setMaterialParams(int index, const MaterialEdits &edits);
    Material setMaterialVmt(int index, std::string_view vmtText); // empty text: back to the game's file
    void saveMaterial(int index);
    std::pair<std::string, std::string> materialSource(int index) const; // original path and unexpanded VMT text
    Material setMaterial(int index, std::shared_ptr<hlmv::MaterialAsset> asset, bool rebuild = true);

    // Renders with the state set so far and starts an asynchronous readback; the future completes when the pixels
    // arrive. Rendering errors (e.g. no model loaded) complete it with an exception.
    std::future<Frame> requestFrame(bool depth = false);

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
