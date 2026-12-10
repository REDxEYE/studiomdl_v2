#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "render_math.h"

#include "mdl_mesh.h"
#include "vmt_patch.h"
#include "material_asset.h"

// Per-frame numbers SFM's HLMV shows on the Model tab.
struct ViewportStats
{
    int drawCalls = 0, vertices = 0, indices = 0;
    bool transparent = false;
    bool operator==(const ViewportStats &) const = default;
};

class StudioAnimation;

// SFM's screen-space ambient occlusion (sfm_ambientocclusion_ps30): DmeCamera's SSAORadius, SSAOStrength and SSAOBias.
// Phong and EyeRefract materials darken by it, scaled by their $ambientocclusion.
struct AmbientOcclusionSettings
{
    float radius = 15.f, strength = 1.f, bias = 0.0005f;
    bool operator==(const AmbientOcclusionSettings &) const = default;
};

struct ViewportSettings
{
    RenderColor background{64, 64, 64};
    RenderColor light{255, 255, 255};
    RenderColor ambient{77, 77, 77}; // HLMV default 0.3
    bool specular = true;
    std::optional<AmbientOcclusionSettings> ambientOcclusion; // unset: off, like SFM's default render settings
    bool wireframe = false;
    bool wireframeOverlay = false;
    bool showOriginAxis = false;
    float originAxisLength = 10.0f;
    bool showBones = false;
    bool showAttachments = false;
    bool showHitboxes = false;
    bool showNormals = false;
    bool showTangents = false;
    bool eyeLook = false; // SFM hlmv's Enable Eye Look: eyes aim at the camera instead of straight ahead
    float eyeConvergence = 0.f; // SFM eyes_convergence: degrees added to the view target's convergence angle
    bool eyeRestDirection = false;
    std::optional<MdlEyeSettings> eyeEdits;
    int gizmoEye = -1;
    std::function<void()> reportEyeRotation;
    std::vector<int> bodygroups; // selected submodel per body part
    int skin = 0;                // skin family
    std::vector<MdlHitboxSet> hitboxSets; // Bones tab's editable copy of the model's sets
    int hitboxSet = 0;
    int highlightBone = -1;      // HLMV's highlightBone; -1 = none
    int gizmoBone = -1;          // Bones tab selection, independent of the Jiggle Bones highlight
    bool showBoneGizmo = false;
    int highlightHitbox = -1;    // index in the current set; out of range dims every box
    bool showBoneNames = false;
    bool centerView = false;
    bool centerVerts = false;
    std::shared_ptr<StudioAnimation> animation; // poses skinned models each frame; null draws the rest pose
    float speedScale = 1.0f;                    // HLMV's speedScale: animation clock multiplier
    float fov = 65.0f; // horizontal degrees, like HLMV's PerspectiveX
    std::function<void(std::string_view)> reportError;
    std::function<void(const ViewportStats &)> reportStats;
    std::vector<float> flexRaw; // per flex controller, 0..1 like HLMV's StudioModel::m_flexweight
    int flexRevision = 0;       // bump after changing flexRaw
    // Materials tab: VMT parameter edits per MDL texture, rebuilt into the viewport's materials when the revision changes.
    std::vector<MaterialEdits> materialEdits;
    std::vector<std::shared_ptr<hlmv::MaterialAsset>> materialAssets; // live host bindings, indexed by MDL texture
    int materialRevision = 0;
    std::optional<ViewerLighting> hostLighting;
    // After each (re)build of MDL texture `index`'s material: its load error, or the VMT parameters its shader ignores.
    std::function<void(int index, std::string_view error, const std::vector<std::string> &ignored)> reportMaterial;
};

struct ViewportInspection
{
    struct Camera {
        float yaw, pitch, zoom, fov;
        Vector pan, eye, target;
    } camera;
    struct Attachment {
        std::string name, bone;
        Vector origin, x, y, z;
    };
    struct Eye {
        std::string bone;
        Vector origin, forward;
        float radius, irisScale;
    };
    struct Flex {
        std::string name;
        float min, max, value;
    };
    std::vector<Attachment> attachments;
    std::vector<Eye> eyes;
    std::vector<Flex> flexControllers;
    float maxEyeDeflection;
    int bones;
    std::vector<std::string> materials;
    std::optional<Vector> eyeTarget;
};

// Owns the model and GPU resources, not the window or context. The host makes a desktop
// compatibility context current for initialize, render, readPixels and destruction.
// The host binds the target framebuffer and sets its pixel viewport before render.
// A mesh without textures (MdlMesh::textures empty) draws with a built-in lit gray shader, no SFM shaders needed.
class ModelRenderer
{
public:
    using GLProc = void (*)();
    using GLResolver = GLProc (*)(void *, const char *);
    enum class Drag { Orbit, Pan, Light };
    struct Options {
        std::string vertexPath, fragmentPath, modelPath, shaderDirectory;
        bool check = false, checker = false;
    };

    ModelRenderer(Options options, MdlMesh mesh, ViewportSettings *settings = nullptr);
    ~ModelRenderer();
    void initialize(GLResolver resolve, void *context);
    void resize(int width, int height);
    void render();
    void readPixels(int width, int height, std::span<std::uint8_t> rgba) const; // GL row order: bottom first
    bool animating() const; // clock-driven material proxies
    std::optional<int> exitCode() const; // probe check or fatal error without a settings callback
    bool drag(Drag mode, float dx, float dy);
    // Coordinates and deltas are fractions of the client size (top-left origin).
    bool beginRotation(float x, float y);
    bool dragRotation(float dx, float dy);
    void endRotation();
    bool wheel(float angleDelta);
    // Yaw and pitch are radians, pan is in model units.
    void setCamera(float yaw, float pitch, float zoom, Vector pan);
    // Keep the orbit target and distance in model units when replacing the mesh.
    void inheritOrbitCamera(const ModelRenderer &previous);
    ViewportInspection::Camera camera() const;
    // Host camera, replacing the orbit camera until the next setCamera: OpenGL-convention view (model to eye) and
    // projection (clip depth -1..1) matrices in model units.
    void setViewProjection(const VMatrix &view, const VMatrix &projection);
    // Bone-to-model override; empty returns to animation. With jiggle, advance the animation clock and call stepHostJiggle.
    void setPose(std::span<const matrix3x4_t> boneToModel, bool jiggle = false);
    void stepHostJiggle();
    ViewportInspection inspect() const;
    void boneLabels(const std::function<void(float, float, std::string_view)> &draw) const;

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
