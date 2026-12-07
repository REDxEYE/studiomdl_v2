#pragma once

#include "mdl_mesh.h"
#include "render_gl.h"

// Gather sparse morph deltas in bind space, then skin into the regular draw buffer.
class HardwareFlex
{
public:
    bool initialize(const MdlMesh &mesh);
    void setWeights(const MdlFlexData &flex, std::span<const float> weights);
    void deform(const MdlMesh &mesh, std::span<const matrix3x4_t> pose, const GlBuffer &out);

private:
    GlBuffer m_base;
    GlBuffer m_data{GlBuffer::TextureBuffer}, m_state{GlBuffer::TextureBuffer};
    GlTexture m_dataTexture{GlTexture::TargetBuffer}, m_stateTexture{GlTexture::TargetBuffer};
    GlProgram m_program;
    std::vector<Vector4D> m_rows;
    std::vector<Vector4D> m_weights;
    std::array<int, 4> m_attributes{};
};
