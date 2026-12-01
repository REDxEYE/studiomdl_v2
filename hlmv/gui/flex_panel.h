#pragma once

#include "control_grid.h"
#include "mdl_flex.h"

#include <vector>

struct ViewportSettings;

class FlexPanel
{
public:
    FlexPanel(ControlGrid &view, std::function<void()> redraw);
    void Load(std::vector<FlexController> controllers, ViewportSettings *settings, bool eyeConvergence = false);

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
