#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <optional>
#include <vector>

#include "mdl_flex.h"
#include "render_math.h"

struct Vertex
{
    float position[4];
    float uv[2];
    float normal[3];
    float tangent[4];
    float wrinkle = 0;
};

struct MeshBatch
{
    size_t first;
    size_t count;
    int texture;  // texture in skin family 0
    int slot;     // skin reference (mstudiomesh_t::material)
    int bodyPart, model, lod;
    int eyeball = -1; // index into MdlMesh::eyeballs for mstudiomesh_t::materialtype 1 (eyeball) meshes
};

// mstudioboneweight_t without zero-weight slots, weights renormalized.
struct VertexWeights
{
    uint8_t count;
    uint8_t bone[3];
    float weight[3];
};

struct MdlAttachment
{
    int bone;
    matrix3x4_t local; // attachment to bone
};

// mstudioeyeball_t fields studiorender's R_StudioEyeballPosition reads.
struct MdlEyeball
{
    int bone;
    Vector org{0, 0, 0}, up{0, 0, 0}, forward{0, 0, 0};
    float zoffset, radius, irisScale;
    std::string name;
    bool operator==(const MdlEyeball &) const = default;
};

inline constexpr const char *EyeLookControllerNames[]{"eyes_rightleft", "eyes_updown"};

struct MdlEyeSettings
{
    std::vector<MdlEyeball> eyeballs;
    std::optional<float> maxDeflection; // header2's raw cosine; zero means the engine default
    std::array<FlexRangeEdit, 2> look{};
    bool operator==(const MdlEyeSettings &) const = default;
};

bool ValidEyeball(const MdlEyeball &eye);
std::optional<matrix3x4_t> EyeballRotationFrame(const MdlEyeball &eye);
bool RotateEyeball(MdlEyeball &eye, int localAxis, float degrees);

// studiorender's R_StudioEyeballPosition (r_studioflex.cpp) with HLMV's config (no eye shift, eyes move, no extra
// size) as SetEyeMaterialVars hands it to eye shaders: the unshifted origin, mstudioeyeball_t::up as stored and the
// iris U/V projections. Looks at model-space `target`, or along the eyeball's posed rest forward without one.
struct EyeballPosition
{
    Vector4D origin, up, irisU, irisV;
    Vector forward;
};
EyeballPosition PoseEyeball(const MdlEyeball &eye, const matrix3x4_t &boneToModel, const std::optional<Vector> &target);
void SaveMdlEyes(std::string_view path, const MdlEyeSettings &original, const MdlEyeSettings &edited);

// mstudiomouth_t: the bone and direction studiorender lights Teeth materials with, and the flex driving them.
struct MdlMouth
{
    int bone;
    Vector forward{0, 0, 0};
    int flexdesc;
};

// Header data shown by HLMV's Model, Sequence, Bones and Attachments tabs.
struct MdlInfo
{
    std::vector<std::string> bones, attachments, bodyParts, sequences;
    std::vector<std::string> surfaceProps; // per bone
    bool autoHitboxes = false;
    std::vector<std::vector<std::string>> bodyModels; // submodel names per body part
    int lodCount = 1;
    int boneControllers = 0, hitboxes = 0, hitboxSets = 0, skinFamilies = 0;
    Vector hullMin{0, 0, 0}, hullMax{0, 0, 0};
};

struct MdlHitbox
{
    int bone, group;
    Vector min{0, 0, 0}, max{0, 0, 0};
    Vector angles{0, 0, 0}; // pitch, yaw, roll degrees (angOffsetOrientation)
    float radius;     // capsule radius; 0 for boxes
    std::string name;
};

struct MdlHitboxSet
{
    std::string name;
    std::vector<MdlHitbox> boxes;
};

struct MdlMesh
{
    std::vector<Vertex> vertices; // bind pose for skinned models (skin with SkinVertices), model space for static props
    std::vector<uint32_t> indices;
    std::vector<MeshBatch> batches;
    std::vector<std::string> textures;
    std::vector<std::string> materialPaths;
    Vector center{0, 0, 0};
    bool hasTangents;
    float radius;
    MdlInfo info;
    MdlFlexData flex;
    std::vector<int16_t> skinTable;               // families x skinRefs texture indices
    int skinRefs = 0;
    std::vector<VertexWeights> weights;           // per vertex; empty for static props
    std::vector<matrix3x4_t> poseToBone;          // inverse bind pose per bone (mstudiobone_t::poseToBone)
    std::vector<matrix3x4_t> bones;               // rest pose bone-to-model, or inverse bind for static props
    std::vector<int> boneParents;
    std::vector<MdlAttachment> attachments;
    std::vector<MdlHitboxSet> hitboxSets;
    MdlEyeSettings eyes;
    std::vector<MdlMouth> mouths;

    int Texture(const MeshBatch &batch, const int32_t family) const
    {
        const size_t count = skinRefs ? skinTable.size() / skinRefs : 0;
        return family > 0 && family < count ? skinTable[family * skinRefs + batch.slot] : batch.texture;
    }
};

MdlMesh LoadMdlMesh(std::string_view path); // UTF-8 path; throws std::runtime_error

// The model's max eye deflection cosine: header2's, or the engine's 0.866 (30 degrees) when it stores zero.
float EyeMaxDeflection(const MdlEyeSettings &eyes);
// HLMV's StudioModel::SetViewTarget in model space: look 32 units ahead of the "eyes" attachment, or at `camera`
// with Enable Eye Look, deflected by the eyes_rightleft / eyes_updown controller values (degrees) and clamped to
// the max eye deflection. `convergence`: SFM's eyes_convergence degrees. Without an "eyes" attachment: `camera`.
Vector EyeViewTarget(const MdlMesh &mesh, const MdlEyeSettings &eyes, std::span<const matrix3x4_t> boneToModel,
                     const Vector &camera, bool eyeLook, float convergence, float rightLeft, float upDown);
// `eye` recompiled like studiomdl's ApplyEyeball from QC values: bone, model-space center, diameter, iris angle
// (degrees) and pupil scale, with the model's inverse bind pose (MdlMesh::poseToBone). Keeps its model-space rest
// orientation (studiomdl's $defaultrotation axes).
MdlEyeball CompileEyeball(std::span<const matrix3x4_t> poseToBone, MdlEyeball eye, int bone, const Vector &position,
                          float diameter, float zAngleDegrees, float pupilScale);

// Linear blend skinning: out = sum(weight * boneToModel[bone] * poseToBone[bone]) applied to base.
void SkinVertices(const MdlMesh &mesh, std::span<const Vertex> base, std::span<const matrix3x4_t> boneToModel,
                  std::vector<Vertex> &out);

// Bounds of the indexed vertices -> mesh.center/radius; false (mesh unchanged) when degenerate or non-finite.
bool FrameVertices(MdlMesh &mesh, std::span<const Vertex> vertices);
