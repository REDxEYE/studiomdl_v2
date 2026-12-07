#include "flex_panel.h"
#include "model_session.h"
#include "tier1_v2/math_utils.hpp"
#include "tier1_v2/string_utils.hpp"

#include <algorithm>
#include <cmath>
#include <format>

namespace {
constexpr int Rows = 8;
constexpr int Sliders = 48;
constexpr float MaxConvergence = 45.f;
constexpr const char *EyeLabels[]{"Look left / right:", "Look up / down:"};
constexpr Vector MdlEyeball::*EyeVectors[]{&MdlEyeball::org, &MdlEyeball::up, &MdlEyeball::forward};
}

FlexPanelData::FlexPanelData(const MdlMesh &mesh)
    : controllers(mesh.flex.controllers),
      eyeConvergence(!mesh.eyes.eyeballs.empty() && std::ranges::any_of(mesh.info.attachments, [](const auto &name) {
          return vstd::iequals(name, "eyes");
      }))
{
    for (size_t axis = 0; axis < eyeControllers.size(); ++axis)
        eyeControllers[axis] = mesh.eyes.look[axis].index;
}

FlexPanel::FlexPanel(ControlGrid &view, std::function<void()> redraw)
    : m_view(view), m_redraw(std::move(redraw))
{
    for (int slot = 0; slot < Sliders; ++slot) {
        m_view.AddSlider(slot % Rows, slot / Rows, [this, slot](float value) {
            const size_t i = m_page * Sliders + slot;
            if (i >= Count())
                return;
            m_settings->flexRaw[ControllerIndex(i)] = std::clamp(value, 0.f, 1.f);
            ++m_settings->flexRevision;
            m_redraw();
        });
    }
    for (int column = 0; column + 1 < Sliders / Rows; ++column)
        m_view.AddColumnSeparator(column, Rows);
    m_view.AddButton("Reset", [this] { SetAll(0.f); });
    m_view.AddButton("Random", [this] { SetAll(0.f, true); });
    m_view.AddButton("Zero", [this] { SetAll(0.f); });
    m_view.AddButton("One", [this] { SetAll(1.f); });
    m_view.AddButton("<", [this] { --m_page; Update(); });
    m_view.AddToolbarLabel();
    m_view.AddButton(">", [this] { ++m_page; Update(); });
    Update();
}

void FlexPanel::Load(FlexPanelData data, ViewportSettings *settings)
{
    m_controllers = std::move(data.controllers);
    m_settings = settings;
    m_eyeControllers = data.eyeControllers;
    std::ranges::sort(m_eyeControllers);
    m_page = 0;
    Update();
}

size_t FlexPanel::Count() const
{
    return m_controllers.size() - std::ranges::count_if(m_eyeControllers, [](int index) { return index >= 0; });
}

size_t FlexPanel::ControllerIndex(size_t slot) const
{
    for (const int index : m_eyeControllers)
        if (index >= 0 && slot >= size_t(index))
            ++slot;
    return slot;
}

void FlexPanel::Update()
{
    const auto count = Count();
    const int pages = std::max(1, int((count + Sliders - 1) / Sliders));
    m_page = std::clamp(m_page, 0, pages - 1);
    for (int slot = 0; slot < Sliders; ++slot) {
        const size_t i = m_page * Sliders + slot;
        if (i < count) {
            const auto controller = ControllerIndex(i);
            m_view.SetSlider(slot, m_controllers[controller].name, m_settings->flexRaw[controller], true);
        } else
            m_view.SetSlider(slot, {}, 0.f, false);
    }
    for (int i = 0; i < 4; ++i)
        m_view.SetButtonEnabled(i, count != 0);
    m_view.SetButtonEnabled(4, m_page > 0);
    m_view.SetButtonEnabled(5, m_page + 1 < pages);
    m_view.SetToolbarLabel(std::format("Page {} / {}", m_page + 1, pages));
}

void FlexPanel::SetAll(float value, bool random)
{
    if (!Count())
        return;
    for (size_t i = 0; i < Count(); ++i) {
        const auto controller = ControllerIndex(i);
        m_settings->flexRaw[controller] = ViewerFlexRaw(m_controllers[controller], random ? vstd::rand_float(0.f, 1.f) : value);
    }
    ++m_settings->flexRevision;
    Update();
    m_redraw();
}

EyePanelData::EyePanelData(const MdlMesh &mesh)
{
    eyes = mesh.eyes;
    if (eyes.eyeballs.empty())
        return;
    bones = mesh.info.bones;
    modelToBone = mesh.poseToBone;
    if (modelToBone.empty()) {
        modelToBone.reserve(mesh.bones.size());
        for (const auto &bone : mesh.bones)
            modelToBone.push_back(MatrixInvert(bone));
    }
}

EyesPanel::EyesPanel(QcFormView &view, std::function<void()> redraw) : m_redraw(std::move(redraw))
{
    for (size_t axis = 0; axis < m_look.size(); ++axis) {
        m_look[axis] = view.AddSlider({int(axis), 0, 2}, EyeLabels[axis], 100, [this, axis](float value) {
            if (const int index = m_eyeControllers[axis]; index >= 0) {
                m_settings->flexRaw[index] = value;
                ++m_settings->flexRevision;
                m_redraw();
            }
        });
        for (size_t end = 0; end < 2; ++end)
            m_lookRange[axis][end] = view.AddNumber({int(axis), int(end) + 2}, [this, axis, end](float value) {
                EditLookRange(axis, end, value);
            }, end == 0 ? "Min (°):" : "Max (°):", -100000.f, 100000.f);
    }
    m_convergence = view.AddSlider({2, 0, 2}, "Convergence (−45° to +45°):", 100, [this](float value) {
        if (m_canConverge) {
            m_settings->eyeConvergence = std::lerp(-MaxConvergence, MaxConvergence, value);
            m_redraw();
        }
    });
    m_reset = view.AddButton({3, 0}, "Reset eyes", [this] {
        for (size_t axis = 0; axis < m_look.size(); ++axis) {
            if (const int index = m_eyeControllers[axis]; index >= 0) {
                const auto range = m_settings->eyeEdits->look[axis].range;
                const float neutral = range.min == range.max ? 0.f
                    : std::clamp(-range.min / (range.max - range.min), 0.f, 1.f);
                m_settings->flexRaw[index] = neutral;
                ++m_settings->flexRevision;
                m_look[axis].set(neutral);
            }
        }
        if (m_canConverge) {
            m_settings->eyeConvergence = 0.f;
            m_convergence.set(.5f);
        }
        m_redraw();
    });
    m_eyeChoice = view.AddChoice({4, 0}, "Eyeball:", [this](int index) {
        m_eye = index;
        if (m_settings && m_settings->gizmoEye >= 0) {
            m_settings->gizmoEye = m_eye;
            m_redraw();
        }
        UpdateEditor();
    });
    m_boneChoice = view.AddChoice({4, 1, 2}, "Parent bone:", [this](int bone) {
        if (!HasEye() || bone < 0 || size_t(bone) >= m_data.modelToBone.size())
            return;
        auto eye = m_settings->eyeEdits->eyeballs[m_eye];
        if (bone == eye.bone)
            return;
        // Keep the eyeball's bind-space origin and orientation when changing its parent.
        const auto local = ConcatTransforms(m_data.modelToBone[bone], MatrixInvert(m_data.modelToBone[eye.bone]));
        eye.org = VectorTransform(eye.org, local);
        eye.up = VectorRotate(eye.up, local);
        eye.forward = VectorRotate(eye.forward, local);
        eye.bone = bone;
        EditEye(std::move(eye));
    });
    constexpr const char *shapeLabels[]{"Radius:", "Yaw offset (°):", "Iris scale:"};
    for (int i = 0; i < 3; ++i)
        m_eyeShape[i] = view.AddNumber({5, i}, [this, i](float value) {
            if (!HasEye())
                return;
            auto eye = m_settings->eyeEdits->eyeballs[m_eye];
            if (i == 0) eye.radius = value;
            if (i == 1) eye.zoffset = std::tan(DEG2RAD(value));
            if (i == 2) eye.irisScale = value != 0.f ? 1.f / value : 0.f;
            EditEye(std::move(eye));
        }, shapeLabels[i], i == 0 ? 0.f : i == 1 ? -89.999f : -10000.f, i == 1 ? 89.999f : 10000.f);
    constexpr const char *vectorLabels[]{"Origin:", "Up:", "Forward:"};
    for (int row = 0; row < 3; ++row)
        m_eyeVectors[row] = view.AddVector({6 + row, 0, 3}, vectorLabels[row], QcVectorSize::Vec3,
            [this, row](int axis, float value) {
                if (HasEye()) {
                    auto eye = m_settings->eyeEdits->eyeballs[m_eye];
                    (eye.*EyeVectors[row])[axis] = value;
                    EditEye(std::move(eye));
                }
            });
    m_eyeLimit = view.AddNumber({9, 0}, [this](float value) {
        if (m_settings && m_settings->eyeEdits && m_settings->eyeEdits->maxDeflection) {
            m_settings->eyeEdits->maxDeflection = std::cos(DEG2RAD(value));
            UpdateEditor();
            m_redraw();
        }
    }, "Max deflection (°):", 0.f, 180.f);
    m_restDirection = view.AddCheck({9, 1, 2}, "Preview stored forward", [this](bool on) {
        if (m_settings) {
            m_settings->eyeRestDirection = on;
            m_redraw();
        }
    });
    m_rotate = view.AddButton({4, 3}, "Edit eye rotation", [this] {
        if (HasEye()) {
            m_settings->gizmoEye = m_settings->gizmoEye >= 0 ? -1 : m_eye;
            UpdateEditor();
            m_redraw();
        }
    });
    m_revert = view.AddButton({3, 1}, "Revert MDL eye edits", [this] {
        m_settings->eyeEdits = m_data.eyes;
        ++m_settings->flexRevision;
        UpdateEditor();
        m_redraw();
    });
    m_save = view.AddButton({3, 2}, "Save MDL", [this] { Save(); });
    m_status = view.AddLabel({10, 0, 3});
    Load({}, {}, {}, nullptr);
}

void EyesPanel::Load(const FlexPanelData &data, EyePanelData eyes, std::string path, ViewportSettings *settings)
{
    m_settings = settings;
    m_data = std::move(eyes);
    m_path = std::move(path);
    m_eye = m_data.eyes.eyeballs.empty() ? -1 : 0;
    if (m_settings) {
        m_settings->eyeRestDirection = false;
        m_settings->gizmoEye = -1;
        m_settings->reportEyeRotation = [this] { UpdateEditor(); };
        m_settings->eyeEdits = m_data.eyes;
    }
    std::vector<std::string> names;
    for (const auto &eye : m_data.eyes.eyeballs)
        names.push_back(std::format("{}: {}", names.size() + 1, eye.name.empty() ? "Eyeball" : eye.name));
    m_eyeChoice.set(names);
    m_eyeChoice.select(m_eye);
    m_boneChoice.set(m_data.bones);
    m_restDirection.set(false);
    m_eyeControllers = data.eyeControllers;
    m_canConverge = settings && data.eyeConvergence;
    for (size_t axis = 0; axis < m_look.size(); ++axis) {
        const int index = m_eyeControllers[axis];
        m_look[axis].show(index >= 0);
        if (index >= 0)
            m_look[axis].set(settings->flexRaw[index]);
    }
    m_convergence.show(m_canConverge);
    if (m_canConverge)
        m_convergence.set(.5f + settings->eyeConvergence / (2.f * MaxConvergence));
    const bool available = m_canConverge || std::ranges::any_of(m_eyeControllers, [](int index) { return index >= 0; });
    m_reset.enable(available);
    UpdateEditor();
    if (!available && !HasEye())
        m_status(settings ? "This model has no supported eye controls." : "No model loaded.");
}

bool EyesPanel::HasEye() const
{
    return m_settings && m_settings->eyeEdits && size_t(m_eye) < m_settings->eyeEdits->eyeballs.size();
}

void EyesPanel::UpdateEditor()
{
    const auto *live = m_settings && m_settings->eyeEdits ? &*m_settings->eyeEdits : nullptr;
    const bool hasEyes = live && !live->eyeballs.empty();
    const bool hasEye = HasEye();
    for (size_t axis = 0; axis < m_look.size(); ++axis) {
        const bool available = live && live->look[axis].index >= 0;
        for (const auto &field : m_lookRange[axis])
            field.show(available);
        if (available) {
            m_lookRange[axis][0].set(live->look[axis].range.min, .5f);
            m_lookRange[axis][1].set(live->look[axis].range.max, .5f);
        }
    }
    const bool hasLimit = live && live->maxDeflection.has_value();
    m_eyeChoice.show(hasEyes);
    m_boneChoice.show(hasEye);
    m_eyeLimit.show(hasLimit);
    m_restDirection.show(hasEyes);
    for (const auto &field : m_eyeShape)
        field.show(hasEye);
    for (const auto &field : m_eyeVectors)
        field.show(hasEye);
    const bool rotating = hasEye && m_settings->gizmoEye >= 0;
    m_rotate.enable(hasEye && EyeballRotationFrame(live->eyeballs[m_eye]).has_value());
    m_rotate.label(rotating ? "Finish eye rotation" : "Edit eye rotation");
    if (hasEye) {
        const auto &eye = live->eyeballs[m_eye];
        m_boneChoice.select(eye.bone);
        m_eyeShape[0].set(eye.radius, .05f);
        m_eyeShape[1].set(RAD2DEG(std::atan(eye.zoffset)), .1f);
        m_eyeShape[2].set(1.f / eye.irisScale, .05f);
        for (int row = 0; row < 3; ++row)
            m_eyeVectors[row].set({(eye.*EyeVectors[row]).Base(), 3}, .05f);
    }
    if (hasLimit) {
        const float cosine = *live->maxDeflection;
        m_eyeLimit.set(std::isfinite(cosine) && cosine != 0.f
            ? RAD2DEG(std::acos(std::clamp(cosine, -1.f, 1.f))) : 30.f, 1.f);
    }
    const bool dirty = live && *live != m_data.eyes;
    m_save.enable(dirty);
    m_revert.enable(dirty);
    m_status(rotating ? "Drag a colored ring to rotate the eye. Save MDL keeps the new orientation."
                      : dirty ? "Unsaved eye settings. Slider positions and preview mode are not saved." : "");
}

void EyesPanel::EndRotation()
{
    if (m_settings && m_settings->gizmoEye >= 0) {
        m_settings->gizmoEye = -1;
        UpdateEditor();
        m_redraw();
    }
}

void EyesPanel::EditEye(MdlEyeball eye)
{
    const bool valid = ValidEyeball(eye);
    if (valid)
        m_settings->eyeEdits->eyeballs[m_eye] = std::move(eye);
    UpdateEditor();
    if (valid)
        m_redraw();
    else
        m_status("Eye settings must be finite, with non-parallel Up/Forward and nonzero iris scale.");
}

void EyesPanel::EditLookRange(size_t axis, size_t endpoint, float value)
{
    if (m_eyeControllers[axis] < 0)
        return;
    auto &range = m_settings->eyeEdits->look[axis].range;
    auto edited = range;
    (endpoint == 0 ? edited.min : edited.max) = value;
    if (edited.min > edited.max) {
        UpdateEditor();
        m_status("Eye look minimum cannot exceed its maximum.");
        return;
    }
    if (range != edited) {
        range = edited;
        ++m_settings->flexRevision;
        UpdateEditor();
        m_redraw();
    }
}

void EyesPanel::Save()
{
    if (!m_settings || !m_settings->eyeEdits)
        return;
    try {
        SaveMdlEyes(m_path, m_data.eyes, *m_settings->eyeEdits);
        m_data.eyes = *m_settings->eyeEdits;
        UpdateEditor();
        m_status("Saved eye settings to the MDL.");
    } catch (const std::exception &error) {
        m_status(error.what());
    }
}
