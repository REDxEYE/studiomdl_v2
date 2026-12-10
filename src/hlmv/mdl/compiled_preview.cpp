#include "compiled_preview.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

CompiledPreview::CompiledPreview(std::string_view path) : m_mesh(LoadMdlMesh(path))
{
    // The animation rest pose and the inverse mesh bind are not necessarily identical.
    for (size_t i = 0; i < m_mesh.poseToBone.size(); ++i)
        m_mesh.bones[i] = InverseAffine(m_mesh.poseToBone[i]);
    m_values.resize(m_mesh.flex.controllers.size());
}

static void CheckPose(std::span<const matrix3x4_t> boneToModel, size_t bones)
{
    if (!boneToModel.empty() && (boneToModel.size() != bones ||
        !std::ranges::all_of(boneToModel, [](const auto &matrix) { return matrix.IsValid(); })))
        throw std::invalid_argument("expected a finite bone-to-model matrix for every compiled bone");
}

std::vector<EyeballPosition> CompiledPreview::eyes(std::span<const matrix3x4_t> boneToModel,
                                                   const std::optional<Vector> &camera, bool eyeLook) const
{
    CheckPose(boneToModel, m_mesh.bones.size());
    if (camera && !camera->IsValid())
        throw std::invalid_argument("the eye camera must be finite");
    const std::span<const matrix3x4_t> pose = boneToModel.empty() ? std::span(m_mesh.bones) : boneToModel;
    const auto &eyes = m_mesh.eyes;
    std::optional<Vector> target;
    if (camera) {
        const auto controller = [&](size_t axis) {
            const int i = eyes.look[axis].index;
            return i >= 0 && size_t(i) < m_values.size() ? m_values[i] : 0.f;
        };
        target = EyeViewTarget(m_mesh, eyes, pose, *camera, eyeLook, 0.f, controller(0), controller(1));
    }
    std::vector<EyeballPosition> result;
    for (const auto &eye : eyes.eyeballs)
        result.push_back(PoseEyeball(eye, pose[eye.bone], target));
    return result;
}

void CompiledPreview::setEyeball(size_t eyeball, int bone, const Vector &position, float diameter,
                                 float zAngleDegrees, float pupilScale)
{
    auto &eyeballs = m_mesh.eyes.eyeballs;
    if (eyeball >= eyeballs.size())
        throw std::out_of_range("eyeball index out of range");
    eyeballs[eyeball] = CompileEyeball(m_mesh.poseToBone, eyeballs[eyeball], bone, position, diameter, zAngleDegrees,
                                       pupilScale);
}

void CompiledPreview::setMaxEyeDeflection(float cosine)
{
    if (!std::isfinite(cosine) || std::abs(cosine) > 1.f)
        throw std::invalid_argument("the max eye deflection cosine must be within -1..1");
    m_mesh.eyes.maxDeflection = cosine;
}

std::span<const Vertex> CompiledPreview::deform(std::span<const matrix3x4_t> boneToModel,
                                                std::span<const float> controllers)
{
    CheckPose(boneToModel, m_mesh.bones.size());
    if (!controllers.empty() && controllers.size() != m_values.size())
        throw std::invalid_argument("expected one value per compiled flex controller");

    std::span<const Vertex> vertices = m_mesh.vertices;
    for (size_t i = 0; i < m_values.size(); ++i) {
        const float value = controllers.empty() ? 0.f : controllers[i];
        if (!std::isfinite(value))
            throw std::invalid_argument("flex controller values must be finite");
        const auto &control = m_mesh.flex.controllers[i];
        m_values[i] = std::clamp(value, std::min(control.min, control.max), std::max(control.min, control.max));
    }
    if (!m_mesh.flex.flexes.empty()) {
        const auto weights = RunFlexRules(m_mesh.flex, m_values);
        ApplyFlexes(m_mesh.flex, weights, vertices, m_morphed);
        vertices = m_morphed;
    }
    if (!m_mesh.weights.empty() && !boneToModel.empty()) {
        SkinVertices(m_mesh, vertices, boneToModel, m_skinned);
        vertices = m_skinned;
    }
    return vertices;
}
