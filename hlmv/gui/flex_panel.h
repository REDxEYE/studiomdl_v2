#pragma once

#include "control_grid.h"
#include "mdl_flex.h"
#include "qc_panel.h"

#include <array>
#include <vector>

struct MdlMesh;
struct ViewportSettings;

struct FlexPanelData {
    FlexPanelData() = default;
    explicit FlexPanelData(const MdlMesh &mesh);

    std::vector<FlexController> controllers;
    std::array<int, 2> eyeControllers{-1, -1}; // horizontal, vertical
    bool eyeConvergence = false;
};

class FlexPanel
{
public:
    FlexPanel(ControlGrid &view, std::function<void()> redraw);
    void Load(FlexPanelData data, ViewportSettings *settings);

private:
    void Update();
    void SetAll(float value, bool random = false);

    ControlGrid &m_view;
    std::function<void()> m_redraw;
    std::vector<FlexController> m_controllers;
    ViewportSettings *m_settings = nullptr;
    int m_page = 0;
    std::array<int, 2> m_eyeControllers{-1, -1}; // sorted by MDL index
    size_t Count() const;
    size_t ControllerIndex(size_t slot) const;
};

class EyesPanel
{
public:
    EyesPanel(QcFormView &view, std::function<void()> redraw);
    void Load(const FlexPanelData &data, ViewportSettings *settings);

private:
    std::array<QcFormView::SliderField, 2> m_look;
    QcFormView::SliderField m_convergence;
    QcFormView::ButtonField m_reset;
    QcFormView::Text m_status;
    std::function<void()> m_redraw;
    ViewportSettings *m_settings = nullptr;
    std::array<int, 2> m_eyeControllers{-1, -1};
    std::array<float, 2> m_neutral{};
    bool m_canConverge = false;
};
