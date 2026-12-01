#pragma once

#include "control_grid.h"
#include "mdl_flex.h"

#include <vector>

struct MdlMesh;
struct ViewportSettings;

struct
FlexPanelData {
    FlexPanelData() = default;
    explicit FlexPanelData(const MdlMesh &mesh);

    std::vector<FlexController> controllers;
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
    bool m_eyeConvergence = false;
};
