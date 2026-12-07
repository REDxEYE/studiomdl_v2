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
    // Eye shader state per eyeball (MdlMesh::eyes order) for a pose like deform's, looking at model-space `target`
    // or along each eyeball's rest forward.
    std::vector<EyeballPosition> eyes(std::span<const matrix3x4_t> boneToModel = {},
                                      const std::optional<Vector> &target = std::nullopt) const;

private:
    MdlMesh m_mesh;
    std::vector<float> m_values;
    std::vector<Vertex> m_morphed, m_skinned;
};
