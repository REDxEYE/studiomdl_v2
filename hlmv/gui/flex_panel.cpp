#include "flex_panel.h"
#include "model_session.h"
#include "tier1_v2/math_utils.hpp"
#include "tier1_v2/string_utils.hpp"

#include <algorithm>
#include <format>

namespace {
constexpr int Rows = 8;
constexpr int Sliders = 48;
constexpr float MaxConvergence = 45.f;
constexpr const char *EyeNames[]{"eyes_rightleft", "eyes_updown"};
constexpr const char *EyeLabels[]{"Look left / right:", "Look up / down:"};
}

FlexPanelData::FlexPanelData(const MdlMesh &mesh)
    : controllers(mesh.flex.controllers),
      eyeConvergence(!mesh.eyeballs.empty() && std::ranges::any_of(mesh.info.attachments, [](const auto &name) {
          return vstd::iequals(name, "eyes");
      }))
{
    for (size_t axis = 0; axis < eyeControllers.size(); ++axis) {
        const auto controller = std::ranges::find_if(controllers, [&](const auto &flex) {
            return vstd::iequals(flex.name, EyeNames[axis]);
        });
        if (controller != controllers.end())
            eyeControllers[axis] = int(controller - controllers.begin());
    }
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

EyesPanel::EyesPanel(QcFormView &view, std::function<void()> redraw) : m_redraw(std::move(redraw))
{
    for (size_t axis = 0; axis < m_look.size(); ++axis)
        m_look[axis] = view.AddSlider({int(axis), 0, 2}, EyeLabels[axis], 100, [this, axis](float value) {
            if (const int index = m_eyeControllers[axis]; index >= 0) {
                m_settings->flexRaw[index] = value;
                ++m_settings->flexRevision;
                m_redraw();
            }
        });
    m_convergence = view.AddSlider({2, 0, 2}, "Convergence (−45° to +45°):", 100, [this](float value) {
        if (m_canConverge) {
            m_settings->eyeConvergence = std::lerp(-MaxConvergence, MaxConvergence, value);
            m_redraw();
        }
    });
    m_reset = view.AddButton({3, 0}, "Reset eyes", [this] {
        for (size_t axis = 0; axis < m_look.size(); ++axis) {
            if (const int index = m_eyeControllers[axis]; index >= 0) {
                m_settings->flexRaw[index] = m_neutral[axis];
                ++m_settings->flexRevision;
                m_look[axis].set(m_neutral[axis]);
            }
        }
        if (m_canConverge) {
            m_settings->eyeConvergence = 0.f;
            m_convergence.set(.5f);
        }
        m_redraw();
    });
    m_status = view.AddLabel({4, 0, 2});
    Load({}, nullptr);
}

void EyesPanel::Load(const FlexPanelData &data, ViewportSettings *settings)
{
    m_settings = settings;
    m_eyeControllers = data.eyeControllers;
    m_canConverge = settings && data.eyeConvergence;
    for (size_t axis = 0; axis < m_look.size(); ++axis) {
        const int index = m_eyeControllers[axis];
        m_look[axis].show(index >= 0);
        if (index >= 0) {
            m_neutral[axis] = ViewerFlexRaw(data.controllers[index], 0.f);
            m_look[axis].set(settings->flexRaw[index]);
        }
    }
    m_convergence.show(m_canConverge);
    if (m_canConverge)
        m_convergence.set(.5f + settings->eyeConvergence / (2.f * MaxConvergence));
    const bool available = m_canConverge || std::ranges::any_of(m_eyeControllers, [](int index) { return index >= 0; });
    m_reset.enable(available);
    m_status(!settings ? "No model loaded." : available ? "" : "This model has no supported eye controls.");
}
