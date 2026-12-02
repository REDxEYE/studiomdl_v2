#pragma once

#include "control_grid.h"
#include "mdl_flex.h"
#include "mdl_mesh.h"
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

struct EyePanelData
{
    EyePanelData() = default;
    explicit EyePanelData(const MdlMesh &mesh);
    MdlEyeSettings eyes;
    std::vector<std::string> bones;
    std::vector<matrix3x4_t> modelToBone;
};

class EyesPanel
{
public:
    EyesPanel(QcFormView &view, std::function<void()> redraw);
    void Load(const FlexPanelData &data, EyePanelData eyes, std::string path, ViewportSettings *settings);
    void EndRotation();

private:
    void UpdateEditor();
    void EditEye(MdlEyeball eye);
    void EditLookRange(size_t axis, size_t endpoint, float value);
    void Save();
    bool HasEye() const;

    QcFormView::ChoiceField m_eyeChoice, m_boneChoice;
    QcFormView::CheckField m_restDirection;
    QcFormView::ButtonField m_save, m_revert, m_rotate;
    QcFormView::NumberField m_eyeLimit;
    std::array<QcFormView::NumberField, 3> m_eyeShape;
    std::array<QcFormView::VectorField, 3> m_eyeVectors;
    EyePanelData m_data;
    std::string m_path;
    int m_eye = -1;

    std::array<QcFormView::SliderField, 2> m_look;
    std::array<std::array<QcFormView::NumberField, 2>, 2> m_lookRange;
    QcFormView::SliderField m_convergence;
    QcFormView::ButtonField m_reset;
    QcFormView::Text m_status;
    std::function<void()> m_redraw;
    ViewportSettings *m_settings = nullptr;
    std::array<int, 2> m_eyeControllers{-1, -1};
    bool m_canConverge = false;
};
