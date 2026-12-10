#include <array>
#include <algorithm>
#include <optional>
#include <cstddef>
#include <exception>
#include <bitset>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <utility>

#include <chrono>
#include <cstdio>
#include <limits>

#include "viewport.h"
#include "material_system.h"
#include "gl/ambient_occlusion.h"
#include "gl/hardware_flex.h"
#include "gl/render_gl.h"
#include "tier1_v2/path_utils.hpp"
#include "tier1_v2/string_utils.hpp"
#include "studio_anim.h"
#include "togl/vcs.h"

// Render system: geometry, skinning, camera, passes, overlays and the probe self-checks. Material and shader
// knowledge stays behind material_system.h / shader_api.h; this file links one program per ShaderCombo and
// feeds the Shader hooks engine state.

namespace
{
constexpr float defaultYaw = -0.915f;
constexpr float defaultPitch = 0.454f;
constexpr float defaultFov = 65.0f; // HLMV default; frames the model at zoom 1

static float halfFovTan(float degrees) { return std::tan(DEG2RAD(degrees) * 0.5f); }

constexpr Vertex quad[] = {
    {{-0.75f, -0.75f, 0.0f, 1.0f}, {0.0f, 0.0f}},
    {{ 0.75f, -0.75f, 0.0f, 1.0f}, {1.0f, 0.0f}},
    {{-0.75f,  0.75f, 0.0f, 1.0f}, {0.0f, 1.0f}},
    {{ 0.75f,  0.75f, 0.0f, 1.0f}, {1.0f, 1.0f}},
};

// A linked program and the Shader that drives it; no shader means the missing-material checker.
struct RenderProgram
{
    ShaderProgram program;
    const Shader *shader = nullptr;
};

} // namespace

struct ModelRenderer::Impl
{
    using Clock = std::chrono::steady_clock;
    Impl(Options options, MdlMesh mesh, ViewportSettings *settings)
        : m_vertexPath(std::move(options.vertexPath)), m_fragmentPath(std::move(options.fragmentPath)),
          m_modelPath(std::move(options.modelPath)), m_shaderDirectory(std::move(options.shaderDirectory)),
          m_mesh(std::move(mesh)), m_check(options.check), m_checker(options.checker), m_settings(settings) {}

    void reportFailure(std::string_view error)
    {
        std::fprintf(stderr, "%.*s\n", int(error.size()), error.data());
        if (m_settings && m_settings->reportError)
            m_settings->reportError(error);
        else
            m_exitCode = 1;
    }

    void reportMaterial(size_t index, std::string_view error, const std::vector<std::string> &ignored = {})
    {
        if (m_settings && m_settings->reportMaterial)
            m_settings->reportMaterial(int(index), error, ignored);
    }

    void markMissing(std::unique_ptr<Material> &material, size_t index, const char *error)
    {
        std::fprintf(stderr, "Using pink/black checker for %s: %s\n", m_mesh.textures[index].c_str(), error);
        material = std::make_unique<Material>();
        reportMaterial(index, error);
    }

    struct AppliedMaterial
    {
        MaterialEdits edits;
        std::shared_ptr<const hlmv::MaterialContent> asset;
        hlmv::TextureSnapshots textures;
    };

    bool updateAsset(size_t index, AppliedMaterial &applied)
    {
        const auto &bindings = m_settings->materialAssets;
        const auto asset = index < bindings.size() && bindings[index] ? bindings[index]->load() : nullptr;
        bool changed = asset != applied.asset;
        if (changed)
        {
            applied.asset = asset;
            applied.textures.clear();
        }
        if (asset)
            for (const auto &[token, texture] : asset->textures)
            {
                auto content = texture->load();
                auto &previous = applied.textures[token];
                changed |= previous != content;
                previous = std::move(content);
            }
        return changed;
    }

    std::unique_ptr<Material> loadMaterial(size_t index, const AppliedMaterial &input)
    {
        auto material = LoadMaterial(*m_shaders, m_modelPath, m_mesh.textures[index], m_mesh.materialPaths, m_textureCache,
                                     input.edits, input.asset.get(), input.textures);
        if (hlmv_gl::glGetError() != GL_NO_ERROR)
            throw std::runtime_error(m_mesh.textures[index] + ": OpenGL texture upload failed");
        return material;
    }


    unsigned lightCount() const
    {
        return m_settings && m_settings->hostLighting ? m_settings->hostLighting->count : 1;
    }

    // The program drawing `material`: one per combo, the checker for materials without a shader. Throws
    // std::runtime_error when the combo's shaders cannot be loaded or linked.
    int programFor(const Material &material)
    {
        if (!material.shader)
        {
            if (m_checkerProgram < 0)
            {
                auto program = std::make_unique<RenderProgram>();
                initProgram(*program, nullptr, nullptr);
                m_checkerProgram = int(m_programs.size());
                m_programs.push_back(std::move(program));
            }
            return m_checkerProgram;
        }
        const auto combo = m_shaders->LightCombo(material.combo, m_programLightCount);
        const auto existing = std::ranges::find_if(m_programs, [&](const auto &p) { return p->shader && p->program.combo == combo; });
        if (existing != m_programs.end())
            return int(existing - m_programs.begin());
        auto program = std::make_unique<RenderProgram>();
        initProgram(*program, material.shader, &combo);
        m_programs.push_back(std::move(program));
        return int(m_programs.size()) - 1;
    }

    // Materials with clock-driven proxies; the clock (and a redraw timer without animation) starts with the first.
    void collectAnimatedMaterials()
    {
        m_animatedMaterials.clear();
        for (const auto &material : m_materials)
            if (material && material->HasTimeVaryingProxies())
                m_animatedMaterials.push_back(material.get());
        if (!m_check && !m_animatedMaterials.empty() && !m_materialClock)
            m_materialClock = Clock::now();
    }

    // An invalid live edit retains the previous successful material and program.
    void applyMaterialEdits()
    {
        static const MaterialEdits none;
        const auto &edits = m_settings->materialEdits;
        bool rebuilt = false;
        for (size_t i = 0; i < m_materials.size(); ++i)
        {
            if (!m_materials[i])
                continue;
            auto &applied = m_appliedEdits[i];
            const auto &wanted = i < edits.size() ? edits[i] : none;
            const bool assetChanged = updateAsset(i, applied);
            if (!assetChanged && wanted == applied.edits)
                continue;
            applied.edits = wanted;
            try
            {
                auto material = loadMaterial(i, applied);
                m_materialProgram[i] = programFor(*material);
                m_materials[i] = std::move(material);
                reportMaterial(i, {}, m_materials[i]->ignored);
                rebuilt = true;
            }
            catch (const std::exception &error)
            {
                reportMaterial(i, error.what());
            }
        }
        if (rebuilt)
        {
            m_cameraDirty = true; // new programs need the camera rows
            collectAnimatedMaterials();
        }
    }

    void initialize()
    {
        hlmv_gl::glFrontFace(GL_CW); // Source culls D3D-style: counter-clockwise triangles are back faces
        if (!m_vertices.create() || !m_vertices.bind())
        {
            reportFailure("Could not allocate SFM geometry");
            return;
        }
        if (m_mesh.indices.empty())
            m_vertices.allocate(quad, sizeof(quad));
        else
        {
            // Frame the initial CPU pose, then use GPU deformation for flexed models where available.
            m_pose = m_mesh.bones;
            const bool skinned = !m_mesh.weights.empty();
            // The engine draws sequence poses, not mstudiobone_t's default pose, so frame what is drawn.
            if (skinned && m_settings && m_settings->animation && m_settings->animation->BoneCount() == int(m_pose.size()))
                m_settings->animation->SetUpBones(m_pose);
            if (skinned)
            {
                SkinVertices(m_mesh, m_mesh.vertices, m_pose, m_skinnedVertices);
                FrameVertices(m_mesh, m_skinnedVertices);
            }
            if (const auto &orbit = m_pendingOrbit)
                setCamera(orbit->yaw, orbit->pitch, orbit->zoom * (orbit->radius / m_mesh.radius),
                          orbit->pan + (orbit->center - m_mesh.center));
            const auto &vertices = skinned ? m_skinnedVertices : m_mesh.vertices;
            const auto &indices = m_mesh.indices; // kept to list the selected submodels' vertices for normal overlays
            if (skinned || !m_mesh.flex.flexes.empty())
            {
                m_vertices.setUsagePattern(GlBuffer::DynamicDraw);
                if (!m_mesh.flex.flexes.empty())
                {
                    auto hardware = std::make_unique<HardwareFlex>();
                    if (hardware->initialize(m_mesh))
                        m_hardwareFlex = std::move(hardware);
                }
            }
            m_vertices.bind();
            m_vertices.allocate(vertices.data(), int(vertices.size() * sizeof(Vertex)));
            if (!m_indices.create() || !m_indices.bind())
            {
                reportFailure("Could not bind MDL triangle indices");
                return;
            }
            m_indices.allocate(indices.data(), int(indices.size() * sizeof(uint32_t)));
            m_indices.release();
            m_indexCount = GLsizei(indices.size());
            std::fprintf(stderr, "Loaded MDL: %zu vertices, %d triangles\n", vertices.size(), m_indexCount / 3);
        }
        m_vertices.release();

        if (m_indexCount && !m_checker && !m_mesh.textures.empty())
        {
            try
            {
                m_materials.resize(m_mesh.textures.size());
                m_appliedEdits.resize(m_materials.size());
                // The viewer loads every skin family up front so the Skin choice never reloads; the probe needs only family 0.
                const int families = m_settings && m_mesh.skinRefs ? int(m_mesh.skinTable.size()) / m_mesh.skinRefs : 1;
                std::vector<int> used;
                for (const auto &batch : m_mesh.batches)
                    for (int family = 0; family < families; ++family)
                        used.push_back(m_mesh.Texture(batch, family));
                for (const int index : used)
                {
                    auto &material = m_materials[index];
                    if (material)
                        continue;
                    try
                    {
                        auto &input = m_appliedEdits[index];
                        if (m_settings)
                            updateAsset(index, input);
                        material = loadMaterial(index, input);
                        const auto &base = material->Resolve(material->base);
                        std::fprintf(stderr, "Loaded material: %s base %d x %d\n", m_mesh.textures[index].c_str(), base.width(), base.height());
                        if (!material->ignored.empty())
                        {
                            std::fprintf(stderr, "Not applied in %s:", m_mesh.textures[index].c_str());
                            for (const auto &key : material->ignored)
                                std::fprintf(stderr, " %s", key.c_str());
                            std::fputc('\n', stderr);
                        }
                        reportMaterial(index, {}, material->ignored);
                    }
                    catch (const std::runtime_error &error)
                    {
                        if (m_shaderDirectory.empty())
                            throw;
                        markMissing(material, index, error.what());
                    }
                }
            }
            catch (const std::exception &error)
            {
                reportFailure(error.what());
                return;
            }
        }
        else
        {
            const int width = m_indexCount ? 64 : 2, height = m_indexCount ? 64 : 1;
            std::vector<RenderColor> pixels(size_t(width) * height);
            if (m_indexCount)
            {
                for (int y = 0; y < height; ++y)
                    for (int x = 0; x < width; ++x)
                        pixels[y * width + x] = ((x / 8) + (y / 8)) % 2 ? RenderColor{225, 170, 85} : RenderColor{94, 126, 154};
            }
            else
            {
                pixels[0] = {255, 0, 0};
                pixels[1] = {0, 255, 0};
            }
            m_texture.initialize(width, height);
            m_texture.bind();
            hlmv_gl::glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            hlmv_gl::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            hlmv_gl::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            hlmv_gl::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, m_indexCount ? GL_REPEAT : GL_CLAMP_TO_EDGE);
            hlmv_gl::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, m_indexCount ? GL_REPEAT : GL_CLAMP_TO_EDGE);
            m_texture.release();
        }
        try
        {
            m_materialProgram.assign(m_materials.size(), -1);
            m_programLightCount = lightCount();
            if (plain())
            {
                m_programs.push_back(std::make_unique<RenderProgram>());
                initProgram(*m_programs.back(), nullptr, nullptr);
            }
            else if (m_shaderDirectory.empty())
            {
                // Standalone probe: one program from the given GLSL files, driven by the materials' common shader.
                const auto first = std::ranges::find_if(m_materials, [](const auto &m) { return m != nullptr; });
                const Shader *shader = first != m_materials.end() ? (*first)->shader : &m_shaders->FallbackShader();
                m_programs.push_back(std::make_unique<RenderProgram>());
                initProgram(*m_programs.back(), shader, nullptr);
                for (size_t i = 0; i < m_materials.size(); ++i)
                    if (const auto &material = m_materials[i])
                    {
                        if (material->shader != shader)
                            throw std::runtime_error("Materials need different shaders; the probe drives one supplied shader pair");
                        m_materialProgram[i] = 0;
                    }
            }
            else
            {
                // One program per distinct combo; a combo that fails to load turns its materials into the checker.
                std::vector<std::pair<ShaderCombo, std::string>> failed;
                for (size_t i = 0; i < m_materials.size(); ++i)
                {
                    auto &material = m_materials[i];
                    if (!material)
                        continue;
                    if (material->shader)
                    {
                        const auto error = std::ranges::find(failed, material->combo, &std::pair<ShaderCombo, std::string>::first);
                        try
                        {
                            if (error != failed.end())
                                throw std::runtime_error(error->second);
                            m_materialProgram[i] = programFor(*material);
                            continue;
                        }
                        catch (const std::runtime_error &e)
                        {
                            if (error == failed.end())
                                failed.emplace_back(material->combo, e.what());
                            markMissing(material, i, e.what());
                        }
                    }
                    m_materialProgram[i] = programFor(*material);
                }
            }
            collectAnimatedMaterials();
            m_ready = true;
        }
        catch (const std::exception &error)
        {
            reportFailure(error.what());
        }
    }

    // `shader` null: the missing-material checker; `combo` null: the probe's supplied GLSL files.
    void initProgram(RenderProgram &state, const Shader *shader, const ShaderCombo *combo)
    {
        auto &program = state.program.gl;
        state.shader = shader;
        if (combo)
            state.program.combo = *combo;
        if (!shader)
        {
            // Independent of the VCS archive: even a failed shader pair can show the affected mesh.
            program.addShaderFromSourceCode(GlProgram::Vertex,
                "#version 120\n"
                "attribute vec4 v0; attribute vec2 v3; attribute vec3 v1; varying vec2 uv; varying vec3 n,p;\n"
                "uniform vec4 vc[12];\n"
                "void main() { float w = dot(vc[11], v0); uv = v3; n = v1; p = v0.xyz;\n"
                "gl_Position = vec4(dot(vc[8], v0), -dot(vc[9], v0), 2.0 * dot(vc[10], v0) - w, w); }\n");
            if (plain())
                // Untextured host mesh: 0.8 gray, written as sRGB like SFM's shaders.
                program.addShaderFromSourceCode(GlProgram::Fragment,
                    "#version 120\n"
                    "varying vec3 n,p; uniform vec4 hlmvVectors[4], hlmvColors[4], hlmvAmbient; uniform int hlmvLightCount;\n"
                    "void main() { vec3 c = hlmvAmbient.rgb, normal = normalize(n);\n"
                    "for (int i = 0; i < hlmvLightCount; ++i) {\n"
                    "  vec4 v = hlmvVectors[i], color = hlmvColors[i];\n"
                    "  vec3 L = v.w != 0.0 ? -v.xyz : v.xyz - p;\n"
                    "  float d2 = dot(L, L);\n"
                    "  float diffuse = max(dot(normal, L) * inversesqrt(max(d2, 1e-8)), 0.0);\n"
                    "  c += color.rgb * diffuse / (1.0 + color.w * d2);\n"
                    "} c = clamp(c * 0.8, 0.0, 1.0);\n"
                    "vec3 s = mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), c));\n"
                    "gl_FragColor = vec4(s, 1.0); }\n");
            else
                program.addShaderFromSourceCode(GlProgram::Fragment,
                    "#version 120\n"
                    "varying vec2 uv;\n"
                    "void main() { vec2 cell = floor(uv * 2.0); float pink = mod(cell.x + cell.y, 2.0);\n"
                    "gl_FragColor = vec4(pink, 0.0, pink, 1.0); }\n");
        }
        else if (!combo)
        {
            program.addShaderFromSourceFile(GlProgram::Vertex, m_vertexPath);
            program.addShaderFromSourceFile(GlProgram::Fragment, m_fragmentPath);
        }
        else
        {
            const auto add = [&](GlProgram::Stage stage, const std::string &name, uint32_t s, uint32_t d) {
                const auto path = vstd::paths::to_fs(m_shaderDirectory) / (name + ".vcs");
                auto text = togl::LoadVcsShader(path, s, d);
                if (stage == GlProgram::Vertex && combo->wrinkle)
                {
                    // The non-morphing VS receives pre-deformed vertices; supply the stock PS's wrinkle interpolant.
                    const auto main = text.find("void main()");
                    if (main == std::string::npos || text.find("varying vec4 oT5;") == std::string::npos)
                        throw std::runtime_error("Phong vertex shader lacks the expected wrinkle output");
                    text.replace(main, sizeof("void main()") - 1, "void hlmvPhongMain()");
                    text += "\nattribute float hlmvWrinkle;\n"
                            "void main() { hlmvPhongMain(); oT5.w = hlmvWrinkle; }\n";
                }
                if (!program.addShaderFromSourceCode(stage, text))
                    throw std::runtime_error(program.log());
                std::fprintf(stderr, "Loaded VCS: %s static %u dynamic %u\n", name.c_str(), s, d);
            };
            add(GlProgram::Vertex, combo->vs, combo->vsStatic, combo->vsDynamic);
            add(GlProgram::Fragment, combo->ps, combo->psStatic, combo->psDynamic);
        }
        if (program.shaderCount() != 2 || !program.link() || !program.bind())
            throw std::runtime_error("Shader setup failed: " + program.log());
        if (!shader)
        {
            state.program.position = program.attributeLocation("v0");
            state.program.uv = program.attributeLocation("v3");
            if (plain())
                state.program.normal = program.attributeLocation("v1");
            program.release();
            return;
        }
        const bool textured = m_indexCount && !m_checker;
        if (textured)
        {
            const int srgbWrite = program.uniformLocation("flSRGBWrite");
            if (srgbWrite < 0)
                throw std::runtime_error("Regenerate the fragment GLSL with the current vcs2glsl for sRGB output");
            program.setUniformValue(srgbWrite, 1.0f);
        }
        shader->InitProgram(state.program, {textured, m_mesh.hasTangents, m_mesh.center});
        m_phong |= state.program.specular;
        m_vertexLit |= state.program.lit;
        program.release();
    }

    bool drag(Drag mode, float dx, float dy)
    {
        if (!m_indexCount)
            return false;
        if (mode == Drag::Light)
        {
            // HLMV Ctrl+LMB: one degree per pixel, yaw around up, pitch around the screen's horizontal axis.
            const auto right = CrossProduct(Vector(0, 0, 1), cameraDirection()).Normalized();
            Quaternion pitch, yaw;
            AxisAngleQuaternion(right, -dy, pitch);
            AxisAngleQuaternion({0, 0, 1}, dx, yaw);
            m_lightDirection = VectorRotate(m_lightDirection, pitch * yaw).Normalized();
        }
        else if (mode == Drag::Orbit)
        {
            m_yaw = std::remainder(m_yaw - dx * 0.01f, 6.2831853f);
            m_pitch = std::clamp(m_pitch + dy * 0.01f, -1.55f, 1.55f);
        }
        else
        {
            const auto offset = cameraDirection();
            const auto right = CrossProduct(Vector(0, 0, 1), offset).Normalized();
            const auto up = CrossProduct(offset, right);
            const float scale = 2.2f * m_mesh.radius * m_zoom * halfFovTan(m_fov) / halfFovTan(defaultFov) /
                                std::max(1, std::min(m_width, m_height));
            m_pan += (right * -dx + up * dy) * scale;
        }
        m_cameraDirty = true;
        return true;
    }

    struct RotationTarget {
        int index;
        bool eye;
        bool operator==(const RotationTarget &) const = default;
    };

    std::optional<RotationTarget> gizmoTarget() const
    {
        if (!m_ready || !m_settings)
            return std::nullopt;
        const int eye = m_settings->gizmoEye;
        if (m_settings->eyeEdits && size_t(eye) < m_settings->eyeEdits->eyeballs.size() &&
            size_t(m_settings->eyeEdits->eyeballs[eye].bone) < m_pose.size())
            return RotationTarget{eye, true};
        const int bone = m_settings->gizmoBone;
        if (m_settings->showBoneGizmo && m_settings->animation && !m_mesh.weights.empty() && size_t(bone) < m_pose.size())
            return RotationTarget{bone, false};
        return std::nullopt;
    }

    std::optional<matrix3x4_t> gizmoFrame(RotationTarget target) const
    {
        if (!target.eye)
            return m_pose[target.index];
        const auto &eye = m_settings->eyeEdits->eyeballs[target.index];
        const auto local = EyeballRotationFrame(eye);
        if (!local)
            return std::nullopt;
        return ConcatTransforms(m_pose[eye.bone], *local);
    }

    Vector4D clipPoint(const Vector &point) const
    {
        Vector4D clip;
        m_mvp.V4Mul(WithW(point, 1), clip);
        return clip;
    }

    static constexpr float ringPixels = 48.f;
    static const auto &unitRing()
    {
        static const auto points = [] {
            std::array<Vector2D, 64> circle;
            for (size_t i = 0; i < circle.size(); ++i)
            {
                const float angle = DEG2RAD(float(i) * (360.f / circle.size()));
                circle[i].Init(std::cos(angle), std::sin(angle));
            }
            return circle;
        }();
        return points;
    }

    template<class Segment>
    void gizmoSegments(const matrix3x4_t &pose, Segment segment) const
    {
        const auto center = pose.GetOrigin();
        const auto clip = clipPoint(center);
        if (clip.w <= 0 || clip.z < 0 || clip.z > clip.w || m_width <= 0 || m_height <= 0)
            return;
        const float radius = 2 * ringPixels * clip.w * halfFovTan(m_fov) / m_width;
        for (int axis = 0; axis < 3; ++axis)
        {
            const auto u = pose.GetColumn(MatrixAxisType_t((axis + 1) % 3)).Normalized() * radius;
            const auto v = pose.GetColumn(MatrixAxisType_t((axis + 2) % 3)).Normalized() * radius;
            const auto &circle = unitRing();
            auto from = center + u;
            for (size_t step = 1; step <= circle.size(); ++step)
            {
                const auto &point = circle[step % circle.size()];
                const auto to = center + u * point.x + v * point.y;
                segment(axis, from, to);
                from = to;
            }
        }
    }

    bool beginRotation(float x, float y)
    {
        endRotation();
        const auto target = gizmoTarget();
        const auto pose = target ? gizmoFrame(*target) : std::nullopt;
        if (!pose)
            return false;
        const Vector2D cursor(x * m_width, y * m_height);
        float bestDistance = 7.f, bestDepth = std::numeric_limits<float>::infinity();
        gizmoSegments(*pose, [&](int axis, const Vector &from, const Vector &to) {
            const auto a = clipPoint(from), b = clipPoint(to);
            if (a.w <= 0 || b.w <= 0)
                return;
            const auto pixel = [&](const Vector4D &p) {
                return Vector2D((1 + p.x / p.w) * 0.5f * m_width, (1 - p.y / p.w) * 0.5f * m_height);
            };
            const auto start = pixel(a), tangent = pixel(b) - start;
            const float lengthSquared = tangent.LengthSqr();
            if (lengthSquared < 0.25f)
                return;
            const float t = std::clamp((cursor - start).Dot(tangent) / lengthSquared, 0.f, 1.f);
            const float distance = (cursor - (start + tangent * t)).Length();
            const float depth = a.w + (b.w - a.w) * t;
            // Edge-on rings have overlapping halves; prefer the nearer segment when distances tie.
            if (distance < 7.f && (distance < bestDistance - 0.5f ||
                (std::abs(distance - bestDistance) <= 0.5f && depth < bestDepth)))
            {
                bestDistance = distance;
                bestDepth = depth;
                m_rotationDrag = RotationDrag{*target, axis, tangent / std::sqrt(lengthSquared)};
            }
        });
        return m_rotationDrag.has_value();
    }

    bool dragRotation(float dx, float dy)
    {
        if (!m_rotationDrag)
            return false;
        const auto &drag = *m_rotationDrag;
        if (drag.target == gizmoTarget())
        {
            // shortcut: drag along the tangent captured at press; use arc tracking if freehand circling is needed.
            const float pixels = Vector2D(dx * m_width, dy * m_height).Dot(drag.tangent);
            if (pixels != 0)
            {
                const float degrees = RAD2DEG(pixels / ringPixels);
                if (drag.target.eye) {
                    auto &eye = m_settings->eyeEdits->eyeballs[drag.target.index];
                    if (RotateEyeball(eye, drag.axis, degrees) && m_settings->reportEyeRotation)
                        m_settings->reportEyeRotation();
                    return true;
                }
                Vector axis(0, 0, 0);
                axis[drag.axis] = 1;
                Quaternion rotation;
                AxisAngleQuaternion(axis, degrees, rotation);
                auto &offset = m_settings->animation->previewBoneRotations
                    .try_emplace(drag.target.index, 0.f, 0.f, 0.f, 1.f).first->second;
                offset = offset * rotation;
                QuaternionNormalize(offset);
            }
        }
        return true; // A grabbed ring must not fall through to camera input.
    }

    void endRotation() { m_rotationDrag.reset(); }

    void drawRotationGizmo(RotationTarget target)
    {
        const auto pose = gizmoFrame(target);
        if (!pose)
            return;
        constexpr float colors[][3] = {{1, 0.18f, 0.18f}, {0.25f, 1, 0.25f}, {0.25f, 0.55f, 1}};
        gizmoSegments(*pose, [&](int axis, const Vector &from, const Vector &to) {
            if (m_rotationDrag && m_rotationDrag->target == target && m_rotationDrag->axis == axis)
                hlmv_gl::glColor3f(1, 1, 0.25f);
            else
                hlmv_gl::glColor3f(colors[axis][0], colors[axis][1], colors[axis][2]);
            hlmv_gl::glVertex3f(from.x, from.y, from.z);
            hlmv_gl::glVertex3f(to.x, to.y, to.z);
        });
    }

    bool wheel(float angleDelta)
    {
        if (!m_indexCount)
            return false;
        // Uncapped; only reject values the projection cannot represent.
        if (const float zoom = m_zoom * std::exp(-angleDelta / 960.0f); std::isnormal(zoom) && std::isnormal(m_mesh.radius * zoom))
            m_zoom = zoom;
        m_cameraDirty = true;
        return true;
    }

    Vector cameraDirection() const
    {
        const auto horizontal = std::cos(m_pitch);
        return {std::cos(m_yaw) * horizontal, std::sin(m_yaw) * horizontal, std::sin(m_pitch)};
    }

    void uploadCamera()
    {
        if (!m_cameraDirty || !m_indexCount || m_width <= 0 || m_height <= 0)
            return;
        m_cameraDirty = false;
        if (m_hostCamera)
        {
            // OpenGL clip rows; the shaders rebuild GL depth as 2 * row2 - row3, so row2 is stored as (z + w) / 2.
            const VMatrix clip = m_hostCamera->projection * m_hostCamera->view;
            const Vector4D rows[] = {MatrixGetRowAsVector4D(clip, 0), -MatrixGetRowAsVector4D(clip, 1),
                                     (MatrixGetRowAsVector4D(clip, 2) + MatrixGetRowAsVector4D(clip, 3)) * 0.5f,
                                     MatrixGetRowAsVector4D(clip, 3)};
            uploadClipRows(rows);
            m_eye = m_hostCamera->eye;
            m_view = m_hostCamera->view.As3x4();
            return;
        }
        const auto radius = m_mesh.radius;
        const auto target = m_mesh.center + m_pan;
        // HLMV's PerspectiveX: the FOV spans the viewport width.
        // Like HLMV, the distance ignores the FOV: a wider lens shows the model smaller.
        const float distance = 1.1f * radius * m_zoom / (halfFovTan(defaultFov) * std::min(1.0f, float(m_height) / float(m_width)));
        const auto eye = target + cameraDirection() * distance;
        const float reach = m_pan.Length() + 2 * radius;
        const float zNear = std::max(distance - reach, distance * 0.01f);
        m_view = ViewerLookAt(eye, target, {0, 0, 1});
        VMatrix projection;
        MatrixBuildPerspectiveX(projection, m_fov, double(m_width) / m_height, zNear, distance + reach);
        m_mvp = projection * VMatrix(m_view);
        // Translated SFM shaders already convert Source's Y and depth conventions to OpenGL.
        const Vector4D rows[] = {MatrixGetRowAsVector4D(m_mvp, 0), -MatrixGetRowAsVector4D(m_mvp, 1),
                                 MatrixGetRowAsVector4D(m_mvp, 2), MatrixGetRowAsVector4D(m_mvp, 3)};
        uploadClipRows(rows);
        m_eye = eye;
    }

    void uploadClipRows(const Vector4D (&rows)[4])
    {
        std::ranges::copy(rows, m_clipRows);
        for (const auto &slot : m_programs)
        {
            auto &program = slot->program.gl;
            program.bind();
            program.setUniformValueArray("vc[8]", rows, 4); // shaderapi's model-view-projection rows
            program.release();
        }
    }

    void drawScene(bool specular)
    {
        m_drawCalls = 0;
        const auto background = m_settings ? m_settings->background : RenderColor{};
        uploadCamera();
        updateEyes();
        renderAmbientOcclusion();
        hlmv_gl::glClearColor(background.redF(), background.greenF(), background.blueF(), 1);
        if (m_indexCount)
            hlmv_gl::glEnable(GL_DEPTH_TEST);
        hlmv_gl::glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        hlmv_gl::glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        // Source shaders write depth or material alpha to dest alpha (eye shaders: c29.w * depth); the viewer
        // shows the window opaque, and premultiplied readback (screenshots) would turn those pixels black.
        hlmv_gl::glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
        const bool wireframe = m_settings && m_settings->wireframe;
        if (wireframe)
            hlmv_gl::glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
        // studiorender's R_StudioRenderModel: opaque meshes first (grouped by program here), then the translucent ones
        // in mesh order, switching programs between runs.
        const auto translucent = [&](size_t b) {
            const int texture = textureOf(m_mesh.batches[b]);
            return visible(m_mesh.batches[b]) && m_materials[texture]->translucent();
        };
        const auto programOf = [&](size_t b) { return m_materialProgram[textureOf(m_mesh.batches[b])]; };
        for (size_t i = 0; i < m_programs.size(); ++i)
            drawPass(*m_programs[i], int(i), specular, [&](size_t b) {
                return visible(m_mesh.batches[b]) && programOf(b) == int(i) && !m_materials[textureOf(m_mesh.batches[b])]->translucent();
            });
        for (size_t first = 0; !m_materials.empty() && first < m_mesh.batches.size();)
        {
            if (!translucent(first) || programOf(first) < 0)
            {
                ++first;
                continue;
            }
            const int program = programOf(first);
            size_t last = first + 1;
            while (last < m_mesh.batches.size() && (!translucent(last) || programOf(last) == program))
                ++last;
            drawPass(*m_programs[program], program, specular,
                     [&](size_t b) { return b >= first && b < last && translucent(b) && programOf(b) == program; });
            first = last;
        }
        if (wireframe)
            hlmv_gl::glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
        if (m_indexCount && m_settings && anyOverlay())
            drawOverlays();
        if (m_indexCount)
            hlmv_gl::glDisable(GL_DEPTH_TEST);
        hlmv_gl::glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    }

    // SFM's SSAO buffer for this frame's Phong and EyeRefract draws, from the opaque visible meshes.
    void renderAmbientOcclusion()
    {
        m_occlusionReady = false;
        m_screenSize = {};
        if (!m_settings || !m_settings->ambientOcclusion || !m_indexCount || m_materials.empty() || m_occlusionFailed)
            return;
        try
        {
            if (!m_ambientOcclusion)
                m_ambientOcclusion = std::make_unique<AmbientOcclusionPass>();
            // The GL clip matrix the shaders build from the vc[8..11] rows.
            VMatrix clip;
            const Vector4D gl[] = {m_clipRows[0], -m_clipRows[1], m_clipRows[2] * 2 - m_clipRows[3], m_clipRows[3]};
            for (int row = 0; row < 4; ++row)
                for (int column = 0; column < 4; ++column)
                    clip[row][column] = gl[row][column];
            m_ambientOcclusion->render(clip, *m_settings->ambientOcclusion, [&](int position, int normal) {
                m_vertices.bind();
                m_indices.bind();
                hlmv_gl::glEnableVertexAttribArray(position);
                hlmv_gl::glVertexAttribPointer(position, 4, GL_FLOAT, GL_FALSE, sizeof(Vertex),
                                               reinterpret_cast<const void *>(offsetof(Vertex, position)));
                hlmv_gl::glEnableVertexAttribArray(normal);
                hlmv_gl::glVertexAttribPointer(normal, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex),
                                               reinterpret_cast<const void *>(offsetof(Vertex, normal)));
                for (const auto &batch : m_mesh.batches)
                    if (visible(batch) && !m_materials[textureOf(batch)]->translucent())
                        hlmv_gl::glDrawElements(GL_TRIANGLES, GLsizei(batch.count), GL_UNSIGNED_INT,
                                                reinterpret_cast<const void *>(batch.first * sizeof(uint32_t)));
                hlmv_gl::glDisableVertexAttribArray(normal);
                hlmv_gl::glDisableVertexAttribArray(position);
                m_indices.release();
                m_vertices.release();
            });
            m_screenSize = m_ambientOcclusion->screenSize();
            m_occlusionReady = true;
        }
        catch (const std::exception &error)
        {
            m_occlusionFailed = true; // reported once; the materials draw unoccluded
            reportFailure(error.what());
        }
    }

    bool anyOverlay() const
    {
        const auto &s = *m_settings;
        return (s.wireframeOverlay && !s.wireframe) || s.showOriginAxis || s.showBones || s.showAttachments ||
               s.showHitboxes || s.showNormals || (s.showTangents && m_mesh.hasTangents) || s.highlightBone >= 0 ||
               s.highlightHitbox >= 0 || gizmoTarget().has_value();
    }

    void drawOverlays()
    {
        hlmv_gl::glMatrixMode(GL_PROJECTION);
        hlmv_gl::glPushMatrix();
        hlmv_gl::glLoadMatrixf(OpenGLClipTranspose(m_mvp).Base());
        hlmv_gl::glMatrixMode(GL_MODELVIEW);
        hlmv_gl::glPushMatrix();
        hlmv_gl::glLoadIdentity();
        hlmv_gl::glDepthMask(GL_FALSE);

        if (m_settings->wireframeOverlay && !m_settings->wireframe)
        {
            m_vertices.bind();
            m_indices.bind();
            hlmv_gl::glEnableClientState(GL_VERTEX_ARRAY);
            hlmv_gl::glVertexPointer(4, GL_FLOAT, sizeof(Vertex), nullptr);
            hlmv_gl::glColor3f(1, 1, 1);
            // Pull coplanar lines forward without showing edges behind the model.
            hlmv_gl::glPolygonOffset(-1, -1);
            hlmv_gl::glEnable(GL_POLYGON_OFFSET_LINE);
            hlmv_gl::glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
            drawVisibleBatches();
            hlmv_gl::glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
            hlmv_gl::glDisable(GL_POLYGON_OFFSET_LINE);
            hlmv_gl::glDisableClientState(GL_VERTEX_ARRAY);
            m_indices.release();
            m_vertices.release();
        }

        if (m_settings->showOriginAxis)
        {
            const float length = m_settings->originAxisLength;
            hlmv_gl::glBegin(GL_LINES);
            hlmv_gl::glColor3f(1, 0, 0);
            hlmv_gl::glVertex3f(0, 0, 0);
            hlmv_gl::glVertex3f(length, 0, 0);
            hlmv_gl::glColor3f(0, 1, 0);
            hlmv_gl::glVertex3f(0, 0, 0);
            hlmv_gl::glVertex3f(0, length, 0);
            hlmv_gl::glColor3f(0, 0, 1);
            hlmv_gl::glVertex3f(0, 0, 0);
            hlmv_gl::glVertex3f(0, 0, length);
            hlmv_gl::glEnd();
        }

        const auto &s = *m_settings;
        if (s.showNormals || (s.showTangents && m_mesh.hasTangents))
            updateDrawnVertices();
        const auto vertex = [&](const Vector &p) { hlmv_gl::glVertex3f(p.x, p.y, p.z); };
        const auto line = [&](const Vector &from, const Vector &to) { vertex(from); vertex(to); };
        // HLMV's drawTransform: the matrix axes in red, green and blue.
        const auto axes = [&](const matrix3x4_t &m, float length, bool jiggleYForward = false) {
            const auto origin = m.GetOrigin();
            for (int axis = 0; axis < 3; ++axis)
            {
                hlmv_gl::glColor3f(axis == 0, axis == 1, axis == 2);
                const int column = jiggleYForward && axis != 0 ? 3 - axis : axis;
                const float direction = jiggleYForward && axis == 1 ? -length : length;
                line(origin, origin + m.GetColumn(MatrixAxisType_t(column)).Normalized() * direction);
            }
        };

        if (s.showNormals || (s.showTangents && m_mesh.hasTangents))
        {
            // shortcut: immediate-mode lines every frame; cache a line buffer if dense models get slow.
            if (m_debugVerticesDirty)
            {
                deformCpu();
                m_debugVerticesDirty = false;
            }
            const auto &vertices = currentVertices();
            const float length = s.originAxisLength * 0.1f;
            hlmv_gl::glBegin(GL_LINES);
            for (const auto index : m_drawnVertices)
            {
                const auto &v = vertices[index];
                const Vector position(v.position[0], v.position[1], v.position[2]);
                const Vector normal(v.normal[0], v.normal[1], v.normal[2]);
                if (s.showNormals)
                {
                    hlmv_gl::glColor3f(0, 0, 1);
                    line(position, position + normal * length);
                }
                if (s.showTangents && m_mesh.hasTangents)
                {
                    const Vector tangent(v.tangent[0], v.tangent[1], v.tangent[2]);
                    hlmv_gl::glColor3f(1, 0, 0);
                    line(position, position + tangent * length);
                    hlmv_gl::glColor3f(0, 1, 0);
                    line(position, position + CrossProduct(normal, tangent) * (v.tangent[3] * length));
                }
            }
            hlmv_gl::glEnd();
        }

        // Skeleton overlays show through the mesh, like HLMV's debug materials.
        hlmv_gl::glDisable(GL_DEPTH_TEST);
        hlmv_gl::glBegin(GL_LINES);
        const auto &sets = m_settings->hitboxSets;
        const int highlight = s.highlightHitbox;
        if ((s.showHitboxes || highlight >= 0) && s.hitboxSet >= 0 && size_t(s.hitboxSet) < sets.size())
        {
            static constexpr float hullColor[8][3] = {{1, 1, 1}, {1, .5f, .5f}, {.5f, 1, .5f}, {1, 1, .5f},
                                                      {.5f, .5f, 1}, {1, .5f, 1}, {.5f, 1, 1}, {1, 1, 1}};
            const auto &boxes = sets[s.hitboxSet].boxes;
            for (size_t i = 0; i < boxes.size(); ++i)
            {
                const auto &box = boxes[i];
                if (box.bone < 0 || size_t(box.bone) >= m_pose.size())
                    continue;
                // HLMV dims every box but the highlighted one.
                const float dim = highlight >= 0 && size_t(highlight) != i ? 0.6f : 1.0f;
                const auto *color = hullColor[(box.group % 8 + 8) % 8];
                hlmv_gl::glColor3f(color[0] * dim, color[1] * dim, color[2] * dim);
                // Source AngleMatrix: yaw about Z, then pitch about Y, then roll about X.
                matrix3x4_t local;
                AngleMatrix(QAngle(box.angles.x, box.angles.y, box.angles.z), local);
                const auto transform = ConcatTransforms(m_pose[box.bone], local);
                // shortcut: capsules draw as their bounds grown by the radius; draw true capsules if CS:GO models need it.
                const Vector grow(std::max(box.radius, 0.0f), std::max(box.radius, 0.0f), std::max(box.radius, 0.0f));
                const auto min = box.min - grow, max = box.max + grow;
                const auto corner = [&](int c) {
                    return VectorTransform(Vector(c & 1 ? max.x : min.x, c & 2 ? max.y : min.y, c & 4 ? max.z : min.z), transform);
                };
                for (int c = 0; c < 8; ++c)
                    for (int bit = 1; bit < 8; bit <<= 1)
                        if (!(c & bit))
                            line(corner(c), corner(c | bit));
            }
        }
        // HLMV's DrawBones: a highlighted bone shows alone, with yellow links to its children.
        const int highlightBone = s.highlightBone;
        if (s.showBones || highlightBone >= 0)
            for (size_t i = 0; i < m_pose.size(); ++i)
            {
                const auto &bone = m_pose[i];
                if (const int parent = m_mesh.boneParents[i]; parent >= 0 && (highlightBone < 0 || parent == highlightBone))
                {
                    axes(bone, s.originAxisLength * 0.1f);
                    hlmv_gl::glColor3f(highlightBone >= 0, 1, highlightBone < 0);
                    line(m_pose[parent].GetOrigin(), bone.GetOrigin());
                }
                if (highlightBone < 0 || size_t(highlightBone) == i)
                    axes(bone, s.originAxisLength * 0.4f,
                         highlightBone >= 0 && s.animation && s.animation->JiggleUsesYForward(highlightBone));
            }
        if (s.showAttachments)
            for (const auto &attachment : m_mesh.attachments)
                axes(ConcatTransforms(m_pose[attachment.bone], attachment.local), s.originAxisLength * 0.4f);
        if (const auto target = gizmoTarget())
            drawRotationGizmo(*target);
        hlmv_gl::glEnd();
        hlmv_gl::glEnable(GL_DEPTH_TEST);

        hlmv_gl::glColor3f(1, 1, 1);
        hlmv_gl::glDepthMask(GL_TRUE);
        hlmv_gl::glPopMatrix();
        hlmv_gl::glMatrixMode(GL_PROJECTION);
        hlmv_gl::glPopMatrix();
        hlmv_gl::glMatrixMode(GL_MODELVIEW);
    }

    void boneLabels(const std::function<void(float, float, std::string_view)> &draw) const
    {
        if (!m_ready || !m_indexCount || !m_settings || !m_settings->showBoneNames ||
            (!m_settings->showBones && m_settings->highlightBone < 0))
            return;
        for (size_t i = 0; i < m_mesh.info.bones.size() && i < m_pose.size(); ++i)
        {
            if (m_settings->highlightBone >= 0 && i != size_t(m_settings->highlightBone))
                continue;
            Vector4D clip;
            m_mvp.V4Mul(WithW(m_pose[i].GetOrigin(), 1), clip);
            if (clip.w > 0)
                draw((clip.x / clip.w + 1) * 0.5f * m_width,
                     (1 - clip.y / clip.w) * 0.5f * m_height, m_mesh.info.bones[i]);
        }
    }

    // The material's shadow state (CBaseShader): blending without depth writes (EnableAlphaBlending), D3D9's
    // fixed-function alpha test (the GL compatibility profile still applies it after the shader), and
    // SetInitialShadowState's $nocull, $decal and $ignorez. Null restores the defaults used by overlays.
    void applyMaterialState(const Material *material)
    {
        const auto blend = material ? material->effectiveBlend() : MaterialBlend::None;
        if (blend == MaterialBlend::None)
            hlmv_gl::glDisable(GL_BLEND);
        else
        {
            hlmv_gl::glEnable(GL_BLEND);
            switch (blend)
            {
            case MaterialBlend::Blend: hlmv_gl::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); break;
            case MaterialBlend::Add: hlmv_gl::glBlendFunc(GL_ONE, GL_ONE); break;
            default: hlmv_gl::glBlendFunc(GL_SRC_ALPHA, GL_ONE); break;
            }
        }
        const bool decal = material && material->decal, ignoreZ = material && material->ignoreZ;
        hlmv_gl::glDepthMask(blend == MaterialBlend::None && !decal && !ignoreZ ? GL_TRUE : GL_FALSE);
        if (ignoreZ)
            hlmv_gl::glDisable(GL_DEPTH_TEST);
        else
            hlmv_gl::glEnable(GL_DEPTH_TEST);
        if (decal) // SHADER_POLYOFFSET_DECAL
        {
            hlmv_gl::glEnable(GL_POLYGON_OFFSET_FILL);
            hlmv_gl::glPolygonOffset(-1, -1);
        }
        else
            hlmv_gl::glDisable(GL_POLYGON_OFFSET_FILL);
        if (material && !material->noCull)
            hlmv_gl::glEnable(GL_CULL_FACE);
        else
            hlmv_gl::glDisable(GL_CULL_FACE);
        if (material && material->alphaTest)
        {
            hlmv_gl::glEnable(GL_ALPHA_TEST);
            hlmv_gl::glAlphaFunc(GL_GEQUAL, material->alphaTestReference);
        }
        else
            hlmv_gl::glDisable(GL_ALPHA_TEST);
    }

    // HLMV's Skin choice remaps each mesh's material slot through the selected skin family.
    int textureOf(const MeshBatch &batch) const { return m_mesh.Texture(batch, m_settings ? m_settings->skin : 0); }

    // Bodygroups: each body part draws only its selected submodel (HLMV's SetBodygroup); default submodel 0.
    bool visible(const MeshBatch &batch) const
    {
        const auto *groups = m_settings ? &m_settings->bodygroups : nullptr;
        return batch.model == (groups && size_t(batch.bodyPart) < groups->size() ? (*groups)[batch.bodyPart] : 0);
    }

    // SFM HLMV's Model tab stats: draw calls, the visible submodels' vertices and indexes, and translucency.
    void reportStats()
    {
        if (!m_indexCount || !m_settings || !m_settings->reportStats)
            return;
        updateDrawnVertices();
        ViewportStats stats{m_drawCalls, int(m_drawnVertices.size())};
        for (const auto &batch : m_mesh.batches)
            if (visible(batch))
            {
                stats.indices += int(batch.count);
                if (const int texture = textureOf(batch); size_t(texture) < m_materials.size() && m_materials[texture])
                    stats.transparent |= m_materials[texture]->translucent();
            }
        if (stats != m_stats)
            m_settings->reportStats(m_stats = stats);
    }

    void drawVisibleBatches()
    {
        for (const auto &batch : m_mesh.batches)
            if (visible(batch))
            {
                hlmv_gl::glDrawElements(GL_TRIANGLES, GLsizei(batch.count), GL_UNSIGNED_INT,
                               reinterpret_cast<const void *>(batch.first * sizeof(uint32_t)));
                ++m_drawCalls;
            }
    }

    void updateDrawnVertices()
    {
        if (m_drawnFor == m_settings->bodygroups)
            return;
        m_drawnFor = m_settings->bodygroups;
        m_drawnVertices.clear();
        for (const auto &batch : m_mesh.batches)
            if (visible(batch))
                m_drawnVertices.insert(m_drawnVertices.end(), m_mesh.indices.begin() + batch.first,
                                       m_mesh.indices.begin() + batch.first + batch.count);
        std::ranges::sort(m_drawnVertices);
        m_drawnVertices.erase(std::ranges::unique(m_drawnVertices).begin(), m_drawnVertices.end());
    }

    const MdlEyeSettings &eyes() const
    {
        return m_settings && m_settings->eyeEdits ? *m_settings->eyeEdits : m_mesh.eyes;
    }

    float eyeMaxDeflection() const { return EyeMaxDeflection(eyes()); }

    Vector eyeViewTarget() const
    {
        const auto controller = [&](size_t axis) {
            const auto &[i, range] = eyes().look[axis];
            if (i < 0)
                return 0.f;
            const float raw = m_settings && size_t(i) < m_settings->flexRaw.size() ? m_settings->flexRaw[i] : 0.f;
            return std::lerp(range.min, range.max, raw);
        };
        return EyeViewTarget(m_mesh, eyes(), m_pose, m_eye, m_settings && m_settings->eyeLook,
                             m_settings ? m_settings->eyeConvergence : 0.f, controller(0), controller(1));
    }

    // studiorender's R_StudioEyeballPosition for every eyeball (r_studioflex.cpp), as SetEyeMaterialVars hands it
    // to the eye shaders.
    void updateEyes()
    {
        const auto &eyeballs = eyes().eyeballs;
        m_eyeStates.resize(eyeballs.size());
        m_eyeForward.resize(eyeballs.size());
        if (eyeballs.empty())
            return;
        const bool allRest = m_settings && m_settings->eyeRestDirection;
        const auto target = allRest ? Vector(0, 0, 0) : eyeViewTarget();
        for (size_t i = 0; i < eyeballs.size(); ++i)
        {
            const bool rest = allRest || (m_settings && size_t(m_settings->gizmoEye) == i);
            const auto eye = PoseEyeball(eyeballs[i], m_pose[eyeballs[i].bone], rest ? std::nullopt : std::optional(target));
            m_eyeForward[i] = eye.forward;
            m_eyeStates[i] = {eye.origin, eye.up, eye.irisU, eye.irisV};
        }
    }

    void setCamera(float yaw, float pitch, float zoom, Vector pan)
    {
        m_yaw = std::remainder(yaw, 6.2831853f);
        m_pitch = std::clamp(pitch, -1.55f, 1.55f);
        if (std::isnormal(zoom))
            m_zoom = zoom;
        m_pan = pan;
        m_pendingOrbit.reset();
        m_hostCamera.reset();
        m_cameraDirty = true;
    }

    void setPose(std::span<const matrix3x4_t> boneToModel, bool jiggle)
    {
        if (!boneToModel.empty() && (boneToModel.size() != m_mesh.bones.size() ||
            !std::ranges::all_of(boneToModel, [](const auto &m) { return m.IsValid(); })))
            throw std::invalid_argument("expected a finite bone-to-model matrix for every bone");
        const bool simulate = jiggle && !boneToModel.empty();
        if (simulate)
        {
            if (!m_settings || !m_settings->animation || m_settings->animation->BoneCount() != int(boneToModel.size()))
                throw std::invalid_argument("host jiggle needs an animated model with matching bones");
            for (const auto &m : boneToModel)
            {
                VMatrix inverse;
                if (!VMatrix(m).InverseGeneral(inverse))
                    throw std::invalid_argument("host jiggle needs invertible bone transforms");
            }
        }
        if (simulate != !m_jiggleInput.empty())
            m_settings->animation->ResetJiggleSimulation();
        m_hostPose = !boneToModel.empty();
        if (simulate)
        {
            m_jiggleInput.assign(boneToModel.begin(), boneToModel.end());
            stepHostJiggle();
        }
        else
        {
            m_jiggleInput.clear();
            if (m_hostPose)
                m_pose.assign(boneToModel.begin(), boneToModel.end());
        }
        m_geometryDirty = true;
    }

    void stepHostJiggle()
    {
        if (m_jiggleInput.empty())
            return;
        m_settings->animation->JiggleHostPose(m_jiggleInput, m_pose);
        m_geometryDirty = true;
    }

    ViewportInspection::Camera camera() const { return {m_yaw, m_pitch, m_zoom, m_fov, m_pan, m_eye, m_mesh.center + m_pan}; }

    ViewportInspection inspect() const
    {
        ViewportInspection result{};
        result.camera = camera();
        const auto boneName = [&](int bone) -> std::string {
            return size_t(bone) < m_mesh.info.bones.size() ? m_mesh.info.bones[bone] : std::string{};
        };
        result.attachments.reserve(m_mesh.attachments.size());
        for (size_t i = 0; i < m_mesh.attachments.size() && i < m_mesh.info.attachments.size(); ++i)
        {
            const auto &attachment = m_mesh.attachments[i];
            if (size_t(attachment.bone) >= m_pose.size())
                continue;
            const auto world = ConcatTransforms(m_pose[attachment.bone], attachment.local);
            result.attachments.push_back({m_mesh.info.attachments[i], boneName(attachment.bone), world.GetOrigin(),
                                           world.GetColumn(FORWARD_AXIS), world.GetColumn(LEFT_AXIS), world.GetColumn(UP_AXIS)});
        }
        const auto &eyeballs = eyes().eyeballs;
        result.eyes.reserve(eyeballs.size());
        for (size_t i = 0; i < eyeballs.size() && i < m_eyeForward.size(); ++i)
        {
            const auto &eyeball = eyeballs[i];
            if (size_t(eyeball.bone) >= m_pose.size())
                continue;
            result.eyes.push_back({boneName(eyeball.bone), VectorTransform(eyeball.org, m_pose[eyeball.bone]), m_eyeForward[i],
                                   eyeball.radius, eyeball.irisScale});
        }
        result.flexControllers.reserve(m_mesh.flex.controllers.size());
        for (size_t i = 0; i < m_mesh.flex.controllers.size(); ++i)
        {
            const auto &controller = m_mesh.flex.controllers[i];
            const float raw = m_settings && i < m_settings->flexRaw.size() ? m_settings->flexRaw[i] : 0.f;
            const auto range = ControllerRange(m_mesh.flex, int(i), eyes().look);
            result.flexControllers.push_back({controller.name, range.min, range.max, std::lerp(range.min, range.max, raw)});
        }
        result.maxEyeDeflection = eyeMaxDeflection();
        result.bones = int(m_pose.size());
        result.materials = m_mesh.textures;
        if (!eyeballs.empty() && !m_pose.empty() && !(m_settings && m_settings->eyeRestDirection))
            result.eyeTarget = eyeViewTarget();
        return result;
    }

    // Draws the batches `draws` selects with one program; without model materials, every visible batch.
    void drawPass(RenderProgram &state, int programIndex, bool specular, const std::function<bool(size_t)> &draws)
    {
        if (!m_materials.empty())
        {
            bool any = false;
            for (size_t b = 0; b < m_mesh.batches.size() && !any; ++b)
                any = draws(b);
            if (!any)
                return;
        }
        else if (programIndex != 0)
            return;
        auto &inputs = state.program;
        auto &program = inputs.gl;
        program.bind();
        FrameState frame;
        frame.camera = m_eye;
        frame.center = m_mesh.center;
        frame.specular = specular;
        frame.ambientOcclusion = m_occlusionReady ? &m_ambientOcclusion->result() : nullptr;
        frame.screenSize = m_screenSize;
        ViewerLight defaultLight{m_lightDirection, {1, 1, 1}, 0, true};
        if (m_settings && m_settings->hostLighting)
        {
            const auto &lighting = *m_settings->hostLighting;
            frame.lights = std::span(lighting.lights).first(lighting.count);
            frame.ambient = WithW(lighting.ambient, 1);
        }
        else
        {
            frame.lights = std::span(&defaultLight, 1);
            if (m_settings)
            {
                defaultLight.color = {m_settings->light.redF(), m_settings->light.greenF(), m_settings->light.blueF()};
                frame.ambient = {m_settings->ambient.redF(), m_settings->ambient.greenF(), m_settings->ambient.blueF(), 1};
            }
        }
        if (!state.shader && plain())
        {
            std::array<Vector4D, MaxViewerLights> vectors, colors;
            for (size_t i = 0; i < frame.lights.size(); ++i)
            {
                const auto &light = frame.lights[i];
                vectors[i] = WithW(light.vector, float(light.directional));
                colors[i] = WithW(light.color, light.directional ? 0.f : light.quadratic);
            }
            const int count = int(frame.lights.size());
            program.setUniformValue("hlmvLightCount", count);
            if (count)
            {
                program.setUniformValueArray("hlmvVectors", vectors.data(), count);
                program.setUniformValueArray("hlmvColors", colors.data(), count);
            }
            program.setUniformValue("hlmvAmbient", frame.ambient);
        }
        // studiorender's R_MouthSetupVertexShader, mouth 0: forward rotated by its bone and negated, flex weight clamped.
        if (!m_mesh.mouths.empty())
        {
            const auto &mouth = m_mesh.mouths.front();
            const float weight = size_t(mouth.flexdesc) < m_flexWeights.size() ? m_flexWeights[mouth.flexdesc] : 0.f;
            const auto forward = size_t(mouth.bone) < m_pose.size() ? VectorRotate(mouth.forward, m_pose[mouth.bone]) : mouth.forward;
            frame.mouth = WithW(-forward, std::clamp(weight, 0.f, 1.f));
        }
        // The probe quad keeps the program's static camera and lights.
        if (state.shader && m_indexCount)
            state.shader->SetFrame(inputs, frame);
        m_vertices.bind();
        if (m_materials.empty())
            m_texture.bind(0);
        const auto attribute = [&](int location, size_t offset, int count) {
            program.enableAttributeArray(location);
            program.setAttributeBuffer(location, GL_FLOAT, int(offset), count, sizeof(Vertex));
        };
        attribute(inputs.position, offsetof(Vertex, position), 4);
        attribute(inputs.uv, offsetof(Vertex, uv), 2);
        if (inputs.normal >= 0)
        {
            if (m_indexCount)
                attribute(inputs.normal, offsetof(Vertex, normal), 3);
            else
                program.setAttributeValue(inputs.normal, Vector4D{0, 0, 1, 0});
        }
        if (inputs.tangent >= 0)
            attribute(inputs.tangent, offsetof(Vertex, tangent), 4);
        if (inputs.wrinkle >= 0)
            attribute(inputs.wrinkle, offsetof(Vertex, wrinkle), 1);
        if (inputs.color >= 0)
            program.setAttributeValue(inputs.color, Vector4D{1, 1, 1, 1});
        for (const int delta : {inputs.delta, inputs.deltaNormal})
            if (delta >= 0)
                program.setAttributeValue(delta, Vector4D{0, 0, 0, 0});
        if (m_indexCount)
        {
            m_indices.bind();
            if (m_materials.empty())
                drawVisibleBatches();
            else
                for (size_t b = 0; b < m_mesh.batches.size(); ++b)
                {
                    if (!draws(b))
                        continue;
                    const auto &batch = m_mesh.batches[b];
                    auto &material = *m_materials[textureOf(batch)];
                    applyMaterialState(&material);
                    if (state.shader)
                    {
                        const bool eyeball = batch.eyeball >= 0 && size_t(batch.eyeball) < m_eyeStates.size();
                        state.shader->SetDraw(inputs, material, frame, eyeball ? m_eyeStates[batch.eyeball] : EyeState{});
                    }
                    hlmv_gl::glDrawElements(GL_TRIANGLES, GLsizei(batch.count), GL_UNSIGNED_INT,
                                   reinterpret_cast<const void *>(batch.first * sizeof(uint32_t)));
                    ++m_drawCalls;
                }
            hlmv_gl::glActiveTexture(GL_TEXTURE0);
            m_indices.release();
            if (!m_materials.empty())
                applyMaterialState(nullptr); // restore defaults for the next pass, overlays and readback
            if (inputs.normal >= 0)
                program.disableAttributeArray(inputs.normal);
        }
        else
            hlmv_gl::glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        if (inputs.tangent >= 0)
            program.disableAttributeArray(inputs.tangent);
        if (inputs.wrinkle >= 0)
            program.disableAttributeArray(inputs.wrinkle);
        program.disableAttributeArray(inputs.uv);
        program.disableAttributeArray(inputs.position);
        if (m_materials.empty())
            m_texture.release();
        m_vertices.release();
        program.release();
    }

    // HLMV stores controller values normalized to 0..1 (StudioModel::m_flexweight); RunFlexRules wants them in
    // controller units, as StudioModel::RunFlexRules remaps.
    void applyFlexes()
    {
        const auto &flex = m_mesh.flex;
        if (!m_settings || flex.flexes.empty() || m_flexRevision == m_settings->flexRevision ||
            m_settings->flexRaw.size() != flex.controllers.size())
            return;
        m_flexRevision = m_settings->flexRevision;
        std::vector<float> controllers(flex.controllers.size());
        const auto &edits = eyes().look;
        for (size_t i = 0; i < controllers.size(); ++i) {
            const auto range = ControllerRange(flex, int(i), edits);
            controllers[i] = std::lerp(range.min, range.max, m_settings->flexRaw[i]);
        }
        m_flexWeights = RunFlexRules(flex, controllers, edits);
        m_cpuFlexDirty = true;
        if (m_hardwareFlex)
            m_hardwareFlex->setWeights(flex, m_flexWeights);
        m_geometryDirty = true;
    }

    // Vertices as drawn: skinned to the current pose, else flexed, else as loaded.
    const std::vector<Vertex> &currentVertices() const
    {
        if (!m_mesh.weights.empty())
            return m_skinnedVertices;
        return m_flexedVertices.empty() ? m_mesh.vertices : m_flexedVertices;
    }

    void deformCpu()
    {
        if (std::exchange(m_cpuFlexDirty, false))
            ApplyFlexes(m_mesh.flex, m_flexWeights, m_mesh.vertices, m_flexedVertices);
        const auto &base = m_flexedVertices.empty() ? m_mesh.vertices : m_flexedVertices;
        if (!m_mesh.weights.empty())
            SkinVertices(m_mesh, base, m_pose, m_skinnedVertices);
    }

    // HLMV's SetUpBones, followed by GPU deformation or the legacy software path.
    void updateGeometry()
    {
        applyFlexes();
        if (m_settings && m_settings->animation && !m_hostPose && !m_mesh.weights.empty() &&
            m_settings->animation->BoneCount() == int(m_mesh.bones.size()))
        {
            m_settings->animation->SetUpBones(m_pose, m_view);
            m_geometryDirty = true;
        }
        if (!m_geometryDirty)
            return;
        m_geometryDirty = false;
        if (m_hardwareFlex)
        {
            m_hardwareFlex->deform(m_mesh, m_pose, m_vertices);
            m_debugVerticesDirty = true;
            return;
        }
        deformCpu();
        const auto &vertices = currentVertices();
        m_vertices.bind();
        m_vertices.write(0, vertices.data(), int(vertices.size() * sizeof(Vertex)));
        m_vertices.release();
    }

    void render()
    {
        if (!m_ready)
            return;
        if (m_indexCount)
            updateGeometry();
        if (m_settings && std::exchange(m_settings->centerView, false))
        {
            m_yaw = defaultYaw;
            m_pitch = defaultPitch;
            m_zoom = 1;
            m_settings->centerVerts = true;
        }
        if (m_settings && std::exchange(m_settings->centerVerts, false))
        {
            m_pan = vec3_origin;
            m_cameraDirty = true;
        }
        if (m_settings && m_settings->fov != m_fov)
        {
            m_fov = m_settings->fov;
            m_cameraDirty = true;
        }
        if (!m_shaderDirectory.empty() && m_programLightCount != lightCount())
        {
            auto programs = m_materialProgram;
            const auto previous = std::exchange(m_programLightCount, lightCount());
            try
            {
                for (size_t i = 0; i < m_materials.size(); ++i)
                    if (m_materials[i])
                        programs[i] = programFor(*m_materials[i]);
            }
            catch (...)
            {
                m_programLightCount = previous;
                throw;
            }
            m_materialProgram.swap(programs);
            m_cameraDirty = true;
        }
        if (m_settings && !m_shaderDirectory.empty() &&
            (m_materialRevision != m_settings->materialRevision || !m_settings->materialAssets.empty()))
        {
            m_materialRevision = m_settings->materialRevision;
            applyMaterialEdits();
        }
        if (m_materialClock)
        {
            const double seconds = std::chrono::duration<double>(Clock::now() - *m_materialClock).count();
            for (auto *material : m_animatedMaterials)
                material->UpdateProxies(seconds);
        }
        drawScene(!m_settings || m_settings->specular);
        reportStats();

        if (m_check)
        {
            m_check = false;
            GLint viewport[4];
            hlmv_gl::glGetIntegerv(GL_VIEWPORT, viewport);
            if (m_indexCount)
            {
                const int width = viewport[2], height = viewport[3];
                if (width <= 0 || height <= 0)
                {
                    std::fputs("Could not allocate framebuffer readback\n", stderr);
                    m_exitCode = 1;
                    return;
                }
                const size_t area = size_t(width) * height;
                std::vector<RenderColor> rendered(area);
                hlmv_gl::glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rendered.data());
                if (!m_materials.empty())
                {
                    std::bitset<256> shades;
                    int covered = 0;
                    int pinkPixels = 0;
                    const auto background = m_settings ? m_settings->background : RenderColor{};
                    for (const auto &pixel : rendered)
                    {
                        pinkPixels += pixel.r == 255 && !pixel.g && pixel.b == 255;
                        if (pixel.r != background.r || pixel.g != background.g || pixel.b != background.b)
                        {
                            ++covered;
                            shades.set(std::max({pixel.r, pixel.g, pixel.b}));
                        }
                    }
                    bool sawSpecular = !m_phong;
                    if (m_phong)
                    {
                        drawScene(false);
                        std::vector<RenderColor> diffuse(area);
                        hlmv_gl::glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, diffuse.data());
                        sawSpecular = rendered != diffuse;
                    }
                    const bool onlyChecker = m_checkerProgram >= 0 && m_programs.size() == 1;
                    const bool pass = hlmv_gl::glGetError() == GL_NO_ERROR && covered > area / 100 &&
                        covered < 3 * area / 4 && (onlyChecker ? pinkPixels > 0 && shades.test(0) : shades.count() > 16) &&
                        sawSpecular;
                    std::fprintf(stderr, "%s textured MDL pixels %d of %zu with %zu shades\n",
                                 pass ? "PASS:" : "FAIL:", covered, area, shades.count());
                    if (m_checkerProgram >= 0)
                        std::fprintf(stderr, "Missing material checker: %d visible magenta pixels\n", pinkPixels);
                    if (m_phong)
                        std::fprintf(stderr, "Phong highlight changes framebuffer: %s\n", sawSpecular ? "true" : "false");
                    m_exitCode = pass ? 0 : 1;
                    return;
                }
                int light = 0, dark = 0;
                int ambient = 255, highlight = 0;
                for (const auto &pixel : rendered)
                {
                    if (m_vertexLit)
                    {
                        const bool gold = pixel.r > pixel.g && pixel.g > pixel.b;
                        const bool blue = pixel.b > pixel.g && pixel.g > pixel.r;
                        light += gold;
                        dark += blue;
                        if (gold)
                        {
                            ambient = std::min(ambient, int(pixel.r));
                            highlight = std::max(highlight, int(pixel.r));
                        }
                    }
                    else
                    {
                        light += pixel.r == 225 && pixel.g == 170 && pixel.b == 85;
                        dark += pixel.r == 94 && pixel.g == 126 && pixel.b == 154;
                    }
                }
                GLint depthBits = 0;
                hlmv_gl::glGetIntegerv(GL_DEPTH_BITS, &depthBits);
                const bool pass = hlmv_gl::glGetError() == GL_NO_ERROR && depthBits > 0 &&
                    light > area / 100 && dark > area / 100 && light + dark < 3 * area / 4 &&
                    (!m_vertexLit || (ambient >= 65 && ambient <= 70 && highlight > 200));
                std::fprintf(stderr, "%s MDL checker pixels %d %d of %zu with %d depth bits\n",
                             pass ? "PASS:" : "FAIL:", light, dark, area, depthBits);
                if (m_vertexLit)
                    std::fprintf(stderr, "HLMV lighting: gold-channel ambient/highlight %d %d\n", ambient, highlight);
                m_exitCode = pass ? 0 : 1;
                return;
            }
            const auto pixel = [&](int x) {
                std::array<GLubyte, 4> rgba{};
                hlmv_gl::glReadPixels(x, viewport[3] / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
                return rgba;
            };
            const auto left = pixel(viewport[2] / 4);
            const auto right = pixel(3 * viewport[2] / 4);
            const auto outside = pixel(viewport[2] / 16);
            const GLenum error = hlmv_gl::glGetError();
            const bool pass = error == GL_NO_ERROR && left == std::array<GLubyte, 4>{255, 0, 0, 255} &&
                right == std::array<GLubyte, 4>{0, 255, 0, 255} && outside == std::array<GLubyte, 4>{0, 0, 0, 255};
            std::fprintf(stderr, "GL renderer: %s\n", reinterpret_cast<const char *>(hlmv_gl::glGetString(GL_RENDERER)));
            if (pass)
                std::fputs("PASS: red and green texels, black background\n", stderr);
            else
                std::fprintf(stderr, "FAIL: GL error %x viewport %d %d pixels (RGBA) (%d, %d, %d, %d) (%d, %d, %d, %d) (%d, %d, %d, %d)\n",
                          unsigned(error), viewport[2], viewport[3],
                          left[0], left[1], left[2], left[3],
                          right[0], right[1], right[2], right[3],
                          outside[0], outside[1], outside[2], outside[3]);
            m_exitCode = pass ? 0 : 1;
        }
    }

    hlmv_gl::Dispatch dispatch;
    int m_width = 0, m_height = 0;
    std::optional<int> m_exitCode;
    std::string m_vertexPath;
    std::string m_fragmentPath;
    std::string m_modelPath;
    std::string m_shaderDirectory;
    MdlMesh m_mesh;
    std::vector<Vertex> m_flexedVertices;
    std::vector<Vertex> m_skinnedVertices;
    std::vector<matrix3x4_t> m_pose; // bone-to-model for the drawn pose
    struct RotationDrag {
        RotationTarget target;
        int axis;
        Vector2D tangent;
    };
    std::optional<RotationDrag> m_rotationDrag;
    bool m_geometryDirty = false;
    bool m_cpuFlexDirty = false, m_debugVerticesDirty = false;
    std::vector<uint32_t> m_drawnVertices; // vertices of the selected submodels, for normal overlays
    std::optional<std::vector<int>> m_drawnFor; // bodygroups m_drawnVertices was built for
    int m_drawCalls = 0;                        // glDrawElements calls in the last drawScene
    ViewportStats m_stats;                      // last reported
    int m_flexRevision = -1;
    std::vector<float> m_flexWeights; // flex descriptor weights from the last RunFlexRules
    bool m_check;
    bool m_checker;
    ViewportSettings *m_settings;
    bool m_ready = false;
    struct HostCamera { VMatrix view, projection; Vector eye; };
    std::optional<HostCamera> m_hostCamera;
    bool m_hostPose = false;
    std::vector<matrix3x4_t> m_jiggleInput;
    bool plain() const { return m_indexCount && m_mesh.textures.empty() && m_vertexPath.empty(); }
    bool m_vertexLit = false;
    bool m_phong = false;
    bool m_cameraDirty = true;
    float m_yaw = defaultYaw;
    float m_pitch = defaultPitch;
    float m_zoom = 1;
    float m_fov = defaultFov;
    Vector m_lightDirection{-1, 0, 0}; // HLMV default lightrot (0, 180, 0).
    Vector m_pan{0, 0, 0};
    struct OrbitSnapshot { float yaw, pitch, zoom, radius; Vector pan, center; };
    std::optional<OrbitSnapshot> m_pendingOrbit; // Apply after the new mesh's initial pose bounds are known.
    VMatrix m_mvp{g_MatrixIdentity};
    matrix3x4_t m_view = g_MatrixIdentity; // model to camera; jiggle bones treat camera motion as model motion, like upstream
    Vector m_eye{0, 0, 0};                   // camera position in model space
    std::vector<EyeState> m_eyeStates; // per MdlMesh::eyeballs, for the current pose and camera
    std::vector<Vector> m_eyeForward; // per MdlMesh::eyeballs, the direction updateEyes aimed it (model space)
    GLsizei m_indexCount = 0;
    std::vector<std::unique_ptr<RenderProgram>> m_programs;
    std::vector<int> m_materialProgram; // program index per MDL texture
    unsigned m_programLightCount = 1;
    int m_checkerProgram = -1;
    GlBuffer m_vertices;
    std::unique_ptr<HardwareFlex> m_hardwareFlex;
    GlBuffer m_indices{GlBuffer::IndexBuffer};
    GlTexture m_texture{GlTexture::Target2D};
    Vector4D m_clipRows[4]; // the vc[8..11] rows last uploaded
    std::unique_ptr<AmbientOcclusionPass> m_ambientOcclusion;
    bool m_occlusionReady = false, m_occlusionFailed = false;
    Vector4D m_screenSize{0, 0, 0, 0}; // cScreenSize of the occlusion buffer
    // shortcut: always SFM's stdshader_dx9; choose the set per game (e.g. a Garry's Mod port) once one exists.
    std::unique_ptr<ShaderSet> m_shaders = CreateSfmShaderSet(); // outlives m_materials, which point at its shaders
    std::vector<std::unique_ptr<Material>> m_materials;
    TextureCache m_textureCache; // VTF uploads shared by m_materials, kept across Materials tab rebuilds
    std::vector<Material *> m_animatedMaterials; // owned by m_materials
    std::optional<Clock::time_point> m_materialClock;
    std::vector<AppliedMaterial> m_appliedEdits;
    int m_materialRevision = 0;                // ViewportSettings::materialRevision applied
};
ModelRenderer::ModelRenderer(Options options, MdlMesh mesh, ViewportSettings *settings)
    : d(std::make_unique<Impl>(std::move(options), std::move(mesh), settings))
{
    InitHlmvMath();
}

ModelRenderer::~ModelRenderer()
{
    const hlmv_gl::Scope scope(d->dispatch);
    d.reset();
}

void ModelRenderer::initialize(GLResolver resolve, void *context)
{
    try
    {
        d->dispatch.load(resolve, context);
        const hlmv_gl::Scope scope(d->dispatch);
        d->initialize();
    }
    catch (const std::exception &error)
    {
        d->reportFailure(error.what());
    }
}

void ModelRenderer::resize(int width, int height)
{
    d->m_width = width;
    d->m_height = height;
    d->m_cameraDirty = true;
}

void ModelRenderer::render()
{
    const hlmv_gl::Scope scope(d->dispatch);
    d->render();
}

void ModelRenderer::readPixels(int width, int height, std::span<std::uint8_t> rgba) const
{
    if (width <= 0 || height <= 0 || rgba.size() / 4 / size_t(width) < size_t(height))
        throw std::invalid_argument("Invalid framebuffer readback size");
    const hlmv_gl::Scope scope(d->dispatch);
    hlmv_gl::glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
}

bool ModelRenderer::animating() const { return d->m_materialClock.has_value() && !d->m_animatedMaterials.empty(); }
std::optional<int> ModelRenderer::exitCode() const { return d->m_exitCode; }
bool ModelRenderer::drag(Drag mode, float dx, float dy) { return d->drag(mode, dx, dy); }
bool ModelRenderer::beginRotation(float x, float y) { return d->beginRotation(x, y); }
bool ModelRenderer::dragRotation(float dx, float dy) { return d->dragRotation(dx, dy); }
void ModelRenderer::endRotation() { d->endRotation(); }
bool ModelRenderer::wheel(float delta) { return d->wheel(delta); }
void ModelRenderer::setCamera(float yaw, float pitch, float zoom, Vector pan) { d->setCamera(yaw, pitch, zoom, pan); }
void ModelRenderer::inheritOrbitCamera(const ModelRenderer &previous)
{
    const auto &old = *previous.d;
    d->m_pendingOrbit = old.m_pendingOrbit.value_or(
        Impl::OrbitSnapshot{old.m_yaw, old.m_pitch, old.m_zoom, old.m_mesh.radius, old.m_pan, old.m_mesh.center});
}
void ModelRenderer::setViewProjection(const VMatrix &view, const VMatrix &projection)
{
    // A host view can include the model's unit conversion, so its inverse is not its transpose.
    VMatrix inverse;
    if (!view.InverseGeneral(inverse))
        throw std::invalid_argument("host view matrix must be invertible");
    Vector eye = inverse.GetTranslation();
    if (!eye.IsValid())
        throw std::invalid_argument("host view matrix must have a finite eye position");
    // SFM shaders take eye vectors from a camera position; parallel orthographic rays need a distant eye behind the view.
    if (projection[3][0] == 0 && projection[3][1] == 0 && projection[3][2] == 0)
        eye += Vector(inverse[0][2], inverse[1][2], inverse[2][2]).Normalized() * (std::max(d->m_mesh.radius, 1.f) * 1000);
    d->m_hostCamera = Impl::HostCamera{view, projection, eye};
    d->m_cameraDirty = true;
}
void ModelRenderer::setPose(std::span<const matrix3x4_t> boneToModel, bool jiggle) { d->setPose(boneToModel, jiggle); }
void ModelRenderer::stepHostJiggle() { d->stepHostJiggle(); }
ViewportInspection::Camera ModelRenderer::camera() const { return d->camera(); }
ViewportInspection ModelRenderer::inspect() const { return d->inspect(); }
void ModelRenderer::boneLabels(const std::function<void(float, float, std::string_view)> &draw) const { d->boneLabels(draw); }
