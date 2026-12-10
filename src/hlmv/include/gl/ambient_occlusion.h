#pragma once

#include <functional>

#include "render_gl.h"
#include "viewport.h"

// SFM's screen-space ambient occlusion (ifm's ComputeAmbientOcclusion): a front normal/depth buffer of the model,
// then sfm_ambientocclusion_ps30 over it. SFM converges its noise over progressive-refinement samples; this pass
// averages four noise offsets in one frame instead.
class AmbientOcclusionPass
{
public:
    AmbientOcclusionPass() = default;
    ~AmbientOcclusionPass();
    AmbientOcclusionPass(const AmbientOcclusionPass &) = delete;
    AmbientOcclusionPass &operator=(const AmbientOcclusionPass &) = delete;

    // Renders the buffers at the current viewport's size. `clip`: model space to OpenGL clip space. `draw` issues
    // the occluding geometry with the bound program, feeding the given position (vec4) and normal (vec3) attribute
    // locations. Restores the framebuffer, viewport and programs it changes.
    void render(const VMatrix &clip, const AmbientOcclusionSettings &settings,
                const std::function<void(int position, int normal)> &draw);
    // Visibility in red (1 = unoccluded), sized like the last rendered viewport.
    const GlTexture &result() const { return m_result; }
    // shaderapi's cScreenSize for the last rendered viewport.
    Vector4D screenSize() const { return m_screenSize; }

private:
    void resize(int width, int height);

    GlProgram m_normalDepth, m_occlusion;
    GlTexture m_normalDepthTexture, m_result;
    GlBuffer m_quad;
    GLuint m_framebuffers[2]{}, m_depth = 0;
    int m_width = 0, m_height = 0;
    Vector4D m_screenSize{0, 0, 0, 0};
};
