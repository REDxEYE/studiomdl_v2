#include "gl/ambient_occlusion.h"

#include <algorithm>
#include <stdexcept>
#include <string>

namespace {
constexpr const char *NormalDepthVertex =
    "#version 120\n"
    "attribute vec4 position; attribute vec3 normal; uniform vec4 clip[4], eye, forward;\n"
    "varying vec3 n; varying float depth;\n"
    "void main() { n = normal; depth = dot(position.xyz - eye.xyz, forward.xyz);\n"
    "gl_Position = vec4(dot(clip[0], position), dot(clip[1], position), dot(clip[2], position), dot(clip[3], position)); }\n";
// ifm's OUTPUTNORMAL_AND_DEPTH buffer, with view depth in world units instead of divided by zFar.
constexpr const char *NormalDepthFragment =
    "#version 120\n"
    "varying vec3 n; varying float depth;\n"
    "void main() { gl_FragColor = vec4(normalize(n), depth); }\n";

constexpr const char *OcclusionVertex =
    "#version 120\n"
    "attribute vec2 corner; uniform vec4 unproject[4]; varying vec4 nearPoint, farPoint;\n"
    "vec4 point(float z) { vec4 p = vec4(corner, z, 1.0);\n"
    "  return vec4(dot(unproject[0], p), dot(unproject[1], p), dot(unproject[2], p), dot(unproject[3], p)); }\n"
    "void main() { nearPoint = point(-1.0); farPoint = point(1.0); gl_Position = vec4(corner, 0.0, 1.0); }\n";
// sfm_ambientocclusion_ps30, AO_MODE 0: nine reflected sphere samples tested against the normal/depth buffer.
// The samples follow sfm_ambientocclusion.cpp (stratified directions, random lengths) with a fixed seed; a hash of
// the pixel within a 32-texel tile stands in for TEXTURE_SSAO_NOISE_2D. Keep in step with SourceIO's gpu_preview.py.
constexpr const char *OcclusionFragment =
    "#version 120\n"
    "uniform sampler2D normalDepth; uniform vec4 clip[4];\n"
    "uniform vec4 eye, forward, params, pixel;\n"
    "varying vec4 nearPoint, farPoint;\n"
    "vec3 noise(vec2 p) {\n"
    "  vec2 h = fract(sin(vec2(dot(p, vec2(12.9898, 78.233)), dot(p, vec2(39.3468, 11.1351)))) * 43758.5453);\n"
    "  float z = h.x * 2.0 - 1.0, a = h.y * 6.2831853, r = sqrt(1.0 - z * z);\n"
    "  return vec3(r * cos(a), r * sin(a), z); }\n"
    "void main() {\n"
    "  vec3 samples[9];\n"
    "  samples[0] = vec3(0.0835, 0.1817, 0.3113); samples[1] = vec3(-0.0507, -0.0137, 0.0391);\n"
    "  samples[2] = vec3(0.0323, -0.0114, 0.2571); samples[3] = vec3(-0.2277, 0.4029, 0.0833);\n"
    "  samples[4] = vec3(-0.6220, 0.0308, -0.1433); samples[5] = vec3(0.6091, -0.5845, 0.2022);\n"
    "  samples[6] = vec3(0.0090, 0.4909, -0.4580); samples[7] = vec3(-0.4695, -0.2820, -0.2223);\n"
    "  samples[8] = vec3(-0.3239, -0.6561, -0.4623);\n"
    "  vec4 nd = texture2D(normalDepth, gl_FragCoord.xy * pixel.xy);\n"
    "  if (nd.w > 1e29) { gl_FragColor = vec4(1.0); return; }\n"
    "  vec3 a = nearPoint.xyz / nearPoint.w, b = farPoint.xyz / farPoint.w;\n"
    "  vec3 position = a + (b - a) * ((nd.w - dot(a - eye.xyz, forward.xyz)) / dot(b - a, forward.xyz));\n"
    "  vec3 normal = normalize(nd.xyz);\n"
    "  position += normal * nd.w * params.z;\n"
    "  vec2 tile = mod(floor(gl_FragCoord.xy), 32.0);\n"
    "  float occlusion = 0.0;\n"
    "  for (int j = 0; j < 4; ++j) {\n"
    "    vec3 r = noise(tile + vec2(float(j) * 33.0, float(j) * 71.0));\n"
    "    for (int i = 0; i < 9; ++i) {\n"
    "      vec3 d = reflect(samples[i], r);\n"
    "      if (dot(d, normal) < 0.0) d = reflect(d, normal);\n"
    "      vec4 s = vec4(position + params.x * 0.25 * d, 1.0);\n"
    "      vec4 c = vec4(dot(clip[0], s), dot(clip[1], s), dot(clip[2], s), dot(clip[3], s));\n"
    "      float sampleDepth = texture2D(normalDepth, c.xy / c.w * 0.5 + 0.5).w;\n"
    "      float delta = (dot(s.xyz - eye.xyz, forward.xyz) - sampleDepth) * params.y;\n"
    "      occlusion += clamp(1.0 / (delta + 0.618) - 0.618, 0.0, 1.0) * clamp(delta * 1e7, 0.0, 1.0);\n"
    "    }\n"
    "  }\n"
    "  float visibility = 1.0 - occlusion / 36.0;\n"
    "  visibility *= visibility;\n"
    "  gl_FragColor = vec4(visibility, visibility, visibility, 1.0); }\n";

void build(GlProgram &program, const char *vertex, const char *fragment)
{
    if (!program.addShaderFromSourceCode(GlProgram::Vertex, vertex) ||
        !program.addShaderFromSourceCode(GlProgram::Fragment, fragment) || !program.link())
        throw std::runtime_error("Ambient occlusion shader setup failed: " + program.log());
}

void setRows(const GlProgram &program, const char *name, const VMatrix &m)
{
    const Vector4D rows[] = {MatrixGetRowAsVector4D(m, 0), MatrixGetRowAsVector4D(m, 1), MatrixGetRowAsVector4D(m, 2),
                             MatrixGetRowAsVector4D(m, 3)};
    program.setUniformValueArray(name, rows, 4);
}

void setVector(const GlProgram &program, const char *name, const Vector &v)
{
    program.setUniformValue(name, Vector4D(v.x, v.y, v.z, 0));
}

Vector unprojectPoint(const VMatrix &inverse, float z)
{
    const Vector4D point(0, 0, z, 1);
    const float w = MatrixGetRowAsVector4D(inverse, 3).Dot(point);
    return Vector(MatrixGetRowAsVector4D(inverse, 0).Dot(point), MatrixGetRowAsVector4D(inverse, 1).Dot(point),
                  MatrixGetRowAsVector4D(inverse, 2).Dot(point)) / w;
}

void texture(const GlTexture &texture, GLint internal, int width, int height, GLenum type)
{
    const GlTexture::Binding binding(texture);
    hlmv_gl::glTexImage2D(GL_TEXTURE_2D, 0, internal, width, height, 0, GL_RGBA, type, nullptr);
    hlmv_gl::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    hlmv_gl::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    hlmv_gl::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    hlmv_gl::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}
} // namespace

AmbientOcclusionPass::~AmbientOcclusionPass()
{
    if (m_framebuffers[0])
        hlmv_gl::glDeleteFramebuffers(2, m_framebuffers);
    if (m_depth)
        hlmv_gl::glDeleteRenderbuffers(1, &m_depth);
}

void AmbientOcclusionPass::resize(int width, int height)
{
    if (!m_framebuffers[0])
    {
        build(m_normalDepth, NormalDepthVertex, NormalDepthFragment);
        build(m_occlusion, OcclusionVertex, OcclusionFragment);
        constexpr float corners[] = {-1, -1, 1, -1, -1, 1, 1, 1};
        m_quad.create();
        m_quad.bind();
        m_quad.allocate(corners, sizeof(corners));
        m_quad.release();
        hlmv_gl::glGenFramebuffers(2, m_framebuffers);
        hlmv_gl::glGenRenderbuffers(1, &m_depth);
    }
    m_width = width;
    m_height = height;
    m_normalDepthTexture.initialize(width, height);
    texture(m_normalDepthTexture, GL_RGBA32F, width, height, GL_FLOAT);
    m_result.initialize(width, height);
    texture(m_result, GL_RGBA8, width, height, GL_UNSIGNED_BYTE);
    hlmv_gl::glBindRenderbuffer(GL_RENDERBUFFER, m_depth);
    hlmv_gl::glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, width, height);
    hlmv_gl::glBindRenderbuffer(GL_RENDERBUFFER, 0);
    const GlTexture *targets[] = {&m_normalDepthTexture, &m_result};
    for (int i = 0; i < 2; ++i)
    {
        hlmv_gl::glBindFramebuffer(GL_FRAMEBUFFER, m_framebuffers[i]);
        hlmv_gl::glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, targets[i]->id(), 0);
        if (i == 0)
            hlmv_gl::glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, m_depth);
        if (hlmv_gl::glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            throw std::runtime_error("Ambient occlusion framebuffer is incomplete");
    }
}

void AmbientOcclusionPass::render(const VMatrix &clip, const AmbientOcclusionSettings &settings,
                                  const std::function<void(int position, int normal)> &draw)
{
    GLint viewport[4], framebuffer = 0;
    hlmv_gl::glGetIntegerv(GL_VIEWPORT, viewport);
    hlmv_gl::glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer);
    const int width = viewport[2], height = viewport[3];
    if (width <= 0 || height <= 0)
        return;
    if (width != m_width || height != m_height || !m_framebuffers[0])
        resize(width, height);
    m_screenSize = {1.f / width, 1.f / height, -float(viewport[0]) / width, -float(viewport[1]) / height};

    VMatrix unproject;
    MatrixInverseGeneral(clip, unproject);
    const Vector nearCenter = unprojectPoint(unproject, -1), farCenter = unprojectPoint(unproject, 1);
    const Vector forward = (farCenter - nearCenter).Normalized();
    // Depth is measured from the near plane's centre, which works for orthographic cameras as well.
    const Vector eye = nearCenter;

    hlmv_gl::glViewport(0, 0, width, height);
    hlmv_gl::glBindFramebuffer(GL_FRAMEBUFFER, m_framebuffers[0]);
    hlmv_gl::glClearColor(0, 0, 0, 1e30f);
    hlmv_gl::glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    hlmv_gl::glDepthMask(GL_TRUE); // glClear skips depth while writes are off
    hlmv_gl::glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    hlmv_gl::glEnable(GL_DEPTH_TEST);
    hlmv_gl::glDisable(GL_BLEND);
    m_normalDepth.bind();
    setRows(m_normalDepth, "clip", clip);
    setVector(m_normalDepth, "eye", eye);
    setVector(m_normalDepth, "forward", forward);
    const int position = m_normalDepth.attributeLocation("position"), normal = m_normalDepth.attributeLocation("normal");
    draw(position, normal);

    hlmv_gl::glBindFramebuffer(GL_FRAMEBUFFER, m_framebuffers[1]);
    hlmv_gl::glDisable(GL_DEPTH_TEST);
    m_occlusion.bind();
    setRows(m_occlusion, "clip", clip);
    setRows(m_occlusion, "unproject", unproject);
    setVector(m_occlusion, "eye", eye);
    setVector(m_occlusion, "forward", forward);
    // vSampleRadiusNBias with depths in world units: radius, 1 / (radius * strength), bias.
    const float radius = std::max(settings.radius, 1e-3f);
    m_occlusion.setUniformValue("params", Vector4D(radius, 1.f / (radius * std::max(settings.strength, 1e-3f)), settings.bias, 0));
    m_occlusion.setUniformValue("pixel", Vector4D(1.f / width, 1.f / height, 0, 0));
    m_occlusion.setUniformValue("normalDepth", 0);
    m_normalDepthTexture.bind(0);
    const int corner = m_occlusion.attributeLocation("corner");
    m_quad.bind();
    m_occlusion.enableAttributeArray(corner);
    m_occlusion.setAttributeBuffer(corner, GL_FLOAT, 0, 2, 2 * sizeof(float));
    hlmv_gl::glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    m_occlusion.disableAttributeArray(corner);
    m_quad.release();
    hlmv_gl::glActiveTexture(GL_TEXTURE0);
    m_normalDepthTexture.release();
    m_occlusion.release();

    hlmv_gl::glBindFramebuffer(GL_FRAMEBUFFER, GLuint(framebuffer));
    hlmv_gl::glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
}
