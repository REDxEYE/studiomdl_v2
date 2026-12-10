#include "render_panel.h"
#include "viewport.h"

namespace {
constexpr struct {
    RenderToggle id;
    const char *label;
    bool ViewportSettings::*setting;
} Toggles[] = {
    {RenderToggle::Attachments, "Attachments", &ViewportSettings::showAttachments},
    {RenderToggle::Bones, "Bones", &ViewportSettings::showBones},
    {RenderToggle::Normals, "Normals", &ViewportSettings::showNormals},
    {RenderToggle::Tangents, "Tangents", &ViewportSettings::showTangents},
    {RenderToggle::WireframeOverlay, "Wireframe Overlay", &ViewportSettings::wireframeOverlay},
    {RenderToggle::Specular, "Specular", &ViewportSettings::specular},
    {RenderToggle::Hitboxes, "Hit Boxes", &ViewportSettings::showHitboxes},
    {RenderToggle::OriginAxis, "Show Origin Axis", &ViewportSettings::showOriginAxis},
    {RenderToggle::EyeLook, "Enable Eye Look", &ViewportSettings::eyeLook},
};
constexpr int AxisMin = 1, AxisMax = 100;
}

void BuildRenderPanel(RenderPanelView &view, const ViewportSettings &initial,
                      std::function<ViewportSettings *()> settings, std::function<void()> redraw)
{
    view.AddWireframeMode(initial.wireframe, [settings, redraw](bool wireframe) {
        if (auto *state = settings()) {
            state->wireframe = wireframe;
            redraw();
        }
    });
    for (const auto &toggle : Toggles) {
        view.AddToggle(toggle.id, toggle.label, initial.*toggle.setting, [settings, redraw, field = toggle.setting](bool on) {
            if (auto *state = settings()) {
                state->*field = on;
                redraw();
            }
        });
    }
    view.AddToggle(RenderToggle::AmbientOcclusion, "Ambient Occlusion", initial.ambientOcclusion.has_value(),
                   [settings, redraw](bool on) {
                       if (auto *state = settings()) {
                           state->ambientOcclusion = on ? std::optional(AmbientOcclusionSettings{}) : std::nullopt;
                           redraw();
                       }
                   });
    view.AddFov(initial.fov, [settings, redraw](float value) {
        // Ignore partial input and values for which the perspective projection is undefined.
        if (auto *state = settings(); state && value > 0 && value < 180) {
            state->fov = value;
            redraw();
        }
    });
    view.AddAxisLength(initial.originAxisLength, AxisMin, AxisMax, [settings, redraw](float value) {
        if (auto *state = settings(); state && value >= AxisMin && value <= AxisMax) {
            state->originAxisLength = value;
            redraw();
        }
    });
}

void CopyRenderPanelSettings(const ViewportSettings &from, ViewportSettings &to)
{
    to.wireframe = from.wireframe;
    for (const auto &toggle : Toggles)
        to.*toggle.setting = from.*toggle.setting;
    to.ambientOcclusion = from.ambientOcclusion;
    to.fov = from.fov;
    to.originAxisLength = from.originAxisLength;
}
