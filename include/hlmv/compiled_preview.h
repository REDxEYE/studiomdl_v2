#pragma once

#include "mdl_mesh.h"

// Preview a compiled MDL in Source model space without a window or graphics API.
class CompiledPreview
{
public:
    explicit CompiledPreview(std::string_view path);
    const MdlMesh &mesh() const { return m_mesh; }

    // Pose: compiled bone-to-model matrices. Controllers: compiled order, in controller units.
    // Empty spans select the bind pose and neutral (zero clamped to each range).
    // The result is valid until the next deform call or session destruction.
    std::span<const Vertex> deform(std::span<const matrix3x4_t> boneToModel = {},
                                   std::span<const float> controllers = {});
    // Eye shader state per eyeball (MdlMesh::eyes order) for a pose like deform's, aimed like HLMV (EyeViewTarget)
    // with the model-space `camera` and the eye look controllers of the last deform call; along each eyeball's
    // posed rest forward without a camera.
    std::vector<EyeballPosition> eyes(std::span<const matrix3x4_t> boneToModel = {},
                                      const std::optional<Vector> &camera = std::nullopt, bool eyeLook = false) const;
    // In-memory eye edits (CompileEyeball's QC values; the max eye deflection cosine, 0 for the engine default).
    void setEyeball(size_t eyeball, int bone, const Vector &position, float diameter, float zAngleDegrees,
                    float pupilScale);
    void setMaxEyeDeflection(float cosine);

private:
    MdlMesh m_mesh;
    std::vector<float> m_values;
    std::vector<Vertex> m_morphed, m_skinned;
};
