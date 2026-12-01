#include "flex_panel.h"
#include "model_session.h"
#include "tier1_v2/math_utils.hpp"
#include "tier1_v2/string_utils.hpp"

#include <algorithm>
#include <format>

namespace {
constexpr int Rows = 8;
constexpr int Sliders = 48;
}

FlexPanelData::FlexPanelData(const MdlMesh &mesh)
    : controllers(mesh.flex.controllers),
      eyeConvergence(!mesh.eyeballs.empty() && std::ranges::any_of(mesh.info.attachments, [](const auto &name) {
          return vstd::iequals(name, "eyes");
      }))
{
}

FlexPanel::FlexPanel(ControlGrid &view, std::function<void()> redraw)
    : m_view(view), m_redraw(std::move(redraw))
{
    for (int slot = 0; slot < Sliders; ++slot) {
        m_view.AddSlider(slot % Rows, slot / Rows, [this, slot](float value) {
            const size_t i = m_page * Sliders + slot;
            if (i < m_controllers.size()) {
                m_settings->flexRaw[i] = std::clamp(value, 0.f, 1.f);
                ++m_settings->flexRevision;
            } else if (i == m_controllers.size() && m_eyeConvergence) {
                m_settings->eyeConvergence = std::lerp(-45.f, 45.f, value);
            } else {
                return;
            }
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
    m_eyeConvergence = data.eyeConvergence;
    if (settings)
        settings->eyeConvergence = 0.f;
    m_page = 0;
    Update();
}

void FlexPanel::Update()
{
    const auto count = m_controllers.size() + m_eyeConvergence;
    const int pages = std::max(1, int((count + Sliders - 1) / Sliders));
    m_page = std::clamp(m_page, 0, pages - 1);
    for (int slot = 0; slot < Sliders; ++slot) {
        const size_t i = m_page * Sliders + slot;
        if (i < m_controllers.size())
            m_view.SetSlider(slot, m_controllers[i].name, m_settings->flexRaw[i], true);
        else if (i < count)
            m_view.SetSlider(slot, "eyes_convergence", (m_settings->eyeConvergence + 45.f) / 90.f, true);
        else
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
    if (m_controllers.empty() && !m_eyeConvergence)
        return;
    for (size_t i = 0; i < m_controllers.size(); ++i)
        m_settings->flexRaw[i] = ViewerFlexRaw(m_controllers[i], random ? vstd::rand_float(0.f, 1.f) : value);
    ++m_settings->flexRevision;
    if (m_eyeConvergence)
        m_settings->eyeConvergence = random ? vstd::rand_float(-45.f, 45.f) : 45.f * value;
    Update();
    m_redraw();
}
