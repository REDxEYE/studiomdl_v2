#include "gl/hardware_flex.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <type_traits>

namespace
{
constexpr char deformShader[] = R"GLSL(#version 140
uniform samplerBuffer meshData;
uniform samplerBuffer stateData;
uniform int skinBase;

in vec4 basePosition;
in vec2 baseUv;
in vec3 baseNormal;
in vec4 baseTangent;
out vec4 position;
out vec2 uv;
out vec3 normal;
out vec4 tangent;
out float wrinkle;

vec3 unitOrZero(vec3 v)
{
    float len2 = dot(v, v);
    return len2 > 0.0 ? v * inversesqrt(len2) : vec3(0.0);
}

void main()
{
    int vertex = gl_VertexID * (skinBase < 0 ? 1 : 3);
    vec4 range = texelFetch(meshData, vertex);
    vec4 delta = vec4(0.0);
    vec3 dn = vec3(0.0);
    bool morphed = false;
    for (int i = int(range.x); i < int(range.y); i += 2)
    {
        vec4 n = texelFetch(meshData, i + 1);
        vec2 weights = texelFetch(stateData, int(n.w) / 256).xy;
        if (weights.x == 0.0 && weights.y == 0.0)
            continue;
        vec4 p = texelFetch(meshData, i);
        float side = float(int(n.w) % 256) / 255.0;
        float w = weights.x * (1.0 - side) + weights.y * side;
        delta += p * w;
        dn += n.xyz * w;
        morphed = true;
    }
    vec4 p = vec4(basePosition.xyz + delta.xyz, 1.0);
    vec3 n = baseNormal;
    vec3 t = baseTangent.xyz;
    if (morphed)
    {
        n = unitOrZero(n + dn);
        t = unitOrZero(t + dn);
    }
    if (skinBase >= 0)
    {
        vec4 bones = texelFetch(meshData, vertex + 1);
        vec3 weights = texelFetch(meshData, vertex + 2).xyz;
        vec3 ps = vec3(0.0), ns = vec3(0.0), ts = vec3(0.0);
        for (int i = 0; i < int(bones.w); ++i)
        {
            int row = skinBase + int(bones[i]) * 3;
            vec4 x = texelFetch(stateData, row);
            vec4 y = texelFetch(stateData, row + 1);
            vec4 z = texelFetch(stateData, row + 2);
            ps += weights[i] * vec3(dot(x, p), dot(y, p), dot(z, p));
            ns += weights[i] * vec3(dot(x.xyz, n), dot(y.xyz, n), dot(z.xyz, n));
            ts += weights[i] * vec3(dot(x.xyz, t), dot(y.xyz, t), dot(z.xyz, t));
        }
        p.xyz = ps;
        n = unitOrZero(ns);
        t = unitOrZero(ts);
    }
    position = p;
    uv = baseUv;
    normal = n;
    tangent = vec4(t, baseTangent.w);
    wrinkle = delta.w;
    gl_Position = vec4(0.0);
}
)GLSL";

// Transform feedback writes tightly packed floats in this order, with no std140 alignment.
static_assert(std::is_standard_layout_v<Vertex> && sizeof(Vertex) == 14 * sizeof(float));
}

bool HardwareFlex::initialize(const MdlMesh &mesh)
{
    const auto &gl = *hlmv_gl::current;
    const auto *version = reinterpret_cast<const char *>(hlmv_gl::glGetString(GL_VERSION));
    int major = 0, minor = 0;
    if (!version || std::sscanf(version, "%d.%d", &major, &minor) != 2 || (major < 3 || (major == 3 && minor < 1)) ||
        !gl.glTexBuffer || !gl.glBindBufferBase || !gl.glTransformFeedbackVaryings ||
        !gl.glBeginTransformFeedback || !gl.glEndTransformFeedback)
        return false;

    GLint maxTexels = 0;
    hlmv_gl::glGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE, &maxTexels);
    const bool skinned = !mesh.weights.empty();
    const size_t stride = skinned ? 3 : 1;
    // Headers encode integer indices as floats; keep every index exact.
    const size_t limit = std::clamp(maxTexels, 0, 1 << 24);
    const auto &flexes = mesh.flex.flexes;
    const size_t rows = skinned ? 3 * mesh.bones.size() : 0;
    if (mesh.vertices.size() > limit / stride || flexes.size() > std::min<size_t>(limit, 1 << 16) ||
        rows > limit - flexes.size())
        return false;
    size_t size = mesh.vertices.size() * stride;
    for (const auto &flex : flexes)
    {
        if (flex.vertices.size() > (limit - size) / 2)
            return false;
        size += 2 * flex.vertices.size();
    }

    constexpr const char *outputs[] = {"position", "uv", "normal", "tangent", "wrinkle"};
    if (!m_program.addShaderFromSourceCode(GlProgram::Vertex, deformShader) ||
        !m_program.captureVaryings(outputs) || !m_program.link() || !m_program.bind())
    {
        std::fprintf(stderr, "Hardware flex unavailable: %s\n", m_program.log().c_str());
        return false;
    }
    m_attributes = {m_program.attributeLocation("basePosition"), m_program.attributeLocation("baseUv"),
                    m_program.attributeLocation("baseNormal"), m_program.attributeLocation("baseTangent")};
    m_program.setUniformValue("meshData", 0);
    m_program.setUniformValue("stateData", 1);
    m_program.setUniformValue("skinBase", skinned ? int(flexes.size()) : -1);
    m_program.release();

    std::vector<size_t> offsets(mesh.vertices.size() + 1);
    for (const auto &flex : flexes)
        for (const auto &v : flex.vertices)
            offsets[v.vertex + 1] += 2;
    offsets[0] = mesh.vertices.size() * stride;
    std::vector<Vector4D> packed(size);
    for (size_t v = 0; v < mesh.vertices.size(); ++v)
    {
        offsets[v + 1] += offsets[v];
        packed[v * stride] = {float(offsets[v]), float(offsets[v + 1]), 0, 0};
        if (skinned)
        {
            const auto &w = mesh.weights[v];
            packed[v * stride + 1] = {float(w.bone[0]), float(w.bone[1]), float(w.bone[2]), float(w.count)};
            packed[v * stride + 2] = {w.weight[0], w.weight[1], w.weight[2], 0};
        }
    }
    for (size_t i = 0; i < flexes.size(); ++i)
        for (const auto &v : flexes[i].vertices)
        {
            auto &offset = offsets[v.vertex];
            packed[offset++] = {v.position[0], v.position[1], v.position[2], v.wrinkle};
            // Pack the morph index and the original stereo byte without losing either to float rounding.
            packed[offset++] = {v.normal[0], v.normal[1], v.normal[2], float(i * 256 + size_t(v.side * 255.f + 0.5f))};
        }

    if (!m_base.create() || !m_data.create() || !m_state.create())
        return false;
    m_base.bind();
    m_base.allocate(mesh.vertices.data(), mesh.vertices.size() * sizeof(Vertex));
    m_base.release();
    m_weights.resize(flexes.size(), Vector4D(0, 0, 0, 0));
    m_rows.resize(rows);
    m_state.setUsagePattern(GlBuffer::DynamicDraw);
    const auto attach = [](const GlBuffer &buffer, GlTexture &texture, const void *data, size_t bytes) {
        buffer.bind();
        buffer.allocate(data, bytes);
        texture.initialize(0, 0);
        texture.bind();
        hlmv_gl::glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32F, buffer.id());
        texture.release();
        buffer.release();
    };
    attach(m_data, m_dataTexture, packed.data(), packed.size() * sizeof(Vector4D));
    attach(m_state, m_stateTexture, nullptr, (flexes.size() + rows) * sizeof(Vector4D));
    m_state.bind();
    m_state.write(0, m_weights.data(), m_weights.size() * sizeof(Vector4D));
    m_state.release();
    if (hlmv_gl::glGetError() != GL_NO_ERROR)
        return false;
    std::fprintf(stderr, "Hardware flex: %zu morphs\n", flexes.size());
    return true;
}

void HardwareFlex::setWeights(const MdlFlexData &flex, std::span<const float> weights)
{
    for (size_t i = 0; i < m_weights.size(); ++i)
    {
        const auto [left, right] = FlexTargetWeights(flex.flexes[i], weights);
        m_weights[i] = {left, right, 0, 0};
    }
    m_state.bind();
    m_state.write(0, m_weights.data(), m_weights.size() * sizeof(Vector4D));
    m_state.release();
}

void HardwareFlex::deform(const MdlMesh &mesh, std::span<const matrix3x4_t> pose, const GlBuffer &out)
{
    if (!m_rows.empty())
    {
        for (size_t i = 0; i < pose.size(); ++i)
        {
            const auto skin = ConcatTransforms(pose[i], mesh.poseToBone[i]);
            for (int row = 0; row < 3; ++row)
                m_rows[i * 3 + row] = {skin[row][0], skin[row][1], skin[row][2], skin[row][3]};
        }
        m_state.bind();
        m_state.write(m_weights.size() * sizeof(Vector4D), m_rows.data(), m_rows.size() * sizeof(Vector4D));
        m_state.release();
    }
    m_program.bind();
    m_dataTexture.bind(0);
    m_stateTexture.bind(1);
    m_base.bind();
    constexpr int sizes[] = {4, 2, 3, 4};
    const size_t offsets[] = {offsetof(Vertex, position), offsetof(Vertex, uv), offsetof(Vertex, normal), offsetof(Vertex, tangent)};
    for (size_t i = 0; i < m_attributes.size(); ++i)
    {
        m_program.enableAttributeArray(m_attributes[i]);
        m_program.setAttributeBuffer(m_attributes[i], GL_FLOAT, int(offsets[i]), sizes[i], sizeof(Vertex));
    }
    hlmv_gl::glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, out.id());
    hlmv_gl::glEnable(GL_RASTERIZER_DISCARD);
    hlmv_gl::glBeginTransformFeedback(GL_POINTS);
    hlmv_gl::glDrawArrays(GL_POINTS, 0, GLsizei(mesh.vertices.size()));
    hlmv_gl::glEndTransformFeedback();
    hlmv_gl::glDisable(GL_RASTERIZER_DISCARD);
    hlmv_gl::glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, 0);
    for (const int attr : m_attributes)
        m_program.disableAttributeArray(attr);
    m_base.release();
    m_stateTexture.release();
    hlmv_gl::glActiveTexture(GL_TEXTURE0);
    m_dataTexture.release();
    m_program.release();
}
